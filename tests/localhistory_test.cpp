#include "localhistory.h"

#include <chrono>
#include <filesystem>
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

bool TestHistoryRoundTrip() {
    //
    // Arrange
    //
    auto root = std::filesystem::temp_directory_path() /
            ("ircclient-localhistory-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()));
    LocalHistoryStore store(root.u8string());
    ServerConfig server;
    server.host = "irc.example/test";
    server.port = 6697;
    server.account = "alice";
    BufferMessage message;
    message.timestamp = "2026-07-17T12:34:56.789Z";
    message.sender = "bob";
    message.source = "bob!user@host";
    message.account = "bob-account";
    message.target = "#weird/channel";
    message.type = MessageType::Chat;
    message.text = "quotes: \"hello\"\\next\nsecond line\tend";
    message.message_id = "message-1";
    message.reply_to = "previous-1";

    //
    // Act
    //
    auto appended = store.Append(server, message);
    auto loaded = store.Load(server, message.target);

    //
    // Assert
    //
    bool escaped_path = false;
    for (auto &entry : std::filesystem::recursive_directory_iterator(root)) {
        auto path = entry.path().string();
        if (path.find("server_irc.example%2Ftest_6697") != std::string::npos &&
                path.find("target_#weird%2Fchannel.jsonl") != std::string::npos) {
            escaped_path = true;
        }
    }
    auto result = Check(appended, "history record was not appended") &&
            Check(escaped_path, "history path was not safely escaped") &&
            Check(loaded.size() == 1, "history record was not loaded") &&
            Check(loaded[0].timestamp == "2026-07-17T12:34:56.789Z", "timestamp changed") &&
            Check(loaded[0].sender == "bob", "sender changed") &&
            Check(loaded[0].source == "bob!user@host", "source changed") &&
            Check(loaded[0].account == "bob-account", "account changed") &&
            Check(loaded[0].target == "#weird/channel", "target changed") &&
            Check(loaded[0].type == MessageType::Chat, "message type changed") &&
            Check(loaded[0].text == "quotes: \"hello\"\\next\nsecond line\tend", "text changed") &&
            Check(loaded[0].message_id == "message-1", "message ID changed") &&
            Check(loaded[0].reply_to == "previous-1", "reply reference changed") &&
            Check(loaded[0].historical, "loaded message was not marked historical");
    std::filesystem::remove_all(root);
    return result;
}
}  // namespace

int main() {
    return TestHistoryRoundTrip() ? 0 : 1;
}
