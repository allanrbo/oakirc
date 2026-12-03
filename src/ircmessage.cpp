#include "ircmessage.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace {
bool IsHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

std::string UnescapeTag(const std::string &value) {
    std::string result;
    bool escaped = false;

    // Decode IRCv3 tag escapes while copying ordinary bytes unchanged.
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

std::string Lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return std::tolower(c);
    });
    return value;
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
    std::transform(message.command.begin(), message.command.end(), message.command.begin(), [](unsigned char c) {
        return std::toupper(c);
    });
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
    // Prefix searchable plain text with the compact display timestamp.
    std::string timestamp;
    if (message.timestamp.size() >= 16 && message.timestamp[10] == 'T') {
        timestamp = "[" + message.timestamp.substr(11, 5) + "] ";
    }

    if (message.type == MessageType::Chat) {
        return timestamp + "<" + message.sender + "> " + StripIrcFormatting(message.text);
    }
    if (message.type == MessageType::Notice) {
        return timestamp + "-" + message.sender + "- " + StripIrcFormatting(message.text);
    }
    if (message.type == MessageType::Action) {
        return timestamp + "* " + message.sender + " " + StripIrcFormatting(message.text);
    }
    return timestamp + StripIrcFormatting(message.text);
}

const char *IrcLineError(const std::string &line) {
    if (line.find_first_of("\r\n\0", 0, 3) != std::string::npos) {
        return "IRC commands cannot contain line breaks or NUL bytes.";
    }
    if (line.size() > 510) {
        return "IRC command exceeds the 512-byte protocol limit.";
    }
    return nullptr;
}

bool IsNickServTarget(const std::string &target) {
    size_t start = 0;
    while (start < target.size()) {
        auto end = target.find(',', start);
        auto nick_end = std::min(end, target.find('@', start));
        if (Lowercase(target.substr(start, nick_end - start)) == "nickserv") {
            return true;
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return false;
}

bool BufferMessage::IsNickServCommand() const {
    return (type == MessageType::Chat || type == MessageType::Notice || type == MessageType::Action) &&
            IsNickServTarget(target) && !IsNickServTarget(sender);
}

std::string RedactIrcLine(const std::string &line) {
    auto redacted = line;

    // Locate the command after optional IRCv3 tags and a source prefix.
    size_t command_start = 0;
    if (!redacted.empty() && redacted[0] == '@') {
        command_start = redacted.find(' ');
        if (command_start == std::string::npos) {
            return redacted;
        }
        ++command_start;
    }
    while (command_start < redacted.size() && redacted[command_start] == ' ') {
        ++command_start;
    }
    if (command_start < redacted.size() && redacted[command_start] == ':') {
        command_start = redacted.find(' ', command_start);
        if (command_start == std::string::npos) {
            return redacted;
        }
        ++command_start;
    }
    command_start = redacted.find_first_not_of(' ', command_start);
    if (command_start == std::string::npos) {
        return redacted;
    }
    auto command_end = redacted.find(' ', command_start);
    auto command = Lowercase(redacted.substr(command_start, command_end - command_start));
    if (command_end == std::string::npos) {
        return redacted;
    }

    // Hide commands whose complete argument is an authentication secret.
    auto argument_start = redacted.find_first_not_of(' ', command_end);
    if (argument_start == std::string::npos) {
        return redacted;
    }
    if ((command == "authenticate" && redacted.substr(argument_start) != "+") || command == "pass") {
        redacted.replace(argument_start, std::string::npos, "[redacted]");
        return redacted;
    }

    // Preserve the OPER name and REGISTER identity while hiding their passwords.
    if (command == "oper" || command == "register") {
        auto password_start = redacted.find(' ', argument_start);
        if (command == "register") {
            auto email_start = redacted.find_first_not_of(' ', password_start);
            password_start = redacted.find(' ', email_start);
        }
        password_start = redacted.find_first_not_of(' ', password_start);
        if (password_start != std::string::npos) {
            redacted.replace(password_start, std::string::npos, "[redacted]");
        }
        return redacted;
    }

    // Locate a NickServ command sent through PRIVMSG or a direct service alias.
    size_t message_start = std::string::npos;
    if (command == "privmsg" || command == "notice") {
        auto target_end = redacted.find(' ', argument_start);
        if (target_end == std::string::npos ||
                !IsNickServTarget(redacted.substr(argument_start, target_end - argument_start))) {
            return redacted;
        }
        message_start = redacted.find_first_not_of(' ', target_end);
    } else if (command == "nickserv" || command == "ns") {
        message_start = argument_start;
    } else {
        return redacted;
    }
    if (message_start == std::string::npos) {
        return redacted;
    }
    if (redacted[message_start] == ':') {
        ++message_start;
    }
    redacted.replace(message_start, std::string::npos, "[redacted]");
    return redacted;
}

std::string IndentContinuationLines(const std::string &text, size_t width) {
    // Insert the visible message-prefix width after each logical line break.
    std::string result;
    result.reserve(text.size());
    for (char character : text) {
        result += character;
        if (character == '\n') {
            result.append(width, ' ');
        }
    }
    return result;
}

std::vector<IrcTextSpan> ParseIrcFormatting(const std::string &text) {
    // Accumulate text under the current IRC formatting state.
    std::vector<IrcTextSpan> spans;
    IrcTextSpan current;
    auto flush = [&]() {
        if (!current.text.empty()) {
            spans.push_back(current);
            current.text.clear();
        }
    };

    size_t position = 0;
    while (position < text.size()) {
        unsigned char c = text[position++];

        // Toggle text styles and reset them at IRC control codes.
        if (c == 0x02 || c == 0x1d || c == 0x1f || c == 0x1e || c == 0x16 || c == 0x0f) {
            flush();
            if (c == 0x02) {
                current.bold = !current.bold;
            } else if (c == 0x1d) {
                current.italic = !current.italic;
            } else if (c == 0x1f) {
                current.underline = !current.underline;
            } else if (c == 0x1e) {
                current.strikethrough = !current.strikethrough;
            } else if (c == 0x16) {
                current.reverse = !current.reverse;
            } else {
                current = IrcTextSpan();
            }
            continue;
        }

        // Parse numeric or hexadecimal foreground and background colours.
        if (c == 0x03 || c == 0x04) {
            flush();
            size_t digits = c == 0x03 ? 2 : 6;
            bool hex = c == 0x04;
            size_t start = position;
            while (position < text.size() && position - start < digits &&
                    (hex ? IsHexDigit(text[position]) :
                           std::isdigit(static_cast<unsigned char>(text[position])))) {
                ++position;
            }
            current.foreground = text.substr(start, position - start);
            current.background.clear();
            if (position < text.size() && text[position] == ',' && position + 1 < text.size() &&
                    (hex ? IsHexDigit(text[position + 1]) :
                           std::isdigit(static_cast<unsigned char>(text[position + 1])))) {
                ++position;
                start = position;
                while (position < text.size() && position - start < digits &&
                        (hex ? IsHexDigit(text[position]) :
                               std::isdigit(static_cast<unsigned char>(text[position])))) {
                    ++position;
                }
                current.background = text.substr(start, position - start);
            }
            if (hex) {
                if (!current.foreground.empty()) {
                    current.foreground = "#" + current.foreground;
                }
                if (!current.background.empty()) {
                    current.background = "#" + current.background;
                }
            }
            continue;
        }

        // Preserve visible text and line breaks, dropping other controls.
        if (c == '\n') {
            current.text += '\n';
        } else if (c >= 0x20 && c != 0x7f) {
            current.text += static_cast<char>(c);
        }
    }
    flush();
    return spans;
}

std::vector<std::string> ExtractIrcLines(std::string &received) {
    // Consume complete IRC lines and leave the trailing fragment buffered.
    std::vector<std::string> lines;
    size_t line_end;
    while ((line_end = received.find("\r\n")) != std::string::npos) {
        lines.push_back(received.substr(0, line_end));
        received.erase(0, line_end + 2);
    }
    return lines;
}

std::string IrcCasefold(std::string value, const std::string &case_mapping) {
    // Apply the server-advertised IRC case mapping in place.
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
    for (auto &span : ParseIrcFormatting(text)) {
        result += span.text;
    }
    return result;
}
