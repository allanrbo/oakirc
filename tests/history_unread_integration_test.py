import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, history_sent, connection_holder):
    connection, address = listener.accept()
    connection_holder["connection"] = connection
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
                        b":test CAP * LS :message-tags server-time batch draft/chathistory\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 unread_test :Welcome\r\n")
                    connection.sendall(
                        b":test 005 unread_test CHATHISTORY=100 MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                elif "CHATHISTORY TARGETS" in line:
                    connection.sendall(
                        b"@draft/chathistory-end :test BATCH +targets draft/chathistory-targets\r\n"
                    )
                    connection.sendall(b":test BATCH -targets\r\n")
                elif "JOIN #unreadhistory" in line:
                    connection.sendall(b":unread_test!u@h JOIN #unreadhistory\r\n")
                    connection.sendall(b":test 353 unread_test = #unreadhistory :unread_test alice\r\n")
                    connection.sendall(b":test 366 unread_test #unreadhistory :End\r\n")
                elif "CHATHISTORY LATEST #unreadhistory" in line:
                    connection.sendall(b":test BATCH +history chathistory #unreadhistory\r\n")
                    connection.sendall(
                        b"@batch=history;time=2026-07-17T19:00:00.000Z;msgid=historical "
                        b":alice!u@h PRIVMSG #unreadhistory :Historical baseline\r\n"
                    )
                    connection.sendall(b":test BATCH -history\r\n")
                    history_sent.set()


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


def capture_tree(window, screenshot, crop):
    subprocess.run(["import", "-window", window, screenshot], check=True)
    subprocess.run(
        [
            "convert", screenshot,
            "-crop", "230x150+0+20",
            "-resize", "300%",
            "-colorspace", "Gray",
            crop,
        ],
        check=True,
    )
    return subprocess.run(
        ["tesseract", crop, "stdout", "--psm", "6"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout


def main():
    if os.environ.get("OAKIRC_TEST_XVFB") != "1":
        os.environ["OAKIRC_TEST_XVFB"] = "1"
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
    history_sent = threading.Event()
    connection_holder = {}
    server = threading.Thread(target=run_server, args=(listener, history_sent, connection_holder))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Unread History Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=unread_test
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#unreadhistory
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")
    config.close()
    state_path = config.name + ".state"
    with open(state_path, "w"):
        pass
    paths = [tempfile.NamedTemporaryFile(suffix=".png", delete=False) for index in range(4)]
    for path in paths:
        path.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "OakIRC - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert history_sent.wait(5)
        time.sleep(0.5)
        historical_tree = capture_tree(window, paths[0].name, paths[1].name)

        connection_holder["connection"].sendall(
            b"@time=2026-07-17T19:01:00.000Z;msgid=live "
            b":alice!u@h PRIVMSG #unreadhistory :Live unread message\r\n"
        )
        time.sleep(0.5)
        live_tree = capture_tree(window, paths[2].name, paths[3].name)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        os.unlink(state_path)
        for path in paths:
            os.unlink(path.name)

    #
    # Assert
    #
    assert "unreadhistory" in historical_tree.lower(), historical_tree
    assert "[1]" not in historical_tree, historical_tree
    assert "unreadhistory" in live_tree.lower(), live_tree
    assert "[1]" in live_tree, live_tree


if __name__ == "__main__":
    main()
