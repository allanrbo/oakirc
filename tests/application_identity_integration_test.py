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
    config.write("[servers]\ncount=0\n")
    config.close()
    title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        window = wait_for_window(title)
        identity = subprocess.run(
            ["xprop", "-id", window, "WM_CLASS"],
            capture_output=True,
            text=True,
            check=True,
        ).stdout
    finally:
        client.terminate()
        client.wait(timeout=5)
        os.unlink(config.name)
        if os.path.exists(config.name + ".state"):
            os.unlink(config.name + ".state")

    #
    # Assert
    #
    assert '"Ircclient"' in identity, identity


if __name__ == "__main__":
    main()
