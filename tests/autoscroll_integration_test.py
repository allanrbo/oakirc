import datetime
import os
import pathlib
import re
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time


def send_history(connection):
    connection.sendall(b":test BATCH +history chathistory #autoscroll\r\n")
    started = datetime.datetime(2026, 1, 1, tzinfo=datetime.timezone.utc)
    for number in range(600):
        timestamp = (started + datetime.timedelta(minutes=number)).isoformat(timespec="milliseconds")
        connection.sendall(
            f"@batch=history;time={timestamp.replace('+00:00', 'Z')};msgid=a{number} "
            f":alice!u@h PRIVMSG #autoscroll :A{number}\r\n".encode()
        )
    connection.sendall(b":test BATCH -history\r\n")


def run_server(listener, connection_ready, history_sent, connection_holder):
    connection, address = listener.accept()
    connection_holder["connection"] = connection
    connection_ready.set()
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
                        b":test CAP * LS :message-tags server-time batch draft/chathistory "
                        b"labeled-response\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 scrolltest :Welcome\r\n")
                    connection.sendall(
                        b":test 005 scrolltest CHATHISTORY=1000 "
                        b"MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                    for number in range(200):
                        connection.sendall(f":test 372 scrolltest :SERVER{number}\r\n".encode())
                elif "JOIN #autoscroll" in line:
                    connection.sendall(b":scrolltest!u@h JOIN #autoscroll\r\n")
                    connection.sendall(
                        b":test 353 scrolltest = #autoscroll :scrolltest alice\r\n"
                    )
                    connection.sendall(b":test 366 scrolltest #autoscroll :End\r\n")
                elif "CHATHISTORY LATEST #autoscroll" in line:
                    send_history(connection)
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
    raise RuntimeError("client window did not appear")


def capture(window, path):
    subprocess.run(["import", "-window", window, str(path)], check=True)
    transcript = subprocess.run(
        ["tesseract", str(path), "stdout"], capture_output=True, text=True, check=True
    ).stdout
    messages = {int(value) for value in re.findall(r"[Aa](\d{2,3})", transcript)}
    return transcript, messages


def first_message(transcript):
    matches = re.findall(r"[Aa](\d{2,3})", transcript)
    return int(matches[0]) if matches else None


def visible_server_messages(transcript):
    return {int(value) for value in re.findall(r"SERVER(\d{1,3})", transcript)}


def scroll_up(window, clicks=20):
    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"],
        check=True,
    )
    subprocess.run(
        ["xdotool", "click", "--repeat", str(clicks), "--delay", "10", "4"],
        check=True,
    )
    time.sleep(0.3)


def select_channel(window):
    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
        check=True,
    )
    time.sleep(0.3)


def test_scroll_stability(window, connection, paths):
    #
    # Arrange
    #
    scroll_up(window, 12)
    server_before_transcript, _ = capture(window, paths[0])
    server_before = visible_server_messages(server_before_transcript)

    #
    # Act
    #
    connection.sendall(b":charlie!u@h JOIN #autoscroll\r\n:charlie!u@h PART #autoscroll\r\n")
    time.sleep(0.3)
    server_after_transcript, _ = capture(window, paths[1])
    server_after = visible_server_messages(server_after_transcript)

    select_channel(window)
    initial_transcript, initial = capture(window, paths[2])
    scroll_up(window)
    before_transcript, before = capture(window, paths[3])

    subprocess.run(["xdotool", "type", "--clearmodifiers", "forwarded input"], check=True)
    time.sleep(0.2)
    forwarded_transcript, forwarded = capture(window, paths[4])
    subprocess.run(["xdotool", "key", "ctrl+a", "BackSpace"], check=True)
    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"],
        check=True,
    )
    subprocess.run(["xdotool", "key", "shift+u"], check=True)
    subprocess.run(["xdotool", "type", "ppercase"], check=True)
    time.sleep(0.2)
    uppercase_transcript, _ = capture(window, paths[5])
    subprocess.run(["xdotool", "key", "ctrl+a", "BackSpace"], check=True)

    connection.sendall(
        b"@+typing=active :alice!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=active :bob!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=active :charlie!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=active :dana!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=active :erin!u@h TAGMSG #autoscroll\r\n"
    )
    time.sleep(0.3)
    typing_transcript, during = capture(window, paths[6])
    connection.sendall(
        b"@+typing=done :alice!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=done :bob!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=done :charlie!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=done :dana!u@h TAGMSG #autoscroll\r\n"
        b"@+typing=done :erin!u@h TAGMSG #autoscroll\r\n"
    )
    time.sleep(0.3)
    after_transcript, after = capture(window, paths[7])

    for width, height in ((950, 675), (900, 650), (850, 600)):
        subprocess.run(["xdotool", "windowsize", window, str(width), str(height)], check=True)
        time.sleep(0.1)
    time.sleep(0.5)
    resize_transcript, resized = capture(window, paths[8])

    focus_window = subprocess.Popen(
        ["xmessage", "-title", "Focus Test", "-buttons", "OK", "Focus Test"]
    )
    try:
        other_window = wait_for_window("Focus Test")
        subprocess.run(["xdotool", "windowfocus", other_window], check=True)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        time.sleep(0.4)
        activated_transcript, activated = capture(window, paths[9])
    finally:
        focus_window.terminate()
        focus_window.wait(timeout=5)

    #
    # Assert
    #
    assert initial and max(initial) > 580
    assert "forwarded input" in forwarded_transcript, forwarded_transcript
    assert "Uppercase" in uppercase_transcript, uppercase_transcript
    assert before & forwarded
    assert server_before and server_after
    assert server_before & server_after
    assert abs(max(server_before) - max(server_after)) <= 3, server_after_transcript
    assert before and max(before) < max(initial) - 10
    assert "and 4 others" in typing_transcript.lower(), typing_transcript
    assert before & during and abs(max(before) - max(during)) <= 3
    assert before & after and abs(max(before) - max(after)) <= 3
    assert resized and before & resized, resize_transcript
    before_first = first_message(before_transcript)
    resized_first = first_message(resize_transcript)
    assert before_first is not None and resized_first is not None
    assert abs(before_first - resized_first) <= 2, resize_transcript
    activated_first = first_message(activated_transcript)
    assert activated and activated_first is not None
    assert abs(resized_first - activated_first) <= 2, activated_transcript


def test_unread_markers(window, connection, config_path, paths):
    #
    # Arrange
    #
    select_channel(window)
    _, initial = capture(window, paths[0])
    scroll_up(window)
    before_transcript, before = capture(window, paths[1])
    with open(config_path) as saved_config:
        profile_before_read = saved_config.read()

    #
    # Act
    #
    connection.sendall(
        b"@time=2026-07-17T00:38:00.000Z;msgid=unread1 "
        b":alice!u@h PRIVMSG #autoscroll :UNREADTEST\r\n"
    )
    time.sleep(0.3)
    unread_transcript, unread = capture(window, paths[2])

    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"],
        check=True,
    )
    subprocess.run(["xdotool", "key", "ctrl+End"], check=True)
    time.sleep(0.3)
    subprocess.run(["xdotool", "click", "5"], check=True)
    time.sleep(0.2)
    subprocess.run(["xdotool", "click", "5"], check=True)
    time.sleep(0.2)
    subprocess.run(["xdotool", "key", "ctrl+End"], check=True)
    time.sleep(0.3)
    read_transcript, _ = capture(window, paths[3])
    with open(config_path) as saved_config:
        saved_profile = saved_config.read()

    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "100", "80", "click", "1"],
        check=True,
    )
    connection.sendall(
        b"@time=2026-07-17T00:39:00.000Z;msgid=selected1 "
        b":alice!u@h PRIVMSG #autoscroll :SELECTEDUNREAD\r\n"
    )
    time.sleep(0.2)
    select_channel(window)
    selected_transcript, selected = capture(window, paths[4])

    #
    # Assert
    #
    assert initial and max(initial) > 580
    assert before and max(before) < max(initial) - 10, before_transcript
    assert unread & before and abs(max(unread) - max(before)) <= 3, unread_transcript
    assert "unreadtest" in read_transcript.lower(), read_transcript
    assert saved_profile == profile_before_read
    assert "channel_reads" not in saved_profile and "query_reads" not in saved_profile
    assert 599 in selected, selected_transcript
    selected_text = selected_transcript.lower()
    assert "new messages" in selected_text, selected_transcript
    assert "selectedunread" in selected_text, selected_transcript
    assert selected_text.index("unreadtest") < selected_text.index("new messages")
    assert selected_text.index("new messages") < selected_text.index("selectedunread")


def test_send_from_scrollback(window, connection, paths):
    #
    # Arrange
    #
    select_channel(window)
    scroll_up(window)
    before_transcript, before = capture(window, paths[0])

    #
    # Act
    #
    subprocess.run(["xdotool", "type", "--clearmodifiers", "sent from scrollback"], check=True)
    subprocess.run(["xdotool", "key", "Return"], check=True)
    time.sleep(0.4)
    after_transcript, after = capture(window, paths[1])

    #
    # Assert
    #
    assert before and max(before) < 599, before_transcript
    assert 599 in after, after_transcript
    assert "sent from scrollback" in after_transcript.lower(), after_transcript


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
    scenario = sys.argv[2]
    temporary = tempfile.TemporaryDirectory()
    root = pathlib.Path(temporary.name)
    paths = [root / f"capture-{index}.png" for index in range(10)]
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    connection_ready = threading.Event()
    history_sent = threading.Event()
    connection_holder = {}
    server = threading.Thread(
        target=run_server,
        args=(listener, connection_ready, history_sent, connection_holder),
    )
    server.start()

    config_path = root / "autoscroll.conf"
    with open(config_path, "w") as config:
        config.write(f"""[servers]
count=1
[servers/0]
name=Autoscroll Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=scrolltest
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#autoscroll
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", str(config_path)])
    try:
        title = "IRC Client - autoscroll"
        window = wait_for_window(title)
        assert connection_ready.wait(5)
        assert history_sent.wait(5)
        time.sleep(0.8)
        subprocess.run(["xdotool", "windowsize", window, "1000", "700"], check=True)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        if scenario == "stability":
            test_scroll_stability(window, connection_holder["connection"], paths)
        elif scenario == "unread":
            test_unread_markers(
                window, connection_holder["connection"], config_path, paths
            )
        elif scenario == "send":
            test_send_from_scrollback(window, connection_holder["connection"], paths)
        else:
            raise RuntimeError("unknown autoscroll scenario: " + scenario)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        temporary.cleanup()


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, lambda signum, frame: sys.exit(1))
    main()
