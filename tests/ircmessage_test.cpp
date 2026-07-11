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
    std::string line = ":alice!user@example.com PRIVMSG #chat :hello there";

    //
    // Act
    //
    auto message = IrcMessage::Parse(line);

    //
    // Assert
    //
    return Check(message.Nick() == "alice", "nick was not parsed") &&
           Check(message.command == "PRIVMSG", "command was not parsed") &&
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
}  // namespace

int main() {
    if (!TestPrivmsg() || !TestMessageTags() || !TestFormattingRemoval()) {
        return 1;
    }
    return 0;
}
