#include "ircsession.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <sstream>

namespace {
std::string MessageContentKey(const ServerState &server, const BufferMessage &message) {
    return message.timestamp + '\0' + message.sender + '\0' +
            IrcCasefold(message.target, server.case_mapping) + '\0' +
            std::to_string(static_cast<int>(message.type)) + '\0' + message.text;
}
}  // namespace

bool IrcSession::IsChannel(const ServerState &server, const std::string &target) const {
    return !target.empty() && server.channel_types.find(target[0]) != std::string::npos;
}

Buffer *IrcSession::FindBuffer(ServerState &server, const std::string &target) const {
    auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
        return IrcEquals(entry.first, target, server.case_mapping);
    });
    return found == server.buffers.end() ? nullptr : &found->second;
}

const Buffer *IrcSession::FindBuffer(const ServerState &server, const std::string &target) const {
    auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
        return IrcEquals(entry.first, target, server.case_mapping);
    });
    return found == server.buffers.end() ? nullptr : &found->second;
}

BufferResult IrcSession::EnsureBuffer(
        ServerState &server,
        const std::string &target,
        BufferKind kind) const {
    auto existing = this->FindBuffer(server, target);
    if (existing != nullptr) {
        return {existing, false};
    }

    Buffer buffer;
    buffer.kind = kind;
    auto inserted = server.buffers.emplace(target, std::move(buffer));
    return {&inserted.first->second, true};
}

void IrcSession::AddPerson(ServerState &server, Buffer &buffer, std::string nick) const {
    // Separate privilege prefixes and optional userhost metadata from the nick.
    std::string prefixes;
    while (!nick.empty() && server.prefix_symbols.find(nick[0]) != std::string::npos) {
        prefixes += nick[0];
        nick.erase(0, 1);
    }
    std::string username;
    std::string hostname;
    auto bang = nick.find('!');
    auto at = bang == std::string::npos ? std::string::npos : nick.find('@', bang + 1);
    if (at != std::string::npos) {
        username = nick.substr(bang + 1, at - bang - 1);
        hostname = nick.substr(at + 1);
        nick.erase(bang);
    }

    // Insert a new person at its sorted position or refresh existing metadata.
    if (nick.empty()) {
        return;
    }
    auto folded_nick = IrcCasefold(nick, server.case_mapping);
    auto found = std::lower_bound(
            buffer.people.begin(),
            buffer.people.end(),
            folded_nick,
            [&](const Person &person, const std::string &value) {
                return IrcCasefold(person.nick, server.case_mapping) < value;
            });
    if (found == buffer.people.end() || !IrcEquals(found->nick, nick, server.case_mapping)) {
        Person person;
        person.nick = nick;
        person.prefixes = prefixes;
        person.username = username;
        person.hostname = hostname;
        buffer.people.insert(found, std::move(person));
    } else {
        found->prefixes = prefixes;
        if (!username.empty()) {
            found->username = username;
            found->hostname = hostname;
        }
    }
}

std::vector<std::string> IrcSession::UpdatePerson(
        ServerState &server,
        const std::string &nick,
        const std::string &account,
        const std::string &username,
        const std::string &hostname,
        std::optional<bool> away) const {
    std::vector<std::string> changed;
    for (auto &entry : server.buffers) {
        auto person = std::find_if(entry.second.people.begin(), entry.second.people.end(), [&](const auto &item) {
            return IrcEquals(item.nick, nick, server.case_mapping);
        });
        if (person == entry.second.people.end()) {
            continue;
        }
        if (!account.empty()) {
            person->account = account;
        }
        if (!username.empty()) {
            person->username = username;
        }
        if (!hostname.empty()) {
            person->hostname = hostname;
        }
        if (away.has_value()) {
            person->away = *away;
        }
        changed.push_back(entry.first);
    }
    return changed;
}

std::vector<std::string> IrcSession::ApplyUserStateMessage(
        ServerState &server,
        const IrcMessage &message) const {
    if (message.command == "ACCOUNT") {
        return this->UpdatePerson(
                server, message.Nick(), message.params[0], "", "", std::nullopt);
    }
    if (message.command == "AWAY") {
        return this->UpdatePerson(
                server, message.Nick(), "", "", "", !message.params.empty());
    }
    if (message.command == "CHGHOST") {
        return this->UpdatePerson(
                server, message.Nick(), "", message.params[0], message.params[1], std::nullopt);
    }
    if (message.command == "354") {
        return this->UpdatePerson(
                server,
                message.params[5],
                message.params[7],
                message.params[3],
                message.params[4],
                message.params[6].find('G') != std::string::npos);
    }
    return this->UpdatePerson(
            server,
            message.params[5],
            "",
            message.params[2],
            message.params[3],
            message.params[6].find('G') != std::string::npos);
}

void IrcSession::RemovePerson(ServerState &server, Buffer &buffer, const std::string &nick) const {
    buffer.people.erase(
            std::remove_if(buffer.people.begin(), buffer.people.end(), [&](const Person &person) {
                return IrcEquals(person.nick, nick, server.case_mapping);
            }),
            buffer.people.end());
}

Buffer &IrcSession::SetChannelState(
        ServerState &server,
        const std::string &channel,
        ChannelState state,
        std::chrono::steady_clock::time_point now) const {
    auto &buffer = *this->EnsureBuffer(server, channel, BufferKind::Channel).buffer;
    buffer.channel_state = state;
    if (state == ChannelState::Joining) {
        buffer.request_deadline = now + std::chrono::seconds(30);
    } else if (!buffer.history_loading) {
        buffer.request_deadline = std::chrono::steady_clock::time_point();
    }
    if (state != ChannelState::Joined) {
        buffer.people.clear();
    }
    return buffer;
}

void IrcSession::ApplyISupport(ServerState &server, const IrcMessage &message) const {
    // Cache protocol behavior advertised by the server's 005 tokens.
    for (size_t i = 1; i + 1 < message.params.size(); ++i) {
        auto equals = message.params[i].find('=');
        auto name = message.params[i].substr(0, equals);
        auto value = equals == std::string::npos ? "" : message.params[i].substr(equals + 1);
        if (name == "CASEMAPPING" && !value.empty()) {
            server.case_mapping = value;
        } else if (name == "CHANTYPES" && !value.empty()) {
            server.channel_types = value;
        } else if (name == "CHATHISTORY") {
            long limit;
            auto parsed = std::from_chars(value.data(), value.data() + value.size(), limit);
            if (parsed.ec == std::errc() && parsed.ptr == value.data() + value.size() && limit >= 0) {
                server.history_limit = limit == 0 ? 1000 : std::min<long>(limit, 30000);
            }
        } else if (name == "MSGREFTYPES") {
            std::istringstream types(value);
            std::string type;
            std::vector<std::string> supported;
            while (std::getline(types, type, ',')) {
                if (type == "msgid" || type == "timestamp") {
                    supported.push_back(type);
                }
            }
            if (!supported.empty()) {
                server.message_reference_types = std::move(supported);
            }
        } else if (name == "PREFIX" && !value.empty() && value[0] == '(') {
            auto close = value.find(')');
            if (close != std::string::npos && close + 1 < value.size()) {
                server.prefix_modes = value.substr(1, close - 1);
                server.prefix_symbols = value.substr(close + 1);
            }
        } else if (name == "CHANMODES") {
            std::istringstream groups(value);
            std::string group;
            std::vector<std::string> modes;
            while (std::getline(groups, group, ',')) {
                modes.push_back(group);
            }
            if (modes.size() == 4) {
                server.channel_modes_a = modes[0];
                server.channel_modes_b = modes[1];
                server.channel_modes_c = modes[2];
            }
        } else if (name == "WHOX") {
            server.supports_whox = true;
        }
    }
}

bool IrcSession::ApplyMode(ServerState &server, const IrcMessage &message) const {
    if (message.params.size() < 2) {
        return false;
    }

    // Apply user modes directly to the current client identity.
    if (!this->IsChannel(server, message.params[0])) {
        if (!IrcEquals(message.params[0], server.config.nickname, server.case_mapping)) {
            return false;
        }
        bool adding = true;
        for (char mode : message.params[1]) {
            if (mode == '+') {
                adding = true;
            } else if (mode == '-') {
                adding = false;
            } else if (adding) {
                server.user_modes.insert(mode);
            } else {
                server.user_modes.erase(mode);
            }
        }
        return false;
    }

    // Walk channel mode signs while consuming only required parameters.
    auto &buffer = *this->EnsureBuffer(server, message.params[0], BufferKind::Channel).buffer;
    bool adding = true;
    size_t parameter = 2;
    for (char mode : message.params[1]) {
        if (mode == '+') {
            adding = true;
            continue;
        }
        if (mode == '-') {
            adding = false;
            continue;
        }

        bool prefix_mode = server.prefix_modes.find(mode) != std::string::npos;
        bool takes_parameter = prefix_mode || server.channel_modes_a.find(mode) != std::string::npos ||
                server.channel_modes_b.find(mode) != std::string::npos ||
                (adding && server.channel_modes_c.find(mode) != std::string::npos);
        std::string argument;
        if (takes_parameter && parameter < message.params.size()) {
            argument = message.params[parameter++];
        }

        // Update privileges, list modes, and ordinary channel modes.
        if (prefix_mode && !argument.empty()) {
            auto person = std::find_if(buffer.people.begin(), buffer.people.end(), [&](const Person &candidate) {
                return IrcEquals(candidate.nick, argument, server.case_mapping);
            });
            if (person == buffer.people.end()) {
                continue;
            }
            auto prefix_position = server.prefix_modes.find(mode);
            if (prefix_position >= server.prefix_symbols.size()) {
                continue;
            }
            auto symbol = server.prefix_symbols[prefix_position];
            person->prefixes.erase(
                    std::remove(person->prefixes.begin(), person->prefixes.end(), symbol),
                    person->prefixes.end());
            if (adding) {
                person->prefixes += symbol;
                std::sort(person->prefixes.begin(), person->prefixes.end(), [&](char left, char right) {
                    return server.prefix_symbols.find(left) < server.prefix_symbols.find(right);
                });
            }
        } else if (adding && server.channel_modes_a.find(mode) != std::string::npos) {
            auto &arguments = buffer.modes[mode];
            if (std::find(arguments.begin(), arguments.end(), argument) == arguments.end()) {
                arguments.push_back(argument);
            }
        } else if (!adding && server.channel_modes_a.find(mode) != std::string::npos) {
            auto found = buffer.modes.find(mode);
            if (found != buffer.modes.end()) {
                found->second.erase(
                        std::remove(found->second.begin(), found->second.end(), argument),
                        found->second.end());
                if (found->second.empty()) {
                    buffer.modes.erase(found);
                }
            }
        } else if (adding) {
            buffer.modes[mode].clear();
            if (!argument.empty()) {
                buffer.modes[mode].push_back(argument);
            }
        } else {
            buffer.modes.erase(mode);
        }
    }
    return true;
}

NickRenameResult IrcSession::RenameNick(
        ServerState &server,
        const std::string &old_nick,
        const std::string &new_nick) const {
    // Rename and re-sort the person in every shared buffer.
    for (auto &entry : server.buffers) {
        auto person = std::find_if(entry.second.people.begin(), entry.second.people.end(), [&](const Person &candidate) {
            return IrcEquals(candidate.nick, old_nick, server.case_mapping);
        });
        if (person != entry.second.people.end()) {
            person->nick = new_nick;
            std::sort(entry.second.people.begin(), entry.second.people.end(), [&](const Person &left, const Person &right) {
                return IrcCasefold(left.nick, server.case_mapping) <
                        IrcCasefold(right.nick, server.case_mapping);
            });
        }
    }

    // Rename a direct-message buffer without discarding its state.
    NickRenameResult result;
    auto query = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
        return entry.second.kind == BufferKind::Query && IrcEquals(entry.first, old_nick, server.case_mapping);
    });
    if (query != server.buffers.end()) {
        auto old_name = query->first;
        for (auto &message : query->second.messages) {
            message.target = new_nick;
        }
        auto node = server.buffers.extract(query);
        node.key() = new_nick;
        server.buffers.insert(std::move(node));
        result.renamed_query = std::make_pair(old_name, new_nick);
    }

    // Update persistent query and self-nickname state.
    for (auto &saved : server.config.queries) {
        if (IrcEquals(saved, old_nick, server.case_mapping)) {
            saved = new_nick;
            result.config_changed = true;
        }
    }
    if (IrcEquals(server.config.nickname, old_nick, server.case_mapping)) {
        server.config.nickname = new_nick;
        result.config_changed = true;
    }
    return result;
}

BufferMessage IrcSession::MessageFromIrc(
        const ServerState &server,
        const std::string &target,
        MessageType type,
        const IrcMessage &source,
        const std::string &text,
        const std::string &current_timestamp) const {
    // Copy normalized identity, content, and all original IRCv3 tags.
    BufferMessage message;
    auto time = source.tags.find("time");
    message.timestamp = time == source.tags.end() ? current_timestamp : time->second;
    message.sender = source.Nick();
    message.source = source.prefix;
    auto account = source.tags.find("account");
    if (account != source.tags.end()) {
        message.account = account->second;
    }
    message.target = target;
    message.type = type;
    message.text = text;
    message.tags = source.tags;

    // Resolve the message ID under current and draft tag names.
    auto message_id = source.tags.find("msgid");
    if (message_id == source.tags.end()) {
        message_id = source.tags.find("draft/msgid");
    }
    if (message_id != source.tags.end()) {
        message.message_id = message_id->second;
    }

    // Associate batch, labeled-response, and reply context with the message.
    auto batch = source.tags.find("batch");
    if (batch != source.tags.end()) {
        message.batch = batch->second;
        message.historical = server.history_batches.count(message.batch) != 0;
    }
    auto label = source.tags.find("label");
    if (label != source.tags.end()) {
        message.response_label = label->second;
    } else if (!message.batch.empty()) {
        auto response = server.response_batches.find(message.batch);
        if (response != server.response_batches.end()) {
            message.response_label = response->second.label;
        }
    }
    auto reply = source.tags.find("+reply");
    if (reply != source.tags.end()) {
        message.reply_to = reply->second;
    }
    return message;
}

bool IrcSession::HasMessage(
        const ServerState &server,
        const BufferMessage &candidate) const {
    auto content = MessageContentKey(server, candidate);
    if (!candidate.message_id.empty() && server.message_ids.count(candidate.message_id) != 0) {
        return true;
    }
    return server.untagged_message_content.count(content) != 0;
}

std::optional<size_t> IrcSession::PendingEchoIndex(
        const Buffer &buffer,
        const BufferMessage &confirmed) const {
    // Prefer the server-returned label so identical concurrent sends remain distinct.
    if (!confirmed.response_label.empty()) {
        for (size_t index = 0; index < buffer.messages.size(); ++index) {
            auto &candidate = buffer.messages[index];
            if (candidate.pending_echo && candidate.response_label == confirmed.response_label) {
                return index;
            }
        }
        return std::nullopt;
    }

    // Servers without labeled responses can only reconcile by visible content.
    for (size_t index = 0; index < buffer.messages.size(); ++index) {
        auto &candidate = buffer.messages[index];
        if (candidate.pending_echo && candidate.response_label.empty() &&
                candidate.type == confirmed.type && candidate.text == confirmed.text) {
            return index;
        }
    }
    return std::nullopt;
}

size_t IrcSession::MessageStorageBytes(const BufferMessage &message) const {
    size_t bytes = sizeof(message) + message.timestamp.size() + message.sender.size() +
            message.source.size() + message.account.size() + message.target.size() +
            message.text.size() + message.message_id.size() + message.batch.size() +
            message.response_label.size() + message.reply_to.size();
    for (auto &tag : message.tags) {
        bytes += sizeof(tag) + tag.first.size() + tag.second.size();
    }
    for (auto &reaction : message.reactions) {
        bytes += sizeof(reaction) + reaction.first.size();
        for (auto &sender : reaction.second) {
            bytes += sizeof(sender) + sender.size();
        }
    }
    return bytes;
}

void IrcSession::IndexMessage(ServerState &server, const BufferMessage &message) const {
    if (message.message_id.empty()) {
        ++server.untagged_message_content[MessageContentKey(server, message)];
    } else {
        ++server.message_ids[message.message_id];
    }
}

void IrcSession::UnindexMessage(ServerState &server, const BufferMessage &message) const {
    auto &index = message.message_id.empty() ? server.untagged_message_content : server.message_ids;
    auto key = message.message_id.empty() ? MessageContentKey(server, message) : message.message_id;
    auto found = index.find(key);
    if (found == index.end()) {
        return;
    }
    if (--found->second == 0) {
        index.erase(found);
    }
}

void IrcSession::RebuildMessageIndex(ServerState &server) const {
    server.message_ids.clear();
    server.untagged_message_content.clear();
    for (auto &message : server.messages) {
        this->IndexMessage(server, message);
    }
    for (auto &entry : server.buffers) {
        for (auto &message : entry.second.messages) {
            this->IndexMessage(server, message);
        }
    }
}

bool IrcSession::ApplyReadMarker(Buffer &buffer, const std::string &timestamp) const {
    // Ignore an older marker received after this client has already read further.
    if (timestamp.empty() ||
            (!buffer.last_read_timestamp.empty() && timestamp <= buffer.last_read_timestamp)) {
        return false;
    }

    // Use the message ID when the referenced message is present, with the timestamp as fallback.
    buffer.last_read_message_id.clear();
    buffer.last_read_timestamp = timestamp;
    buffer.last_sent_read_timestamp = timestamp;
    for (auto &message : buffer.messages) {
        if (message.timestamp <= timestamp &&
                (message.type == MessageType::Chat || message.type == MessageType::Notice ||
                        message.type == MessageType::Action)) {
            buffer.last_read_message_id = message.message_id;
        }
    }
    return true;
}

std::string IrcSession::LatestReadMarkerTimestamp(const Buffer &buffer) const {
    // MARKREAD timestamps must come from a server-time tag, not the local wall clock.
    std::string latest;
    for (auto &message : buffer.messages) {
        if (message.tags.count("time") != 0 && message.timestamp > latest &&
                (message.type == MessageType::Chat || message.type == MessageType::Notice ||
                        message.type == MessageType::Action)) {
            latest = message.timestamp;
        }
    }
    return latest;
}

IrcMessageRoute IrcSession::RouteMessage(
        const ServerState &server,
        const IrcMessage &message) const {
    bool connection = (message.command == "PING" && !message.params.empty()) ||
            (message.command == "PONG" && !server.ping_token.empty() && !message.params.empty() &&
                    message.params.back() == server.ping_token) ||
            (message.command == "433" && server.state == ConnectionState::Connecting) ||
            message.command == "CAP" ||
            (message.command == "AUTHENTICATE" && server.sasl_in_progress &&
                    !message.params.empty()) ||
            (message.command == "903" && server.sasl_in_progress) ||
            ((message.command == "902" || message.command == "904" || message.command == "905" ||
                    message.command == "906" || message.command == "907") && server.sasl_in_progress &&
                    !message.params.empty()) ||
            message.command == "001";
    if (connection) {
        return IrcMessageRoute::Connection;
    }
    if (message.command == "REGISTER" && message.params.size() >= 3) {
        return IrcMessageRoute::AccountRegistration;
    }
    if (message.command == "322" && message.params.size() >= 4) {
        return IrcMessageRoute::ListRow;
    }
    if (message.command == "321" || message.command == "323") {
        return IrcMessageRoute::ListBoundary;
    }
    if ((message.command == "ACCOUNT" && !message.params.empty()) || message.command == "AWAY" ||
            (message.command == "CHGHOST" && message.params.size() >= 2) ||
            (message.command == "354" && message.params.size() >= 8 && message.params[1] == "152") ||
            (message.command == "352" && message.params.size() >= 7) ||
            (message.command == "315" && message.params.size() >= 2)) {
        return IrcMessageRoute::UserState;
    }
    if ((message.command == "JOIN" && !message.params.empty()) ||
            (message.command == "353" && message.params.size() >= 4) ||
            (message.command == "366" && message.params.size() >= 2) ||
            (message.command == "PART" && !message.params.empty()) ||
            (message.command == "KICK" && message.params.size() >= 2) || message.command == "QUIT" ||
            (message.command == "NICK" && !message.params.empty())) {
        return IrcMessageRoute::Membership;
    }
    if ((message.command == "332" && message.params.size() >= 3) ||
            (message.command == "331" && message.params.size() >= 2) ||
            (message.command == "TOPIC" && message.params.size() >= 2) || message.command == "MODE" ||
            (message.command == "324" && message.params.size() >= 3) ||
            (message.command == "221" && message.params.size() >= 2)) {
        return IrcMessageRoute::ChannelState;
    }
    if (((message.command == "FAIL" || message.command == "WARN" || message.command == "NOTE") &&
                message.params.size() >= 3) || message.command == "ACK") {
        return IrcMessageRoute::StandardReply;
    }
    if (message.command == "MARKREAD" && message.params.size() >= 2) {
        return IrcMessageRoute::ReadMarker;
    }
    if ((message.command == "TAGMSG" && !message.params.empty()) ||
            (message.command == "REDACT" && message.params.size() >= 2) ||
            (message.command == "RENAME" && message.params.size() >= 2) ||
            ((message.command == "730" || message.command == "731") && !message.params.empty())) {
        return IrcMessageRoute::Modern;
    }
    static const std::set<std::string> join_errors = {
            "403", "405", "471", "473", "474", "475", "476", "477"};
    if (join_errors.count(message.command) != 0 && message.params.size() >= 2) {
        return IrcMessageRoute::JoinError;
    }
    if (message.command == "317" && message.params.size() >= 3) {
        return IrcMessageRoute::WhoisIdle;
    }
    if ((message.command == "PRIVMSG" || message.command == "NOTICE") && message.params.size() >= 2) {
        return IrcMessageRoute::Chat;
    }
    if (!message.command.empty() && std::isdigit(static_cast<unsigned char>(message.command[0])) &&
            !message.params.empty()) {
        return IrcMessageRoute::Numeric;
    }
    if (message.command == "ERROR" && !message.params.empty()) {
        return IrcMessageRoute::Error;
    }
    return IrcMessageRoute::None;
}

bool IrcSession::ShouldDisplayJoin(
        const ServerState &server,
        const IrcMessage &message) const {
    return !IrcEquals(message.Nick(), server.config.nickname, server.case_mapping);
}

std::string IrcSession::EndCapabilityNegotiation(ServerState &server) const {
    server.cap_ended = true;
    return "CAP END";
}

IrcSessionActions IrcSession::FinishCapabilityList(ServerState &server) const {
    IrcSessionActions result;

    // Request independent IRCv3 features supported by the server.
    std::vector<std::string> requested;
    for (auto capability : {
            "message-tags", "server-time", "batch", "draft/chathistory", "echo-message",
            "account-tag", "account-notify", "extended-join", "away-notify", "multi-prefix",
            "userhost-in-names", "draft/channel-rename", "draft/message-redaction",
            "draft/account-registration", "draft/read-marker"}) {
        if (server.offered_capabilities.count(capability) != 0) {
            requested.push_back(capability);
        }
    }
    if (server.offered_capabilities.count("labeled-response") != 0 &&
            server.offered_capabilities.count("batch") != 0) {
        requested.push_back("labeled-response");
    }
    if (server.offered_capabilities.count("standard-replies") != 0) {
        requested.push_back("standard-replies");
    }

    // Enable multiline only when its required limits and batching are usable.
    if (server.offered_capabilities.count("draft/multiline") != 0 &&
            server.offered_capabilities.count("batch") != 0) {
        auto value = server.offered_capability_values["draft/multiline"];
        std::istringstream tokens(value);
        std::string token;
        while (std::getline(tokens, token, ',')) {
            auto equals = token.find('=');
            auto name = token.substr(0, equals);
            size_t limit;
            auto limit_text = equals == std::string::npos ? std::string() : token.substr(equals + 1);
            auto parsed = std::from_chars(
                    limit_text.data(), limit_text.data() + limit_text.size(), limit);
            if (parsed.ec != std::errc() || parsed.ptr != limit_text.data() + limit_text.size()) {
                continue;
            }
            if (name == "max-bytes") {
                server.multiline_max_bytes = std::min<size_t>(limit, 1024 * 1024);
            } else if (name == "max-lines") {
                server.multiline_max_lines = std::min<size_t>(limit, 10000);
            }
        }
        if (server.multiline_max_bytes != 0) {
            requested.push_back("draft/multiline");
        }
    }

    // Require SASL whenever the profile contains an account.
    if (!server.config.account.empty()) {
        if (server.offered_capabilities.count("sasl") == 0) {
            result.disconnect_reason = "Server does not support SASL authentication.";
            return result;
        }
        requested.push_back("sasl");
    }

    // Finish immediately or request all compatible capabilities at once.
    if (requested.empty()) {
        result.lines.push_back(this->EndCapabilityNegotiation(server));
        return result;
    }
    std::string line = "CAP REQ :";
    for (size_t i = 0; i < requested.size(); ++i) {
        if (i != 0) {
            line += " ";
        }
        line += requested[i];
    }
    result.lines.push_back(std::move(line));
    return result;
}

IrcSessionActions IrcSession::HandleCapabilityMessage(
        ServerState &server,
        const IrcMessage &message) const {
    IrcSessionActions result;
    if (message.params.size() < 3) {
        return result;
    }

    // Accumulate a possibly multiline capability listing.
    auto subcommand = message.params[1];
    std::transform(subcommand.begin(), subcommand.end(), subcommand.begin(), [](unsigned char c) {
        return std::toupper(c);
    });
    if (subcommand == "LS") {
        bool continued = message.params.size() >= 4 && message.params[2] == "*";
        std::istringstream capabilities(message.params.back());
        std::string capability;
        while (capabilities >> capability) {
            auto value = capability.find('=');
            auto name = capability.substr(0, value);
            server.offered_capabilities.insert(name);
            server.offered_capability_values[name] =
                    value == std::string::npos ? "" : capability.substr(value + 1);
        }
        if (!continued) {
            auto sts = server.offered_capability_values.find("sts");
            if (sts != server.offered_capability_values.end()) {
                result.sts_policy = sts->second;
            }
            auto requests = this->FinishCapabilityList(server);
            result.lines = std::move(requests.lines);
            result.disconnect_reason = std::move(requests.disconnect_reason);
        }
        return result;
    }

    // Return newly advertised STS policies to the application for persistence.
    if (subcommand == "NEW") {
        std::istringstream capabilities(message.params.back());
        std::string capability;
        while (capabilities >> capability) {
            auto equals = capability.find('=');
            auto name = capability.substr(0, equals);
            server.offered_capabilities.insert(name);
            server.offered_capability_values[name] =
                    equals == std::string::npos ? "" : capability.substr(equals + 1);
            if (name == "sts" && equals != std::string::npos) {
                result.sts_policy = capability.substr(equals + 1);
            }
        }
        return result;
    }

    // Stop capability-specific behavior as soon as CAP 302 withdraws support.
    if (subcommand == "DEL") {
        std::istringstream capabilities(message.params.back());
        std::string capability;
        while (capabilities >> capability) {
            server.offered_capabilities.erase(capability);
            server.offered_capability_values.erase(capability);
            server.enabled_capabilities.erase(capability);
        }
        return result;
    }

    // Record accepted capabilities and begin SASL when negotiated.
    if (subcommand == "ACK") {
        std::istringstream capabilities(message.params.back());
        std::string capability;
        while (capabilities >> capability) {
            if (!capability.empty() && capability[0] == '-') {
                server.enabled_capabilities.erase(capability.substr(1));
            } else {
                server.enabled_capabilities.insert(capability);
            }
        }
        if (server.enabled_capabilities.count("sasl") != 0 && !server.config.account.empty()) {
            auto offered = server.offered_capability_values["sasl"];
            auto offers = [&offered](const std::string &wanted) {
                std::istringstream mechanisms(offered);
                std::string mechanism;
                while (std::getline(mechanisms, mechanism, ',')) {
                    if (mechanism == wanted) {
                        return true;
                    }
                }
                return false;
            };

            // Prefer the configured client certificate, then use the password fallback.
            if (!server.config.client_certificate.empty() && offers("EXTERNAL")) {
                server.sasl_mechanism = "EXTERNAL";
            } else if (server.sasl_scram_available && offers("SCRAM-SHA-256")) {
                server.sasl_mechanism = "SCRAM-SHA-256";
            } else if (server.sasl_password_available && (offered.empty() || offers("PLAIN"))) {
                server.sasl_mechanism = "PLAIN";
            } else {
                result.disconnect_reason =
                        "Server does not offer a compatible SASL authentication mechanism.";
                return result;
            }
            server.sasl_in_progress = true;
            server.connection_stage = "SASL authentication";
            server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            result.lines.push_back("AUTHENTICATE " + server.sasl_mechanism);
            return result;
        }
    }

    // End negotiation after the final ACK or a nonfatal rejection.
    if ((subcommand == "ACK" || subcommand == "NAK") && !server.cap_ended) {
        if (subcommand == "NAK" && !server.config.account.empty()) {
            result.disconnect_reason = "Server rejected SASL authentication.";
            return result;
        }
        result.lines.push_back(this->EndCapabilityNegotiation(server));
    }
    return result;
}

bool IrcSession::CanRequestHistory(const ServerState &server) const {
    return server.enabled_capabilities.count("draft/chathistory") != 0 &&
            server.enabled_capabilities.count("batch") != 0;
}

const BufferMessage *IrcSession::HistoryBoundary(const Buffer &buffer, bool oldest) const {
    const BufferMessage *result = nullptr;
    for (auto &message : buffer.messages) {
        if (message.type != MessageType::Chat && message.type != MessageType::Notice &&
                message.type != MessageType::Action) {
            continue;
        }
        if (result == nullptr || (oldest && message.timestamp < result->timestamp) ||
                (!oldest && message.timestamp > result->timestamp)) {
            result = &message;
        }
    }
    return result;
}

std::string IrcSession::HistoryReference(
        const ServerState &server,
        const BufferMessage *message) const {
    if (message == nullptr) {
        return "";
    }
    for (auto &type : server.message_reference_types) {
        if (type == "msgid" && !message->message_id.empty()) {
            return "msgid=" + message->message_id;
        }
        if (type == "timestamp" && !message->timestamp.empty()) {
            return "timestamp=" + message->timestamp;
        }
    }
    return "";
}

HistoryRequestResult IrcSession::PrepareLatestHistory(
        ServerState &server,
        const std::string &target,
        std::chrono::steady_clock::time_point now) const {
    auto ensured = this->EnsureBuffer(
            server,
            target,
            this->IsChannel(server, target) ? BufferKind::Channel : BufferKind::Query);
    HistoryRequestResult result;
    result.buffer = ensured.buffer;
    result.buffer_created = ensured.created;
    if (!this->CanRequestHistory(server) || ensured.buffer->history_loading) {
        return result;
    }

    auto reference = this->HistoryReference(
            server, this->HistoryBoundary(*ensured.buffer, false));
    ensured.buffer->history_loading = true;
    ensured.buffer->request_deadline = now + std::chrono::seconds(30);
    ensured.buffer->history_request_prepend = false;
    ensured.buffer->history_request_initial = reference.empty();
    ensured.buffer->history_request_catchup = !reference.empty();
    ensured.buffer->history_request_newer = false;
    ensured.buffer->history_request_unread = !reference.empty();
    ensured.buffer->history_catchup_reference = reference;
    result.state_changed = true;
    result.line = "CHATHISTORY LATEST " + target + " * " + std::to_string(server.history_limit);
    return result;
}

HistoryRequestResult IrcSession::PrepareCatchupHistory(
        ServerState &server,
        const std::string &target,
        const std::string &reference,
        std::chrono::steady_clock::time_point now) const {
    HistoryRequestResult result;
    result.buffer = this->FindBuffer(server, target);
    if (result.buffer == nullptr || !this->CanRequestHistory(server) ||
            result.buffer->history_loading || reference.empty()) {
        return result;
    }

    result.buffer->history_loading = true;
    result.buffer->request_deadline = now + std::chrono::seconds(30);
    result.buffer->history_request_prepend = false;
    result.buffer->history_request_initial = false;
    result.buffer->history_request_catchup = true;
    result.buffer->history_request_newer = false;
    result.buffer->history_request_unread = true;
    result.state_changed = true;
    result.line = "CHATHISTORY BEFORE " + target + " " + reference + " " +
            std::to_string(server.history_limit);
    return result;
}

HistoryRequestResult IrcSession::PrepareHistorySince(
        ServerState &server,
        const std::string &target,
        const std::string &timestamp,
        std::chrono::steady_clock::time_point now) const {
    auto ensured = this->EnsureBuffer(server, target, BufferKind::Query);
    HistoryRequestResult result;
    result.buffer = ensured.buffer;
    result.buffer_created = ensured.created;
    if (!this->CanRequestHistory(server) || ensured.buffer->history_loading) {
        return result;
    }

    ensured.buffer->history_loading = true;
    ensured.buffer->request_deadline = now + std::chrono::seconds(30);
    ensured.buffer->history_request_prepend = false;
    ensured.buffer->history_request_initial = false;
    ensured.buffer->history_request_catchup = false;
    ensured.buffer->history_request_newer = false;
    ensured.buffer->history_request_unread = false;
    ensured.buffer->history_catchup_reference.clear();
    result.state_changed = true;
    result.line = "CHATHISTORY LATEST " + target + " timestamp=" + timestamp + " " +
            std::to_string(server.history_limit);
    return result;
}

HistoryRequestResult IrcSession::PrepareOlderHistory(
        ServerState &server,
        const std::string &target,
        std::chrono::steady_clock::time_point now) const {
    HistoryRequestResult result;
    result.buffer = this->FindBuffer(server, target);
    if (result.buffer == nullptr || !this->CanRequestHistory(server) ||
            result.buffer->history_loading || result.buffer->history_complete) {
        return result;
    }

    auto reference = this->HistoryReference(
            server, this->HistoryBoundary(*result.buffer, true));
    if (reference.empty()) {
        result.buffer->history_complete = true;
        result.state_changed = true;
        return result;
    }

    result.buffer->history_loading = true;
    result.buffer->request_deadline = now + std::chrono::seconds(30);
    result.buffer->history_request_prepend = true;
    result.buffer->history_request_initial = false;
    result.buffer->history_request_catchup = false;
    result.buffer->history_request_newer = false;
    result.buffer->history_request_unread = false;
    result.buffer->history_catchup_reference.clear();
    result.state_changed = true;
    result.line = "CHATHISTORY BEFORE " + target + " " + reference + " " +
            std::to_string(server.history_limit);
    return result;
}

HistoryRequestResult IrcSession::PrepareNewerHistory(
        ServerState &server,
        const std::string &target,
        std::chrono::steady_clock::time_point now) const {
    HistoryRequestResult result;
    result.buffer = this->FindBuffer(server, target);
    if (result.buffer == nullptr || !this->CanRequestHistory(server) ||
            result.buffer->history_loading || result.buffer->newer_history_complete) {
        return result;
    }

    auto reference = this->HistoryReference(
            server, this->HistoryBoundary(*result.buffer, false));
    if (reference.empty()) {
        result.buffer->newer_history_complete = true;
        result.state_changed = true;
        return result;
    }

    result.buffer->history_loading = true;
    result.buffer->request_deadline = now + std::chrono::seconds(30);
    result.buffer->history_request_prepend = false;
    result.buffer->history_request_initial = false;
    result.buffer->history_request_catchup = false;
    result.buffer->history_request_newer = true;
    result.buffer->history_request_unread = false;
    result.buffer->history_catchup_reference.clear();
    result.state_changed = true;
    result.line = "CHATHISTORY AFTER " + target + " " + reference + " " +
            std::to_string(server.history_limit);
    return result;
}

std::optional<std::string> IrcSession::PrepareHistoryTargets(
        const ServerState &server,
        const std::string &upper_timestamp) const {
    if (!this->CanRequestHistory(server) || server.history_targets_lower.empty()) {
        return std::nullopt;
    }
    return "CHATHISTORY TARGETS timestamp=" + upper_timestamp + " timestamp=" +
            server.history_targets_lower + " " + std::to_string(server.history_limit);
}
