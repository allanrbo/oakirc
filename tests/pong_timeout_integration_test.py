import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, ping_sent, disconnected, timings):
    connection, address = listener.accept()
    registered = False
    pending = b""
    with connection:
        while True:
            data = connection.recv(4096)
            if not data:
                timings["disconnected"] = time.monotonic()
                disconnected.set()
                return
            pending += data
            while b"\r\n" in pending:
                raw, pending = pending.split(b"\r\n", 1)
                line = raw.decode()
                if "CAP LS" in line:
                    connection.sendall(b":test CAP * LS :server-time\r\n")
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 timeout_test :Welcome\r\n")
                elif line.startswith("PING "):
                    timings["ping"] = time.monotonic()
                    ping_sent.set()


def wait_for_window(title):
    for attempt in range(100):
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--name", title],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0 and result.stdout.strip():
            return
        time.sleep(0.1)
    raise RuntimeError("client window did not appear")


def main():
    if os.environ.get("IRCCLIENT_TEST_XVFB") != "1":
        os.environ["IRCCLIENT_TEST_XVFB"] = "1"
        os.execvp(
            "xvfb-run",
            ["xvfb-run", "-a", "--server-args=-screen 0 1280x800x24 -nolisten tcp", sys.executable] +
            sys.argv,
        )

    #
    # Arrange
    #
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    ping_sent = threading.Event()
    disconnected = threading.Event()
    timings = {}
    server = threading.Thread(target=run_server, args=(listener, ping_sent, disconnected, timings))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=PONG Timeout Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=timeout_test
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    config.close()
    with open(config.name) as original_config_file:
        original_profile = original_config_file.read()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        wait_for_window(title)
        assert ping_sent.wait(5)
        timed_out = disconnected.wait(35)
        with open(config.name) as saved_config_file:
            saved_profile = saved_config_file.read()
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)

    #
    # Assert
    #
    assert timed_out, "client did not close the connection after the missing PONG"
    assert saved_profile == original_profile, (original_profile, saved_profile)
    elapsed = timings["disconnected"] - timings["ping"]
    assert 29 <= elapsed < 35, elapsed


if __name__ == "__main__":
    main()
