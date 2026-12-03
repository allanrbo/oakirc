import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(
        listener,
        wire,
        timings,
        targets_requested,
        targets_release,
        history_requested,
        history_release):
    connection, address = listener.accept()
    registered = False
    reply_lines = 0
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
                if ";+reply=old PRIVMSG #integration" in line:
                    reply_lines += 1
                    if reply_lines == 3:
                        time.sleep(0.05)
                        return
                command = line.split(" ", 1)[0]
                if command == "CAP" and "LS" in line:
                    timings["registration"] = time.monotonic()
                    connection.sendall(
                        b":test CAP * LS :message-tags server-time batch draft/chathistory "
                        b"draft/read-marker echo-message labeled-response standard-replies\r\n"
                    )
                elif command == "CAP" and "REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif command == "CAP" and "END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 integration :Welcome\r\n")
                    connection.sendall(
                        b":test 005 integration CHATHISTORY=100 MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                elif "CHATHISTORY TARGETS" in line:
                    connection.sendall(b":test BATCH +targets draft/chathistory-targets\r\n")
                    targets_requested.set()
                    targets_release.wait(5)
                    connection.sendall(b":test BATCH -targets\r\n")
                elif "JOIN #integration" in line:
                    connection.sendall(b":integration!u@h JOIN #integration\r\n")
                    connection.sendall(b":test 353 integration = #integration :integration alice bob\r\n")
                    connection.sendall(
                        b":test MARKREAD #integration timestamp=2026-07-12T01:01:00.000Z\r\n"
                    )
                    connection.sendall(b":test 366 integration #integration :End\r\n")
                elif "CHATHISTORY LATEST #integration" in line:
                    timings["history"] = time.monotonic()
                    history_requested.set()
                    history_release.wait(5)
                    connection.sendall(b":test BATCH +history chathistory #integration\r\n")
                    connection.sendall(
                        b"@batch=history;time=2026-07-12T01:01:00.000Z;msgid=old "
                        b":alice!u@h PRIVMSG #integration :history line\r\n"
                    )
                    connection.sendall(b":test BATCH -history\r\n")
                    connection.sendall(
                        b"@time=2026-07-12T10:02:00.000Z;msgid=live "
                        b":bob!u@h PRIVMSG #integration :live line\r"
                    )
                    time.sleep(0.05)
                    connection.sendall(b"\n")
                    connection.sendall(
                        b"@time=2026-07-12T10:03:00.000Z;msgid=reply;+reply=old "
                        b":bob!u@h PRIVMSG #integration :ordinary reply body\r\n"
                        b"@+draft/react=thumbsup;+reply=old :bob!u@h TAGMSG #integration\r\n"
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


def message_position(window, screenshot, word):
    subprocess.run(["import", "-window", window, screenshot], check=True)
    rows = subprocess.run(
        ["tesseract", screenshot, "stdout", "tsv"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.splitlines()
    for row in rows[1:]:
        columns = row.split("\t")
        if len(columns) == 12 and columns[11].lower() == word:
            return int(columns[6]) + int(columns[8]) // 2, int(columns[7]) + int(columns[9]) // 2
    raise RuntimeError("message text was not found")


def message_line_left(screenshot, word):
    rows = subprocess.run(
        ["tesseract", screenshot, "stdout", "tsv"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.splitlines()
    parsed = [row.split("\t") for row in rows[1:]]
    parsed = [columns for columns in parsed if len(columns) == 12]
    for columns in parsed:
        if columns[11].lower() != word:
            continue
        line = columns[1:5]
        return min(
            int(candidate[6])
            for candidate in parsed
            if candidate[1:5] == line and candidate[11].strip()
        )
    raise RuntimeError("message line was not found")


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
    port = listener.getsockname()[1]
    wire = []
    timings = {}
    targets_requested = threading.Event()
    targets_release = threading.Event()
    history_requested = threading.Event()
    history_release = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(
            listener,
            wire,
            timings,
            targets_requested,
            targets_release,
            history_requested,
            history_release,
        ),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Protocol Integration
host=127.0.0.1
port={port}
nickname=integration
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#integration
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")
    config.close()
    with open(config.name) as original_config_file:
        original_profile = original_config_file.read()
    state_path = config.name + ".state"
    with open(state_path, "w") as state:
        state.write(f"""[servers/127.0.0.1_{listener.getsockname()[1]}_integration]
history_since=2026-07-12T09:00:00.000Z
""")
    screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    screenshot.close()
    transcript_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    transcript_screenshot.close()
    console_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    console_screenshot.close()
    rejected_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    rejected_screenshot.close()

    #
    # Act
    #
    environment = os.environ.copy()
    environment["LC_ALL"] = "C"
    environment["TZ"] = "America/Los_Angeles"
    client = subprocess.Popen([sys.argv[1], "--config", config.name], env=environment)
    try:
        window = wait_for_window("OakIRC - " + os.path.basename(config.name).removesuffix(".conf"))
        assert targets_requested.wait(5)
        with open(state_path) as pending_state_file:
            pending_state = pending_state_file.read()
        targets_release.set()
        requested = history_requested.wait(10)
        subprocess.run(["xdotool", "windowfocus", window], check=True)

        # Try ordinary message input while the server console is still selected.
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "450", "575", "click", "1"],
            check=True,
        )
        subprocess.run(["xdotool", "type", "--clearmodifiers", "cannot send here"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        subprocess.run(["import", "-window", window, console_screenshot.name], check=True)
        console_transcript = subprocess.run(
            ["tesseract", console_screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        subprocess.run(["xdotool", "key", "ctrl+a", "BackSpace"], check=True)

        # Select the channel and continue with ordinary protocol interaction.
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
            check=True,
        )
        subprocess.run(["xdotool", "mousemove", "--window", window, "450", "575", "click", "1"], check=True)

        # Exercise the event loop while the server deliberately withholds history.
        started = time.monotonic()
        subprocess.run(["xdotool", "type", "--clearmodifiers", "responsive probe"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        deadline = time.monotonic() + 1.5
        while time.monotonic() < deadline and not any(
            "PRIVMSG #integration :responsive probe" in line for line in wire
        ):
            time.sleep(0.05)
        responsive_elapsed = time.monotonic() - started

        # Release history, clear the probe, and exercise normal outgoing IRC input.
        history_release.set()
        subprocess.run(["xdotool", "key", "ctrl+a", "BackSpace"], check=True)
        time.sleep(1)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "/me waves"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and not any(
            "PRIVMSG #integration :\x01ACTION waves\x01" in line for line in wire
        ):
            time.sleep(0.05)
        subprocess.run(["xdotool", "windowsize", window, "1000", "750"], check=True)
        time.sleep(1)
        subprocess.run(["import", "-window", window, screenshot.name], check=True)
        subprocess.run(
            ["convert", screenshot.name, "-resize", "300%", "-colorspace", "Gray", transcript_screenshot.name],
            check=True,
        )
        transcript = subprocess.run(
            ["tesseract", transcript_screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        reply_preview_left = message_line_left(screenshot.name, "to")
        reply_body_left = message_line_left(screenshot.name, "ordinary")

        # Use the message context menu to prepare a reply in the ordinary composer.
        position = message_position(window, screenshot.name, "history")
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run([
            "xdotool", "mousemove", "--window", window,
            str(position[0]), str(position[1]), "click", "3",
        ], check=True)
        subprocess.run(["xdotool", "key", "r"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "context reply"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and not any(
            ";+reply=old PRIVMSG #integration :context reply" in line for line in wire
        ):
            time.sleep(0.05)

        # Keep arbitrary plain-text reactions available from the same message menu.
        position = message_position(window, screenshot.name, "history")
        subprocess.run([
            "xdotool", "mousemove", "--window", window,
            str(position[0]), str(position[1]), "click", "3",
        ], check=True)
        subprocess.run(["xdotool", "key", "Down", "Down", "Return"], check=True)
        subprocess.run(
            ["xdotool", "type", "--clearmodifiers", "plain reaction"], check=True
        )
        subprocess.run(["xdotool", "key", "Return"], check=True)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and not any(
            "+draft/react=plain\\sreaction;+reply=old TAGMSG #integration" in line
            for line in wire
        ):
            time.sleep(0.05)

        reply_text = "r" * 400
        subprocess.run(
            ["xdotool", "type", "--clearmodifiers", "/reply old " + reply_text], check=True
        )
        subprocess.run(["xdotool", "key", "Return"], check=True)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline and sum(
            ";+reply=old PRIVMSG #integration" in line for line in wire
        ) < 2:
            time.sleep(0.05)

        rejected_notice = "SHOULD NOT APPEAR " + "x" * 480
        subprocess.run(
            ["xdotool", "type", "--clearmodifiers", "/notice #integration " + rejected_notice],
            check=True,
        )
        subprocess.run(["xdotool", "key", "Return"], check=True)
        time.sleep(0.3)
        subprocess.run(["import", "-window", window, rejected_screenshot.name], check=True)
        rejected_transcript = subprocess.run(
            ["tesseract", rejected_screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        with open(config.name) as saved_config:
            saved_profile = saved_config.read()
        with open(state_path) as saved_state_file:
            saved_state = saved_state_file.read()
    finally:
        targets_release.set()
        history_release.set()
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        os.unlink(state_path)
        os.unlink(screenshot.name)
        os.unlink(transcript_screenshot.name)
        os.unlink(console_screenshot.name)
        os.unlink(rejected_screenshot.name)

    #
    # Assert
    #
    assert requested
    assert "select a channel" in console_transcript.lower(), console_transcript
    assert any("PRIVMSG #integration :responsive probe" in line for line in wire)
    assert responsive_elapsed < 2
    assert any(line.startswith("CAP REQ :") and "draft/chathistory" in line for line in wire)
    assert any(line.startswith("CAP REQ :") and "draft/read-marker" in line for line in wire)
    assert any(
        "MARKREAD #integration timestamp=2026-07-12T10:02:00.000Z" in line
        for line in wire
    )
    assert any("CHATHISTORY TARGETS" in line for line in wire)
    assert "history_since=2026-07-12T09:00:00.000Z" in pending_state
    assert "history_since" not in saved_profile
    assert saved_profile == original_profile, (original_profile, saved_profile)
    assert "history_since=2026-07-12T09:00:00.000Z" not in saved_state
    assert "history_since=" in saved_state
    assert any("CHATHISTORY LATEST #integration" in line for line in wire)
    assert timings["history"] - timings["registration"] < 1
    assert any("PRIVMSG #integration :\x01ACTION waves\x01" in line for line in wire)
    assert any(
        "+draft/react=plain\\sreaction;+reply=old TAGMSG #integration" in line
        for line in wire
    )
    assert any(
        ";+reply=old PRIVMSG #integration :context reply" in line for line in wire
    )
    assert sum(";+reply=old PRIVMSG #integration" in line for line in wire) == 3
    assert not any("NOTICE #integration :SHOULD NOT APPEAR" in line for line in wire)
    assert "SHOULD NOT APPEAR" not in rejected_transcript
    assert "unconfirmed" in rejected_transcript.lower(), rejected_transcript
    assert "history line" in transcript
    assert "live line" in transcript
    assert "ordinary reply body" in transcript
    assert "reply to" in transcript.lower(), transcript
    assert reply_body_left > reply_preview_left
    assert "thumbsup bob" in " ".join(transcript.lower().split()), transcript
    assert "integration joined" not in transcript
    assert "saturday, july 11, 2026" in transcript.lower(), transcript
    assert "sunday, july 12, 2026" in transcript.lower(), transcript
    assert "[18:01]" in transcript
    assert "[03:02]" in transcript


if __name__ == "__main__":
    main()
