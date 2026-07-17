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
            return result.stdout.splitlines()[-1]
        time.sleep(0.1)
    raise RuntimeError("window did not appear: " + title)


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
    config.write("""schema_version=1
protocol_trace_lines=999999999
[ignore_rules]
count=999999999
[servers]
count=999999999
[servers/0]
name=Retained Server
host=127.0.0.1
port=6667
nickname=config_test
tls=0
desired_connected=0
[servers/0/channels]
count=999999999
0=#retained
[servers/0/channels/0]
joined=1
[servers/0/queries]
count=-999999999
""")
    config.close()

    #
    # Act
    #
    started = time.monotonic()
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        warning = wait_for_window("Profile Warning")
        startup_elapsed = time.monotonic() - started
        subprocess.run(["xdotool", "windowfocus", warning], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
        window = wait_for_window(title)
        subprocess.run(["xdotool", "windowfocus", window], check=True)
        subprocess.run(["xdotool", "key", "Tab"], check=True)
    finally:
        client.terminate()
        client.wait(timeout=5)
        os.unlink(config.name)

    #
    # Assert
    #
    assert startup_elapsed < 3, startup_elapsed


if __name__ == "__main__":
    main()
