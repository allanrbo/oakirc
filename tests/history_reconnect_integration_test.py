import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def send_registration(connection):
    connection.sendall(b":test 001 integration :Welcome\r\n")
    connection.sendall(
        b":test 005 integration CHATHISTORY=1000 MSGREFTYPES=msgid,timestamp :supported\r\n"
    )


def send_history(connection, batch, messages, end=False):
    tag = b"@draft/chathistory-end " if end else b""
    connection.sendall(tag + f":test BATCH +{batch} chathistory #integration\r\n".encode())
    for message_id, minute, text in messages:
        connection.sendall(
            f"@batch={batch};time=2026-07-13T10:{minute}:00.000Z;msgid={message_id} "
            f":alice!u@h PRIVMSG #integration :{text}\r\n".encode()
        )
    connection.sendall(f":test BATCH -{batch}\r\n".encode())


def serve_connection(listener, wire, connection_number, truncated):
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
                        b"labeled-response standard-replies\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    send_registration(connection)
                elif "CHATHISTORY TARGETS" in line:
                    connection.sendall(b"@draft/chathistory-end :test BATCH +targets draft/chathistory-targets\r\n")
                    connection.sendall(b":test BATCH -targets\r\n")
                elif "JOIN #integration" in line:
                    connection.sendall(b":integration!u@h JOIN #integration\r\n")
                    connection.sendall(b":test 353 integration = #integration :integration alice\r\n")
                    connection.sendall(b":test 366 integration #integration :End\r\n")
                elif "CHATHISTORY LATEST #integration" in line and connection_number == 1:
                    send_history(connection, "initial", [("boundary", "00", "retained boundary")])
                    time.sleep(0.2)
                    return
                elif "CHATHISTORY LATEST #integration" in line:
                    send_history(
                        connection,
                        "latest",
                        [("new-2", "02", "new message two"), ("new-3", "03", "new message three")],
                    )
                elif "CHATHISTORY BEFORE #integration msgid=new-2" in line:
                    if truncated:
                        send_history(connection, "older", [("new-1", "01", "new message one")], True)
                    else:
                        send_history(
                            connection,
                            "older",
                            [("boundary", "00", "retained boundary"), ("new-1", "01", "new message one")],
                        )


def run_server(listener, wire, truncated):
    serve_connection(listener, wire, 1, truncated)
    serve_connection(listener, wire, 2, truncated)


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


def run_case(executable, truncated):
    #
    # Arrange
    #
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(2)
    wire = []
    server = threading.Thread(target=run_server, args=(listener, wire, truncated))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=History Reconnect
host=127.0.0.1
port={listener.getsockname()[1]}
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
    state_path = config.name + ".state"
    with open(state_path, "w") as state:
        state.write(f"""[servers/127.0.0.1_{listener.getsockname()[1]}_integration]
history_since=2026-07-13T09:00:00.000Z
""")
    screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    screenshot.close()
    transcript_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    transcript_screenshot.close()
    unread_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    unread_screenshot.close()
    unread_crop = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    unread_crop.close()

    #
    # Act
    #
    client = subprocess.Popen([executable, "--config", config.name])
    try:
        window = wait_for_window("OakIRC - " + os.path.basename(config.name).removesuffix(".conf"))
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline and not any(
            "CHATHISTORY BEFORE #integration msgid=new-2" in line for line in wire
        ):
            time.sleep(0.05)
        time.sleep(1)
        subprocess.run(["import", "-window", window, unread_screenshot.name], check=True)
        subprocess.run(
            ["convert", unread_screenshot.name, "-crop", "230x150+0+20", unread_crop.name],
            check=True,
        )
        unread_tree = subprocess.run(
            ["tesseract", unread_crop.name, "stdout", "--psm", "6"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        subprocess.run(["xdotool", "windowsize", window, "1000", "700"], check=True)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
            check=True,
        )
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
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        os.unlink(state_path)
        os.unlink(screenshot.name)
        os.unlink(transcript_screenshot.name)
        os.unlink(unread_screenshot.name)
        os.unlink(unread_crop.name)

    #
    # Assert
    #
    latest = [line for line in wire if "CHATHISTORY LATEST #integration" in line]
    assert len(latest) == 2
    assert all("CHATHISTORY LATEST #integration * 1000" in line for line in latest)
    assert sum("CHATHISTORY BEFORE #integration msgid=new-2" in line for line in wire) == 1
    assert "[3]" in unread_tree, unread_tree
    assert "retained boundary" in transcript
    assert "new message one" in transcript
    assert "new message two" in transcript
    assert "new message three" in transcript
    if truncated:
        assert "no longer available" in transcript, transcript
    else:
        assert "no longer available" not in transcript


def main():
    if os.environ.get("OAKIRC_TEST_XVFB") != "1":
        os.environ["OAKIRC_TEST_XVFB"] = "1"
        os.execvp(
            "xvfb-run",
            ["xvfb-run", "-a", "--server-args=-screen 0 1280x800x24 -nolisten tcp", sys.executable] +
            sys.argv,
        )

    run_case(sys.argv[1], False)
    run_case(sys.argv[1], True)


if __name__ == "__main__":
    main()
