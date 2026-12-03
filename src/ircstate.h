#ifndef IRCSTATE_H
#define IRCSTATE_H

#include <chrono>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "ircmessage.h"
#include "serverconfig.h"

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
    long expires = 0;
};

enum class HistoryRequestKind {
    Initial, Catchup, Since, Older, Newer
};

struct PendingHistoryRequest {
    HistoryRequestKind kind;
    std::chrono::steady_clock::time_point deadline;
    std::string catchup_reference;
    bool mark_unread;
};

struct Buffer {
    // Store the conversation contents and channel membership.
    std::vector<BufferMessage> messages;
    std::vector<Person> people;
    BufferKind kind = BufferKind::Query;
    ChannelState channel_state = ChannelState::Offline;
    std::string topic;
    std::map<char, std::vector<std::string>> modes;

    // Track history requests and whether all available pages are loaded.
    std::optional<PendingHistoryRequest> history_request;
    bool history_complete = false;
    bool newer_history_complete = false;
    std::chrono::steady_clock::time_point join_deadline;

    // Retain read state independently from the rendered transcript.
    size_t unread_count = 0;
    UnreadKind unread_kind = UnreadKind::None;
    std::optional<size_t> first_unread;
    std::optional<size_t> read_marker;
    std::string last_read_message_id;
    std::string last_read_timestamp;
    std::string last_sent_read_timestamp;
    InputHistory input_history;
    bool desired_joined = true;

    // Keep a bounded sliding window in the native transcript widget.
    size_t view_start = 0;
    size_t view_end = 0;
    int view_scroll = -1;
    bool view_initialized = false;
    bool view_follow_bottom = true;
    std::optional<size_t> view_anchor;
    bool view_anchor_at_bottom = false;
    unsigned long view_generation = 0;
    bool local_history_loading = false;
    bool local_history_loaded = false;

    // Track local and remote typing state for this conversation.
    std::map<std::string, std::chrono::steady_clock::time_point> typing;
    std::chrono::steady_clock::time_point typing_sent_at;
    bool typing_sent = false;
};

struct HistoryBatch {
    std::string target;
    std::vector<BufferMessage> messages;
    size_t bytes = 0;
    bool prepend = false;
    bool newer = false;
    bool mark_unread = false;
    bool can_mark_complete = false;
    bool end = false;
    std::string catchup_reference;
    std::string oldest_reference;
    std::string oldest_timestamp;
    bool overlaps_catchup = false;
    std::chrono::steady_clock::time_point deadline;
};

struct HistoryTargetsBatch {
    std::string oldest_timestamp;
    size_t targets = 0;
    size_t bytes = 0;
    bool end = false;
    bool runtime_changed = false;
    std::chrono::steady_clock::time_point deadline;
};

struct MultilineBatch {
    IrcMessage message;
    std::string target;
    std::string text;
    bool has_line = false;
    std::chrono::steady_clock::time_point deadline;
};

struct ResponseBatch {
    std::string label;
    std::chrono::steady_clock::time_point deadline;
};

struct ProtocolTraceEntry {
    std::string timestamp;
    std::string line;
    bool incoming = false;
};

struct ServerState {
    // Own the configured identity and connection state.
    ServerConfig config;
    bool saved = false;
    ConnectionState state = ConnectionState::Disconnected;
    unsigned long transport_generation = 0;
    bool transport_connected = false;
    std::string certificate_details;
    bool sasl_in_progress = false;
    bool sasl_authenticated = false;
    bool sasl_password_available = false;
    bool sasl_scram_available = false;
    std::string sasl_mechanism;
    std::string active_host;
    long active_port = 0;
    bool active_tls = false;
    bool active_verify_tls = true;
    long sts_upgrade_port = 0;

    // Describe the current connection attempt and its deadline.
    std::string connection_stage;
    std::chrono::steady_clock::time_point connection_deadline;

    // Store the server transcript and its child conversations.
    std::vector<BufferMessage> messages;
    std::map<std::string, Buffer> buffers;
    std::deque<ProtocolTraceEntry> protocol_trace;
    std::map<std::string, size_t> message_ids;
    std::map<std::string, size_t> untagged_message_content;
    size_t stored_message_count = 0;
    size_t stored_message_bytes = 0;

    // Track an interactive account-registration request.
    bool registration_requested = false;
    std::string registration_account;
    std::string registration_email;
    bool registration_always_on = false;
    bool registration_auto_away = false;

    // Retain negotiated capabilities and active IRCv3 batches.
    std::set<std::string> offered_capabilities;
    std::map<std::string, std::string> offered_capability_values;
    std::set<std::string> enabled_capabilities;
    std::map<std::string, HistoryBatch> history_batches;
    std::map<std::string, HistoryTargetsBatch> history_targets_batches;
    std::map<std::string, ResponseBatch> response_batches;
    std::map<std::string, MultilineBatch> multiline_batches;
    std::map<std::string, std::chrono::steady_clock::time_point> expired_batches;
    bool cap_ended = false;

    // Track reconnect and connection-health state.
    bool desired_connected = false;
    int reconnect_attempt = 0;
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
    std::vector<std::string> discovered_queries;
    std::string history_since;
    std::string history_targets_lower;
    std::string history_checkpoint_candidate;
    std::chrono::steady_clock::time_point history_targets_deadline;
    size_t multiline_max_bytes = 0;
    size_t multiline_max_lines = 0;
    unsigned long next_multiline_batch = 0;

    // Keep server-buffer input history separate from conversations.
    InputHistory input_history;
};

#endif  // IRCSTATE_H
