#include "ircmessage.h"

#include <cctype>
#include <sstream>

namespace {
bool IsHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

size_t ConsumeColor(const std::string &text, size_t position, size_t digits, bool hex) {
    size_t count = 0;
    while (position < text.size() && count < digits &&
            (hex ? IsHexDigit(text[position]) : std::isdigit(static_cast<unsigned char>(text[position])))) {
        ++position;
        ++count;
    }

    // A comma only belongs to the color sequence when a background color follows it.
    if (position < text.size() && text[position] == ',' && position + 1 < text.size() &&
            (hex ? IsHexDigit(text[position + 1]) :
                   std::isdigit(static_cast<unsigned char>(text[position + 1])))) {
        ++position;
        count = 0;
        while (position < text.size() && count < digits &&
                (hex ? IsHexDigit(text[position]) :
                       std::isdigit(static_cast<unsigned char>(text[position])))) {
            ++position;
            ++count;
        }
    }
    return position;
}

std::string UnescapeTag(const std::string &value) {
    std::string result;
    bool escaped = false;
    for (char c : value) {
        if (!escaped && c == '\\') {
            escaped = true;
            continue;
        }

        if (escaped) {
            if (c == ':') {
                result += ';';
            } else if (c == 's') {
                result += ' ';
            } else if (c == 'r') {
                result += '\r';
            } else if (c == 'n') {
                result += '\n';
            } else {
                result += c;
            }
            escaped = false;
            continue;
        }

        result += c;
    }

    return result;
}
}  // namespace

IrcMessage IrcMessage::Parse(const std::string &line) {
    IrcMessage message;
    std::string remaining = line;

    // Parse IRCv3 message tags.
    if (!remaining.empty() && remaining[0] == '@') {
        auto end = remaining.find(' ');
        std::istringstream tags(remaining.substr(1, end - 1));
        std::string tag;
        while (std::getline(tags, tag, ';')) {
            auto equals = tag.find('=');
            if (equals == std::string::npos) {
                message.tags[tag] = "";
            } else {
                message.tags[tag.substr(0, equals)] = UnescapeTag(tag.substr(equals + 1));
            }
        }
        remaining = end == std::string::npos ? "" : remaining.substr(end + 1);
    }

    // Parse the optional source prefix.
    if (!remaining.empty() && remaining[0] == ':') {
        auto end = remaining.find(' ');
        message.prefix = remaining.substr(1, end - 1);
        remaining = end == std::string::npos ? "" : remaining.substr(end + 1);
    }

    // Parse the command and parameters.
    auto command_end = remaining.find(' ');
    message.command = remaining.substr(0, command_end);
    remaining = command_end == std::string::npos ? "" : remaining.substr(command_end + 1);
    while (!remaining.empty()) {
        if (remaining[0] == ':') {
            message.params.push_back(remaining.substr(1));
            break;
        }

        auto end = remaining.find(' ');
        message.params.push_back(remaining.substr(0, end));
        if (end == std::string::npos) {
            break;
        }
        remaining = remaining.substr(end + 1);
        while (!remaining.empty() && remaining[0] == ' ') {
            remaining.erase(0, 1);
        }
    }

    return message;
}

std::string IrcMessage::Nick() const {
    auto end = this->prefix.find('!');
    return this->prefix.substr(0, end);
}

std::string FormatBufferMessage(const BufferMessage &message) {
    std::string timestamp;
    if (message.timestamp.size() >= 16 && message.timestamp[10] == 'T') {
        timestamp = "[" + message.timestamp.substr(11, 5) + "] ";
    }

    if (message.type == MessageType::Chat) {
        return timestamp + "<" + message.sender + "> " + message.text;
    }
    if (message.type == MessageType::Notice) {
        return timestamp + "-" + message.sender + "- " + message.text;
    }
    if (message.type == MessageType::Action) {
        return timestamp + "* " + message.sender + " " + message.text;
    }
    return timestamp + message.text;
}

std::string IrcCasefold(std::string value, const std::string &case_mapping) {
    for (char &c : value) {
        if (c >= 'A' && c <= 'Z') {
            c = c - 'A' + 'a';
        } else if (case_mapping != "ascii" && c == '[') {
            c = '{';
        } else if (case_mapping != "ascii" && c == ']') {
            c = '}';
        } else if (case_mapping != "ascii" && c == '\\') {
            c = '|';
        } else if (case_mapping == "rfc1459" && c == '^') {
            c = '~';
        }
    }
    return value;
}

bool IrcEquals(const std::string &left, const std::string &right, const std::string &case_mapping) {
    return IrcCasefold(left, case_mapping) == IrcCasefold(right, case_mapping);
}

std::string StripIrcFormatting(const std::string &text) {
    std::string result;
    size_t position = 0;
    while (position < text.size()) {
        unsigned char c = text[position];
        if (c == 0x03) {
            position = ConsumeColor(text, position + 1, 2, false);
            continue;
        }
        if (c == 0x04) {
            position = ConsumeColor(text, position + 1, 6, true);
            continue;
        }
        if (c == '\n') {
            result += '\n';
            ++position;
            continue;
        }
        if (c < 0x20 || c == 0x7f) {
            ++position;
            continue;
        }
        result += text[position];
        ++position;
    }
    return result;
}
