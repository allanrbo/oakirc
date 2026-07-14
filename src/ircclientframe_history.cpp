#include "ircclientframe_internal.h"

bool IrcClientFrame::CanRequestHistory(const Server &server) const {
    return server.enabled_capabilities.count("draft/chathistory") != 0 &&
            server.enabled_capabilities.count("batch") != 0;
}

const BufferMessage *IrcClientFrame::HistoryBoundary(const Buffer &buffer, bool oldest) const {
    // Find the oldest or newest chat-like message usable as a boundary.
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

std::string IrcClientFrame::HistoryReference(const Server &server, const BufferMessage *message) const {
    if (message == nullptr) {
        return "";
    }
    // Use the server's preferred supported reference type.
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

void IrcClientFrame::RequestLatestHistory(Server &server, const std::string &target) {
    // Ensure the destination exists and prevent overlapping requests.
    auto &buffer = this->EnsureBuffer(
            server,
            target,
            this->IsChannel(server, target) ? BufferKind::Channel : BufferKind::Query);
    if (!this->CanRequestHistory(server) || buffer.history_loading) {
        return;
    }

    // Preserve the local boundary, then start from the server's newest page.
    auto reference = this->HistoryReference(server, this->HistoryBoundary(buffer, false));
    buffer.history_loading = true;
    buffer.request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    buffer.history_request_prepend = false;
    buffer.history_request_initial = reference.empty();
    buffer.history_request_catchup = !reference.empty();
    buffer.history_catchup_reference = reference;
    this->DisplaySelection();
    this->SendLabeled(
            server,
            "CHATHISTORY LATEST " + target + " * " + std::to_string(server.history_limit));
}

void IrcClientFrame::RequestCatchupHistory(
        Server &server,
        const std::string &target,
        const std::string &reference) {
    // Continue backward from the oldest message in the preceding catch-up page.
    auto buffer = this->FindBuffer(server, target);
    if (buffer == nullptr || !this->CanRequestHistory(server) || buffer->history_loading || reference.empty()) {
        return;
    }
    buffer->history_loading = true;
    buffer->request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    buffer->history_request_prepend = false;
    buffer->history_request_initial = false;
    buffer->history_request_catchup = true;
    this->DisplaySelection();
    this->SendLabeled(
            server,
            "CHATHISTORY BEFORE " + target + " " + reference + " " +
                    std::to_string(server.history_limit));
}

void IrcClientFrame::RequestHistorySince(Server &server, const std::string &target, const std::string &timestamp) {
    // Request a newly discovered query from the reconnect boundary.
    auto &buffer = this->EnsureBuffer(server, target, BufferKind::Query);
    if (!this->CanRequestHistory(server) || buffer.history_loading) {
        return;
    }
    buffer.history_loading = true;
    buffer.request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    buffer.history_request_prepend = false;
    buffer.history_request_initial = false;
    buffer.history_request_catchup = false;
    buffer.history_catchup_reference.clear();
    this->DisplaySelection();
    this->SendLabeled(
            server,
            "CHATHISTORY LATEST " + target + " timestamp=" + timestamp + " " +
                    std::to_string(server.history_limit));
}

void IrcClientFrame::RequestOlderHistory(Server &server, const std::string &target) {
    // Stop when the buffer is unavailable, busy, or already complete.
    auto buffer = this->FindBuffer(server, target);
    if (buffer == nullptr || !this->CanRequestHistory(server) || buffer->history_loading ||
            buffer->history_complete) {
        return;
    }

    // Mark a buffer complete when no usable boundary remains.
    auto reference = this->HistoryReference(server, this->HistoryBoundary(*buffer, true));
    if (reference.empty()) {
        buffer->history_complete = true;
        this->DisplaySelection();
        return;
    }

    // Request one page before the oldest local message.
    buffer->history_loading = true;
    buffer->request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    buffer->history_request_prepend = true;
    buffer->history_request_initial = false;
    buffer->history_request_catchup = false;
    buffer->history_catchup_reference.clear();
    this->DisplaySelection();
    this->SendLabeled(
            server,
            "CHATHISTORY BEFORE " + target + " " + reference + " " +
                    std::to_string(server.history_limit));
}

void IrcClientFrame::RequestHistoryTargets(Server &server, const std::string &upper_timestamp) {
    if (!this->CanRequestHistory(server) || server.history_targets_lower.empty()) {
        return;
    }
    this->SendLabeled(
            server,
            "CHATHISTORY TARGETS timestamp=" + upper_timestamp + " timestamp=" +
                    server.history_targets_lower + " " + std::to_string(server.history_limit));
}

void IrcClientFrame::MergeHistory(Server &server, HistoryBatch batch) {
    // Remember the visible size so prepending can preserve scroll position.
    auto &buffer = this->EnsureBuffer(
            server,
            batch.target,
            this->IsChannel(server, batch.target) ? BufferKind::Channel : BufferKind::Query);
    auto previous_visible_size = std::count_if(buffer.messages.begin(), buffer.messages.end(), [&](const auto &message) {
        return !this->ShouldHideMessage(server, message);
    });

    // Mark a server-retention gap before the first recoverable message.
    bool missing_history = !batch.catchup_reference.empty() && !batch.overlaps_catchup &&
            (batch.end || batch.oldest_reference.empty());
    if (missing_history) {
        BufferMessage marker;
        marker.timestamp = batch.oldest_timestamp.empty() ? CurrentTimestamp() : batch.oldest_timestamp;
        marker.target = batch.target;
        marker.text = "Some messages may be missing because they are no longer available from the server.";
        marker.historical = true;
        buffer.messages.push_back(std::move(marker));
    }

    // Index existing identities once instead of rescanning every buffer per message.
    std::set<std::string> message_ids;
    std::set<std::string> untagged_content;
    auto content_key = [&](const BufferMessage &message) {
        return message.timestamp + '\0' + message.sender + '\0' +
                IrcCasefold(message.target, server.case_mapping) + '\0' +
                std::to_string(static_cast<int>(message.type)) + '\0' + message.text;
    };
    auto index_message = [&](const BufferMessage &message) {
        if (message.message_id.empty()) {
            untagged_content.insert(content_key(message));
        } else {
            message_ids.insert(message.message_id);
        }
    };
    for (auto &message : server.messages) {
        index_message(message);
    }
    for (auto &entry : server.buffers) {
        for (auto &message : entry.second.messages) {
            index_message(message);
        }
    }

    // Merge new identities and restore chronological order.
    for (auto &message : batch.messages) {
        auto key = content_key(message);
        bool duplicate = message.message_id.empty() ? untagged_content.count(key) != 0 :
                message_ids.count(message.message_id) != 0 || untagged_content.count(key) != 0;
        if (duplicate) {
            continue;
        }
        if (message.message_id.empty()) {
            untagged_content.insert(std::move(key));
        } else {
            message_ids.insert(message.message_id);
        }
        buffer.messages.push_back(std::move(message));
    }
    std::stable_sort(buffer.messages.begin(), buffer.messages.end(), [](const auto &left, const auto &right) {
        return left.timestamp < right.timestamp;
    });

    // Complete the request and recalculate the buffer's read state.
    buffer.history_loading = false;
    buffer.request_deadline = std::chrono::steady_clock::time_point();
    if (batch.can_mark_complete && (batch.end || batch.messages.empty())) {
        buffer.history_complete = true;
    }
    std::string next_reference;
    if (!batch.catchup_reference.empty()) {
        if (batch.overlaps_catchup || missing_history) {
            buffer.history_catchup_reference.clear();
        } else {
            next_reference = batch.oldest_reference;
        }
    }
    this->RecalculateUnread(server, batch.target, buffer);

    // Redraw and keep the previous viewport stable after a prepend.
    auto selected = this->SelectedItem();
    bool selected_target = selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, batch.target, server.case_mapping);
    if (selected_target) {
        this->DisplaySelection();
    }
    if (batch.prepend && selected_target) {
        auto visible_size = std::count_if(buffer.messages.begin(), buffer.messages.end(), [&](const auto &message) {
            return !this->ShouldHideMessage(server, message);
        });
        this->chat_output_->ScrollLines(static_cast<int>(visible_size - previous_visible_size));
    }

    // Continue catch-up until the local boundary or server retention limit.
    if (!next_reference.empty()) {
        this->RequestCatchupHistory(server, batch.target, next_reference);
    }
}
