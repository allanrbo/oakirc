#include "ircclientframe_internal.h"

#include <queue>

bool IrcClientFrame::IsChannel(const Server &server, const std::string &target) const {
    return this->session_.IsChannel(server, target);
}

bool IrcClientFrame::BufferMatchesFilter(const std::string &target) const {
    auto filter = Lowercase(this->buffer_filter_->GetValue().ToStdString(wxMBConvUTF8()));
    return filter.empty() || Lowercase(target).find(filter) != std::string::npos;
}

wxTreeItemId IrcClientFrame::BufferTreeItem(const Server &server, const std::string &target) const {
    auto item = std::find_if(
            server.buffer_tree_items.begin(), server.buffer_tree_items.end(), [&](const auto &entry) {
                return IrcEquals(entry.first, target, server.case_mapping);
            });
    return item == server.buffer_tree_items.end() ? wxTreeItemId() : item->second;
}

void IrcClientFrame::AddBufferTreeItem(Server &server, const std::string &target, Buffer &buffer) {
    auto existing = std::find_if(
            server.buffer_tree_items.begin(), server.buffer_tree_items.end(), [&](const auto &entry) {
                return IrcEquals(entry.first, target, server.case_mapping);
            });
    if (!this->BufferMatchesFilter(target)) {
        if (existing != server.buffer_tree_items.end()) {
            server.buffer_tree_items.erase(existing);
        }
        return;
    }
    if (existing != server.buffer_tree_items.end()) {
        this->UpdateBufferLabel(server, target, buffer);
        return;
    }
    server.buffer_tree_items[target] = this->tree_->AppendItem(
            server.tree_item,
            wxString::FromUTF8(target),
            -1,
            -1,
            new BufferTreeData(&server, target));
    this->UpdateBufferLabel(server, target, buffer);
}

void IrcClientFrame::RebuildTree() {
    // Retain the semantic selection while replacing filtered tree items.
    auto selected = this->SelectedItem();
    auto *selected_server = selected == nullptr ? nullptr : selected->server;
    auto selected_target = selected == nullptr ? std::string() : selected->target;

    // Rebuild servers and saved conversations in configured order.
    this->tree_->DeleteAllItems();
    this->tree_root_ = this->tree_->AddRoot("Servers");
    for (auto &server : this->servers_) {
        server->buffer_tree_items.clear();
        server->tree_item = this->tree_->AppendItem(
                this->tree_root_,
                wxString::FromUTF8(server->config.name),
                -1,
                -1,
                new BufferTreeData(server.get(), ""));
        this->UpdateServerLabel(*server);
        std::set<std::string> added;
        for (auto &target : server->config.channels) {
            auto buffer = this->FindBuffer(*server, target);
            if (buffer != nullptr) {
                this->AddBufferTreeItem(*server, target, *buffer);
                added.insert(IrcCasefold(target, server->case_mapping));
            }
        }
        for (auto &target : server->config.queries) {
            auto buffer = this->FindBuffer(*server, target);
            if (buffer != nullptr) {
                this->AddBufferTreeItem(*server, target, *buffer);
                added.insert(IrcCasefold(target, server->case_mapping));
            }
        }
        for (auto &target : server->discovered_queries) {
            auto buffer = this->FindBuffer(*server, target);
            if (buffer != nullptr) {
                this->AddBufferTreeItem(*server, target, *buffer);
                added.insert(IrcCasefold(target, server->case_mapping));
            }
        }

        // Append transient buffers not present in either saved list.
        for (auto &entry : server->buffers) {
            if (added.count(IrcCasefold(entry.first, server->case_mapping)) == 0) {
                this->AddBufferTreeItem(*server, entry.first, entry.second);
            }
        }
        this->tree_->Expand(server->tree_item);
    }

    // Restore the selected buffer, falling back to its parent server.
    if (selected_server != nullptr) {
        auto buffer = selected_target.empty() ? nullptr : this->FindBuffer(*selected_server, selected_target);
        auto buffer_item = this->BufferTreeItem(*selected_server, selected_target);
        this->tree_->SelectItem(
                buffer != nullptr && buffer_item.IsOk() ? buffer_item : selected_server->tree_item);
    }
}

Buffer &IrcClientFrame::EnsureBuffer(Server &server, const std::string &target, BufferKind kind) {
    auto result = this->session_.EnsureBuffer(server, target, kind);
    if (result.created) {
        this->LoadLocalHistory(server, target, *result.buffer);
        this->AddBufferTreeItem(server, target, *result.buffer);
        this->tree_->Expand(server.tree_item);
    }
    return *result.buffer;
}

void IrcClientFrame::UpdateBufferLabel(Server &server, const std::string &target, Buffer &buffer) {
    auto item = this->BufferTreeItem(server, target);
    if (!item.IsOk()) {
        return;
    }
    // Add channel connection state to the base target name.
    wxString label = wxString::FromUTF8(target);
    if (buffer.kind == BufferKind::Channel) {
        if (buffer.channel_state == ChannelState::Offline) {
            label += " (offline)";
        } else if (buffer.channel_state == ChannelState::Joining) {
            label += " (joining)";
        } else if (buffer.channel_state == ChannelState::Parted) {
            label += " (parted)";
        } else if (buffer.channel_state == ChannelState::Kicked) {
            label += " (kicked)";
        } else if (buffer.channel_state == ChannelState::Failed) {
            label += " (failed)";
        }
    }

    // Add the highest-priority unread marker and visual emphasis.
    if (buffer.unread_kind == UnreadKind::Highlight) {
        label += " [! " + std::to_string(buffer.unread_count) + "]";
    } else if (buffer.unread_kind == UnreadKind::DirectMessage) {
        label += " [DM " + std::to_string(buffer.unread_count) + "]";
    } else if (buffer.unread_kind == UnreadKind::Activity) {
        label += " [" + std::to_string(buffer.unread_count) + "]";
    }
    this->tree_->SetItemText(item, label);
    this->tree_->SetItemBold(item, buffer.unread_kind != UnreadKind::None);
}

void IrcClientFrame::ShowWelcome() {
    if (this->servers_.empty()) {
        this->chat_output_->ChangeValue(
                "No servers have been added.\n\n"
                "Use Server > Add Server... or type /connect localhost:6697 below.");
    }
}

void IrcClientFrame::UpdateServerLabel(Server &server) {
    if (!server.tree_item.IsOk()) {
        return;
    }
    wxString label = wxString::FromUTF8(server.config.name) + " (disconnected)";
    if (server.state == ConnectionState::Connecting) {
        label = wxString::FromUTF8(server.config.name) + " (connecting)";
    } else if (server.state == ConnectionState::Connected) {
        label = wxString::FromUTF8(server.config.name);
        if (server.config.tls && !server.config.verify_tls && server.config.tls_fingerprint.empty()) {
            label += " (unverified TLS)";
        }
    }
    this->tree_->SetItemText(server.tree_item, label);
}

BufferTreeData *IrcClientFrame::SelectedItem() const {
    auto selection = this->tree_->GetSelection();
    if (!selection.IsOk()) {
        return nullptr;
    }
    return static_cast<BufferTreeData *>(this->tree_->GetItemData(selection));
}

Server *IrcClientFrame::SelectedServer() const {
    auto item = this->SelectedItem();
    return item == nullptr ? nullptr : item->server;
}

void IrcClientFrame::DisplaySelection() {
    // Resolve the selection and clear people from the previous buffer.
    auto item = this->SelectedItem();
    this->UpdatePeople(nullptr);
    this->UpdateTypingStatus(nullptr);
    this->UpdateTopic();
    if (item == nullptr) {
        this->ShowWelcome();
        return;
    }

    // Server selections display their status transcript without people.
    if (item->target.empty()) {
        this->RenderMessages(*item->server, item->server->messages);
        return;
    }

    // Buffer selections display the transcript and enriched people list.
    auto buffer = this->FindBuffer(*item->server, item->target);
    if (buffer == nullptr) {
        return;
    }
    this->RenderBuffer(*item->server, item->target, *buffer);
    this->UpdateTypingStatus(buffer);
    this->UpdatePeople(buffer);
}

void IrcClientFrame::UpdateTopic() {
    // Display topic state only for the selected channel.
    auto selected = this->SelectedItem();
    auto buffer = selected == nullptr || selected->target.empty() ? nullptr :
            this->FindBuffer(*selected->server, selected->target);
    if (buffer == nullptr || buffer->kind != BufferKind::Channel) {
        this->topic_->ChangeValue("");
        this->topic_view_button_->Enable(false);
        this->topic_button_->Enable(false);
        return;
    }

    this->topic_->ChangeValue(wxString::FromUTF8(
            buffer->topic.empty() ? "No topic is set" : buffer->topic));
    this->topic_view_button_->Enable(true);
    this->topic_button_->Enable(
            selected->server->state == ConnectionState::Connected &&
            buffer->channel_state == ChannelState::Joined);
}

void IrcClientFrame::UpdatePeople(const Buffer *buffer) {
    // Replace the people list without rerendering or scrolling the transcript.
    this->people_->Clear();
    this->displayed_people_.clear();
    if (buffer == nullptr) {
        return;
    }

    // Derive direct-message participants without treating them as channel members.
    auto selected = this->SelectedItem();
    if (buffer->kind == BufferKind::Query && selected != nullptr) {
        auto find_person = [&](const std::string &nick) {
            Person result;
            result.nick = nick;
            for (auto &entry : selected->server->buffers) {
                auto found = std::find_if(
                        entry.second.people.begin(),
                        entry.second.people.end(),
                        [&](const Person &person) {
                            return IrcEquals(person.nick, nick, selected->server->case_mapping);
                        });
                if (found != entry.second.people.end()) {
                    result = *found;
                    result.prefixes.clear();
                    break;
                }
            }
            return result;
        };

        auto self = find_person(selected->server->config.nickname);
        if (self.account.empty()) {
            self.account = selected->server->config.account;
        }
        this->displayed_people_.push_back(std::move(self));
        if (!IrcEquals(
                selected->target,
                selected->server->config.nickname,
                selected->server->case_mapping)) {
            this->displayed_people_.push_back(find_person(selected->target));
        }
    } else {
        this->displayed_people_ = buffer->people;
    }

    // Render the same compact privilege-prefix and nickname form for every row.
    for (auto &person : this->displayed_people_) {
        this->people_->Append(wxString::FromUTF8(person.prefixes + person.nick));
    }
}

void IrcClientFrame::UpdateTypingStatus(const Buffer *buffer) {
    // Summarize a bounded number of active typists in the native status field.
    std::vector<std::string> nicks;
    if (buffer != nullptr) {
        for (auto &entry : buffer->typing) {
            nicks.push_back(entry.first);
        }
    }
    if (nicks.empty()) {
        this->typing_indicator_.clear();
        this->RenderStatus();
        return;
    }

    std::string summary;
    auto visible = std::min<size_t>(nicks.size(), 1);
    for (size_t i = 0; i < visible; ++i) {
        summary += (summary.empty() ? "" : ", ") + nicks[i];
    }
    if (nicks.size() > visible) {
        summary += " and " + std::to_string(nicks.size() - visible) + " others";
    }
    summary += nicks.size() == 1 ? " is typing..." : " are typing...";
    this->typing_indicator_ = std::move(summary);
    this->RenderStatus();
}

void IrcClientFrame::RenderStatus() {
    auto text = this->connection_status_;
    if (!this->typing_indicator_.empty()) {
        text += (text.empty() ? "" : " | ") + this->typing_indicator_;
    }
    this->SetStatusText(wxString::FromUTF8(text));
}

void IrcClientFrame::ApplyMessagePreferences() {
    // Apply trace retention immediately to existing in-memory traces.
    this->protocol_trace_limit_ = std::clamp<long>(
            this->config_->ReadLong("/protocol_trace_lines", 2000), 100, 100000);
    for (auto &server : this->servers_) {
        while (server->protocol_trace.size() > this->protocol_trace_limit_) {
            server->protocol_trace.pop_front();
        }
    }

    // Load existing local records when the user enables persistence.
    auto local_history_enabled = this->config_->ReadBool("/local_history", false);
    if (local_history_enabled && !this->local_history_enabled_) {
        this->local_history_enabled_ = true;
        for (auto &server : this->servers_) {
            for (auto &entry : server->buffers) {
                this->LoadLocalHistory(*server, entry.first, entry.second);
            }
        }
    } else {
        this->local_history_enabled_ = local_history_enabled;
    }

    // Recalculate message visibility and unread state under the new preferences.
    for (auto &server : this->servers_) {
        for (auto &entry : server->buffers) {
            this->RecalculateUnread(*server, entry.first, entry.second);
        }
    }
    this->DisplaySelection();
    this->UpdateConnectionStatus(std::chrono::steady_clock::now());
}

void IrcClientFrame::EraseLocalHistory() {
    if (wxMessageBox(
                "Erase all local history for this profile? This cannot be undone.",
                "Erase Local History",
                wxYES_NO | wxNO_DEFAULT | wxICON_WARNING,
                this) == wxYES) {
        this->local_history_worker_->EraseAll();
    }
}

wxTextAttr IrcClientFrame::MessageStyle() const {
    wxTextAttr style;
    style.SetFont(this->chat_output_->GetFont());
    style.SetTextColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
    style.SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW));
    style.SetAlignment(wxTEXT_ALIGNMENT_LEFT);
    return style;
}

wxColour IrcClientFrame::IrcColour(const std::string &value, const wxColour &fallback) const {
    // Accept explicit hexadecimal colours from IRC's extended colour code.
    if (value.empty()) {
        return fallback;
    }
    if (value[0] == '#') {
        wxColour colour(wxString::FromUTF8(value));
        return colour.IsOk() ? colour : fallback;
    }

    // Map traditional numeric IRC colours through the standard palette.
    long index;
    if (!wxString::FromUTF8(value).ToLong(&index)) {
        return fallback;
    }
    static const char *colours[] = {
        "#ffffff", "#000000", "#00007f", "#009300", "#ff0000", "#7f0000", "#9c009c", "#fc7f00",
        "#ffff00", "#00fc00", "#009393", "#00ffff", "#0000fc", "#ff00ff", "#7f7f7f", "#d2d2d2"
    };
    if (index < 0 || index >= static_cast<long>(std::size(colours))) {
        return fallback;
    }
    return wxColour(colours[index]);
}

wxColour IrcClientFrame::NickColour(const std::string &nick) const {
    // Hash each nickname into a palette selected for the system appearance.
    unsigned int hash = 5381;
    for (unsigned char c : nick) {
        hash = hash * 33 + c;
    }
    bool dark = wxSystemSettings::GetAppearance().IsDark();
    static const char *dark_colours[] = {
        "#65b7ff", "#72d572", "#ff9e80", "#ce93d8", "#ffd166", "#80cbc4"
    };
    static const char *light_colours[] = {
        "#005bbb", "#287a28", "#b52b00", "#7b1fa2", "#986500", "#00796b"
    };
    return wxColour(dark ? dark_colours[hash % std::size(dark_colours)] :
                           light_colours[hash % std::size(light_colours)]);
}

void IrcClientFrame::AppendStyledText(const std::string &text, const wxTextAttr &style) {
    this->chat_output_->SetDefaultStyle(style);
    this->chat_output_->AppendText(wxString::FromUTF8(text));
}

void IrcClientFrame::AppendFormattedText(const std::string &text, const wxTextAttr &base) {
    // Translate parsed IRC spans into wxWidgets text attributes.
    for (auto &span : ParseIrcFormatting(text)) {
        auto style = base;
        auto font = style.GetFont();
        font.SetWeight(span.bold ? wxFONTWEIGHT_BOLD : font.GetWeight());
        font.SetStyle(span.italic ? wxFONTSTYLE_ITALIC : font.GetStyle());
        font.SetUnderlined(span.underline || font.GetUnderlined());
        font.SetStrikethrough(span.strikethrough || font.GetStrikethrough());
        style.SetFont(font);
        style.SetTextColour(this->IrcColour(span.foreground, style.GetTextColour()));
        style.SetBackgroundColour(this->IrcColour(span.background, style.GetBackgroundColour()));
        if (span.reverse) {
            auto foreground = style.GetTextColour();
            style.SetTextColour(style.GetBackgroundColour());
            style.SetBackgroundColour(foreground);
        }
        this->AppendStyledText(span.text, style);
    }
}

void IrcClientFrame::AppendRenderedMessage(
        const BufferMessage &message,
        const BufferMessage *reply_parent) {
    // Interpret IRCv3 server time as UTC and convert it to local time.
    wxDateTime local_timestamp;
    bool valid_timestamp = message.timestamp.size() >= 20 && message.timestamp[10] == 'T' &&
            message.timestamp.back() == 'Z' &&
            local_timestamp.ParseISOCombined(wxString::FromUTF8(message.timestamp.substr(0, 19)));
    if (valid_timestamp) {
        local_timestamp.MakeFromUTC();
    }

    // Establish normal and muted styles, adding a divider for each local day.
    auto normal = this->MessageStyle();
    auto muted = normal;
    size_t prefix_width = 0;
    muted.SetTextColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));

    // Separate this message from existing content without leaving a trailing blank line.
    auto position = this->chat_output_->GetLastPosition();
    if (position > 0 && this->chat_output_->GetRange(position - 1, position) != "\n") {
        this->AppendStyledText("\n", normal);
    }
    if (valid_timestamp) {
        auto date = local_timestamp.FormatISODate().ToStdString(wxMBConvUTF8());
        if (date != this->rendered_date_) {
            auto label = local_timestamp.Format("%A, %B ") +
                    wxString::Format("%d", local_timestamp.GetDay()) + local_timestamp.Format(", %Y");
            this->AppendStyledText(label.ToStdString(wxMBConvUTF8()) + "\n", muted);
            this->rendered_date_ = date;
        }
    }

    // Preview the referenced message without moving this reply out of chronological order.
    if (!message.reply_to.empty()) {
        wxString preview = "Reply to an earlier message";
        if (reply_parent != nullptr) {
            wxDateTime parent_timestamp;
            bool valid_parent_timestamp = reply_parent->timestamp.size() >= 20 &&
                    reply_parent->timestamp[10] == 'T' && reply_parent->timestamp.back() == 'Z' &&
                    parent_timestamp.ParseISOCombined(
                            wxString::FromUTF8(reply_parent->timestamp.substr(0, 19)));
            if (valid_parent_timestamp) {
                parent_timestamp.MakeFromUTC();
            }

            // Keep the preview compact and single-line while retaining useful identity context.
            auto text = wxString::FromUTF8(StripIrcFormatting(reply_parent->text));
            text.Replace("\r", " ");
            text.Replace("\n", " ");
            text.Replace("\t", " ");
            if (text.size() > 80) {
                text = text.Left(77) + "...";
            }
            preview = "Reply to ";
            if (valid_parent_timestamp) {
                preview += "[" + parent_timestamp.Format("%H:%M") + "] ";
            }
            preview += "<" + wxString::FromUTF8(reply_parent->sender) + ">: " + text;
        }
        this->AppendStyledText(preview.ToStdString(wxMBConvUTF8()) + "\n", muted);

        // Indent the reply itself so the parent preview remains the visual anchor.
        this->AppendStyledText("    ", normal);
        prefix_width = 4;
    }

    if (valid_timestamp) {
        this->AppendStyledText(
                "[" + local_timestamp.Format("%H:%M").ToStdString(wxMBConvUTF8()) + "] ", muted);
        prefix_width = 8;
    }

    // Render the sender prefix and choose a body style by message type.
    auto body = normal;
    if (message.type == MessageType::Chat) {
        this->AppendStyledText("<", normal);
        auto nick = normal;
        nick.SetTextColour(this->NickColour(message.sender));
        auto font = nick.GetFont();
        font.SetWeight(wxFONTWEIGHT_BOLD);
        nick.SetFont(font);
        this->AppendStyledText(message.sender, nick);
        this->AppendStyledText("> ", normal);
        prefix_width += wxString::FromUTF8(message.sender).size() + 3;
    } else if (message.type == MessageType::Notice) {
        this->AppendStyledText("-" + message.sender + "- ", muted);
        prefix_width += wxString::FromUTF8(message.sender).size() + 3;
        body = muted;
    } else if (message.type == MessageType::Action) {
        this->AppendStyledText("* " + message.sender + " ", this->MessageStyle());
        prefix_width += wxString::FromUTF8(message.sender).size() + 3;
        auto font = body.GetFont();
        font.SetStyle(wxFONTSTYLE_ITALIC);
        body.SetFont(font);
    } else if (message.type == MessageType::Error) {
        body.SetTextColour(wxColour("#d32f2f"));
        auto font = body.GetFont();
        font.SetWeight(wxFONTWEIGHT_BOLD);
        body.SetFont(font);
    } else if (message.type == MessageType::Status || message.type == MessageType::Join ||
            message.type == MessageType::Part) {
        body = muted;
    }

    // Append the formatted body and modern message annotations.
    this->AppendFormattedText(IndentContinuationLines(message.text, prefix_width), body);
    if (message.unconfirmed) {
        this->AppendStyledText(" [unconfirmed]", muted);
    }
    if (!message.reactions.empty()) {
        // Keep reactions compact while making the people behind them explicit.
        auto reaction_style = normal;
        reaction_style.SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE));
        this->AppendStyledText("\n    ", normal);
        bool first = true;
        for (auto &reaction : message.reactions) {
            auto chip = std::string(first ? "" : " ") + "[" + reaction.first + " ";
            bool first_sender = true;
            for (auto &sender : reaction.second) {
                chip += std::string(first_sender ? "" : ", ") + sender;
                first_sender = false;
            }
            chip += "]";
            this->AppendStyledText(chip, reaction_style);
            first = false;
        }
    }
}

void IrcClientFrame::RenderMessages(const Server &server, const std::vector<BufferMessage> &messages) {
    // Bound server-console rendering independently from retained in-memory messages.
    this->chat_output_->Freeze();
    this->chat_output_->Clear();
    this->rendered_date_.clear();
    this->rendered_message_ranges_.clear();
    long search_start = -1;
    long search_end = -1;
    std::map<std::string, const BufferMessage *> messages_by_id;
    for (auto &message : messages) {
        if (!message.message_id.empty()) {
            messages_by_id[message.message_id] = &message;
        }
    }
    auto start = messages.size() > 2000 ? messages.size() - 2000 : 0;
    for (size_t i = start; i < messages.size(); ++i) {
        auto &message = messages[i];
        if (!this->ShouldHideMessage(server, message)) {
            auto message_start = this->chat_output_->GetLastPosition();
            auto parent = messages_by_id.find(message.reply_to);
            this->AppendRenderedMessage(
                    message,
                    parent == messages_by_id.end() ? nullptr : parent->second);
            if (this->search_reveal_pending_ && server.id == this->search_server_id_ &&
                    this->search_target_.empty() &&
                    this->search_message_index_ == i) {
                auto message_end = this->chat_output_->GetLastPosition();
                auto rendered = this->chat_output_->GetRange(message_start, message_end);
                auto offset = rendered.Lower().find(
                        wxString::FromUTF8(this->search_query_).Lower());
                search_start = offset == wxString::npos ? message_start : message_start + offset;
                search_end = offset == wxString::npos ? message_end :
                        search_start + wxString::FromUTF8(this->search_query_).size();
            }
        }
    }
    this->chat_output_->Thaw();
    if (search_start >= 0) {
        this->search_reveal_pending_ = false;
    }

    // Reveal the exact rendered query after GTK has laid out the replaced transcript.
    if (search_start >= 0) {
        auto server_id = server.id;
        this->CallAfter([this, server_id, search_start, search_end]() {
            auto selected = this->SelectedItem();
            if (selected == nullptr || selected->server->id != server_id || !selected->target.empty()) {
                return;
            }
            this->chat_output_->SetSelection(search_start, search_end);
            this->chat_output_->ShowPosition(search_start);
            this->chat_output_->SetFocus();
        });
    }
}

void IrcClientFrame::RenderBuffer(Server &server, const std::string &target, Buffer &buffer) {
    // Initialize and clamp the buffer's bounded message window.
    if (!buffer.view_initialized) {
        buffer.view_end = buffer.messages.size();
        buffer.view_start = buffer.view_end > 1600 ? buffer.view_end - 1600 : 0;
        buffer.view_scroll = -1;
        buffer.view_initialized = true;
    }
    buffer.view_start = std::min(buffer.view_start, buffer.messages.size());
    buffer.view_end = std::min(std::max(buffer.view_end, buffer.view_start), buffer.messages.size());
    if (buffer.view_end - buffer.view_start > 2000) {
        buffer.view_end = buffer.view_start + 2000;
    }
    this->chat_output_->SetBottomFollowing(buffer.view_follow_bottom);

    // Retain an edge message while replacing one half of the rendered window.
    auto anchor_index = buffer.view_anchor;
    bool anchor_at_bottom = buffer.view_anchor_at_bottom;
    buffer.view_anchor.reset();
    buffer.view_anchor_at_bottom = false;
    long anchor_position = -1;
    long scroll_marker_position = -1;
    long search_start = -1;
    long search_end = -1;
    int messages_after_anchor = 0;

    // Render the history boundary or in-progress indicator first.
    this->chat_output_->Freeze();
    this->chat_output_->Clear();
    this->rendered_date_.clear();
    this->rendered_message_ranges_.clear();
    auto muted = this->MessageStyle();
    muted.SetTextColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
    std::map<std::string, const BufferMessage *> messages_by_id;
    for (auto &message : buffer.messages) {
        if (!message.message_id.empty()) {
            messages_by_id[message.message_id] = &message;
        }
    }
    if (buffer.view_start == 0 && buffer.history_loading) {
        this->AppendStyledText("[Loading history...]\n", muted);
    } else if (buffer.view_start == 0 && buffer.history_complete) {
        this->AppendStyledText("[Beginning of available history]\n", muted);
    }

    // Render visible messages with the divider captured when this buffer was opened.
    int visible_rows = std::max(
            1,
            this->chat_output_->GetClientSize().y / this->chat_output_->GetCharHeight() - 1);
    for (size_t i = buffer.view_start; i < buffer.view_end; ++i) {
        if (this->ShouldHideMessage(server, buffer.messages[i])) {
            continue;
        }
        if (anchor_index.has_value() && *anchor_index == i) {
            anchor_position = this->chat_output_->GetLastPosition();
        }
        if (anchor_position >= 0 && !anchor_at_bottom && scroll_marker_position < 0 &&
                messages_after_anchor >= visible_rows) {
            scroll_marker_position = this->chat_output_->GetLastPosition();
        }
        if (buffer.read_marker.has_value() && *buffer.read_marker == i) {
            auto position = this->chat_output_->GetLastPosition();
            if (position > 0 && this->chat_output_->GetRange(position - 1, position) != "\n") {
                this->AppendStyledText("\n", muted);
            }
            this->AppendStyledText("[New messages]\n", muted);
        }
        auto message_start = this->chat_output_->GetLastPosition();
        auto parent = messages_by_id.find(buffer.messages[i].reply_to);
        this->AppendRenderedMessage(
                buffer.messages[i],
                parent == messages_by_id.end() ? nullptr : parent->second);
        auto message_end = this->chat_output_->GetLastPosition();
        if (!buffer.messages[i].message_id.empty()) {
            this->rendered_message_ranges_.push_back(
                    {message_start, message_end, buffer.messages[i].message_id});
        }
        if (this->search_reveal_pending_ && server.id == this->search_server_id_ &&
                IrcEquals(target, this->search_target_, server.case_mapping) &&
                this->search_message_index_ == i) {
            auto rendered = this->chat_output_->GetRange(message_start, message_end);
            auto offset = rendered.Lower().find(
                    wxString::FromUTF8(this->search_query_).Lower());
            search_start = offset == wxString::npos ? message_start : message_start + offset;
            search_end = offset == wxString::npos ? message_end :
                    search_start + wxString::FromUTF8(this->search_query_).size();
        }
        if (anchor_position >= 0) {
            ++messages_after_anchor;
        }
    }

    // Let GTK's deferred insertion scroll place the retained edge approximately where it was.
    if (anchor_position >= 0) {
        this->chat_output_->SetInsertionPoint(
                anchor_at_bottom ? anchor_position :
                        (scroll_marker_position >= 0 ? scroll_marker_position : this->chat_output_->GetLastPosition()));
    } else if (buffer.view_follow_bottom) {
        this->chat_output_->SetInsertionPointEnd();
    } else {
        this->chat_output_->SetInsertionPoint(0);
    }
    this->chat_output_->Thaw();
    if (search_start >= 0) {
        this->search_reveal_pending_ = false;
    }

    // Restore ordinary saved offsets after GTK has processed its deferred insertion scroll.
    auto generation = ++buffer.view_generation;
    auto saved_scroll = buffer.view_scroll;
    auto *server_pointer = &server;
    auto follow_bottom = buffer.view_follow_bottom;
    this->CallAfter([this, server_pointer, target, generation, saved_scroll, anchor_position,
                            follow_bottom, search_start, search_end]() {
        this->CallAfter([this, server_pointer, target, generation, saved_scroll, anchor_position,
                                follow_bottom, search_start, search_end]() {
            auto selected = this->SelectedItem();
            if (selected == nullptr || selected->server != server_pointer ||
                    !IrcEquals(selected->target, target, server_pointer->case_mapping)) {
                return;
            }
            auto current = this->FindBuffer(*server_pointer, target);
            if (current == nullptr || current->view_generation != generation) {
                return;
            }
            if (search_start >= 0) {
                this->chat_output_->SetSelection(search_start, search_end);
                this->chat_output_->ShowPosition(search_start);
                this->chat_output_->SetFocus();
            } else if (anchor_position < 0 && !follow_bottom && saved_scroll >= 0) {
                this->chat_output_->SetScrollPos(wxVERTICAL, saved_scroll);
            }
            current->view_scroll = this->chat_output_->GetScrollPos(wxVERTICAL);
        });
    });
}

BufferMessage IrcClientFrame::MessageFromIrc(
        Server &server,
        const std::string &target,
        MessageType type,
        const IrcMessage &source,
        const std::string &text) const {
    return this->session_.MessageFromIrc(
            server, target, type, source, text, CurrentTimestamp());
}

bool IrcClientFrame::HasMessage(const Server &server, const BufferMessage &candidate) const {
    return this->session_.HasMessage(server, candidate);
}

void IrcClientFrame::RebuildMessageIndex(Server &server) {
    // Rebuild identities and accounting after a bulk mutation or removal.
    this->session_.RebuildMessageIndex(server);
    server.stored_message_count = server.messages.size();
    server.stored_message_bytes = 0;
    for (auto &message : server.messages) {
        server.stored_message_bytes += this->session_.MessageStorageBytes(message);
    }
    for (auto &entry : server.buffers) {
        server.stored_message_count += entry.second.messages.size();
        for (auto &message : entry.second.messages) {
            server.stored_message_bytes += this->session_.MessageStorageBytes(message);
        }
    }
}

void IrcClientFrame::EnforceMessageLimit(Server &server) {
    if (server.stored_message_count <= 30000 &&
            server.stored_message_bytes <= 100 * 1024 * 1024) {
        return;
    }

    // Treat the server transcript and each conversation as chronological containers.
    struct MessageContainer {
        std::vector<BufferMessage> *messages;
        Buffer *buffer;
        std::string target;
        size_t remove = 0;
    };
    std::vector<MessageContainer> containers = {{&server.messages, nullptr, ""}};
    for (auto &entry : server.buffers) {
        containers.push_back({&entry.second.messages, &entry.second, entry.first});
    }

    // Seed a heap with the oldest message in each chronological container.
    struct Candidate {
        size_t container;
        size_t message;
    };
    auto newer = [&](const Candidate &left, const Candidate &right) {
        auto &left_message = (*containers[left.container].messages)[left.message];
        auto &right_message = (*containers[right.container].messages)[right.message];
        if (left_message.timestamp != right_message.timestamp) {
            return left_message.timestamp > right_message.timestamp;
        }
        return left.container > right.container;
    };
    std::priority_queue<Candidate, std::vector<Candidate>, decltype(newer)> oldest(newer);
    for (size_t index = 0; index < containers.size(); ++index) {
        if (!containers[index].messages->empty()) {
            oldest.push({index, 0});
        }
    }

    // Remove globally oldest prefixes in O(messages log buffers), not O(messages * buffers).
    while ((server.stored_message_count > 30000 ||
            server.stored_message_bytes > 100 * 1024 * 1024) && !oldest.empty()) {
        auto candidate = oldest.top();
        oldest.pop();
        auto &container = containers[candidate.container];
        auto &message = (*container.messages)[candidate.message];
        ++container.remove;
        this->session_.UnindexMessage(server, message);
        server.stored_message_bytes -= this->session_.MessageStorageBytes(message);
        --server.stored_message_count;
        if (container.remove < container.messages->size()) {
            oldest.push({candidate.container, container.remove});
        }
    }

    // Erase each selected prefix once and shift its in-memory view coordinates.
    for (auto &container : containers) {
        if (container.remove == 0) {
            continue;
        }
        container.messages->erase(
                container.messages->begin(), container.messages->begin() + container.remove);
        if (container.buffer == nullptr) {
            continue;
        }
        auto shift = [&](size_t value) {
            return value > container.remove ? value - container.remove : 0;
        };
        container.buffer->view_start = shift(container.buffer->view_start);
        container.buffer->view_end = shift(container.buffer->view_end);
        if (container.buffer->view_anchor.has_value()) {
            if (*container.buffer->view_anchor < container.remove) {
                container.buffer->view_anchor.reset();
            } else {
                *container.buffer->view_anchor -= container.remove;
            }
        }
        if (container.buffer->read_marker.has_value()) {
            if (*container.buffer->read_marker < container.remove) {
                container.buffer->read_marker.reset();
            } else {
                *container.buffer->read_marker -= container.remove;
            }
        }
        this->RecalculateUnread(server, container.target, *container.buffer);
    }
}

void IrcClientFrame::LoadLocalHistory(
        Server &server,
        const std::string &target,
        Buffer &buffer) {
    if (!this->local_history_enabled_ || buffer.local_history_loading || buffer.local_history_loaded) {
        return;
    }
    buffer.local_history_loading = true;
    this->local_history_worker_->Load(server.id, server.config, target);
}

void IrcClientFrame::OnLocalHistoryEvent(wxThreadEvent &thread_event) {
    auto event = thread_event.GetPayload<LocalHistoryEvent>();
    if (event.type == LocalHistoryEventType::Erased) {
        wxMessageBox("Local history was erased.", "Local History", wxOK | wxICON_INFORMATION, this);
        return;
    }
    if (event.type == LocalHistoryEventType::EraseFailed) {
        wxMessageBox("Local history could not be erased.", "Local History", wxOK | wxICON_ERROR, this);
        return;
    }
    auto server_entry = std::find_if(this->servers_.begin(), this->servers_.end(), [&](const auto &server) {
        return server->id == event.server_id;
    });
    if (server_entry == this->servers_.end()) {
        return;
    }
    auto &server = **server_entry;

    // Leave one persistent transcript error instead of silently losing enabled logging.
    if (event.type == LocalHistoryEventType::WriteFailed) {
        if (!this->local_history_error_reported_) {
            this->local_history_error_reported_ = true;
            this->Append(server, "", "Local history could not be written to disk.");
        }
        return;
    }
    auto buffer = this->FindBuffer(server, event.target);
    if (buffer == nullptr) {
        return;
    }
    buffer->local_history_loading = false;
    if (!this->local_history_enabled_) {
        return;
    }
    buffer->local_history_loaded = true;

    // Merge retained records through the same identity index used for server history.
    for (auto &message : event.messages) {
        if (this->ShouldIgnore(server, message) || this->HasMessage(server, message)) {
            continue;
        }
        buffer->messages.push_back(std::move(message));
        this->session_.IndexMessage(server, buffer->messages.back());
        server.stored_message_bytes += this->session_.MessageStorageBytes(buffer->messages.back());
        ++server.stored_message_count;
    }
    std::stable_sort(buffer->messages.begin(), buffer->messages.end(), [](const auto &left, const auto &right) {
        return left.timestamp < right.timestamp;
    });
    buffer->view_initialized = false;
    this->EnforceMessageLimit(server);

    auto selected = this->SelectedItem();
    if (selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, event.target, server.case_mapping)) {
        this->DisplaySelection();
    }
}

void IrcClientFrame::StoreLocalHistory(
        const Server &server,
        const BufferMessage &message) {
    if (!this->local_history_enabled_ || message.pending_echo || message.target.empty()) {
        return;
    }
    if (message.type == MessageType::Chat || message.type == MessageType::Notice ||
            message.type == MessageType::Action) {
        this->local_history_worker_->Append(server.id, server.config, message);
    }
}

void IrcClientFrame::Append(Server &server, BufferMessage message) {
    // Replace an immediate local echo with the server-confirmed copy and metadata.
    if (IrcEquals(message.sender, server.config.nickname, server.case_mapping)) {
        auto buffer = this->FindBuffer(server, message.target);
        if (buffer != nullptr) {
            auto pending_index = this->session_.PendingEchoIndex(*buffer, message);
            if (pending_index.has_value()) {
                auto pending = buffer->messages.begin() + *pending_index;
                this->session_.UnindexMessage(server, *pending);
                server.stored_message_bytes -= this->session_.MessageStorageBytes(*pending);
                *pending = std::move(message);
                this->session_.IndexMessage(server, *pending);
                server.stored_message_bytes += this->session_.MessageStorageBytes(*pending);
                this->StoreLocalHistory(server, *pending);
                this->EnforceMessageLimit(server);
                auto selected = this->SelectedItem();
                if (selected != nullptr && selected->server == &server &&
                        IrcEquals(selected->target, pending->target, server.case_mapping)) {
                    this->DisplaySelection();
                }
                return;
            }
        }
    }

    // Record catch-up boundaries before filtering historical messages.
    if (message.historical) {
        auto batch = server.history_batches.find(message.batch);
        if (batch != server.history_batches.end()) {
            auto reference = this->HistoryReference(server, &message);
            if (batch->second.catchup_reference.rfind("msgid=", 0) == 0) {
                if (message.message_id == batch->second.catchup_reference.substr(6)) {
                    batch->second.overlaps_catchup = true;
                }
            } else if (batch->second.catchup_reference.rfind("timestamp=", 0) == 0) {
                if (message.timestamp == batch->second.catchup_reference.substr(10)) {
                    batch->second.overlaps_catchup = true;
                }
            }
            if (batch->second.oldest_reference.empty()) {
                batch->second.oldest_reference = reference;
                batch->second.oldest_timestamp = message.timestamp;
            }
            if (!this->ShouldIgnore(server, message)) {
                auto bytes = this->session_.MessageStorageBytes(message);
                if (batch->second.messages.size() >= 30000 ||
                        batch->second.bytes + bytes > 100 * 1024 * 1024) {
                    server.history_batches.erase(batch);
                    this->Disconnect(server, "Server exceeded the history batch safety limit.");
                    return;
                }
                batch->second.bytes += bytes;
                batch->second.messages.push_back(std::move(message));
            }
            return;
        }
    }

    // Drop ignored live messages before normal storage and notification handling.
    if (this->ShouldIgnore(server, message)) {
        return;
    }

    // Suppress live/history overlap across every server buffer.
    if (this->HasMessage(server, message)) {
        return;
    }
    auto target = message.target;
    Buffer *buffer = nullptr;
    auto selected = this->SelectedItem();
    bool selected_target = selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, target, server.case_mapping);
    bool follow_new_message = false;

    // Store server messages directly and conversation messages in a buffer.
    if (target.empty()) {
        server.messages.push_back(std::move(message));
        this->session_.IndexMessage(server, server.messages.back());
        server.stored_message_bytes += this->session_.MessageStorageBytes(server.messages.back());
        ++server.stored_message_count;
    } else {
        buffer = &this->EnsureBuffer(
                server,
                target,
                this->IsChannel(server, target) ? BufferKind::Channel : BufferKind::Query);
        follow_new_message = selected_target &&
                (!buffer->view_initialized ||
                        (buffer->view_end == buffer->messages.size() && buffer->view_follow_bottom));
        buffer->messages.push_back(std::move(message));
        this->session_.IndexMessage(server, buffer->messages.back());
        server.stored_message_bytes += this->session_.MessageStorageBytes(buffer->messages.back());
        ++server.stored_message_count;
        this->StoreLocalHistory(server, buffer->messages.back());
        this->MaybeShowNotification(server, target, *buffer, buffer->messages.back());
    }

    // Keep selected server transcripts on the simple append-only path.
    if (target.empty() && selected_target && !this->ShouldHideMessage(server, server.messages.back())) {
        if (server.messages.size() > 2000) {
            this->RenderMessages(server, server.messages);
        } else {
            auto &latest = server.messages.back();
            auto parent = std::find_if(
                    server.messages.begin(), server.messages.end(), [&](const auto &candidate) {
                        return !latest.reply_to.empty() && candidate.message_id == latest.reply_to;
                    });
            this->AppendRenderedMessage(
                    latest,
                    parent == server.messages.end() ? nullptr : &*parent);
        }
        this->EnforceMessageLimit(server);
        return;
    }

    // Follow live traffic only while the selected conversation is already at its newest edge.
    if (buffer == nullptr || !follow_new_message) {
        if (buffer != nullptr) {
            this->RecalculateUnread(server, target, *buffer);
        }
        this->EnforceMessageLimit(server);
        return;
    }
    if (!buffer->view_initialized) {
        this->DisplaySelection();
        this->RecalculateUnread(server, target, *buffer);
        this->EnforceMessageLimit(server);
        return;
    }
    ++buffer->view_end;
    buffer->view_scroll = -1;
    buffer->view_follow_bottom = true;
    if (buffer->view_end - buffer->view_start > 2000) {
        buffer->view_end = buffer->messages.size();
        buffer->view_start = buffer->view_end > 1600 ? buffer->view_end - 1600 : 0;
        this->DisplaySelection();
    } else if (!this->ShouldHideMessage(server, buffer->messages.back())) {
        auto &latest = buffer->messages.back();
        auto parent = std::find_if(
                buffer->messages.begin(), buffer->messages.end(), [&](const auto &candidate) {
                    return !latest.reply_to.empty() && candidate.message_id == latest.reply_to;
                });
        this->AppendRenderedMessage(
                latest,
                parent == buffer->messages.end() ? nullptr : &*parent);
    }
    this->RecalculateUnread(server, target, *buffer);
    this->EnforceMessageLimit(server);
}

void IrcClientFrame::Append(Server &server, const std::string &target, const wxString &text) {
    BufferMessage message;
    message.timestamp = CurrentTimestamp();
    message.target = target;
    message.text = text.ToStdString(wxMBConvUTF8());
    this->Append(server, std::move(message));
}

void IrcClientFrame::SetChannelsOffline(Server &server) {
    for (auto &entry : server.buffers) {
        if (entry.second.kind != BufferKind::Channel) {
            continue;
        }
        entry.second.channel_state = ChannelState::Offline;
        entry.second.people.clear();
        entry.second.history_loading = false;
        entry.second.history_request_prepend = false;
        entry.second.history_request_initial = false;
        entry.second.history_request_catchup = false;
        entry.second.history_request_newer = false;
        entry.second.history_request_unread = false;
        entry.second.history_catchup_reference.clear();
        this->UpdateBufferLabel(server, entry.first, entry.second);
    }
    this->DisplaySelection();
}

bool IrcClientFrame::ContainsHighlight(const Server &server, const std::string &text) const {
    // Match the nickname only at IRC nickname boundaries.
    auto folded_text = IrcCasefold(text, server.case_mapping);
    auto folded_nick = IrcCasefold(server.config.nickname, server.case_mapping);
    size_t position = 0;
    while ((position = folded_text.find(folded_nick, position)) != std::string::npos) {
        auto is_nick_character = [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) ||
                    std::string("-[]\\`^{}_|~").find(c) != std::string::npos;
        };
        bool start = position == 0 || !is_nick_character(folded_text[position - 1]);
        bool end = position + folded_nick.size() == folded_text.size() ||
                !is_nick_character(folded_text[position + folded_nick.size()]);
        if (start && end) {
            return true;
        }
        position += folded_nick.size();
    }
    return false;
}

void IrcClientFrame::CloseNotification(Server &server, const std::string &target) {
    if (this->notification_ == nullptr || this->notification_server_ != &server ||
            !IrcEquals(this->notification_target_, target, server.case_mapping)) {
        return;
    }
    this->notification_->Close();
    this->notification_.reset();
    this->notification_server_ = nullptr;
    this->notification_target_.clear();
}

void IrcClientFrame::OnNotificationClick(wxCommandEvent &event) {
    if (this->notification_server_ == nullptr) {
        return;
    }
    // Defer UI changes until the native notification callback returns.
    auto server_id = this->notification_server_->id;
    auto target = this->notification_target_;
    this->CallAfter([this, server_id, target]() {
        // Resolve the notification destination through its stable server identity.
        auto found = std::find_if(this->servers_.begin(), this->servers_.end(), [&](const auto &candidate) {
            return candidate->id == server_id;
        });
        if (found == this->servers_.end()) {
            return;
        }

        auto buffer = this->FindBuffer(**found, target);
        if (buffer != nullptr) {
            this->Show();
            this->Raise();
            this->buffer_filter_->SetValue("");
            this->tree_->SelectItem(this->BufferTreeItem(**found, target));
            this->input_->SetFocus();
        }
    });
}

void IrcClientFrame::MaybeShowNotification(
            Server &server,
            const std::string &target,
            const Buffer &buffer,
            const BufferMessage &message) {
    // Reject hidden, historical, focused, or self-authored messages.
    bool relevant_type = message.type == MessageType::Chat || message.type == MessageType::Notice ||
            message.type == MessageType::Action;
    if (this->ShouldHideMessage(server, message) ||
            !this->config_->ReadBool("/notifications", true) || message.historical || !relevant_type ||
            this->IsActive() || IrcEquals(message.sender, server.config.nickname, server.case_mapping)) {
        return;
    }

    // Apply direct-message, highlight, and optional channel-message policy.
    bool direct_message = buffer.kind == BufferKind::Query;
    bool highlight = !direct_message && this->ContainsHighlight(server, message.text);
    if (!direct_message && !highlight &&
            !this->config_->ReadBool("/notify_channel_messages", false)) {
        return;
    }

    // Replace the current native notification with the new message.
    if (this->notification_ != nullptr) {
        this->notification_->Close();
        this->notification_.reset();
    }
    wxString title;
    if (direct_message) {
        title = "Direct message from " + wxString::FromUTF8(message.sender);
    } else if (highlight) {
        title = "Mention by " + wxString::FromUTF8(message.sender) + " in " +
                wxString::FromUTF8(target);
    } else {
        title = wxString::FromUTF8(message.sender) + " in " + wxString::FromUTF8(target);
    }
    auto body = this->config_->ReadBool("/hide_notification_text", false) ?
            wxString("New message") : wxString::FromUTF8(StripIrcFormatting(message.text));

    // Bind open and dismissal events while retaining the destination.
    this->notification_ = std::make_unique<wxNotificationMessage>(title, body, this);
    this->notification_server_ = &server;
    this->notification_target_ = target;
    this->notification_->Bind(
            wxEVT_NOTIFICATION_MESSAGE_CLICK, &IrcClientFrame::OnNotificationClick, this);
    this->notification_->Bind(
            wxEVT_NOTIFICATION_MESSAGE_ACTION, &IrcClientFrame::OnNotificationClick, this);
    this->notification_->AddAction(wxID_OPEN, "Open");
    auto *notification = this->notification_.get();
    this->notification_->Bind(wxEVT_NOTIFICATION_MESSAGE_DISMISSED, [this, notification](wxCommandEvent &event) {
        this->CallAfter([this, notification]() {
            if (this->notification_.get() == notification) {
                this->notification_.reset();
                this->notification_server_ = nullptr;
                this->notification_target_.clear();
            }
        });
    });
    if (!this->notification_->Show()) {
        this->notification_.reset();
        this->notification_server_ = nullptr;
        this->notification_target_.clear();
    }
}

bool IrcClientFrame::IsBufferAtBottom(const Buffer &buffer) const {
    return buffer.view_initialized && buffer.view_follow_bottom &&
            buffer.view_end == buffer.messages.size();
}

void IrcClientFrame::MarkBufferRead(Server &server, const std::string &target, Buffer &buffer) {
    // Advance the durable marker to the latest chat-like message.
    auto latest = this->HistoryBoundary(buffer, false);
    if (latest != nullptr) {
        buffer.last_read_message_id = latest->message_id;
        buffer.last_read_timestamp = latest->timestamp;
    }
    buffer.unread_count = 0;
    buffer.unread_kind = UnreadKind::None;
    buffer.first_unread.reset();
    this->UpdateBufferLabel(server, target, buffer);
    this->CloseNotification(server, target);

    // Synchronize only timestamps the server attached to messages it actually delivered.
    if (!target.empty() && server.enabled_capabilities.count("draft/read-marker") != 0) {
        auto timestamp = this->session_.LatestReadMarkerTimestamp(buffer);
        if (!timestamp.empty() && timestamp > buffer.last_sent_read_timestamp &&
                this->Send(server, "MARKREAD " + target + " timestamp=" + timestamp)) {
            buffer.last_sent_read_timestamp = timestamp;
        }
    }
}

void IrcClientFrame::RecalculateUnread(Server &server, const std::string &target, Buffer &buffer) {
    // Resolve the durable message ID to its current vector position.
    std::optional<size_t> read_index;
    if (!buffer.last_read_message_id.empty()) {
        for (size_t i = 0; i < buffer.messages.size(); ++i) {
            if (buffer.messages[i].message_id == buffer.last_read_message_id) {
                read_index = i;
                break;
            }
        }
    }

    // Count visible messages newer than the durable read marker.
    buffer.unread_count = 0;
    buffer.unread_kind = UnreadKind::None;
    buffer.first_unread.reset();
    for (size_t i = 0; i < buffer.messages.size(); ++i) {
        auto &message = buffer.messages[i];
        bool already_read = read_index.has_value() ? i <= *read_index :
                (!buffer.last_read_timestamp.empty() && message.timestamp <= buffer.last_read_timestamp);
        bool relevant_type = message.type == MessageType::Chat || message.type == MessageType::Notice ||
                message.type == MessageType::Action;
        if (already_read || (message.historical && !message.unread_replay) || !relevant_type ||
                this->ShouldHideMessage(server, message) ||
                IrcEquals(message.sender, server.config.nickname, server.case_mapping)) {
            continue;
        }

        if (!buffer.first_unread.has_value()) {
            buffer.first_unread = i;
        }
        ++buffer.unread_count;
        UnreadKind kind = UnreadKind::Activity;
        if (buffer.kind == BufferKind::Query) {
            kind = UnreadKind::DirectMessage;
        } else if (this->ContainsHighlight(server, message.text)) {
            kind = UnreadKind::Highlight;
        }
        if (static_cast<int>(kind) > static_cast<int>(buffer.unread_kind)) {
            buffer.unread_kind = kind;
        }
    }

    // Consume unread state only when the active buffer is showing its newest edge.
    auto selected = this->SelectedItem();
    if (this->IsActive() && selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, target, server.case_mapping) &&
            this->IsBufferAtBottom(buffer)) {
        this->MarkBufferRead(server, target, buffer);
    } else {
        if (this->IsActive() && selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, target, server.case_mapping) &&
                !buffer.read_marker.has_value()) {
            buffer.read_marker = buffer.first_unread;
        }
        this->UpdateBufferLabel(server, target, buffer);
    }
}

void IrcClientFrame::OnTreeSelection(wxTreeEvent &event) {
    // Save the previous buffer's native scroll offset before changing transcripts.
    auto old_item = event.GetOldItem();
    if (old_item.IsOk()) {
        auto old_data = static_cast<BufferTreeData *>(this->tree_->GetItemData(old_item));
        if (old_data != nullptr && !old_data->target.empty()) {
            auto old_buffer = this->FindBuffer(*old_data->server, old_data->target);
            if (old_buffer != nullptr) {
                old_buffer->view_scroll = this->chat_output_->GetScrollPos(wxVERTICAL);
                old_buffer->view_follow_bottom = old_buffer->view_end == old_buffer->messages.size() &&
                        old_buffer->view_scroll + this->chat_output_->GetScrollThumb(wxVERTICAL) >=
                                this->chat_output_->GetScrollRange(wxVERTICAL) - 1;
                old_buffer->read_marker.reset();
            }
        }
    }

    // Open unread conversations at the newest edge while retaining their divider.
    auto selected = this->SelectedItem();
    if (selected != nullptr && !selected->target.empty()) {
        auto buffer = this->FindBuffer(*selected->server, selected->target);
        if (buffer != nullptr) {
            buffer->read_marker = buffer->first_unread;
            if (buffer->read_marker.has_value() && buffer->view_initialized) {
                buffer->view_end = buffer->messages.size();
                buffer->view_start = buffer->view_end > 2000 ? buffer->view_end - 2000 : 0;
                buffer->view_anchor.reset();
                buffer->view_anchor_at_bottom = false;
                buffer->view_follow_bottom = true;
                buffer->view_scroll = -1;
            }
        }
    }
    this->DisplaySelection();

    // Mark a newly selected buffer read only when it opens at the newest edge.
    if (selected != nullptr && !selected->target.empty()) {
        auto buffer = this->FindBuffer(*selected->server, selected->target);
        if (buffer != nullptr && this->IsBufferAtBottom(*buffer)) {
            this->MarkBufferRead(*selected->server, selected->target, *buffer);
        }
    }
}

void IrcClientFrame::OnTreeKeyDown(wxKeyEvent &event) {
    // Connect a selected offline server with the tree's natural activation key.
    if (event.GetKeyCode() == WXK_RETURN || event.GetKeyCode() == WXK_NUMPAD_ENTER) {
        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->target.empty() &&
                selected->server->state == ConnectionState::Disconnected) {
            this->Connect(*selected->server);
            return;
        }
    }
    event.Skip();
}

void IrcClientFrame::OnActivate(wxActivateEvent &event) {
    if (event.GetActive()) {
        auto selected = this->SelectedItem();
        if (selected != nullptr && !selected->target.empty()) {
            auto buffer = this->FindBuffer(*selected->server, selected->target);
            if (buffer != nullptr && this->IsBufferAtBottom(*buffer)) {
                buffer->read_marker = buffer->first_unread;
                this->MarkBufferRead(*selected->server, selected->target, *buffer);
            }
        }
    }
    event.Skip();
}

void IrcClientFrame::MaybeMoveBufferWindow(int direction) {
    // Resolve the active conversation and remember its native scroll offset.
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->target.empty()) {
        return;
    }
    auto buffer = this->FindBuffer(*selected->server, selected->target);
    if (buffer == nullptr || !buffer->view_initialized) {
        return;
    }

    // A newer scroll position supersedes any deferred restoration from rendering.
    ++buffer->view_generation;
    auto scroll = this->chat_output_->GetScrollPos(wxVERTICAL);
    buffer->view_scroll = scroll;
    bool at_bottom = scroll + this->chat_output_->GetScrollThumb(wxVERTICAL) >=
            this->chat_output_->GetScrollRange(wxVERTICAL) - 1;
    buffer->view_follow_bottom = buffer->view_end == buffer->messages.size() && at_bottom;
    this->chat_output_->SetBottomFollowing(buffer->view_follow_bottom);

    // Treat a directionless scrollbar release at either edge as pagination intent.
    if (direction == 0 && scroll == 0) {
        direction = -1;
    } else if (direction == 0 && at_bottom) {
        direction = 1;
    }

    // Replace the older half of the widget while retaining its first visible message.
    if (direction < 0 && scroll == 0 && buffer->view_start > 0) {
        auto anchor = buffer->view_start;
        while (anchor < buffer->view_end && this->ShouldHideMessage(*selected->server, buffer->messages[anchor])) {
            ++anchor;
        }
        buffer->view_start = buffer->view_start > 1000 ? buffer->view_start - 1000 : 0;
        buffer->view_end = std::min(buffer->view_start + 2000, buffer->messages.size());
        if (anchor < buffer->view_end) {
            buffer->view_anchor = anchor;
        }
        buffer->view_anchor_at_bottom = false;
        buffer->view_follow_bottom = false;
        this->DisplaySelection();
        return;
    }

    // Fetch another asynchronous page only after exhausting older in-memory messages.
    if (direction < 0 && scroll == 0) {
        if (selected->server->state == ConnectionState::Connected) {
            this->RequestOlderHistory(*selected->server, selected->target);
        }
        return;
    }

    // Replace the newer half when the scrollbar reaches the bottom edge.
    if (direction > 0 && at_bottom && buffer->view_end < buffer->messages.size()) {
        auto anchor = buffer->view_end;
        while (anchor > buffer->view_start &&
                this->ShouldHideMessage(*selected->server, buffer->messages[anchor - 1])) {
            --anchor;
        }
        buffer->view_end = std::min(buffer->view_end + 1000, buffer->messages.size());
        buffer->view_start = buffer->view_end > 2000 ? buffer->view_end - 2000 : 0;
        if (anchor > buffer->view_start) {
            buffer->view_anchor = anchor - 1;
        }
        buffer->view_anchor_at_bottom = true;
        buffer->view_follow_bottom = false;
        this->DisplaySelection();
        return;
    }

    // Reaching the newest rendered edge consumes unread state for the active buffer.
    if (this->IsActive() && at_bottom && buffer->view_end == buffer->messages.size() &&
            buffer->unread_count > 0) {
        buffer->view_follow_bottom = true;
        this->MarkBufferRead(*selected->server, selected->target, *buffer);
    }
}

void IrcClientFrame::OnChatMouseWheel(wxMouseEvent &event) {
    int direction = event.GetWheelRotation() > 0 ? -1 : 1;
    event.Skip();
    this->CallAfter([this, direction]() {
        this->MaybeMoveBufferWindow(direction);
    });
}

void IrcClientFrame::OnChatScroll(wxScrollWinEvent &event) {
    int direction = 0;
    if (event.GetEventType() == wxEVT_SCROLLWIN_TOP ||
            event.GetEventType() == wxEVT_SCROLLWIN_LINEUP ||
            event.GetEventType() == wxEVT_SCROLLWIN_PAGEUP) {
        direction = -1;
    } else if (event.GetEventType() == wxEVT_SCROLLWIN_BOTTOM ||
            event.GetEventType() == wxEVT_SCROLLWIN_LINEDOWN ||
            event.GetEventType() == wxEVT_SCROLLWIN_PAGEDOWN) {
        direction = 1;
    }
    event.Skip();
    this->CallAfter([this, direction]() {
        this->MaybeMoveBufferWindow(direction);
    });
}

void IrcClientFrame::OnChatSize(wxSizeEvent &event) {
    // Keep native layout changes pinned only when the transcript was already at bottom.
    auto selected = this->SelectedItem();
    auto buffer = selected != nullptr && !selected->target.empty() ?
            this->FindBuffer(*selected->server, selected->target) : nullptr;
    bool follow_bottom = buffer != nullptr && this->IsBufferAtBottom(*buffer);
    this->chat_output_->SetBottomFollowing(follow_bottom);
    event.Skip();

#if !defined(__WXGTK__)
    if (!follow_bottom) {
        return;
    }
    auto generation = buffer->view_generation;
    auto *server = selected->server;
    auto target = selected->target;

    // Pin the newest line after wxWidgets has completed the resize layout.
    this->CallAfter([this, server, target, generation]() {
        auto selected = this->SelectedItem();
        if (selected == nullptr || selected->server != server ||
                !IrcEquals(selected->target, target, server->case_mapping)) {
            return;
        }
        auto buffer = this->FindBuffer(*server, target);
        if (buffer == nullptr || buffer->view_generation != generation ||
                !this->IsBufferAtBottom(*buffer)) {
            return;
        }
        this->chat_output_->SetInsertionPointEnd();
        buffer->view_scroll = this->chat_output_->GetScrollPos(wxVERTICAL);
    });
#endif
}

void IrcClientFrame::OnChatCharacter(wxKeyEvent &event) {
    // Forward only ordinary text, preserving transcript navigation and shortcuts.
    auto character = event.GetUnicodeKey();
    if (!event.ControlDown() && !event.CmdDown() && !event.AltDown() &&
            character >= 0x20 && character != WXK_NONE) {
        bool uppercase = event.ShiftDown() != wxGetKeyState(WXK_CAPITAL);
        if (character >= 'A' && character <= 'Z' && !uppercase) {
            character += 'a' - 'A';
        }
        this->input_->SetFocus();
        this->input_->WriteText(wxString(static_cast<wxUniChar>(character)));
        return;
    }
    event.Skip();
}

void IrcClientFrame::OnChatContextMenu(wxContextMenuEvent &event) {
    // Resolve the clicked character to a rendered message with a server-provided ID.
    long position = this->chat_output_->GetInsertionPoint();
    if (event.GetPosition() != wxDefaultPosition) {
        auto point = this->chat_output_->ScreenToClient(event.GetPosition());
        this->chat_output_->HitTest(point, &position);
    }
    auto range = std::find_if(
            this->rendered_message_ranges_.begin(),
            this->rendered_message_ranges_.end(),
            [&](const auto &candidate) {
                return position >= candidate.start && position < candidate.end;
            });
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->target.empty() ||
            range == this->rendered_message_ranges_.end()) {
        event.Skip();
        return;
    }

    // Fill the ordinary composer so the user can complete or cancel the action normally.
    auto message_id = range->message_id;
    wxMenu menu;
    auto reply = menu.Append(wxID_ANY, "&Reply");
    auto react = menu.Append(wxID_ANY, "R&eact");
    menu.AppendSeparator();
    auto copy = menu.Append(wxID_COPY, "&Copy");
    auto select_all = menu.Append(wxID_SELECTALL, "Select &All");
    copy->Enable(this->chat_output_->CanCopy());
    menu.Bind(wxEVT_MENU, [this, message_id](wxCommandEvent &) {
        this->input_->ChangeValue("/reply " + wxString::FromUTF8(message_id) + " ");
        this->input_->SetInsertionPointEnd();
        this->input_->SetFocus();
    }, reply->GetId());
    menu.Bind(wxEVT_MENU, [this, message_id](wxCommandEvent &) {
        this->input_->ChangeValue("/react " + wxString::FromUTF8(message_id) + " ");
        this->input_->SetInsertionPointEnd();
        this->input_->SetFocus();
    }, react->GetId());
    menu.Bind(wxEVT_MENU, [this](wxCommandEvent &) {
        this->chat_output_->Copy();
    }, copy->GetId());
    menu.Bind(wxEVT_MENU, [this](wxCommandEvent &) {
        this->chat_output_->SelectAll();
    }, select_all->GetId());
    this->PopupMenu(&menu);
}

void IrcClientFrame::OnTextUrl(wxTextUrlEvent &event) {
    if (event.GetMouseEvent().LeftUp()) {
        wxLaunchDefaultBrowser(this->chat_output_->GetRange(event.GetURLStart(), event.GetURLEnd()));
    }
}
