import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, wire, registered, joined, list_sent, pong_received):
    connection, address = listener.accept()
    registration_complete = False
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
                wire.append(line)
                if "CAP LS" in line:
                    connection.sendall(b":test CAP * LS :labeled-response\r\n")
                elif "CAP REQ" in line:
                    connection.sendall(b":test CAP * ACK :labeled-response\r\n")
                elif "CAP END" in line and not registration_complete:
                    registration_complete = True
                    connection.sendall(b":test 001 integration :Welcome\r\n")
                    registered.set()
                elif "LIST" in line:
                    rows = [":test 321 integration Channel :Users Name\r\n"]
                    for index in range(4000):
                        rows.append(
                            f":test 322 integration #channel-{index:04d} {index % 50 + 1} "
                            f":Generated channel {index}\r\n"
                        )
                    rows.extend([
                        ":test 322 integration #small 9 :Small channel\r\n",
                        ":test 322 integration #largest 100 :Largest channel\r\n",
                        ":test 322 integration #middle 12 :Middle channel\r\n",
                        ":test 323 integration :End of LIST\r\n",
                        "PING :channel-list-responsive\r\n",
                    ])
                    connection.sendall("".join(rows).encode())
                    list_sent.set()
                elif "PONG :channel-list-responsive" in line:
                    pong_received.set()
                elif "JOIN #largest" in line:
                    connection.sendall(b":integration!u@h JOIN #largest\r\n")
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
    raise RuntimeError("window did not appear: " + title)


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
    wire = []
    registered = threading.Event()
    joined = threading.Event()
    list_sent = threading.Event()
    pong_received = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(listener, wire, registered, joined, list_sent, pong_received),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Channel List Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=integration
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    config.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert registered.wait(5)
        time.sleep(0.5)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "Home", "ctrl+j"], check=True)
        dialog = wait_for_window("Join Channel - Channel List Test")
        subprocess.run(["xdotool", "key", "alt+l"], check=True)
        assert list_sent.wait(5)
        assert pong_received.wait(5), "the GUI did not process PING during the large channel list"
        time.sleep(0.4)
        subprocess.run(
            ["xdotool", "mousemove", "--window", dialog, "200", "71", "click", "1"],
            check=True,
        )
        time.sleep(0.6)
        subprocess.run(["xdotool", "click", "1"], check=True)
        time.sleep(0.2)
        subprocess.run(
            ["xdotool", "mousemove", "--window", dialog, "100", "95", "click", "--repeat", "2", "1"],
            check=True,
        )
        assert joined.wait(5), wire
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)

    #
    # Assert
    #
    assert any("LIST" in line for line in wire)
    assert sum("JOIN #largest" in line for line in wire) == 1


if __name__ == "__main__":
    main()
