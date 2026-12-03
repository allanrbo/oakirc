import os
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time

import gui_test


def generate_certificates(directory):
    ca_key = os.path.join(directory, "ca-key.pem")
    ca_certificate = os.path.join(directory, "ca.pem")
    leaf_key = os.path.join(directory, "leaf-key.pem")
    request = os.path.join(directory, "leaf.csr")
    leaf_certificate = os.path.join(directory, "leaf.pem")
    expired_certificate = os.path.join(directory, "expired.pem")

    # Create one private test CA and a localhost certificate signed by it.
    subprocess.run([
        "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
        "-keyout", ca_key, "-out", ca_certificate, "-days", "2",
        "-subj", "/CN=OakIRC Test CA", "-addext", "basicConstraints=critical,CA:TRUE",
    ], check=True, capture_output=True)
    subprocess.run([
        "openssl", "req", "-newkey", "rsa:2048", "-nodes", "-keyout", leaf_key,
        "-out", request, "-subj", "/CN=localhost",
        "-addext", "subjectAltName=DNS:localhost",
    ], check=True, capture_output=True)
    for certificate, days in [(leaf_certificate, "2"), (expired_certificate, "0")]:
        subprocess.run([
            "openssl", "x509", "-req", "-in", request, "-CA", ca_certificate,
            "-CAkey", ca_key, "-CAcreateserial", "-out", certificate, "-days", days,
            "-copy_extensions", "copy",
        ], check=True, capture_output=True)
    return ca_certificate, leaf_key, leaf_certificate, expired_certificate


def run_server(listener, certificate, key, registered, legacy):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certificate, key)
    listener.settimeout(8)
    try:
        raw, address = listener.accept()
    except TimeoutError:
        return

    try:
        connection = context.wrap_socket(raw, server_side=True)
    except ssl.SSLError:
        raw.close()
        return

    # Read one byte at a time and fragment replies across TLS records.
    pending = b""
    connection.settimeout(5)
    with connection:
        while True:
            try:
                data = connection.recv(1)
            except TimeoutError:
                return
            if not data:
                return
            pending += data
            if not pending.endswith(b"\r\n"):
                continue
            line = pending.decode()
            pending = b""
            if legacy:
                if line.startswith("USER "):
                    connection.sendall(b":test 001 tls_test :Welcome\r\n")
                continue
            if "CAP LS" in line:
                for byte in b":test CAP * LS :\r\n":
                    connection.sendall(bytes([byte]))
            elif "CAP END" in line:
                connection.sendall(b":test 001 tls_test :Welcome\r\n")
                registered.set()


def run_case(client_path, ca_certificate, key, certificate, host, fingerprint, expected_error,
             legacy=False):
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    registered = threading.Event()
    server = threading.Thread(
        target=run_server,
        args=(listener, certificate, key, registered, legacy),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=TLS Test
host={host}
port={listener.getsockname()[1]}
nickname=tls_test
tls=1
verify_tls=1
tls_fingerprint={fingerprint}
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    if legacy:
        # A saved certificate account requires SASL even on an IRC server without CAP.
        config.write(f"[servers/0]\naccount=tls_test\nclient_certificate={certificate}\nclient_key={key}\n")
    config.close()
    screenshot = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
    screenshot.close()

    environment = os.environ.copy()
    environment["SSL_CERT_FILE"] = ca_certificate
    client = subprocess.Popen([client_path, "--config", config.name], env=environment)
    try:
        window = gui_test.wait_for_window("OakIRC - " + os.path.basename(config.name).removesuffix(".conf"))
        if expected_error is None:
            assert registered.wait(5), "trusted TLS connection did not register"
        else:
            time.sleep(2)
            subprocess.run(["import", "-window", window, screenshot.name], check=True)
            text = subprocess.run(
                ["tesseract", screenshot.name, "stdout", "--psm", "6"],
                capture_output=True,
                text=True,
                check=True,
            ).stdout.lower()
            assert expected_error in " ".join(text.split()), text
            assert not registered.is_set()
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=8)
        os.unlink(config.name)
        if os.path.exists(config.name + ".state"):
            os.unlink(config.name + ".state")
        os.unlink(screenshot.name)


def main():
    gui_test.run_under_xvfb()

    #
    # Arrange
    #
    with tempfile.TemporaryDirectory() as directory:
        ca_certificate, key, certificate, expired = generate_certificates(directory)

        #
        # Act
        #
        run_case(sys.argv[1], ca_certificate, key, certificate, "localhost", "", None)
        run_case(
            sys.argv[1], ca_certificate, key, certificate, "127.0.0.1", "",
            "not valid for 127.0.0.1",
        )
        run_case(
            sys.argv[1], ca_certificate, key, certificate, "localhost", "00" * 32,
            "does not match the trusted sha-256 fingerprint",
        )
        run_case(
            sys.argv[1], ca_certificate, key, expired, "localhost", "",
            "certificate has expired",
        )

        run_case(
            sys.argv[1], ca_certificate, key, certificate, "localhost", "",
            "without account authentication", legacy=True,
        )

        #
        # Assert
        #
        # Each case verifies either complete registration or the exact rejection.


if __name__ == "__main__":
    main()
