import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, join_requested, release_join, pong_received, timings):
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
                if "CAP LS" in line:
                    connection.sendall(b":test CAP * LS :labeled-response userhost-in-names\r\n")
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 large_test :Welcome\r\n")
                    connection.sendall(
                        b":test 005 large_test PREFIX=(ov)@+ WHOX :supported\r\n"
                    )
                elif "JOIN #large" in line:
                    join_requested.set()
                    release_join.wait(5)
                    connection.sendall(b":large_test!user@host JOIN #large\r\n")

                    # Send a realistically chunked NAMES response for 1,750 users.
                    names = ["@large_test"] + [f"user_{index:04d}" for index in range(1749)]
                    for start in range(0, len(names), 40):
                        row = " ".join(names[start:start + 40])
                        connection.sendall(
                            f":test 353 large_test = #large :{row}\r\n".encode()
                        )
                    connection.sendall(b":test 366 large_test #large :End of NAMES\r\n")
                elif "WHO #large" in line:
                    # Exercise the metadata burst that follows the initial NAMES list.
                    rows = []
                    for index in range(1749):
                        nick = f"user_{index:04d}"
                        rows.append(
                            f":test 354 large_test 152 #large user host {nick} H account :Real Name\r\n"
                        )
                    rows.append(
                        ":test 354 large_test 152 #large user host large_test H account :Real Name\r\n"
                    )
                    rows.append(":test 315 large_test #large :End of WHO\r\n")
                    rows.append("PING :large-channel-responsive\r\n")
                    timings["ping_sent"] = time.monotonic()
                    connection.sendall("".join(rows).encode())
                elif "PONG :large-channel-responsive" in line:
                    timings["pong_received"] = time.monotonic()
                    pong_received.set()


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
    port = listener.getsockname()[1]
    join_requested = threading.Event()
    release_join = threading.Event()
    pong_received = threading.Event()
    timings = {}
    server = threading.Thread(
        target=run_server,
        args=(listener, join_requested, release_join, pong_received, timings),
    )
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Large Channel
host=localhost
port={port}
nickname=large_test
account=
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=1
0=#large
[servers/0/channels/0]
joined=1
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
        window = wait_for_window("IRC Client - " + os.path.basename(config.name).removesuffix(".conf"))
        assert join_requested.wait(10)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "100", "106", "click", "1"],
            check=True,
        )
        release_join.set()
        answered = pong_received.wait(20)
    finally:
        release_join.set()
        client.terminate()
        client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)

    #
    # Assert
    #
    assert answered, "the GUI did not process the server PING within 20 seconds"
    elapsed = timings["pong_received"] - timings["ping_sent"]
    assert elapsed < 5, f"the GUI took {elapsed:.2f} seconds to process the large channel burst"


if __name__ == "__main__":
    main()
