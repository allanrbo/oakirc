#include "ircmessage.h"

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

bool TestPrivmsg() {
    //
    // Arrange
    //
    std::string line = ":alice!user@example.com privmsg #chat :hello there";

    //
    // Act
    //
    auto message = IrcMessage::Parse(line);

    //
    // Assert
    //
    return Check(message.Nick() == "alice", "nick was not parsed") &&
           Check(message.command == "PRIVMSG", "case-insensitive command was not normalized") &&
           Check(message.params.size() == 2, "parameter count was incorrect") &&
           Check(message.params[0] == "#chat", "target was not parsed") &&
           Check(message.params[1] == "hello there", "trailing parameter was not parsed");
}

bool TestMessageTags() {
    //
    // Arrange
    //
    std::string line = "@time=2026-07-11T01:02:03.000Z;example=a\\sb\\:c :server NOTICE nick :hello";

    //
    // Act
    //
    auto message = IrcMessage::Parse(line);

    //
    // Assert
    //
    return Check(message.tags["time"] == "2026-07-11T01:02:03.000Z", "time tag was not parsed") &&
           Check(message.tags["example"] == "a b;c", "tag escapes were not parsed") &&
           Check(message.command == "NOTICE", "tagged command was not parsed");
}

bool TestPartialLines() {
    //
    // Arrange
    //
    std::string received = ":alice PRIVMSG #test :one\r\n:bob PRIVMSG #test :par";

    //
    // Act
    //
    auto first = ExtractIrcLines(received);
    received += "tial\r\n";
    auto second = ExtractIrcLines(received);

    //
    // Assert
    //
    return Check(first.size() == 1 && first[0] == ":alice PRIVMSG #test :one",
                   "complete line was not extracted") &&
           Check(second.size() == 1 && second[0] == ":bob PRIVMSG #test :partial",
                   "fragmented line was not reassembled") &&
           Check(received.empty(), "received buffer was not consumed");
}

bool TestMalformedMessage() {
    //
    // Arrange
    //
    std::string line = "@broken-tag-without-command";

    //
    // Act
    //
    auto message = IrcMessage::Parse(line);

    //
    // Assert
    //
    return Check(message.command.empty(), "malformed tagged message produced a command") &&
           Check(message.params.empty(), "malformed tagged message produced parameters");
}

bool TestFormattingRemoval() {
    //
    // Arrange
    //
    std::string text = "\x02" "Bold\x0f and \x03" "04,12colored\x03 text, preserved UTF-8: \xc3\xa6";

    //
    // Act
    //
    auto plain = StripIrcFormatting(text);

    //
    // Assert
    //
    return Check(plain == "Bold and colored text, preserved UTF-8: \xc3\xa6", "formatting was not removed");
}

bool TestMultilineFormattingRemoval() {
    //
    // Arrange
    //
    std::string text = "first line\n\x02" "second line";

    //
    // Act
    //
    auto plain = StripIrcFormatting(text);

    //
    // Assert
    //
    return Check(plain == "first line\nsecond line", "multiline text was not preserved");
}

bool TestMultilineIndentation() {
    //
    // Arrange
    //
    std::string text = "first line\nsecond line\nthird line";

    //
    // Act
    //
    auto indented = IndentContinuationLines(text, 12);

    //
    // Assert
    //
    return Check(
            indented == "first line\n            second line\n            third line",
            "multiline continuation indentation was incorrect");
}

bool TestFormattingSpans() {
    //
    // Arrange
    //
    std::string text = "plain \x02" "bold \x1d" "italic\x1d\x02 \x03" "04,12red \x04" "12ab34hex";

    //
    // Act
    //
    auto spans = ParseIrcFormatting(text);

    //
    // Assert
    //
    return Check(spans.size() == 6, "formatting span count was incorrect") &&
           Check(spans[0].text == "plain " && !spans[0].bold, "plain span was incorrect") &&
           Check(spans[1].text == "bold " && spans[1].bold, "bold span was incorrect") &&
           Check(spans[2].text == "italic" && spans[2].bold && spans[2].italic,
                   "combined formatting was incorrect") &&
           Check(spans[4].foreground == "04" && spans[4].background == "12",
                   "numeric colors were incorrect") &&
           Check(spans[5].foreground == "#12ab34", "hex color was incorrect");
}

bool TestStructuredMessageFormatting() {
    //
    // Arrange
    //
    BufferMessage message;
    message.timestamp = "2026-07-12T09:15:30.000Z";
    message.sender = "alice";
    message.account = "alice-account";
    message.target = "#chat";
    message.type = MessageType::Chat;
    message.text = "hello there";
    message.tags = {{"account", "alice-account"}, {"msgid", "message-123"}};
    message.message_id = "message-123";
    message.batch = "history-42";
    message.response_label = "privmsg-7";
    message.historical = true;

    //
    // Act
    //
    auto formatted = FormatBufferMessage(message);

    //
    // Assert
    //
    return Check(formatted == "[09:15] <alice> hello there", "structured message was not formatted") &&
           Check(message.account == "alice-account", "account was not retained") &&
           Check(message.target == "#chat", "target was not retained") &&
           Check(message.tags.at("msgid") == "message-123", "IRCv3 tags were not retained") &&
           Check(message.message_id == "message-123", "message ID was not retained") &&
           Check(message.batch == "history-42", "batch was not retained") &&
           Check(message.response_label == "privmsg-7", "response label was not retained") &&
           Check(message.historical, "historical state was not retained");
}

bool TestCaseMapping() {
    //
    // Arrange
    //
    std::string upper = "ALICE[\\^";

    //
    // Act
    //
    auto ascii = IrcCasefold(upper, "ascii");
    auto strict = IrcCasefold(upper, "strict-rfc1459");
    auto rfc1459 = IrcCasefold(upper, "rfc1459");

    //
    // Assert
    //
    return Check(ascii == "alice[\\^", "ASCII case mapping was incorrect") &&
           Check(strict == "alice{|^", "strict RFC1459 case mapping was incorrect") &&
           Check(rfc1459 == "alice{|~", "RFC1459 case mapping was incorrect");
}

bool TestOutboundLineValidation() {
    //
    // Arrange
    //
    std::string longest(510, 'a');

    //
    // Act
    //
    auto valid = IrcLineError(longest);
    auto oversized = IrcLineError(longest + "a");
    auto cr = IrcLineError("a\rb");
    auto lf = IrcLineError("a\nb");
    auto nul = IrcLineError(std::string("a\0b", 3));

    //
    // Assert
    //
    return Check(valid == nullptr, "valid maximum length rejected") &&
            Check(oversized != nullptr, "oversized line accepted") &&
            Check(cr && lf && nul, "embedded control character accepted");
}

bool TestProtocolSecretRedaction() {
    //
    // Arrange
    //
    std::vector<std::pair<std::string, std::string>> lines = {
            {"AUTHENTICATE dGVzdAB0ZXN0AHNlY3JldA==", "AUTHENTICATE [redacted]"},
            {"AUTHENTICATE +", "AUTHENTICATE +"},
            {"@label=one REGISTER account * secret", "@label=one REGISTER account * [redacted]"},
            {"OPER alice ", "OPER alice "},
            {"REGISTER alice * ", "REGISTER alice * "},
            {"PRIVMSG NickServ@services :continued", "PRIVMSG NickServ@services :[redacted]"},
            {"NOTICE bob,nickserv :continued", "NOTICE bob,nickserv :[redacted]"},
            {"OPER alice secret", "OPER alice [redacted]"},
            {"PASS :secret", "PASS [redacted]"},
            {":alice!u@h PRIVMSG NickServ :IDENTIFY account secret",
                    ":alice!u@h PRIVMSG NickServ :[redacted]"},
            {"NICKSERV IDENTIFY account secret", "NICKSERV [redacted]"},
            {"@time=now :alice!u@h PRIVMSG NickServ :SET always-on true secret",
                    "@time=now :alice!u@h PRIVMSG NickServ :[redacted]"},
            {":alice!u@h PRIVMSG #chat :ordinary message",
                    ":alice!u@h PRIVMSG #chat :ordinary message"}};

    //
    // Act and assert
    //
    for (auto &line : lines) {
        if (!Check(RedactIrcLine(line.first) == line.second, "protocol secret redaction was incorrect")) {
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    if (!TestPrivmsg() || !TestMessageTags() || !TestPartialLines() || !TestMalformedMessage() ||
            !TestFormattingRemoval() || !TestMultilineFormattingRemoval() ||
            !TestMultilineIndentation() || !TestFormattingSpans() ||
            !TestStructuredMessageFormatting() || !TestCaseMapping() ||
            !TestOutboundLineValidation() || !TestProtocolSecretRedaction()) {
        return 1;
    }
    return 0;
}
