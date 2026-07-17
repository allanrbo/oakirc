import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, joined, pinged, disconnected):
    connection, address = listener.accept()
    registered = False
    joined_channels = set()
    pending = b""
    with connection:
        while True:
            data = connection.recv(4096)
            if not data:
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
                    connection.sendall(b":test 001 selection :Welcome\r\n")
                    connection.sendall(b":test NOTICE selection :SERVER CONSOLE DEFAULT\r\n")
                    connection.sendall(
                        b":test 317 selection alice 3661 0 :seconds idle, signon time\r\n"
                    )
                elif "JOIN #first" in line:
                    connection.sendall(b":selection!u@h JOIN #first\r\n")
                    joined_channels.add("#first")
                elif "JOIN #scrollback" in line:
                    connection.sendall(b":selection!u@h JOIN #scrollback\r\n")
                    joined_channels.add("#scrollback")
                elif line.startswith("PING "):
                    connection.sendall(("PONG " + line[5:] + "\r\n").encode())
                    pinged.set()

                if joined_channels == {"#first", "#scrollback"}:
                    joined.set()


def wait_for_window(title):
    for attempt in range(100):
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--name", title],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.splitlines()[0]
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
    joined = threading.Event()
    pinged = threading.Event()
    disconnected = threading.Event()
    server = threading.Thread(target=run_server, args=(listener, joined, pinged, disconnected))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Selection Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=selection
account=
tls=0
verify_tls=1
desired_connected=0
[servers/0/channels]
count=2
0=#first
1=#scrollback
[servers/0/channels/0]
joined=1
[servers/0/channels/1]
joined=1
[servers/0/queries]
count=0
""")
    config.close()
    screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    screenshot.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        time.sleep(0.3)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        assert joined.wait(5)
        assert pinged.wait(5)
        time.sleep(0.3)
        subprocess.run(["import", "-window", window, screenshot.name], check=True)
        transcript = subprocess.run(
            ["tesseract", screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "ctrl+d"], check=True)
        assert disconnected.wait(5)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        os.unlink(screenshot.name)

    #
    # Assert
    #
    assert "SERVER CONSOLE DEFAULT" in transcript, transcript
    assert "Connected as selection" in transcript, transcript
    assert " ms" in transcript, transcript
    assert "alice has been idle for" in transcript, transcript
    assert "1m 1s" in transcript, transcript


if __name__ == "__main__":
    main()
