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
        warning = gui_test.wait_for_window("Profile Warning", last=True)
        startup_elapsed = time.monotonic() - started
        subprocess.run(["xdotool", "windowfocus", warning], check=True)
        subprocess.run(["xdotool", "key", "Return"], check=True)
        title = "OakIRC - " + os.path.basename(config.name).removesuffix(".conf")
        window = gui_test.wait_for_window(title, last=True)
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
