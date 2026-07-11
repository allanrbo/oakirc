#ifndef IRCMESSAGE_H
#define IRCMESSAGE_H

#include <map>
#include <string>
#include <vector>

struct IrcMessage {
    std::map<std::string, std::string> tags;
    std::string prefix;
    std::string command;
    std::vector<std::string> params;

    static IrcMessage Parse(const std::string &line);
    std::string Nick() const;
};

std::string StripIrcFormatting(const std::string &text);

#endif  // IRCMESSAGE_H
