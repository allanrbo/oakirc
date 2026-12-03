import os
import subprocess
import sys
import time


def run_under_xvfb():
    if os.environ.get("OAKIRC_TEST_XVFB") != "1":
        os.environ["OAKIRC_TEST_XVFB"] = "1"
        os.execvp("xvfb-run", [
            "xvfb-run", "-a", "--server-args=-screen 0 1280x800x24 -nolisten tcp",
            sys.executable, *sys.argv,
        ])


def find_window(title, attempts, last=False):
    for attempt in range(attempts):
        result = subprocess.run(
            ["xdotool", "search", "--onlyvisible", "--name", title],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.splitlines()[-1 if last else 0]
        time.sleep(0.1)
    return None


def wait_for_window(title, last=False):
    window = find_window(title, 100, last)
    if window is None:
        raise RuntimeError(f"Window did not appear: {title}")
    return window
