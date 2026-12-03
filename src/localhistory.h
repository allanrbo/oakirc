#ifndef LOCALHISTORY_H
#define LOCALHISTORY_H

#include <filesystem>
#include <vector>

#include "ircmessage.h"
#include "serverconfig.h"

class LocalHistoryStore {
public:
    explicit LocalHistoryStore(const std::string &root);

    const std::filesystem::path &Root() const;
    bool Append(const ServerConfig &server, const BufferMessage &message) const;
    std::vector<BufferMessage> Load(
            const ServerConfig &server,
            const std::string &target) const;
    bool EraseAll() const;

private:
    std::filesystem::path root_;

    bool LoadAndCompact(
            const std::filesystem::path &path,
            const std::string &target,
            std::vector<BufferMessage> &result) const;
    std::filesystem::path ConversationPath(
            const ServerConfig &server,
            const std::string &target) const;
};

#endif  // LOCALHISTORY_H
