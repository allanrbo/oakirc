import os
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import time


class IrcConnection:
    def __init__(self, port):
        context = ssl.create_default_context()
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE
        raw = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.connection = context.wrap_socket(raw, server_hostname="localhost")
        self.connection.settimeout(5)
        self.pending = b""

    def close(self):
        self.connection.close()

    def send(self, line):
        self.connection.sendall(line.encode() + b"\r\n")

    def receive(self):
        while b"\r\n" not in self.pending:
            self.pending += self.connection.recv(4096)
        raw, self.pending = self.pending.split(b"\r\n", 1)
        return raw.decode(errors="replace")

    def wait_for(self, wanted, timeout=8):
        deadline = time.monotonic() + timeout
        lines = []
        while time.monotonic() < deadline:
            try:
                line = self.receive()
            except TimeoutError:
                break
            lines.append(line)
            if wanted(line):
                return line
        raise RuntimeError("IRC response did not arrive: " + "\n".join(lines))


def unused_port():
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    port = listener.getsockname()[1]
    listener.close()
    return port


def stop_process(process):
    if process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


def remove_if_present(path):
    if os.path.exists(path):
        os.unlink(path)


def start_server(server_directory, server_log, tls_port):
    server = subprocess.Popen(
        ["./ergo", "run"],
        cwd=server_directory,
        stdout=server_log,
        stderr=server_log,
    )

    # Wait until the TLS listener accepts connections.
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        try:
            probe = socket.create_connection(("127.0.0.1", tls_port), timeout=0.2)
            probe.close()
            return server
        except OSError:
            time.sleep(0.1)
    stop_process(server)
    raise RuntimeError("Ergo did not start")


def wait_for_window(title, attempts=100):
    for attempt in range(attempts):
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--name", title],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.splitlines()[-1]
        time.sleep(0.1)
    return None


def connect_user(port, nickname, password=None, read_marker=False):
    connection = IrcConnection(port)
    if read_marker:
        connection.send("CAP LS 302")
    if password is not None:
        connection.send("PASS alice:" + password)
    connection.send("NICK " + nickname)
    connection.send("USER " + nickname + " 0 * :" + nickname)

    if read_marker:
        connection.wait_for(lambda line: " CAP " in line and " LS " in line)
        connection.send("CAP REQ :draft/read-marker")
        connection.wait_for(lambda line: " CAP " in line and " ACK " in line)
        connection.send("CAP END")
    connection.wait_for(lambda line: " 001 " in line)
    return connection


def register_always_on_user(port):
    connection = IrcConnection(port)
    connection.send("CAP LS 302")
    connection.send("NICK alice")
    connection.send("USER alice 0 * :alice")
    connection.wait_for(lambda line: " CAP " in line and " LS " in line)
    connection.send("CAP REQ :draft/account-registration")
    connection.wait_for(lambda line: " CAP " in line and " ACK " in line)
    connection.send("REGISTER * * testpass")
    connection.wait_for(lambda line: " REGISTER SUCCESS " in line)
    connection.send("CAP END")
    connection.wait_for(lambda line: " 001 " in line)

    # Keep Alice online in Ergo so it retains messages while the GUI disconnects.
    connection.send("PRIVMSG NickServ :SET always-on true testpass")
    connection.wait_for(lambda line: "always-on" in line.lower())
    connection.send("JOIN #history")
    connection.wait_for(lambda line: " JOIN #history" in line)
    connection.close()


def enter_password():
    prompt = wait_for_window("IRC Account Password")
    if prompt is None:
        raise RuntimeError("account password prompt did not appear")
    subprocess.run(["xdotool", "windowfocus", prompt], check=True)
    subprocess.run(["xdotool", "type", "--clearmodifiers", "testpass"], check=True)
    subprocess.run(["xdotool", "key", "Return"], check=True)
    keyring_error = wait_for_window("Password Not Saved", attempts=20)
    if keyring_error is not None:
        subprocess.run(["xdotool", "windowfocus", keyring_error], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)


def send_client_command(window, command):
    subprocess.run(["xdotool", "windowfocus", window], check=True)
    subprocess.run(
        ["xdotool", "mousemove", "--window", window, "450", "675", "click", "1"],
        check=True,
    )
    subprocess.run(["xdotool", "type", "--clearmodifiers", command], check=True)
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
    temporary_directory = tempfile.TemporaryDirectory()
    server_directory = os.path.join(temporary_directory.name, "ergo")
    shutil.copytree(sys.argv[2], server_directory)
    plain_port = unused_port()
    tls_port = unused_port()
    config_path = os.path.join(server_directory, "ircd.yaml")
    with open(os.path.join(server_directory, "default.yaml")) as config_file:
        server_config = config_file.read()
    server_config = server_config.replace(
        '"127.0.0.1:6667":', f'"127.0.0.1:{plain_port}":'
    ).replace(
        '"[::1]:6667":', '# "[::1]:6667":'
    ).replace(
        '":6697":', f'"127.0.0.1:{tls_port}":'
    ).replace(
        "channel-length: 2048", "channel-length: 3"
    ).replace(
        "client-length: 256", "client-length: 3"
    ).replace(
        "autoresize-window: 3d", "autoresize-window: 0"
    )
    with open(config_path, "w") as config_file:
        config_file.write(server_config)
    for certificate_file in ("fullchain.pem", "privkey.pem", "ircd.db"):
        copied_path = os.path.join(server_directory, certificate_file)
        if os.path.exists(copied_path):
            os.unlink(copied_path)
    subprocess.run(["./ergo", "mkcerts"], cwd=server_directory, check=True)
    server_log = open(os.path.join(temporary_directory.name, "ergo.log"), "w")
    server = start_server(server_directory, server_log, tls_port)
    bob = None
    client = None
    profile_name = None
    screenshot_name = None
    tree_crop_name = None
    try:
        register_always_on_user(tls_port)
        bob = connect_user(tls_port, "bob")
        bob.send("JOIN #history")
        bob.wait_for(lambda line: " JOIN #history" in line)

        profile = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
        profile.write(f"""[servers]
count=1
[servers/0]
name=Ergo Integration
host=127.0.0.1
port={tls_port}
nickname=alice
account=alice
tls=1
verify_tls=0
desired_connected=1
[servers/0/channels]
count=1
0=#history
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=0
""")
        profile.close()
        profile_name = profile.name
        screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
        screenshot.close()
        screenshot_name = screenshot.name
        tree_crop = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
        tree_crop.close()
        tree_crop_name = tree_crop.name

        #
        # Act
        #
        environment = os.environ.copy()
        environment["DBUS_SESSION_BUS_ADDRESS"] = "unix:path=/tmp/ircclient-no-secret-service"
        client = subprocess.Popen([sys.argv[1], "--config", profile_name], env=environment)
        enter_password()
        title = "IRC Client - " + os.path.basename(profile_name).removesuffix(".conf")
        window = wait_for_window(title)
        if window is None:
            raise RuntimeError("client window did not appear")
        time.sleep(3)
        bob.send("PRIVMSG #history :retained boundary")
        time.sleep(1)
        send_client_command(window, "/disconnect")
        time.sleep(1)

        # Restart the in-memory server so its old history boundary is genuinely gone.
        bob.close()
        stop_process(server)
        server = start_server(server_directory, server_log, tls_port)
        bob = connect_user(tls_port, "bob")
        bob.send("JOIN #history")
        bob.wait_for(lambda line: " JOIN #history" in line)
        for number in range(1, 7):
            bob.send(f"PRIVMSG #history :offline channel message {number}")
        bob.send("PRIVMSG alice :offline direct message")
        time.sleep(1)
        send_client_command(window, "/connect")
        time.sleep(6)

        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
            check=True,
        )
        time.sleep(1)
        subprocess.run(["import", "-window", window, screenshot_name], check=True)
        transcript = subprocess.run(
            ["tesseract", screenshot_name, "stdout", "--psm", "6"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        subprocess.run(
            ["convert", screenshot_name, "-crop", "230x180+0+20", tree_crop_name], check=True
        )
        tree = subprocess.run(
            ["tesseract", tree_crop_name, "stdout", "--psm", "6"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout

        reader = connect_user(tls_port, "alice_reader", "testpass", read_marker=True)
        reader.send("MARKREAD #history")
        read_marker = reader.wait_for(lambda line: " MARKREAD #history " in line)
        reader.close()
    finally:
        if client is not None:
            stop_process(client)
        if bob is not None:
            bob.close()
        stop_process(server)
        server_log.close()
        if profile_name is not None:
            remove_if_present(profile_name)
            remove_if_present(profile_name + ".state")
        if screenshot_name is not None:
            remove_if_present(screenshot_name)
        if tree_crop_name is not None:
            remove_if_present(tree_crop_name)
        temporary_directory.cleanup()

    #
    # Assert
    #
    normalized_transcript = " ".join(transcript.lower().split())
    assert "offline channel message 6" in normalized_transcript, transcript
    assert "messages may be missing" in normalized_transcript, transcript
    assert "bob" in tree.lower(), tree
    assert "timestamp=" in read_marker and not read_marker.endswith(" *")


if __name__ == "__main__":
    main()
