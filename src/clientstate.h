#ifndef CLIENTSTATE_H
#define CLIENTSTATE_H

#include <wx/secretstore.h>
#include <wx/socket.h>
#include <wx/timer.h>
#include <wx/treectrl.h>

#include <openssl/ssl.h>

#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "ircmessage.h"
#include "serverdialog.h"

enum class ConnectionState {
    Disconnected,
    Connecting,
    Connected
};

enum class BufferKind {
    Channel,
    Query
};

enum class ChannelState {
    Offline,
    Joining,
    Joined,
    Parted,
    Kicked,
    Failed
};

enum class UnreadKind {
    None,
    Activity,
    DirectMessage,
    Highlight
};

struct Person {
    std::string nick;
    std::string prefixes;
    std::string account;
    std::string username;
    std::string hostname;
    bool away = false;
};

struct InputHistory {
    std::vector<std::string> entries;
    size_t position = 0;
    std::string draft;
};

struct IgnoreRule {
    std::string network;
    std::string target;
    std::string nick;
    std::string account;
    std::string hostmask;
    std::string type;
    std::string text;
    bool regular_expression = false;
    long expires = 0;
};

struct Buffer {
    // Store the conversation contents and channel membership.
    std::vector<BufferMessage> messages;
    std::vector<Person> people;
    wxTreeItemId tree_item;
    BufferKind kind = BufferKind::Query;
    ChannelState channel_state = ChannelState::Offline;
    std::string topic;
    std::map<char, std::vector<std::string>> modes;

    // Track history requests and whether all available pages are loaded.
    bool history_loading = false;
    bool history_complete = false;
    bool history_request_prepend = false;
    bool history_request_initial = false;
    bool history_request_catchup = false;
    std::string history_catchup_reference;
    std::chrono::steady_clock::time_point request_deadline;

    // Retain read state independently from the rendered transcript.
    size_t unread_count = 0;
    UnreadKind unread_kind = UnreadKind::None;
    std::optional<size_t> first_unread;
    std::string last_read_message_id;
    std::string last_read_timestamp;
    InputHistory input_history;
    bool desired_joined = true;

    // Track local and remote typing state for this conversation.
    std::map<std::string, std::chrono::steady_clock::time_point> typing;
    std::chrono::steady_clock::time_point typing_sent_at;
    bool typing_sent = false;
};

struct HistoryBatch {
    std::string target;
    std::vector<BufferMessage> messages;
    bool prepend = false;
    bool can_mark_complete = false;
    bool end = false;
    std::string catchup_reference;
    std::string oldest_reference;
    std::string oldest_timestamp;
    bool overlaps_catchup = false;
};

struct HistoryTargetsBatch {
    std::string oldest_timestamp;
    bool end = false;
};

struct MultilineBatch {
    IrcMessage message;
    std::string target;
    std::string text;
    bool has_line = false;
};

struct Server {
    // Own the configured identity and active transport.
    ServerConfig config;
    bool saved = false;
    ConnectionState state = ConnectionState::Disconnected;
    wxSocketClient *socket = nullptr;
    SSL_CTX *ssl_context = nullptr;
    SSL *ssl = nullptr;
    bool tls_ready = false;
    wxSecretValue password;
    bool sasl_in_progress = false;
    std::string received;
    std::string active_host;

    // Queue writes and enforce a small client-side flood limit.
    std::string tls_outgoing;
    std::deque<std::string> outgoing;
    double send_tokens = 4;
    std::chrono::steady_clock::time_point send_tokens_at;

    // Describe the current connection attempt and its deadline.
    std::string connection_stage;
    std::chrono::steady_clock::time_point connection_deadline;

    // Store the server transcript and its child conversations.
    std::vector<BufferMessage> messages;
    wxTreeItemId tree_item;
    std::map<std::string, Buffer> buffers;

    // Retain negotiated capabilities and active IRCv3 batches.
    std::set<std::string> offered_capabilities;
    std::map<std::string, std::string> offered_capability_values;
    std::set<std::string> enabled_capabilities;
    std::map<std::string, HistoryBatch> history_batches;
    std::map<std::string, HistoryTargetsBatch> history_targets_batches;
    std::map<std::string, std::string> response_batches;
    std::map<std::string, MultilineBatch> multiline_batches;
    std::map<std::string, BufferMessage> pending_join_messages;
    bool cap_ended = false;

    // Track reconnect and connection-health state.
    bool desired_connected = false;
    int reconnect_attempt = 0;
    std::unique_ptr<wxTimer> reconnect_timer;
    std::chrono::steady_clock::time_point last_received;
    std::chrono::steady_clock::time_point ping_sent;
    std::string ping_token;
    int ping_ms = -1;

    // Cache server-advertised IRC protocol behavior.
    std::string case_mapping = "rfc1459";
    std::string channel_types = "#&";
    std::string prefix_modes = "ov";
    std::string prefix_symbols = "@+";
    std::string channel_modes_a = "beI";
    std::string channel_modes_b = "k";
    std::string channel_modes_c = "l";
    bool supports_whox = false;
    std::set<char> user_modes;
    unsigned long next_label = 0;

    // Retain history and multiline limits for outgoing requests.
    long history_limit = 1000;
    std::vector<std::string> message_reference_types = {"msgid", "timestamp"};
    std::string history_since;
    std::string history_targets_lower;
    size_t multiline_max_bytes = 0;
    size_t multiline_max_lines = 0;
    unsigned long next_multiline_batch = 0;

    // Keep server-buffer input history separate from conversations.
    InputHistory input_history;
};

#endif  // CLIENTSTATE_H
