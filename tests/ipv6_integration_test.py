import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, connected):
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
                if "CAP LS" in line:
                    connected.set()
                    connection.sendall(b":test CAP * LS :\r\n")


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
    try:
        listener = socket.socket(socket.AF_INET6)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("::1", 0))
    except OSError:
        return
    listener.listen(1)
    port = listener.getsockname()[1]
    connected = threading.Event()
    server = threading.Thread(target=run_server, args=(listener, connected), daemon=True)
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=IPv6 Test
host=::1
port={port}
nickname=ipv6_test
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
    environment = os.environ.copy()
    environment["LC_ALL"] = "C"
    client = subprocess.Popen([sys.argv[1], "--config", config.name], env=environment)
    try:
        result = connected.wait(10)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)

    #
    # Assert
    #
    assert result, "the client did not connect to the IPv6 loopback server"


if __name__ == "__main__":
    main()
