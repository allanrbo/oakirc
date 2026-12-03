# Building OakIRC

Run these commands from the repository root. The first build downloads and
compiles wxWidgets. Each platform caches it in its own build directory. Use a
separate directory for debug builds.

## Linux

Use CMake 3.24 or newer. On Debian or Ubuntu, install the build dependencies
with `apt`.

```sh
sudo apt install build-essential cmake pkg-config libgtk-3-dev libnotify-dev libsecret-1-dev libssl-dev
```

Install the GUI test dependencies before configuring the build.

```sh
sudo apt install python3 openssl xvfb xauth xdotool x11-utils imagemagick tesseract-ocr
```

Build, run the tests, and launch the client.

```sh
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
flock -n build-linux/.build.lock cmake --build build-linux --parallel 8
ctest --test-dir build-linux/project-build --output-on-failure
./build-linux/project-build/oakirc
```

For an AppImage, run `./make-appimage.sh` with `curl` installed. Use CPack
for the Debian package and `fakeroot` with CPack for the tarball.

```sh
cpack --config build-linux/project-build/CPackConfig.cmake -G DEB
fakeroot cpack --config build-linux/project-build/CPackConfig.cmake -G TGZ
```

## macOS

Install the Xcode command line tools with `xcode-select --install`, then build
with Homebrew's CMake and OpenSSL.

```sh
brew install cmake openssl@3
cmake -S . -B build-macos -DCMAKE_BUILD_TYPE=Release \
    -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"
cmake --build build-macos --parallel 8
cpack --config build-macos/project-build/CPackConfig.cmake -G DragNDrop
```

## Windows

Build in an MSYS2 MINGW64 shell.

```sh
pacman -S --needed base-devel mingw-w64-x86_64-toolchain mingw-w64-x86_64-cmake mingw-w64-x86_64-openssl
cmake -S . -B build-windows -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-windows --parallel 8
cpack --config build-windows/project-build/CPackConfig.cmake -G ZIP
```

## Additional tests

The Linux GUI tests start their own Xvfb displays. The separate Ergo integration
test takes the client executable and an unpacked Ergo release directory. It
starts a temporary server and checks history recovery across reconnects.

```sh
python3 tests/ergo_integration_test.py build-linux/project-build/oakirc /tmp/ergo-2.19.1-linux-x86_64
```

For a manual session, copy `default.yaml` to `ircd.yaml` in the Ergo directory,
then run `./ergo mkcerts` and `./ergo run`. To retain unregistered channel
history across server restarts, enable `datastore.sqlite.enabled`,
`history.persistent.enabled`, and `history.persistent.unregistered-channels`.

The [CI workflow](.github/workflows/build.yml) includes the pinned Ergo download,
Clang sanitizer build, and IRC parser fuzz command. For platform icon generation,
see the [icon guide](graphics/appicon/README.md).
