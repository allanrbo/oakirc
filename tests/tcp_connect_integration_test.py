import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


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


def remove_profile(config_path):
    os.unlink(config_path)
    if os.path.exists(config_path + ".state"):
        os.unlink(config_path + ".state")


def run_server(listener, registered):
    connection, address = listener.accept()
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
                if line == "CAP LS 302":
                    connection.sendall(b":test CAP * LS :\r\n")
                elif line == "CAP END":
                    connection.sendall(b":test 001 tcp_test :Welcome\r\n")
                    registered.set()


def test_edit_replaces_stalled_connection(client_path, environment):
    #
    # Arrange
    #
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    registered = threading.Event()
    server = threading.Thread(target=run_server, args=(listener, registered))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=TCP Connect Test
host=192.0.2.1
port={listener.getsockname()[1]}
nickname=tcp_test
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    config.close()

    #
    # Act
    #
    client = subprocess.Popen([client_path, "--config", config.name], env=environment)
    try:
        title = "OakIRC - " + os.path.basename(config.name).removesuffix(".conf")
        main_window = wait_for_window(title)
        subprocess.run(["xdotool", "windowfocus", main_window], check=True)
        subprocess.run(["xdotool", "key", "alt+s", "e"], check=True)
        edit_window = wait_for_window("Edit IRC Server")
        subprocess.run(["xdotool", "windowfocus", edit_window], check=True)
        subprocess.run(["xdotool", "key", "Tab", "ctrl+a"], check=True)
        subprocess.run(["xdotool", "type", "127.0.0.1"], check=True)
        subprocess.run(["xdotool", "key", "Tab", "ctrl+a"], check=True)
        subprocess.run(
            ["xdotool", "type", str(listener.getsockname()[1])], check=True
        )
        subprocess.run(["xdotool", "key", "Return"], check=True)
        connected = registered.wait(5)
        with open(config.name, encoding="utf-8") as profile:
            saved_profile = profile.read()
    finally:
        if client.poll() is None:
            client.terminate()
            client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        remove_profile(config.name)

    #
    # Assert
    #
    assert connected, "the edited server did not replace the stalled connection"
    assert "host=127.0.0.1" in saved_profile, saved_profile


def test_shutdown_during_stalled_connection(client_path, environment):
    #
    # Arrange
    #
    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write("""[servers]
count=1
[servers/0]
name=TCP Shutdown Test
host=192.0.2.1
port=6697
nickname=tcp_test
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    config.close()

    #
    # Act
    #
    client = subprocess.Popen([client_path, "--config", config.name], env=environment)
    try:
        title = "OakIRC - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        time.sleep(0.2)
        started = time.monotonic()
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "ctrl+q"], check=True)
        client.wait(timeout=2)
        elapsed = time.monotonic() - started
    finally:
        if client.poll() is None:
            client.terminate()
            client.wait(timeout=5)
        remove_profile(config.name)

    #
    # Assert
    #
    assert elapsed < 2, elapsed


def main():
    if os.environ.get("OAKIRC_TEST_XVFB") != "1":
        os.environ["OAKIRC_TEST_XVFB"] = "1"
        os.execvp(
            "xvfb-run",
            ["xvfb-run", "-a", "--server-args=-screen 0 1280x800x24 -nolisten tcp", sys.executable] +
            sys.argv,
        )

    environment = os.environ.copy()
    environment["LD_PRELOAD"] = sys.argv[2]
    test_edit_replaces_stalled_connection(sys.argv[1], environment)
    test_shutdown_during_stalled_connection(sys.argv[1], environment)


if __name__ == "__main__":
    main()
