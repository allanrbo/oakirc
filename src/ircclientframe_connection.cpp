#include "ircclientframe_internal.h"

void IrcClientFrame::ConnectionFailed(Server &server, const wxString &message) {
    bool registering = this->registration_dialog_ != nullptr && this->registration_server_ == &server;

    // Preserve the history boundary before tearing down the transport.
    if (server.state == ConnectionState::Connected) {
        server.history_since = CurrentTimestamp();
    }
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
    if (server.saved) {
        this->SaveServers();
    }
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

void IrcClientFrame::ApplyNickServSettings(Server &server) {
    // NickServ requires the account password when changing these Ergo settings.
    auto send_setting = [this, &server](const std::string &name, bool enabled) {
        auto command = "PRIVMSG NickServ :SET " + name + " " +
                (enabled ? "true" : "false") + " ";
        auto password_start = command.size();
        command.append(
                static_cast<const char *>(server.password.GetData()),
                server.password.GetSize());
        this->Send(server, command);
        wxSecretValue::Wipe(command.size() - password_start, command.data() + password_start);
    };

    send_setting("always-on", server.config.nickserv_always_on);
    send_setting("auto-away", server.config.nickserv_auto_away);
}

wxString IrcClientFrame::PasswordKey(const ServerConfig &server) const {
    wxString key = "ircclient/";
    key += wxString::FromUTF8(this->config_path_) + "/";
    return key + wxString::FromUTF8(server.host) + ":" + std::to_string(server.port) + "/" +
            wxString::FromUTF8(server.account);
}

void IrcClientFrame::SaveAuthenticationPassword(Server &server) {
    if (server.config.account.empty() || server.password.GetSize() == 0) {
        return;
    }
    auto store = wxSecretStore::GetDefault();
    if (store.IsOk()) {
        store.Save(this->PasswordKey(server.config), wxString::FromUTF8(server.config.account), server.password);
    }
}

void IrcClientFrame::DeleteAuthenticationPassword(const ServerConfig &server) {
    if (server.account.empty()) {
        return;
    }
    auto store = wxSecretStore::GetDefault();
    if (store.IsOk()) {
        store.Delete(this->PasswordKey(server));
    }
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
    if (server.password.GetSize() != 0) {
        return true;
    }

    // Reuse a stored password before asking the user.
    auto store = wxSecretStore::GetDefault();
    wxString username;
    if (store.IsOk() && store.Load(this->PasswordKey(server.config), username, server.password)) {
        return true;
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
    this->SaveAuthenticationPassword(server);
    return true;
}

void IrcClientFrame::Connect(Server &server) {
    // Remember the user's intent before collecting credentials.
    server.desired_connected = true;
    server.reconnect_timer->Stop();
    if (!this->GetAuthenticationPassword(server)) {
        server.desired_connected = false;
    }
    if (server.saved) {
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

    // Enforce any unexpired strict-transport policy for the selected host.
    auto sts_path = "/sts/" + server.active_host;
    auto sts_expiry = this->config_->ReadLong(sts_path + "/expiry", 0);
    if (sts_expiry > std::time(nullptr) && !server.config.tls) {
        server.config.tls = true;
        server.config.verify_tls = true;
        server.config.port = this->config_->ReadLong(sts_path + "/port", 6697);
        if (server.saved) {
            this->SaveServers();
        }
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
    server.pending_join_messages.clear();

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
        entry.second.history_catchup_reference.clear();
    }

    // Reset registration and connection-health state before connecting.
    server.cap_ended = false;
    server.sasl_in_progress = false;
    server.last_received = std::chrono::steady_clock::now();
    server.ping_token.clear();
    server.ping_ms = -1;

    // Publish the attempt and send an immutable configuration to the worker.
    this->UpdateServerLabel(server);
    this->Append(
            server,
            "",
            "Connecting to " + wxString::FromUTF8(server.active_host) + ":" +
                    std::to_string(server.config.port) + "...");
    IrcTransportConfig transport_config;
    transport_config.host = server.active_host;
    transport_config.port = server.config.port;
    transport_config.tls = server.config.tls;
    transport_config.verify_tls = server.config.verify_tls;
    transport_config.tls_fingerprint = server.config.tls_fingerprint;
    transport_config.client_certificate = server.config.client_certificate;
    transport_config.client_key = server.config.client_key;
    server.transport->Connect(std::move(transport_config), ++server.transport_generation);
}

void IrcClientFrame::Disconnect(Server &server, const wxString &reason) {
    // Persist the user's intent and final history boundary.
    server.desired_connected = false;
    server.registration_requested = false;
    server.reconnect_timer->Stop();
    if (server.state == ConnectionState::Connected) {
        server.history_since = CurrentTimestamp();
    }
    if (server.saved) {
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

void IrcClientFrame::Send(Server &server, const std::string &line) {
    // Reject protocol overflow before handing the line to the transport worker.
    if (line.size() > 510) {
        this->Append(server, "", "IRC command exceeds the 512-byte protocol limit.");
        return;
    }
    if (!server.transport_connected) {
        this->Append(server, "", "Not connected.");
        return;
    }
    this->TraceProtocol(server, false, line);
    server.transport->Send(line, server.transport_generation);
}

void IrcClientFrame::TraceProtocol(Server &server, bool incoming, const std::string &line) {
    // Hide registration passwords while retaining useful command context.
    auto displayed = line;
    if (!incoming) {
        auto lowered = Lowercase(displayed);
        auto command_start = lowered.empty() || lowered[0] != '@' ? 0 : lowered.find(' ') + 1;
        if (lowered.compare(command_start, 9, "register ") == 0) {
            auto email_end = displayed.find(' ', command_start + 9);
            auto password_start = email_end == std::string::npos ? email_end :
                    displayed.find(' ', email_end + 1);
            if (password_start != std::string::npos) {
                displayed.replace(password_start + 1, std::string::npos, "[redacted]");
            }
        }
        auto nickserv_registration = lowered.find("privmsg nickserv :register ");
        if (nickserv_registration != std::string::npos) {
            auto password_start = nickserv_registration + 27;
            displayed.replace(password_start, std::string::npos, "[redacted]");
        }

        // Hide the password required by Ergo's account-setting commands.
        for (auto setting : {"always-on", "auto-away"}) {
            auto prefix = "privmsg nickserv :set " + std::string(setting) + " ";
            auto setting_start = lowered.find(prefix);
            if (setting_start == std::string::npos) {
                continue;
            }
            auto password_start = displayed.find(' ', setting_start + prefix.size());
            if (password_start != std::string::npos) {
                displayed.replace(password_start + 1, std::string::npos, "[redacted]");
            }
        }
    }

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
        this->AppendProtocolTraceLine(*server.protocol_trace_output, entry);
    }
}

void IrcClientFrame::SendLabeled(Server &server, const std::string &line) {
    if (server.enabled_capabilities.count("labeled-response") == 0) {
        this->Send(server, line);
        return;
    }

    auto command_end = line.find(' ');
    auto command = Lowercase(line.substr(0, command_end));
    auto label = command + "-" + std::to_string(++server.next_label);
    this->Send(server, "@label=" + label + " " + line);
}

void IrcClientFrame::AppendLocalMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action) {
    // Display sent text immediately even when the server cannot deliver or echo it.
    BufferMessage message;
    message.timestamp = CurrentTimestamp();
    message.sender = server.config.nickname;
    message.target = target;
    message.type = action ? MessageType::Action : MessageType::Chat;
    message.text = text;
    message.pending_echo = server.enabled_capabilities.count("echo-message") != 0;
    this->Append(server, std::move(message));
}

void IrcClientFrame::SendSingleMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action) {
    size_t start = 0;
    while (start < text.size()) {
        size_t end = std::min(start + 350, text.size());
        while (end < text.size() && end > start &&
                (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) {
            --end;
        }
        auto chunk = text.substr(start, end - start);
        auto payload = action ? "\x01" "ACTION " + chunk + "\x01" : chunk;
        this->SendLabeled(server, "PRIVMSG " + target + " :" + payload);
        this->AppendLocalMessage(server, target, chunk, action);
        start = end;
    }
}

bool IrcClientFrame::SendMultilineMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action) {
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

    // Send the multiline batch and add a local echo when needed.
    auto batch = "multiline-" + std::to_string(++server.next_multiline_batch);
    this->SendLabeled(server, "BATCH +" + batch + " draft/multiline " + target);
    for (auto &component : components) {
        auto tags = "@batch=" + batch;
        if (component.second) {
            tags += ";draft/multiline-concat";
        }
        this->Send(server, tags + " PRIVMSG " + target + " :" + component.first);
    }
    this->Send(server, "BATCH -" + batch);
    this->AppendLocalMessage(server, target, text, action);
    return true;
}

bool IrcClientFrame::SendComposedMessage(
            Server &server,
            const std::string &target,
            std::string text,
            bool action) {
    // Use the simple path unless the composition contains line breaks.
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    if (text.find('\n') == std::string::npos) {
        this->SendSingleMessage(server, target, text, action);
        return true;
    }
    if (server.enabled_capabilities.count("draft/multiline") != 0) {
        return this->SendMultilineMessage(server, target, text, action);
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
            this->SendSingleMessage(server, target, line, action);
        }
    }
    return true;
}

void IrcClientFrame::EndCapabilityNegotiation(Server &server) {
    this->Send(server, "CAP END");
    server.cap_ended = true;
}

void IrcClientFrame::SendSaslPlainResponse(Server &server) {
    // Build the SASL PLAIN payload from the account and secret.
    std::string response = server.config.account;
    response.push_back('\0');
    response += server.config.account;
    response.push_back('\0');
    response.append(static_cast<const char *>(server.password.GetData()), server.password.GetSize());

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
    if (!server.config.tls && port >= 1 && port <= 65535) {
        server.config.tls = true;
        server.config.verify_tls = true;
        server.config.port = port;
        if (server.saved) {
            this->SaveServers();
        }
        this->ConnectionFailed(server, "Server requested an STS upgrade to TLS.");
        return true;
    }

    // Cache valid policies learned through verified TLS connections.
    if (server.config.tls && server.config.verify_tls && duration >= 0) {
        auto path = "/sts/" + server.active_host;
        this->config_->Write(path + "/expiry", static_cast<long>(std::time(nullptr) + duration));
        this->config_->Write(path + "/port", server.config.port);
        this->config_->Flush();
    }
    return false;
}

void IrcClientFrame::FinishCapabilityList(Server &server) {
    // Apply STS before requesting capabilities on the current connection.
    auto sts = server.offered_capability_values.find("sts");
    if (sts != server.offered_capability_values.end() && this->ApplyStsPolicy(server, sts->second)) {
        return;
    }

    // Request independent IRCv3 features supported by the server.
    std::vector<std::string> requested;
    for (auto capability : {
            "message-tags", "server-time", "batch", "draft/chathistory", "echo-message",
            "account-tag", "account-notify", "extended-join", "away-notify", "multi-prefix",
            "userhost-in-names", "draft/channel-rename", "draft/message-redaction",
            "draft/account-registration"}) {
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
            unsigned long limit;
            if (equals != std::string::npos &&
                    wxString::FromUTF8(token.substr(equals + 1)).ToULong(&limit)) {
                if (name == "max-bytes") {
                    server.multiline_max_bytes = limit;
                } else if (name == "max-lines") {
                    server.multiline_max_lines = limit;
                }
            }
        }
        if (server.multiline_max_bytes != 0) {
            requested.push_back("draft/multiline");
        }
    }

    // Require SASL whenever the profile contains an account.
    if (!server.config.account.empty()) {
        if (server.offered_capabilities.count("sasl") == 0) {
            this->Disconnect(server, "Server does not support SASL authentication.");
            return;
        }
        requested.push_back("sasl");
    }

    // Finish immediately when there is nothing to negotiate.
    if (requested.empty()) {
        this->EndCapabilityNegotiation(server);
        return;
    }

    // Send all compatible requests in one CAP REQ command.
    std::string line = "CAP REQ :";
    for (size_t i = 0; i < requested.size(); ++i) {
        if (i != 0) {
            line += " ";
        }
        line += requested[i];
    }
    this->Send(server, line);
}

void IrcClientFrame::HandleCapabilityMessage(Server &server, const IrcMessage &message) {
    if (message.params.size() < 3) {
        return;
    }

    // Accumulate a possibly multiline capability listing.
    auto subcommand = message.params[1];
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
            this->FinishCapabilityList(server);
        }
        return;
    }

    // Apply newly advertised STS policies during an established session.
    if (subcommand == "NEW") {
        std::istringstream capabilities(message.params.back());
        std::string capability;
        while (capabilities >> capability) {
            auto equals = capability.find('=');
            if (capability.substr(0, equals) == "sts" && equals != std::string::npos) {
                this->ApplyStsPolicy(server, capability.substr(equals + 1));
            }
        }
        return;
    }

    // Record accepted capabilities and begin SASL when negotiated.
    if (subcommand == "ACK") {
        std::istringstream capabilities(message.params.back());
        std::string capability;
        while (capabilities >> capability) {
            server.enabled_capabilities.insert(capability.substr(0, capability.find('=')));
        }
        if (server.enabled_capabilities.count("sasl") != 0 && !server.config.account.empty()) {
            server.sasl_in_progress = true;
            server.connection_stage = "SASL authentication";
            server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            this->Send(server, "AUTHENTICATE PLAIN");
            return;
        }
    }

    // End negotiation after the final ACK or a nonfatal rejection.
    if ((subcommand == "ACK" || subcommand == "NAK") && !server.cap_ended) {
        if (subcommand == "NAK" && !server.config.account.empty()) {
            this->Disconnect(server, "Server rejected SASL authentication.");
            return;
        }
        this->EndCapabilityNegotiation(server);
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

    // Begin IRC registration only after the worker has completed TCP and TLS.
    if (result.type == IrcTransportEventType::Connected) {
        server.transport_connected = true;
        server.certificate_details = std::move(result.certificate_details);
        if (this->registration_dialog_ != nullptr && this->registration_server_ == &server) {
            this->registration_dialog_->AppendConsole("TLS connection established.");
        }
        if (server.config.tls) {
            this->Append(server, "", "TLS connection established.");
            if (!server.config.verify_tls && server.config.tls_fingerprint.empty()) {
                this->Append(server, "", "WARNING: TLS certificate verification is disabled.");
            }
        }
        this->RegisterWithIrc(server);
        return;
    }

    // Parse complete IRC lines delivered by the worker without touching its socket.
    if (result.type == IrcTransportEventType::Lines) {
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
        this->SetStatusText("No server selected");
    } else if (server->state == ConnectionState::Disconnected) {
        this->SetStatusText("Disconnected");
    } else if (server->state == ConnectionState::Connecting) {
        this->SetStatusText("Connecting");
    } else {
        auto identity = server->config.nickname;
        if (!server->config.account.empty() &&
                !IrcEquals(server->config.nickname, server->config.account, server->case_mapping)) {
            identity += " / " + server->config.account;
        }
        auto age = std::chrono::duration_cast<std::chrono::seconds>(now - server->last_received).count();
        wxString ping = server->ping_token.empty() ? std::to_string(server->ping_ms) + " ms" : "waiting";
        this->SetStatusText("Connected as " + wxString::FromUTF8(identity) + " | Ping " + ping +
                " | Last server message " +
                std::to_string(age) + " s ago");
    }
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
                buffer.history_loading = false;
                buffer.history_catchup_reference.clear();
                this->Append(*server, entry.first, "History request timed out.");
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
