# Agent workflow

## Builds

Use each build directory for one build at a time. On Linux, take a nonblocking
lock for the duration of the build.

```sh
flock -n build-linux/.build.lock cmake --build build-linux --parallel 8
```

If a build returns a session ID, poll that session until it exits. After an
interruption or ambiguous result, check for CMake, Make, and compiler processes
belonging to this worktree before restarting. Leave unrelated processes alone.

## Headless GUI testing

Run GUI tests under Xvfb to keep them off the user's desktop. Xvfb needs to run
outside the Codex sandbox to create its local X socket.

```sh
xvfb-run -a --server-args="-screen 0 1280x800x24 -nolisten tcp" <command>
```

Wait for the application window and give GTK one second to paint. Focus it
with `xdotool windowfocus` before sending input. Capture the window with
ImageMagick `import`, inspect the screenshot, and terminate the app.
