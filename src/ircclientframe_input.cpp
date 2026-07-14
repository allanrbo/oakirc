#include "ircclientframe_internal.h"

void IrcClientFrame::Join(Server &server, const std::string &channel) {
    if (server.state != ConnectionState::Connected) {
        this->Append(server, "", "Connect before joining a channel.");
        return;
    }
    if (!this->IsChannel(server, channel)) {
        this->Append(server, "", "Usage: /join #channel");
        return;
    }

    auto found = std::find_if(server.config.channels.begin(), server.config.channels.end(), [&](const auto &saved) {
        return IrcEquals(saved, channel, server.case_mapping);
    });
    if (server.saved && found == server.config.channels.end()) {
        server.config.channels.push_back(channel);
    }
    auto &buffer = this->EnsureBuffer(server, channel, BufferKind::Channel);
    buffer.desired_joined = true;
    if (server.saved) {
        this->SaveServers();
    }
    this->buffer_filter_->SetValue("");
    this->SetChannelState(server, channel, ChannelState::Joining);
    this->SendLabeled(server, "JOIN " + channel);
}

void IrcClientFrame::Query(Server &server, const std::string &nick) {
    if (server.state != ConnectionState::Connected) {
        this->Append(server, "", "Connect before opening a direct message.");
        return;
    }
    if (nick.empty() || nick.find(' ') != std::string::npos || this->IsChannel(server, nick)) {
        this->Append(server, "", "Usage: /query nickname");
        return;
    }

    auto found = std::find_if(server.config.queries.begin(), server.config.queries.end(), [&](const auto &query) {
        return IrcEquals(query, nick, server.case_mapping);
    });
    bool new_query = found == server.config.queries.end();
    if (server.saved && new_query) {
        server.config.queries.push_back(nick);
        this->SaveServers();
    }
    auto &buffer = this->EnsureBuffer(server, nick, BufferKind::Query);
    this->buffer_filter_->SetValue("");
    this->tree_->SelectItem(buffer.tree_item);
    if (new_query && this->CanRequestHistory(server)) {
        this->RequestLatestHistory(server, nick);
    }
}

bool IrcClientFrame::HandleCommand(const std::string &input) {
    auto space = input.find(' ');
    auto command = Lowercase(input.substr(1, space == std::string::npos ? space : space - 1));
    auto argument = space == std::string::npos ? "" : input.substr(space + 1);

    if (command == "connect") {
        if (argument.empty()) {
            this->chat_output_->AppendText("Usage: /connect host[:port]\n");
            return true;
        }

        ServerConfig config;
        config.name = argument;
        config.host = argument;
        config.nickname = wxGetUserId().ToStdString(wxMBConvUTF8());
        auto colon = argument.rfind(':');
        if (colon != std::string::npos && argument.find(':') == colon) {
            long port;
            if (!wxString::FromUTF8(argument.substr(colon + 1)).ToLong(&port) || port < 1 || port > 65535) {
                this->chat_output_->AppendText("Usage: /connect host[:port]\n");
                return true;
            }
            config.host = argument.substr(0, colon);
            config.port = port;
        }
        auto server = this->AddServer(config, false);
        this->tree_->SelectItem(server->tree_item);
        this->Connect(*server);
        return true;
    }
    if (command == "help") {
        this->ShowCommands();
        return true;
    }

    auto server = this->SelectedServer();
    if (server == nullptr) {
        this->chat_output_->AppendText("Select a server first.\n");
        return true;
    }

    // Commands which omit a target operate on the selected channel.
    auto selected = this->SelectedItem();
    std::string selected_channel;
    if (selected != nullptr && this->IsChannel(*server, selected->target)) {
        selected_channel = selected->target;
    }
    if (command == "join") {
        this->Join(*server, argument);
    } else if (command == "query") {
        this->Query(*server, argument);
    } else if (command == "me") {
        if (selected == nullptr || selected->target.empty()) {
            this->Append(*server, "", "Select a channel or conversation before using /me.");
        } else if (argument.empty()) {
            this->Append(*server, selected->target, "Usage: /me action");
        } else if (server->state != ConnectionState::Connected) {
            this->Append(*server, selected->target, "Not connected.");
        } else {
            return this->SendComposedMessage(*server, selected->target, argument, true);
        }
    } else if (command == "part") {
        auto part_space = argument.find(' ');
        auto first = argument.substr(0, part_space);
        auto channel = this->IsChannel(*server, first) ? first : selected_channel;
        auto reason = channel == first
                ? (part_space == std::string::npos ? "" : argument.substr(part_space + 1))
                : argument;
        if (channel.empty()) {
            this->Append(*server, "", "Usage: /part [#channel] [reason]");
        } else {
            auto buffer = this->FindBuffer(*server, channel);
            if (buffer != nullptr) {
                buffer->desired_joined = false;
                if (server->saved) {
                    this->SaveServers();
                }
            }
            this->SendLabeled(*server, "PART " + channel + (reason.empty() ? "" : " :" + reason));
        }
    } else if (command == "nick") {
        if (argument.empty() || argument.find(' ') != std::string::npos) {
            this->Append(*server, "", "Usage: /nick nickname");
        } else {
            this->SendLabeled(*server, "NICK " + argument);
        }
    } else if (command == "msg") {
        auto target_end = argument.find(' ');
        auto target = argument.substr(0, target_end);
        auto text = target_end == std::string::npos ? "" : argument.substr(target_end + 1);
        if (target.empty() || text.empty()) {
            this->Append(*server, "", "Usage: /msg target message");
        } else if (server->state != ConnectionState::Connected) {
            this->Append(*server, target, "Not connected.");
        } else {
            if (!this->IsChannel(*server, target)) {
                this->Query(*server, target);
            } else {
                this->EnsureBuffer(*server, target, BufferKind::Channel);
            }
            return this->SendComposedMessage(*server, target, text, false);
        }
    } else if (command == "reply") {
        auto id_end = argument.find(' ');
        auto message_id = argument.substr(0, id_end);
        auto text = id_end == std::string::npos ? "" : argument.substr(id_end + 1);
        if (selected == nullptr || selected->target.empty() || message_id.empty() || text.empty()) {
            this->Append(*server, "", "Usage: /reply message-id message");
        } else {
            this->Send(*server, "@+reply=" + message_id + " PRIVMSG " + selected->target + " :" + text);
        }
    } else if (command == "react") {
        auto id_end = argument.find(' ');
        auto message_id = argument.substr(0, id_end);
        auto reaction = id_end == std::string::npos ? "" : argument.substr(id_end + 1);
        if (selected == nullptr || selected->target.empty() || message_id.empty() || reaction.empty()) {
            this->Append(*server, "", "Usage: /react message-id reaction");
        } else {
            std::string escaped;
            for (char c : reaction) {
                if (c == '\\') {
                    escaped += "\\\\";
                } else if (c == ';') {
                    escaped += "\\:";
                } else if (c == ' ') {
                    escaped += "\\s";
                } else {
                    escaped += c;
                }
            }
            this->Send(*server, "@+draft/react=" + escaped + ";+reply=" + message_id +
                    " TAGMSG " + selected->target);
        }
    } else if (command == "redact") {
        auto id_end = argument.find(' ');
        auto message_id = argument.substr(0, id_end);
        auto reason = id_end == std::string::npos ? "" : argument.substr(id_end + 1);
        if (selected == nullptr || selected->target.empty() || message_id.empty()) {
            this->Append(*server, "", "Usage: /redact message-id [reason]");
        } else {
            this->SendLabeled(*server, "REDACT " + selected->target + " " + message_id +
                    (reason.empty() ? "" : " :" + reason));
        }
    } else if (command == "rename") {
        auto name_end = argument.find(' ');
        auto new_name = argument.substr(0, name_end);
        auto reason = name_end == std::string::npos ? "" : argument.substr(name_end + 1);
        if (selected_channel.empty() || !this->IsChannel(*server, new_name)) {
            this->Append(*server, "", "Usage: /rename #new-channel [reason]");
        } else {
            this->SendLabeled(*server, "RENAME " + selected_channel + " " + new_name +
                    (reason.empty() ? "" : " :" + reason));
        }
    } else if (command == "monitor" || command == "unmonitor") {
        if (argument.empty() || argument.find(' ') != std::string::npos) {
            this->Append(*server, "", "Usage: /" + command + " nickname");
        } else {
            this->SendLabeled(*server, "MONITOR " + std::string(command == "monitor" ? "+ " : "- ") +
                    argument);
        }
    } else if (command == "notice") {
        auto target_end = argument.find(' ');
        auto target = argument.substr(0, target_end);
        auto text = target_end == std::string::npos ? "" : argument.substr(target_end + 1);
        if (target.empty() || text.empty()) {
            this->Append(*server, "", "Usage: /notice target message");
        } else {
            this->SendLabeled(*server, "NOTICE " + target + " :" + text);
            if (server->enabled_capabilities.count("echo-message") == 0) {
                BufferMessage message;
                message.timestamp = CurrentTimestamp();
                message.sender = server->config.nickname;
                message.target = target;
                message.type = MessageType::Notice;
                message.text = text;
                this->Append(*server, std::move(message));
            }
        }
    } else if (command == "topic") {
        auto topic_space = argument.find(' ');
        auto first = argument.substr(0, topic_space);
        auto channel = this->IsChannel(*server, first) ? first : selected_channel;
        auto topic = channel == first
                ? (topic_space == std::string::npos ? "" : argument.substr(topic_space + 1))
                : argument;
        if (channel.empty()) {
            this->Append(*server, "", "Usage: /topic [#channel] [topic]");
        } else {
            this->SendLabeled(*server, "TOPIC " + channel + (topic.empty() ? "" : " :" + topic));
        }
    } else if (command == "kick") {
        auto nick_end = argument.find(' ');
        auto nick = argument.substr(0, nick_end);
        auto reason = nick_end == std::string::npos ? "" : argument.substr(nick_end + 1);
        if (selected_channel.empty() || nick.empty()) {
            this->Append(*server, "", "Usage: /kick nickname [reason]");
        } else {
            this->SendLabeled(
                    *server,
                    "KICK " + selected_channel + " " + nick +
                            (reason.empty() ? "" : " :" + reason));
        }
    } else if (command == "mode") {
        auto target_end = argument.find(' ');
        auto first = argument.substr(0, target_end);
        auto target = !first.empty() && first[0] != '+' && first[0] != '-' ? first : selected_channel;
        auto modes = target == first
                ? (target_end == std::string::npos ? "" : argument.substr(target_end + 1))
                : argument;
        if (target.empty()) {
            this->Append(*server, "", "Usage: /mode [target] [modes]");
        } else {
            this->SendLabeled(*server, "MODE " + target + (modes.empty() ? "" : " " + modes));
        }
    } else if (command == "whois") {
        if (argument.empty() || argument.find(' ') != std::string::npos) {
            this->Append(*server, "", "Usage: /whois nickname");
        } else {
            this->SendLabeled(*server, "WHOIS " + argument);
        }
    } else if (command == "away") {
        this->SendLabeled(*server, argument.empty() ? "AWAY" : "AWAY :" + argument);
    } else if (command == "quit") {
        if (server->state == ConnectionState::Connected) {
            this->SendLabeled(*server, argument.empty() ? "QUIT" : "QUIT :" + argument);
        }
        this->Disconnect(*server, "Disconnected.");
    } else if (command == "raw" || command == "quote") {
        if (argument.empty()) {
            this->Append(*server, "", "Usage: /" + command + " IRC command");
        } else {
            this->Send(*server, argument);
        }
    } else if (command == "disconnect") {
        this->Disconnect(*server, "Disconnected.");
    } else {
        this->Append(*server, "", "Unknown command: /" + wxString::FromUTF8(command));
    }
    return true;
}

InputHistory &IrcClientFrame::SelectedInputHistory() {
    auto selected = this->SelectedItem();
    if (selected == nullptr) {
        return this->input_history_;
    }
    if (selected->target.empty()) {
        return selected->server->input_history;
    }
    auto buffer = this->FindBuffer(*selected->server, selected->target);
    return buffer == nullptr ? this->input_history_ : buffer->input_history;
}

void IrcClientFrame::RecordInput(InputHistory &history, const std::string &text) {
    if (history.entries.empty() || history.entries.back() != text) {
        history.entries.push_back(text);
    }
    history.position = history.entries.size();
    history.draft.clear();
}

void IrcClientFrame::NavigateInputHistory(bool older) {
    auto &history = this->SelectedInputHistory();
    if (history.entries.empty()) {
        return;
    }
    if (older) {
        if (history.position == history.entries.size()) {
            history.draft = this->input_->GetValue().ToStdString(wxMBConvUTF8());
        }
        if (history.position > 0) {
            --history.position;
        }
    } else if (history.position < history.entries.size()) {
        ++history.position;
    }

    if (history.position == history.entries.size()) {
        this->input_->ChangeValue(wxString::FromUTF8(history.draft));
    } else {
        this->input_->ChangeValue(wxString::FromUTF8(history.entries[history.position]));
    }
    this->input_->SetInsertionPointEnd();
}

bool IrcClientFrame::CompleteInput() {
    auto value = this->input_->GetValue();
    if (!this->completion_candidates_.empty() && this->completion_start_ >= 0 &&
            value.Mid(this->completion_start_, this->completion_end_ - this->completion_start_) ==
                    wxString::FromUTF8(this->completion_candidates_[this->completion_index_])) {
        this->completion_index_ = (this->completion_index_ + 1) % this->completion_candidates_.size();
    } else {
        this->completion_candidates_.clear();
        this->completion_index_ = 0;
        this->completion_end_ = this->input_->GetInsertionPoint();
        this->completion_start_ = this->completion_end_;
        while (this->completion_start_ > 0 &&
                !wxIsspace(value[this->completion_start_ - 1])) {
            --this->completion_start_;
        }
        auto seed = value.Mid(
                this->completion_start_,
                this->completion_end_ - this->completion_start_).ToStdString(wxMBConvUTF8());
        auto server = this->SelectedServer();
        if (seed.empty()) {
            this->completion_start_ = -1;
            return false;
        }
        if (seed[0] == '/') {
            for (auto command : {
                    "/away", "/connect", "/disconnect", "/help", "/join", "/kick", "/me",
                    "/mode", "/monitor", "/msg", "/nick", "/notice", "/part", "/query", "/quit",
                    "/raw", "/react", "/redact", "/rename", "/reply", "/quote", "/topic",
                    "/unmonitor", "/whois"}) {
                if (IrcCasefold(command, "ascii").find(IrcCasefold(seed, "ascii")) == 0) {
                    this->completion_candidates_.push_back(command);
                }
            }
        } else if (server != nullptr && this->IsChannel(*server, seed)) {
            for (auto &entry : server->buffers) {
                if (entry.second.kind == BufferKind::Channel &&
                        IrcCasefold(entry.first, server->case_mapping).find(
                                IrcCasefold(seed, server->case_mapping)) == 0) {
                    this->completion_candidates_.push_back(entry.first);
                }
            }
        } else if (server != nullptr) {
            auto selected = this->SelectedItem();
            auto buffer = selected == nullptr ? nullptr : this->FindBuffer(*server, selected->target);
            if (buffer != nullptr) {
                for (auto &person : buffer->people) {
                    if (IrcCasefold(person.nick, server->case_mapping).find(
                            IrcCasefold(seed, server->case_mapping)) == 0) {
                        this->completion_candidates_.push_back(person.nick);
                    }
                }
            }
        }
        std::sort(this->completion_candidates_.begin(), this->completion_candidates_.end());
        this->completion_candidates_.erase(
                std::unique(this->completion_candidates_.begin(), this->completion_candidates_.end()),
                this->completion_candidates_.end());
        if (this->completion_candidates_.empty()) {
            this->completion_start_ = -1;
            return false;
        }
    }

    auto replacement = wxString::FromUTF8(this->completion_candidates_[this->completion_index_]);
    this->input_->Replace(this->completion_start_, this->completion_end_, replacement);
    this->completion_end_ = this->completion_start_ + replacement.size();
    this->input_->SetInsertionPoint(this->completion_end_);
    return true;
}

void IrcClientFrame::OnInput(wxCommandEvent &event) {
    auto input = this->input_->GetValue().ToStdString(wxMBConvUTF8());
    if (input.empty()) {
        return;
    }
    auto *history = &this->SelectedInputHistory();
    if (input[0] == '/') {
        if (input.find('\n') != std::string::npos || input.find('\r') != std::string::npos) {
            this->chat_output_->AppendText("Commands cannot contain line breaks.\n");
            return;
        }
        if (!this->HandleCommand(input)) {
            return;
        }
    } else {
        auto selected = this->SelectedItem();
        if (selected == nullptr || selected->target.empty()) {
            this->chat_output_->AppendText("Select a channel or conversation before sending a message.\n");
            return;
        }
        if (selected->server->state != ConnectionState::Connected) {
            this->Append(*selected->server, selected->target, "Not connected.");
            return;
        }
        if (!this->SendComposedMessage(*selected->server, selected->target, input, false)) {
            return;
        }
    }
    this->RecordInput(*history, input);
    this->input_->Clear();
    this->completion_candidates_.clear();
    this->completion_start_ = -1;
}

void IrcClientFrame::OnInputChanged(wxCommandEvent &event) {
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->target.empty() ||
            selected->server->state != ConnectionState::Connected ||
            selected->server->enabled_capabilities.count("message-tags") == 0) {
        event.Skip();
        return;
    }
    auto buffer = this->FindBuffer(*selected->server, selected->target);
    if (buffer == nullptr) {
        event.Skip();
        return;
    }

    auto now = std::chrono::steady_clock::now();
    auto value = this->input_->GetValue();
    if (value.empty() || value[0] == '/') {
        if (buffer->typing_sent) {
            this->Send(*selected->server, "@+typing=done TAGMSG " + selected->target);
            buffer->typing_sent = false;
        }
    } else if (!buffer->typing_sent || now - buffer->typing_sent_at >= std::chrono::seconds(3)) {
        this->Send(*selected->server, "@+typing=active TAGMSG " + selected->target);
        buffer->typing_sent = true;
        buffer->typing_sent_at = now;
    }
    event.Skip();
}

void IrcClientFrame::OnInputKeyDown(wxKeyEvent &event) {
    auto key = event.GetKeyCode();
    if ((key == WXK_RETURN || key == WXK_NUMPAD_ENTER) && !event.ShiftDown()) {
        wxCommandEvent submit;
        this->OnInput(submit);
        return;
    }
    if (key == WXK_UP) {
        this->NavigateInputHistory(true);
        return;
    }
    if (key == WXK_DOWN) {
        this->NavigateInputHistory(false);
        return;
    }
    if (key == WXK_TAB) {
        if (event.ShiftDown()) {
            this->completion_candidates_.clear();
            this->completion_start_ = -1;
            event.Skip();
            return;
        }
        if (!this->CompleteInput()) {
            event.Skip();
        }
        return;
    }
    this->completion_candidates_.clear();
    this->completion_start_ = -1;
    event.Skip();
}
