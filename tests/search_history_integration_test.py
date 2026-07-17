import datetime
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def send_message(connection, batch, minute, message_id, text):
    timestamp = datetime.datetime(
        2026, 1, 1, 12, minute, tzinfo=datetime.timezone.utc
    ).isoformat(timespec="milliseconds").replace("+00:00", "Z")
    connection.sendall(
        f"@batch={batch};time={timestamp};msgid={message_id} "
        f":alice!u@h PRIVMSG #search :{text}\r\n".encode()
    )


def run_server(listener, initial_sent, older_requested, received):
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
                received.append(line)
                if "CAP LS" in line:
                    connection.sendall(
                        b":test CAP * LS :message-tags server-time batch draft/chathistory "
                        b"labeled-response\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 searchtest :Welcome\r\n")
                    connection.sendall(
                        b":test 005 searchtest CHATHISTORY=1000 "
                        b"MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                elif "JOIN #search" in line:
                    connection.sendall(b":searchtest!u@h JOIN #search\r\n")
                    connection.sendall(b":test 353 searchtest = #search :searchtest alice\r\n")
                    connection.sendall(b":test 366 searchtest #search :End\r\n")
                elif "CHATHISTORY LATEST #search" in line:
                    connection.sendall(b":test BATCH +latest chathistory #search\r\n")
                    send_message(connection, "latest", 2, "recent", "recent line")
                    connection.sendall(b":test BATCH -latest\r\n")
                    initial_sent.set()
                elif "CHATHISTORY BEFORE #search" in line:
                    older_requested.set()
                    connection.sendall(
                        b"@draft/chathistory-end :test BATCH +older chathistory #search\r\n"
                    )
                    send_message(connection, "older", 0, "older-one", "buried needle MATCHONE")
                    send_message(connection, "older", 1, "older-two", "buried needle MATCHTWO")
                    connection.sendall(b":test BATCH -older\r\n")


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
    raise RuntimeError(f"window did not appear: {title}")


def capture_text(window, path):
    subprocess.run(["import", "-window", window, path], check=True)
    return subprocess.run(
        ["tesseract", path, "stdout"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.upper()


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
    initial_sent = threading.Event()
    older_requested = threading.Event()
    received = []
    server = threading.Thread(
        target=run_server,
        args=(listener, initial_sent, older_requested, received),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Search History
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=searchtest
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#search
[servers/0/channels/0]
joined=1
[servers/0/channel_reads]
[servers/0/queries]
count=0
""")
    config.close()
    paths = [tempfile.NamedTemporaryFile(suffix=".png", delete=False) for index in range(3)]
    for path in paths:
        path.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert initial_sent.wait(5)
        time.sleep(1)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"], check=True)
        subprocess.run(["xdotool", "key", "shift+F3"], check=True)

        find = wait_for_window("^Find in Buffer$")
        subprocess.run(["xdotool", "windowfocus", find], check=True)
        subprocess.run(["xdotool", "type", "buried needle"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        prompt = wait_for_window("^Find$")
        subprocess.run(["xdotool", "windowfocus", prompt], check=True)
        subprocess.run(["xdotool", "key", "alt+y"], check=True)
        assert older_requested.wait(5), received
        time.sleep(1)
        newest_match = capture_text(window, paths[0].name)

        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "shift+F3"], check=True)
        time.sleep(0.5)
        previous_match = capture_text(window, paths[1].name)

        subprocess.run(["xdotool", "key", "F3"], check=True)
        time.sleep(0.5)
        next_match = capture_text(window, paths[2].name)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        for path in paths:
            os.unlink(path.name)

    #
    # Assert
    #
    assert "MATCHTWO" in newest_match, newest_match
    assert "MATCHONE" in previous_match, previous_match
    assert "MATCHTWO" in next_match, next_match


if __name__ == "__main__":
    main()
