#include "ircclientframe_internal.h"

#if !defined(__WXMSW__)
#include "../graphics/appicon/appicon.xpm"
#endif

#include <wx/fileconf.h>
#include <wx/socket.h>

namespace {
std::string EscapeRuntimePathComponent(const std::string &value) {
    const char hex[] = "0123456789ABCDEF";
    std::string result;
    for (unsigned char byte : value) {
        if (std::isalnum(byte) || byte == '.' || byte == '-' || byte == '_') {
            result += static_cast<char>(byte);
        } else {
            result += '%';
            result += hex[byte >> 4];
            result += hex[byte & 0x0f];
        }
    }
    return result;
}
}  // namespace

IrcClientFrame::IrcClientFrame(
            wxConfigBase *config,
            std::string config_path,
            std::string state_path,
            std::string history_path,
            bool show_config_name) :
            wxFrame(
                    nullptr,
                    wxID_ANY,
                    show_config_name ? "IRC Client - " + wxFileName(wxString::FromUTF8(config_path)).GetName() :
                                       "IRC Client"),
            config_(config),
            config_path_(std::move(config_path)),
            state_(std::make_unique<wxFileConfig>(
                    "ircclient-state",
                    wxEmptyString,
                    wxString::FromUTF8(state_path),
                    wxEmptyString,
                    wxCONFIG_USE_LOCAL_FILE)),
            local_history_(std::move(history_path)),
            local_history_worker_(std::make_unique<LocalHistoryWorker>(
                    &this->local_history_, this, ID_LocalHistoryEvent)),
            local_history_enabled_(config->ReadBool("/local_history", false)) {
    // Build and size the native frame before loading application state.
    this->CreateMenus();
    this->CreateContent();
    this->ApplyIcon();
    this->SetMinSize(wxSize(720, 480));

    // Restore runtime window geometry without touching the user profile.
    this->SetSize(wxSize(
            std::max<long>(720, this->state_->ReadLong("/window/width", 1000)),
            std::max<long>(480, this->state_->ReadLong("/window/height", 650))));
    if (this->state_->HasEntry("/window/x") && this->state_->HasEntry("/window/y")) {
        this->SetPosition(wxPoint(
                this->state_->ReadLong("/window/x", 0),
                this->state_->ReadLong("/window/y", 0)));
    } else {
        this->Centre();
    }
    this->CreateStatusBar();

    // Start the transport response and connection health event loops.
    this->Bind(wxEVT_THREAD, &IrcClientFrame::OnTransportEvent, this, ID_TransportEvent);
    this->Bind(wxEVT_THREAD, &IrcClientFrame::OnLocalHistoryEvent, this, ID_LocalHistoryEvent);
    this->Bind(wxEVT_ACTIVATE, &IrcClientFrame::OnActivate, this);
    this->health_timer_.Bind(wxEVT_TIMER, &IrcClientFrame::OnHealthTimer, this);
    this->health_timer_.Start(1000);

    // Initialize wx networking on the main thread before creating transport workers.
    wxSocketBase::Initialize();

    // Restore a supported, bounded profile and its initial transcript.
    auto protocol_trace_lines = this->config_->ReadLong("/protocol_trace_lines", 2000);
    if (protocol_trace_lines < 100 || protocol_trace_lines > 100000) {
        this->config_warning_ =
                "The protocol trace limit was outside the supported range and was clamped.\n";
    }
    this->protocol_trace_limit_ = std::clamp<long>(protocol_trace_lines, 100, 100000);
    auto schema_version = this->config_->ReadLong("/schema_version", 1);
    if (schema_version == 1) {
        this->LoadIgnoreRules();
        this->LoadServers();
    } else {
        this->config_warning_ = "This profile uses unsupported schema version " +
                std::to_string(schema_version) + ". No profile settings were loaded.";
    }
    this->ShowWelcome();

    // Focus navigation and reconnect saved servers after the frame is ready.
    this->CallAfter([this]() {
        if (!this->config_warning_.empty()) {
            wxMessageBox(
                    this->config_warning_,
                    "Profile Warning",
                    wxOK | wxICON_WARNING,
                    this);
        }
        if (!this->servers_.empty()) {
            this->tree_->SelectItem(this->servers_.front()->tree_item);
        }
        this->tree_->SetFocus();
        for (auto &server : this->servers_) {
            if (!server->desired_connected) {
                continue;
            }
            if (this->GetAuthenticationPassword(*server)) {
                this->StartConnection(*server);
            } else {
                server->desired_connected = false;
                this->SaveServers();
            }
        }
    });
}

IrcClientFrame::~IrcClientFrame() {
    // Stop callbacks before saving or releasing server resources.
    this->health_timer_.Stop();
    this->local_history_worker_->Shutdown();

    // Save runtime geometry separately from deliberate profile settings.
    auto position = this->GetPosition();
    auto size = this->GetSize();
    this->state_->Write("/window/x", position.x);
    this->state_->Write("/window/y", position.y);
    this->state_->Write("/window/width", size.x);
    this->state_->Write("/window/height", size.y);
    this->state_->Write("/window/channel_width", this->channel_splitter_->GetSashPosition());
    this->state_->Write(
            "/window/people_width",
            this->people_splitter_->GetClientSize().x -
                    this->people_splitter_->GetSashPosition() -
                    this->people_splitter_->GetSashSize());
    this->state_->Flush();

    // Join transport workers before their server state or event target disappears.
    for (auto &server : this->servers_) {
        server->transport->Shutdown();
    }
    wxSocketBase::Shutdown();
}

void IrcClientFrame::CreateMenus() {
    auto *menu_bar = new wxMenuBar;

    // Build the server-management menu.
    auto *server_menu = new wxMenu;
    server_menu->Append(ID_AddServer, "&Add Server...\tCtrl-N");
    server_menu->Append(ID_EditServer, "&Edit Server...");
    server_menu->Append(ID_ConnectServer, "&Connect");
    server_menu->Append(ID_DisconnectServer, "Disconnec&t\tCtrl-D");
    server_menu->Append(ID_JoinChannel, "&Join Channel...\tCtrl-J");
    server_menu->Append(ID_ProtocolTrace, "&Protocol Trace...");
    server_menu->Append(ID_DeleteServer, "&Delete Server...");
    server_menu->Append(ID_ShowCertificate, "TLS &Certificate...");
    server_menu->AppendSeparator();
    server_menu->Append(wxID_EXIT, "E&xit\tCtrl-Q");
    menu_bar->Append(server_menu, "&Server");

    // Build the search and preferences menu.
    auto *edit_menu = new wxMenu;
    edit_menu->Append(ID_FindBuffer, "&Find in Buffer...\tCtrl-F");
    edit_menu->Append(ID_FindNext, "Find &Next\tF3");
    edit_menu->Append(ID_FindPrevious, "Find &Previous\tShift-F3");
    edit_menu->Append(ID_FindAllBuffers, "Find in &All Buffers...\tCtrl-Shift-F");
    edit_menu->AppendSeparator();
    edit_menu->Append(ID_IgnoreRules, "&Ignore Rules...");
    edit_menu->Append(wxID_PREFERENCES);
    menu_bar->Append(edit_menu, "&Edit");

    // Build the help and application-information menu.
    auto *help_menu = new wxMenu;
    help_menu->Append(ID_ShowCommands, "&Commands...");
    help_menu->Append(ID_ShowLicenses, "&Licenses");
    help_menu->Append(wxID_ABOUT);
    menu_bar->Append(help_menu, "&Help");

    // Route each menu action to the frame handler.
    this->SetMenuBar(menu_bar);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnAddServer, this, ID_AddServer);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnEditServer, this, ID_EditServer);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnConnectServer, this, ID_ConnectServer);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnDisconnectServer, this, ID_DisconnectServer);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnDeleteServer, this, ID_DeleteServer);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnProtocolTrace, this, ID_ProtocolTrace);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnShowCertificate, this, ID_ShowCertificate);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnJoinChannel, this, ID_JoinChannel);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnFindBuffer, this, ID_FindBuffer);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnFindNext, this, ID_FindNext);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnFindPrevious, this, ID_FindPrevious);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnFindAllBuffers, this, ID_FindAllBuffers);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnIgnoreRules, this, ID_IgnoreRules);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnSettings, this, wxID_PREFERENCES);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnExit, this, wxID_EXIT);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnShowLicenses, this, ID_ShowLicenses);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnShowCommands, this, ID_ShowCommands);
    this->Bind(wxEVT_MENU, &IrcClientFrame::OnAbout, this, wxID_ABOUT);
}

void IrcClientFrame::CreateContent() {
    // Create the three panes before populating their controls.
    auto *panel = new wxPanel(this);
    auto *window_sizer = new wxBoxSizer(wxVERTICAL);
    this->channel_splitter_ = new SubtleSplitterWindow(
            panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE);
    this->people_splitter_ = new SubtleSplitterWindow(
            this->channel_splitter_, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSP_LIVE_UPDATE);
    auto *channel_panel = new wxPanel(this->channel_splitter_);
    auto *chat_panel = new wxPanel(this->people_splitter_);
    auto *people_panel = new wxPanel(this->people_splitter_);

    // Show saved servers and their conversations on the left.
    auto *tree_sizer = new wxBoxSizer(wxVERTICAL);
    this->buffer_filter_ = new wxSearchCtrl(channel_panel, wxID_ANY);
    this->buffer_filter_->SetHint("Filter buffers");
    this->buffer_filter_->ShowCancelButton(true);
    this->buffer_filter_->Bind(wxEVT_TEXT, [this](wxCommandEvent &event) {
        this->RebuildTree();
    });
    tree_sizer->Add(this->buffer_filter_, 0, wxEXPAND | wxBOTTOM, 4);
    this->tree_ = new wxTreeCtrl(
            channel_panel,
            wxID_ANY,
            wxDefaultPosition,
            wxSize(200, -1),
            wxTR_HIDE_ROOT | wxTR_HAS_BUTTONS | wxTR_NO_LINES | wxTR_SINGLE);
    this->tree_root_ = this->tree_->AddRoot("Servers");
    this->tree_->Bind(wxEVT_TREE_SEL_CHANGED, &IrcClientFrame::OnTreeSelection, this);
    this->tree_->Bind(wxEVT_TREE_ITEM_MENU, &IrcClientFrame::OnTreeMenu, this);
    this->tree_->Bind(wxEVT_KEY_DOWN, &IrcClientFrame::OnTreeKeyDown, this);
    tree_sizer->Add(this->tree_, 1, wxEXPAND);
    channel_panel->SetSizer(tree_sizer);

    // Keep the conversation and message entry in the center.
    auto *chat_sizer = new wxBoxSizer(wxVERTICAL);
    auto *topic_sizer = new wxBoxSizer(wxHORIZONTAL);
    this->topic_ = new wxTextCtrl(chat_panel, wxID_ANY, wxEmptyString,
            wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
    topic_sizer->Add(this->topic_, 1, wxEXPAND | wxRIGHT, 4);
    this->topic_view_button_ = new wxButton(chat_panel, wxID_ANY, "&View...");
    this->topic_view_button_->Enable(false);
    this->topic_view_button_->Bind(wxEVT_BUTTON, &IrcClientFrame::OnViewTopic, this);
    topic_sizer->Add(this->topic_view_button_, 0, wxRIGHT, 4);
    this->topic_button_ = new wxButton(chat_panel, wxID_ANY, "&Change...");
    this->topic_button_->Enable(false);
    this->topic_button_->Bind(wxEVT_BUTTON, &IrcClientFrame::OnChangeTopic, this);
    topic_sizer->Add(this->topic_button_);
    chat_sizer->Add(topic_sizer, 0, wxEXPAND | wxBOTTOM, 4);

    this->chat_output_ = new TranscriptTextCtrl(
            chat_panel,
            wxID_ANY,
            wxEmptyString,
            wxDefaultPosition,
            wxDefaultSize,
            wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2 | wxTE_AUTO_URL);
    this->chat_output_->Bind(wxEVT_MOUSEWHEEL, &IrcClientFrame::OnChatMouseWheel, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_TOP, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_BOTTOM, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_LINEUP, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_LINEDOWN, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_PAGEUP, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_PAGEDOWN, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_SCROLLWIN_THUMBRELEASE, &IrcClientFrame::OnChatScroll, this);
    this->chat_output_->Bind(wxEVT_CHAR_HOOK, &IrcClientFrame::OnChatCharacter, this);
    this->chat_output_->Bind(wxEVT_CONTEXT_MENU, &IrcClientFrame::OnChatContextMenu, this);
    this->chat_output_->Bind(wxEVT_TEXT_URL, &IrcClientFrame::OnTextUrl, this);
    this->chat_output_->Bind(wxEVT_SIZE, &IrcClientFrame::OnChatSize, this);
    chat_sizer->Add(this->chat_output_, 1, wxEXPAND | wxBOTTOM, 4);
    this->input_ = new wxTextCtrl(
            chat_panel,
            wxID_ANY,
            wxEmptyString,
            wxDefaultPosition,
            wxSize(-1, 70),
            wxTE_MULTILINE | wxTE_PROCESS_ENTER);
    this->input_->SetHint("Type a message, /join #channel, or /query nickname");
    this->input_->Bind(wxEVT_KEY_DOWN, &IrcClientFrame::OnInputKeyDown, this);
    this->input_->Bind(wxEVT_TEXT, &IrcClientFrame::OnInputChanged, this);
    chat_sizer->Add(this->input_, 0, wxEXPAND);
    chat_panel->SetSizer(chat_sizer);

    // Use a fixed-width font for conversation text and message composition.
    wxFont chat_font(wxFontInfo(this->GetFont().GetPointSize()).Family(wxFONTFAMILY_TELETYPE));
    this->chat_output_->SetFont(chat_font);
    this->input_->SetFont(chat_font);

    // Show the people in the active channel on the right.
    auto *people_sizer = new wxBoxSizer(wxVERTICAL);
    this->people_ = new wxListBox(people_panel, wxID_ANY);
    this->people_->Bind(wxEVT_CONTEXT_MENU, &IrcClientFrame::OnPeopleMenu, this);
    this->people_->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent &event) {
        auto server = this->SelectedServer();
        if (server != nullptr && event.GetSelection() != wxNOT_FOUND) {
            auto nick = this->people_->GetString(event.GetSelection()).ToStdString(wxMBConvUTF8());
            while (!nick.empty() && server->prefix_symbols.find(nick[0]) != std::string::npos) {
                nick.erase(0, 1);
            }
            nick = nick.substr(0, nick.find(' '));
            this->Query(*server, nick);
        }
    });
    people_sizer->Add(this->people_, 1, wxEXPAND);
    people_panel->SetSizer(people_sizer);

    // Let both sidebars be resized while the chat area absorbs window resizing.
    this->people_splitter_->SetMinimumPaneSize(80);
    this->people_splitter_->SetSashGravity(1.0);
    this->people_splitter_->SplitVertically(
            chat_panel,
            people_panel,
            -(std::max<long>(80, this->state_->ReadLong("/window/people_width", 180)) +
                    this->people_splitter_->GetSashSize()));
    this->channel_splitter_->SetMinimumPaneSize(80);
    this->channel_splitter_->SetSashGravity(0.0);
    this->channel_splitter_->SplitVertically(
            channel_panel,
            this->people_splitter_,
            std::max<long>(80, this->state_->ReadLong("/window/channel_width", 200)));
    window_sizer->Add(this->channel_splitter_, 1, wxEXPAND | wxALL, 4);
    panel->SetSizer(window_sizer);
}

void IrcClientFrame::LoadIgnoreRules() {
    // Load unexpired rules from their indexed config entries.
    auto count = this->config_->ReadLong("/ignore_rules/count", 0);
    if (count < 0 || count > 1000) {
        this->config_warning_ += "The ignore-rule count was outside the supported range and was truncated.\n";
        count = std::clamp<long>(count, 0, 1000);
    }
    for (long i = 0; i < count; ++i) {
        auto path = "/ignore_rules/" + std::to_string(i);
        IgnoreRule rule;
        rule.network = this->config_->Read(path + "/network", "").ToStdString(wxMBConvUTF8());
        rule.target = this->config_->Read(path + "/target", "").ToStdString(wxMBConvUTF8());
        rule.nick = this->config_->Read(path + "/nick", "").ToStdString(wxMBConvUTF8());
        rule.account = this->config_->Read(path + "/account", "").ToStdString(wxMBConvUTF8());
        rule.hostmask = this->config_->Read(path + "/hostmask", "").ToStdString(wxMBConvUTF8());
        rule.type = this->config_->Read(path + "/type", "all").ToStdString(wxMBConvUTF8());
        rule.text = this->config_->Read(path + "/text", "").ToStdString(wxMBConvUTF8());
        rule.expires = this->config_->ReadLong(path + "/expires", 0);
        if (rule.expires == 0 || rule.expires > std::time(nullptr)) {
            this->ignore_rules_.push_back(std::move(rule));
        }
    }
}

void IrcClientFrame::SaveIgnoreRules() {
    // Replace the indexed group with the current in-memory rules.
    this->config_->SetPath("/");
    this->config_->Write("/schema_version", 1L);
    this->config_->DeleteGroup("ignore_rules");
    this->config_->Write("/ignore_rules/count", static_cast<long>(this->ignore_rules_.size()));
    for (size_t i = 0; i < this->ignore_rules_.size(); ++i) {
        auto path = "/ignore_rules/" + std::to_string(i);
        auto &rule = this->ignore_rules_[i];
        this->config_->Write(path + "/network", wxString::FromUTF8(rule.network));
        this->config_->Write(path + "/target", wxString::FromUTF8(rule.target));
        this->config_->Write(path + "/nick", wxString::FromUTF8(rule.nick));
        this->config_->Write(path + "/account", wxString::FromUTF8(rule.account));
        this->config_->Write(path + "/hostmask", wxString::FromUTF8(rule.hostmask));
        this->config_->Write(path + "/type", wxString::FromUTF8(rule.type));
        this->config_->Write(path + "/text", wxString::FromUTF8(rule.text));
        this->config_->Write(path + "/expires", rule.expires);
    }
    this->config_->Flush();
}

bool IrcClientFrame::ShouldIgnore(const Server &server, const BufferMessage &message) const {
    // Match empty patterns universally and non-empty patterns as wildcards.
    auto matches = [](const std::string &pattern, const std::string &value) {
        return pattern.empty() || wxMatchWild(
                wxString::FromUTF8(Lowercase(pattern)), wxString::FromUTF8(Lowercase(value)), false);
    };
    auto type = message.type == MessageType::Chat ? "chat" :
            message.type == MessageType::Notice ? "notice" :
            message.type == MessageType::Action ? "action" :
            message.type == MessageType::Join ? "join" :
            message.type == MessageType::Part ? "part" :
            message.type == MessageType::Error ? "error" : "status";

    // Apply the structured fields before the optional text predicate.
    for (auto &rule : this->ignore_rules_) {
        if (rule.expires != 0 && rule.expires <= std::time(nullptr)) {
            continue;
        }
        if (!matches(rule.network, server.config.name) || !matches(rule.target, message.target) ||
                !matches(rule.nick, message.sender) || !matches(rule.account, message.account) ||
                !matches(rule.hostmask, message.source) || (rule.type != "all" && rule.type != type)) {
            continue;
        }
        if (rule.text.empty()) {
            return true;
        }

        // Match message text as a case-insensitive literal substring.
        auto text = StripIrcFormatting(message.text);
        if (Lowercase(text).find(Lowercase(rule.text)) != std::string::npos) {
            return true;
        }
    }
    return false;
}

bool IrcClientFrame::ShouldHideMessage(const Server &server, const BufferMessage &message) const {
    return this->config_->ReadBool("/hide_histserv_events", false) &&
            IrcEquals(message.sender, "HistServ", server.case_mapping) &&
            IsNoisyHistServText(message.text);
}

void IrcClientFrame::LoadServers() {
    // Reconstruct each valid saved server profile.
    bool malformed_server = false;
    bool truncated_channels = false;
    bool truncated_queries = false;
    bool truncated_discovered_queries = false;
    long count = this->config_->ReadLong("/servers/count", 0);
    if (count < 0 || count > 100) {
        this->config_warning_ += "The server count was outside the supported range and was truncated.\n";
        count = std::clamp<long>(count, 0, 100);
    }
    for (long i = 0; i < count; ++i) {
        std::string path = "/servers/" + std::to_string(i);
        ServerConfig server;
        server.name = this->config_->Read(path + "/name", "").ToStdString(wxMBConvUTF8());
        server.host = this->config_->Read(path + "/host", "").ToStdString(wxMBConvUTF8());
        server.port = this->config_->ReadLong(path + "/port", 6697);
        server.nickname = this->config_->Read(path + "/nickname", "").ToStdString(wxMBConvUTF8());
        server.account = this->config_->Read(path + "/account", "").ToStdString(wxMBConvUTF8());
        server.tls = this->config_->ReadBool(path + "/tls", server.port != 6667);
        server.verify_tls = this->config_->ReadBool(path + "/verify_tls", true);
        server.tls_fingerprint = this->config_->Read(path + "/tls_fingerprint", "").ToStdString(wxMBConvUTF8());
        server.client_certificate = this->config_->Read(path + "/client_certificate", "").ToStdString(wxMBConvUTF8());
        server.client_key = this->config_->Read(path + "/client_key", "").ToStdString(wxMBConvUTF8());
        server.proxy_type = this->config_->Read(path + "/proxy_type", "").ToStdString(wxMBConvUTF8());
        server.proxy_host = this->config_->Read(path + "/proxy_host", "").ToStdString(wxMBConvUTF8());
        server.proxy_port = this->config_->ReadLong(path + "/proxy_port", 0);
        if (server.proxy_type != "socks5" && server.proxy_type != "http") {
            server.proxy_type.clear();
        }
        if (!server.proxy_type.empty() &&
                (server.proxy_host.empty() || server.proxy_port < 1 || server.proxy_port > 65535)) {
            malformed_server = true;
            continue;
        }
        if (server.name.empty() || server.host.empty() || server.nickname.empty() ||
                server.port < 1 || server.port > 65535) {
            malformed_server = true;
            continue;
        }

        auto saved_server = this->AddServer(server, true);
        saved_server->desired_connected = this->config_->ReadBool(path + "/desired_connected", false);
        saved_server->history_since = this->state_->Read(
                this->RuntimeServerPath(server) + "/history_since", "").ToStdString(wxMBConvUTF8());

        // Restore ordered channel buffers and their desired membership.
        long channel_count = this->config_->ReadLong(path + "/channels/count", 0);
        if (channel_count < 0 || channel_count > 2000) {
            truncated_channels = true;
            channel_count = std::clamp<long>(channel_count, 0, 2000);
        }
        for (long channel = 0; channel < channel_count; ++channel) {
            auto name = this->config_->Read(
                    path + "/channels/" + std::to_string(channel), "").ToStdString(wxMBConvUTF8());
            if (!name.empty()) {
                saved_server->config.channels.push_back(name);
                auto &buffer = this->EnsureBuffer(*saved_server, name, BufferKind::Channel);
                buffer.desired_joined = this->config_->ReadBool(
                        path + "/channels/" + std::to_string(channel) + "/joined", true);
            }
        }

        // Restore ordered direct-message buffers.
        long query_count = this->config_->ReadLong(path + "/queries/count", 0);
        if (query_count < 0 || query_count > 2000) {
            truncated_queries = true;
            query_count = std::clamp<long>(query_count, 0, 2000);
        }
        for (long query = 0; query < query_count; ++query) {
            auto name = this->config_->Read(
                    path + "/queries/" + std::to_string(query), "").ToStdString(wxMBConvUTF8());
            if (!name.empty()) {
                saved_server->config.queries.push_back(name);
                this->EnsureBuffer(*saved_server, name, BufferKind::Query);
            }
        }

        // Restore automatically discovered conversations from runtime state.
        auto runtime_path = this->RuntimeServerPath(server) + "/queries";
        long discovered_count = this->state_->ReadLong(runtime_path + "/count", 0);
        if (discovered_count < 0 || discovered_count > 2000) {
            truncated_discovered_queries = true;
            discovered_count = std::clamp<long>(discovered_count, 0, 2000);
        }
        for (long query = 0; query < discovered_count; ++query) {
            auto name = this->state_->Read(
                    runtime_path + "/" + std::to_string(query), "").ToStdString(wxMBConvUTF8());
            auto configured = std::find_if(
                    saved_server->config.queries.begin(),
                    saved_server->config.queries.end(),
                    [&](const auto &candidate) {
                        return IrcEquals(candidate, name, saved_server->case_mapping);
                    });
            if (!name.empty() && configured == saved_server->config.queries.end()) {
                saved_server->discovered_queries.push_back(name);
                this->EnsureBuffer(*saved_server, name, BufferKind::Query);
            }
        }
    }

    // Report each malformed section once after retaining its safe subset.
    if (malformed_server) {
        this->config_warning_ += "One or more malformed server entries were ignored.\n";
    }
    if (truncated_channels) {
        this->config_warning_ += "One or more channel counts were truncated to 2000.\n";
    }
    if (truncated_queries) {
        this->config_warning_ += "One or more query counts were truncated to 2000.\n";
    }
    if (truncated_discovered_queries) {
        this->config_warning_ += "One or more discovered-query counts were truncated to 2000.\n";
    }
}

void IrcClientFrame::SaveServers() {
    // Replace the saved server group with a coherent snapshot.
    this->config_->SetPath("/");
    this->config_->Write("/schema_version", 1L);
    this->config_->DeleteGroup("servers");

    long saved_count = 0;
    for (auto &server : this->servers_) {
        if (!server->saved) {
            continue;
        }

        std::string path = "/servers/" + std::to_string(saved_count);
        this->config_->Write(path + "/name", wxString::FromUTF8(server->config.name));
        this->config_->Write(path + "/host", wxString::FromUTF8(server->config.host));
        this->config_->Write(path + "/port", server->config.port);
        this->config_->Write(path + "/nickname", wxString::FromUTF8(server->config.nickname));
        this->config_->Write(path + "/account", wxString::FromUTF8(server->config.account));
        this->config_->Write(path + "/tls", server->config.tls);
        this->config_->Write(path + "/verify_tls", server->config.verify_tls);
        this->config_->Write(path + "/tls_fingerprint", wxString::FromUTF8(server->config.tls_fingerprint));
        this->config_->Write(path + "/client_certificate", wxString::FromUTF8(server->config.client_certificate));
        this->config_->Write(path + "/client_key", wxString::FromUTF8(server->config.client_key));
        if (!server->config.proxy_type.empty()) {
            this->config_->Write(path + "/proxy_type", wxString::FromUTF8(server->config.proxy_type));
            this->config_->Write(path + "/proxy_host", wxString::FromUTF8(server->config.proxy_host));
            this->config_->Write(path + "/proxy_port", server->config.proxy_port);
        }
        this->config_->Write(path + "/desired_connected", server->desired_connected);

        // Persist channels in tree order together with their desired membership.
        this->config_->Write(path + "/channels/count", static_cast<long>(server->config.channels.size()));
        for (size_t channel = 0; channel < server->config.channels.size(); ++channel) {
            this->config_->Write(
                    path + "/channels/" + std::to_string(channel),
                    wxString::FromUTF8(server->config.channels[channel]));
            auto buffer = this->FindBuffer(*server, server->config.channels[channel]);
            if (buffer != nullptr) {
                this->config_->Write(
                        path + "/channels/" + std::to_string(channel) + "/joined",
                        buffer->desired_joined);
            }
        }

        // Persist direct-message buffers in their configured order.
        this->config_->Write(path + "/queries/count", static_cast<long>(server->config.queries.size()));
        for (size_t query = 0; query < server->config.queries.size(); ++query) {
            this->config_->Write(
                    path + "/queries/" + std::to_string(query),
                    wxString::FromUTF8(server->config.queries[query]));
        }
        ++saved_count;
    }

    // Publish the completed snapshot only after all entries are written.
    this->config_->Write("/servers/count", saved_count);
    this->config_->Flush();
}

std::string IrcClientFrame::RuntimeServerPath(const ServerConfig &server) const {
    // Isolate recovery state by connection identity within this profile.
    auto identity = server.account.empty() ? server.nickname : server.account;
    return "/servers/" + EscapeRuntimePathComponent(server.host) + "_" +
            std::to_string(server.port) + "_" + EscapeRuntimePathComponent(identity);
}

std::string IrcClientFrame::RuntimeHostPath(const std::string &host) const {
    return "/sts/" + EscapeRuntimePathComponent(host);
}

void IrcClientFrame::SaveHistoryCheckpoint(const Server &server) {
    auto path = this->RuntimeServerPath(server.config);
    this->state_->Write(path + "/history_since", wxString::FromUTF8(server.history_since));
    this->state_->Flush();
}

void IrcClientFrame::SaveDiscoveredQueries(const Server &server) {
    auto path = this->RuntimeServerPath(server.config) + "/queries";
    this->state_->DeleteGroup(path);
    this->state_->Write(path + "/count", static_cast<long>(server.discovered_queries.size()));
    for (size_t query = 0; query < server.discovered_queries.size(); ++query) {
        this->state_->Write(
                path + "/" + std::to_string(query),
                wxString::FromUTF8(server.discovered_queries[query]));
    }
    this->state_->Flush();
}

Server *IrcClientFrame::CreateServer(const ServerConfig &config, bool saved) {
    // Create owned connection state and bind its reconnect timer.
    auto server = std::make_unique<Server>();
    server->id = ++this->next_server_id_;
    server->config = config;
    server->saved = saved;
    auto result = server.get();
    result->reconnect_timer = std::make_unique<wxTimer>();
    result->transport = std::make_unique<IrcTransport>(this, ID_TransportEvent, result);
    result->reconnect_timer->Bind(wxEVT_TIMER, [this, result](wxTimerEvent &event) {
        this->StartConnection(*result);
    });
    this->servers_.push_back(std::move(server));
    return result;
}

Server *IrcClientFrame::AddServer(const ServerConfig &config, bool saved) {
    // Add ordinary server state to the visible buffer tree.
    auto result = this->CreateServer(config, saved);
    result->tree_item = this->tree_->AppendItem(
            this->tree_root_,
            wxString::FromUTF8(config.name) + " (disconnected)",
            -1,
            -1,
            new BufferTreeData(result, ""));
    return result;
}

void IrcClientFrame::ApplyIcon() {
#if defined(__WXMSW__)
    wxIcon icon("appicon", wxBITMAP_TYPE_ICO_RESOURCE, 32, 32);
#else
    wxIcon icon(appicon);
#endif
    if (icon.IsOk()) {
        this->SetIcon(icon);
    }
}

void IrcClientFrame::OnExit(wxCommandEvent &event) {
    this->Close(true);
}

wxFrame *CreateIrcClientFrame(
        wxConfigBase *config,
        std::string config_path,
        std::string state_path,
        std::string history_path,
        bool show_config_name) {
    return new IrcClientFrame(
            config,
            std::move(config_path),
            std::move(state_path),
            std::move(history_path),
            show_config_name);
}
