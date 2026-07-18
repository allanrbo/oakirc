import os
import socket
import subprocess
import sys
import tempfile
import threading


def receive_exact(connection, size):
    data = b""
    while len(data) < size:
        received = connection.recv(size - len(data))
        if not received:
            raise RuntimeError("proxy client disconnected")
        data += received
    return data


def run_proxy(listener, proxy_type, tunnel, registered):
    connection, address = listener.accept()
    with connection:
        if proxy_type == "socks5":
            assert receive_exact(connection, 3) == b"\x05\x01\x00"
            connection.sendall(b"\x05\x00")
            header = receive_exact(connection, 5)
            assert header[:4] == b"\x05\x01\x00\x03"
            host = receive_exact(connection, header[4]).decode()
            port = int.from_bytes(receive_exact(connection, 2), "big")
            tunnel.append((host, port))
            connection.sendall(b"\x05\x00\x00\x01\x7f\x00\x00\x01\x1a\x0b")
        else:
            request = b""
            while b"\r\n\r\n" not in request:
                request += connection.recv(4096)
            first_line = request.split(b"\r\n", 1)[0].decode()
            tunnel.append(tuple(first_line.split(" ")[1].rsplit(":", 1)))
            connection.sendall(b"HTTP/1.1 200 Connection Established\r\n\r\n")

        pending = b""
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
                elif "CAP END" in line:
                    connection.sendall(b":test 001 proxy_test :Welcome\r\n")
                    registered.set()


def run_scenario(client_path, proxy_type):
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    tunnel = []
    registered = threading.Event()
    proxy = threading.Thread(target=run_proxy, args=(listener, proxy_type, tunnel, registered))
    proxy.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name={proxy_type} Proxy Test
host=irc.example.test
port=6667
nickname=proxy_test
tls=0
verify_tls=1
proxy_type={proxy_type}
proxy_host=127.0.0.1
proxy_port={listener.getsockname()[1]}
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    config.close()

    client = subprocess.Popen([client_path, "--config", config.name])
    try:
        assert registered.wait(5)
    finally:
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        proxy.join(timeout=5)
        os.unlink(config.name)
        if os.path.exists(config.name + ".state"):
            os.unlink(config.name + ".state")

    if proxy_type == "socks5":
        assert tunnel == [("irc.example.test", 6667)]
    else:
        assert tunnel == [("irc.example.test", "6667")]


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
    client_path = sys.argv[1]

    #
    # Act
    #
    run_scenario(client_path, "socks5")
    run_scenario(client_path, "http")

    #
    # Assert
    #
    # Each scenario asserts its tunnel destination and completed IRC registration.


if __name__ == "__main__":
    main()
