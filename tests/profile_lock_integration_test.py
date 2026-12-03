import os
import subprocess
import sys
import tempfile

import gui_test


def main():
    gui_test.run_under_xvfb()

    #
    # Arrange
    #
    config = tempfile.NamedTemporaryFile(mode="w", suffix=".conf", delete=False)
    config.write("[servers]\ncount=0\n")
    config.close()
    title = "OakIRC - " + os.path.basename(config.name).removesuffix(".conf")
    first = subprocess.Popen([sys.argv[1], "--config", config.name])

    #
    # Act
    #
    second = None
    try:
        gui_test.wait_for_window(title, last=True)
        second = subprocess.Popen([sys.argv[1], "--config", config.name])
        warning = gui_test.wait_for_window("Profile Already Open", last=True)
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
