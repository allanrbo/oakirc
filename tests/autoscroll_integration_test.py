import datetime
import os
import re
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
                        b":test CAP * LS :message-tags server-time batch draft/chathistory labeled-response\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 scrolltest :Welcome\r\n")
                    connection.sendall(
                        b":test 005 scrolltest CHATHISTORY=1000 MSGREFTYPES=msgid,timestamp :supported\r\n"
                    )
                    for number in range(200):
                        connection.sendall(
                            f":test 372 scrolltest :SERVER{number}\r\n".encode()
                        )
                elif "JOIN #autoscroll" in line:
                    connection.sendall(b":scrolltest!u@h JOIN #autoscroll\r\n")
                    connection.sendall(b":test 353 scrolltest = #autoscroll :scrolltest alice\r\n")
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
    subprocess.run(["import", "-window", window, path], check=True)
    transcript = subprocess.run(
        ["tesseract", path, "stdout"], capture_output=True, text=True, check=True
    ).stdout
    messages = {int(value) for value in re.findall(r"[Aa](\d{2,3})", transcript)}
    return transcript, messages


def first_message(transcript):
    matches = re.findall(r"[Aa](\d{2,3})", transcript)
    return int(matches[0]) if matches else None


def visible_server_messages(transcript):
    return {int(value) for value in re.findall(r"SERVER(\d{1,3})", transcript)}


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
    connection_ready = threading.Event()
    history_sent = threading.Event()
    connection_holder = {}
    server = threading.Thread(
        target=run_server,
        args=(listener, connection_ready, history_sent, connection_holder),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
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
    config.close()
    paths = [tempfile.NamedTemporaryFile(suffix=".png", delete=False) for index in range(17)]
    for path in paths:
        path.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    focus_window = None
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert connection_ready.wait(5)
        assert history_sent.wait(5)
        time.sleep(1)
        subprocess.run(["xdotool", "windowsize", window, "1000", "700"], check=True)
        subprocess.run(["xdotool", "windowfocus", window], check=True)

        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)
        subprocess.run(["xdotool", "click", "--repeat", "12", "--delay", "10", "4"], check=True)
        time.sleep(0.3)
        server_before_transcript, _ = capture(window, paths[6].name)
        server_before = visible_server_messages(server_before_transcript)
        connection_holder["connection"].sendall(
            b":charlie!u@h JOIN #autoscroll\r\n:charlie!u@h PART #autoscroll\r\n"
        )
        time.sleep(0.3)
        server_after_transcript, _ = capture(window, paths[7].name)
        server_after = visible_server_messages(server_after_transcript)

        subprocess.run(["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"], check=True)
        time.sleep(0.3)
        initial_transcript, initial = capture(window, paths[0].name)

        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)
        subprocess.run(["xdotool", "click", "--repeat", "20", "--delay", "10", "4"], check=True)
        time.sleep(0.3)
        before_transcript, before = capture(window, paths[1].name)

        subprocess.run(["xdotool", "type", "--clearmodifiers", "forwarded input"], check=True)
        time.sleep(0.2)
        forwarded_transcript, forwarded = capture(window, paths[9].name)
        subprocess.run(["xdotool", "key", "ctrl+a", "BackSpace"], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)

        subprocess.run(["xdotool", "key", "shift+u"], check=True)
        subprocess.run(["xdotool", "type", "ppercase"], check=True)
        time.sleep(0.2)
        uppercase_transcript, _ = capture(window, paths[14].name)
        subprocess.run(["xdotool", "key", "ctrl+a", "BackSpace"], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)

        connection_holder["connection"].sendall(b"@+typing=active :alice!u@h TAGMSG #autoscroll\r\n")
        time.sleep(0.3)
        typing_transcript, during = capture(window, paths[2].name)
        connection_holder["connection"].sendall(
            b"@+typing=active :bob!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=active :charlie!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=active :dana!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=active :erin!u@h TAGMSG #autoscroll\r\n"
        )
        time.sleep(0.3)
        multiple_typing_transcript, multiple_during = capture(window, paths[8].name)
        connection_holder["connection"].sendall(
            b"@+typing=done :alice!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=done :bob!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=done :charlie!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=done :dana!u@h TAGMSG #autoscroll\r\n"
            b"@+typing=done :erin!u@h TAGMSG #autoscroll\r\n"
        )
        time.sleep(0.3)
        after_transcript, after = capture(window, paths[3].name)

        for width, height in ((950, 675), (900, 650), (850, 600)):
            subprocess.run(
                ["xdotool", "windowsize", window, str(width), str(height)],
                check=True,
            )
            time.sleep(0.1)
        time.sleep(0.8)
        resize_transcript, resized = capture(window, paths[4].name)

        focus_window = subprocess.Popen(["xmessage", "-title", "Focus Test", "-buttons", "OK", "Focus Test"])
        other_window = wait_for_window("Focus Test")
        subprocess.run(["xdotool", "windowfocus", other_window], check=True)
        time.sleep(0.2)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        time.sleep(0.5)
        activated_transcript, activated = capture(window, paths[5].name)
        with open(config.name) as saved_config:
            profile_before_read = saved_config.read()

        connection_holder["connection"].sendall(
            b"@time=2026-07-17T00:38:00.000Z;msgid=unread1 "
            b":alice!u@h PRIVMSG #autoscroll :UNREADTEST\r\n"
        )
        time.sleep(0.3)
        unread_transcript, unread = capture(window, paths[10].name)

        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)
        subprocess.run(["xdotool", "key", "ctrl+End"], check=True)
        time.sleep(0.3)
        subprocess.run(["xdotool", "click", "5"], check=True)
        time.sleep(0.3)
        subprocess.run(["xdotool", "click", "5"], check=True)
        time.sleep(0.3)
        subprocess.run(["xdotool", "key", "ctrl+End"], check=True)
        time.sleep(0.3)
        read_transcript, _ = capture(window, paths[11].name)
        with open(config.name) as saved_config:
            saved_profile = saved_config.read()

        subprocess.run(["xdotool", "windowsize", window, "1000", "700"], check=True)
        time.sleep(0.5)
        bottom_resize_transcript, _ = capture(window, paths[12].name)

        subprocess.run(["xdotool", "mousemove", "--window", window, "100", "80", "click", "1"], check=True)
        time.sleep(0.2)
        connection_holder["connection"].sendall(
            b"@time=2026-07-17T00:39:00.000Z;msgid=selected1 "
            b":alice!u@h PRIVMSG #autoscroll :SELECTEDUNREAD\r\n"
        )
        time.sleep(0.2)
        subprocess.run(["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"], check=True)
        time.sleep(0.5)
        selected_unread_transcript, selected_unread = capture(window, paths[13].name)

        subprocess.run(["xdotool", "mousemove", "--window", window, "500", "300", "click", "1"], check=True)
        subprocess.run(["xdotool", "click", "--repeat", "20", "--delay", "10", "4"], check=True)
        time.sleep(0.3)
        before_send_transcript, before_send = capture(window, paths[15].name)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "sent from scrollback"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        time.sleep(0.5)
        after_send_transcript, after_send = capture(window, paths[16].name)
    finally:
        if focus_window is not None:
            focus_window.terminate()
            focus_window.wait(timeout=5)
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
    assert initial and max(initial) > 580
    assert "forwarded input" in forwarded_transcript, forwarded_transcript
    assert "Uppercase" in uppercase_transcript, uppercase_transcript
    assert before & forwarded
    assert server_before, server_before_transcript
    assert server_after, server_after_transcript
    assert server_before & server_after, server_after_transcript
    assert abs(max(server_before) - max(server_after)) <= 3, server_after_transcript
    assert before and max(before) < max(initial) - 10
    assert "alice is typ" in typing_transcript.lower(), typing_transcript
    assert "and 4 others" in multiple_typing_transcript.lower(), multiple_typing_transcript
    assert before & multiple_during
    assert before & during
    assert abs(max(before) - max(during)) <= 3
    assert before & after
    assert abs(max(before) - max(after)) <= 3
    assert resized, resize_transcript
    assert before & resized, resize_transcript
    before_first = first_message(before_transcript)
    resized_first = first_message(resize_transcript)
    assert before_first is not None, before_transcript
    assert resized_first is not None, resize_transcript
    assert abs(before_first - resized_first) <= 2, resize_transcript
    assert activated, activated_transcript
    activated_first = first_message(activated_transcript)
    assert activated_first is not None, activated_transcript
    assert abs(resized_first - activated_first) <= 2, activated_transcript
    assert unread & activated
    assert abs(max(unread) - max(activated)) <= 3, unread_transcript
    assert "unreadtest" in read_transcript.lower(), read_transcript
    assert saved_profile == profile_before_read
    assert "channel_reads" not in saved_profile
    assert "query_reads" not in saved_profile
    assert "unreadtest" in bottom_resize_transcript.lower(), bottom_resize_transcript
    assert 599 in selected_unread, selected_unread_transcript
    selected_unread_text = selected_unread_transcript.lower()
    assert "new messages" in selected_unread_text, selected_unread_transcript
    assert "selectedunread" in selected_unread_text, selected_unread_transcript
    assert selected_unread_text.index("unreadtest") < selected_unread_text.index("new messages")
    assert selected_unread_text.index("new messages") < selected_unread_text.index("selectedunread")
    assert before_send and max(before_send) < 599, before_send_transcript
    assert 599 in after_send, after_send_transcript
    assert "sent from scrollback" in after_send_transcript.lower(), after_send_transcript


if __name__ == "__main__":
    main()
