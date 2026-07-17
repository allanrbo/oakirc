#include "ircclientframe_internal.h"

bool IrcClientFrame::CanRequestHistory(const Server &server) const {
    return this->session_.CanRequestHistory(server);
}

const BufferMessage *IrcClientFrame::HistoryBoundary(const Buffer &buffer, bool oldest) const {
    return this->session_.HistoryBoundary(buffer, oldest);
}

std::string IrcClientFrame::HistoryReference(const Server &server, const BufferMessage *message) const {
    return this->session_.HistoryReference(server, message);
}

void IrcClientFrame::RequestLatestHistory(Server &server, const std::string &target) {
    auto request = this->session_.PrepareLatestHistory(
            server, target, std::chrono::steady_clock::now());
    if (request.buffer_created) {
        this->AddBufferTreeItem(server, target, *request.buffer);
        this->tree_->Expand(server.tree_item);
    }
    if (request.state_changed) {
        this->DisplaySelection();
    }
    if (request.line.has_value()) {
        this->SendLabeled(server, *request.line);
    }
}

void IrcClientFrame::RequestCatchupHistory(
        Server &server,
        const std::string &target,
        const std::string &reference) {
    auto request = this->session_.PrepareCatchupHistory(
            server, target, reference, std::chrono::steady_clock::now());
    if (request.state_changed) {
        this->DisplaySelection();
    }
    if (request.line.has_value()) {
        this->SendLabeled(server, *request.line);
    }
}

void IrcClientFrame::RequestHistorySince(
        Server &server,
        const std::string &target,
        const std::string &timestamp) {
    auto request = this->session_.PrepareHistorySince(
            server, target, timestamp, std::chrono::steady_clock::now());
    if (request.buffer_created) {
        this->AddBufferTreeItem(server, target, *request.buffer);
        this->tree_->Expand(server.tree_item);
    }
    if (request.state_changed) {
        request.buffer->history_request_unread = !server.history_since.empty();
        this->DisplaySelection();
    }
    if (request.line.has_value()) {
        this->SendLabeled(server, *request.line);
    }
}

void IrcClientFrame::RequestOlderHistory(Server &server, const std::string &target) {
    auto request = this->session_.PrepareOlderHistory(
            server, target, std::chrono::steady_clock::now());
    if (request.state_changed) {
        this->DisplaySelection();
    }
    if (request.line.has_value()) {
        this->SendLabeled(server, *request.line);
    }
}

void IrcClientFrame::RequestNewerHistory(Server &server, const std::string &target) {
    auto request = this->session_.PrepareNewerHistory(
            server, target, std::chrono::steady_clock::now());
    if (request.state_changed) {
        this->DisplaySelection();
    }
    if (request.line.has_value()) {
        this->SendLabeled(server, *request.line);
    }
}

void IrcClientFrame::RequestHistoryTargets(Server &server, const std::string &upper_timestamp) {
    auto line = this->session_.PrepareHistoryTargets(server, upper_timestamp);
    if (line.has_value() && this->SendLabeled(server, *line)) {
        server.history_targets_deadline =
                std::chrono::steady_clock::now() + std::chrono::seconds(30);
    } else if (line.has_value()) {
        server.history_targets_lower.clear();
        server.history_checkpoint_candidate.clear();
        server.history_targets_deadline = std::chrono::steady_clock::time_point();
    }
}

void IrcClientFrame::MergeHistory(Server &server, HistoryBatch batch) {
    // Record the server batch's timestamp range before moving its messages into the buffer.
    std::string fetched_oldest_timestamp;
    std::string fetched_newest_timestamp;
    for (auto &message : batch.messages) {
        if (fetched_oldest_timestamp.empty() || message.timestamp < fetched_oldest_timestamp) {
            fetched_oldest_timestamp = message.timestamp;
        }
        if (fetched_newest_timestamp.empty() || message.timestamp > fetched_newest_timestamp) {
            fetched_newest_timestamp = message.timestamp;
        }
    }

    // Preserve the selected in-memory window while merging the new page.
    auto &buffer = this->EnsureBuffer(
            server,
            batch.target,
            this->IsChannel(server, batch.target) ? BufferKind::Channel : BufferKind::Query);
    auto selected = this->SelectedItem();
    bool selected_target = selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, batch.target, server.case_mapping);
    bool view_at_end = !buffer.view_initialized || buffer.view_end == buffer.messages.size();
    auto previous_window_size = buffer.view_end - buffer.view_start;
    size_t anchor_offset = 0;
    std::optional<BufferMessage> view_anchor;
    std::optional<BufferMessage> read_marker;
    if (buffer.view_initialized && buffer.view_start < buffer.messages.size()) {
        auto anchor = buffer.view_start;
        while (anchor < buffer.view_end && this->ShouldHideMessage(server, buffer.messages[anchor])) {
            ++anchor;
        }
        if (anchor < buffer.view_end) {
            anchor_offset = anchor - buffer.view_start;
            view_anchor = buffer.messages[anchor];
        }
    }
    if (buffer.read_marker.has_value() && *buffer.read_marker < buffer.messages.size()) {
        read_marker = buffer.messages[*buffer.read_marker];
    }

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
        this->session_.IndexMessage(server, buffer.messages.back());
        server.stored_message_bytes += this->session_.MessageStorageBytes(buffer.messages.back());
        ++server.stored_message_count;
    }

    // Explain an empty anonymous query instead of silently showing a blank transcript.
    if (buffer.kind == BufferKind::Query && buffer.messages.empty() && batch.messages.empty() &&
            server.config.account.empty()) {
        BufferMessage marker;
        marker.timestamp = CurrentTimestamp();
        marker.target = batch.target;
        marker.text = "No direct-message history was returned. Account authentication may be required.";
        buffer.messages.push_back(std::move(marker));
        this->session_.IndexMessage(server, buffer.messages.back());
        server.stored_message_bytes += this->session_.MessageStorageBytes(buffer.messages.back());
        ++server.stored_message_count;
    }

    // Merge only unseen identities and restore chronological order.
    for (auto &message : batch.messages) {
        if (this->HasMessage(server, message)) {
            continue;
        }
        message.unread_replay = batch.mark_unread;
        buffer.messages.push_back(std::move(message));
        this->session_.IndexMessage(server, buffer.messages.back());
        server.stored_message_bytes += this->session_.MessageStorageBytes(buffer.messages.back());
        ++server.stored_message_count;
        this->StoreLocalHistory(server, buffer.messages.back());
    }
    std::stable_sort(buffer.messages.begin(), buffer.messages.end(), [](const auto &left, const auto &right) {
        return left.timestamp < right.timestamp;
    });
    this->EnforceMessageLimit(server);

    // Relocate the displayed read divider after chronological insertion.
    if (read_marker.has_value()) {
        buffer.read_marker.reset();
        for (size_t i = 0; i < buffer.messages.size(); ++i) {
            auto &message = buffer.messages[i];
            bool same_message = !read_marker->message_id.empty() ?
                    message.message_id == read_marker->message_id :
                    message.timestamp == read_marker->timestamp && message.sender == read_marker->sender &&
                            message.type == read_marker->type && message.text == read_marker->text;
            if (same_message) {
                buffer.read_marker = i;
                break;
            }
        }
    }

    // Relocate the old window anchor after chronological insertion.
    std::optional<size_t> anchor_index;
    if (view_anchor.has_value()) {
        for (size_t i = 0; i < buffer.messages.size(); ++i) {
            auto &message = buffer.messages[i];
            bool same_message = !view_anchor->message_id.empty() ?
                    message.message_id == view_anchor->message_id :
                    message.timestamp == view_anchor->timestamp && message.sender == view_anchor->sender &&
                            message.type == view_anchor->type && message.text == view_anchor->text;
            if (same_message) {
                anchor_index = i;
                break;
            }
        }
    }

    // Reveal half a window of newly prepended history without moving the old top message.
    bool reveal_older = batch.prepend && selected_target && buffer.view_scroll == 0 && anchor_index.has_value();
    if (reveal_older) {
        buffer.view_start = *anchor_index > 1000 ? *anchor_index - 1000 : 0;
        buffer.view_end = std::min(buffer.view_start + 2000, buffer.messages.size());
        buffer.view_anchor = anchor_index;
        buffer.view_anchor_at_bottom = false;
        buffer.view_follow_bottom = false;
    } else if (!batch.prepend && view_at_end && buffer.view_follow_bottom) {
        buffer.view_end = buffer.messages.size();
        buffer.view_start = buffer.view_end > 1600 ? buffer.view_end - 1600 : 0;
        buffer.view_scroll = -1;
    } else if (anchor_index.has_value()) {
        buffer.view_start = *anchor_index >= anchor_offset ? *anchor_index - anchor_offset : 0;
        buffer.view_end = std::min(buffer.view_start + previous_window_size, buffer.messages.size());
    }

    // Complete the request and recalculate the buffer's read state.
    buffer.history_loading = false;
    buffer.request_deadline = std::chrono::steady_clock::time_point();
    if (batch.can_mark_complete && (batch.end || batch.messages.empty())) {
        buffer.history_complete = true;
    }
    if (batch.newer && (batch.end || batch.messages.empty())) {
        buffer.newer_history_complete = true;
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

    // Redraw only when the completed batch belongs to the selected target.
    if (selected_target) {
        this->DisplaySelection();
    }
    this->ContinueBufferSearchAfterHistory(
            server, batch.target, fetched_oldest_timestamp, fetched_newest_timestamp);

    // Continue catch-up until the local boundary or server retention limit.
    if (!next_reference.empty()) {
        this->RequestCatchupHistory(server, batch.target, next_reference);
    }
}
