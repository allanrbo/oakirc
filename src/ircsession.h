#ifndef IRCSESSION_H
#define IRCSESSION_H

#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ircstate.h"

struct BufferResult {
    Buffer *buffer;
    bool created;
};

struct NickRenameResult {
    std::optional<std::pair<std::string, std::string>> renamed_query;
    bool config_changed = false;
};

struct IrcSessionActions {
    std::vector<std::string> lines;
    std::optional<std::string> disconnect_reason;
    std::optional<std::string> sts_policy;
};

struct HistoryRequestResult {
    Buffer *buffer = nullptr;
    bool buffer_created = false;
    bool state_changed = false;
    std::string line;
    PendingHistoryRequest pending{};
};

enum class IrcMessageRoute {
    Connection,
    AccountRegistration,
    ListRow,
    ListBoundary,
    UserState,
    Membership,
    ChannelState,
    StandardReply,
    ReadMarker,
    Modern,
    JoinError,
    WhoisIdle,
    Chat,
    Numeric,
    Error,
    None
};

class IrcSession {
public:
    bool IsChannel(const ServerState &server, const std::string &target) const;
    Buffer *FindBuffer(ServerState &server, const std::string &target) const;
    const Buffer *FindBuffer(const ServerState &server, const std::string &target) const;
    BufferResult EnsureBuffer(ServerState &server, const std::string &target, BufferKind kind) const;

    void AddPerson(ServerState &server, Buffer &buffer, std::string nick) const;
    std::vector<std::string> UpdatePerson(
            ServerState &server,
            const std::string &nick,
            const std::string &account,
            const std::string &username,
            const std::string &hostname,
            std::optional<bool> away) const;
    std::vector<std::string> ApplyUserStateMessage(
            ServerState &server,
            const IrcMessage &message) const;
    void RemovePerson(ServerState &server, Buffer &buffer, const std::string &nick) const;
    Buffer &SetChannelState(
            ServerState &server,
            const std::string &channel,
            ChannelState state,
            std::chrono::steady_clock::time_point now) const;
    void ApplyISupport(ServerState &server, const IrcMessage &message) const;
    bool ApplyMode(ServerState &server, const IrcMessage &message) const;
    NickRenameResult RenameNick(
            ServerState &server,
            const std::string &old_nick,
            const std::string &new_nick) const;
    BufferMessage MessageFromIrc(
            const ServerState &server,
            const std::string &target,
            MessageType type,
            const IrcMessage &source,
            const std::string &text,
            const std::string &current_timestamp) const;
    size_t MessageStorageBytes(const BufferMessage &message) const;
    void IndexMessage(ServerState &server, const BufferMessage &message) const;
    void UnindexMessage(ServerState &server, const BufferMessage &message) const;
    void RebuildMessageIndex(ServerState &server) const;
    bool HasMessage(const ServerState &server, const BufferMessage &candidate) const;
    std::optional<size_t> PendingEchoIndex(
            const Buffer &buffer,
            const BufferMessage &confirmed) const;
    bool ApplyReadMarker(Buffer &buffer, const std::string &timestamp) const;
    std::string LatestReadMarkerTimestamp(const Buffer &buffer) const;
    IrcMessageRoute RouteMessage(const ServerState &server, const IrcMessage &message) const;
    bool ShouldDisplayJoin(const ServerState &server, const IrcMessage &message) const;

    std::string EndCapabilityNegotiation(ServerState &server) const;
    IrcSessionActions HandleCapabilityMessage(
            ServerState &server,
            const IrcMessage &message) const;

    bool CanRequestHistory(const ServerState &server) const;
    const BufferMessage *HistoryBoundary(const Buffer &buffer, bool oldest) const;
    std::string HistoryReference(const ServerState &server, const BufferMessage *message) const;
    HistoryRequestResult PrepareLatestHistory(
            ServerState &server,
            const std::string &target,
            std::chrono::steady_clock::time_point now) const;
    HistoryRequestResult PrepareCatchupHistory(
            ServerState &server,
            const std::string &target,
            const std::string &reference,
            const std::string &catchup_reference,
            std::chrono::steady_clock::time_point now) const;
    HistoryRequestResult PrepareHistorySince(
            ServerState &server,
            const std::string &target,
            const std::string &timestamp,
            std::chrono::steady_clock::time_point now) const;
    HistoryRequestResult PrepareOlderHistory(
            ServerState &server,
            const std::string &target,
            std::chrono::steady_clock::time_point now) const;
    HistoryRequestResult PrepareNewerHistory(
            ServerState &server,
            const std::string &target,
            std::chrono::steady_clock::time_point now) const;
    std::optional<std::string> PrepareHistoryTargets(
            const ServerState &server,
            const std::string &upper_timestamp) const;

private:
    IrcSessionActions FinishCapabilityList(ServerState &server) const;
};

#endif  // IRCSESSION_H
