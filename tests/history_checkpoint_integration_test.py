import os
import socket
import subprocess
import sys
import tempfile
import threading
import time


def run_server(listener, mode, reached_phase, wire):
    connection, address = listener.accept()
    pending = b""
    registered = False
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
                    connection.sendall(
                        b":test CAP * LS :message-tags server-time batch draft/chathistory\r\n"
                    )
                elif "CAP REQ" in line:
                    capabilities = line.split(" :", 1)[1]
                    connection.sendall(f":test CAP * ACK :{capabilities}\r\n".encode())
                elif "CAP END" in line and not registered:
                    registered = True
                    connection.sendall(b":test 001 integration :Welcome\r\n")
                    connection.sendall(
                        b":test 005 integration CHATHISTORY=2 MSGREFTYPES=timestamp :supported\r\n"
                    )
                elif "CHATHISTORY TARGETS" in line:
                    target_requests = sum("CHATHISTORY TARGETS" in item for item in wire)
                    if mode in ("first", "before_row"):
                        connection.sendall(
                            b":test BATCH +targets draft/chathistory-targets\r\n"
                        )
                        reached_phase.set()
                    elif mode == "between_pages" and target_requests == 1:
                        connection.sendall(
                            b":test BATCH +targets draft/chathistory-targets\r\n"
                            b"@batch=targets :test CHATHISTORY TARGETS bob "
                            b"2026-07-13T10:00:00.000Z\r\n"
                            b":test BATCH -targets\r\n"
                        )
                    elif mode == "between_pages":
                        reached_phase.set()
                    else:
                        connection.sendall(
                            b"@draft/chathistory-end :test BATCH +targets "
                            b"draft/chathistory-targets\r\n"
                            b"@batch=targets :test CHATHISTORY TARGETS bob "
                            b"2026-07-13T10:00:00.000Z\r\n"
                            b":test BATCH -targets\r\n"
                        )
                elif mode == "before_history" and "CHATHISTORY LATEST bob" in line:
                    reached_phase.set()


def run_case(executable, mode):
    listener = socket.socket()
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    reached_phase = threading.Event()
    wire = []
    server = threading.Thread(target=run_server, args=(listener, mode, reached_phase, wire))
    server.start()

    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write(f"""[servers]
count=1
[servers/0]
name=Checkpoint Test
host=127.0.0.1
port={listener.getsockname()[1]}
nickname=integration
tls=0
verify_tls=1
desired_connected=1
[servers/0/channels]
count=0
[servers/0/queries]
count=0
""")
    config.close()
    state_path = config.name + ".state"
    if mode != "first":
        with open(state_path, "w") as state:
            state.write(f"""[servers/127.0.0.1_{listener.getsockname()[1]}_integration]
history_since=2026-07-13T09:00:00.000Z
""")

    client = subprocess.Popen([executable, "--config", config.name])
    try:
        assert reached_phase.wait(6), wire
        time.sleep(0.2)
        client.terminate()
        client.wait(timeout=5)
        state_text = ""
        if os.path.exists(state_path):
            with open(state_path) as state:
                state_text = state.read()
    finally:
        if client.poll() is None:
            client.terminate()
            client.wait(timeout=5)
        listener.close()
        server.join(timeout=5)
        os.unlink(config.name)
        if os.path.exists(state_path):
            os.unlink(state_path)

    return state_text, wire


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
    executable = sys.argv[1]

    #
    # Act
    #
    first_state, first_wire = run_case(executable, "first")
    row_state, row_wire = run_case(executable, "before_row")
    page_state, page_wire = run_case(executable, "between_pages")
    history_state, history_wire = run_case(executable, "before_history")

    #
    # Assert
    #
    assert "1970-01-01T00:00:00.000Z" in next(
        line for line in first_wire if "CHATHISTORY TARGETS" in line
    )
    assert "history_since=" not in first_state
    assert "history_since=2026-07-13T09:00:00.000Z" in row_state
    assert "history_since=2026-07-13T09:00:00.000Z" in page_state
    assert "bob" in page_state
    assert "history_since=2026-07-13T09:00:00.000Z" not in history_state
    assert "history_since=" in history_state
    assert "bob" in history_state
    assert any("CHATHISTORY LATEST bob timestamp=2026-07-13T09:00:00.000Z" in line
               for line in history_wire)
    assert any("CHATHISTORY TARGETS" in line for line in row_wire)
    assert sum("CHATHISTORY TARGETS" in line for line in page_wire) == 2


if __name__ == "__main__":
    main()
