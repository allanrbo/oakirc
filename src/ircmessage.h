#ifndef IRCMESSAGE_H
#define IRCMESSAGE_H

#include <map>
#include <set>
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

enum class MessageType {
    Chat,
    Notice,
    Action,
    Join,
    Part,
    Status,
    Error
};

struct BufferMessage {
    // Preserve the normalized message identity and visible content.
    std::string timestamp;
    std::string sender;
    std::string source;
    std::string account;
    std::string target;
    MessageType type = MessageType::Status;
    std::string text;

    // Retain IRCv3 metadata used for deduplication and message features.
    std::map<std::string, std::string> tags;
    std::string message_id;
    std::string batch;
    std::string response_label;
    std::string reply_to;
    std::map<std::string, std::set<std::string>> reactions;
    bool historical = false;
    bool unread_replay = false;
    bool pending_echo = false;
    bool unconfirmed = false;

    bool IsNickServCommand() const;
};

struct IrcTextSpan {
    std::string text;
    std::string foreground;
    std::string background;
    bool bold = false;
    bool italic = false;
    bool underline = false;
    bool strikethrough = false;
    bool reverse = false;
};

std::string FormatBufferMessage(const BufferMessage &message);
const char *IrcLineError(const std::string &line);
bool IsNickServTarget(const std::string &target);
std::string RedactIrcLine(const std::string &line);
std::vector<IrcTextSpan> ParseIrcFormatting(const std::string &text);
std::vector<std::string> ExtractIrcLines(std::string &received);
std::string IrcCasefold(std::string value, const std::string &case_mapping);
bool IrcEquals(const std::string &left, const std::string &right, const std::string &case_mapping);
std::string IndentContinuationLines(const std::string &text, size_t width);
std::string StripIrcFormatting(const std::string &text);

#endif  // IRCMESSAGE_H
