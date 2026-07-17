import datetime
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time


def send_history(connection, batch, first, last):
    connection.sendall(f":test BATCH +{batch} chathistory #scrollback\r\n".encode())
    started = datetime.datetime(2026, 1, 1, tzinfo=datetime.timezone.utc)
    for number in range(first, last):
        timestamp = (started + datetime.timedelta(minutes=number)).isoformat(timespec="milliseconds")
        connection.sendall(
            f"@batch={batch};time={timestamp.replace('+00:00', 'Z')};msgid=m{number} "
            f":alice!u@h PRIVMSG #scrollback :W{number}\r\n".encode()
        )
    connection.sendall(f":test BATCH -{batch}\r\n".encode())


def run_server(listener, initial_sent, older_requested, older_release):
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
                    connection.sendall(
                        b":test CAP * LS :message-tags server-time batch draft/chathistory labeled-response\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 windowtest :Welcome\r\n")
                    connection.sendall(
                        b":test 005 windowtest CHATHISTORY=1000 MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                elif "JOIN #scrollback" in line:
                    connection.sendall(b":windowtest!u@h JOIN #scrollback\r\n")
                    connection.sendall(b":test 353 windowtest = #scrollback :windowtest alice\r\n")
                    connection.sendall(b":test 366 windowtest #scrollback :End\r\n")
                elif "CHATHISTORY LATEST #scrollback" in line:
                    send_history(connection, "latest", 1000, 2000)
                    initial_sent.set()
                elif "CHATHISTORY BEFORE #scrollback" in line:
                    older_requested.set()
                    older_release.wait(5)
                    send_history(connection, "older", 0, 1000)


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


def capture_messages(window, path):
    subprocess.run(["import", "-window", window, path], check=True)
    transcript = subprocess.run(
        ["tesseract", path, "stdout", "--psm", "4"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    return {int(value) for value in re.findall(r"[Ww](\d{3,4})", transcript)}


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
    older_release = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(listener, initial_sent, older_requested, older_release),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Scrollback Window
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=windowtest
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#scrollback
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")
    config.close()
    before_path = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    before_path.close()
    after_path = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    after_path.close()
    newest_path = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    newest_path.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert initial_sent.wait(5)
        time.sleep(1)
        subprocess.run(["xdotool", "windowsize", window, "1000", "700"], check=True)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"], check=True)
        time.sleep(0.2)
        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)

        # Scroll through every older in-memory window until the client asks the server.
        for step in range(40):
            subprocess.run(["xdotool", "click", "--repeat", "20", "--delay", "5", "4"], check=True)
            if older_requested.wait(0.05):
                break
        before = capture_messages(window, before_path.name)

        # Release the older page and retain the current viewport across its insertion.
        older_release.set()
        time.sleep(1)
        after = capture_messages(window, after_path.name)

        # Traverse newer in-memory windows without another network request.
        for step in range(20):
            subprocess.run(["xdotool", "click", "--repeat", "40", "--delay", "5", "5"], check=True)
            time.sleep(0.05)
        for step in range(50):
            subprocess.run(["xdotool", "click", "5"], check=True)
            time.sleep(0.03)

        # Rapidly shrink a bottom-positioned transcript without repairing it afterward.
        for height in range(700, 579, -4):
            subprocess.run(["xdotool", "windowsize", window, "1000", str(height)], check=True)
        time.sleep(0.5)
        newest = capture_messages(window, newest_path.name)
    finally:
        older_release.set()
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        os.unlink(before_path.name)
        os.unlink(after_path.name)
        os.unlink(newest_path.name)

    #
    # Assert
    #
    assert older_requested.is_set()
    assert before
    assert after
    assert before & after
    assert max(after) < 1500
    assert newest
    assert 1999 in newest, sorted(newest)


if __name__ == "__main__":
    main()
