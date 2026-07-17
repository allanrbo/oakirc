import os
import subprocess
import sys
import tempfile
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
    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write("""[servers]
count=1
[servers/0]
name=DNS Shutdown Test
host=resolver.test
port=6667
nickname=dns_test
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
    environment = os.environ.copy()
    environment["LD_PRELOAD"] = sys.argv[2]

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name], env=environment)
    try:
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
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
        os.unlink(config.name)

    #
    # Assert
    #
    assert elapsed < 2, elapsed


if __name__ == "__main__":
    main()
