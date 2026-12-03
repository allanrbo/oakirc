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

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        window = gui_test.wait_for_window(title)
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
    assert '"OakIRC"' in identity, identity


if __name__ == "__main__":
    main()
