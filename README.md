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

Connections are currently plaintext. Do not use the client with public servers
until TLS support is implemented.

See `README.DEVELOPER.md` for build instructions.
