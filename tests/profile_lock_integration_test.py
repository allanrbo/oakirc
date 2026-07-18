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
    config.write("[servers]\ncount=0\n")
    config.close()
    title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")
    first = subprocess.Popen([sys.argv[1], "--config", config.name])

    #
    # Act
    #
    second = None
    try:
        wait_for_window(title)
        second = subprocess.Popen([sys.argv[1], "--config", config.name])
        warning = wait_for_window("Profile Already Open")
        subprocess.run(["xdotool", "windowfocus", warning], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        second_exit = second.wait(timeout=5)
        first_running = first.poll() is None
    finally:
        if second is not None and second.poll() is None:
            second.terminate()
            second.wait(timeout=5)
        first.terminate()
        first.wait(timeout=5)
        os.unlink(config.name)
        if os.path.exists(config.name + ".state"):
            os.unlink(config.name + ".state")

    #
    # Assert
    #
    assert second_exit != 0
    assert first_running


if __name__ == "__main__":
    main()
