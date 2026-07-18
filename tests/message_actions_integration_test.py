import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, wire, message_ready):
    connection, address = listener.accept()
    pending = b""
    registered = False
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
                        b":test CAP * LS :message-tags server-time echo-message\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 integration :Welcome\r\n")
                elif "JOIN #integration" in line:
                    connection.sendall(b":integration!u@h JOIN #integration\r\n")
                    connection.sendall(
                        b"@time=2026-07-17T12:00:00.000Z;msgid=original "
                        b":alice!u@h PRIVMSG #integration :right click message\r\n"
                    )
                    message_ready.set()


def wait_for_window(title):
    for attempt in range(100):
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--name", title],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.splitlines()[-1]
        time.sleep(0.1)
    raise RuntimeError("window did not appear: " + title)


def message_position(window, screenshot):
    subprocess.run(["import", "-window", window, screenshot], check=True)
    rows = subprocess.run(
        ["tesseract", screenshot, "stdout", "tsv"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout.splitlines()
    for row in rows[1:]:
        columns = row.split("\t")
        if len(columns) == 12 and columns[11].lower() == "click":
            return int(columns[6]) + int(columns[8]) // 2, int(columns[7]) + int(columns[9]) // 2
    raise RuntimeError("message text was not found")


def open_message_action(window, position, menu_keys, dialog_title, text):
    subprocess.run(["xdotool", "windowfocus", window], check=True)
    subprocess.run([
        "xdotool", "mousemove", "--window", window,
        str(position[0]), str(position[1]), "click", "3",
    ], check=True)
    for key in menu_keys:
        subprocess.run(["xdotool", "key", key], check=True)
    dialog = wait_for_window(dialog_title)
    subprocess.run(["xdotool", "windowfocus", dialog], check=True)
    subprocess.run(["xdotool", "type", "--clearmodifiers", text], check=True)
    subprocess.run(["xdotool", "key", "Return"], check=True)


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
    message_ready = threading.Event()
    server = threading.Thread(target=run_server, args=(listener, wire, message_ready))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Message Actions
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=integration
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
    screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    screenshot.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        window = wait_for_window("IRC Client - " + os.path.basename(config.name).removesuffix(".conf"))
        assert message_ready.wait(5)
        subprocess.run(["xdotool", "windowsize", window, "1000", "700"], check=True)
        subprocess.run([
            "xdotool", "mousemove", "--window", window, "100", "106", "click", "1",
        ], check=True)
        time.sleep(1)
        position = message_position(window, screenshot.name)
        open_message_action(
            window,
            position,
            ["Down", "Down", "Return"],
            "Add Reaction",
            "thumbsup",
        )
        time.sleep(0.5)
        position = message_position(window, screenshot.name)
        open_message_action(window, position, ["r"], "Reply", "context reply")
        time.sleep(1)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        if os.path.exists(config.name + ".state"):
            os.unlink(config.name + ".state")
        os.unlink(screenshot.name)

    #
    # Assert
    #
    assert any("@+reply=original PRIVMSG #integration :context reply" in line for line in wire)
    assert any(
        "@+draft/react=thumbsup;+reply=original TAGMSG #integration" in line
        for line in wire
    )


if __name__ == "__main__":
    main()
