#include "ircclientframe_internal.h"

void IrcClientFrame::OnAddServer(wxCommandEvent &event) {
    // Save the accepted profile and password before connecting it.
    ServerDialog dialog(this, [this](
            wxWindow *parent,
            ServerConfig &config,
            wxSecretValue &password) {
        return this->RegisterAccount(parent, config, password);
    });
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }
    auto config = dialog.GetServer();
    auto server = this->AddServer(config, true);
    server->password = dialog.GetPassword();
    this->SaveAuthenticationPassword(*server);
    this->SaveServers();
    this->tree_->SelectItem(server->tree_item);
    this->Connect(*server);
}

void IrcClientFrame::OnConnectServer(wxCommandEvent &event) {
    auto server = this->SelectedServer();
    if (server != nullptr) {
        this->Connect(*server);
    }
}

void IrcClientFrame::OnEditServer(wxCommandEvent &event) {
    auto server = this->SelectedServer();
    if (server == nullptr || !server->saved) {
        return;
    }

    // Load an existing key-store secret only to represent its presence accurately.
    bool password_set = server->password.GetSize() != 0;
    if (!password_set && !server->config.account.empty()) {
        auto store = wxSecretStore::GetDefault();
        wxString username;
        if (store.IsOk() && store.Load(
                this->PasswordKey(server->config), username, server->password)) {
            password_set = true;
        }
    }

    ServerDialog dialog(this, server->config, password_set, [this](
            wxWindow *parent,
            ServerConfig &config,
            wxSecretValue &password) {
        return this->RegisterAccount(parent, config, password);
    });
    if (dialog.ShowModal() != wxID_OK) {
        return;
    }

    // Disconnect while retaining whether the user wanted this server online.
    bool reconnect = server->desired_connected;
    auto old_config = server->config;
    if (server->state != ConnectionState::Disconnected) {
        this->Disconnect(*server, "Disconnected to apply server changes.");
    }

    // Replace editable fields while preserving saved conversations.
    auto old_account = server->config.account;
    auto updated_config = dialog.GetServer();
    updated_config.channels = server->config.channels;
    updated_config.queries = server->config.queries;
    server->config = std::move(updated_config);

    // Retain the old password unless the dialog supplied one or changed accounts.
    auto password = dialog.GetPassword();
    if (password.GetSize() != 0) {
        server->password = password;
    } else if (server->config.account != old_account) {
        server->password = wxSecretValue();
    }

    // Move the secret-store entry when its identity changed.
    if (this->PasswordKey(old_config) != this->PasswordKey(server->config)) {
        this->DeleteAuthenticationPassword(old_config);
    }
    this->SaveAuthenticationPassword(*server);

    // Persist the profile and restore its previous connection intent.
    server->desired_connected = reconnect;
    this->UpdateServerLabel(*server);
    this->SaveServers();
    if (reconnect) {
        this->Connect(*server);
    }
}

bool IrcClientFrame::RegisterAccount(
            wxWindow *parent,
            ServerConfig &config,
            wxSecretValue &password) {
    // Keep temporary connection state address-stable while transport events arrive.
    auto *server = this->CreateServer(config, false);
    auto account = config.account.empty() ? config.nickname : config.account;
    bool registered = this->ShowAccountRegistration(parent, *server, account);
    if (registered) {
        config = server->config;
        password = server->password;
    }

    // Stop callbacks before releasing the temporary server state.
    server->desired_connected = false;
    server->reconnect_timer->Stop();
    server->delete_after_transport_shutdown = true;
    server->transport->ShutdownAfterPendingWrites();
    return registered;
}

bool IrcClientFrame::ShowAccountRegistration(
            wxWindow *parent,
            Server &server,
            const std::string &account) {
    // Preserve the working profile until account registration actually succeeds.
    auto old_config = server.config;
    auto old_password = server.password;
    AccountRegistrationDialog dialog(
            parent,
            server.config.host,
            server.config.port,
            server.config.nickname,
            account,
            server.config.verify_tls,
            [this, &server](
                    const std::string &host,
                    int port,
                    const std::string &nickname,
                    const std::string &account,
                    const std::string &email,
                    bool verify_tls,
                    const wxSecretValue &password,
                    bool always_on,
                    bool auto_away) {
                if (server.state != ConnectionState::Disconnected) {
                    this->Disconnect(server, "Restarting connection for account registration.");
                }

                // Connect anonymously over TLS using the dedicated dialog's values.
                server.config.host = host;
                server.config.port = port;
                server.config.nickname = nickname;
                server.config.account.clear();
                server.config.tls = true;
                server.config.verify_tls = verify_tls;
                server.password = wxSecretValue();
                server.registration_requested = true;
                server.registration_account = account;
                server.registration_email = email;
                server.registration_password = password;
                server.registration_always_on = always_on;
                server.registration_auto_away = auto_away;
                this->UpdateServerLabel(server);
                this->Connect(server);
            });
    this->registration_dialog_ = &dialog;
    this->registration_server_ = &server;
    auto result = dialog.ShowModal();
    this->registration_dialog_ = nullptr;
    this->registration_server_ = nullptr;
    server.registration_requested = false;
    server.registration_account.clear();
    server.registration_email.clear();
    server.registration_password = wxSecretValue();
    server.registration_always_on = false;
    server.registration_auto_away = false;

    // Keep the successful account, otherwise restore the profile that opened the dialog.
    if (result == wxID_OK) {
        if (server.saved && this->PasswordKey(old_config) != this->PasswordKey(server.config)) {
            this->DeleteAuthenticationPassword(old_config);
        }
        return true;
    }
    if (server.state != ConnectionState::Disconnected) {
        this->Disconnect(server, "Account registration cancelled.");
    }
    server.config = std::move(old_config);
    server.password = old_password;
    this->UpdateServerLabel(server);
    return false;
}

void IrcClientFrame::OnDisconnectServer(wxCommandEvent &event) {
    auto server = this->SelectedServer();
    if (server != nullptr) {
        this->Disconnect(*server, "Disconnected.");
    }
}

void IrcClientFrame::OnDeleteServer(wxCommandEvent &event) {
    auto server = this->SelectedServer();
    if (server == nullptr) {
        return;
    }

    wxMessageDialog dialog(
            this,
            "Delete server '" + wxString::FromUTF8(server->config.name) + "'?",
            "Delete Server",
            wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    if (dialog.ShowModal() != wxID_YES) {
        return;
    }

    // Close a native notification before its server destination disappears.
    if (this->notification_ != nullptr && this->notification_server_ == server) {
        this->notification_->Close();
        this->notification_.reset();
        this->notification_server_ = nullptr;
        this->notification_target_.clear();
    }

    // Disconnect and remove the complete server subtree.
    this->Disconnect(*server, "Disconnected.");
    this->DeleteAuthenticationPassword(server->config);
    this->tree_->Delete(server->tree_item);
    this->servers_.erase(
            std::remove_if(this->servers_.begin(), this->servers_.end(), [&](const auto &candidate) {
                return candidate.get() == server;
            }),
            this->servers_.end());
    this->SaveServers();
    this->ShowWelcome();
}

void IrcClientFrame::OnShowCertificate(wxCommandEvent &event) {
    // Require certificate details copied from an active TLS worker.
    auto server = this->SelectedServer();
    if (server == nullptr || !server->transport_connected || server->certificate_details.empty()) {
        wxMessageBox("Select a connected TLS server first.", "TLS Certificate",
                wxOK | wxICON_INFORMATION, this);
        return;
    }
    wxMessageBox(
            wxString::FromUTF8(server->certificate_details),
            "TLS Certificate",
            wxOK | wxICON_INFORMATION,
            this);
}

void IrcClientFrame::OnJoinChannel(wxCommandEvent &event) {
    // Require one selected, registered connection for LIST and JOIN.
    auto server = this->SelectedServer();
    if (server == nullptr || server->state != ConnectionState::Connected) {
        wxMessageBox("Select a connected server first.", "Join Channel",
                wxOK | wxICON_INFORMATION, this);
        return;
    }

    // Keep the modal dialog reachable from incoming LIST numerics.
    JoinChannelDialog dialog(this, server->config.name, [this, server]() {
        this->SendLabeled(*server, "LIST");
    });
    this->join_dialog_ = &dialog;
    this->join_dialog_server_ = server;
    auto result = dialog.ShowModal();
    this->join_dialog_ = nullptr;
    this->join_dialog_server_ = nullptr;
    if (result == wxID_OK) {
        this->Join(*server, dialog.GetChannel());
    }
}

void IrcClientFrame::OnViewTopic(wxCommandEvent &event) {
    // Find the channel represented by the enabled topic controls.
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->target.empty()) {
        return;
    }
    auto buffer = this->FindBuffer(*selected->server, selected->target);
    if (buffer == nullptr || buffer->kind != BufferKind::Channel) {
        return;
    }

    // Show the complete topic in a selectable, word-wrapped native control.
    wxDialog dialog(
            this,
            wxID_ANY,
            "Channel Topic",
            wxDefaultPosition,
            wxDefaultSize,
            wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto *content = new wxBoxSizer(wxVERTICAL);
    content->Add(new wxStaticText(
            &dialog, wxID_ANY, "Topic for " + wxString::FromUTF8(selected->target) + ":"),
            0, wxLEFT | wxRIGHT | wxTOP, 12);
    auto *topic = new wxTextCtrl(
            &dialog,
            wxID_ANY,
            wxString::FromUTF8(buffer->topic.empty() ? "No topic is set." : buffer->topic),
            wxDefaultPosition,
            wxSize(520, 160),
            wxTE_MULTILINE | wxTE_READONLY | wxTE_WORDWRAP);
    content->Add(topic, 1, wxEXPAND | wxALL, 12);
    content->Add(dialog.CreateSeparatedButtonSizer(wxOK), 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    dialog.SetSizerAndFit(content);
    dialog.SetMinSize(dialog.GetSize());
    dialog.CentreOnParent();
    dialog.ShowModal();
}

void IrcClientFrame::OnChangeTopic(wxCommandEvent &event) {
    // Require the joined channel represented by the enabled topic button.
    auto selected = this->SelectedItem();
    if (selected == nullptr || selected->target.empty()) {
        return;
    }
    auto buffer = this->FindBuffer(*selected->server, selected->target);
    if (buffer == nullptr || buffer->kind != BufferKind::Channel ||
            selected->server->state != ConnectionState::Connected ||
            buffer->channel_state != ChannelState::Joined) {
        return;
    }

    // Send an empty trailing parameter when the user clears the topic.
    wxTextEntryDialog dialog(
            this,
            "Enter a new topic for " + wxString::FromUTF8(selected->target) +
                    ". Leave it blank to clear the topic.",
            "Change Topic",
            wxString::FromUTF8(buffer->topic));
    if (dialog.ShowModal() == wxID_OK) {
        this->SendLabeled(*selected->server,
                "TOPIC " + selected->target + " :" +
                        dialog.GetValue().ToStdString(wxMBConvUTF8()));
    }
}

void IrcClientFrame::OnProtocolTrace(wxCommandEvent &event) {
    auto server = this->SelectedServer();
    if (server != nullptr) {
        this->ShowProtocolTrace(*server);
    }
}

void IrcClientFrame::AppendProtocolTraceLine(
        TranscriptTextCtrl &output,
        const ProtocolTraceEntry &entry) {
    // Use high-contrast direction colors appropriate for the current system theme.
    bool dark_background = output.GetBackgroundColour().GetLuminance() < 0.5;
    auto incoming = dark_background ? wxColour(102, 194, 255) : wxColour(0, 80, 150);
    auto outgoing = dark_background ? wxColour(126, 231, 135) : wxColour(22, 124, 46);
    wxTextAttr style;
    style.SetFontFamily(wxFONTFAMILY_TELETYPE);
    style.SetTextColour(entry.incoming ? incoming : outgoing);
    output.SetDefaultStyle(style);
    output.AppendTextFollowing(wxString::FromUTF8(
            "[" + entry.timestamp + "] " + (entry.incoming ? "S -> C  " : "C -> S  ") +
            entry.line + "\n"));
}

void IrcClientFrame::ShowProtocolTrace(Server &server) {
    // Reuse the server's existing modeless trace window when it is already open.
    if (server.protocol_trace_window) {
        server.protocol_trace_window->Raise();
        server.protocol_trace_window->SetFocus();
        return;
    }

    // Build a resizable, monospaced transcript window for this server.
    auto *window = new wxFrame(
            this,
            wxID_ANY,
            wxString::FromUTF8(server.config.name) + " - Protocol Trace",
            wxDefaultPosition,
            wxSize(900, 500));
    auto *output = new TranscriptTextCtrl(
            window,
            wxID_ANY,
            "",
            wxDefaultPosition,
            wxDefaultSize,
            wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2);
    output->SetFont(wxFontInfo().Family(wxFONTFAMILY_TELETYPE));
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(output, 1, wxEXPAND);
    window->SetSizer(sizer);
    window->Bind(wxEVT_CHAR_HOOK, [window](wxKeyEvent &event) {
        if (event.GetKeyCode() == WXK_ESCAPE) {
            window->Close();
            return;
        }
        event.Skip();
    });

    // Populate retained history and continue appending while the window remains open.
    server.protocol_trace_window = window;
    server.protocol_trace_output = output;
    for (auto &entry : server.protocol_trace) {
        this->AppendProtocolTraceLine(*output, entry);
    }
    output->SetInsertionPointEnd();
    window->Show();
}

void IrcClientFrame::CloseBuffer(Server &server, const std::string &target) {
    // Part an active channel before removing its local state.
    auto buffer = this->FindBuffer(server, target);
    if (buffer == nullptr) {
        return;
    }
    if (buffer->kind == BufferKind::Channel && buffer->channel_state == ChannelState::Joined) {
        this->SendLabeled(server, "PART " + target + " :Closed");
    }

    // Remove the target from configured and automatically discovered lists.
    auto remove_target = [&](std::vector<std::string> &targets) {
        auto old_size = targets.size();
        targets.erase(std::remove_if(targets.begin(), targets.end(), [&](const auto &saved) {
            return IrcEquals(saved, target, server.case_mapping);
        }), targets.end());
        return targets.size() != old_size;
    };
    bool profile_changed = remove_target(server.config.channels);
    profile_changed = remove_target(server.config.queries) || profile_changed;
    bool runtime_changed = remove_target(server.discovered_queries);

    // Remove transient state, persist, and select the parent server.
    this->CloseNotification(server, target);
    auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
        return IrcEquals(entry.first, target, server.case_mapping);
    });
    server.buffers.erase(found);
    this->RebuildMessageIndex(server);
    if (profile_changed) {
        this->SaveServers();
    }
    if (runtime_changed) {
        this->SaveDiscoveredQueries(server);
    }
    this->RebuildTree();
    this->tree_->SelectItem(server.tree_item);
}

void IrcClientFrame::MoveBuffer(Server &server, const std::string &target, int direction) {
    // Locate the buffer in its corresponding persistent order.
    auto buffer = this->FindBuffer(server, target);
    if (buffer == nullptr) {
        return;
    }
    auto &targets = buffer->kind == BufferKind::Channel ? server.config.channels : server.config.queries;
    auto found = std::find_if(targets.begin(), targets.end(), [&](const auto &saved) {
        return IrcEquals(saved, target, server.case_mapping);
    });
    if (found == targets.end()) {
        return;
    }

    // Swap only valid adjacent positions, then rebuild the tree.
    auto position = std::distance(targets.begin(), found);
    auto destination = position + direction;
    if (destination < 0 || destination >= static_cast<long>(targets.size())) {
        return;
    }
    std::iter_swap(found, targets.begin() + destination);
    this->SaveServers();
    this->RebuildTree();
}

void IrcClientFrame::OnPeopleMenu(wxContextMenuEvent &event) {
    // Resolve the selected row through the people currently displayed by the view.
    auto server = this->SelectedServer();
    auto selected = this->SelectedItem();
    auto selection = this->people_->GetSelection();
    if (server == nullptr || selected == nullptr || selection == wxNOT_FOUND) {
        return;
    }
    auto buffer = this->FindBuffer(*server, selected->target);
    if (buffer == nullptr || static_cast<size_t>(selection) >= this->displayed_people_.size()) {
        return;
    }
    auto person = this->displayed_people_[selection];

    // Offer messaging only when it would open a different conversation.
    wxMenu menu;
    bool is_self = IrcEquals(person.nick, server->config.nickname, server->case_mapping);
    if (buffer->kind == BufferKind::Channel && !is_self) {
        auto message_id = menu.Append(wxID_ANY, "Message")->GetId();
        menu.Bind(wxEVT_MENU, [this, server, person](wxCommandEvent &event) {
            this->Query(*server, person.nick);
        }, message_id);
    }

    // Show cached identity immediately and refresh it when connected.
    auto information_id = menu.Append(wxID_ANY, "User Information...")->GetId();
    menu.Bind(wxEVT_MENU, [this, server, person](wxCommandEvent &event) {
        bool connected = server->state == ConnectionState::Connected;
        UserInformationDialog dialog(this, person, connected);
        this->user_information_dialog_ = &dialog;
        this->user_information_server_ = server;
        this->user_information_nick_ = person.nick;
        if (connected) {
            this->SendLabeled(*server, "WHOIS " + person.nick);
        }
        dialog.ShowModal();
        this->user_information_dialog_ = nullptr;
        this->user_information_server_ = nullptr;
        this->user_information_nick_.clear();
    }, information_id);

    // Offer Kick only for another person in a selected channel.
    if (buffer->kind == BufferKind::Channel && !is_self) {
        auto kick_id = menu.Append(wxID_ANY, "Kick")->GetId();
        auto channel = selected->target;
        menu.Bind(wxEVT_MENU, [this, server, channel, person](wxCommandEvent &event) {
            this->SendLabeled(*server, "KICK " + channel + " " + person.nick);
        }, kick_id);
    }
    this->PopupMenu(&menu);
}

bool IrcClientFrame::HandleUserInformationReply(Server &server, const IrcMessage &message) {
    // Route only replies for the server and nickname owned by the active dialog.
    if (this->user_information_dialog_ == nullptr || this->user_information_server_ != &server ||
            message.params.size() < 2 ||
            !IrcEquals(message.params[1], this->user_information_nick_, server.case_mapping)) {
        return false;
    }
    return this->user_information_dialog_->HandleWhoisReply(message);
}

void IrcClientFrame::OnTreeMenu(wxTreeEvent &event) {
    // Select the clicked tree item before deriving its context.
    if (!event.GetItem().IsOk()) {
        return;
    }
    this->tree_->SelectItem(event.GetItem());
    auto server = this->SelectedServer();
    if (server == nullptr) {
        return;
    }

    // Build channel or query actions for a child buffer.
    auto selected = this->SelectedItem();
    if (selected != nullptr && !selected->target.empty()) {
        auto buffer = this->FindBuffer(*server, selected->target);
        if (buffer == nullptr) {
            return;
        }
        auto target = selected->target;
        wxMenu menu;
        if (buffer->kind == BufferKind::Channel) {
            if (buffer->desired_joined) {
                auto part_id = menu.Append(wxID_ANY, "Part")->GetId();
                menu.Bind(wxEVT_MENU, [this, server, target](wxCommandEvent &event) {
                    auto buffer = this->FindBuffer(*server, target);
                    if (buffer != nullptr) {
                        buffer->desired_joined = false;
                        buffer->channel_state = ChannelState::Parted;
                        buffer->people.clear();
                        if (server->state == ConnectionState::Connected) {
                            this->SendLabeled(*server, "PART " + target);
                        }
                        this->UpdateBufferLabel(*server, target, *buffer);
                        this->SaveServers();
                    }
                }, part_id);
            } else {
                auto rejoin_id = menu.Append(wxID_ANY, "Rejoin")->GetId();
                menu.Bind(wxEVT_MENU, [this, server, target](wxCommandEvent &event) {
                    this->Join(*server, target);
                }, rejoin_id);
            }
            menu.AppendSeparator();
        }
        auto close_id = menu.Append(wxID_ANY, "Close")->GetId();
        menu.AppendSeparator();
        auto up_id = menu.Append(wxID_ANY, "Move Up")->GetId();
        auto down_id = menu.Append(wxID_ANY, "Move Down")->GetId();
        menu.Bind(wxEVT_MENU, [this, server, target](wxCommandEvent &event) {
            this->CloseBuffer(*server, target);
        }, close_id);
        menu.Bind(wxEVT_MENU, [this, server, target](wxCommandEvent &event) {
            this->MoveBuffer(*server, target, -1);
        }, up_id);
        menu.Bind(wxEVT_MENU, [this, server, target](wxCommandEvent &event) {
            this->MoveBuffer(*server, target, 1);
        }, down_id);
        this->PopupMenu(&menu);
        return;
    }

    // Build connection and profile actions for a server root.
    wxMenu menu;
    menu.Append(ID_EditServer, "Edit Server...");
    menu.AppendSeparator();
    menu.Append(ID_ConnectServer, "Connect");
    menu.Append(ID_DisconnectServer, "Disconnect");
    menu.Append(ID_JoinChannel, "Join Channel...");
    menu.AppendSeparator();
    menu.Append(ID_ProtocolTrace, "Protocol Trace...");
    menu.AppendSeparator();
    menu.Append(ID_DeleteServer, "Delete Server...");
    menu.Enable(ID_EditServer, server->saved);
    menu.Enable(ID_ConnectServer, server->state == ConnectionState::Disconnected);
    menu.Enable(ID_DisconnectServer, server->state != ConnectionState::Disconnected);
    this->PopupMenu(&menu);
}

void IrcClientFrame::OnSettings(wxCommandEvent &event) {
    auto *editor = new wxPreferencesEditor;
    editor->AddPage(new SettingsPage(
            this->config_,
            this->local_history_.Root().u8string(),
            [this]() {
                this->ApplyMessagePreferences();
            }));
    editor->Show(this);
}

void IrcClientFrame::OnIgnoreRules(wxCommandEvent &event) {
    // Build the rule list and a compact textual description for each entry.
    wxDialog dialog(this, wxID_ANY, "Ignore Rules", wxDefaultPosition, wxSize(720, 400),
            wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *rules = new wxListBox(&dialog, wxID_ANY);
    auto refresh = [&]() {
        rules->Clear();
        for (auto &rule : this->ignore_rules_) {
            auto description = rule.type + ": " +
                    (!rule.nick.empty() ? "nick=" + rule.nick + " " : "") +
                    (!rule.account.empty() ? "account=" + rule.account + " " : "") +
                    (!rule.hostmask.empty() ? "host=" + rule.hostmask + " " : "") +
                    (!rule.target.empty() ? "target=" + rule.target + " " : "") +
                    (!rule.network.empty() ? "network=" + rule.network + " " : "") +
                    (!rule.text.empty() ? (rule.regular_expression ? "regex=" : "text=") + rule.text : "");
            rules->Append(wxString::FromUTF8(description));
        }
    };
    refresh();
    sizer->Add(rules, 1, wxEXPAND | wxALL, 10);

    // Add list-management and close controls.
    auto *buttons = new wxBoxSizer(wxHORIZONTAL);
    auto *add = new wxButton(&dialog, wxID_ADD);
    auto *remove = new wxButton(&dialog, wxID_REMOVE);
    buttons->Add(add, 0, wxRIGHT, 6);
    buttons->Add(remove);
    buttons->AddStretchSpacer();
    buttons->Add(new wxButton(&dialog, wxID_CLOSE));
    sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
    dialog.SetSizer(sizer);

    // Collect all predicates for a new structured ignore rule.
    add->Bind(wxEVT_BUTTON, [this, &dialog, &refresh](wxCommandEvent &event) {
        wxDialog rule_dialog(&dialog, wxID_ANY, "Add Ignore Rule");
        auto *rule_sizer = new wxBoxSizer(wxVERTICAL);
        auto *fields = new wxFlexGridSizer(2, 5, 8);
        fields->AddGrowableCol(1);
        auto add_field = [&](const wxString &label) {
            fields->Add(new wxStaticText(&rule_dialog, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
            auto *field = new wxTextCtrl(&rule_dialog, wxID_ANY);
            fields->Add(field, 1, wxEXPAND);
            return field;
        };
        auto *network = add_field("Network pattern");
        auto *target = add_field("Channel or query pattern");
        auto *nick = add_field("Nick pattern");
        auto *account = add_field("Account pattern");
        auto *hostmask = add_field("Hostmask pattern");
        fields->Add(new wxStaticText(&rule_dialog, wxID_ANY, "Message type"), 0, wxALIGN_CENTER_VERTICAL);
        auto *type = new wxChoice(&rule_dialog, wxID_ANY);
        for (auto value : {"all", "chat", "notice", "action", "join", "part", "status", "error"}) {
            type->Append(value);
        }
        type->SetSelection(0);
        fields->Add(type, 1, wxEXPAND);
        auto *text = add_field("Text or regular expression");
        fields->Add(new wxStaticText(&rule_dialog, wxID_ANY, "Duration in minutes (0 = permanent)"),
                0, wxALIGN_CENTER_VERTICAL);
        auto *duration = new wxSpinCtrl(&rule_dialog, wxID_ANY);
        duration->SetRange(0, 525600);
        fields->Add(duration, 1, wxEXPAND);
        rule_sizer->Add(fields, 0, wxEXPAND | wxALL, 10);
        auto *regular_expression = new wxCheckBox(&rule_dialog, wxID_ANY, "Treat text as a regular expression");
        rule_sizer->Add(regular_expression, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);
        rule_sizer->Add(rule_dialog.CreateSeparatedButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, 10);
        rule_dialog.SetSizerAndFit(rule_sizer);

        // Validate the optional expression and require one useful predicate.
        if (rule_dialog.ShowModal() != wxID_OK) {
            return;
        }
        if (regular_expression->GetValue() && !text->GetValue().empty()) {
            try {
                std::regex expression(text->GetValue().ToStdString(wxMBConvUTF8()));
            } catch (const std::regex_error &) {
                wxMessageBox("The regular expression is invalid.", "Ignore Rule", wxOK | wxICON_ERROR,
                        &rule_dialog);
                return;
            }
        }
        if (network->GetValue().empty() && target->GetValue().empty() && nick->GetValue().empty() &&
                account->GetValue().empty() && hostmask->GetValue().empty() && text->GetValue().empty() &&
                type->GetStringSelection() == "all") {
            wxMessageBox("Enter at least one matching condition.", "Ignore Rule", wxOK | wxICON_ERROR,
                    &rule_dialog);
            return;
        }

        // Store the accepted rule and refresh its description.
        IgnoreRule rule;
        rule.network = network->GetValue().ToStdString(wxMBConvUTF8());
        rule.target = target->GetValue().ToStdString(wxMBConvUTF8());
        rule.nick = nick->GetValue().ToStdString(wxMBConvUTF8());
        rule.account = account->GetValue().ToStdString(wxMBConvUTF8());
        rule.hostmask = hostmask->GetValue().ToStdString(wxMBConvUTF8());
        rule.type = type->GetStringSelection().ToStdString(wxMBConvUTF8());
        rule.text = text->GetValue().ToStdString(wxMBConvUTF8());
        rule.regular_expression = regular_expression->GetValue();
        rule.expires = duration->GetValue() == 0 ? 0 :
                std::time(nullptr) + duration->GetValue() * 60;
        this->ignore_rules_.push_back(std::move(rule));
        refresh();
    });

    // Remove only the currently selected rule.
    remove->Bind(wxEVT_BUTTON, [this, rules, &refresh](wxCommandEvent &event) {
        auto selection = rules->GetSelection();
        if (selection != wxNOT_FOUND) {
            this->ignore_rules_.erase(this->ignore_rules_.begin() + selection);
            refresh();
        }
    });
    dialog.Bind(wxEVT_BUTTON, [&dialog](wxCommandEvent &event) { dialog.EndModal(wxID_OK); }, wxID_CLOSE);
    dialog.ShowModal();

    // Apply the saved rules to retained transcripts and unread state.
    this->SaveIgnoreRules();
    for (auto &server : this->servers_) {
        server->messages.erase(std::remove_if(server->messages.begin(), server->messages.end(),
                [&](const auto &message) { return this->ShouldIgnore(*server, message); }), server->messages.end());
        for (auto &entry : server->buffers) {
            auto &messages = entry.second.messages;
            messages.erase(std::remove_if(messages.begin(), messages.end(),
                    [&](const auto &message) { return this->ShouldIgnore(*server, message); }), messages.end());
            entry.second.view_initialized = false;
            entry.second.read_marker.reset();
            this->RecalculateUnread(*server, entry.first, entry.second);
        }
        this->RebuildMessageIndex(*server);
    }
    this->DisplaySelection();
}

void IrcClientFrame::StartBufferSearch(int direction) {
    if (this->SelectedItem() == nullptr) {
        return;
    }

    // Start a new search in the current server or conversation buffer.
    wxTextEntryDialog dialog(this, "Find text in the current buffer:", "Find in Buffer");
    if (dialog.ShowModal() == wxID_OK && !dialog.GetValue().empty()) {
        auto selected = this->SelectedItem();
        this->search_query_ = dialog.GetValue().ToStdString(wxMBConvUTF8());
        this->search_server_id_ = selected->server->id;
        this->search_target_ = selected->target;
        this->search_message_index_.reset();
        this->search_anchor_.reset();
        this->search_waiting_direction_ = 0;
        this->search_fetched_range_.clear();
        this->FindBufferMatch(direction);
    }
}

void IrcClientFrame::FindBufferMatch(int direction) {
    auto selected = this->SelectedItem();
    if (selected == nullptr || this->search_query_.empty()) {
        return;
    }

    // Restart from the appropriate edge after changing buffers.
    if (selected->server->id != this->search_server_id_ ||
            !IrcEquals(selected->target, this->search_target_, selected->server->case_mapping)) {
        this->search_server_id_ = selected->server->id;
        this->search_target_ = selected->target;
        this->search_message_index_.reset();
        this->search_fetched_range_.clear();
    }
    this->search_waiting_direction_ = 0;
    this->search_anchor_.reset();

    auto buffer = selected->target.empty() ? nullptr :
            this->FindBuffer(*selected->server, selected->target);
    auto &messages = buffer == nullptr ? selected->server->messages : buffer->messages;
    auto first = buffer == nullptr && messages.size() > 2000 ? messages.size() - 2000 : 0;
    auto needle = wxString::FromUTF8(this->search_query_).Lower();
    if (this->search_message_index_.has_value() && *this->search_message_index_ >= messages.size()) {
        this->search_message_index_.reset();
    }

    // Search the retained structured messages in the requested direction.
    std::optional<size_t> match;
    if (direction > 0) {
        auto start = this->search_message_index_.has_value() ?
                *this->search_message_index_ + 1 : first;
        for (size_t i = std::max(start, first); i < messages.size(); ++i) {
            if (!this->ShouldHideMessage(*selected->server, messages[i]) &&
                    wxString::FromUTF8(FormatBufferMessage(messages[i])).Lower().find(needle) !=
                            wxString::npos) {
                match = i;
                break;
            }
        }
    } else {
        auto start = this->search_message_index_.value_or(messages.size());
        for (size_t i = std::min(start, messages.size()); i > first; --i) {
            if (!this->ShouldHideMessage(*selected->server, messages[i - 1]) &&
                    wxString::FromUTF8(FormatBufferMessage(messages[i - 1])).Lower().find(needle) !=
                            wxString::npos) {
                match = i - 1;
                break;
            }
        }
    }

    // Rewindow around the structured match and let the renderer reveal its exact text range.
    if (match.has_value()) {
        this->search_message_index_ = match;
        this->search_reveal_pending_ = true;
        if (buffer != nullptr) {
            buffer->view_start = *match > 1000 ? *match - 1000 : 0;
            buffer->view_end = std::min(buffer->view_start + 2000, buffer->messages.size());
            buffer->view_scroll = 0;
            buffer->view_initialized = true;
            buffer->view_follow_bottom = false;
            buffer->view_anchor = match;
            buffer->view_anchor_at_bottom = false;
        }
        this->DisplaySelection();
        return;
    }

    // Offer to extend a conversation search beyond locally retained history.
    bool can_fetch = buffer != nullptr && selected->server->state == ConnectionState::Connected &&
            this->CanRequestHistory(*selected->server) && !buffer->history_loading &&
            (direction < 0 ? !buffer->history_complete : !buffer->newer_history_complete);
    auto direction_name = direction < 0 ? "earlier" : "later";
    wxString fetch_prompt = "No " + wxString(direction_name) +
            " match was found in loaded history.";
    if (!this->search_fetched_range_.empty()) {
        fetch_prompt += "\n\nThe last fetch returned history from " +
                wxString::FromUTF8(this->search_fetched_range_) + ".";
    }
    fetch_prompt += "\n\nFetch more from the server and continue?";
    if (can_fetch && wxMessageBox(
            fetch_prompt,
            "Find", wxYES_NO | wxICON_QUESTION, this) == wxYES) {
        if (this->search_message_index_.has_value()) {
            this->search_anchor_ = messages[*this->search_message_index_];
        } else if (!messages.empty()) {
            this->search_anchor_ = direction < 0 ? messages.front() : messages.back();
        }
        this->search_waiting_direction_ = direction;
        if (direction < 0) {
            this->RequestOlderHistory(*selected->server, selected->target);
        } else {
            this->RequestNewerHistory(*selected->server, selected->target);
        }
        if (!buffer->history_loading) {
            this->search_waiting_direction_ = 0;
            this->search_anchor_.reset();
        }
        return;
    }

    wxMessageBox(
            "No " + wxString(direction_name) + " matching message was found.",
            "Find", wxOK | wxICON_INFORMATION, this);
}

void IrcClientFrame::ContinueBufferSearchAfterHistory(
        Server &server,
        const std::string &target,
        const std::string &oldest_timestamp,
        const std::string &newest_timestamp) {
    if (this->search_waiting_direction_ == 0 || server.id != this->search_server_id_ ||
            !IrcEquals(target, this->search_target_, server.case_mapping)) {
        return;
    }
    auto buffer = this->FindBuffer(server, target);
    if (buffer == nullptr) {
        return;
    }

    // Relocate the pre-fetch edge so only newly fetched messages are searched next.
    this->search_message_index_.reset();
    if (this->search_anchor_.has_value()) {
        for (size_t i = 0; i < buffer->messages.size(); ++i) {
            auto &message = buffer->messages[i];
            bool same_message = !this->search_anchor_->message_id.empty() ?
                    message.message_id == this->search_anchor_->message_id :
                    message.timestamp == this->search_anchor_->timestamp &&
                            message.sender == this->search_anchor_->sender &&
                            message.type == this->search_anchor_->type &&
                            message.text == this->search_anchor_->text;
            if (same_message) {
                this->search_message_index_ = i;
                break;
            }
        }
    }
    auto direction = this->search_waiting_direction_;
    this->search_waiting_direction_ = 0;
    this->search_anchor_.reset();
    this->search_fetched_range_ = oldest_timestamp.empty() ? std::string() :
            oldest_timestamp + " through " + newest_timestamp;
    this->FindBufferMatch(direction);
}

void IrcClientFrame::OnFindBuffer(wxCommandEvent &event) {
    this->StartBufferSearch(1);
}

void IrcClientFrame::OnFindNext(wxCommandEvent &event) {
    if (this->search_query_.empty()) {
        this->StartBufferSearch(1);
    } else {
        this->FindBufferMatch(1);
    }
}

void IrcClientFrame::OnFindPrevious(wxCommandEvent &event) {
    if (this->search_query_.empty()) {
        this->StartBufferSearch(-1);
    } else {
        this->FindBufferMatch(-1);
    }
}

void IrcClientFrame::OnFindAllBuffers(wxCommandEvent &event) {
    // Collect the case-insensitive query before scanning stored messages.
    wxTextEntryDialog query_dialog(this, "Find text in all buffers:", "Find All Buffers");
    if (query_dialog.ShowModal() != wxID_OK || query_dialog.GetValue().empty()) {
        return;
    }
    auto needle = query_dialog.GetValue().Lower();

    struct SearchResult {
        Server *server;
        std::string target;
        wxString line;
        size_t message_index;
    };
    std::vector<SearchResult> results;
    wxArrayString choices;

    // Add visible matching messages with their server and buffer context.
    auto add_messages = [&](Server &server, const std::string &target,
                                const std::vector<BufferMessage> &messages) {
        for (size_t i = 0; i < messages.size(); ++i) {
            auto &message = messages[i];
            if (this->ShouldHideMessage(server, message)) {
                continue;
            }
            auto line = wxString::FromUTF8(FormatBufferMessage(message));
            if (line.Lower().find(needle) == wxString::npos) {
                continue;
            }
            auto location = target.empty() ? server.config.name : server.config.name + " / " + target;
            choices.Add(wxString::FromUTF8(location) + ": " + line);
            results.push_back({&server, target, line, i});
        }
    };

    // Search the server transcript and every conversation buffer.
    for (auto &server : this->servers_) {
        add_messages(*server, "", server->messages);
        for (auto &entry : server->buffers) {
            add_messages(*server, entry.first, entry.second.messages);
        }
    }
    if (results.empty()) {
        wxMessageBox("No matching message was found.", "Find All Buffers", wxOK | wxICON_INFORMATION, this);
        return;
    }

    // Let the user choose one match, then navigate to its buffer.
    wxSingleChoiceDialog results_dialog(this, "Select a matching message:", "Find All Buffers", choices);
    if (results_dialog.ShowModal() != wxID_OK) {
        return;
    }
    auto &result = results[results_dialog.GetSelection()];
    this->buffer_filter_->SetValue("");
    if (result.target.empty()) {
        this->tree_->SelectItem(result.server->tree_item);
    } else {
        auto buffer = this->FindBuffer(*result.server, result.target);
        if (buffer != nullptr) {
            buffer->view_start = result.message_index > 1000 ? result.message_index - 1000 : 0;
            buffer->view_end = std::min(buffer->view_start + 2000, buffer->messages.size());
            buffer->view_scroll = 0;
            buffer->view_initialized = true;
            buffer->view_follow_bottom = false;
            buffer->view_anchor = result.message_index;
            buffer->view_anchor_at_bottom = false;
            this->tree_->SelectItem(this->BufferTreeItem(*result.server, result.target));
        }
    }
    this->DisplaySelection();

    // Select the exact rendered line after tree navigation redraws the buffer.
    auto position = this->chat_output_->GetValue().find(result.line);
    if (position != wxString::npos) {
        this->chat_output_->SetSelection(position, position + result.line.size());
        this->chat_output_->ShowPosition(position);
        this->chat_output_->SetFocus();
    }
}

void IrcClientFrame::OnShowLicenses(wxCommandEvent &event) {
    // Show the bundled license text in a resizable read-only dialog.
    wxDialog dialog(
            this,
            wxID_ANY,
            "Licenses",
            wxDefaultPosition,
            wxSize(640, 480),
            wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);

    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *text = new wxTextCtrl(
            &dialog,
            wxID_ANY,
            wxString::FromUTF8(kLicensesText),
            wxDefaultPosition,
            wxDefaultSize,
            wxTE_MULTILINE | wxTE_READONLY | wxBORDER_NONE);
    text->SetMinSize(wxSize(600, 440));
    sizer->Add(text, 1, wxEXPAND | wxALL, 10);
    dialog.SetSizer(sizer);
    dialog.CentreOnParent();
    dialog.ShowModal();
}

void IrcClientFrame::ShowCommands() {
    wxMessageDialog dialog(
            this,
            "/connect host[:port]  Connect to an unsaved server\n"
            "/join #channel       Join a channel on the selected server\n"
            "/query nickname      Open a direct message on the selected server\n"
            "/part [channel] [reason]\n"
            "/nick nickname\n"
            "/msg target message\n"
            "/reply message-id message\n"
            "/react message-id reaction\n"
            "/redact message-id [reason]\n"
            "/rename #new-channel [reason]\n"
            "/monitor nickname     Watch a nickname (/unmonitor removes it)\n"
            "/me action           Send an action to the selected conversation\n"
            "/notice target message\n"
            "/topic [channel] [topic]\n"
            "/kick nickname [reason]\n"
            "/mode [target] [modes]\n"
            "/whois nickname\n"
            "/away [message]\n"
            "/quit [reason]\n"
            "/raw IRC command     Send an IRC command verbatim (/quote also works)\n"
            "/disconnect          Disconnect the selected server\n"
            "/help                Show this dialog\n"
            "\n"
            "Enter                Connect a selected disconnected server\n"
            "Ctrl+D               Disconnect the selected server",
            "IRC Commands",
            wxOK | wxICON_INFORMATION);
    dialog.ShowModal();
}

void IrcClientFrame::OnShowCommands(wxCommandEvent &event) {
    this->ShowCommands();
}

void IrcClientFrame::OnAbout(wxCommandEvent &event) {
    // Populate native application identity and authorship fields.
    wxAboutDialogInfo info;
    info.SetName("IRC Client");
    info.SetVersion("1.0.0");
    info.SetDescription("IRCv3 desktop client.");
    info.AddDeveloper("Allan Riordan Boll");

    // Reuse the frame icon, with a platform resource fallback.
    auto icon = this->GetIcon();
    if (!icon.IsOk()) {
#if defined(__WXMSW__)
        icon.LoadFile("appicon", wxBITMAP_TYPE_ICO_RESOURCE);
#else
        icon.CopyFromBitmap(wxBitmap(appicon));
#endif
    }
    if (icon.IsOk()) {
        info.SetIcon(icon);
    }

    wxAboutBox(info, this);
}
