import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, joined, completed, received):
    connection, address = listener.accept()
    registered = False
    pending = b""
    with connection:
        while True:
            data = connection.recv(4096)
            if not data:
                return
            pending += data
            while b"\r\n" in pending:
                raw, pending = pending.split(b"\r\n", 1)
                line = raw.decode()
                if "CAP LS" in line:
                    connection.sendall(b":test CAP * LS :\r\n")
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 flood_test :Welcome\r\n")
                elif "JOIN #flood" in line:
                    connection.sendall(b":flood_test!user@host JOIN #flood\r\n")
                    connection.sendall(b":test 353 flood_test = #flood :flood_test\r\n")
                    connection.sendall(b":test 366 flood_test #flood :End of NAMES\r\n")
                    joined.set()
                elif "PRIVMSG #flood" in line:
                    received.append((line, time.monotonic()))
                    message_count = sum("PRIVMSG #flood" in entry[0] for entry in received)
                    if message_count == 5:
                        connection.sendall(b"PING :during-chat-burst\r\n")
                    elif message_count == 6:
                        completed.set()
                elif line == "PONG :during-chat-burst":
                    received.append((line, time.monotonic()))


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
    port = listener.getsockname()[1]
    joined = threading.Event()
    completed = threading.Event()
    received = []
    server = threading.Thread(target=run_server, args=(listener, joined, completed, received))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Flood Control
host=127.0.0.1
port={port}
nickname=flood_test
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#flood
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")
    config.close()

    #
    # Act
    #
    environment = os.environ.copy()
    environment["LC_ALL"] = "C"
    client = subprocess.Popen([sys.argv[1], "--config", config.name], env=environment)
    try:
        window = wait_for_window("IRC Client - " + os.path.basename(config.name).removesuffix(".conf"))
        assert joined.wait(10)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
            check=True,
        )
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "450", "575", "click", "1"],
            check=True,
        )
        subprocess.run(
            ["xdotool", "type", "--delay", "0", "--clearmodifiers", "x" * 1800],
            check=True,
        )
        subprocess.run(["xdotool", "key", "Return"], check=True)
        finished = completed.wait(5)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)

    #
    # Assert
    #
    assert finished, f"the throttled chat burst did not complete: {received}"
    messages = [entry for entry in received if "PRIVMSG #flood" in entry[0]]
    assert len(messages) == 6
    assert messages[4][1] - messages[0][1] < 0.5
    assert messages[5][1] - messages[4][1] > 0.4
    pong_index = next(index for index, entry in enumerate(received) if entry[0].startswith("PONG "))
    sixth_index = next(
        index for index, entry in enumerate(received)
        if "PRIVMSG #flood" in entry[0] and entry == messages[5]
    )
    assert pong_index < sixth_index, "PONG was blocked behind throttled chat traffic"


if __name__ == "__main__":
    main()
