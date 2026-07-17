import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, wire, empty_history_sent, history_sent):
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
                wire.append(line)

                if "CAP LS" in line:
                    connection.sendall(
                        b":test CAP * LS :message-tags server-time batch draft/chathistory "
                        b"echo-message labeled-response\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 integration :Welcome\r\n")
                    connection.sendall(
                        b":test 005 integration CHATHISTORY=1000 MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                elif "CHATHISTORY TARGETS" in line:
                    connection.sendall(
                        b"@draft/chathistory-end :test BATCH +targets draft/chathistory-targets\r\n"
                    )
                    connection.sendall(
                        b"@batch=targets :test CHATHISTORY TARGETS bob 2026-07-14T01:00:00.000Z\r\n"
                    )
                    connection.sendall(b":test BATCH -targets\r\n")
                elif "CHATHISTORY LATEST emptyuser" in line:
                    connection.sendall(
                        b"@draft/chathistory-end :test BATCH +empty chathistory emptyuser\r\n"
                    )
                    connection.sendall(b":test BATCH -empty\r\n")
                    empty_history_sent.set()
                elif "CHATHISTORY LATEST bob timestamp=2026-07-13T00:00:00.000Z" in line:
                    connection.sendall(b":test BATCH +history chathistory bob\r\n")
                    connection.sendall(
                        b"@batch=history;time=2026-07-14T01:00:00.000Z;msgid=dm-1 "
                        b":bob!u@h PRIVMSG integration :missed direct message\r\n"
                    )
                    connection.sendall(b":test BATCH -history\r\n")
                    history_sent.set()
                elif "PRIVMSG bob :message to offline bob" in line:
                    connection.sendall(b":test 401 integration bob :No such nick\r\n")
                elif "PRIVMSG NickServ :REGISTER testpass" in line:
                    connection.sendall(
                        b":NickServ!service@test NOTICE integration :Account registered\r\n"
                    )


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
    wire = []
    empty_history_sent = threading.Event()
    history_sent = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(listener, wire, empty_history_sent, history_sent),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Direct Message Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=integration
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=1
0=emptyuser
""")
    config.close()
    with open(config.name) as original_config_file:
        original_profile = original_config_file.read()
    state_path = config.name + ".state"
    with open(state_path, "w") as state:
        state.write(f"""[servers/127.0.0.1_{listener.getsockname()[1]}_integration]
history_since=2026-07-13T00:00:00.000Z
""")
    screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    screenshot.close()
    empty_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    empty_screenshot.close()
    notice_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    notice_screenshot.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert empty_history_sent.wait(5)
        assert history_sent.wait(5)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "End"], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "575", "click", "1"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "message to offline bob"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        time.sleep(0.5)
        subprocess.run(["import", "-window", window, screenshot.name], check=True)
        transcript = subprocess.run(
            ["tesseract", screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout

        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
            check=True,
        )
        time.sleep(0.2)
        subprocess.run(["import", "-window", window, empty_screenshot.name], check=True)
        empty_transcript = subprocess.run(
            ["tesseract", empty_screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        with open(config.name) as saved_config_file:
            saved_profile = saved_config_file.read()
        with open(state_path) as saved_state_file:
            saved_state = saved_state_file.read()

        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "575", "click", "1"], check=True)
        subprocess.run(
            ["xdotool", "type", "--clearmodifiers", "/msg NickServ REGISTER testpass"],
            check=True,
        )
        subprocess.run(["xdotool", "key", "Return"], check=True)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and not any(
            "PRIVMSG NickServ :REGISTER testpass" in line for line in wire
        ):
            time.sleep(0.05)
        time.sleep(1)
        subprocess.run(["import", "-window", window, notice_screenshot.name], check=True)
        notice_transcript = subprocess.run(
            ["tesseract", notice_screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        os.unlink(state_path)
        os.unlink(screenshot.name)
        os.unlink(empty_screenshot.name)
        os.unlink(notice_screenshot.name)

    #
    # Assert
    #
    assert any("CHATHISTORY TARGETS" in line for line in wire)
    assert saved_profile == original_profile, (original_profile, saved_profile)
    assert "0=bob" in saved_state
    assert any(
        "CHATHISTORY LATEST bob timestamp=2026-07-13T00:00:00.000Z 1000" in line
        for line in wire
    )
    assert any("PRIVMSG bob :message to offline bob" in line for line in wire)
    assert "missed direct message" in transcript
    assert "message to offline bob" in transcript
    assert "account authentication may" in empty_transcript.lower(), empty_transcript
    assert "be required" in empty_transcript.lower(), empty_transcript
    assert "account registered" in notice_transcript.lower(), notice_transcript


if __name__ == "__main__":
    main()
