# IRC Client

A desktop IRC client written in C++ with wxWidgets. The client targets IRCv3 and
Ergo, with offline channel history through IRCv3 `CHATHISTORY` as a core feature.

The client currently supports multiple saved servers, a server and channel
tree, basic IRC registration, channel joins, messages, nick lists, reconnecting
saved channels, and requesting recent channel history.

Add a saved server from **Server > Add Server**, or use these commands in the
message entry:

    /connect host[:port]
    /join #channel
    /disconnect

TLS connections verify the server certificate and hostname by default.
Certificate verification can be disabled per server for self-signed certificates.
An optional IRC account can be authenticated with IRCv3 SASL PLAIN. Account
passwords are stored in the operating system key store and are never written
to the settings file.

Ergo associates direct-message history with authenticated accounts. Register
with `/msg NickServ REGISTER password`, then edit the server and fill in its
Account and Password fields. Anonymous nickname profiles cannot recover direct
messages after reconnecting. Delivery while the recipient is offline also
requires Ergo's always-on account setting.

See `README.DEVELOPER.md` for build instructions.

The default settings file follows the XDG convention on Linux and is stored
at `~/.config/ircclient/ircclient.conf`. Run independent saved identities by
passing explicit settings files:

    ./ircclient --config ~/.config/ircclient/work.conf
    ./ircclient --config ~/.config/ircclient/test.conf
