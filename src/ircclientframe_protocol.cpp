#include "ircclientframe_internal.h"

void IrcClientFrame::AddPerson(Server &server, Buffer &buffer, std::string nick) {
    this->session_.AddPerson(server, buffer, std::move(nick));
}

void IrcClientFrame::UpdatePerson(
        Server &server,
        const std::string &nick,
        const std::string &account,
        const std::string &username,
        const std::string &hostname,
        std::optional<bool> away) {
    // Redraw the people list only when the selected buffer changed.
    auto changed = this->session_.UpdatePerson(
            server, nick, account, username, hostname, away);
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->server != &server) {
        return;
    }
    auto found = std::find_if(changed.begin(), changed.end(), [&](const auto &target) {
        return IrcEquals(target, selected->target, server.case_mapping);
    });
    auto selected_buffer = this->FindBuffer(server, selected->target);
    if (found != changed.end() ||
            (selected_buffer != nullptr && selected_buffer->kind == BufferKind::Query)) {
        this->UpdatePeople(selected_buffer);
    }
}

void IrcClientFrame::RemovePerson(Server &server, Buffer &buffer, const std::string &nick) {
    this->session_.RemovePerson(server, buffer, nick);
}

Buffer *IrcClientFrame::FindBuffer(Server &server, const std::string &target) {
    return this->session_.FindBuffer(server, target);
}

void IrcClientFrame::SetChannelState(Server &server, const std::string &channel, ChannelState state) {
    auto existing = this->FindBuffer(server, channel);
    auto &buffer = this->session_.SetChannelState(
            server, channel, state, std::chrono::steady_clock::now());
    if (existing == nullptr) {
        this->AddBufferTreeItem(server, channel, buffer);
        this->tree_->Expand(server.tree_item);
    }

    // Publish the state and membership changes to the selected view.
    this->UpdateBufferLabel(server, channel, buffer);
    auto selected = this->SelectedItem();
    if (selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, channel, server.case_mapping)) {
        this->UpdatePeople(&buffer);
    }
}

void IrcClientFrame::HandleISupport(Server &server, const IrcMessage &message) {
    this->session_.ApplyISupport(server, message);
}

void IrcClientFrame::HandleMode(Server &server, const IrcMessage &message) {
    auto people_changed = this->session_.ApplyMode(server, message);
    auto selected = this->SelectedItem();
    if (people_changed && selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, message.params[0], server.case_mapping)) {
        this->UpdatePeople(this->FindBuffer(server, message.params[0]));
    }
}

void IrcClientFrame::RenameNick(Server &server, const std::string &old_nick, const std::string &new_nick) {
    auto result = this->session_.RenameNick(server, old_nick, new_nick);

    // Retarget the wx tree item when a direct-message buffer was renamed.
    if (result.renamed_query.has_value()) {
        auto old_name = result.renamed_query->first;
        auto item = this->BufferTreeItem(server, old_name);
        if (item.IsOk()) {
            auto data = static_cast<BufferTreeData *>(this->tree_->GetItemData(item));
            data->target = new_nick;
            auto old_tree_node = std::find_if(
                    server.buffer_tree_items.begin(), server.buffer_tree_items.end(),
                    [&](const auto &entry) {
                        return IrcEquals(entry.first, old_name, server.case_mapping);
                    });
            if (old_tree_node != server.buffer_tree_items.end()) {
                auto tree_node = server.buffer_tree_items.extract(old_tree_node);
                tree_node.key() = new_nick;
                server.buffer_tree_items.insert(std::move(tree_node));
            }
        }
        this->UpdateBufferLabel(server, new_nick, *this->FindBuffer(server, new_nick));
        this->RebuildMessageIndex(server);
    }

    // Persist configured and automatically discovered query renames separately.
    bool discovered_changed = false;
    for (auto &query : server.discovered_queries) {
        if (IrcEquals(query, old_nick, server.case_mapping)) {
            query = new_nick;
            discovered_changed = true;
        }
    }
    if (server.saved && result.config_changed) {
        this->SaveServers();
    }
    if (server.saved && discovered_changed) {
        this->SaveDiscoveredQueries(server);
    }

    // Refresh the selected people list after applying the identity change.
    auto selected = this->SelectedItem();
    if (selected != nullptr && selected->server == &server && !selected->target.empty()) {
        this->UpdatePeople(this->FindBuffer(server, selected->target));
    }
}

void IrcClientFrame::HandleConnectionMessage(Server &server, const IrcMessage &message) {
    // Answer server health checks and record ping latency.
    if (message.command == "PING" && !message.params.empty()) {
        this->Send(server, "PONG :" + message.params.back());
        return;
    }
    if (message.command == "PONG" && !server.ping_token.empty() &&
            !message.params.empty() && message.params.back() == server.ping_token) {
        server.ping_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - server.ping_sent).count();
        server.ping_token.clear();
        if (this->SelectedServer() == &server) {
            this->UpdateConnectionStatus(std::chrono::steady_clock::now());
        }
        return;
    }

    // Resolve nickname collisions interactively during registration.
    if (message.command == "433" && server.state == ConnectionState::Connecting) {
        if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
            auto error = wxString("That nickname is already in use. Choose another nickname.");
            this->Disconnect(server, error);
            this->registration_dialog_->RegistrationFailed(error);
            return;
        }
        this->RequestUserAttention(wxUSER_ATTENTION_INFO);
        wxTextEntryDialog dialog(
                this,
                "That nickname is already in use. Choose another nickname:",
                "Nickname In Use",
                wxString::FromUTF8(server.config.nickname + "_"));
        if (dialog.ShowModal() != wxID_OK || dialog.GetValue().empty()) {
            this->Disconnect(server, "Connection cancelled because the nickname is in use.");
            return;
        }
        server.config.nickname = dialog.GetValue().ToStdString(wxMBConvUTF8());
        if (server.saved) {
            this->SaveServers();
        }
        server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        this->Send(server, "NICK " + server.config.nickname);
        return;
    }

    // Delegate capability negotiation and SASL challenges.
    if (message.command == "CAP") {
        this->HandleCapabilityMessage(server, message);
        return;
    }
    if (message.command == "AUTHENTICATE" && server.sasl_in_progress &&
            !message.params.empty()) {
        this->HandleSaslChallenge(server, message.params[0]);
        return;
    }

    // Finish or abort registration after SASL completes.
    if (message.command == "903" && server.sasl_in_progress) {
        if (server.sasl_mechanism == "SCRAM-SHA-256" && server.sasl_challenge_count != 3) {
            this->Disconnect(server, "The server completed SCRAM without proving its identity.");
            return;
        }
        server.sasl_in_progress = false;
        server.connection_stage = "IRC registration";
        server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        "",
                        MessageType::Status,
                        message,
                        "Authenticated as " + server.config.account + "."));
        this->EndCapabilityNegotiation(server);
        return;
    }
    if ((message.command == "902" || message.command == "904" || message.command == "905" ||
                message.command == "906" || message.command == "907") && server.sasl_in_progress) {
        server.sasl_in_progress = false;
        this->DeleteAuthenticationPassword(server.config);
        server.password = wxSecretValue();
        this->Disconnect(server, wxString::FromUTF8(message.params.back()));
        return;
    }

    // Publish a successful registration, rejoin, and recover history.
    if (message.command == "001") {
        server.state = ConnectionState::Connected;
        server.connection_stage.clear();
        server.connection_deadline = std::chrono::steady_clock::time_point();
        server.reconnect_attempt = 0;
        server.reconnect_timer->Stop();
        this->UpdateServerLabel(server);
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        "",
                        MessageType::Status,
                        message,
                        "Connected as " + server.config.nickname + "."));

        // Rejoin every channel still marked as desired.
        for (auto &channel : server.config.channels) {
            auto buffer = this->FindBuffer(server, channel);
            if (buffer != nullptr && buffer->desired_joined) {
                this->SetChannelState(server, channel, ChannelState::Joining);
                this->SendLabeled(server, "JOIN " + channel);
            }
        }

        // Recover known queries and discover conversations missed offline.
        if (this->CanRequestHistory(server)) {
            for (auto &query : server.config.queries) {
                this->RequestLatestHistory(server, query);
            }
            for (auto &query : server.discovered_queries) {
                this->RequestLatestHistory(server, query);
            }
            auto connected_at = CurrentTimestamp();
            server.history_targets_lower = server.history_since.empty() ?
                    "1970-01-01T00:00:00.000Z" : server.history_since;
            server.history_checkpoint_candidate = connected_at;
            this->RequestHistoryTargets(server, connected_at);
        }
        if (server.enabled_capabilities.count("draft/read-marker") != 0) {
            for (auto &query : server.config.queries) {
                this->Send(server, "MARKREAD " + query);
            }
            for (auto &query : server.discovered_queries) {
                this->Send(server, "MARKREAD " + query);
            }
        }

        // Continue the dedicated registration flow after learning server support.
        if (server.registration_requested) {
            if (server.enabled_capabilities.count("draft/account-registration") == 0) {
                auto error = wxString("This server does not support IRCv3 account registration.");
                this->Disconnect(server, error);
                if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
                    this->registration_dialog_->RegistrationFailed(error);
                }
            } else {
                // Enforce capability options before putting credentials on the wire.
                auto options = server.offered_capability_values["draft/account-registration"];
                auto has_option = [&options](const std::string &wanted) {
                    std::istringstream values(options);
                    std::string value;
                    while (std::getline(values, value, ',')) {
                        if (value.substr(0, value.find('=')) == wanted) {
                            return true;
                        }
                    }
                    return false;
                };
                wxString error;
                if (!has_option("custom-account-name") &&
                        !IrcEquals(
                                server.registration_account,
                                server.config.nickname,
                                server.case_mapping)) {
                    error = "This server requires the account name to match the nickname.";
                } else if (has_option("email-required") && server.registration_email.empty()) {
                    error = "This server requires an email address for account registration.";
                }
                if (!error.empty()) {
                    this->Disconnect(server, error);
                    if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
                        this->registration_dialog_->RegistrationFailed(error);
                    }
                    return;
                }

                // Submit the password only after the secure connection and capability check.
                auto account = has_option("custom-account-name") ? server.registration_account : "*";
                auto email = server.registration_email.empty() ? "*" : server.registration_email;
                std::string command = "REGISTER " + account + " " + email + " ";
                auto password_start = command.size();
                command.append(
                        static_cast<const char *>(server.registration_password.GetData()),
                        server.registration_password.GetSize());
                server.registration_requested = false;
                if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
                    this->registration_dialog_->AppendConsole("Registering account...");
                }
                this->Send(server, command);
                wxSecretValue::Wipe(
                        command.size() - password_start, command.data() + password_start);
            }
        }
        return;
    }
}

bool IrcClientFrame::HandleBatchMessage(Server &server, const IrcMessage &message) {
    // Ignore late components from a batch whose request already timed out.
    auto tagged_batch = message.tags.find("batch");
    if (tagged_batch != message.tags.end() &&
            server.expired_batches.count(tagged_batch->second) != 0) {
        return true;
    }

    // Open or close history, multiline, and labeled-response batches.
    if (message.command == "BATCH" && !message.params.empty()) {
        auto reference = message.params[0];
        if (reference.empty()) {
            return true;
        }
        auto batch_name = reference.substr(1);
        auto now = std::chrono::steady_clock::now();
        if (reference[0] == '+') {
            server.expired_batches.erase(batch_name);
        } else if (reference[0] == '-' && server.expired_batches.erase(batch_name) != 0) {
            return true;
        }
        if (reference[0] == '+' && message.params.size() >= 3 && message.params[1] == "chathistory") {
            auto buffer = this->FindBuffer(server, message.params[2]);
            if (buffer == nullptr || !buffer->history_loading ||
                    buffer->request_deadline <= now) {
                server.expired_batches[batch_name] = now + std::chrono::seconds(60);
                return true;
            }
            if (server.history_batches.count(reference.substr(1)) == 0 &&
                    server.history_batches.size() >= 100) {
                this->Disconnect(server, "Server exceeded the active history batch limit.");
                return true;
            }
            HistoryBatch batch;
            batch.target = message.params[2];
            batch.prepend = buffer->history_request_prepend;
            batch.newer = buffer->history_request_newer;
            batch.mark_unread = buffer->history_request_unread;
            batch.can_mark_complete = buffer->history_request_prepend || buffer->history_request_initial;
            batch.end = message.tags.count("draft/chathistory-end") != 0;
            batch.deadline = buffer->request_deadline.time_since_epoch().count() == 0 ?
                    std::chrono::steady_clock::now() + std::chrono::seconds(30) :
                    buffer->request_deadline;
            if (buffer->history_request_catchup) {
                batch.catchup_reference = buffer->history_catchup_reference;
            }
            buffer->history_request_prepend = false;
            buffer->history_request_initial = false;
            buffer->history_request_catchup = false;
            buffer->history_request_newer = false;
            buffer->history_request_unread = false;
            server.history_batches[reference.substr(1)] = std::move(batch);
        } else if (reference[0] == '+' && message.params.size() >= 2 &&
                message.params[1] == "draft/chathistory-targets") {
            if (server.history_targets_deadline.time_since_epoch().count() == 0 ||
                    server.history_targets_deadline <= now) {
                server.expired_batches[batch_name] = now + std::chrono::seconds(60);
                return true;
            }
            if (server.history_targets_batches.count(reference.substr(1)) == 0 &&
                    server.history_targets_batches.size() >= 100) {
                this->Disconnect(server, "Server exceeded the active history target batch limit.");
                return true;
            }
            HistoryTargetsBatch batch;
            batch.end = message.tags.count("draft/chathistory-end") != 0;
            batch.deadline = server.history_targets_deadline.time_since_epoch().count() == 0 ?
                    std::chrono::steady_clock::now() + std::chrono::seconds(30) :
                    server.history_targets_deadline;
            server.history_targets_batches[reference.substr(1)] = std::move(batch);
        } else if (reference[0] == '+' && message.params.size() >= 3 &&
                message.params[1] == "draft/multiline") {
            if (server.multiline_batches.count(reference.substr(1)) == 0 &&
                    server.multiline_batches.size() >= 100) {
                this->Disconnect(server, "Server exceeded the active multiline batch limit.");
                return true;
            }
            MultilineBatch batch;
            batch.message = message;
            batch.target = message.params[2];
            batch.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            server.multiline_batches[reference.substr(1)] = std::move(batch);
        } else if (reference[0] == '+' && message.params.size() >= 2 &&
                message.params[1] == "labeled-response") {
            auto label = message.tags.find("label");
            if (label != message.tags.end()) {
                if (server.response_batches.count(reference.substr(1)) == 0 &&
                        server.response_batches.size() >= 100) {
                    this->Disconnect(server, "Server exceeded the active response batch limit.");
                    return true;
                }
                ResponseBatch batch;
                batch.label = label->second;
                batch.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                server.response_batches[reference.substr(1)] = std::move(batch);
            }
        } else if (reference[0] == '-') {
            auto batch = server.history_batches.find(reference.substr(1));
            if (batch != server.history_batches.end()) {
                auto completed = std::move(batch->second);
                server.history_batches.erase(batch);
                this->MergeHistory(server, std::move(completed));
            }
            auto targets = server.history_targets_batches.find(reference.substr(1));
            if (targets != server.history_targets_batches.end()) {
                auto completed = std::move(targets->second);
                server.history_targets_batches.erase(targets);
                if (completed.runtime_changed) {
                    this->SaveDiscoveredQueries(server);
                }
                if (!completed.end && !completed.oldest_timestamp.empty()) {
                    this->RequestHistoryTargets(server, completed.oldest_timestamp);
                } else {
                    server.history_targets_lower.clear();
                    server.history_targets_deadline = std::chrono::steady_clock::time_point();
                    if (!server.history_checkpoint_candidate.empty()) {
                        server.history_since = server.history_checkpoint_candidate;
                        server.history_checkpoint_candidate.clear();
                        if (server.saved) {
                            this->SaveHistoryCheckpoint(server);
                        }
                    }
                }
            }
            auto multiline = server.multiline_batches.find(reference.substr(1));
            if (multiline != server.multiline_batches.end()) {
                auto combined = std::move(multiline->second);
                server.multiline_batches.erase(multiline);
                if (combined.has_line) {
                    combined.message.params = {combined.target, combined.text};
                    this->HandleMessage(server, combined.message);
                }
            }
            server.response_batches.erase(reference.substr(1));
        }
        return true;
    }

    // Accumulate PRIVMSG and NOTICE components inside multiline batches.
    if ((message.command == "PRIVMSG" || message.command == "NOTICE") && message.params.size() >= 2) {
        auto batch_tag = message.tags.find("batch");
        if (batch_tag != message.tags.end()) {
            auto batch = server.multiline_batches.find(batch_tag->second);
            if (batch != server.multiline_batches.end()) {
                auto separator = batch->second.has_line &&
                        message.tags.count("draft/multiline-concat") == 0 ? 1 : 0;
                if (batch->second.text.size() + separator + message.params[1].size() > 1024 * 1024) {
                    server.multiline_batches.erase(batch);
                    this->Disconnect(server, "Server exceeded the multiline message safety limit.");
                    return true;
                }
                if (batch->second.has_line && message.tags.count("draft/multiline-concat") == 0) {
                    batch->second.text += "\n";
                }
                batch->second.text += message.params[1];
                batch->second.has_line = true;
                batch->second.message.command = message.command;
                return true;
            }
        }
    }

    // Discover offline direct-message targets and request their missed range.
    if (message.command == "CHATHISTORY" && message.params.size() >= 3 &&
            message.params[0] == "TARGETS") {
        auto batch_tag = message.tags.find("batch");
        if (batch_tag == message.tags.end()) {
            return true;
        }
        auto batch = server.history_targets_batches.find(batch_tag->second);
        if (batch == server.history_targets_batches.end()) {
            return true;
        }
        auto row_bytes = message.params[1].size() + message.params[2].size();
        if (++batch->second.targets > 30000 ||
                batch->second.bytes + row_bytes > 100 * 1024 * 1024 ||
                message.params[1].size() > 1024 || server.buffers.size() >= 2000) {
            server.history_targets_batches.erase(batch);
            this->Disconnect(server, "Server exceeded the history target safety limit.");
            return true;
        }
        batch->second.bytes += row_bytes;
        batch->second.oldest_timestamp = message.params[2];
        auto target = message.params[1];
        if (this->IsChannel(server, target)) {
            return true;
        }

        auto configured = std::find_if(
                server.config.queries.begin(), server.config.queries.end(), [&](const auto &query) {
                    return IrcEquals(query, target, server.case_mapping);
        });
        auto discovered = std::find_if(
                server.discovered_queries.begin(), server.discovered_queries.end(), [&](const auto &query) {
                    return IrcEquals(query, target, server.case_mapping);
        });
        if (server.saved && configured == server.config.queries.end() &&
                discovered == server.discovered_queries.end()) {
            server.discovered_queries.push_back(target);
            batch->second.runtime_changed = true;
        }
        this->EnsureBuffer(server, target, BufferKind::Query);
        if (server.enabled_capabilities.count("draft/read-marker") != 0) {
            this->Send(server, "MARKREAD " + target);
        }
        this->RequestHistorySince(server, target, server.history_targets_lower);
        return true;
    }
    return false;
}

void IrcClientFrame::HandleUserStateMessage(Server &server, const IrcMessage &message) {
    // Publish collected WHO metadata once the server ends the response.
    if (message.command == "315") {
        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, message.params[1], server.case_mapping)) {
            this->UpdatePeople(this->FindBuffer(server, selected->target));
        }
        return;
    }

    auto changed = this->session_.ApplyUserStateMessage(server, message);
    if (message.command == "352" || message.command == "354") {
        return;
    }

    // Refresh live account and presence changes for the selected people list.
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->server != &server) {
        return;
    }
    auto found = std::find_if(changed.begin(), changed.end(), [&](const auto &target) {
        return IrcEquals(target, selected->target, server.case_mapping);
    });
    auto selected_buffer = this->FindBuffer(server, selected->target);
    if (found != changed.end() ||
            (selected_buffer != nullptr && selected_buffer->kind == BufferKind::Query)) {
        this->UpdatePeople(selected_buffer);
    }
}

void IrcClientFrame::HandleMembershipMessage(Server &server, const IrcMessage &message) {
    // Apply every join to membership, without adding self-joins to the transcript.
    if (message.command == "JOIN" && !message.params.empty()) {
        auto channel = message.params[0];
        auto &buffer = this->EnsureBuffer(server, channel, BufferKind::Channel);
        this->AddPerson(server, buffer, message.prefix);
        if (message.params.size() >= 2) {
            this->UpdatePerson(server, message.Nick(), message.params[1], "", "", false);
        }
        if (!this->session_.ShouldDisplayJoin(server, message)) {
            buffer.channel_state = ChannelState::Joined;
            this->UpdateBufferLabel(server, channel, buffer);
            this->SendLabeled(
                    server,
                    server.supports_whox ? "WHO " + channel + " %tcuhnaf,152" : "WHO " + channel);
            if (this->CanRequestHistory(server)) {
                this->RequestLatestHistory(server, channel);
            }
        } else {
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            channel,
                            MessageType::Join,
                            message,
                            "* " + message.Nick() + " joined"));
        }
        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, channel, server.case_mapping)) {
            this->UpdatePeople(&buffer);
        }
        return;
    }

    // Collect the initial people list from NAMES without rebuilding its widget per chunk.
    if (message.command == "353" && message.params.size() >= 4) {
        auto &buffer = this->EnsureBuffer(server, message.params[2], BufferKind::Channel);
        std::istringstream names(message.params.back());
        std::string nick;
        while (names >> nick) {
            this->AddPerson(server, buffer, nick);
        }
        return;
    }

    // Publish the complete NAMES list once the server ends the response.
    if (message.command == "366" && message.params.size() >= 2) {
        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, message.params[1], server.case_mapping)) {
            this->UpdatePeople(this->FindBuffer(server, message.params[1]));
        }
        return;
    }

    // Apply parts and persist the client's desired channel state.
    if (message.command == "PART" && !message.params.empty()) {
        auto buffer = this->FindBuffer(server, message.params[0]);
        if (buffer != nullptr) {
            this->RemovePerson(server, *buffer, message.Nick());
            if (IrcEquals(message.Nick(), server.config.nickname, server.case_mapping)) {
                buffer->channel_state = ChannelState::Parted;
                buffer->desired_joined = false;
                buffer->people.clear();
                this->UpdateBufferLabel(server, message.params[0], *buffer);
            }
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            message.params[0],
                            MessageType::Part,
                            message,
                            "* " + message.Nick() + " left"));
            auto selected = this->SelectedItem();
            if (selected != nullptr && selected->server == &server &&
                    IrcEquals(selected->target, message.params[0], server.case_mapping)) {
                this->UpdatePeople(buffer);
            }
        }
        return;
    }

    // Remove kicked users and mark the client's channel unavailable.
    if (message.command == "KICK" && message.params.size() >= 2) {
        auto buffer = this->FindBuffer(server, message.params[0]);
        if (buffer != nullptr) {
            auto victim = message.params[1];
            this->RemovePerson(server, *buffer, victim);
            if (IrcEquals(victim, server.config.nickname, server.case_mapping)) {
                buffer->channel_state = ChannelState::Kicked;
                buffer->people.clear();
                this->UpdateBufferLabel(server, message.params[0], *buffer);
            }
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            message.params[0],
                            MessageType::Part,
                            message,
                            "* " + victim + " was kicked by " + message.Nick()));
            auto selected = this->SelectedItem();
            if (selected != nullptr && selected->server == &server &&
                    IrcEquals(selected->target, message.params[0], server.case_mapping)) {
                this->UpdatePeople(buffer);
            }
        }
        return;
    }

    // Remove quitters from every shared buffer.
    if (message.command == "QUIT") {
        auto selected = this->SelectedItem();
        Buffer *selected_buffer = nullptr;
        for (auto &buffer : server.buffers) {
            if (selected != nullptr && selected->server == &server &&
                    IrcEquals(selected->target, buffer.first, server.case_mapping)) {
                selected_buffer = &buffer.second;
            }
            this->RemovePerson(server, buffer.second, message.Nick());
        }
        if (selected_buffer != nullptr) {
            this->UpdatePeople(selected_buffer);
        }
        return;
    }

    // Collect affected channels before renaming the nick everywhere.
    if (message.command == "NICK" && !message.params.empty()) {
        auto old_nick = message.Nick();
        std::vector<std::string> affected_channels;
        for (auto &entry : server.buffers) {
            auto person = std::find_if(
                    entry.second.people.begin(), entry.second.people.end(), [&](const Person &candidate) {
                        return IrcEquals(candidate.nick, old_nick, server.case_mapping);
                    });
            if (entry.second.kind == BufferKind::Channel && person != entry.second.people.end()) {
                affected_channels.push_back(entry.first);
            }
        }
        this->RenameNick(server, old_nick, message.params[0]);
        for (auto &channel : affected_channels) {
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            channel,
                            MessageType::Status,
                            message,
                            "* " + old_nick + " is now known as " + message.params[0]));
        }
        return;
    }
}

void IrcClientFrame::HandleChannelStateMessage(Server &server, const IrcMessage &message) {
    // Store numeric and live topic updates in the channel buffer.
    if (message.command == "332" && message.params.size() >= 3) {
        auto &buffer = this->EnsureBuffer(server, message.params[1], BufferKind::Channel);
        buffer.topic = message.params[2];
        this->UpdateTopic();
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        message.params[1],
                        MessageType::Status,
                        message,
                        "* Topic: " + buffer.topic));
        return;
    }
    if (message.command == "331" && message.params.size() >= 2) {
        auto &buffer = this->EnsureBuffer(server, message.params[1], BufferKind::Channel);
        buffer.topic.clear();
        this->UpdateTopic();
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        message.params[1],
                        MessageType::Status,
                        message,
                        "* No topic is set"));
        return;
    }
    if (message.command == "TOPIC" && message.params.size() >= 2) {
        auto &buffer = this->EnsureBuffer(server, message.params[0], BufferKind::Channel);
        buffer.topic = message.params[1];
        this->UpdateTopic();
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        message.params[0],
                        MessageType::Status,
                        message,
                        "* " + message.Nick() + " changed the topic to: " + message.params[1]));
        return;
    }

    // Apply live mode changes and show their human-readable summary.
    if (message.command == "MODE") {
        this->HandleMode(server, message);
        if (message.params.size() >= 2 && this->IsChannel(server, message.params[0])) {
            std::string change;
            for (size_t i = 1; i < message.params.size(); ++i) {
                change += (change.empty() ? "" : " ") + message.params[i];
            }
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            message.params[0],
                            MessageType::Status,
                            message,
                            "* " + message.Nick() + " set mode " + change));
        }
        return;
    }

    // Normalize numeric mode replies through the live MODE handler.
    if (message.command == "324" && message.params.size() >= 3) {
        IrcMessage modes = message;
        modes.command = "MODE";
        modes.params.erase(modes.params.begin());
        this->HandleMode(server, modes);
        return;
    }
    if (message.command == "221" && message.params.size() >= 2) {
        IrcMessage modes = message;
        modes.command = "MODE";
        this->HandleMode(server, modes);
        return;
    }
}

void IrcClientFrame::HandleStandardReplyMessage(Server &server, const IrcMessage &message) {
    // Return registration failures to the modal that initiated the request.
    if (message.command == "FAIL" && message.params.size() >= 3 &&
            Lowercase(message.params[0]) == "register" &&
            this->registration_server_ == &server && this->registration_dialog_ != nullptr) {
        server.registration_password = wxSecretValue();
        this->registration_dialog_->RegistrationFailed(wxString::FromUTF8(message.params.back()));
    }

    // Resolve failed joins or history requests to their affected buffer.
    if ((message.command == "FAIL" || message.command == "WARN" || message.command == "NOTE") &&
            message.params.size() >= 3) {
        std::string target;
        if (Lowercase(message.params[0]) == "join") {
            for (size_t i = 2; i + 1 < message.params.size(); ++i) {
                auto buffer = this->FindBuffer(server, message.params[i]);
                if (buffer != nullptr && buffer->kind == BufferKind::Channel &&
                        buffer->channel_state == ChannelState::Joining) {
                    target = message.params[i];
                    this->SetChannelState(server, target, ChannelState::Failed);
                    break;
                }
            }
        } else if (Lowercase(message.params[0]) == "chathistory") {
            for (size_t i = 2; i + 1 < message.params.size(); ++i) {
                auto buffer = this->FindBuffer(server, message.params[i]);
                if (buffer != nullptr) {
                    target = message.params[i];
                    buffer->history_loading = false;
                    buffer->history_catchup_reference.clear();
                    if (server.id == this->search_server_id_ &&
                            IrcEquals(target, this->search_target_, server.case_mapping)) {
                        this->search_waiting_direction_ = 0;
                        this->search_anchor_.reset();
                    }
                    break;
                }
            }
            this->DisplaySelection();
        }

        // Preserve the structured server reply in the resolved transcript.
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        target,
                        message.command == "FAIL" ? MessageType::Error : MessageType::Status,
                        message,
                        message.command + " " + message.params[0] + " " + message.params[1] + ": " +
                                message.params.back()));
        return;
    }
    if (message.command == "ACK") {
        return;
    }
}

void IrcClientFrame::HandleModernMessage(Server &server, const IrcMessage &message) {
    // Apply typing indicators and reactions carried by tag-only messages.
    if (message.command == "TAGMSG" && !message.params.empty()) {
        auto target = message.params[0];
        if (IrcEquals(target, server.config.nickname, server.case_mapping)) {
            target = message.Nick();
        }
        auto buffer = this->FindBuffer(server, target);
        auto typing = message.tags.find("+typing");
        if (buffer != nullptr && typing != message.tags.end() &&
                !IrcEquals(message.Nick(), server.config.nickname, server.case_mapping)) {
            if (typing->second == "done") {
                buffer->typing.erase(message.Nick());
            } else if (typing->second == "active" || typing->second == "paused") {
                auto duration = typing->second == "active" ? std::chrono::seconds(6) :
                                                             std::chrono::seconds(30);
                buffer->typing[message.Nick()] = std::chrono::steady_clock::now() + duration;
            }
            auto selected = this->SelectedItem();
            if (selected != nullptr && selected->server == &server &&
                    IrcEquals(selected->target, target, server.case_mapping)) {
                this->UpdateTypingStatus(buffer);
            }
        }
        auto reaction = message.tags.find("+draft/react");
        auto reply = message.tags.find("+reply");
        if (buffer != nullptr && reaction != message.tags.end() && reply != message.tags.end()) {
            auto original = std::find_if(buffer->messages.begin(), buffer->messages.end(), [&](const auto &item) {
                return item.message_id == reply->second;
            });
            if (original != buffer->messages.end()) {
                auto previous_bytes = this->session_.MessageStorageBytes(*original);
                auto &senders = original->reactions[reaction->second];
                if (!senders.erase(message.Nick())) {
                    senders.insert(message.Nick());
                }
                if (senders.empty()) {
                    original->reactions.erase(reaction->second);
                }
                server.stored_message_bytes -= previous_bytes;
                server.stored_message_bytes += this->session_.MessageStorageBytes(*original);
                this->EnforceMessageLimit(server);
                this->DisplaySelection();
            }
        }
        return;
    }

    // Replace redacted content while retaining the structured message.
    if (message.command == "REDACT" && message.params.size() >= 2) {
        auto buffer = this->FindBuffer(server, message.params[0]);
        if (buffer != nullptr) {
            auto original = std::find_if(buffer->messages.begin(), buffer->messages.end(), [&](const auto &item) {
                return item.message_id == message.params[1];
            });
            if (original != buffer->messages.end()) {
                this->session_.UnindexMessage(server, *original);
                server.stored_message_bytes -= this->session_.MessageStorageBytes(*original);
                original->text = "[message redacted by " + message.Nick() +
                        (message.params.size() >= 3 ? ": " + message.params[2] : "") + "]";
                original->reactions.clear();
                this->session_.IndexMessage(server, *original);
                server.stored_message_bytes += this->session_.MessageStorageBytes(*original);
                this->EnforceMessageLimit(server);
                this->DisplaySelection();
            }
        }
        return;
    }

    // Move a renamed channel's state, messages, and tree selection together.
    if (message.command == "RENAME" && message.params.size() >= 2) {
        auto old_name = message.params[0];
        auto new_name = message.params[1];
        auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
            return IrcEquals(entry.first, old_name, server.case_mapping);
        });
        if (found != server.buffers.end()) {
            for (auto &saved : server.config.channels) {
                if (IrcEquals(saved, old_name, server.case_mapping)) {
                    saved = new_name;
                }
            }
            for (auto &stored : found->second.messages) {
                stored.target = new_name;
            }
            auto node = server.buffers.extract(found);
            node.key() = new_name;
            server.buffers.insert(std::move(node));
            this->RebuildMessageIndex(server);
            this->SaveServers();
            this->RebuildTree();
            auto renamed = this->FindBuffer(server, new_name);
            if (renamed != nullptr) {
                this->tree_->SelectItem(this->BufferTreeItem(server, new_name));
                this->Append(server, new_name, "* " + message.Nick() + " renamed " + old_name +
                        " to " + new_name);
            }
        }
        return;
    }
    if ((message.command == "730" || message.command == "731") && !message.params.empty()) {
        this->Append(
                server,
                "",
                (message.command == "730" ? "Online: " : "Offline: ") +
                        wxString::FromUTF8(message.params.back()));
        return;
    }
}

bool IrcClientFrame::HandleJoinErrorMessage(Server &server, const IrcMessage &message) {
    static const std::map<std::string, std::string> join_errors = {
            {"403", "No such channel"},
            {"405", "Too many channels"},
            {"471", "Channel is full"},
            {"473", "Channel is invite-only"},
            {"474", "Banned from channel"},
            {"475", "Bad channel key"},
            {"476", "Bad channel mask"},
            {"477", "Registered nickname required"}};
    auto join_error = join_errors.find(message.command);
    if (join_error != join_errors.end() && message.params.size() >= 2) {
        auto buffer = this->FindBuffer(server, message.params[1]);
        if (buffer != nullptr && buffer->kind == BufferKind::Channel &&
                buffer->channel_state == ChannelState::Joining) {
            auto reason = message.params.back().empty() ? join_error->second : message.params.back();
            this->SetChannelState(server, message.params[1], ChannelState::Failed);
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            message.params[1],
                            MessageType::Error,
                            message,
                            "Join failed: " + reason));
            return true;
        }
    }
    return false;
}

void IrcClientFrame::HandleChatMessage(Server &server, const IrcMessage &message) {
    // Route channel or direct PRIVMSG content and decode CTCP ACTION.
    if (message.command == "PRIVMSG" && message.params.size() >= 2) {
        auto target = message.params[0];
        if (IrcEquals(target, server.config.nickname, server.case_mapping)) {
            target = message.Nick();
            auto configured = std::find_if(
                    server.config.queries.begin(), server.config.queries.end(), [&](const auto &query) {
                        return IrcEquals(query, target, server.case_mapping);
                    });
            auto discovered = std::find_if(
                    server.discovered_queries.begin(), server.discovered_queries.end(), [&](const auto &query) {
                        return IrcEquals(query, target, server.case_mapping);
                    });
            if (server.saved && configured == server.config.queries.end() &&
                    discovered == server.discovered_queries.end()) {
                server.discovered_queries.push_back(target);
                this->SaveDiscoveredQueries(server);
            }
        }
        auto type = MessageType::Chat;
        auto text = message.params[1];
        auto buffer = this->FindBuffer(server, target);
        if (buffer != nullptr && buffer->typing.erase(message.Nick()) != 0) {
            auto selected = this->SelectedItem();
            if (selected != nullptr && selected->server == &server &&
                    IrcEquals(selected->target, target, server.case_mapping)) {
                this->UpdateTypingStatus(buffer);
            }
        }
        if (text.size() >= 9 && text.compare(0, 8, "\x01" "ACTION ") == 0 && text.back() == '\x01') {
            type = MessageType::Action;
            text = text.substr(8, text.size() - 9);
        }
        this->Append(
                server,
                this->MessageFromIrc(server, target, type, message, text));
        return;
    }

    // Route private notices into an already-open conversation with their sender.
    if (message.command == "NOTICE" && message.params.size() >= 2) {
        auto target = message.params[0];
        if (IrcEquals(target, server.config.nickname, server.case_mapping)) {
            target = "";
            auto sender = message.Nick();
            auto buffer = this->FindBuffer(server, sender);
            if (buffer != nullptr && buffer->kind == BufferKind::Query) {
                target = sender;
            }
        } else if (target == "*") {
            target = "";
        }
        this->Append(
                server,
                this->MessageFromIrc(server, target, MessageType::Notice, message, message.params[1]));
        return;
    }
}

void IrcClientFrame::HandleMessage(Server &server, const IrcMessage &message) {
    // Apply ISUPPORT independently because its text is also shown below.
    if (message.command == "005") {
        this->HandleISupport(server, message);
    }

    // Let the portable session classify protocol families before applying UI effects.
    auto route = this->session_.RouteMessage(server, message);
    if (route == IrcMessageRoute::Connection) {
        this->HandleConnectionMessage(server, message);
        return;
    }
    if (this->HandleBatchMessage(server, message)) {
        return;
    }

    // Apply server-synchronized read state before recalculating this buffer's unread count.
    if (route == IrcMessageRoute::ReadMarker) {
        auto marker = message.params[1];
        if (marker.rfind("timestamp=", 0) == 0) {
            auto buffer = this->FindBuffer(server, message.params[0]);
            if (buffer != nullptr && this->session_.ApplyReadMarker(*buffer, marker.substr(10))) {
                this->RecalculateUnread(server, message.params[0], *buffer);
                auto selected = this->SelectedItem();
                if (selected != nullptr && selected->server == &server &&
                        IrcEquals(selected->target, message.params[0], server.case_mapping)) {
                    this->DisplaySelection();
                }
            }
        }
        return;
    }

    // Surface errors correlated to the topic dialog instead of hiding them in the server buffer.
    std::string response_label;
    auto label = message.tags.find("label");
    if (label != message.tags.end()) {
        response_label = label->second;
    } else {
        auto batch = message.tags.find("batch");
        auto response = batch == message.tags.end() ? server.response_batches.end() :
                server.response_batches.find(batch->second);
        if (response != server.response_batches.end()) {
            response_label = response->second.label;
        }
    }
    bool numeric_error = message.command.size() == 3 &&
            (message.command[0] == '4' || message.command[0] == '5');
    if (response_label.rfind("topic-", 0) == 0 &&
            (numeric_error || message.command == "FAIL") && !message.params.empty()) {
        wxMessageBox(
                wxString::FromUTF8(message.params.back()),
                "Could Not Change Topic",
                wxOK | wxICON_WARNING,
                this);
        return;
    }

    // Keep context-menu WHOIS results inside the active user-information dialog.
    if (this->HandleUserInformationReply(server, message)) {
        return;
    }

    // Complete a pending IRCv3 account-registration transaction.
    if (route == IrcMessageRoute::AccountRegistration &&
            this->registration_server_ == &server && this->registration_dialog_ != nullptr) {
        if (Lowercase(message.params[0]) == "success" &&
                server.registration_password.GetSize() != 0) {
            server.config.account = message.params[1];
            server.password = server.registration_password;
            if (server.saved) {
                this->SaveAuthenticationPassword(server);
                this->SaveServers();
            }
            if (server.registration_always_on) {
                this->SendNickServSetting(server, "always-on");
            }
            if (server.registration_auto_away) {
                this->SendNickServSetting(server, "auto-away");
            }
            this->Append(server, "", wxString::FromUTF8(message.params.back()));
            this->registration_dialog_->AppendConsole(wxString::FromUTF8(message.params.back()));
            this->registration_dialog_->RegistrationSucceeded();
        } else if (Lowercase(message.params[0]) == "verification_required") {
            server.registration_password = wxSecretValue();
            this->registration_dialog_->RegistrationFailed(
                    "This server requires account verification, which is not supported yet.");
        }
        return;
    }

    // Feed asynchronous LIST rows into the active dialog without blocking the UI.
    if (route == IrcMessageRoute::ListRow) {
        if (this->join_dialog_ != nullptr && this->join_dialog_server_ == &server) {
            this->join_dialog_->AddChannel(message.params[1], message.params[2], message.params[3]);
        }
        return;
    }
    if (route == IrcMessageRoute::ListBoundary) {
        if (message.command == "323" && this->join_dialog_ != nullptr &&
                this->join_dialog_server_ == &server) {
            this->join_dialog_->FinishChannels();
        }
        return;
    }

    // Route person metadata notifications and WHO replies.
    if (route == IrcMessageRoute::UserState) {
        this->HandleUserStateMessage(server, message);
        return;
    }

    // Route channel membership and nickname changes.
    if (route == IrcMessageRoute::Membership) {
        this->HandleMembershipMessage(server, message);
        return;
    }

    // Route topic and mode state updates.
    if (route == IrcMessageRoute::ChannelState) {
        this->HandleChannelStateMessage(server, message);
        return;
    }

    // Route structured standard replies before generic numerics.
    if (route == IrcMessageRoute::StandardReply) {
        this->HandleStandardReplyMessage(server, message);
        return;
    }

    // Route IRCv3 message features and presence notifications.
    if (route == IrcMessageRoute::Modern) {
        this->HandleModernMessage(server, message);
        return;
    }
    if (route == IrcMessageRoute::JoinError && this->HandleJoinErrorMessage(server, message)) {
        return;
    }

    // Render the server-owned WHOIS idle duration instead of its generic suffix.
    if (route == IrcMessageRoute::WhoisIdle) {
        long idle_seconds;
        if (wxString::FromUTF8(message.params[2]).ToLong(&idle_seconds) && idle_seconds >= 0) {
            auto remaining = idle_seconds;
            auto days = remaining / 86400;
            remaining %= 86400;
            auto hours = remaining / 3600;
            remaining %= 3600;
            auto minutes = remaining / 60;
            auto seconds = remaining % 60;
            std::string duration;
            if (days != 0) {
                duration += std::to_string(days) + "d ";
            }
            if (hours != 0) {
                duration += std::to_string(hours) + "h ";
            }
            if (minutes != 0) {
                duration += std::to_string(minutes) + "m ";
            }
            duration += std::to_string(seconds) + "s";
            this->Append(
                    server,
                    this->MessageFromIrc(
                            server,
                            "",
                            MessageType::Status,
                            message,
                            message.params[1] + " has been idle for " + duration + "."));
            return;
        }
    }

    // Route user-visible chat and notice content.
    if (route == IrcMessageRoute::Chat) {
        this->HandleChatMessage(server, message);
        return;
    }

    // Show registration, MOTD, and error text in the server buffer.
    if (route == IrcMessageRoute::Numeric) {
        this->Append(
                server,
                this->MessageFromIrc(
                        server, "", MessageType::Status, message, message.params.back()));
    } else if (route == IrcMessageRoute::Error) {
        this->Append(
                server,
                this->MessageFromIrc(
                        server,
                        "",
                        MessageType::Error,
                        message,
                        "Error: " + message.params.back()));
    }
}
