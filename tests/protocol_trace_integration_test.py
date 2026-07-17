import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, ready, connection_holder):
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
                    connection.sendall(b":test CAP * LS :\r\n")
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 trace_test :Welcome\r\n")
                    for number in range(300):
                        connection.sendall(
                            f":test 372 trace_test :TRACE{number:03d}\r\n".encode()
                        )
                    connection.sendall(b":test 376 trace_test :End of MOTD\r\n")
                    ready.set()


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


def capture(window, path):
    subprocess.run(["import", "-window", window, path], check=True)
    transcript = subprocess.run(
        ["tesseract", path, "stdout", "--psm", "4"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    return transcript, {int(value) for value in re.findall(r"TRACE(\d{3})", transcript)}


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
    ready = threading.Event()
    connection_holder = {}
    server = threading.Thread(target=run_server, args=(listener, ready, connection_holder))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Trace Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=trace_test
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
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
        main_window = wait_for_window(
            "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        )
        assert ready.wait(5)
        time.sleep(0.5)
        subprocess.run(["xdotool", "windowfocus", main_window], check=True)
        subprocess.run(["xdotool", "key", "alt+s", "p"], check=True)
        trace_window = wait_for_window("Trace Test - Protocol Trace")
        time.sleep(0.5)

        subprocess.run(["xdotool", "windowfocus", trace_window], check=True)
        subprocess.run(["xdotool", "mousemove", "--window", trace_window, "450", "250", "click", "1"], check=True)
        subprocess.run(["xdotool", "click", "--repeat", "20", "--delay", "10", "4"], check=True)
        time.sleep(0.3)
        before_transcript, before = capture(trace_window, paths[0].name)

        connection_holder["connection"].sendall(b":test 372 trace_test :TRACE300\r\n")
        time.sleep(0.5)
        after_transcript, after = capture(trace_window, paths[1].name)

        subprocess.run(["xdotool", "click", "--repeat", "200", "--delay", "2", "5"], check=True)
        time.sleep(0.3)
        connection_holder["connection"].sendall(b":test 372 trace_test :BOTTOMFOLLOW\r\n")
        time.sleep(0.5)
        bottom_transcript, _ = capture(trace_window, paths[2].name)

        subprocess.run(["xdotool", "key", "Escape"], check=True)
        trace_closed = False
        for attempt in range(30):
            visible = subprocess.run(
                ["xdotool", "search", "--onlyvisible", "--name", "Trace Test - Protocol Trace"],
                capture_output=True,
            )
            if visible.returncode != 0:
                trace_closed = True
                break
            time.sleep(0.1)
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
    assert before, before_transcript
    assert before & after, after_transcript
    assert abs(max(before) - max(after)) <= 2, after_transcript
    assert 300 not in after, after_transcript
    assert "bottomfollow" in bottom_transcript.lower(), bottom_transcript
    assert trace_closed


if __name__ == "__main__":
    main()
