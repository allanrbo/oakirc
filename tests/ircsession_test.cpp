#include "ircsession.h"

#include <iostream>
#include <string>

namespace {
bool Check(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << message << '\n';
        return false;
    }
    return true;
}

bool TestCapabilityNegotiation() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.config.account = "allan";
    auto message = IrcMessage::Parse(
            ":server CAP * LS :batch draft/chathistory echo-message sasl labeled-response");

    //
    // Act
    //
    auto actions = session.HandleCapabilityMessage(server, message);

    //
    // Assert
    //
    return Check(actions.lines.size() == 1, "CAP negotiation did not produce one request") &&
           Check(
                   actions.lines[0] ==
                           "CAP REQ :batch draft/chathistory echo-message labeled-response sasl",
                   "CAP request was incorrect") &&
           Check(!actions.disconnect_reason.has_value(), "supported SASL caused a disconnect") &&
           Check(server.offered_capabilities.count("draft/chathistory") == 1,
                   "offered capability was not retained");
}

bool TestChannelStateAndModes() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    auto buffer = session.EnsureBuffer(server, "#chat", BufferKind::Channel).buffer;
    session.AddPerson(server, *buffer, "alice");
    auto mode = IrcMessage::Parse(":operator MODE #chat +o alice");

    //
    // Act
    //
    auto people_changed = session.ApplyMode(server, mode);
    session.SetChannelState(server, "#chat", ChannelState::Joined, std::chrono::steady_clock::now());

    //
    // Assert
    //
    return Check(people_changed, "channel mode did not report a people-list change") &&
           Check(buffer->people.size() == 1, "channel member disappeared") &&
           Check(buffer->people[0].prefixes == "@", "operator prefix was not applied") &&
           Check(buffer->channel_state == ChannelState::Joined, "channel state was not applied");
}

bool TestHistoryRequest() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.enabled_capabilities = {"batch", "draft/chathistory"};
    server.history_limit = 1000;
    auto now = std::chrono::steady_clock::now();

    //
    // Act
    //
    auto request = session.PrepareLatestHistory(server, "#chat", now);

    //
    // Assert
    //
    return Check(request.buffer_created, "history did not create its destination buffer") &&
           Check(request.state_changed, "history request state was not reported") &&
           Check(request.buffer->history_loading, "history buffer was not marked as loading") &&
           Check(request.buffer->history_request_initial, "initial history request was not marked") &&
           Check(
                   request.line == "CHATHISTORY LATEST #chat * 1000",
                   "history command was incorrect");
}

bool TestHistoricalMessageRouting() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.history_batches["history-1"] = HistoryBatch();
    auto source = IrcMessage::Parse(
            "@batch=history-1;time=2026-07-15T12:00:00.000Z;msgid=42 "
            ":alice PRIVMSG #chat :hello");

    //
    // Act
    //
    auto route = session.RouteMessage(server, source);
    auto message = session.MessageFromIrc(
            server, "#chat", MessageType::Chat, source, source.params[1], "unused");

    //
    // Assert
    //
    return Check(route == IrcMessageRoute::Chat, "historical chat was routed away from chat handling") &&
           Check(message.historical, "history batch membership was not retained") &&
           Check(message.message_id == "42", "historical message ID was not retained") &&
           Check(message.timestamp == "2026-07-15T12:00:00.000Z", "server timestamp was not retained");
}

bool TestSelfJoinVisibility() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.config.nickname = "allan";
    auto self_join = IrcMessage::Parse(":allan!u@h JOIN #chat");
    auto other_join = IrcMessage::Parse(":alice!u@h JOIN #chat");

    //
    // Act
    //
    auto display_self = session.ShouldDisplayJoin(server, self_join);
    auto display_other = session.ShouldDisplayJoin(server, other_join);

    //
    // Assert
    //
    return Check(!display_self, "self-JOIN was marked for display") &&
           Check(display_other, "another user's JOIN was suppressed");
}

bool TestWhoxUserState() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    auto buffer = session.EnsureBuffer(server, "#chat", BufferKind::Channel).buffer;
    session.AddPerson(server, *buffer, "alice");
    auto reply = IrcMessage::Parse(
            ":server 354 me 152 #chat username hostname alice Hr alice-account");

    //
    // Act
    //
    session.ApplyUserStateMessage(server, reply);

    //
    // Assert
    //
    return Check(buffer->people[0].account == "alice-account", "WHOX account field was incorrect") &&
           Check(buffer->people[0].username == "username", "WHOX username field was incorrect") &&
           Check(buffer->people[0].hostname == "hostname", "WHOX hostname field was incorrect") &&
           Check(!buffer->people[0].away, "WHOX here flag was treated as away");
}
}  // namespace

int main() {
    if (!TestCapabilityNegotiation() || !TestChannelStateAndModes() || !TestHistoryRequest() ||
            !TestHistoricalMessageRouting() || !TestSelfJoinVisibility() || !TestWhoxUserState()) {
        return 1;
    }
    return 0;
}
