#include "ircclientframe_internal.h"

void IrcClientFrame::AddPerson(Server &server, Buffer &buffer, std::string nick) {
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

    // Insert a new person in case-mapped order or refresh existing metadata.
    auto found = std::find_if(buffer.people.begin(), buffer.people.end(), [&](const Person &person) {
        return IrcEquals(person.nick, nick, server.case_mapping);
    });
    if (!nick.empty() && found == buffer.people.end()) {
        Person person;
        person.nick = nick;
        person.prefixes = prefixes;
        person.username = username;
        person.hostname = hostname;
        buffer.people.push_back(std::move(person));
        std::sort(buffer.people.begin(), buffer.people.end(), [&](const Person &left, const Person &right) {
            return IrcCasefold(left.nick, server.case_mapping) < IrcCasefold(right.nick, server.case_mapping);
        });
    } else if (found != buffer.people.end()) {
        found->prefixes = prefixes;
        if (!username.empty()) {
            found->username = username;
            found->hostname = hostname;
        }
    }
}

void IrcClientFrame::UpdatePerson(
            Server &server,
            const std::string &nick,
            const std::string &account,
            const std::string &username,
            const std::string &hostname,
            std::optional<bool> away) {
    // Apply newly learned metadata to this person in every shared channel.
    auto selected = this->SelectedItem();
    Buffer *selected_buffer = nullptr;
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
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, entry.first, server.case_mapping)) {
            selected_buffer = &entry.second;
        }
    }
    if (selected_buffer != nullptr) {
        this->UpdatePeople(selected_buffer);
    }
}

void IrcClientFrame::RemovePerson(Server &server, Buffer &buffer, const std::string &nick) {
    buffer.people.erase(
            std::remove_if(buffer.people.begin(), buffer.people.end(), [&](const Person &person) {
                return IrcEquals(person.nick, nick, server.case_mapping);
            }),
            buffer.people.end());
}

Buffer *IrcClientFrame::FindBuffer(Server &server, const std::string &target) {
    auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
        return IrcEquals(entry.first, target, server.case_mapping);
    });
    return found == server.buffers.end() ? nullptr : &found->second;
}

void IrcClientFrame::SetChannelState(Server &server, const std::string &channel, ChannelState state) {
    // Update the state, deadline, and membership as one transition.
    auto &buffer = this->EnsureBuffer(server, channel, BufferKind::Channel);
    buffer.channel_state = state;
    if (state == ChannelState::Joining) {
        buffer.request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    } else if (!buffer.history_loading) {
        buffer.request_deadline = std::chrono::steady_clock::time_point();
    }
    if (state != ChannelState::Joined) {
        buffer.people.clear();
    }
    this->UpdateBufferLabel(server, channel, buffer);
    auto selected = this->SelectedItem();
    if (selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, channel, server.case_mapping)) {
        this->UpdatePeople(&buffer);
    }
}

void IrcClientFrame::HandleISupport(Server &server, const IrcMessage &message) {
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
            if (wxString::FromUTF8(value).ToLong(&limit) && limit >= 0) {
                server.history_limit = limit == 0 ? 1000 : limit;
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

void IrcClientFrame::HandleMode(Server &server, const IrcMessage &message) {
    if (message.params.size() < 2) {
        return;
    }
    // Apply user modes directly to the current client identity.
    if (!this->IsChannel(server, message.params[0])) {
        if (!IrcEquals(message.params[0], server.config.nickname, server.case_mapping)) {
            return;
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
        return;
    }

    // Walk channel mode signs while consuming only required parameters.
    auto &buffer = this->EnsureBuffer(server, message.params[0], BufferKind::Channel);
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
    auto selected = this->SelectedItem();
    if (selected != nullptr && selected->server == &server &&
            IrcEquals(selected->target, message.params[0], server.case_mapping)) {
        this->UpdatePeople(&buffer);
    }
}

void IrcClientFrame::RenameNick(Server &server, const std::string &old_nick, const std::string &new_nick) {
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
    auto query = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
        return entry.second.kind == BufferKind::Query &&
                IrcEquals(entry.first, old_nick, server.case_mapping);
    });
    if (query != server.buffers.end()) {
        auto data = static_cast<BufferTreeData *>(this->tree_->GetItemData(query->second.tree_item));
        data->target = new_nick;
        this->UpdateBufferLabel(server, new_nick, query->second);
        auto node = server.buffers.extract(query);
        node.key() = new_nick;
        server.buffers.insert(std::move(node));
    }

    // Update persistent query and self-nickname state.
    for (auto &saved : server.config.queries) {
        if (IrcEquals(saved, old_nick, server.case_mapping)) {
            saved = new_nick;
        }
    }
    if (IrcEquals(server.config.nickname, old_nick, server.case_mapping)) {
        server.config.nickname = new_nick;
    }
    if (server.saved) {
        this->SaveServers();
    }
    auto selected = this->SelectedItem();
    if (selected != nullptr && selected->server == &server && !selected->target.empty()) {
        auto buffer = this->FindBuffer(server, selected->target);
        this->UpdatePeople(buffer);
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
            !message.params.empty() && message.params[0] == "+") {
        this->SendSaslPlainResponse(server);
        return;
    }

    // Finish or abort registration after SASL completes.
    if (message.command == "903" && server.sasl_in_progress) {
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

        // Apply account preferences once SASL has established the saved identity.
        if (server.nickserv_settings_pending &&
                !server.config.account.empty() && server.password.GetSize() != 0) {
            this->ApplyNickServSettings(server);
            server.nickserv_settings_pending = false;
            if (server.saved) {
                this->SaveServers();
            }
        }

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
            auto connected_at = CurrentTimestamp();
            server.history_targets_lower = server.history_since;
            this->RequestHistoryTargets(server, connected_at);
            server.history_since = connected_at;
            if (server.saved) {
                this->SaveServers();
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
    // Open or close history, multiline, and labeled-response batches.
    if (message.command == "BATCH" && !message.params.empty()) {
        auto reference = message.params[0];
        if (reference.empty()) {
            return true;
        }
        if (reference[0] == '+' && message.params.size() >= 3 && message.params[1] == "chathistory") {
            auto &buffer = this->EnsureBuffer(
                    server,
                    message.params[2],
                    this->IsChannel(server, message.params[2]) ? BufferKind::Channel : BufferKind::Query);
            HistoryBatch batch;
            batch.target = message.params[2];
            batch.prepend = buffer.history_request_prepend;
            batch.can_mark_complete = buffer.history_request_prepend || buffer.history_request_initial;
            batch.end = message.tags.count("draft/chathistory-end") != 0;
            if (buffer.history_request_catchup) {
                batch.catchup_reference = buffer.history_catchup_reference;
            }
            buffer.history_request_prepend = false;
            buffer.history_request_initial = false;
            buffer.history_request_catchup = false;
            server.history_batches[reference.substr(1)] = std::move(batch);
        } else if (reference[0] == '+' && message.params.size() >= 2 &&
                message.params[1] == "draft/chathistory-targets") {
            HistoryTargetsBatch batch;
            batch.end = message.tags.count("draft/chathistory-end") != 0;
            server.history_targets_batches[reference.substr(1)] = std::move(batch);
        } else if (reference[0] == '+' && message.params.size() >= 3 &&
                message.params[1] == "draft/multiline") {
            MultilineBatch batch;
            batch.message = message;
            batch.target = message.params[2];
            server.multiline_batches[reference.substr(1)] = std::move(batch);
        } else if (reference[0] == '+' && message.params.size() >= 2 &&
                message.params[1] == "labeled-response") {
            auto label = message.tags.find("label");
            if (label != message.tags.end()) {
                server.response_batches[reference.substr(1)] = label->second;
            }
        } else if (reference[0] == '-') {
            auto batch = server.history_batches.find(reference.substr(1));
            if (batch != server.history_batches.end()) {
                auto target = batch->second.target;
                auto completed = std::move(batch->second);
                server.history_batches.erase(batch);
                this->MergeHistory(server, std::move(completed));
                auto pending = std::find_if(
                        server.pending_join_messages.begin(),
                        server.pending_join_messages.end(),
                        [&](const auto &join) {
                            return IrcEquals(join.first, target, server.case_mapping);
                        });
                if (pending != server.pending_join_messages.end()) {
                    this->Append(server, std::move(pending->second));
                    server.pending_join_messages.erase(pending);
                }
            }
            auto targets = server.history_targets_batches.find(reference.substr(1));
            if (targets != server.history_targets_batches.end()) {
                auto completed = std::move(targets->second);
                server.history_targets_batches.erase(targets);
                if (!completed.end && !completed.oldest_timestamp.empty()) {
                    this->RequestHistoryTargets(server, completed.oldest_timestamp);
                } else {
                    server.history_targets_lower.clear();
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
        batch->second.oldest_timestamp = message.params[2];
        auto target = message.params[1];
        if (this->IsChannel(server, target)) {
            return true;
        }

        auto saved = std::find_if(
                server.config.queries.begin(), server.config.queries.end(), [&](const auto &query) {
                    return IrcEquals(query, target, server.case_mapping);
                });
        if (server.saved && saved == server.config.queries.end()) {
            server.config.queries.push_back(target);
            this->SaveServers();
        }
        this->EnsureBuffer(server, target, BufferKind::Query);
        this->RequestHistorySince(server, target, server.history_targets_lower);
        return true;
    }
    return false;
}

void IrcClientFrame::HandleUserStateMessage(Server &server, const IrcMessage &message) {
    if (message.command == "ACCOUNT" && !message.params.empty()) {
        this->UpdatePerson(server, message.Nick(), message.params[0], "", "", std::nullopt);
        return;
    }
    if (message.command == "AWAY") {
        this->UpdatePerson(server, message.Nick(), "", "", "", !message.params.empty());
        return;
    }
    if (message.command == "CHGHOST" && message.params.size() >= 2) {
        this->UpdatePerson(server, message.Nick(), "", message.params[0], message.params[1], std::nullopt);
        return;
    }
    if (message.command == "354" && message.params.size() >= 8 && message.params[1] == "152") {
        this->UpdatePerson(
                server,
                message.params[5],
                message.params[6],
                message.params[3],
                message.params[4],
                message.params[7].find('G') != std::string::npos);
        return;
    }
    if (message.command == "352" && message.params.size() >= 7) {
        this->UpdatePerson(
                server,
                message.params[5],
                "",
                message.params[2],
                message.params[3],
                message.params[6].find('G') != std::string::npos);
        return;
    }
}

void IrcClientFrame::HandleMembershipMessage(Server &server, const IrcMessage &message) {
    // Add joins immediately, delaying the self-join line until history merges.
    if (message.command == "JOIN" && !message.params.empty()) {
        auto channel = message.params[0];
        auto &buffer = this->EnsureBuffer(server, channel, BufferKind::Channel);
        this->AddPerson(server, buffer, message.prefix);
        if (message.params.size() >= 2) {
            this->UpdatePerson(server, message.Nick(), message.params[1], "", "", false);
        }
        auto join_message = this->MessageFromIrc(
                server,
                channel,
                MessageType::Join,
                message,
                "* " + message.Nick() + " joined");
        if (IrcEquals(message.Nick(), server.config.nickname, server.case_mapping)) {
            buffer.channel_state = ChannelState::Joined;
            this->UpdateBufferLabel(server, channel, buffer);
            this->SendLabeled(
                    server,
                    server.supports_whox ? "WHO " + channel + " %tcuhnaf,152" : "WHO " + channel);
            if (this->CanRequestHistory(server)) {
                server.pending_join_messages[channel] = join_message;
                this->RequestLatestHistory(server, channel);
            } else {
                this->Append(server, std::move(join_message));
            }
        } else {
            this->Append(server, std::move(join_message));
        }
        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, channel, server.case_mapping)) {
            this->UpdatePeople(&buffer);
        }
        return;
    }

    // Populate the initial people list from NAMES.
    if (message.command == "353" && message.params.size() >= 4) {
        auto &buffer = this->EnsureBuffer(server, message.params[2], BufferKind::Channel);
        std::istringstream names(message.params.back());
        std::string nick;
        while (names >> nick) {
            this->AddPerson(server, buffer, nick);
        }
        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, message.params[2], server.case_mapping)) {
            this->UpdatePeople(&buffer);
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
                if (server.saved) {
                    this->SaveServers();
                }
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
                    auto pending = std::find_if(
                            server.pending_join_messages.begin(),
                            server.pending_join_messages.end(),
                            [&](const auto &join) {
                                return IrcEquals(join.first, target, server.case_mapping);
                            });
                    if (pending != server.pending_join_messages.end()) {
                        this->Append(server, std::move(pending->second));
                        server.pending_join_messages.erase(pending);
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
                auto &senders = original->reactions[reaction->second];
                if (!senders.erase(message.Nick())) {
                    senders.insert(message.Nick());
                }
                if (senders.empty()) {
                    original->reactions.erase(reaction->second);
                }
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
                original->text = "[message redacted by " + message.Nick() +
                        (message.params.size() >= 3 ? ": " + message.params[2] : "") + "]";
                original->reactions.clear();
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
            this->SaveServers();
            this->RebuildTree();
            auto renamed = this->FindBuffer(server, new_name);
            if (renamed != nullptr) {
                this->tree_->SelectItem(renamed->tree_item);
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
            auto found = std::find_if(
                    server.config.queries.begin(), server.config.queries.end(), [&](const auto &query) {
                        return IrcEquals(query, target, server.case_mapping);
                    });
            if (server.saved && found == server.config.queries.end()) {
                server.config.queries.push_back(target);
                this->SaveServers();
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

    // Handle connection control before messages that require registration.
    bool connection_message = (message.command == "PING" && !message.params.empty()) ||
            (message.command == "PONG" && !server.ping_token.empty() && !message.params.empty() &&
                    message.params.back() == server.ping_token) ||
            (message.command == "433" && server.state == ConnectionState::Connecting) ||
            message.command == "CAP" ||
            (message.command == "AUTHENTICATE" && server.sasl_in_progress &&
                    !message.params.empty() && message.params[0] == "+") ||
            (message.command == "903" && server.sasl_in_progress) ||
            ((message.command == "902" || message.command == "904" || message.command == "905" ||
                    message.command == "906" || message.command == "907") && server.sasl_in_progress) ||
            message.command == "001";
    if (connection_message) {
        this->HandleConnectionMessage(server, message);
        return;
    }
    if (this->HandleBatchMessage(server, message)) {
        return;
    }

    // Complete a pending IRCv3 account-registration transaction.
    if (message.command == "REGISTER" && message.params.size() >= 3 &&
            this->registration_server_ == &server && this->registration_dialog_ != nullptr) {
        if (Lowercase(message.params[0]) == "success" &&
                server.registration_password.GetSize() != 0) {
            server.config.account = message.params[1];
            server.config.nickserv_always_on = server.registration_always_on;
            server.config.nickserv_auto_away = server.registration_auto_away;
            server.password = server.registration_password;
            if (server.saved) {
                this->SaveAuthenticationPassword(server);
                this->SaveServers();
            }
            this->ApplyNickServSettings(server);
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
    if (message.command == "322" && message.params.size() >= 4) {
        if (this->join_dialog_ != nullptr && this->join_dialog_server_ == &server) {
            this->join_dialog_->AddChannel(message.params[1], message.params[2], message.params[3]);
        }
        return;
    }
    if (message.command == "321" || message.command == "323") {
        return;
    }

    // Route person metadata notifications and WHO replies.
    bool user_state_message = (message.command == "ACCOUNT" && !message.params.empty()) ||
            message.command == "AWAY" ||
            (message.command == "CHGHOST" && message.params.size() >= 2) ||
            (message.command == "354" && message.params.size() >= 8 && message.params[1] == "152") ||
            (message.command == "352" && message.params.size() >= 7);
    if (user_state_message) {
        this->HandleUserStateMessage(server, message);
        return;
    }

    // Route channel membership and nickname changes.
    bool membership_message = (message.command == "JOIN" && !message.params.empty()) ||
            (message.command == "353" && message.params.size() >= 4) ||
            (message.command == "PART" && !message.params.empty()) ||
            (message.command == "KICK" && message.params.size() >= 2) ||
            message.command == "QUIT" ||
            (message.command == "NICK" && !message.params.empty());
    if (membership_message) {
        this->HandleMembershipMessage(server, message);
        return;
    }

    // Route topic and mode state updates.
    bool channel_state_message = (message.command == "332" && message.params.size() >= 3) ||
            (message.command == "331" && message.params.size() >= 2) ||
            (message.command == "TOPIC" && message.params.size() >= 2) ||
            message.command == "MODE" ||
            (message.command == "324" && message.params.size() >= 3) ||
            (message.command == "221" && message.params.size() >= 2);
    if (channel_state_message) {
        this->HandleChannelStateMessage(server, message);
        return;
    }

    // Route structured standard replies before generic numerics.
    if (((message.command == "FAIL" || message.command == "WARN" || message.command == "NOTE") &&
                message.params.size() >= 3) || message.command == "ACK") {
        this->HandleStandardReplyMessage(server, message);
        return;
    }

    // Route IRCv3 message features and presence notifications.
    bool modern_message = (message.command == "TAGMSG" && !message.params.empty()) ||
            (message.command == "REDACT" && message.params.size() >= 2) ||
            (message.command == "RENAME" && message.params.size() >= 2) ||
            ((message.command == "730" || message.command == "731") && !message.params.empty());
    if (modern_message) {
        this->HandleModernMessage(server, message);
        return;
    }
    if (this->HandleJoinErrorMessage(server, message)) {
        return;
    }

    // Render the server-owned WHOIS idle duration instead of its generic suffix.
    if (message.command == "317" && message.params.size() >= 3) {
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
    if ((message.command == "PRIVMSG" || message.command == "NOTICE") && message.params.size() >= 2) {
        this->HandleChatMessage(server, message);
        return;
    }

    // Show registration, MOTD, and error text in the server buffer.
    if (!message.command.empty() && std::isdigit(static_cast<unsigned char>(message.command[0])) &&
            !message.params.empty()) {
        this->Append(
                server,
                this->MessageFromIrc(
                        server, "", MessageType::Status, message, message.params.back()));
    } else if (message.command == "ERROR" && !message.params.empty()) {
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
