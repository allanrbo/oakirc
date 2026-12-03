#include "localhistory.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#endif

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
            ("oakirc-localhistory-" + std::to_string(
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

bool TestNewestHistoryRetention() {
    //
    // Arrange
    //
    auto root = std::filesystem::temp_directory_path() /
            ("oakirc-localhistory-limit-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()));
    LocalHistoryStore store(root.u8string());
    ServerConfig server;
    server.host = "irc.example";
    server.port = 6697;
    server.account = "alice";
    BufferMessage message;
    message.timestamp = "2026-07-17T12:00:00.000Z";
    message.sender = "bob";
    message.target = "#history";
    message.type = MessageType::Chat;
    message.text = "recent";
    for (int index = 0; index < 30000; ++index) {
        message.message_id = "recent-" + std::to_string(index);
        store.Append(server, message);
    }
    message.message_id = "recent-0";
    store.Append(server, message);
    message.timestamp = "2020-01-01T00:00:00.000Z";
    message.message_id = "old";
    message.text = "older history fetched later";
    store.Append(server, message);

    //
    // Act
    //
    auto loaded = store.Load(server, "#history");
    std::set<std::string> message_ids;
    for (auto &loaded_message : loaded) {
        message_ids.insert(loaded_message.message_id);
    }

    //
    // Assert
    //
    auto result = Check(loaded.size() == 30000, "history retention size changed") &&
            Check(message_ids.size() == 30000, "duplicate history record was retained") &&
            Check(message_ids.count("recent-0") == 1, "newer history record was discarded") &&
            Check(message_ids.count("old") == 0, "old late-appended history record was retained");
    std::filesystem::remove_all(root);
    return result;
}

bool TestOversizedHistoryCompaction() {
    //
    // Arrange
    //
    auto root = std::filesystem::temp_directory_path() /
            ("oakirc-localhistory-compaction-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()));
    LocalHistoryStore store(root.u8string());
    ServerConfig server;
    server.host = "irc.example";
    server.port = 6697;
    server.account = "alice";
    BufferMessage message;
    message.timestamp = "2026-07-17T12:00:00.000Z";
    message.sender = "bob";
    message.target = "#history";
    message.type = MessageType::Chat;
    message.message_id = "first";
    message.text = "first retained message";
    store.Append(server, message);

    std::filesystem::path history_path;
    for (auto &entry : std::filesystem::recursive_directory_iterator(root)) {
        if (entry.is_regular_file()) {
            history_path = entry.path();
        }
    }
    std::filesystem::resize_file(history_path, 111 * 1024 * 1024);
    std::fstream oversized(history_path, std::ios::binary | std::ios::in | std::ios::out);
    oversized.seekp(-1, std::ios::end);
    oversized.put('\n');
    oversized.close();

    //
    // Act
    //
    message.timestamp = "2026-07-17T12:01:00.000Z";
    message.message_id = "second";
    message.text = "second retained message";
    auto appended = store.Append(server, message);
    auto loaded = store.Load(server, message.target);

    //
    // Assert
    //
    auto result = Check(appended, "append did not compact the oversized log") &&
            Check(std::filesystem::file_size(history_path) < 1024 * 1024,
                    "compacted history remained oversized") &&
            Check(loaded.size() == 2, "compaction did not retain valid records") &&
            Check(loaded[0].message_id == "first", "first compacted record changed") &&
            Check(loaded[1].message_id == "second", "second compacted record changed");
    std::filesystem::remove_all(root);
    return result;
}

bool TestEraseAll() {
    //
    // Arrange
    //
    auto root = std::filesystem::temp_directory_path() /
            ("oakirc-localhistory-erase-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()));
    LocalHistoryStore store(root.u8string());
    ServerConfig server;
    server.host = "irc.example";
    server.port = 6697;
    server.account = "alice";
    BufferMessage message;
    message.timestamp = "2026-07-17T12:00:00.000Z";
    message.sender = "bob";
    message.target = "#history";
    message.type = MessageType::Chat;
    message.text = "private history";
    store.Append(server, message);

    //
    // Act
    //
    auto erased = store.EraseAll();
    auto loaded = store.Load(server, message.target);

    //
    // Assert
    //
    return Check(erased, "history directory could not be erased") &&
            Check(!std::filesystem::exists(root), "history directory remained after erasing") &&
            Check(loaded.empty(), "erased history could still be loaded");
}

bool TestPrivateHistoryPermissions() {
    //
    // Arrange
    //
    auto root = std::filesystem::temp_directory_path() /
            ("oakirc-localhistory-permissions-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()));
    LocalHistoryStore store(root.u8string());
    ServerConfig server;
    server.host = "irc.example";
    server.account = "alice";
    BufferMessage message;
    message.target = "#private";
    message.text = "private history";

    //
    // Act
    //
    auto appended = store.Append(server, message);

    //
    // Assert
    //
    auto result = Check(appended, "private history could not be appended");
#ifndef _WIN32
    struct stat root_status;
    result = Check(stat(root.c_str(), &root_status) == 0,
                     "history root permissions could not be read") && result;
    result = Check((root_status.st_mode & 0777) == static_cast<mode_t>(0700),
                     "history root was not owner-only") && result;
    for (auto &entry : std::filesystem::recursive_directory_iterator(root)) {
        struct stat status;
        if (stat(entry.path().c_str(), &status) != 0) {
            result = Check(false, "history permissions could not be read");
            break;
        }
        mode_t expected = entry.is_directory() ? 0700 : 0600;
        result = Check((status.st_mode & 0777) == expected,
                         "history path was not owner-only") && result;
    }
#endif
    std::filesystem::remove_all(root);
    return result;
}
}  // namespace

int main() {
    return TestHistoryRoundTrip() && TestNewestHistoryRetention() &&
            TestOversizedHistoryCompaction() && TestEraseAll() &&
            TestPrivateHistoryPermissions() ? 0 : 1;
}
