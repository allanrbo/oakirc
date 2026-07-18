#include "ircclientframe_internal.h"

void IrcClientFrame::ConnectionFailed(Server &server, const wxString &message) {
    bool registering = this->registration_dialog_ != nullptr && this->registration_server_ == &server;

    // Discard an incomplete discovery checkpoint before tearing down the transport.
    server.history_checkpoint_candidate.clear();
    server.history_targets_lower.clear();
    server.history_targets_deadline = std::chrono::steady_clock::time_point();
    this->MarkPendingEchoesUnconfirmed(server);
    server.transport->Disconnect(++server.transport_generation);

    // Publish the disconnected state and arrange another attempt.
    server.state = ConnectionState::Disconnected;
    server.transport_connected = false;
    server.certificate_details.clear();
    if (registering) {
        server.desired_connected = false;
        server.registration_requested = false;
    }
    this->UpdateServerLabel(server);
    this->SetChannelsOffline(server);
    this->Append(server, "", message);
    if (registering) {
        this->registration_dialog_->RegistrationFailed(message);
        return;
    }
    this->ScheduleReconnect(server);
}

void IrcClientFrame::RegisterWithIrc(Server &server) {
    this->Append(server, "", "Socket connected. Registering with IRC...");
    server.connection_stage = "IRC registration";
    server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    this->Send(server, "CAP LS 302");
    this->Send(server, "NICK " + server.config.nickname);
    this->Send(server, "USER " + server.config.nickname + " 0 * :" + server.config.nickname);
}

void IrcClientFrame::SendNickServSetting(Server &server, const std::string &name) {
    // Apply one selected Ergo setting immediately using the new account password.
    auto command = "PRIVMSG NickServ :SET " + name + " true ";
    auto password_start = command.size();
    command.append(
            static_cast<const char *>(server.password.GetData()),
            server.password.GetSize());
    this->Send(server, command);
    wxSecretValue::Wipe(command.size() - password_start, command.data() + password_start);
}

wxString IrcClientFrame::PasswordKey(const ServerConfig &server) const {
    wxString key = "ircclient/";
    key += wxString::FromUTF8(this->config_path_) + "/";
    return key + wxString::FromUTF8(server.host) + ":" + std::to_string(server.port) + "/" +
            wxString::FromUTF8(server.account);
}

bool IrcClientFrame::SaveAuthenticationPassword(Server &server) {
    if (server.config.account.empty() || server.password.GetSize() == 0) {
        return true;
    }
    auto store = wxSecretStore::GetDefault();
    wxString error;
    if (!store.IsOk(&error)) {
        wxMessageBox(
                "The account password could not be stored in the OS keyring. " + error,
                "Password Not Saved",
                wxOK | wxICON_ERROR,
                this);
        return false;
    }
    if (!store.Save(
                this->PasswordKey(server.config),
                wxString::FromUTF8(server.config.account),
                server.password)) {
        wxMessageBox(
                "The OS keyring rejected the account password. You will be prompted again next time.",
                "Password Not Saved",
                wxOK | wxICON_ERROR,
                this);
        return false;
    }
    return true;
}

bool IrcClientFrame::DeleteAuthenticationPassword(const ServerConfig &server) {
    if (server.account.empty()) {
        return true;
    }
    auto store = wxSecretStore::GetDefault();
    wxString error;
    if (!store.IsOk(&error)) {
        wxMessageBox(
                "The saved account password could not be removed from the OS keyring. " + error,
                "Password Not Removed",
                wxOK | wxICON_ERROR,
                this);
        return false;
    }
    if (!store.Delete(this->PasswordKey(server))) {
        wxMessageBox(
                "The OS keyring did not remove the saved account password. The entry may not exist, "
                "or the keyring may have rejected the operation.",
                "Password Not Removed",
                wxOK | wxICON_WARNING,
                this);
        return false;
    }
    return true;
}

bool IrcClientFrame::GetAuthenticationPassword(Server &server) {
    // Servers without accounts need no secret-store interaction.
    if (server.config.account.empty()) {
        return true;
    }
    if (!server.config.tls) {
        this->Append(server, "", "SASL account authentication requires TLS.");
        return false;
    }
    if (!server.config.client_certificate.empty()) {
        return true;
    }
    if (server.password.GetSize() != 0) {
        return true;
    }

    // Reuse a stored password before asking the user.
    auto store = wxSecretStore::GetDefault();
    wxString username;
    wxString store_error;
    bool store_available = store.IsOk(&store_error);
    if (store_available && store.Load(
            this->PasswordKey(server.config), username, server.password)) {
        return true;
    }
    if (!store_available) {
        this->Append(
                server,
                "",
                "OS password keyring unavailable: " + store_error + " The password will not be saved.");
    }

    // Prompt only when the account password is unavailable.
    this->RequestUserAttention(wxUSER_ATTENTION_INFO);
    wxTextEntryDialog dialog(
            this,
            "Password for IRC account " + wxString::FromUTF8(server.config.account),
            "IRC Account Password",
            wxEmptyString,
            wxOK | wxCANCEL | wxTE_PASSWORD);
    if (dialog.ShowModal() != wxID_OK || dialog.GetValue().empty()) {
        return false;
    }
    server.password = wxSecretValue(dialog.GetValue());
    if (store_available) {
        this->SaveAuthenticationPassword(server);
    }
    return true;
}

void IrcClientFrame::Connect(Server &server) {
    // Remember the user's intent before collecting credentials.
    server.desired_connected = true;
    server.reconnect_timer->Stop();
    if (!this->GetAuthenticationPassword(server)) {
        server.desired_connected = false;
    }
    if (server.saved && !server.registration_requested) {
        this->SaveServers();
    }
    if (!server.desired_connected) {
        return;
    }

    // Begin the transport connection after credentials are ready.
    this->StartConnection(server);
}

void IrcClientFrame::StartConnection(Server &server) {
    if (server.state != ConnectionState::Disconnected) {
        return;
    }

    // Parse the failover host list and select one for this attempt.
    std::vector<std::string> hosts;
    std::istringstream configured_hosts(server.config.host);
    std::string host;
    while (std::getline(configured_hosts, host, ',')) {
        host.erase(0, host.find_first_not_of(" \t"));
        auto end = host.find_last_not_of(" \t");
        if (end != std::string::npos) {
            host.erase(end + 1);
        }
        if (!host.empty()) {
            hosts.push_back(host);
        }
    }
    server.active_host = hosts.empty() ? server.config.host :
            hosts[server.reconnect_attempt % hosts.size()];

    // Enforce strict transport from runtime state without rewriting the profile.
    server.active_port = server.config.port;
    server.active_tls = server.config.tls;
    server.active_verify_tls = server.config.verify_tls;
    auto sts_path = this->RuntimeHostPath(server.active_host);
    auto sts_expiry = this->state_->ReadLong(sts_path + "/expiry", 0);
    if (!server.active_tls && (sts_expiry > std::time(nullptr) || server.sts_upgrade_port != 0)) {
        server.active_tls = true;
        server.active_verify_tls = true;
        server.active_port = server.sts_upgrade_port != 0 ? server.sts_upgrade_port :
                this->state_->ReadLong(sts_path + "/port", 6697);
    }

    // Mark the attempt before handing all DNS, TCP, and TLS work to the worker.
    server.state = ConnectionState::Connecting;
    server.transport_connected = false;
    server.certificate_details.clear();
    server.connection_stage = "transport connection";
    server.connection_deadline = std::chrono::steady_clock::time_point();

    // Reset capability negotiation state.
    server.offered_capabilities.clear();
    server.offered_capability_values.clear();
    server.enabled_capabilities.clear();
    server.history_batches.clear();
    server.history_targets_batches.clear();
    server.response_batches.clear();
    server.expired_batches.clear();
    for (auto &entry : server.buffers) {
        entry.second.last_sent_read_timestamp.clear();
    }

    // Reset server-advertised protocol behavior to IRC defaults.
    server.case_mapping = "rfc1459";
    server.channel_types = "#&";
    server.prefix_modes = "ov";
    server.prefix_symbols = "@+";
    server.channel_modes_a = "beI";
    server.channel_modes_b = "k";
    server.channel_modes_c = "l";
    server.supports_whox = false;
    server.history_limit = 1000;
    server.message_reference_types = {"msgid", "timestamp"};
    server.multiline_max_bytes = 0;
    server.multiline_max_lines = 0;
    server.multiline_batches.clear();

    // Clear per-buffer request state left by the previous connection.
    for (auto &entry : server.buffers) {
        entry.second.history_loading = false;
        entry.second.history_request_prepend = false;
        entry.second.history_request_initial = false;
        entry.second.history_request_catchup = false;
        entry.second.history_request_unread = false;
        entry.second.history_catchup_reference.clear();
    }

    // Reset registration and connection-health state before connecting.
    server.cap_ended = false;
    server.sasl_in_progress = false;
    server.sasl_password_available = server.password.GetSize() != 0;
    server.sasl_scram_available = server.sasl_password_available &&
            std::all_of(
                    server.config.account.begin(),
                    server.config.account.end(),
                    [](unsigned char byte) { return byte >= 0x20 && byte <= 0x7e; }) &&
            std::all_of(
                    static_cast<const char *>(server.password.GetData()),
                    static_cast<const char *>(server.password.GetData()) + server.password.GetSize(),
                    [](unsigned char byte) { return byte >= 0x20 && byte <= 0x7e; });
    server.sasl_mechanism.clear();
    server.scram.reset();
    server.sasl_challenge.clear();
    server.sasl_challenge_count = 0;
    server.last_received = std::chrono::steady_clock::now();
    server.ping_token.clear();
    server.ping_ms = -1;

    // Publish the attempt and send an immutable configuration to the worker.
    this->UpdateServerLabel(server);
    this->Append(
            server,
            "",
            "Connecting to " + wxString::FromUTF8(server.active_host) + ":" +
                    std::to_string(server.active_port) + "...");
    IrcTransportConfig transport_config;
    transport_config.host = server.active_host;
    transport_config.port = server.active_port;
    transport_config.tls = server.active_tls;
    transport_config.verify_tls = server.active_verify_tls;
    transport_config.tls_fingerprint = server.config.tls_fingerprint;
    transport_config.client_certificate = server.config.client_certificate;
    transport_config.client_key = server.config.client_key;
    transport_config.proxy_type = server.config.proxy_type;
    transport_config.proxy_host = server.config.proxy_host;
    transport_config.proxy_port = server.config.proxy_port;
    server.transport->Connect(std::move(transport_config), ++server.transport_generation);
}

void IrcClientFrame::Disconnect(Server &server, const wxString &reason) {
    // Persist only the user's connection intent.
    bool registering = server.registration_requested;
    server.desired_connected = false;
    server.registration_requested = false;
    server.reconnect_timer->Stop();
    server.history_checkpoint_candidate.clear();
    server.history_targets_lower.clear();
    server.history_targets_deadline = std::chrono::steady_clock::time_point();
    this->MarkPendingEchoesUnconfirmed(server);
    if (server.saved && !registering) {
        this->SaveServers();
    }

    // Ask the worker to close the active transport without scheduling a reconnect.
    server.transport->Disconnect(++server.transport_generation);

    // Publish the offline state and discard pending output.
    if (server.state != ConnectionState::Disconnected) {
        this->Append(server, "", reason);
    }
    server.state = ConnectionState::Disconnected;
    server.transport_connected = false;
    server.certificate_details.clear();
    this->UpdateServerLabel(server);
    this->SetChannelsOffline(server);
}

void IrcClientFrame::ScheduleReconnect(Server &server) {
    if (!server.desired_connected || server.reconnect_timer->IsRunning()) {
        return;
    }

    int delay = 1;
    for (int attempt = 0; attempt < server.reconnect_attempt && delay < 30; ++attempt) {
        delay = std::min(delay * 2, 30);
    }
    ++server.reconnect_attempt;
    this->Append(server, "", "Reconnecting in " + std::to_string(delay) + " seconds...");
    server.reconnect_timer->StartOnce(delay * 1000);
}

bool IrcClientFrame::Send(Server &server, const std::string &line) {
    // Reject protocol overflow before handing the line to the transport worker.
    if (line.size() > 510) {
        this->Append(server, "", "IRC command exceeds the 512-byte protocol limit.");
        return false;
    }
    if (!server.transport_connected) {
        this->Append(server, "", "Not connected.");
        return false;
    }
    if (!server.transport->Send(line, server.transport_generation)) {
        this->Append(server, "", "Outgoing message queue is full.");
        return false;
    }
    this->TraceProtocol(server, false, line);
    return true;
}

void IrcClientFrame::TraceProtocol(Server &server, bool incoming, const std::string &line) {
    // Remove authentication secrets before retaining either wire direction.
    auto displayed = RedactIrcLine(line);

    // Escape control and non-ASCII bytes using Python-style hexadecimal notation.
    std::ostringstream escaped;
    escaped << std::hex << std::setfill('0');
    for (unsigned char byte : displayed) {
        if (byte >= 0x20 && byte <= 0x7e) {
            escaped << static_cast<char>(byte);
        } else {
            escaped << "\\x" << std::setw(2) << static_cast<int>(byte);
        }
    }

    // Timestamp and retain the configured number of newest protocol lines.
    auto now = wxDateTime::UNow();
    ProtocolTraceEntry entry;
    entry.timestamp = (now.Format("%H:%M:%S.") +
            wxString::Format("%03d", now.GetMillisecond())).ToStdString(wxMBConvUTF8());
    entry.line = escaped.str();
    entry.incoming = incoming;
    server.protocol_trace.push_back(entry);
    if (server.protocol_trace.size() > this->protocol_trace_limit_) {
        server.protocol_trace.pop_front();
    }

    // Update an open trace window without requiring it to be reopened.
    if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
        this->registration_dialog_->AppendConsole(
                wxString::FromUTF8((incoming ? "S -> C  " : "C -> S  ") + entry.line));
    }
    if (server.protocol_trace_output != nullptr) {
        auto *output = static_cast<TranscriptTextCtrl *>(server.protocol_trace_output.get());
        this->AppendProtocolTraceLine(*output, entry);
    }
}

std::string IrcClientFrame::LabelLine(
        Server &server,
        const std::string &line,
        std::string *response_label) {
    if (server.enabled_capabilities.count("labeled-response") == 0) {
        if (response_label != nullptr) {
            response_label->clear();
        }
        return line;
    }

    auto command_start = line.empty() || line[0] != '@' ? 0 : line.find(' ') + 1;
    auto command_end = line.find(' ', command_start);
    auto command = Lowercase(line.substr(command_start, command_end - command_start));
    auto label = command + "-" + std::to_string(++server.next_label);
    if (response_label != nullptr) {
        *response_label = label;
    }
    if (!line.empty() && line[0] == '@') {
        return "@label=" + label + ";" + line.substr(1);
    }
    return "@label=" + label + " " + line;
}

bool IrcClientFrame::SendLabeled(Server &server, const std::string &line) {
    return this->Send(server, this->LabelLine(server, line));
}

void IrcClientFrame::AppendLocalMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action,
            const std::string &response_label) {
    // Sending in the selected conversation explicitly returns its view to the newest edge.
    auto selected = this->SelectedItem();
    auto buffer = this->FindBuffer(server, target);
    if (selected != nullptr && selected->server == &server && buffer != nullptr &&
            IrcEquals(selected->target, target, server.case_mapping)) {
        bool render_newest_window = buffer->view_initialized && buffer->view_end < buffer->messages.size();
        buffer->view_end = buffer->messages.size();
        if (render_newest_window) {
            buffer->view_start = buffer->view_end > 1600 ? buffer->view_end - 1600 : 0;
        }
        buffer->view_scroll = -1;
        buffer->view_anchor.reset();
        buffer->view_anchor_at_bottom = false;
        buffer->view_follow_bottom = true;
        this->chat_output_->SetBottomFollowing(true);
        if (render_newest_window) {
            this->DisplaySelection();
        }
    }

    // Display sent text immediately even when the server cannot deliver or echo it.
    BufferMessage message;
    message.timestamp = CurrentTimestamp();
    message.sender = server.config.nickname;
    message.target = target;
    message.type = action ? MessageType::Action : MessageType::Chat;
    message.text = text;
    message.response_label = response_label;
    message.pending_echo = server.enabled_capabilities.count("echo-message") != 0;
    this->Append(server, std::move(message));
}

void IrcClientFrame::MarkPendingEchoesUnconfirmed(Server &server) {
    bool changed = false;
    for (auto &entry : server.buffers) {
        for (auto &message : entry.second.messages) {
            if (message.pending_echo) {
                message.pending_echo = false;
                message.unconfirmed = true;
                changed = true;
            }
        }
    }
    if (changed) {
        this->DisplaySelection();
    }
}

bool IrcClientFrame::SendSingleMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action,
            const std::string &tags) {
    size_t start = 0;
    while (start < text.size()) {
        size_t end = std::min(start + 350, text.size());
        while (end < text.size() && end > start &&
                (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
            --end;
        }
        auto chunk = text.substr(start, end - start);
        auto payload = action ? "\x01" "ACTION " + chunk + "\x01" : chunk;
        auto line = (tags.empty() ? "" : tags + " ") + "PRIVMSG " + target + " :" + payload;
        std::string response_label;
        if (!this->Send(server, this->LabelLine(server, line, &response_label))) {
            return false;
        }
        this->AppendLocalMessage(server, target, chunk, action, response_label);
        start = end;
    }
    return true;
}

bool IrcClientFrame::SendMultilineMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action,
            const std::string &tags) {
    // Validate the complete IRC payload against the advertised byte limit.
    auto payload = action ? "\x01" "ACTION " + text + "\x01" : text;
    if (payload.size() > server.multiline_max_bytes) {
        this->Append(server, target, "Message exceeds the server's multiline byte limit.");
        return false;
    }

    // Split each logical line into UTF-8-safe IRC-sized components.
    std::vector<std::pair<std::string, bool>> components;
    size_t line_start = 0;
    while (line_start <= payload.size()) {
        auto line_end = payload.find('\n', line_start);
        auto line = payload.substr(
                line_start,
                line_end == std::string::npos ? line_end : line_end - line_start);
        if (line.empty()) {
            components.push_back({"", false});
        } else {
            size_t chunk_start = 0;
            while (chunk_start < line.size()) {
                size_t chunk_end = std::min(chunk_start + 350, line.size());
                while (chunk_end < line.size() && chunk_end > chunk_start &&
                        (static_cast<unsigned char>(line[chunk_end]) & 0xc0) == 0x80) {
                    --chunk_end;
                }
                components.push_back({line.substr(chunk_start, chunk_end - chunk_start), chunk_start != 0});
                chunk_start = chunk_end;
            }
        }
        if (line_end == std::string::npos) {
            break;
        }
        line_start = line_end + 1;
    }

    // Reject blank input and batches larger than the server permits.
    bool has_text = std::any_of(components.begin(), components.end(), [](const auto &component) {
        return !component.first.empty();
    });
    if (!has_text) {
        this->Append(server, target, "Cannot send a blank message.");
        return false;
    }
    if (server.multiline_max_lines != 0 && components.size() > server.multiline_max_lines) {
        this->Append(server, target, "Message exceeds the server's multiline line limit.");
        return false;
    }

    // Build and validate every complete wire line before opening the batch.
    auto batch = "multiline-" + std::to_string(++server.next_multiline_batch);
    std::vector<std::string> lines;
    std::string response_label;
    lines.push_back(this->LabelLine(
            server,
            (tags.empty() ? "" : tags + " ") + "BATCH +" + batch + " draft/multiline " + target,
            &response_label));
    for (auto &component : components) {
        auto component_tags = "@batch=" + batch;
        if (component.second) {
            component_tags += ";draft/multiline-concat";
        }
        lines.push_back(component_tags + " PRIVMSG " + target + " :" + component.first);
    }
    lines.push_back("BATCH -" + batch);
    if (std::any_of(lines.begin(), lines.end(), [](const auto &line) {
        return line.size() > 510;
    })) {
        this->Append(server, "", "IRC command exceeds the 512-byte protocol limit.");
        return false;
    }

    // Enqueue the validated batch and echo only the fully accepted composition.
    for (auto &line : lines) {
        if (!this->Send(server, line)) {
            return false;
        }
    }
    this->AppendLocalMessage(server, target, text, action, response_label);
    return true;
}

bool IrcClientFrame::SendComposedMessage(
            Server &server,
            const std::string &target,
            std::string text,
            bool action,
            const std::string &tags) {
    // Use the simple path unless the composition contains line breaks.
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    if (text.find('\n') == std::string::npos) {
        return this->SendSingleMessage(server, target, text, action, tags);
    }
    if (server.enabled_capabilities.count("draft/multiline") != 0) {
        return this->SendMultilineMessage(server, target, text, action, tags);
    }

    // Confirm a paste flood when the server cannot accept multiline batches.
    size_t line_count = std::count(text.begin(), text.end(), '\n') + 1;
    wxMessageDialog dialog(
            this,
            "This server does not support multiline messages. Send " + std::to_string(line_count) +
                    " separate messages?",
            "Send Pasted Text",
            wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION);
    if (dialog.ShowModal() != wxID_YES) {
        return false;
    }

    // Send each accepted non-empty line as an independent message.
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty()) {
            if (!this->SendSingleMessage(server, target, line, action, tags)) {
                return false;
            }
        }
    }
    return true;
}

void IrcClientFrame::EndCapabilityNegotiation(Server &server) {
    this->Send(server, this->session_.EndCapabilityNegotiation(server));
}

void IrcClientFrame::SendSaslResponse(Server &server) {
    // Build either a certificate authorization identity or the SASL PLAIN payload.
    std::string response;
    if (server.sasl_mechanism == "EXTERNAL") {
        response = server.config.account;
    } else {
        response = server.config.account;
        response.push_back('\0');
        response += server.config.account;
        response.push_back('\0');
        response.append(static_cast<const char *>(server.password.GetData()), server.password.GetSize());
    }

    // Encode the payload and wipe the cleartext immediately.
    std::string encoded(4 * ((response.size() + 2) / 3), '\0');
    EVP_EncodeBlock(
            reinterpret_cast<unsigned char *>(encoded.data()),
            reinterpret_cast<const unsigned char *>(response.data()),
            response.size());
    wxSecretValue::Wipe(response.size(), response.data());

    // Send 400-byte SASL chunks, then wipe the encoded secret.
    for (size_t offset = 0; offset < encoded.size(); offset += 400) {
        this->Send(server, "AUTHENTICATE " + encoded.substr(offset, 400));
    }
    if (encoded.size() % 400 == 0) {
        this->Send(server, "AUTHENTICATE +");
    }
    wxSecretValue::Wipe(encoded.size(), encoded.data());
}

void IrcClientFrame::HandleSaslChallenge(Server &server, const std::string &chunk) {
    // Reassemble one base64 response using IRC's fixed 400-byte continuation rule.
    if (chunk != "+") {
        if (chunk.size() > 400 || server.sasl_challenge.size() + chunk.size() > 8192) {
            this->Disconnect(server, "Server exceeded the SASL challenge safety limit.");
            return;
        }
        server.sasl_challenge += chunk;
        if (chunk.size() == 400) {
            return;
        }
    }

    // PLAIN and EXTERNAL have a single empty initial challenge.
    if (server.sasl_mechanism != "SCRAM-SHA-256") {
        if (chunk != "+" || !server.sasl_challenge.empty()) {
            this->Disconnect(server, "The server sent an unexpected SASL challenge.");
            return;
        }
        this->SendSaslResponse(server);
        return;
    }

    // Decode non-empty SCRAM challenges after their final IRC chunk.
    std::string challenge;
    if (!server.sasl_challenge.empty() &&
            !SaslBase64Decode(server.sasl_challenge, challenge)) {
        this->Disconnect(server, "The server sent invalid base64 during SCRAM authentication.");
        return;
    }
    server.sasl_challenge.clear();

    std::string response;
    std::string error;
    if (server.sasl_challenge_count == 0) {
        auto nonce = GenerateScramNonce();
        if (!challenge.empty() || nonce.empty()) {
            this->Disconnect(server, "Could not begin SCRAM authentication.");
            return;
        }
        server.scram = std::make_unique<ScramSha256Client>();
        response = server.scram->Start(server.config.account, nonce);
    } else if (server.sasl_challenge_count == 1) {
        if (!server.scram->Continue(
                    challenge,
                    static_cast<const char *>(server.password.GetData()),
                    server.password.GetSize(),
                    response,
                    error)) {
            this->Disconnect(server, wxString::FromUTF8(error));
            return;
        }
    } else if (server.sasl_challenge_count == 2) {
        if (!server.scram->Finish(challenge, error)) {
            this->Disconnect(server, wxString::FromUTF8(error));
            return;
        }
        ++server.sasl_challenge_count;
        this->Send(server, "AUTHENTICATE +");
        return;
    } else {
        this->Disconnect(server, "The server sent too many SCRAM challenges.");
        return;
    }
    ++server.sasl_challenge_count;

    // Base64-encode and frame the next SCRAM response for IRC.
    auto encoded = SaslBase64Encode(response);
    for (size_t offset = 0; offset < encoded.size(); offset += 400) {
        this->Send(server, "AUTHENTICATE " + encoded.substr(offset, 400));
    }
    if (encoded.size() % 400 == 0) {
        this->Send(server, "AUTHENTICATE +");
    }
    wxSecretValue::Wipe(response.size(), response.data());
    wxSecretValue::Wipe(encoded.size(), encoded.data());
}

bool IrcClientFrame::ApplyStsPolicy(Server &server, const std::string &value) {
    // Parse the server's comma-separated STS parameters.
    long port = 0;
    long duration = -1;
    std::istringstream tokens(value);
    std::string token;
    while (std::getline(tokens, token, ',')) {
        auto equals = token.find('=');
        auto name = token.substr(0, equals);
        long parsed;
        if (equals != std::string::npos &&
                wxString::FromUTF8(token.substr(equals + 1)).ToLong(&parsed)) {
            if (name == "port") {
                port = parsed;
            } else if (name == "duration") {
                duration = parsed;
            }
        }
    }

    // Upgrade an insecure connection immediately when a TLS port is supplied.
    if (!server.active_tls && port >= 1 && port <= 65535) {
        server.sts_upgrade_port = port;
        this->ConnectionFailed(server, "Server requested an STS upgrade to TLS.");
        return true;
    }

    // Cache valid policies learned through verified TLS connections.
    if (server.active_tls && server.active_verify_tls && duration >= 0) {
        auto path = this->RuntimeHostPath(server.active_host);
        this->state_->Write(path + "/expiry", static_cast<long>(std::time(nullptr) + duration));
        this->state_->Write(path + "/port", server.active_port);
        this->state_->Flush();
        server.sts_upgrade_port = 0;
    }
    return false;
}

void IrcClientFrame::HandleCapabilityMessage(Server &server, const IrcMessage &message) {
    auto actions = this->session_.HandleCapabilityMessage(server, message);

    // Persist STS in runtime state, or reconnect immediately for an upgrade.
    if (actions.sts_policy.has_value() && this->ApplyStsPolicy(server, *actions.sts_policy)) {
        return;
    }
    if (actions.disconnect_reason.has_value()) {
        this->Disconnect(server, wxString::FromUTF8(*actions.disconnect_reason));
        return;
    }

    // Send the protocol commands selected by the portable session.
    for (auto &line : actions.lines) {
        this->Send(server, line);
    }
}

void IrcClientFrame::OnTransportEvent(wxThreadEvent &event) {
    auto result = event.GetPayload<IrcTransportEvent>();

    // Ignore events for deleted servers or superseded connection attempts.
    auto found = std::find_if(this->servers_.begin(), this->servers_.end(), [&](const auto &server) {
        return server.get() == result.owner;
    });
    if (found == this->servers_.end() || result.generation != (*found)->transport_generation) {
        return;
    }
    auto &server = **found;

    // Release a temporary account-registration server after its queued settings were sent.
    if (result.type == IrcTransportEventType::Stopped) {
        if (server.delete_after_transport_shutdown) {
            this->servers_.erase(found);
        }
        return;
    }

    // Begin IRC registration only after the worker has completed TCP and TLS.
    if (result.type == IrcTransportEventType::Connected) {
        server.transport_connected = true;
        server.certificate_details = std::move(result.certificate_details);
        if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
            this->registration_dialog_->AppendConsole("TLS connection established.");
        }
        if (server.active_tls) {
            this->Append(server, "", "TLS connection established.");
            if (!server.active_verify_tls && server.config.tls_fingerprint.empty()) {
                this->Append(server, "", "WARNING: TLS certificate verification is disabled.");
            }
        }
        this->RegisterWithIrc(server);
        return;
    }

    // Parse complete IRC lines delivered by the worker without touching its socket.
    if (result.type == IrcTransportEventType::Lines) {
        result.lines = server.transport->TakeLines(result.generation);
        server.last_received = std::chrono::steady_clock::now();
        for (auto &line : result.lines) {
            this->TraceProtocol(server, true, line);
            this->HandleMessage(server, IrcMessage::Parse(line));
        }
        return;
    }

    // Publish transport failures and let the existing reconnect policy take over.
    this->ConnectionFailed(server, wxString::FromUTF8(result.message));
}

void IrcClientFrame::UpdateConnectionStatus(std::chrono::steady_clock::time_point now) {
    // Summarize the selected server's connection health in the status bar.
    auto server = this->SelectedServer();
    this->status_server_ = server;
    this->status_connection_state_ = server == nullptr ?
            ConnectionState::Disconnected : server->state;
    this->last_status_update_ = now;
    if (server == nullptr) {
        this->connection_status_ = "No server selected";
    } else if (server->state == ConnectionState::Disconnected) {
        this->connection_status_ = "Disconnected";
    } else if (server->state == ConnectionState::Connecting) {
        this->connection_status_ = "Connecting";
    } else {
        auto identity = server->config.nickname;
        if (!server->config.account.empty() &&
                !IrcEquals(server->config.nickname, server->config.account, server->case_mapping)) {
            identity += " / " + server->config.account;
        }
        auto age = std::chrono::duration_cast<std::chrono::seconds>(now - server->last_received).count();
        auto ping = server->ping_token.empty() ? std::to_string(server->ping_ms) + " ms" : "waiting";
        this->connection_status_ = "Connected as " + identity + " | Ping " + ping +
                " | Last server message " + std::to_string(age) + " s ago";
    }
    this->RenderStatus();
}

void IrcClientFrame::OnHealthTimer(wxTimerEvent &event) {
    auto now = std::chrono::steady_clock::now();

    // Expire connection, join, history, and typing deadlines.
    for (auto &server : this->servers_) {
        if (server->state == ConnectionState::Connecting &&
                server->connection_deadline.time_since_epoch().count() != 0 &&
                now >= server->connection_deadline) {
            this->ConnectionFailed(*server, "Timed out during " + server->connection_stage + ".");
            continue;
        }
        if (server->state == ConnectionState::Connected && !server->ping_token.empty() &&
                now - server->ping_sent >= std::chrono::seconds(30)) {
            this->ConnectionFailed(*server, "Server did not answer PING within 30 seconds.");
            continue;
        }
        bool typing_changed = false;
        for (auto &entry : server->buffers) {
            auto &typing = entry.second.typing;
            auto old_size = typing.size();
            for (auto person = typing.begin(); person != typing.end();) {
                if (person->second <= now) {
                    person = typing.erase(person);
                } else {
                    ++person;
                }
            }
            typing_changed = typing_changed || typing.size() != old_size;
            auto &buffer = entry.second;
            if (buffer.request_deadline.time_since_epoch().count() == 0 || now < buffer.request_deadline) {
                continue;
            }
            buffer.request_deadline = std::chrono::steady_clock::time_point();
            if (buffer.channel_state == ChannelState::Joining) {
                buffer.channel_state = ChannelState::Failed;
                this->Append(*server, entry.first, "Join timed out.");
                this->UpdateBufferLabel(*server, entry.first, buffer);
            } else if (buffer.history_loading) {
                for (auto batch = server->history_batches.begin();
                        batch != server->history_batches.end();) {
                    if (IrcEquals(batch->second.target, entry.first, server->case_mapping)) {
                        server->expired_batches[batch->first] = now + std::chrono::seconds(60);
                        batch = server->history_batches.erase(batch);
                    } else {
                        ++batch;
                    }
                }
                buffer.history_loading = false;
                buffer.history_catchup_reference.clear();
                if (server->id == this->search_server_id_ &&
                        IrcEquals(entry.first, this->search_target_, server->case_mapping)) {
                    this->search_waiting_direction_ = 0;
                    this->search_anchor_.reset();
                }
                this->Append(*server, entry.first, "History request timed out.");
            }
        }

        // Expire server-driven batches even when no buffer request owns them.
        if (server->history_targets_deadline.time_since_epoch().count() != 0 &&
                server->history_targets_deadline <= now) {
            for (auto &batch : server->history_targets_batches) {
                server->expired_batches[batch.first] = now + std::chrono::seconds(60);
            }
            server->history_targets_batches.clear();
            server->history_targets_lower.clear();
            server->history_checkpoint_candidate.clear();
            server->history_targets_deadline = std::chrono::steady_clock::time_point();
            this->Append(*server, "", "History target request timed out.");
        }
        for (auto batch = server->multiline_batches.begin();
                batch != server->multiline_batches.end();) {
            if (batch->second.deadline > now) {
                ++batch;
                continue;
            }
            server->expired_batches[batch->first] = now + std::chrono::seconds(60);
            batch = server->multiline_batches.erase(batch);
            this->Append(*server, "", "Discarded an incomplete multiline message.");
        }
        for (auto batch = server->response_batches.begin();
                batch != server->response_batches.end();) {
            if (batch->second.deadline > now) {
                ++batch;
                continue;
            }
            server->expired_batches[batch->first] = now + std::chrono::seconds(60);
            batch = server->response_batches.erase(batch);
        }
        for (auto batch = server->expired_batches.begin(); batch != server->expired_batches.end();) {
            if (batch->second <= now) {
                batch = server->expired_batches.erase(batch);
            } else {
                ++batch;
            }
        }
        if (typing_changed && server.get() == this->SelectedServer()) {
            auto selected = this->SelectedItem();
            auto buffer = selected == nullptr || selected->target.empty() ? nullptr :
                    this->FindBuffer(*server, selected->target);
            this->UpdateTypingStatus(buffer);
        }

        // Send a periodic ping only when no reply is already pending.
        if (server->state != ConnectionState::Connected || !server->ping_token.empty()) {
            continue;
        }
        if (server->ping_sent.time_since_epoch().count() == 0 ||
                now - server->ping_sent >= std::chrono::seconds(30)) {
            server->ping_token = std::to_string(
                    std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
            server->ping_sent = now;
            this->Send(*server, "PING " + server->ping_token);
        }
    }

    // Summarize the selected server's connection health in the status bar.
    auto server = this->SelectedServer();
    auto state = server == nullptr ? ConnectionState::Disconnected : server->state;
    if (server == this->status_server_ && state == this->status_connection_state_ &&
            this->last_status_update_.time_since_epoch().count() != 0 &&
            now - this->last_status_update_ < std::chrono::seconds(5)) {
        return;
    }
    this->UpdateConnectionStatus(now);
}
