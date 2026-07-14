#include "ircclientframe_internal.h"

void IrcClientFrame::CleanupTls(Server &server) {
    if (server.ssl != nullptr) {
        SSL_free(server.ssl);
        server.ssl = nullptr;
    }
    if (server.ssl_context != nullptr) {
        SSL_CTX_free(server.ssl_context);
        server.ssl_context = nullptr;
    }
    server.tls_ready = false;
}

void IrcClientFrame::ConnectionFailed(Server &server, const wxString &message) {
    // Preserve the history boundary before tearing down the transport.
    if (server.state == ConnectionState::Connected) {
        server.history_since = CurrentTimestamp();
    }
    this->CleanupTls(server);
    if (server.socket != nullptr) {
        server.socket->Notify(false);
        server.socket->Destroy();
        server.socket = nullptr;
    }

    // Publish the disconnected state and arrange another attempt.
    server.state = ConnectionState::Disconnected;
    server.outgoing.clear();
    this->UpdateServerLabel(server);
    this->SetChannelsOffline(server);
    this->Append(server, "", message);
    if (server.saved) {
        this->SaveServers();
    }
    this->ScheduleReconnect(server);
}

bool IrcClientFrame::VerifyTlsPeer(Server &server) {
    // Require a peer certificate for either verification mode.
    X509 *certificate = SSL_get1_peer_certificate(server.ssl);
    if (certificate == nullptr) {
        return false;
    }

    // Prefer an explicitly pinned SHA-256 fingerprint when configured.
    if (!server.config.tls_fingerprint.empty()) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length;
        bool ok = X509_digest(certificate, EVP_sha256(), digest, &length) == 1;
        std::ostringstream fingerprint;
        fingerprint << std::hex << std::setfill('0');
        for (unsigned int i = 0; ok && i < length; ++i) {
            fingerprint << std::setw(2) << static_cast<int>(digest[i]);
        }
        auto expected = Lowercase(server.config.tls_fingerprint);
        expected.erase(std::remove(expected.begin(), expected.end(), ':'), expected.end());
        X509_free(certificate);
        return ok && fingerprint.str() == expected;
    }

    // Otherwise require system trust and a matching host or IP address.
    if (SSL_get_verify_result(server.ssl) != X509_V_OK) {
        X509_free(certificate);
        return false;
    }
    bool ip_literal = server.active_host.find(':') != std::string::npos ||
            std::all_of(server.active_host.begin(), server.active_host.end(), [](unsigned char c) {
                return std::isdigit(c) || c == '.';
            });
    int matches = ip_literal ? X509_check_ip_asc(certificate, server.active_host.c_str(), 0) :
                               X509_check_host(
                                       certificate,
                                       server.active_host.c_str(),
                                       server.active_host.size(),
                                       0,
                                       nullptr);
    X509_free(certificate);
    return matches == 1;
}

void IrcClientFrame::RegisterWithIrc(Server &server) {
    this->Append(server, "", "Socket connected. Registering with IRC...");
    server.connection_stage = "IRC registration";
    server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    this->Send(server, "CAP LS 302");
    this->Send(server, "NICK " + server.config.nickname);
    this->Send(server, "USER " + server.config.nickname + " 0 * :" + server.config.nickname);
}

void IrcClientFrame::ContinueTlsHandshake(Server &server) {
    // Complete verification and IRC registration after the handshake.
    int result = SSL_connect(server.ssl);
    if (result == 1) {
        if ((server.config.verify_tls || !server.config.tls_fingerprint.empty()) &&
                !this->VerifyTlsPeer(server)) {
            this->ConnectionFailed(server, "TLS certificate verification failed.");
            return;
        }
        server.tls_ready = true;
        server.connection_stage = "IRC registration";
        server.socket->SetNotify(wxSOCKET_INPUT_FLAG | wxSOCKET_LOST_FLAG);
        this->Append(server, "", "TLS connection established.");
        if (!server.config.verify_tls && server.config.tls_fingerprint.empty()) {
            this->Append(server, "", "WARNING: TLS certificate verification is disabled.");
        }
        this->RegisterWithIrc(server);
        return;
    }

    // Leave nonblocking handshakes pending until the next socket event.
    int error = SSL_get_error(server.ssl, result);
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
        return;
    }
    this->ConnectionFailed(server, OpenSslError("TLS handshake failed"));
}

void IrcClientFrame::StartTls(Server &server) {
    // Configure TLS 1.2 or newer and the selected trust policy.
    server.ssl_context = SSL_CTX_new(TLS_client_method());
    if (server.ssl_context == nullptr || SSL_CTX_set_min_proto_version(server.ssl_context, TLS1_2_VERSION) != 1) {
        this->ConnectionFailed(server, OpenSslError("Could not initialize TLS"));
        return;
    }
    bool system_verification = server.config.verify_tls && server.config.tls_fingerprint.empty();
    if (system_verification && SSL_CTX_set_default_verify_paths(server.ssl_context) != 1) {
        this->ConnectionFailed(server, OpenSslError("Could not load TLS certificate authorities"));
        return;
    }
    SSL_CTX_set_verify(server.ssl_context, system_verification ? SSL_VERIFY_PEER : SSL_VERIFY_NONE, nullptr);

    // Load the optional client certificate as a complete key pair.
    if (!server.config.client_certificate.empty() &&
            (SSL_CTX_use_certificate_chain_file(
                     server.ssl_context, server.config.client_certificate.c_str()) != 1 ||
                    SSL_CTX_use_PrivateKey_file(
                            server.ssl_context, server.config.client_key.c_str(), SSL_FILETYPE_PEM) != 1 ||
                    SSL_CTX_check_private_key(server.ssl_context) != 1)) {
        this->ConnectionFailed(server, OpenSslError("Could not load the TLS client certificate"));
        return;
    }

    // Attach OpenSSL to the connected nonblocking socket and begin the handshake.
    server.ssl = SSL_new(server.ssl_context);
    if (server.ssl == nullptr || SSL_set_tlsext_host_name(server.ssl, server.active_host.c_str()) != 1 ||
            SSL_set_fd(server.ssl, static_cast<int>(server.socket->GetSocket())) != 1) {
        this->ConnectionFailed(server, OpenSslError("Could not initialize the TLS connection"));
        return;
    }
    server.connection_stage = "TLS handshake";
    server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    this->ContinueTlsHandshake(server);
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

    // Resolve the selected host to the appropriate socket address type.
    std::unique_ptr<wxSockAddress> address;
#if wxUSE_IPV6
    if (server.active_host.find(':') != std::string::npos) {
        auto ipv6 = std::make_unique<wxIPV6address>();
        if (ipv6->Hostname(wxString::FromUTF8(server.active_host)) && ipv6->Service(server.config.port)) {
            address = std::move(ipv6);
        }
    } else
#endif
    {
        auto ipv4 = std::make_unique<wxIPV4address>();
        if (ipv4->Hostname(wxString::FromUTF8(server.active_host)) && ipv4->Service(server.config.port)) {
            address = std::move(ipv4);
        }
    }
    if (address == nullptr) {
        this->Append(server, "", "DNS lookup failed for " + wxString::FromUTF8(server.active_host) + ".");
        this->ScheduleReconnect(server);
        return;
    }

    // Start an asynchronous connection owned by this server entry.
    server.socket = new wxSocketClient;
    server.socket->SetClientData(&server);
    server.socket->SetEventHandler(*this, ID_ServerSocket);
    int notifications = wxSOCKET_CONNECTION_FLAG | wxSOCKET_INPUT_FLAG | wxSOCKET_LOST_FLAG;
    if (server.config.tls) {
        notifications |= wxSOCKET_OUTPUT_FLAG;
    }
    server.socket->SetNotify(notifications);
    server.socket->SetFlags(wxSOCKET_NOWAIT);
    server.socket->Notify(true);
    server.state = ConnectionState::Connecting;
    server.connection_stage = "TCP connection";
    server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);

    // Reset transport queues and capability negotiation state.
    server.tls_outgoing.clear();
    server.outgoing.clear();
    server.send_tokens = 4;
    server.send_tokens_at = std::chrono::steady_clock::now();
    server.received.clear();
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

    // Publish the attempt and start the asynchronous TCP connection.
    this->CleanupTls(server);
    this->UpdateServerLabel(server);
    this->Append(
            server,
            "",
            "Connecting to " + wxString::FromUTF8(server.active_host) + ":" +
                    std::to_string(server.config.port) + "...");
    server.socket->Connect(*address, false);
}

void IrcClientFrame::Disconnect(Server &server, const wxString &reason) {
    // Persist the user's intent and final history boundary.
    server.desired_connected = false;
    server.reconnect_timer->Stop();
    if (server.state == ConnectionState::Connected) {
        server.history_since = CurrentTimestamp();
    }
    if (server.saved) {
        this->SaveServers();
    }

    // Shut down the active transport without scheduling a reconnect.
    if (server.socket != nullptr) {
        if (server.tls_ready) {
            SSL_shutdown(server.ssl);
        }
        this->CleanupTls(server);
        server.socket->Notify(false);
        server.socket->Close();
        server.socket->Destroy();
        server.socket = nullptr;
    }

    // Publish the offline state and discard pending output.
    if (server.state != ConnectionState::Disconnected) {
        this->Append(server, "", reason);
    }
    server.state = ConnectionState::Disconnected;
    this->UpdateServerLabel(server);
    this->SetChannelsOffline(server);
    server.outgoing.clear();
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

void IrcClientFrame::FlushTlsOutput(Server &server) {
    while (!server.tls_outgoing.empty()) {
        int written = SSL_write(server.ssl, server.tls_outgoing.data(), server.tls_outgoing.size());
        if (written > 0) {
            server.tls_outgoing.erase(0, written);
            BIO_flush(SSL_get_wbio(server.ssl));
            continue;
        }
        int error = SSL_get_error(server.ssl, written);
        if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
            return;
        }
        this->ConnectionFailed(server, OpenSslError("TLS write failed"));
        return;
    }
}

void IrcClientFrame::SendNow(Server &server, const std::string &line) {
    if (server.socket == nullptr || !server.socket->IsConnected()) {
        this->Append(server, "", "Not connected.");
        return;
    }
    auto data = line + "\r\n";
    if (server.config.tls) {
        if (!server.tls_ready) {
            return;
        }
        server.tls_outgoing += data;
        this->FlushTlsOutput(server);
    } else {
        server.socket->Write(data.data(), data.size());
    }
}

void IrcClientFrame::DrainOutgoing(Server &server) {
    // Refill two tokens per second up to a four-message burst.
    auto now = std::chrono::steady_clock::now();
    if (server.send_tokens_at.time_since_epoch().count() == 0) {
        server.send_tokens_at = now;
    }
    server.send_tokens = std::min(
            4.0,
            server.send_tokens +
                    std::chrono::duration<double>(now - server.send_tokens_at).count() * 2.0);
    server.send_tokens_at = now;

    // Send queued lines while tokens and the connection remain available.
    while (server.send_tokens >= 1 && !server.outgoing.empty()) {
        auto line = std::move(server.outgoing.front());
        server.outgoing.pop_front();
        server.send_tokens -= 1;
        this->SendNow(server, line);
        if (server.socket == nullptr) {
            return;
        }
    }
}

void IrcClientFrame::Send(Server &server, const std::string &line) {
    // Reject protocol overflow and unbounded client-side queueing.
    if (line.size() > 510) {
        this->Append(server, "", "IRC command exceeds the 512-byte protocol limit.");
        return;
    }
    if (server.outgoing.size() >= 100) {
        this->Append(server, "", "Outgoing message queue is full.");
        return;
    }
    server.outgoing.push_back(line);
    this->DrainOutgoing(server);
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
    if (server.enabled_capabilities.count("echo-message") != 0) {
        return;
    }
    BufferMessage message;
    message.timestamp = CurrentTimestamp();
    message.sender = server.config.nickname;
    message.target = target;
    message.type = action ? MessageType::Action : MessageType::Chat;
    message.text = text;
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
            "userhost-in-names", "draft/channel-rename", "draft/message-redaction"}) {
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

void IrcClientFrame::ReadSocket(Server &server) {
    // Drain currently available TLS or plain socket bytes.
    char buffer[4096];
    bool received_data = false;
    if (server.config.tls) {
        while (true) {
            int count = SSL_read(server.ssl, buffer, sizeof(buffer));
            if (count > 0) {
                server.received.append(buffer, count);
                received_data = true;
                continue;
            }
            int error = SSL_get_error(server.ssl, count);
            if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
                break;
            }
            this->ConnectionFailed(server, OpenSslError("TLS read failed"));
            return;
        }
    } else {
        do {
            server.socket->Read(buffer, sizeof(buffer));
            server.received.append(buffer, server.socket->LastCount());
            received_data = received_data || server.socket->LastCount() != 0;
        } while (server.socket->LastCount() == sizeof(buffer));
    }
    if (received_data) {
        server.last_received = std::chrono::steady_clock::now();
    }

    // Parse and dispatch each complete IRC line from the receive buffer.
    for (auto &line : ExtractIrcLines(server.received)) {
        this->HandleMessage(server, IrcMessage::Parse(line));
    }
}

void IrcClientFrame::OnSocket(wxSocketEvent &event) {
    // Route readiness notifications through the current transport stage.
    auto socket = event.GetSocket();
    auto server = static_cast<Server *>(socket->GetClientData());
    if (event.GetSocketEvent() == wxSOCKET_CONNECTION) {
        if (server->config.tls) {
            this->StartTls(*server);
        } else {
            this->RegisterWithIrc(*server);
        }
    } else if (event.GetSocketEvent() == wxSOCKET_OUTPUT && server->ssl != nullptr) {
        if (server->tls_ready) {
            this->FlushTlsOutput(*server);
        } else {
            this->ContinueTlsHandshake(*server);
        }
    } else if (event.GetSocketEvent() == wxSOCKET_INPUT) {
        if (server->ssl != nullptr && !server->tls_ready) {
            this->ContinueTlsHandshake(*server);
        } else {
            this->ReadSocket(*server);
        }
    } else if (event.GetSocketEvent() == wxSOCKET_LOST) {
        // Publish an unexpected close and schedule failover when requested.
        this->CleanupTls(*server);
        server->socket = nullptr;
        bool was_connected = server->state == ConnectionState::Connected;
        if (was_connected) {
            server->history_since = CurrentTimestamp();
        }
        server->state = ConnectionState::Disconnected;
        server->outgoing.clear();
        this->UpdateServerLabel(*server);
        this->SetChannelsOffline(*server);
        auto reason = was_connected ? wxString("Connection closed.") :
                "TCP connection failed (socket error " + std::to_string(socket->LastError()) + ").";
        this->Append(*server, "", reason);
        if (server->saved) {
            this->SaveServers();
        }
        socket->Destroy();
        this->ScheduleReconnect(*server);
    }
}

void IrcClientFrame::OnTlsPoll(wxTimerEvent &event) {
    // Advance queued writes, TLS handshakes, and TLS reads without blocking.
    for (auto &server : this->servers_) {
        if (server->socket != nullptr && !server->outgoing.empty()) {
            this->DrainOutgoing(*server);
        }
        if (!server->config.tls || server->socket == nullptr || server->ssl == nullptr) {
            continue;
        }
        if (server->tls_ready) {
            this->FlushTlsOutput(*server);
            if (server->socket == nullptr) {
                continue;
            }
            this->ReadSocket(*server);
        } else {
            this->ContinueTlsHandshake(*server);
        }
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
            this->DisplaySelection();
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
            this->SendNow(*server, "PING " + server->ping_token);
        }
    }

    // Summarize the selected server's connection health in the status bar.
    auto server = this->SelectedServer();
    if (server == nullptr) {
        this->SetStatusText("No server selected");
    } else if (server->state == ConnectionState::Disconnected) {
        this->SetStatusText("Disconnected");
    } else if (server->state == ConnectionState::Connecting) {
        this->SetStatusText("Connecting");
    } else {
        auto age = std::chrono::duration_cast<std::chrono::seconds>(now - server->last_received).count();
        wxString ping = server->ping_token.empty() ? std::to_string(server->ping_ms) + " ms" : "waiting";
        this->SetStatusText("Connected | Ping " + ping + " | Last server message " +
                std::to_string(age) + " s ago");
    }
}
