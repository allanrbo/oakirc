import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, wire, joined, topic_denied, topic_changed):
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
                    connection.sendall(b":test CAP * LS :batch labeled-response\r\n")
                elif "CAP REQ" in line:
                    connection.sendall(b":test CAP * ACK :labeled-response\r\n")
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 topic_test :Welcome\r\n")
                elif "JOIN #topic" in line:
                    connection.sendall(b":topic_test!u@h JOIN #topic\r\n")
                    connection.sendall(
                        b":test 332 topic_test #topic :Initial channel topic with enough detail "
                        b"to require a wrapped full topic view, including the final words visible\r\n"
                    )
                    connection.sendall(b":test 353 topic_test = #topic :topic_test\r\n")
                    connection.sendall(b":test 366 topic_test #topic :End\r\n")
                    joined.set()
                elif "TOPIC #topic :Denied channel topic" in line:
                    label = line.split(" ", 1)[0]
                    connection.sendall(
                        f"{label} :test 482 topic_test #topic :You're not a channel operator\r\n".encode()
                    )
                    topic_denied.set()
                elif "TOPIC #topic :Updated channel topic" in line:
                    connection.sendall(b":topic_test!u@h TOPIC #topic :Updated channel topic\r\n")
                    topic_changed.set()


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


def capture_topic(window, screenshot, crop):
    subprocess.run(["import", "-window", window, screenshot], check=True)
    subprocess.run(["convert", screenshot, "-crop", "800x65+150+25", crop], check=True)
    return subprocess.run(
        ["tesseract", crop, "stdout", "--psm", "6"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout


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
    joined = threading.Event()
    topic_denied = threading.Event()
    topic_changed = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(listener, wire, joined, topic_denied, topic_changed),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Topic Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=topic_test
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#topic
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")
    config.close()
    paths = [tempfile.NamedTemporaryFile(suffix=".png", delete=False) for index in range(6)]
    for path in paths:
        path.close()

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        assert joined.wait(5)
        time.sleep(0.5)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"], check=True)
        time.sleep(0.3)
        initial_topic = capture_topic(window, paths[0].name, paths[1].name)

        subprocess.run(["xdotool", "key", "alt+v"], check=True)
        topic_window = wait_for_window("Channel Topic")
        subprocess.run(["import", "-window", topic_window, paths[5].name], check=True)
        viewed_topic = subprocess.run(
            ["tesseract", paths[5].name, "stdout", "--psm", "6"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        subprocess.run(["xdotool", "key", "Escape"], check=True)
        time.sleep(0.2)

        subprocess.run(["xdotool", "key", "alt+c"], check=True)
        wait_for_window("Change Topic")
        subprocess.run(["xdotool", "key", "ctrl+a"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "Denied channel topic"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        assert topic_denied.wait(5), wire
        time.sleep(0.3)
        visible_windows = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--pid", str(client.pid), "--class", ".*"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout.splitlines()
        topic_error = ""
        for visible_window in visible_windows:
            captured = subprocess.run(
                ["import", "-window", visible_window, paths[4].name],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            if captured.returncode != 0:
                continue
            topic_error += subprocess.run(
                ["tesseract", paths[4].name, "stdout", "--psm", "6"],
                capture_output=True,
                text=True,
                check=True,
            ).stdout
        subprocess.run(["xdotool", "key", "Return"], check=True)
        time.sleep(0.2)

        subprocess.run(["xdotool", "key", "alt+c"], check=True)
        wait_for_window("Change Topic")
        subprocess.run(["xdotool", "key", "ctrl+a"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "Updated channel topic"], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        assert topic_changed.wait(5), wire
        time.sleep(0.3)
        updated_topic = capture_topic(window, paths[2].name, paths[3].name)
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
    assert "initial channel topic" in initial_topic.lower(), initial_topic
    assert "final words visible" in viewed_topic.lower(), viewed_topic
    assert "not a channel operator" in topic_error.lower(), (topic_error, wire)
    assert any("TOPIC #topic :Updated channel topic" in line for line in wire)
    assert "updated channel topic" in updated_topic.lower(), updated_topic


if __name__ == "__main__":
    main()
