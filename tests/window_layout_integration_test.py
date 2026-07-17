import configparser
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


def read_layout(path):
    config = configparser.ConfigParser()
    config.read(path)
    return {name: config.getint("window", name) for name in (
        "x", "y", "width", "height", "channel_width", "people_width"
    )}


def close_client(client, window):
    subprocess.run(["xdotool", "windowfocus", window], check=True)
    subprocess.run(["xdotool", "key", "ctrl+q"], check=True)
    client.wait(timeout=5)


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
count=0
""")
    config.close()
    with open(config.name) as profile:
        original_profile = profile.read()
    state_path = config.name + ".state"
    with open(state_path, "w") as state:
        state.write("""[window]
x=30
y=40
width=900
height=600
channel_width=230
people_width=210
""")
    title = "IRC Client - " + os.path.basename(config.name).removesuffix(".conf")

    #
    # Act
    #
    client = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        window = wait_for_window(title)
        subprocess.run(["xdotool", "windowmove", window, "110", "80"], check=True)
        subprocess.run(["xdotool", "windowsize", window, "920", "610"], check=True)
        time.sleep(0.3)

        # Move both vertical sashes to visibly different widths.
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "234", "300", "mousedown", "1",
             "mousemove", "--window", window, "274", "300", "mouseup", "1"],
            check=True,
        )
        subprocess.run(
            ["xdotool", "mousemove", "--window", window, "701", "300", "mousedown", "1",
             "mousemove", "--window", window, "671", "300", "mouseup", "1"],
            check=True,
        )
        time.sleep(0.3)
        close_client(client, window)
    finally:
        if client.poll() is None:
            client.terminate()
            client.wait(timeout=5)

    saved = read_layout(state_path)
    restarted = subprocess.Popen([sys.argv[1], "--config", config.name])
    try:
        restarted_window = wait_for_window(title)
        time.sleep(0.3)
        close_client(restarted, restarted_window)
    finally:
        if restarted.poll() is None:
            restarted.terminate()
            restarted.wait(timeout=5)

    restored = read_layout(state_path)
    with open(config.name) as profile:
        saved_profile = profile.read()
    os.unlink(config.name)
    os.unlink(state_path)

    #
    # Assert
    #
    assert abs(saved["x"] - 110) <= 2, saved
    assert abs(saved["y"] - 80) <= 2, saved
    assert abs(saved["width"] - 920) <= 2, saved
    assert abs(saved["height"] - 610) <= 2, saved
    assert 250 <= saved["channel_width"] <= 300, saved
    assert 220 <= saved["people_width"] <= 270, saved
    for name in saved:
        assert abs(restored[name] - saved[name]) <= 2, (saved, restored)
    assert saved_profile == original_profile


if __name__ == "__main__":
    main()
