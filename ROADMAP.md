# IRC Client Roadmap

The current client has a strong connection and history foundation, but the
biggest gap is not exotic features. It is having a structured message and
channel-state model underneath the GUI. That should come before adding lots of
surface features.

Popular clients consistently emphasize multi-network operation, logging,
highlights, ignore and filter rules, completion, proxy support, notifications,
scripting, and customization. Modern IRCv3 clients additionally support
synchronized read state, account information, message IDs, multiline messages,
and reliable server echoes.

This is a direction document. Concrete work belongs in `TODO.txt`.

## Priority 1: correctness and architecture

### 1. Structured message storage

Stop storing each transcript solely as one growing `wxString`. Each message
should retain:

- Timestamp
- Sender and account
- Target
- Message type
- IRCv3 tags
- Message ID
- Whether it is historical or live
- Batch membership

This enables reliable deduplication, history insertion, filtering, search,
rendering, read markers, replies, and reactions.

### 2. Proper history pagination

- Load older history when scrolling upward.
- Remember the oldest and newest message ID or timestamp.
- Request only missing ranges rather than `LATEST * 100` every time.
- Deduplicate live messages that overlap history.
- Indicate loading and the beginning of available history.
- Discover missed direct-message conversations with `CHATHISTORY TARGETS`.

### 3. Complete channel state

- Track whether a channel is joining, joined, parted, kicked, or failed.
- Handle join failures such as invite-only, banned, bad key, or full channel.
- Track topics, channel modes, user modes, operator and voice prefixes, kicks,
  nick changes, and reconnect state.
- Support server-advertised `CASEMAPPING`, `CHANTYPES`, and `PREFIX` instead of
  assuming ASCII case and `#` channels.

### 4. Robust connection state machine

- Handle nickname collisions interactively instead of remaining in a
  connecting state.
- Time out stalled registration, SASL, TLS, joins, and history requests.
- Handle partial TLS writes correctly.
- Distinguish DNS, TCP, TLS, authentication, registration, and server errors.
- Give actionable failure messages.
- Support server-list failover.

### 5. Protocol tests

Build focused tests for:

- CAP negotiation
- SASL exchanges
- `BATCH` and `CHATHISTORY`
- Nickname collisions
- Reconnects
- Partial IRC lines
- Malformed messages
- `JOIN`, `PART`, `KICK`, `NICK`, and `MODE` state
- History and live-message overlap

A reusable integration harness that starts temporary Ergo instances would be
especially valuable. Keep a small Xvfb GUI smoke test for important dialogs
and basic navigation.

## Priority 2: daily usability

### 6. Unread and activity state

- Bold or mark buffers with unread messages.
- Separate ordinary activity, direct messages, and nickname highlights.
- Show unread counts.
- Remember the last-read position.
- Show a visible separator before the first unread message.

### 7. Desktop notifications

- Notify for direct messages and mentions.
- Optionally notify for ordinary channel messages.
- Suppress notifications when the buffer or application is focused.
- Provide a privacy option to hide message contents.
- Clear notifications when messages are read elsewhere.
- Make notification clicks select the relevant buffer.
- Config option to disable this entirely.

### 8. Input ergonomics

- Keep Up and Down command and message history.
- Complete nicknames with Tab.
- Complete channels and slash commands.
- Support `/me`.
- Handle pasted multiline text safely.
- Support draft multiline messages.

### 9. Essential commands

At minimum:

    /part
    /nick
    /msg
    /me
    /notice
    /topic
    /kick
    /mode
    /whois
    /away
    /quit
    /raw or /quote

Commands should have short built-in usage help and useful error messages.
`/raw` or `/quote` provides an advanced recovery and debugging path.

### 10. Better message rendering

- Render IRC bold, italic, underline, strikethrough, reverse, and colors.
- Render CTCP `ACTION` messages naturally.
- Detect clickable URLs.
- Give nicknames stable, readable colors.
- Clearly distinguish notices, actions, errors, and ordinary messages.
- Copy selected text cleanly.
- Preserve Unicode correctly.

### 11. Buffer management

- Close or part a channel from the tree.
- Close a direct-message buffer.
- Reopen saved buffers.
- Reorder buffers.
- Provide context menus for channel and user operations.
- Search or filter the buffer tree.
- Optionally separate channels and direct messages into categories.

### 12. Logging and search

- Search the current buffer.
- Search all buffers.
- Keep persistent local logs, preferably one file or database per
  configuration.
- Export or copy messages with or without timestamps.
- Provide configurable retention.
- Never log authentication secrets.

WeeChat and Irssi both treat logging and filtering as core daily-use features,
not obscure extras.

## Priority 3: important IRCv3 support

### 13. `echo-message`

Let the server confirm sent messages instead of manufacturing a local echo.
This ensures that the displayed timestamp and content match what the server
accepted, supports multiple connected clients, and avoids discrepancies after
history replay.

### 14. Message IDs and labeled responses

- `msgid`
- `labeled-response`
- `standard-replies`

These make request correlation, history deduplication, and errors substantially
more reliable.

### 15. Account-aware user state

- `account-tag`
- `account-notify`
- `extended-join`
- `away-notify`
- `multi-prefix`
- `userhost-in-names`
- WHOX

This would let the people list show account, away state, hostmask, and all
privilege modes accurately.

### 16. Synchronized read markers

Ergo and bouncers can synchronize which messages have been read by the same
account across multiple clients.

### 17. Better SASL

- SCRAM-SHA-256
- EXTERNAL and client certificates
- Detect the server's advertised mechanism list
- Provide a clear authentication retry flow
- Support account registration and password management

### 18. Modern message features

- Multiline messages
- Replies
- Reactions
- Typing indicators
- Message redaction
- Channel rename
- `MONITOR` for online and offline contacts

Reply and reaction tags are retained as structured protocol state, but their
normal UI should wait for a message-row renderer that can present them
coherently:

- Keep replies in chronological order with a compact preview of the parent.
- Let the preview jump to and briefly highlight the parent when it is loaded.
- Put a cancellable reply preview above the normal message input instead of
  opening a separate editor.
- Render reactions as compact emoji-and-count pills below the parent message.
- Show reacting users from a pill and let the user's own reaction toggle.
- Offer an emoji picker with common choices, search, and an additional plain
  text reaction entry.

Until that renderer exists, let a message context menu prefill `/reply` or
`/react` in the ordinary composer. Keep raw message IDs and textual reaction
bookkeeping out of the transcript itself.

## Priority 4: network and security maturity

### 19. Proxy support

Support SOCKS5 and HTTP CONNECT. Both are common mature-client features,
especially for IRC.

### 20. Better TLS controls

- Show certificate details.
- Trust a specific certificate or fingerprint instead of disabling all
  validation.
- Support client certificates.
- Show a clear warning when validation is disabled.
- Support Strict Transport Security.
- Test and support IPv6.

### 21. Flood control

- Queue outgoing messages.
- Respect server rate limits.
- Avoid reconnect and join storms.
- Handle overly long lines.
- Prevent accidental paste floods.

### 22. Ignore and filtering rules

Generalize the HistServ setting into rules by:

- Nick, account, or hostmask
- Channel or network
- Message type
- Text substring
- Temporary or permanent duration

This is a core feature in both Irssi and WeeChat.

## Priority 5: application maturity

### 23. Configuration safety

- Write configuration atomically.
- Recover gracefully from malformed configuration.
- Version the configuration schema.
- Import and export server configurations explicitly.
- Confirm operating-system key-store deletion behavior.
- Preserve settings across upgrades.

### 24. Accessibility and platform integration

- Add screen-reader labels.
- Provide complete keyboard navigation.
- Test high-DPI displays.
- Test light and dark themes.
- Use native notifications.
- Show unread state in the tray or taskbar.
- Follow macOS and Windows menu conventions.

### 25. Release engineering

- Build and test Linux, Windows, and macOS packages in CI.
- Test package installation.
- Sign installers.
- Provide crash reporting or useful diagnostic logs.
- Provide a debug or raw IRC log that redacts secrets.
- Publish upgrade and release notes.
- Fuzz test the IRC parser.

## Features to deliberately postpone

These appear in established clients, but they are not prerequisites for a
strong initial release:

- DCC file transfers
- Scripting and plugin APIs
- Elaborate themes
- IRC proxy or bouncer mode
- Multiple chat protocols
- Voice or video
- Reactions and typing indicators

## Recommended implementation sequence

1. Structured message model
2. Full buffer and channel state
3. `echo-message` plus message-ID deduplication
4. Paginated history and missed-direct-message discovery
5. Unread and highlight tracking
6. Input history and completion
7. Essential commands
8. Notifications
9. Logging and search
10. Account, away, and user metadata plus synchronized read markers

That sequence would turn the project from a promising protocol prototype into
a dependable daily IRC client.

## References

- [HexChat feature list](https://hexchat.github.io/)
- [WeeChat user guide](https://weechat.org/files/doc/stable/weechat_user.en.html)
- [Irssi highlight documentation](https://irssi.org/documentation/help/hilight/)
- [Irssi ignore documentation](https://irssi.org/documentation/help/ignore/)
- [IRCv3 client capability matrix](https://ircv3.net/software/clients)
- [IRCv3 extension registry](https://ircv3.net/registry)
- [IRCv3 `CHATHISTORY`](https://ircv3.net/specs/extensions/chathistory.html)
- [IRCv3 `echo-message`](https://ircv3.net/specs/extensions/echo-message.html)
- [IRCv3 read markers](https://ircv3.net/specs/extensions/read-marker)
