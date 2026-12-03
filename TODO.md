# Release TODO

## macOS

- Bundle the Homebrew OpenSSL dylibs inside the application and repair their
  install names. Verify the DMG with `otool -L` and launch it on a clean Mac
  without Homebrew.
- Choose the permanent reverse-DNS application identifier and apply it to the
  bundle and Linux AppStream metadata. Install the validated metadata as
  `oakirc.appdata.xml` so the AppImage tooling also discovers it.
- Verify all license files are present in the mounted DMG.
- Sign and notarize the application and DMG, then test Gatekeeper behavior on
  a second Mac.

## Windows

- Install and run the ZIP on a clean Windows machine without MSYS2. Verify TLS,
  OS keyring storage, desktop identity, icons, and uninstall/manual cleanup.
- Audit the statically linked OpenSSL contents and include every required
  license notice in the ZIP.
- Sign the executable, then test the ZIP's SmartScreen behavior on a second
  Windows machine.

## Publishing

- Add the permanent project homepage and source-repository URLs to the README
  and AppStream metadata after the public repository exists.
