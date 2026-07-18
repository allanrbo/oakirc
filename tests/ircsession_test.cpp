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
    server.sasl_password_available = true;
    auto message = IrcMessage::Parse(
            ":server CAP * LS :batch draft/chathistory draft/read-marker echo-message sasl labeled-response");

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
                           "CAP REQ :batch draft/chathistory echo-message draft/read-marker labeled-response sasl",
                   "CAP request was incorrect") &&
           Check(!actions.disconnect_reason.has_value(), "supported SASL caused a disconnect") &&
           Check(server.offered_capabilities.count("draft/chathistory") == 1,
                   "offered capability was not retained");
}

bool TestExternalSaslSelection() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.config.account = "allan";
    server.config.client_certificate = "/tmp/client.pem";
    server.sasl_password_available = true;
    session.HandleCapabilityMessage(
            server, IrcMessage::Parse(":server CAP * LS :sasl=PLAIN,EXTERNAL"));

    //
    // Act
    //
    auto actions = session.HandleCapabilityMessage(
            server, IrcMessage::Parse(":server CAP * ACK :sasl"));

    //
    // Assert
    //
    return Check(actions.lines.size() == 1 && actions.lines[0] == "AUTHENTICATE EXTERNAL",
                   "client certificate did not select SASL EXTERNAL") &&
           Check(server.sasl_mechanism == "EXTERNAL", "selected SASL mechanism was not retained");
}

bool TestScramSaslSelection() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.config.account = "allan";
    server.sasl_password_available = true;
    server.sasl_scram_available = true;
    session.HandleCapabilityMessage(
            server, IrcMessage::Parse(":server CAP * LS :sasl=PLAIN,SCRAM-SHA-256"));

    //
    // Act
    //
    auto actions = session.HandleCapabilityMessage(
            server, IrcMessage::Parse(":server CAP * ACK :sasl"));

    //
    // Assert
    //
    return Check(actions.lines.size() == 1 && actions.lines[0] == "AUTHENTICATE SCRAM-SHA-256",
                   "password authentication did not prefer SCRAM-SHA-256");
}

bool TestReadMarkers() {
    //
    // Arrange
    //
    IrcSession session;
    Buffer buffer;
    for (auto timestamp : {"2026-07-17T10:00:00.000Z", "2026-07-17T10:01:00.000Z"}) {
        BufferMessage message;
        message.timestamp = timestamp;
        message.message_id = timestamp;
        message.type = MessageType::Chat;
        message.tags["time"] = timestamp;
        buffer.messages.push_back(message);
    }

    //
    // Act
    //
    auto applied = session.ApplyReadMarker(buffer, "2026-07-17T10:00:00.000Z");
    auto ignored = session.ApplyReadMarker(buffer, "2026-07-17T09:59:00.000Z");
    auto latest = session.LatestReadMarkerTimestamp(buffer);

    //
    // Assert
    //
    return Check(applied, "new server read marker was ignored") &&
           Check(!ignored, "older server read marker moved the cursor backwards") &&
           Check(buffer.last_read_message_id == "2026-07-17T10:00:00.000Z",
                   "read marker did not resolve to the referenced message") &&
           Check(latest == "2026-07-17T10:01:00.000Z",
                   "latest server timestamp was not selected for MARKREAD");
}

bool TestCapabilityChanges() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.enabled_capabilities = {"echo-message"};
    auto acknowledgement = IrcMessage::Parse(":server cap nick ack :-echo-message batch");
    auto added = IrcMessage::Parse(":server CAP nick NEW :draft/example=value");
    auto removed = IrcMessage::Parse(":server CAP nick DEL :draft/example");

    //
    // Act
    //
    session.HandleCapabilityMessage(server, acknowledgement);
    session.HandleCapabilityMessage(server, added);
    auto offered_value = server.offered_capability_values["draft/example"];
    session.HandleCapabilityMessage(server, removed);

    //
    // Assert
    //
    return Check(server.enabled_capabilities.count("echo-message") == 0,
                   "disabled capability remained enabled") &&
           Check(server.enabled_capabilities.count("batch") == 1,
                   "acknowledged capability was not enabled") &&
           Check(offered_value == "value", "new capability value was not retained") &&
           Check(server.offered_capabilities.count("draft/example") == 0,
                   "withdrawn capability remained offered");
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

bool TestPeopleRemainSorted() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    auto buffer = session.EnsureBuffer(server, "#chat", BufferKind::Channel).buffer;

    //
    // Act
    //
    session.AddPerson(server, *buffer, "carol");
    session.AddPerson(server, *buffer, "@Alice");
    session.AddPerson(server, *buffer, "bob");
    session.AddPerson(server, *buffer, "+bob");

    //
    // Assert
    //
    return Check(buffer->people.size() == 3, "duplicate channel member was inserted") &&
           Check(buffer->people[0].nick == "Alice", "first channel member was not sorted") &&
           Check(buffer->people[1].nick == "bob", "second channel member was not sorted") &&
           Check(buffer->people[1].prefixes == "+", "existing channel prefixes were not refreshed") &&
           Check(buffer->people[2].nick == "carol", "third channel member was not sorted");
}

bool TestMalformedSaslFailure() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.sasl_in_progress = true;
    auto malformed = IrcMessage::Parse(":server 904");

    //
    // Act
    //
    auto route = session.RouteMessage(server, malformed);

    //
    // Assert
    //
    return Check(route == IrcMessageRoute::None,
            "parameterless SASL failure was routed to a handler requiring parameters");
}

bool TestMessageIndex() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    BufferMessage identified;
    identified.message_id = "message-1";
    identified.timestamp = "2026-07-16T12:00:00.000Z";
    identified.sender = "alice";
    identified.target = "#chat";
    identified.text = "identified";
    server.messages.push_back(identified);
    BufferMessage untagged;
    untagged.timestamp = "2026-07-16T12:01:00.000Z";
    untagged.sender = "bob";
    untagged.target = "#chat";
    untagged.text = "untagged";
    server.buffers["#chat"].messages.push_back(untagged);

    //
    // Act
    //
    session.RebuildMessageIndex(server);
    auto has_identified = session.HasMessage(server, identified);
    auto has_untagged = session.HasMessage(server, untagged);
    session.UnindexMessage(server, untagged);

    //
    // Assert
    //
    return Check(has_identified, "message ID was not indexed") &&
           Check(has_untagged, "untagged message content was not indexed") &&
           Check(!session.HasMessage(server, untagged), "removed message remained indexed");
}

bool TestNewerHistoryRequest() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    server.enabled_capabilities = {"batch", "draft/chathistory"};
    server.history_limit = 1000;
    BufferMessage latest;
    latest.message_id = "message-42";
    latest.type = MessageType::Chat;
    server.buffers["#chat"].messages.push_back(latest);

    //
    // Act
    //
    auto request = session.PrepareNewerHistory(
            server, "#chat", std::chrono::steady_clock::now());

    //
    // Assert
    //
    return Check(request.line == "CHATHISTORY AFTER #chat msgid=message-42 1000",
                   "newer history command was incorrect") &&
           Check(request.buffer->history_request_newer,
                   "newer history request state was not retained");
}

bool TestPendingEchoCorrelation() {
    //
    // Arrange
    //
    IrcSession session;
    Buffer buffer;
    BufferMessage first;
    first.type = MessageType::Chat;
    first.text = "identical";
    first.response_label = "privmsg-1";
    first.pending_echo = true;
    buffer.messages.push_back(first);
    BufferMessage second = first;
    second.response_label = "privmsg-2";
    buffer.messages.push_back(second);
    BufferMessage confirmed = second;
    confirmed.pending_echo = false;

    //
    // Act
    //
    auto matched = session.PendingEchoIndex(buffer, confirmed);
    confirmed.response_label.clear();
    auto ambiguous = session.PendingEchoIndex(buffer, confirmed);

    //
    // Assert
    //
    return Check(matched == 1, "response label matched the wrong identical pending echo") &&
           Check(!ambiguous.has_value(), "unlabeled echo matched labeled pending output");
}

bool TestBufferCaseMapping() {
    //
    // Arrange
    //
    IrcSession session;
    ServerState server;
    auto original = session.EnsureBuffer(server, "#Chat[", BufferKind::Channel).buffer;

    //
    // Act
    //
    auto rfc1459_match = session.EnsureBuffer(server, "#chat{", BufferKind::Channel);
    session.ApplyISupport(server, IrcMessage::Parse(":test 005 me CASEMAPPING=ascii :supported"));
    auto ascii_case_match = session.EnsureBuffer(server, "#CHAT[", BufferKind::Channel);
    auto ascii_symbol_difference = session.EnsureBuffer(server, "#chat{", BufferKind::Channel);

    //
    // Assert
    //
    return Check(rfc1459_match.buffer == original && !rfc1459_match.created,
                   "RFC1459-equivalent buffer created a duplicate") &&
           Check(ascii_case_match.buffer == original && !ascii_case_match.created,
                   "ASCII case variant created a duplicate") &&
           Check(ascii_symbol_difference.created && ascii_symbol_difference.buffer != original,
                   "ASCII CASEMAPPING treated distinct symbols as equivalent");
}
}  // namespace

int main() {
    if (!TestCapabilityNegotiation() || !TestExternalSaslSelection() || !TestScramSaslSelection() ||
            !TestChannelStateAndModes() || !TestHistoryRequest() ||
            !TestHistoricalMessageRouting() || !TestSelfJoinVisibility() || !TestWhoxUserState() ||
            !TestPeopleRemainSorted() || !TestMalformedSaslFailure() || !TestMessageIndex() ||
            !TestNewerHistoryRequest() || !TestPendingEchoCorrelation() || !TestBufferCaseMapping() ||
            !TestReadMarkers() || !TestCapabilityChanges()) {
        return 1;
    }
    return 0;
}
