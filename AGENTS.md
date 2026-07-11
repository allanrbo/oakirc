# Agent workflow

## Builds

Only one build may use a build directory at a time. On Linux, guard the build
so an accidental second invocation fails immediately:

    flock -n build-linux/.build.lock cmake --build build-linux --parallel 8

When a build tool call returns a running session ID, poll that same session
until the process explicitly exits. Do not start another build because output
pauses or the tool reports an ambiguous wrapper status.

If a build is interrupted or its status is unclear, inspect the running
processes and confirm that no CMake, Make, or compiler process for this
worktree remains before restarting it. Never kill an unrelated process.

## Headless GUI testing

Run GUI tests under Xvfb so they do not interact with the user's desktop:

    xvfb-run -a --server-args="-screen 0 1280x800x24 -nolisten tcp" <command>

Xvfb must run outside the Codex sandbox because it creates a local X socket.
After launching the application, wait for its window and allow one second for
GTK to paint it. Use `xdotool windowfocus` before sending input. Capture the
window with ImageMagick `import`, inspect the screenshot, and terminate the
application before ending the test.
