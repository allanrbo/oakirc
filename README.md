# OakIRC

OakIRC is a desktop IRC client for catching up on conversations after you
reconnect. It retrieves channel and direct-message history from servers that
support IRCv3 chat history, including Ergo.

![OakIRC showing the server list, a channel conversation, and the nick list](docs/screenshot.png)

You can search conversations, sync read markers across clients, and keep a
limited local message history.

## Getting started

Open a successful build in the repository's **Actions** tab to download its
artifacts. Linux builds provide an AppImage, Debian package, and tarball.
The macOS DMG and Windows ZIP are unsigned. For source builds, see the
[developer guide](README.DEVELOPER.md).

Run the Linux AppImage from the directory where you extracted it.

```sh
chmod +x oakirc-*-Linux-x86_64.AppImage
./oakirc-*-Linux-x86_64.AppImage
```

Choose **Server > Add Server** to save a connection. Once connected, enter
`/join #channel` to join a channel or `/query nickname` to open a direct
conversation. Use `/help` for the full command list.

## Accounts and profiles

TLS verifies the server certificate and hostname by default. OakIRC supports
SASL login with SCRAM-SHA-256, PLAIN, or a TLS client certificate (EXTERNAL).
Saved passwords go in the operating system keyring. Server profiles also
support SOCKS5 and HTTP CONNECT proxies.

On Ergo, enable always-on for your account to receive direct messages while
offline. You can do this when you choose **Register New Account** in the
server dialog.

On Linux, the default profile is `~/.config/oakirc/oakirc.conf`, or
`$XDG_CONFIG_HOME/oakirc/oakirc.conf` if set. To keep a separate identity,
launch OakIRC with its own settings file.

```sh
oakirc --config ~/.config/oakirc/work.conf
```

## Project

OakIRC is written in C++ with wxWidgets and distributed under the
[MIT License](LICENSE). To report a vulnerability, see the
[security policy](SECURITY.md).
