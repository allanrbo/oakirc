Development
-----------

### Prerequisites

You need CMake plus GTK 3 on Linux, the Xcode command line tools on macOS, or MinGW on Windows. The project automatically builds wxWidgets for you.

```
# Linux (Debian/Ubuntu):
sudo apt install build-essential libgtk-3-dev libnotify-dev libsecret-1-dev libssl-dev cmake imagemagick tesseract-ocr xdotool x11-utils xvfb desktop-file-utils appstream

# macOS
xcode-select --install
# Download and install CMake dmg from https://cmake.org/

# Windows (MSYS2 MINGW64 shell, blue icon):
pacman -Syy
pacman -Syuu
pacman -S base-devel
pacman -S mingw-w64-x86_64-toolchain
pacman -S mingw-w64-x86_64-cmake
pacman -S mingw-w64-x86_64-openssl
# Restart shell at this point.
# Optional useful extras for msys2
pacman -S git
```

### Configure and build

Each platform should keep its own build directory so CMake caches don't clash when the tree lives on a shared drive. Example per OS:

```
# Linux
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --parallel 8
cpack --config build-linux/project-build/CPackConfig.cmake -D CPACK_GENERATOR=DEB
cpack --config build-linux/project-build/CPackConfig.cmake -D CPACK_GENERATOR=TGZ
# Optional AppImage packaging (requires curl unless its tools are already cached)
./make-appimage.sh

# Check which dynamic libraries this binary depends on.
ldd ./build-linux/project-build/oakirc
# Run it
./build-linux/project-build/oakirc

# Windows (MSYS2 MINGW64 shell, blue icon)
cmake -S . -B build-windows -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build-windows --parallel 8
cpack --config build-windows/project-build/CPackConfig.cmake -D CPACK_GENERATOR=ZIP

# macOS
cmake -S . -B build-macos -DCMAKE_BUILD_TYPE=Release
cmake --build build-macos --parallel 8
cpack --config build-macos/project-build/CPackConfig.cmake -D CPACK_GENERATOR=DragNDrop
```

The first build downloads and builds wxWidgets 3.2.11, installing it under the platform build directory, for example `build-windows/wx-install`. Subsequent builds reuse it.

Official Linux AppImages are built on Ubuntu 22.04 so their glibc and libstdc++
requirements remain compatible with newer distributions.

Set `-DCMAKE_BUILD_TYPE=Debug` during the initial configure (with your per-OS build directory) if you prefer a debug wxWidgets build; the cached libraries match whatever configuration you build first.

The Linux build runs the complete unit and headless GUI suite with:

```
ctest --test-dir build-linux/project-build --output-on-failure
```

Clang builds can opt into AddressSanitizer, UndefinedBehaviorSanitizer, and the
IRC parser fuzz target:

```
cmake -S . -B build-security -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DENABLE_SANITIZERS=ON -DENABLE_FUZZING=ON
cmake --build build-security --parallel 8
build-security/project-build/ircmessage_fuzz -max_total_time=15 tests/fuzz_corpus
```

### Local Ergo server

Download and run Ergo from `/tmp`:

```
cd /tmp
curl -OJL https://github.com/ergochat/ergo/releases/download/v2.19.1/ergo-2.19.1-linux-x86_64.tar.gz
tar -xzf ergo-2.19.1-linux-x86_64.tar.gz
cd ergo-2.19.1-linux-x86_64
cp default.yaml ircd.yaml
./ergo mkcerts
./ergo run
```

The local plaintext and TLS ports are `6667` and `6697`.

Ergo keeps history in memory by default. An unregistered channel can lose that
history when it becomes empty, and all in-memory history is lost when Ergo
restarts. To test history across empty channels and server restarts, enable
these values in `ircd.yaml`:

```
datastore:
    sqlite:
        enabled: true
history:
    persistent:
        enabled: true
        unregistered-channels: true
```

### Cleaning build directories

```
rm -rf build-linux build-windows build-macos
```

Removing the build directory deletes the cached wxWidgets build as well. The next configure run recreates it.


### Icon assets

Artwork and platform-specific icons live under `graphics/appicon/`. Follow the README in that directory to regenerate `.ico`, `.icns`, and the XPM used at runtime.
