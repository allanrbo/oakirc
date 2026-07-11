#include "ircmessage.h"

#include <sstream>

namespace {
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
