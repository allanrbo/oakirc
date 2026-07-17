import os
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time


def run_server(
    listener,
    certificate,
    key,
    wire,
    registration_sent,
    always_on_sent,
    connected_after_registration,
):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)
    for connection_number in range(2):
        raw_connection, address = listener.accept()
        pending = b""
        registered = False

        with context.wrap_socket(raw_connection, server_side=True) as connection:
            while True:
                data = connection.recv(4096)
                if not data:
                    break
                pending += data
                while b"\r\n" in pending:
                    raw, pending = pending.split(b"\r\n", 1)
                    line = raw.decode()
                    wire.append(line)

                    if "CAP LS" in line:
                        connection.sendall(
                            b":test CAP * LS :draft/account-registration sasl=PLAIN "
                            b"standard-replies\r\n"
                        )
                    elif "CAP REQ" in line:
                        capabilities = line.split(" :", 1)[1]
                        connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                    elif line == "AUTHENTICATE PLAIN":
                        connection.sendall(b"AUTHENTICATE +\r\n")
                    elif line.startswith("AUTHENTICATE "):
                        connection.sendall(b":test 903 integration :SASL successful\r\n")
                    elif "CAP END" in line and not registered:
                        registered = True
                        connection.sendall(b":test 001 integration :Welcome\r\n")
                        if connection_number == 1:
                            connected_after_registration.set()
                    elif line.startswith("REGISTER * * "):
                        registration_sent.set()
                        connection.sendall(
                            b":test REGISTER SUCCESS integration :Account registered\r\n"
                        )
                    elif "PRIVMSG NickServ :SET always-on true" in line:
                        always_on_sent.set()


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
    raise RuntimeError(f"window did not appear: {title}")


def find_window(title, attempts=20):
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


def wait_for_window_to_close(title):
    for attempt in range(100):
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--name", title],
            capture_output=True,
        )
        if result.returncode != 0:
            return
        time.sleep(0.1)
    raise RuntimeError(f"window did not close: {title}")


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
    certificate = os.path.join(temporary_directory.name, "certificate.pem")
    key = os.path.join(temporary_directory.name, "key.pem")
    subprocess.run(
        [
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-subj", "/CN=localhost", "-keyout", key, "-out", certificate,
            "-days", "1",
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )

    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    wire = []
    registration_sent = threading.Event()
    always_on_sent = threading.Event()
    connected_after_registration = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(
            listener,
            certificate,
            key,
            wire,
            registration_sent,
            always_on_sent,
            connected_after_registration,
        ),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write("""[servers]
count=0
""")
    config.close()
    helper_screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    helper_screenshot.close()

    #
    # Act
    #
    environment = os.environ.copy()
    environment["DBUS_SESSION_BUS_ADDRESS"] = "unix:path=/tmp/ircclient-no-secret-service"
    client = subprocess.Popen([sys.argv[1], "--config", config.name], env=environment)
    try:
        window = wait_for_window(
            "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        )
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "ctrl+n"], check=True)

        # Fill the new profile, disable verification for the temporary certificate,
        # and choose the combined connection and registration action.
        add_dialog = wait_for_window("Add IRC Server")
        subprocess.run(["xdotool", "windowfocus", add_dialog], check=True)
        subprocess.run(["xdotool", "key", "ctrl+a"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "Registration Test"], check=True)
        subprocess.run(["xdotool", "key", "Tab"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "127.0.0.1"], check=True)
        subprocess.run(["xdotool", "key", "Tab", "ctrl+a"], check=True)
        subprocess.run(
            ["xdotool", "type", "--clearmodifiers", str(listener.getsockname()[1])],
            check=True,
        )
        subprocess.run(["xdotool", "key", "Tab", "ctrl+a"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "integration"], check=True)
        subprocess.run(["xdotool", "key", "alt+v"], check=True)
        subprocess.run(["xdotool", "key", "alt+r"], check=True)

        registration_dialog = wait_for_window("Register IRC Account")
        subprocess.run(["xdotool", "windowfocus", registration_dialog], check=True)
        subprocess.run(
            ["import", "-window", registration_dialog, helper_screenshot.name],
            check=True,
        )
        helper_transcript = subprocess.run(
            ["tesseract", helper_screenshot.name, "stdout"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
        subprocess.run(["xdotool", "key", "ctrl+a"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "integration"], check=True)
        subprocess.run(["xdotool", "key", "Tab", "Tab", "Tab"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "testpass"], check=True)
        subprocess.run(["xdotool", "key", "Tab"], check=True)
        subprocess.run(["xdotool", "type", "--clearmodifiers", "testpass"], check=True)
        subprocess.run(["xdotool", "key", "alt+a", "Return"], check=True)

        assert registration_sent.wait(5)
        assert always_on_sent.wait(5)
        wait_for_window_to_close("Register IRC Account")

        # Registration returns to the still-open Add Server dialog with the secret retained.
        add_dialog = wait_for_window("Add IRC Server")
        subprocess.run(["xdotool", "windowfocus", add_dialog], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        password_error = find_window("Password Not Saved")
        if password_error is not None:
            subprocess.run(["xdotool", "windowfocus", password_error], check=True)
            subprocess.run(["xdotool", "key", "Return"], check=True)
        assert connected_after_registration.wait(5)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        temporary_directory.cleanup()

    with open(config.name) as saved_config:
        config_contents = saved_config.read()
    os.unlink(config.name)
    os.unlink(helper_screenshot.name)

    #
    # Assert
    #
    assert any(line == "REGISTER * * testpass" for line in wire)
    assert any("PRIVMSG NickServ :SET always-on true testpass" in line for line in wire)
    assert not any("PRIVMSG NickServ :SET auto-away" in line for line in wire)
    assert "AUTHENTICATE aW50ZWdyYXRpb24AaW50ZWdyYXRpb24AdGVzdHBhc3M=" in wire
    assert "schema_version=1" in config_contents
    assert "account=integration" in config_contents
    assert "nickserv_" not in config_contents
    helper_text = " ".join(helper_transcript.lower().split())
    assert "optional helper" in helper_text, helper_transcript
    assert "not all servers support" in helper_text, helper_transcript
    assert "mark account away" in helper_text, helper_transcript


if __name__ == "__main__":
    main()
