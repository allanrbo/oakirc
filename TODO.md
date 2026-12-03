# Release checklist

## macOS

- Bundle the OpenSSL libraries and update their install names. Check the DMG
  with `otool -L` and launch the app on a Mac without Homebrew.
- Verify the mounted DMG includes all required license notices.
- Sign and notarize the app and DMG. Test Gatekeeper on a second Mac.

## Windows

- Test the ZIP on a clean Windows installation without MSYS2. Check TLS,
  keyring access, application identity, icons, and manual removal.
- Verify the license notices for the statically linked OpenSSL components.
- Sign the executable and check SmartScreen on a second machine.

## Project metadata

- Set a permanent reverse-DNS identifier in the macOS bundle and Linux
  AppStream metadata. Install the validated metadata as `oakirc.appdata.xml`
  for AppImage discovery.
- Add the project homepage and repository links to the README and AppStream
  metadata when the public URLs are available.
