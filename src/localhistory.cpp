#include "localhistory.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <string>

namespace {
std::string EscapePathComponent(const std::string &value) {
    const char hex[] = "0123456789ABCDEF";
    std::string escaped;
    for (size_t index = 0; index < value.size(); ++index) {
        auto byte = static_cast<unsigned char>(value[index]);
        bool unsafe = byte < 0x20 || byte == 0x7f || byte == '%' || byte == '<' || byte == '>' ||
                byte == ':' || byte == '"' || byte == '/' || byte == '\\' || byte == '|' ||
                byte == '?' || byte == '*' ||
                (index + 1 == value.size() && (byte == '.' || byte == ' '));
        if (unsafe) {
            escaped += '%';
            escaped += hex[byte >> 4];
            escaped += hex[byte & 0x0f];
        } else {
            escaped += static_cast<char>(byte);
        }
    }
    return escaped;
}

std::string EscapeJson(const std::string &value) {
    const char hex[] = "0123456789ABCDEF";
    std::string escaped;
    for (unsigned char byte : value) {
        if (byte == '"' || byte == '\\') {
            escaped += '\\';
            escaped += static_cast<char>(byte);
        } else if (byte == '\b') {
            escaped += "\\b";
        } else if (byte == '\f') {
            escaped += "\\f";
        } else if (byte == '\n') {
            escaped += "\\n";
        } else if (byte == '\r') {
            escaped += "\\r";
        } else if (byte == '\t') {
            escaped += "\\t";
        } else if (byte < 0x20) {
            escaped += "\\u00";
            escaped += hex[byte >> 4];
            escaped += hex[byte & 0x0f];
        } else {
            escaped += static_cast<char>(byte);
        }
    }
    return escaped;
}

int HexValue(char value) {
    if (value >= '0' && value <= '9') {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

void SkipSpaces(const std::string &line, size_t &position) {
    while (position < line.size() &&
            (line[position] == ' ' || line[position] == '\t' ||
                    line[position] == '\r' || line[position] == '\n')) {
        ++position;
    }
}

bool ParseJsonString(const std::string &line, size_t &position, std::string &value) {
    if (position >= line.size() || line[position] != '"') {
        return false;
    }
    ++position;
    value.clear();
    while (position < line.size()) {
        auto byte = line[position++];
        if (byte == '"') {
            return true;
        }
        if (byte != '\\') {
            if (static_cast<unsigned char>(byte) < 0x20) {
                return false;
            }
            value += byte;
            continue;
        }
        if (position >= line.size()) {
            return false;
        }
        auto escape = line[position++];
        if (escape == '"' || escape == '\\' || escape == '/') {
            value += escape;
        } else if (escape == 'b') {
            value += '\b';
        } else if (escape == 'f') {
            value += '\f';
        } else if (escape == 'n') {
            value += '\n';
        } else if (escape == 'r') {
            value += '\r';
        } else if (escape == 't') {
            value += '\t';
        } else if (escape == 'u' && position + 4 <= line.size() &&
                line[position] == '0' && line[position + 1] == '0') {
            auto high = HexValue(line[position + 2]);
            auto low = HexValue(line[position + 3]);
            if (high < 0 || low < 0) {
                return false;
            }
            value += static_cast<char>((high << 4) | low);
            position += 4;
        } else {
            return false;
        }
    }
    return false;
}

bool ParseJsonObject(const std::string &line, std::map<std::string, std::string> &values) {
    size_t position = 0;
    SkipSpaces(line, position);
    if (position >= line.size() || line[position++] != '{') {
        return false;
    }

    // Read the flat string-valued object emitted by this application.
    values.clear();
    SkipSpaces(line, position);
    while (position < line.size() && line[position] != '}') {
        std::string key;
        std::string value;
        if (!ParseJsonString(line, position, key)) {
            return false;
        }
        SkipSpaces(line, position);
        if (position >= line.size() || line[position++] != ':') {
            return false;
        }
        SkipSpaces(line, position);
        if (!ParseJsonString(line, position, value)) {
            return false;
        }
        values[key] = std::move(value);
        SkipSpaces(line, position);
        if (position < line.size() && line[position] == ',') {
            ++position;
            SkipSpaces(line, position);
        } else {
            break;
        }
    }
    if (position >= line.size() || line[position++] != '}') {
        return false;
    }
    SkipSpaces(line, position);
    return position == line.size();
}

std::string MessageTypeName(MessageType type) {
    switch (type) {
    case MessageType::Chat:
        return "chat";
    case MessageType::Notice:
        return "notice";
    case MessageType::Action:
        return "action";
    case MessageType::Join:
        return "join";
    case MessageType::Part:
        return "part";
    case MessageType::Status:
        return "status";
    case MessageType::Error:
        return "error";
    }
    return "status";
}

bool ParseMessageType(const std::string &value, MessageType &type) {
    if (value == "chat") {
        type = MessageType::Chat;
    } else if (value == "notice") {
        type = MessageType::Notice;
    } else if (value == "action") {
        type = MessageType::Action;
    } else if (value == "join") {
        type = MessageType::Join;
    } else if (value == "part") {
        type = MessageType::Part;
    } else if (value == "status") {
        type = MessageType::Status;
    } else if (value == "error") {
        type = MessageType::Error;
    } else {
        return false;
    }
    return true;
}

std::string JsonField(const std::string &name, const std::string &value) {
    return "\"" + name + "\":\"" + EscapeJson(value) + "\"";
}

std::string MessageIdentity(const BufferMessage &message) {
    if (!message.message_id.empty()) {
        return "id:" + message.message_id;
    }
    return "content:" + message.timestamp + '\0' + message.sender + '\0' +
            message.target + '\0' + std::to_string(static_cast<int>(message.type)) + '\0' +
            message.text;
}

bool WriteRecord(std::ostream &output, const BufferMessage &message) {
    output << '{' << JsonField("version", "1") << ','
           << JsonField("timestamp", message.timestamp) << ','
           << JsonField("sender", message.sender) << ','
           << JsonField("source", message.source) << ','
           << JsonField("account", message.account) << ','
           << JsonField("target", message.target) << ','
           << JsonField("type", MessageTypeName(message.type)) << ','
           << JsonField("text", message.text) << ','
           << JsonField("message_id", message.message_id) << ','
           << JsonField("reply_to", message.reply_to) << "}\n";
    return output.good();
}

bool SecureConversationPath(
        const std::filesystem::path &root,
        const std::filesystem::path &path) {
    std::error_code error;
    for (auto &directory : {root, path.parent_path().parent_path(), path.parent_path()}) {
        std::filesystem::permissions(
                directory,
                std::filesystem::perms::owner_all,
                std::filesystem::perm_options::replace,
                error);
        if (error) {
            return false;
        }
    }
    if (std::filesystem::exists(path, error)) {
        std::filesystem::permissions(
                path,
                std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                std::filesystem::perm_options::replace,
                error);
    }
    return !error;
}

bool ReplaceFile(
        const std::filesystem::path &temporary,
        const std::filesystem::path &destination) {
#ifdef _WIN32
    return MoveFileExW(
            temporary.c_str(),
            destination.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return std::rename(temporary.c_str(), destination.c_str()) == 0;
#endif
}

bool CompactFile(
        const std::filesystem::path &path,
        const std::vector<BufferMessage> &messages) {
    auto temporary = path;
    temporary += ".tmp";
    std::ofstream compacted(temporary, std::ios::binary | std::ios::trunc);
    std::error_code error;
    std::filesystem::permissions(
            temporary,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace,
            error);
    if (error) {
        compacted.close();
        std::filesystem::remove(temporary, error);
        return false;
    }
    for (auto &message : messages) {
        if (!WriteRecord(compacted, message)) {
            break;
        }
    }
    compacted.close();
    if (compacted && ReplaceFile(temporary, path)) {
        return true;
    }
    error.clear();
    std::filesystem::remove(temporary, error);
    return false;
}

bool LastRecordMatches(
        const std::filesystem::path &path,
        const BufferMessage &message) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        return false;
    }
    auto position = static_cast<std::streamoff>(input.tellg());
    std::string tail;
    while (position > 0 && tail.size() <= 1024 * 1024) {
        auto start = std::max<std::streamoff>(0, position - 4096);
        std::string chunk(static_cast<size_t>(position - start), '\0');
        input.seekg(start);
        input.read(chunk.data(), chunk.size());
        tail.insert(0, chunk);
        position = start;

        auto content_end = tail.size();
        while (content_end != 0 && (tail[content_end - 1] == '\n' || tail[content_end - 1] == '\r')) {
            --content_end;
        }
        auto last_line = content_end == 0 ? std::string::npos : tail.rfind('\n', content_end - 1);
        if (last_line != std::string::npos || position == 0) {
            tail = tail.substr(
                    last_line == std::string::npos ? 0 : last_line + 1,
                    content_end - (last_line == std::string::npos ? 0 : last_line + 1));
            break;
        }
    }

    std::map<std::string, std::string> values;
    if (!ParseJsonObject(tail, values)) {
        return false;
    }
    if (!message.message_id.empty()) {
        return values["message_id"] == message.message_id;
    }
    return values["timestamp"] == message.timestamp && values["sender"] == message.sender &&
            values["target"] == message.target && values["type"] == MessageTypeName(message.type) &&
            values["text"] == message.text;
}

struct RetainedHistoryRecord {
    BufferMessage message;
    size_t bytes = 0;
    std::string identity;
};
}  // namespace

LocalHistoryStore::LocalHistoryStore(const std::string &root) : root_(std::filesystem::u8path(root)) {}

const std::filesystem::path &LocalHistoryStore::Root() const {
    return this->root_;
}

std::filesystem::path LocalHistoryStore::ConversationPath(
        const ServerConfig &server,
        const std::string &target) const {
    auto identity = server.account.empty() ? server.nickname : server.account;
    auto server_directory = "server_" + EscapePathComponent(server.host) + "_" +
            std::to_string(server.port);
    return this->root_ / std::filesystem::u8path(server_directory) /
            std::filesystem::u8path("identity_" + EscapePathComponent(identity)) /
            std::filesystem::u8path("target_" + EscapePathComponent(target) + ".jsonl");
}

bool LocalHistoryStore::Append(
        const ServerConfig &server,
        const BufferMessage &message) const {
    if (message.target.empty()) {
        return false;
    }
    auto path = this->ConversationPath(server, message.target);
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
        return false;
    }

    // Keep history private, including paths created by older versions.
    if (!SecureConversationPath(this->root_, path)) {
        return false;
    }
    if (LastRecordMatches(path, message)) {
        return true;
    }

    // Append one self-contained record so an interrupted final write is disposable.
    std::ofstream output(path, std::ios::binary | std::ios::app);
    if (!output) {
        return false;
    }
    std::filesystem::permissions(
            path,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace,
            error);
    if (error) {
        return false;
    }
    if (!WriteRecord(output, message)) {
        return false;
    }
    output.close();
    if (!output) {
        return false;
    }

    // Compact oversized logs to the same bounds used for retained memory.
    auto size = std::filesystem::file_size(path, error);
    if (error || size <= 110 * 1024 * 1024) {
        return !error;
    }
    std::vector<BufferMessage> retained;
    return this->LoadAndCompact(path, message.target, retained);
}

std::vector<BufferMessage> LocalHistoryStore::Load(
        const ServerConfig &server,
        const std::string &target) const {
    std::vector<BufferMessage> result;
    this->LoadAndCompact(this->ConversationPath(server, target), target, result);
    return result;
}

bool LocalHistoryStore::LoadAndCompact(
        const std::filesystem::path &path,
        const std::string &target,
        std::vector<BufferMessage> &result) const {
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) {
        return false;
    }
    if (!SecureConversationPath(this->root_, path)) {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }

    // Retain the chronologically newest records even when older history was appended later.
    std::multimap<std::string, RetainedHistoryRecord> retained;
    std::set<std::string> retained_identities;
    size_t retained_bytes = 0;
    std::string line;
    while (std::getline(input, line)) {
        if (line.size() > 1024 * 1024) {
            continue;
        }
        std::map<std::string, std::string> values;
        MessageType type = MessageType::Status;
        if (!ParseJsonObject(line, values) || values["version"] != "1" ||
                values["target"] != target || !ParseMessageType(values["type"], type)) {
            continue;
        }

        BufferMessage message;
        message.timestamp = values["timestamp"];
        message.sender = values["sender"];
        message.source = values["source"];
        message.account = values["account"];
        message.target = values["target"];
        message.type = type;
        message.text = values["text"];
        message.message_id = values["message_id"];
        message.reply_to = values["reply_to"];
        message.historical = true;

        // Ignore records already represented in the retained chronological window.
        auto identity = MessageIdentity(message);
        if (retained_identities.count(identity) != 0) {
            continue;
        }
        auto timestamp = message.timestamp;
        retained_bytes += line.size();
        retained_identities.insert(identity);
        retained.emplace(std::move(timestamp),
                RetainedHistoryRecord{std::move(message), line.size(), std::move(identity)});

        // Discard the oldest records whenever either in-memory safety bound is exceeded.
        while (retained.size() > 30000 || retained_bytes > 100 * 1024 * 1024) {
            auto oldest = retained.begin();
            retained_bytes -= oldest->second.bytes;
            retained_identities.erase(oldest->second.identity);
            retained.erase(oldest);
        }
    }

    if (!input.eof() || input.bad()) {
        return false;
    }
    input.close();

    result.reserve(retained.size());
    for (auto &entry : retained) {
        result.push_back(std::move(entry.second.message));
    }

    // Compact an oversized pre-existing log after retaining its bounded window.
    auto size = std::filesystem::file_size(path, error);
    return !error && (size <= 110 * 1024 * 1024 || CompactFile(path, result));
}

bool LocalHistoryStore::EraseAll() const {
    std::error_code error;
    std::filesystem::remove_all(this->root_, error);
    return !error;
}
