import os
import subprocess
import sys
import tempfile
import time

import gui_test


def main():
    gui_test.run_under_xvfb()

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
        title = "OakIRC - " + os.path.basename(config.name).removesuffix(".conf")
        window = gui_test.wait_for_window(title)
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
