# OakIRC

A desktop IRC client written in C++ with wxWidgets. The client targets IRCv3 and
Ergo, with offline channel history through IRCv3 `CHATHISTORY` as a core feature.

The client supports multiple saved servers, channel and direct-message buffers,
reconnecting saved channels, paginated IRCv3 history, synchronized read markers,
unread state, search, notifications, and optional bounded local history.

## Installation

Release builds are provided as a Linux AppImage and Debian package, a macOS
DMG, and a Windows ZIP. Download the package for your system together with
`SHA256SUMS` from the release page.

On Linux, make the AppImage executable and run it directly:

    chmod +x oakirc-*-Linux-x86_64.AppImage
    ./oakirc-*-Linux-x86_64.AppImage

Linux is covered by the complete automated test suite. macOS and Windows are
built in CI; their native package verification is tracked in `TODO.md`.

To build from source, see `README.DEVELOPER.md`.

## Usage

Add a saved server from **Server > Add Server**, or use these commands in the
message entry:

    /connect host[:port]
    /join #channel
    /disconnect

TLS connections verify the server certificate and hostname by default.
Certificate verification can be disabled per server for self-signed certificates.
An optional IRC account can authenticate with SCRAM-SHA-256 or PLAIN, or with
SASL EXTERNAL when a TLS client certificate is configured. Account passwords
are stored in the operating system key store and are never written to the
settings file. Server profiles can also connect through unauthenticated SOCKS5
or HTTP CONNECT proxies.

Ergo associates direct-message history with authenticated accounts. Connect
over TLS without an account, edit the server, and choose **Register New
Account...**. The dialog stores the new account for SASL and can enable Ergo's
always-on setting for messages sent while the client is disconnected.

The default settings file follows the XDG convention on Linux and is stored
at `~/.config/oakirc/oakirc.conf`. Run independent saved identities by
passing explicit settings files:

    ./oakirc --config ~/.config/oakirc/work.conf
    ./oakirc --config ~/.config/oakirc/test.conf

## Security and license

Please report security problems as described in `SECURITY.md`.

OakIRC is distributed under the MIT License in `LICENSE`. Binary packages also
include the licenses for the statically linked wxWidgets library.
