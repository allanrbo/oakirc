import json
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import threading
import time


def serve_connection(connection, message_sent):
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
                    connection.sendall(b":test CAP * LS :message-tags\r\n")
                elif "CAP REQ" in line:
                    connection.sendall(b":test CAP * ACK :message-tags\r\n")
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 local_test :Welcome\r\n")
                elif "JOIN #local-history" in line:
                    connection.sendall(b":local_test!user@host JOIN #local-history\r\n")
                    connection.sendall(
                        b":test 353 local_test = #local-history :local_test bob\r\n"
                    )
                    connection.sendall(
                        b":test 366 local_test #local-history :End of NAMES\r\n"
                    )
                    connection.sendall(
                        b"@time=2026-07-17T12:00:00.000Z;msgid=local-history-1 "
                        b":bob!user@host PRIVMSG #local-history :LOCAL HISTORY RESTART MESSAGE\r\n"
                    )
                    message_sent.set()


def run_server(listener, message_events):
    for message_sent in message_events:
        connection, address = listener.accept()
        serve_connection(connection, message_sent)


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


def launch_client(executable, config, environment):
    client = subprocess.Popen([executable, "--config", config], env=environment)
    title = "OakIRC - " + os.path.basename(config).removesuffix(".conf")
    return client, wait_for_window(title)


def capture_channel(window, screenshot):
    subprocess.run(["xdotool", "windowfocus", window], check=True)
    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
        check=True,
    )
    time.sleep(0.4)
    subprocess.run(["import", "-window", window, screenshot], check=True)
    return subprocess.run(
        ["tesseract", screenshot, "stdout"],
        capture_output=True,
        text=True,
        check=True,
    ).stdout


def write_config(path, port, enabled, connect):
    with open(path, "w") as config:
        config.write(f"""local_history={1 if enabled else 0}
[servers]
count=1
[servers/0]
name=Local History Test
host=127.0.0.1
port={port}
nickname=local_test
account=
tls=0
verify_tls=1
desired_connected={1 if connect else 0}
[servers/0/channels]
count=1
0=#local-history
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")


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
    listener.listen(2)
    port = listener.getsockname()[1]
    message_events = [threading.Event(), threading.Event()]
    server = threading.Thread(target=run_server, args=(listener, message_events))
    server.start()

    temporary = tempfile.TemporaryDirectory()
    root = pathlib.Path(temporary.name)
    data_root = root / "data"
    enabled_config = root / "enabled.conf"
    disabled_config = root / "disabled.conf"
    isolated_config = root / "isolated.conf"
    write_config(enabled_config, port, True, True)
    write_config(disabled_config, port, False, False)
    write_config(isolated_config, port, True, False)
    enabled_screenshot = root / "enabled.png"
    disabled_screenshot = root / "disabled.png"
    isolated_screenshot = root / "isolated.png"
    preferences_screenshot = root / "preferences.png"
    environment = os.environ.copy()
    environment["LC_ALL"] = "C"
    environment["XDG_DATA_HOME"] = str(data_root)

    #
    # Act
    #
    first_client, first_window = launch_client(sys.argv[1], str(enabled_config), environment)
    try:
        assert message_events[0].wait(5)
        time.sleep(0.3)
    finally:
        first_client.terminate()
        first_client.wait(timeout=5)

    history_files = list(data_root.rglob("*.jsonl"))
    assert len(history_files) == 1, history_files
    os.truncate(history_files[0], 111 * 1024 * 1024)
    with open(history_files[0], "r+b") as oversized_history:
        oversized_history.seek(-1, os.SEEK_END)
        oversized_history.write(b"\n")

    second_started = time.monotonic()
    second_client, second_window = launch_client(sys.argv[1], str(enabled_config), environment)
    second_startup_elapsed = time.monotonic() - second_started
    try:
        assert message_events[1].wait(5)
        time.sleep(0.3)
        enabled_transcript = capture_channel(second_window, str(enabled_screenshot))
    finally:
        second_client.terminate()
        second_client.wait(timeout=5)

    server.join(timeout=5)
    listener.close()
    disabled_client, disabled_window = launch_client(sys.argv[1], str(disabled_config), environment)
    try:
        disabled_transcript = capture_channel(disabled_window, str(disabled_screenshot))
        subprocess.run(["xdotool", "windowfocus", disabled_window], check=True)
        subprocess.run(["xdotool", "key", "alt+e"], check=True)
        time.sleep(0.2)
        subprocess.run(["xdotool", "key", "End", "Return"], check=True)
        preferences_window = wait_for_window("Preferences")
        time.sleep(1)
        subprocess.run(
            ["import", "-window", preferences_window, str(preferences_screenshot)], check=True
        )
        preferences_text = subprocess.run(
            ["tesseract", str(preferences_screenshot), "stdout", "--psm", "6"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
    finally:
        disabled_client.terminate()
        disabled_client.wait(timeout=5)

    isolated_client, isolated_window = launch_client(sys.argv[1], str(isolated_config), environment)
    try:
        isolated_transcript = capture_channel(isolated_window, str(isolated_screenshot))
    finally:
        isolated_client.terminate()
        isolated_client.wait(timeout=5)

    history_files = list(data_root.rglob("*.jsonl"))
    records = []
    if len(history_files) == 1:
        with open(history_files[0]) as history:
            records = [json.loads(line) for line in history if line.strip()]

    #
    # Assert
    #
    assert not server.is_alive()
    assert second_startup_elapsed < 2, second_startup_elapsed
    assert "local history restart message" in enabled_transcript.lower(), enabled_transcript
    assert "local history restart message" not in disabled_transcript.lower(), disabled_transcript
    assert "local history restart message" not in isolated_transcript.lower(), isolated_transcript
    assert "store channel and direct-message history locally" in preferences_text.lower(), preferences_text
    assert len(history_files) == 1, history_files
    assert history_files[0].is_relative_to(data_root)
    assert any(part.startswith("profile_") for part in history_files[0].parts)
    assert "server_127.0.0.1_" + str(port) in history_files[0].parts
    assert "identity_local_test" in history_files[0].parts
    assert history_files[0].name == "target_#local-history.jsonl"
    assert len(records) == 1, records
    assert records[0]["message_id"] == "local-history-1"
    assert records[0]["text"] == "LOCAL HISTORY RESTART MESSAGE"
    temporary.cleanup()


if __name__ == "__main__":
    main()
