#include <wx/aboutdlg.h>
#include <wx/cmdline.h>
#include <wx/fileconf.h>
#include <wx/filename.h>
#include <wx/notifmsg.h>
#include <wx/preferences.h>
#include <wx/secretstore.h>
#include <wx/socket.h>
#include <wx/spinctrl.h>
#include <wx/srchctrl.h>
#include <wx/stdpaths.h>
#include <wx/timer.h>
#include <wx/treectrl.h>
#include <wx/wx.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <deque>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#if !defined(__WXMSW__)
#include "../graphics/appicon/appicon.xpm"
#endif

#include "ircmessage.h"
#include "licenses.h"
#include "serverdialog.h"
#include "settingspage.h"

#if !wxUSE_SECRETSTORE
#error "wxWidgets must be built with secret store support"
#endif

namespace {
enum
{
    ID_ShowLicenses = wxID_HIGHEST + 1,
    ID_ShowCommands,
    ID_AddServer,
    ID_EditServer,
    ID_ConnectServer,
    ID_DisconnectServer,
    ID_DeleteServer,
    ID_ShowCertificate,
    ID_FindBuffer,
    ID_FindAllBuffers,
    ID_IgnoreRules,
    ID_ServerSocket
};

enum class ConnectionState {
    Disconnected,
    Connecting,
    Connected
};

enum class BufferKind {
    Channel,
    Query
};

enum class ChannelState {
    Offline,
    Joining,
    Joined,
    Parted,
    Kicked,
    Failed
};

enum class UnreadKind {
    None,
    Activity,
    DirectMessage,
    Highlight
};

struct Person {
    std::string nick;
    std::string prefixes;
    std::string account;
    std::string username;
    std::string hostname;
    bool away = false;
};

struct InputHistory {
    std::vector<std::string> entries;
    size_t position = 0;
    std::string draft;
};

struct IgnoreRule {
    std::string network;
    std::string target;
    std::string nick;
    std::string account;
    std::string hostmask;
    std::string type;
    std::string text;
    bool regular_expression = false;
    long expires = 0;
};

struct Buffer {
    std::vector<BufferMessage> messages;
    std::vector<Person> people;
    wxTreeItemId tree_item;
    BufferKind kind = BufferKind::Query;
    ChannelState channel_state = ChannelState::Offline;
    std::string topic;
    std::map<char, std::vector<std::string>> modes;
    bool history_loading = false;
    bool history_complete = false;
    bool history_request_prepend = false;
    bool history_request_initial = false;
    std::chrono::steady_clock::time_point request_deadline;
    size_t unread_count = 0;
    UnreadKind unread_kind = UnreadKind::None;
    std::optional<size_t> first_unread;
    std::string last_read_message_id;
    std::string last_read_timestamp;
    InputHistory input_history;
    bool desired_joined = true;
    std::map<std::string, std::chrono::steady_clock::time_point> typing;
    std::chrono::steady_clock::time_point typing_sent_at;
    bool typing_sent = false;
};

struct HistoryBatch {
    std::string target;
    std::vector<BufferMessage> messages;
    bool prepend = false;
    bool can_mark_complete = false;
    bool end = false;
};

struct HistoryTargetsBatch {
    std::string oldest_timestamp;
    bool end = false;
};

struct MultilineBatch {
    IrcMessage message;
    std::string target;
    std::string text;
    bool has_line = false;
};

struct Server {
    ServerConfig config;
    bool saved = false;
    ConnectionState state = ConnectionState::Disconnected;
    wxSocketClient *socket = nullptr;
    SSL_CTX *ssl_context = nullptr;
    SSL *ssl = nullptr;
    bool tls_ready = false;
    wxSecretValue password;
    bool sasl_in_progress = false;
    std::string received;
    std::string active_host;
    std::string tls_outgoing;
    std::deque<std::string> outgoing;
    double send_tokens = 4;
    std::chrono::steady_clock::time_point send_tokens_at;
    std::string connection_stage;
    std::chrono::steady_clock::time_point connection_deadline;
    std::vector<BufferMessage> messages;
    wxTreeItemId tree_item;
    std::map<std::string, Buffer> buffers;
    std::set<std::string> offered_capabilities;
    std::map<std::string, std::string> offered_capability_values;
    std::set<std::string> enabled_capabilities;
    std::map<std::string, HistoryBatch> history_batches;
    std::map<std::string, HistoryTargetsBatch> history_targets_batches;
    std::map<std::string, std::string> response_batches;
    std::map<std::string, MultilineBatch> multiline_batches;
    std::map<std::string, BufferMessage> pending_join_messages;
    bool cap_ended = false;
    bool desired_connected = false;
    int reconnect_attempt = 0;
    std::unique_ptr<wxTimer> reconnect_timer;
    std::chrono::steady_clock::time_point last_received;
    std::chrono::steady_clock::time_point ping_sent;
    std::string ping_token;
    int ping_ms = -1;
    std::string case_mapping = "rfc1459";
    std::string channel_types = "#&";
    std::string prefix_modes = "ov";
    std::string prefix_symbols = "@+";
    std::string channel_modes_a = "beI";
    std::string channel_modes_b = "k";
    std::string channel_modes_c = "l";
    bool supports_whox = false;
    std::set<char> user_modes;
    unsigned long next_label = 0;
    long history_limit = 100;
    std::vector<std::string> message_reference_types = {"msgid", "timestamp"};
    std::string history_since;
    std::string history_targets_lower;
    size_t multiline_max_bytes = 0;
    size_t multiline_max_lines = 0;
    unsigned long next_multiline_batch = 0;
    InputHistory input_history;
};

class BufferTreeData : public wxTreeItemData {
public:
    BufferTreeData(Server *server, std::string target) : server(server), target(std::move(target)) {}

    Server *server;
    std::string target;
};

std::string Lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return std::tolower(c);
    });
    return value;
}

bool IsNoisyHistServText(const std::string &text) {
    return text.find(" joined the channel") != std::string::npos || text.find(" quit (") != std::string::npos;
}

std::string CurrentTimestamp() {
    return (wxDateTime::Now().ToUTC().FormatISOCombined('T') + ".000Z").ToStdString(wxMBConvUTF8());
}

wxString OpenSslError(const wxString &message) {
    unsigned long code = ERR_get_error();
    if (code == 0) {
        return message;
    }
    char detail[256];
    ERR_error_string_n(code, detail, sizeof(detail));
    return message + ": " + wxString::FromUTF8(detail);
}

class MainFrame : public wxFrame {
public:
    MainFrame(wxConfigBase *config, std::string config_path, bool show_config_name) :
            wxFrame(
                    nullptr,
                    wxID_ANY,
                    show_config_name ? "IRC Client - " + wxFileName(wxString::FromUTF8(config_path)).GetName() :
                                       "IRC Client"),
            config_(config), config_path_(std::move(config_path)) {
        this->CreateMenus();
        this->CreateContent();
        this->ApplyIcon();
        this->SetMinSize(wxSize(720, 480));
        this->SetSize(wxSize(1000, 650));
        this->Centre();
        this->CreateStatusBar();

        this->Bind(wxEVT_SOCKET, &MainFrame::OnSocket, this, ID_ServerSocket);
        this->Bind(wxEVT_ACTIVATE, &MainFrame::OnActivate, this);
        this->tls_poll_timer_.Bind(wxEVT_TIMER, &MainFrame::OnTlsPoll, this);
        this->tls_poll_timer_.Start(50);
        this->health_timer_.Bind(wxEVT_TIMER, &MainFrame::OnHealthTimer, this);
        this->health_timer_.Start(1000);
        this->LoadIgnoreRules();
        this->LoadServers();
        this->ApplyInputPreferences();
        this->ShowWelcome();

        this->CallAfter([this]() {
            for (auto &server : this->servers_) {
                if (server->desired_connected) {
                    this->Connect(*server);
                }
            }
        });
    }

    ~MainFrame() override {
        this->tls_poll_timer_.Stop();
        this->health_timer_.Stop();
        bool has_saved_server = false;
        for (auto &server : this->servers_) {
            if (!server->saved) {
                continue;
            }
            has_saved_server = true;
            if (server->state == ConnectionState::Connected) {
                server->history_since = CurrentTimestamp();
            }
        }
        if (has_saved_server) {
            this->SaveServers();
        }
        for (auto &server : this->servers_) {
            this->CleanupTls(*server);
            if (server->socket != nullptr) {
                server->socket->Notify(false);
                server->socket->Destroy();
                server->socket = nullptr;
            }
        }
    }

private:
    wxConfigBase *config_;
    std::string config_path_;
    wxTreeCtrl *tree_;
    wxSearchCtrl *buffer_filter_;
    wxTextCtrl *chat_output_;
    wxTextCtrl *input_;
    wxListBox *people_;
    wxTreeItemId tree_root_;
    wxTimer tls_poll_timer_;
    wxTimer health_timer_;
    std::vector<std::unique_ptr<Server>> servers_;
    InputHistory input_history_;
    std::vector<std::string> completion_candidates_;
    size_t completion_index_ = 0;
    long completion_start_ = -1;
    long completion_end_ = -1;
    std::unique_ptr<wxNotificationMessage> notification_;
    Server *notification_server_ = nullptr;
    std::string notification_target_;
    std::vector<IgnoreRule> ignore_rules_;

    void CreateMenus() {
        auto *menu_bar = new wxMenuBar;

        auto *server_menu = new wxMenu;
        server_menu->Append(ID_AddServer, "&Add Server...\tCtrl-N");
        server_menu->Append(ID_EditServer, "&Edit Server...");
        server_menu->Append(ID_ConnectServer, "&Connect");
        server_menu->Append(ID_DisconnectServer, "Disconnec&t");
        server_menu->Append(ID_DeleteServer, "&Delete Server...");
        server_menu->Append(ID_ShowCertificate, "TLS &Certificate...");
        server_menu->AppendSeparator();
        server_menu->Append(wxID_EXIT, "E&xit\tCtrl-Q");
        menu_bar->Append(server_menu, "&Server");

        auto *edit_menu = new wxMenu;
        edit_menu->Append(ID_FindBuffer, "&Find in Buffer...\tCtrl-F");
        edit_menu->Append(ID_FindAllBuffers, "Find in &All Buffers...\tCtrl-Shift-F");
        edit_menu->AppendSeparator();
        edit_menu->Append(ID_IgnoreRules, "&Ignore Rules...");
        edit_menu->Append(wxID_PREFERENCES);
        menu_bar->Append(edit_menu, "&Edit");

        auto *help_menu = new wxMenu;
        help_menu->Append(ID_ShowCommands, "&Commands...");
        help_menu->Append(ID_ShowLicenses, "&Licenses");
        help_menu->Append(wxID_ABOUT);
        menu_bar->Append(help_menu, "&Help");

        this->SetMenuBar(menu_bar);
        this->Bind(wxEVT_MENU, &MainFrame::OnAddServer, this, ID_AddServer);
        this->Bind(wxEVT_MENU, &MainFrame::OnEditServer, this, ID_EditServer);
        this->Bind(wxEVT_MENU, &MainFrame::OnConnectServer, this, ID_ConnectServer);
        this->Bind(wxEVT_MENU, &MainFrame::OnDisconnectServer, this, ID_DisconnectServer);
        this->Bind(wxEVT_MENU, &MainFrame::OnDeleteServer, this, ID_DeleteServer);
        this->Bind(wxEVT_MENU, &MainFrame::OnShowCertificate, this, ID_ShowCertificate);
        this->Bind(wxEVT_MENU, &MainFrame::OnFindBuffer, this, ID_FindBuffer);
        this->Bind(wxEVT_MENU, &MainFrame::OnFindAllBuffers, this, ID_FindAllBuffers);
        this->Bind(wxEVT_MENU, &MainFrame::OnIgnoreRules, this, ID_IgnoreRules);
        this->Bind(wxEVT_MENU, &MainFrame::OnSettings, this, wxID_PREFERENCES);
        this->Bind(wxEVT_MENU, &MainFrame::OnExit, this, wxID_EXIT);
        this->Bind(wxEVT_MENU, &MainFrame::OnShowLicenses, this, ID_ShowLicenses);
        this->Bind(wxEVT_MENU, &MainFrame::OnShowCommands, this, ID_ShowCommands);
        this->Bind(wxEVT_MENU, &MainFrame::OnAbout, this, wxID_ABOUT);
    }

    void CreateContent() {
        auto *panel = new wxPanel(this);
        auto *window_sizer = new wxBoxSizer(wxHORIZONTAL);

        // Show saved servers and their conversations on the left.
        auto *tree_sizer = new wxBoxSizer(wxVERTICAL);
        this->buffer_filter_ = new wxSearchCtrl(panel, wxID_ANY);
        this->buffer_filter_->SetHint("Filter buffers");
        this->buffer_filter_->ShowCancelButton(true);
        this->buffer_filter_->Bind(wxEVT_TEXT, [this](wxCommandEvent &event) {
            this->RebuildTree();
        });
        tree_sizer->Add(this->buffer_filter_, 0, wxEXPAND | wxBOTTOM, 4);
        this->tree_ = new wxTreeCtrl(
                panel,
                wxID_ANY,
                wxDefaultPosition,
                wxSize(200, -1),
                wxTR_HIDE_ROOT | wxTR_HAS_BUTTONS | wxTR_NO_LINES | wxTR_SINGLE);
        this->tree_root_ = this->tree_->AddRoot("Servers");
        this->tree_->Bind(wxEVT_TREE_SEL_CHANGED, &MainFrame::OnTreeSelection, this);
        this->tree_->Bind(wxEVT_TREE_ITEM_MENU, &MainFrame::OnTreeMenu, this);
        tree_sizer->Add(this->tree_, 1, wxEXPAND);
        window_sizer->Add(tree_sizer, 0, wxEXPAND | wxALL, 4);

        // Keep the conversation and message entry in the center.
        auto *chat_sizer = new wxBoxSizer(wxVERTICAL);
        this->chat_output_ = new wxTextCtrl(
                panel,
                wxID_ANY,
                wxEmptyString,
                wxDefaultPosition,
                wxDefaultSize,
                wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2 | wxTE_AUTO_URL);
        this->chat_output_->Bind(wxEVT_MOUSEWHEEL, &MainFrame::OnChatMouseWheel, this);
        this->chat_output_->Bind(wxEVT_SCROLLWIN_THUMBRELEASE, &MainFrame::OnChatScroll, this);
        this->chat_output_->Bind(wxEVT_TEXT_URL, &MainFrame::OnTextUrl, this);
        chat_sizer->Add(this->chat_output_, 1, wxEXPAND | wxBOTTOM, 4);
        this->input_ = new wxTextCtrl(
                panel,
                wxID_ANY,
                wxEmptyString,
                wxDefaultPosition,
                wxSize(-1, 70),
                wxTE_MULTILINE | wxTE_PROCESS_ENTER);
        this->input_->SetHint("Type a message, /join #channel, or /query nickname");
        this->input_->Bind(wxEVT_KEY_DOWN, &MainFrame::OnInputKeyDown, this);
        this->input_->Bind(wxEVT_TEXT, &MainFrame::OnInputChanged, this);
        chat_sizer->Add(this->input_, 0, wxEXPAND);
        window_sizer->Add(chat_sizer, 1, wxEXPAND | wxTOP | wxBOTTOM, 4);

        // Use a fixed-width font for conversation text and message composition.
        wxFont chat_font(wxFontInfo(this->GetFont().GetPointSize()).Family(wxFONTFAMILY_TELETYPE));
        this->chat_output_->SetFont(chat_font);
        this->input_->SetFont(chat_font);

        // Show the people in the active channel on the right.
        this->people_ = new wxListBox(panel, wxID_ANY);
        this->people_->SetMinSize(wxSize(180, -1));
        this->people_->Bind(wxEVT_CONTEXT_MENU, &MainFrame::OnPeopleMenu, this);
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
        window_sizer->Add(this->people_, 0, wxEXPAND | wxALL, 4);
        panel->SetSizer(window_sizer);
    }

    void LoadIgnoreRules() {
        auto count = this->config_->ReadLong("/ignore_rules/count", 0);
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
            rule.regular_expression = this->config_->ReadBool(path + "/regular_expression", false);
            rule.expires = this->config_->ReadLong(path + "/expires", 0);
            if (rule.expires == 0 || rule.expires > std::time(nullptr)) {
                this->ignore_rules_.push_back(std::move(rule));
            }
        }
    }

    void SaveIgnoreRules() {
        this->config_->SetPath("/");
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
            this->config_->Write(path + "/regular_expression", rule.regular_expression);
            this->config_->Write(path + "/expires", rule.expires);
        }
        this->config_->Flush();
    }

    bool ShouldIgnore(const Server &server, const BufferMessage &message) const {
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
            auto text = StripIrcFormatting(message.text);
            if (rule.regular_expression) {
                try {
                    if (std::regex_search(text, std::regex(rule.text, std::regex::icase))) {
                        return true;
                    }
                } catch (const std::regex_error &) {
                    continue;
                }
            } else if (Lowercase(text).find(Lowercase(rule.text)) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    void LoadServers() {
        long count = this->config_->ReadLong("/servers/count", 0);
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
            if (server.name.empty() || server.host.empty() || server.nickname.empty()) {
                continue;
            }

            auto saved_server = this->AddServer(server, true);
            saved_server->desired_connected = this->config_->ReadBool(path + "/desired_connected", false);
            saved_server->history_since = this->config_->Read(
                    path + "/history_since", "").ToStdString(wxMBConvUTF8());
            long channel_count = this->config_->ReadLong(path + "/channels/count", 0);
            for (long channel = 0; channel < channel_count; ++channel) {
                auto name = this->config_->Read(
                        path + "/channels/" + std::to_string(channel), "").ToStdString(wxMBConvUTF8());
                if (!name.empty()) {
                    saved_server->config.channels.push_back(name);
                    auto &buffer = this->EnsureBuffer(*saved_server, name, BufferKind::Channel);
                    buffer.desired_joined = this->config_->ReadBool(
                            path + "/channels/" + std::to_string(channel) + "/joined", true);
                    buffer.last_read_message_id = this->config_->Read(
                            path + "/channel_reads/" + std::to_string(channel) + "/message_id", "")
                                                          .ToStdString(wxMBConvUTF8());
                    buffer.last_read_timestamp = this->config_->Read(
                            path + "/channel_reads/" + std::to_string(channel) + "/timestamp", "")
                                                         .ToStdString(wxMBConvUTF8());
                }
            }
            long query_count = this->config_->ReadLong(path + "/queries/count", 0);
            for (long query = 0; query < query_count; ++query) {
                auto name = this->config_->Read(
                        path + "/queries/" + std::to_string(query), "").ToStdString(wxMBConvUTF8());
                if (!name.empty()) {
                    saved_server->config.queries.push_back(name);
                    auto &buffer = this->EnsureBuffer(*saved_server, name, BufferKind::Query);
                    buffer.last_read_message_id = this->config_->Read(
                            path + "/query_reads/" + std::to_string(query) + "/message_id", "")
                                                          .ToStdString(wxMBConvUTF8());
                    buffer.last_read_timestamp = this->config_->Read(
                            path + "/query_reads/" + std::to_string(query) + "/timestamp", "")
                                                         .ToStdString(wxMBConvUTF8());
                }
            }
        }
    }

    void SaveServers() {
        this->config_->SetPath("/");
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
            this->config_->Write(path + "/desired_connected", server->desired_connected);
            this->config_->Write(path + "/history_since", wxString::FromUTF8(server->history_since));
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
                    this->config_->Write(
                            path + "/channel_reads/" + std::to_string(channel) + "/message_id",
                            wxString::FromUTF8(buffer->last_read_message_id));
                    this->config_->Write(
                            path + "/channel_reads/" + std::to_string(channel) + "/timestamp",
                            wxString::FromUTF8(buffer->last_read_timestamp));
                }
            }
            this->config_->Write(path + "/queries/count", static_cast<long>(server->config.queries.size()));
            for (size_t query = 0; query < server->config.queries.size(); ++query) {
                this->config_->Write(
                        path + "/queries/" + std::to_string(query),
                        wxString::FromUTF8(server->config.queries[query]));
                auto buffer = this->FindBuffer(*server, server->config.queries[query]);
                if (buffer != nullptr) {
                    this->config_->Write(
                            path + "/query_reads/" + std::to_string(query) + "/message_id",
                            wxString::FromUTF8(buffer->last_read_message_id));
                    this->config_->Write(
                            path + "/query_reads/" + std::to_string(query) + "/timestamp",
                            wxString::FromUTF8(buffer->last_read_timestamp));
                }
            }
            ++saved_count;
        }
        this->config_->Write("/servers/count", saved_count);
        this->config_->Flush();
    }

    Server *AddServer(const ServerConfig &config, bool saved) {
        auto server = std::make_unique<Server>();
        server->config = config;
        server->saved = saved;
        auto result = server.get();
        result->reconnect_timer = std::make_unique<wxTimer>();
        result->reconnect_timer->Bind(wxEVT_TIMER, [this, result](wxTimerEvent &event) {
            this->StartConnection(*result);
        });
        result->tree_item = this->tree_->AppendItem(
                this->tree_root_,
                wxString::FromUTF8(config.name) + " (disconnected)",
                -1,
                -1,
                new BufferTreeData(result, ""));
        this->servers_.push_back(std::move(server));
        return result;
    }

    bool IsChannel(const Server &server, const std::string &target) const {
        return !target.empty() && server.channel_types.find(target[0]) != std::string::npos;
    }

    bool BufferMatchesFilter(const std::string &target) const {
        auto filter = Lowercase(this->buffer_filter_->GetValue().ToStdString(wxMBConvUTF8()));
        return filter.empty() || Lowercase(target).find(filter) != std::string::npos;
    }

    void AddBufferTreeItem(Server &server, const std::string &target, Buffer &buffer) {
        if (!this->BufferMatchesFilter(target)) {
            buffer.tree_item = wxTreeItemId();
            return;
        }
        buffer.tree_item = this->tree_->AppendItem(
                server.tree_item,
                wxString::FromUTF8(target),
                -1,
                -1,
                new BufferTreeData(&server, target));
        this->UpdateBufferLabel(server, target, buffer);
    }

    void RebuildTree() {
        auto selected = this->SelectedItem();
        auto *selected_server = selected == nullptr ? nullptr : selected->server;
        auto selected_target = selected == nullptr ? std::string() : selected->target;

        this->tree_->DeleteAllItems();
        this->tree_root_ = this->tree_->AddRoot("Servers");
        for (auto &server : this->servers_) {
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
            for (auto &entry : server->buffers) {
                if (added.count(IrcCasefold(entry.first, server->case_mapping)) == 0) {
                    this->AddBufferTreeItem(*server, entry.first, entry.second);
                }
            }
            this->tree_->Expand(server->tree_item);
        }

        if (selected_server != nullptr) {
            auto buffer = selected_target.empty() ? nullptr : this->FindBuffer(*selected_server, selected_target);
            this->tree_->SelectItem(
                    buffer != nullptr && buffer->tree_item.IsOk() ? buffer->tree_item : selected_server->tree_item);
        }
    }

    Buffer &EnsureBuffer(Server &server, const std::string &target, BufferKind kind) {
        auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
            return IrcEquals(entry.first, target, server.case_mapping);
        });
        if (found != server.buffers.end()) {
            return found->second;
        }

        Buffer buffer;
        buffer.kind = kind;
        auto inserted = server.buffers.emplace(target, std::move(buffer));
        this->AddBufferTreeItem(server, target, inserted.first->second);
        this->tree_->Expand(server.tree_item);
        return inserted.first->second;
    }

    void UpdateBufferLabel(Server &server, const std::string &target, Buffer &buffer) {
        if (!buffer.tree_item.IsOk()) {
            return;
        }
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
        if (buffer.unread_kind == UnreadKind::Highlight) {
            label += " [! " + std::to_string(buffer.unread_count) + "]";
        } else if (buffer.unread_kind == UnreadKind::DirectMessage) {
            label += " [DM " + std::to_string(buffer.unread_count) + "]";
        } else if (buffer.unread_kind == UnreadKind::Activity) {
            label += " [" + std::to_string(buffer.unread_count) + "]";
        }
        this->tree_->SetItemText(buffer.tree_item, label);
        this->tree_->SetItemBold(buffer.tree_item, buffer.unread_kind != UnreadKind::None);
    }

    void ShowWelcome() {
        if (this->servers_.empty()) {
            this->chat_output_->ChangeValue(
                    "No servers have been added.\n\n"
                    "Use Server > Add Server... or type /connect localhost:6697 below.");
        }
    }

    void UpdateServerLabel(Server &server) {
        wxString label = wxString::FromUTF8(server.config.name) + " (disconnected)";
        if (server.state == ConnectionState::Connecting) {
            label = wxString::FromUTF8(server.config.name) + " (connecting)";
        } else if (server.state == ConnectionState::Connected) {
            label = wxString::FromUTF8(server.config.name);
            if (server.config.tls && !server.config.verify_tls && server.config.tls_fingerprint.empty()) {
                label += " (insecure TLS)";
            }
        }
        this->tree_->SetItemText(server.tree_item, label);
    }

    BufferTreeData *SelectedItem() const {
        auto selection = this->tree_->GetSelection();
        if (!selection.IsOk()) {
            return nullptr;
        }
        return static_cast<BufferTreeData *>(this->tree_->GetItemData(selection));
    }

    Server *SelectedServer() const {
        auto item = this->SelectedItem();
        return item == nullptr ? nullptr : item->server;
    }

    void DisplaySelection() {
        auto item = this->SelectedItem();
        this->people_->Clear();
        if (item == nullptr) {
            this->ShowWelcome();
            return;
        }

        if (item->target.empty()) {
            this->RenderMessages(item->server->messages);
            return;
        }

        auto &buffer = item->server->buffers[item->target];
        this->RenderBuffer(buffer);
        for (auto &person : buffer.people) {
            auto label = person.prefixes + person.nick;
            if (!person.account.empty() && person.account != "0" && person.account != "*") {
                label += " [" + person.account + "]";
            }
            if (!person.username.empty() && !person.hostname.empty()) {
                label += " (" + person.username + "@" + person.hostname + ")";
            }
            if (person.away) {
                label += " [away]";
            }
            this->people_->Append(wxString::FromUTF8(label));
        }
    }

    void ApplyMessagePreferences() {
        if (this->config_->ReadBool("/hide_histserv_events", false)) {
            for (auto &server : this->servers_) {
                for (auto &entry : server->buffers) {
                    auto &messages = entry.second.messages;
                    messages.erase(
                            std::remove_if(messages.begin(), messages.end(), [&](const BufferMessage &message) {
                                return IrcEquals(message.sender, "HistServ", server->case_mapping) &&
                                        IsNoisyHistServText(message.text);
                            }),
                            messages.end());
                    this->RecalculateUnread(*server, entry.first, entry.second);
                }
            }
        }
        this->DisplaySelection();
    }

    void ApplyInputPreferences() {
        auto options = this->config_->ReadBool("/spell_check", true) ?
                wxTextProofOptions::Default() : wxTextProofOptions::Disable();
        this->input_->EnableProofCheck(options);
    }

    wxTextAttr MessageStyle() const {
        wxTextAttr style;
        style.SetFont(this->chat_output_->GetFont());
        style.SetTextColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
        style.SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW));
        return style;
    }

    wxColour IrcColour(const std::string &value, const wxColour &fallback) const {
        if (value.empty()) {
            return fallback;
        }
        if (value[0] == '#') {
            wxColour colour(wxString::FromUTF8(value));
            return colour.IsOk() ? colour : fallback;
        }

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

    wxColour NickColour(const std::string &nick) const {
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

    void AppendStyledText(const std::string &text, const wxTextAttr &style) {
        this->chat_output_->SetDefaultStyle(style);
        this->chat_output_->AppendText(wxString::FromUTF8(text));
    }

    void AppendFormattedText(const std::string &text, const wxTextAttr &base) {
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

    void AppendRenderedMessage(const BufferMessage &message) {
        auto normal = this->MessageStyle();
        auto muted = normal;
        muted.SetTextColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
        if (message.timestamp.size() >= 16 && message.timestamp[10] == 'T') {
            this->AppendStyledText("[" + message.timestamp.substr(11, 5) + "] ", muted);
        }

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
        } else if (message.type == MessageType::Notice) {
            this->AppendStyledText("-" + message.sender + "- ", muted);
            body = muted;
        } else if (message.type == MessageType::Action) {
            this->AppendStyledText("* " + message.sender + " ", this->MessageStyle());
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
        this->AppendFormattedText(message.text, body);
        if (!message.reply_to.empty()) {
            this->AppendStyledText(" [reply to " + message.reply_to + "]", muted);
        }
        for (auto &reaction : message.reactions) {
            std::string senders;
            for (auto &sender : reaction.second) {
                senders += (senders.empty() ? "" : ", ") + sender;
            }
            this->AppendStyledText(" [" + reaction.first + " " + senders + "]", muted);
        }
        this->AppendStyledText("\n", normal);
    }

    void RenderMessages(const std::vector<BufferMessage> &messages) {
        this->chat_output_->Clear();
        for (auto &message : messages) {
            this->AppendRenderedMessage(message);
        }
    }

    void RenderBuffer(const Buffer &buffer) {
        this->chat_output_->Clear();
        auto muted = this->MessageStyle();
        muted.SetTextColour(wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
        if (buffer.history_loading) {
            this->AppendStyledText("[Loading history...]\n", muted);
        } else if (buffer.history_complete) {
            this->AppendStyledText("[Beginning of available history]\n", muted);
        }
        for (size_t i = 0; i < buffer.messages.size(); ++i) {
            if (buffer.first_unread.has_value() && *buffer.first_unread == i) {
                this->AppendStyledText("[Unread messages]\n", muted);
            }
            this->AppendRenderedMessage(buffer.messages[i]);
        }
        if (!buffer.typing.empty()) {
            std::string nicks;
            for (auto &entry : buffer.typing) {
                nicks += (nicks.empty() ? "" : ", ") + entry.first;
            }
            this->AppendStyledText("[" + nicks + (buffer.typing.size() == 1 ? " is" : " are") +
                    " typing...]\n", muted);
        }
    }

    BufferMessage MessageFromIrc(
            Server &server,
            const std::string &target,
            MessageType type,
            const IrcMessage &source,
            const std::string &text) const {
        BufferMessage message;
        auto time = source.tags.find("time");
        message.timestamp = time == source.tags.end() ? CurrentTimestamp() : time->second;
        message.sender = source.Nick();
        message.source = source.prefix;
        auto account = source.tags.find("account");
        if (account != source.tags.end()) {
            message.account = account->second;
        }
        message.target = target;
        message.type = type;
        message.text = text;
        message.tags = source.tags;
        auto message_id = source.tags.find("msgid");
        if (message_id == source.tags.end()) {
            message_id = source.tags.find("draft/msgid");
        }
        if (message_id != source.tags.end()) {
            message.message_id = message_id->second;
        }
        auto batch = source.tags.find("batch");
        if (batch != source.tags.end()) {
            message.batch = batch->second;
            message.historical = server.history_batches.count(message.batch) != 0;
        }
        auto label = source.tags.find("label");
        if (label != source.tags.end()) {
            message.response_label = label->second;
        } else if (!message.batch.empty()) {
            auto response = server.response_batches.find(message.batch);
            if (response != server.response_batches.end()) {
                message.response_label = response->second;
            }
        }
        auto reply = source.tags.find("+reply");
        if (reply != source.tags.end()) {
            message.reply_to = reply->second;
        }
        return message;
    }

    bool HasMessage(const Server &server, const BufferMessage &candidate) const {
        auto matches = [&](const BufferMessage &message) {
            bool same_content = message.timestamp == candidate.timestamp && message.sender == candidate.sender &&
                    IrcEquals(message.target, candidate.target, server.case_mapping) &&
                    message.type == candidate.type && message.text == candidate.text;
            if (!candidate.message_id.empty()) {
                return message.message_id == candidate.message_id ||
                        (message.message_id.empty() && same_content);
            }
            return message.message_id.empty() && same_content;
        };
        if (std::find_if(server.messages.begin(), server.messages.end(), matches) != server.messages.end()) {
            return true;
        }
        for (auto &entry : server.buffers) {
            if (std::find_if(entry.second.messages.begin(), entry.second.messages.end(), matches) !=
                    entry.second.messages.end()) {
                return true;
            }
        }
        return false;
    }

    void Append(Server &server, BufferMessage message) {
        if (this->ShouldIgnore(server, message)) {
            return;
        }
        if (message.historical) {
            auto batch = server.history_batches.find(message.batch);
            if (batch != server.history_batches.end()) {
                batch->second.messages.push_back(std::move(message));
                return;
            }
        }
        if (this->HasMessage(server, message)) {
            return;
        }
        auto target = message.target;
        Buffer *buffer = nullptr;
        if (target.empty()) {
            server.messages.push_back(std::move(message));
        } else {
            buffer = &this->EnsureBuffer(
                    server,
                    target,
                    this->IsChannel(server, target) ? BufferKind::Channel : BufferKind::Query);
            buffer->messages.push_back(std::move(message));
            this->RecalculateUnread(server, target, *buffer);
            this->MaybeShowNotification(server, target, *buffer, buffer->messages.back());
        }

        auto selected = this->SelectedItem();
        if (selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, target, server.case_mapping)) {
            this->AppendRenderedMessage(target.empty() ? server.messages.back() : buffer->messages.back());
        }
    }

    void Append(Server &server, const std::string &target, const wxString &text) {
        BufferMessage message;
        message.timestamp = CurrentTimestamp();
        message.target = target;
        message.text = text.ToStdString(wxMBConvUTF8());
        this->Append(server, std::move(message));
    }

    void SetChannelsOffline(Server &server) {
        for (auto &entry : server.buffers) {
            if (entry.second.kind != BufferKind::Channel) {
                continue;
            }
            entry.second.channel_state = ChannelState::Offline;
            entry.second.people.clear();
            entry.second.history_loading = false;
            entry.second.history_request_prepend = false;
            entry.second.history_request_initial = false;
            this->UpdateBufferLabel(server, entry.first, entry.second);
        }
        this->DisplaySelection();
    }

    bool CanRequestHistory(const Server &server) const {
        return server.enabled_capabilities.count("draft/chathistory") != 0 &&
                server.enabled_capabilities.count("batch") != 0;
    }

    const BufferMessage *HistoryBoundary(const Buffer &buffer, bool oldest) const {
        const BufferMessage *result = nullptr;
        for (auto &message : buffer.messages) {
            if (message.type != MessageType::Chat && message.type != MessageType::Notice &&
                    message.type != MessageType::Action) {
                continue;
            }
            if (result == nullptr || (oldest && message.timestamp < result->timestamp) ||
                    (!oldest && message.timestamp > result->timestamp)) {
                result = &message;
            }
        }
        return result;
    }

    std::string HistoryReference(const Server &server, const BufferMessage *message) const {
        if (message == nullptr) {
            return "";
        }
        for (auto &type : server.message_reference_types) {
            if (type == "msgid" && !message->message_id.empty()) {
                return "msgid=" + message->message_id;
            }
            if (type == "timestamp" && !message->timestamp.empty()) {
                return "timestamp=" + message->timestamp;
            }
        }
        return "";
    }

    void RequestLatestHistory(Server &server, const std::string &target) {
        auto &buffer = this->EnsureBuffer(
                server,
                target,
                this->IsChannel(server, target) ? BufferKind::Channel : BufferKind::Query);
        if (!this->CanRequestHistory(server) || buffer.history_loading) {
            return;
        }

        auto reference = this->HistoryReference(server, this->HistoryBoundary(buffer, false));
        buffer.history_loading = true;
        buffer.request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        buffer.history_request_prepend = false;
        buffer.history_request_initial = reference.empty();
        this->DisplaySelection();
        this->SendLabeled(
                server,
                "CHATHISTORY LATEST " + target + " " + (reference.empty() ? "*" : reference) + " " +
                        std::to_string(server.history_limit));
    }

    void RequestHistorySince(Server &server, const std::string &target, const std::string &timestamp) {
        auto &buffer = this->EnsureBuffer(server, target, BufferKind::Query);
        if (!this->CanRequestHistory(server) || buffer.history_loading) {
            return;
        }
        buffer.history_loading = true;
        buffer.request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        buffer.history_request_prepend = false;
        buffer.history_request_initial = false;
        this->DisplaySelection();
        this->SendLabeled(
                server,
                "CHATHISTORY LATEST " + target + " timestamp=" + timestamp + " " +
                        std::to_string(server.history_limit));
    }

    void RequestOlderHistory(Server &server, const std::string &target) {
        auto buffer = this->FindBuffer(server, target);
        if (buffer == nullptr || !this->CanRequestHistory(server) || buffer->history_loading ||
                buffer->history_complete) {
            return;
        }
        auto reference = this->HistoryReference(server, this->HistoryBoundary(*buffer, true));
        if (reference.empty()) {
            buffer->history_complete = true;
            this->DisplaySelection();
            return;
        }

        buffer->history_loading = true;
        buffer->request_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        buffer->history_request_prepend = true;
        buffer->history_request_initial = false;
        this->DisplaySelection();
        this->SendLabeled(
                server,
                "CHATHISTORY BEFORE " + target + " " + reference + " " +
                        std::to_string(server.history_limit));
    }

    void RequestHistoryTargets(Server &server, const std::string &upper_timestamp) {
        if (!this->CanRequestHistory(server) || server.history_targets_lower.empty()) {
            return;
        }
        this->SendLabeled(
                server,
                "CHATHISTORY TARGETS timestamp=" + upper_timestamp + " timestamp=" +
                        server.history_targets_lower + " " + std::to_string(server.history_limit));
    }

    void MergeHistory(Server &server, HistoryBatch batch) {
        auto &buffer = this->EnsureBuffer(
                server,
                batch.target,
                this->IsChannel(server, batch.target) ? BufferKind::Channel : BufferKind::Query);
        auto previous_size = buffer.messages.size();
        for (auto &message : batch.messages) {
            if (!this->HasMessage(server, message)) {
                buffer.messages.push_back(std::move(message));
            }
        }
        std::stable_sort(buffer.messages.begin(), buffer.messages.end(), [](const auto &left, const auto &right) {
            return left.timestamp < right.timestamp;
        });
        buffer.history_loading = false;
        buffer.request_deadline = std::chrono::steady_clock::time_point();
        if (batch.can_mark_complete && (batch.end || batch.messages.empty())) {
            buffer.history_complete = true;
        }
        this->RecalculateUnread(server, batch.target, buffer);

        auto selected = this->SelectedItem();
        this->DisplaySelection();
        if (batch.prepend && selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, batch.target, server.case_mapping)) {
            this->chat_output_->ScrollLines(static_cast<int>(buffer.messages.size() - previous_size));
        }
    }

    void CleanupTls(Server &server) {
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

    void ConnectionFailed(Server &server, const wxString &message) {
        if (server.state == ConnectionState::Connected) {
            server.history_since = CurrentTimestamp();
        }
        this->CleanupTls(server);
        if (server.socket != nullptr) {
            server.socket->Notify(false);
            server.socket->Destroy();
            server.socket = nullptr;
        }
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

    bool VerifyTlsPeer(Server &server) {
        X509 *certificate = SSL_get1_peer_certificate(server.ssl);
        if (certificate == nullptr) {
            return false;
        }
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

    void RegisterWithIrc(Server &server) {
        this->Append(server, "", "Socket connected. Registering with IRC...");
        server.connection_stage = "IRC registration";
        server.connection_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        this->Send(server, "CAP LS 302");
        this->Send(server, "NICK " + server.config.nickname);
        this->Send(server, "USER " + server.config.nickname + " 0 * :" + server.config.nickname);
    }

    void ContinueTlsHandshake(Server &server) {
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

        int error = SSL_get_error(server.ssl, result);
        if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
            return;
        }
        this->ConnectionFailed(server, OpenSslError("TLS handshake failed"));
    }

    void StartTls(Server &server) {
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
        if (!server.config.client_certificate.empty() &&
                (SSL_CTX_use_certificate_chain_file(
                         server.ssl_context, server.config.client_certificate.c_str()) != 1 ||
                        SSL_CTX_use_PrivateKey_file(
                                server.ssl_context, server.config.client_key.c_str(), SSL_FILETYPE_PEM) != 1 ||
                        SSL_CTX_check_private_key(server.ssl_context) != 1)) {
            this->ConnectionFailed(server, OpenSslError("Could not load the TLS client certificate"));
            return;
        }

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

    wxString PasswordKey(const ServerConfig &server) const {
        wxString key = "ircclient/";
        key += wxString::FromUTF8(this->config_path_) + "/";
        return key + wxString::FromUTF8(server.host) + ":" + std::to_string(server.port) + "/" +
                wxString::FromUTF8(server.account);
    }

    void SaveAuthenticationPassword(Server &server) {
        if (server.config.account.empty() || server.password.GetSize() == 0) {
            return;
        }
        auto store = wxSecretStore::GetDefault();
        if (store.IsOk()) {
            store.Save(this->PasswordKey(server.config), wxString::FromUTF8(server.config.account), server.password);
        }
    }

    void DeleteAuthenticationPassword(const ServerConfig &server) {
        if (server.account.empty()) {
            return;
        }
        auto store = wxSecretStore::GetDefault();
        if (store.IsOk()) {
            store.Delete(this->PasswordKey(server));
        }
    }

    bool GetAuthenticationPassword(Server &server) {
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

        auto store = wxSecretStore::GetDefault();
        wxString username;
        if (store.IsOk() && store.Load(this->PasswordKey(server.config), username, server.password)) {
            return true;
        }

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

    void Connect(Server &server) {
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
        this->StartConnection(server);
    }

    void StartConnection(Server &server) {
        if (server.state != ConnectionState::Disconnected) {
            return;
        }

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
        server.case_mapping = "rfc1459";
        server.channel_types = "#&";
        server.prefix_modes = "ov";
        server.prefix_symbols = "@+";
        server.channel_modes_a = "beI";
        server.channel_modes_b = "k";
        server.channel_modes_c = "l";
        server.supports_whox = false;
        server.history_limit = 100;
        server.message_reference_types = {"msgid", "timestamp"};
        server.multiline_max_bytes = 0;
        server.multiline_max_lines = 0;
        server.multiline_batches.clear();
        for (auto &entry : server.buffers) {
            entry.second.history_loading = false;
            entry.second.history_request_prepend = false;
            entry.second.history_request_initial = false;
        }
        server.cap_ended = false;
        server.sasl_in_progress = false;
        server.last_received = std::chrono::steady_clock::now();
        server.ping_token.clear();
        server.ping_ms = -1;
        this->CleanupTls(server);
        this->UpdateServerLabel(server);
        this->Append(
                server,
                "",
                "Connecting to " + wxString::FromUTF8(server.active_host) + ":" +
                        std::to_string(server.config.port) + "...");
        server.socket->Connect(*address, false);
    }

    void Disconnect(Server &server, const wxString &reason) {
        server.desired_connected = false;
        server.reconnect_timer->Stop();
        if (server.state == ConnectionState::Connected) {
            server.history_since = CurrentTimestamp();
        }
        if (server.saved) {
            this->SaveServers();
        }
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
        if (server.state != ConnectionState::Disconnected) {
            this->Append(server, "", reason);
        }
        server.state = ConnectionState::Disconnected;
        this->UpdateServerLabel(server);
        this->SetChannelsOffline(server);
        server.outgoing.clear();
    }

    void ScheduleReconnect(Server &server) {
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

    void FlushTlsOutput(Server &server) {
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

    void SendNow(Server &server, const std::string &line) {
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

    void DrainOutgoing(Server &server) {
        auto now = std::chrono::steady_clock::now();
        if (server.send_tokens_at.time_since_epoch().count() == 0) {
            server.send_tokens_at = now;
        }
        server.send_tokens = std::min(
                4.0,
                server.send_tokens +
                        std::chrono::duration<double>(now - server.send_tokens_at).count() * 2.0);
        server.send_tokens_at = now;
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

    void Send(Server &server, const std::string &line) {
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

    void SendLabeled(Server &server, const std::string &line) {
        if (server.enabled_capabilities.count("labeled-response") == 0) {
            this->Send(server, line);
            return;
        }

        auto command_end = line.find(' ');
        auto command = Lowercase(line.substr(0, command_end));
        auto label = command + "-" + std::to_string(++server.next_label);
        this->Send(server, "@label=" + label + " " + line);
    }

    void AppendLocalMessage(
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

    void SendSingleMessage(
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

    bool SendMultilineMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action) {
        auto payload = action ? "\x01" "ACTION " + text + "\x01" : text;
        if (payload.size() > server.multiline_max_bytes) {
            this->Append(server, target, "Message exceeds the server's multiline byte limit.");
            return false;
        }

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

    bool SendComposedMessage(
            Server &server,
            const std::string &target,
            std::string text,
            bool action) {
        text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
        if (text.find('\n') == std::string::npos) {
            this->SendSingleMessage(server, target, text, action);
            return true;
        }
        if (server.enabled_capabilities.count("draft/multiline") != 0) {
            return this->SendMultilineMessage(server, target, text, action);
        }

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

        std::istringstream lines(text);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty()) {
                this->SendSingleMessage(server, target, line, action);
            }
        }
        return true;
    }

    void EndCapabilityNegotiation(Server &server) {
        this->Send(server, "CAP END");
        server.cap_ended = true;
    }

    void SendSaslPlainResponse(Server &server) {
        std::string response = server.config.account;
        response.push_back('\0');
        response += server.config.account;
        response.push_back('\0');
        response.append(static_cast<const char *>(server.password.GetData()), server.password.GetSize());

        std::string encoded(4 * ((response.size() + 2) / 3), '\0');
        EVP_EncodeBlock(
                reinterpret_cast<unsigned char *>(encoded.data()),
                reinterpret_cast<const unsigned char *>(response.data()),
                response.size());
        wxSecretValue::Wipe(response.size(), response.data());

        for (size_t offset = 0; offset < encoded.size(); offset += 400) {
            this->Send(server, "AUTHENTICATE " + encoded.substr(offset, 400));
        }
        if (encoded.size() % 400 == 0) {
            this->Send(server, "AUTHENTICATE +");
        }
        wxSecretValue::Wipe(encoded.size(), encoded.data());
    }

    bool ApplyStsPolicy(Server &server, const std::string &value) {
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
        if (server.config.tls && server.config.verify_tls && duration >= 0) {
            auto path = "/sts/" + server.active_host;
            this->config_->Write(path + "/expiry", static_cast<long>(std::time(nullptr) + duration));
            this->config_->Write(path + "/port", server.config.port);
            this->config_->Flush();
        }
        return false;
    }

    void FinishCapabilityList(Server &server) {
        auto sts = server.offered_capability_values.find("sts");
        if (sts != server.offered_capability_values.end() && this->ApplyStsPolicy(server, sts->second)) {
            return;
        }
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
        if (!server.config.account.empty()) {
            if (server.offered_capabilities.count("sasl") == 0) {
                this->Disconnect(server, "Server does not support SASL authentication.");
                return;
            }
            requested.push_back("sasl");
        }

        if (requested.empty()) {
            this->EndCapabilityNegotiation(server);
            return;
        }

        std::string line = "CAP REQ :";
        for (size_t i = 0; i < requested.size(); ++i) {
            if (i != 0) {
                line += " ";
            }
            line += requested[i];
        }
        this->Send(server, line);
    }

    void HandleCapabilityMessage(Server &server, const IrcMessage &message) {
        if (message.params.size() < 3) {
            return;
        }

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
        if ((subcommand == "ACK" || subcommand == "NAK") && !server.cap_ended) {
            if (subcommand == "NAK" && !server.config.account.empty()) {
                this->Disconnect(server, "Server rejected SASL authentication.");
                return;
            }
            this->EndCapabilityNegotiation(server);
        }
    }

    void AddPerson(Server &server, Buffer &buffer, std::string nick) {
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

    void UpdatePerson(
            Server &server,
            const std::string &nick,
            const std::string &account,
            const std::string &username,
            const std::string &hostname,
            std::optional<bool> away) {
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
        }
        this->DisplaySelection();
    }

    void RemovePerson(Server &server, Buffer &buffer, const std::string &nick) {
        buffer.people.erase(
                std::remove_if(buffer.people.begin(), buffer.people.end(), [&](const Person &person) {
                    return IrcEquals(person.nick, nick, server.case_mapping);
                }),
                buffer.people.end());
    }

    Buffer *FindBuffer(Server &server, const std::string &target) {
        auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
            return IrcEquals(entry.first, target, server.case_mapping);
        });
        return found == server.buffers.end() ? nullptr : &found->second;
    }

    bool ContainsHighlight(const Server &server, const std::string &text) const {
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

    void CloseNotification(Server &server, const std::string &target) {
        if (this->notification_ == nullptr || this->notification_server_ != &server ||
                !IrcEquals(this->notification_target_, target, server.case_mapping)) {
            return;
        }
        this->notification_->Close();
        this->notification_.reset();
        this->notification_server_ = nullptr;
        this->notification_target_.clear();
    }

    void OnNotificationClick(wxCommandEvent &event) {
        if (this->notification_server_ == nullptr) {
            return;
        }
        auto *server = this->notification_server_;
        auto target = this->notification_target_;
        this->CallAfter([this, server, target]() {
            auto buffer = this->FindBuffer(*server, target);
            if (buffer != nullptr) {
                this->Show();
                this->Raise();
                this->buffer_filter_->SetValue("");
                this->tree_->SelectItem(buffer->tree_item);
                this->input_->SetFocus();
            }
        });
    }

    void MaybeShowNotification(
            Server &server,
            const std::string &target,
            const Buffer &buffer,
            const BufferMessage &message) {
        bool relevant_type = message.type == MessageType::Chat || message.type == MessageType::Notice ||
                message.type == MessageType::Action;
        if (!this->config_->ReadBool("/notifications", true) || message.historical || !relevant_type ||
                this->IsActive() || IrcEquals(message.sender, server.config.nickname, server.case_mapping)) {
            return;
        }

        bool direct_message = buffer.kind == BufferKind::Query;
        bool highlight = !direct_message && this->ContainsHighlight(server, message.text);
        if (!direct_message && !highlight &&
                !this->config_->ReadBool("/notify_channel_messages", false)) {
            return;
        }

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
        this->notification_ = std::make_unique<wxNotificationMessage>(title, body, this);
        this->notification_server_ = &server;
        this->notification_target_ = target;
        this->notification_->Bind(
                wxEVT_NOTIFICATION_MESSAGE_CLICK, &MainFrame::OnNotificationClick, this);
        this->notification_->Bind(
                wxEVT_NOTIFICATION_MESSAGE_ACTION, &MainFrame::OnNotificationClick, this);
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

    void MarkBufferRead(Server &server, const std::string &target, Buffer &buffer) {
        auto latest = this->HistoryBoundary(buffer, false);
        if (latest != nullptr) {
            buffer.last_read_message_id = latest->message_id;
            buffer.last_read_timestamp = latest->timestamp;
        }
        buffer.unread_count = 0;
        buffer.unread_kind = UnreadKind::None;
        this->UpdateBufferLabel(server, target, buffer);
        this->CloseNotification(server, target);
    }

    void RecalculateUnread(Server &server, const std::string &target, Buffer &buffer) {
        std::optional<size_t> read_index;
        if (!buffer.last_read_message_id.empty()) {
            for (size_t i = 0; i < buffer.messages.size(); ++i) {
                if (buffer.messages[i].message_id == buffer.last_read_message_id) {
                    read_index = i;
                    break;
                }
            }
        }

        buffer.unread_count = 0;
        buffer.unread_kind = UnreadKind::None;
        buffer.first_unread.reset();
        for (size_t i = 0; i < buffer.messages.size(); ++i) {
            auto &message = buffer.messages[i];
            bool already_read = read_index.has_value() ? i <= *read_index :
                    (!buffer.last_read_timestamp.empty() && message.timestamp <= buffer.last_read_timestamp);
            bool relevant_type = message.type == MessageType::Chat || message.type == MessageType::Notice ||
                    message.type == MessageType::Action;
            if (already_read || !relevant_type ||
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

        auto selected = this->SelectedItem();
        if (this->IsActive() && selected != nullptr && selected->server == &server &&
                IrcEquals(selected->target, target, server.case_mapping)) {
            this->MarkBufferRead(server, target, buffer);
            buffer.first_unread.reset();
        } else {
            this->UpdateBufferLabel(server, target, buffer);
        }
    }

    void SetChannelState(Server &server, const std::string &channel, ChannelState state) {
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
        this->DisplaySelection();
    }

    void HandleISupport(Server &server, const IrcMessage &message) {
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
                    server.history_limit = limit == 0 ? 100 : limit;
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

    void HandleMode(Server &server, const IrcMessage &message) {
        if (message.params.size() < 2) {
            return;
        }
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
        this->DisplaySelection();
    }

    void RenameNick(Server &server, const std::string &old_nick, const std::string &new_nick) {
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
        this->DisplaySelection();
    }

    void HandleMessage(Server &server, const IrcMessage &message) {
        if (message.command == "PING" && !message.params.empty()) {
            this->SendNow(server, "PONG :" + message.params.back());
            return;
        }
        if (message.command == "PONG" && !server.ping_token.empty() &&
                !message.params.empty() && message.params.back() == server.ping_token) {
            server.ping_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - server.ping_sent).count();
            server.ping_token.clear();
            return;
        }
        if (message.command == "433" && server.state == ConnectionState::Connecting) {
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
        if (message.command == "CAP") {
            this->HandleCapabilityMessage(server, message);
            return;
        }
        if (message.command == "005") {
            this->HandleISupport(server, message);
        }
        if (message.command == "AUTHENTICATE" && server.sasl_in_progress &&
                !message.params.empty() && message.params[0] == "+") {
            this->SendSaslPlainResponse(server);
            return;
        }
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
            for (auto &channel : server.config.channels) {
                auto buffer = this->FindBuffer(server, channel);
                if (buffer != nullptr && buffer->desired_joined) {
                    this->SetChannelState(server, channel, ChannelState::Joining);
                    this->SendLabeled(server, "JOIN " + channel);
                }
            }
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
            return;
        }

        if (message.command == "BATCH" && !message.params.empty()) {
            auto reference = message.params[0];
            if (reference.empty()) {
                return;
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
                buffer.history_request_prepend = false;
                buffer.history_request_initial = false;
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
            return;
        }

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
                    return;
                }
            }
        }

        if (message.command == "CHATHISTORY" && message.params.size() >= 3 &&
                message.params[0] == "TARGETS") {
            auto batch_tag = message.tags.find("batch");
            if (batch_tag == message.tags.end()) {
                return;
            }
            auto batch = server.history_targets_batches.find(batch_tag->second);
            if (batch == server.history_targets_batches.end()) {
                return;
            }
            batch->second.oldest_timestamp = message.params[2];
            auto target = message.params[1];
            if (this->IsChannel(server, target)) {
                return;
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
            return;
        }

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
                if (buffer.tree_item.IsOk()) {
                    this->tree_->SelectItem(buffer.tree_item);
                }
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
            return;
        }

        if (message.command == "353" && message.params.size() >= 4) {
            auto &buffer = this->EnsureBuffer(server, message.params[2], BufferKind::Channel);
            std::istringstream names(message.params.back());
            std::string nick;
            while (names >> nick) {
                this->AddPerson(server, buffer, nick);
            }
            this->DisplaySelection();
            return;
        }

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
                this->DisplaySelection();
            }
            return;
        }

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
                this->DisplaySelection();
            }
            return;
        }

        if (message.command == "QUIT") {
            for (auto &buffer : server.buffers) {
                this->RemovePerson(server, buffer.second, message.Nick());
            }
            this->DisplaySelection();
            return;
        }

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
                this->DisplaySelection();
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
                return;
            }
        }

        if (message.command == "PRIVMSG" && message.params.size() >= 2) {
            if (this->config_->ReadBool("/hide_histserv_events", false) &&
                    IrcEquals(message.Nick(), "HistServ", server.case_mapping) &&
                    IsNoisyHistServText(message.params[1])) {
                return;
            }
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
            if (buffer != nullptr) {
                buffer->typing.erase(message.Nick());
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

        if (message.command == "NOTICE" && message.params.size() >= 2) {
            auto target = message.params[0];
            if (IrcEquals(target, server.config.nickname, server.case_mapping) || target == "*") {
                target = "";
            }
            this->Append(
                    server,
                    this->MessageFromIrc(server, target, MessageType::Notice, message, message.params[1]));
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

    void ReadSocket(Server &server) {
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

        for (auto &line : ExtractIrcLines(server.received)) {
            this->HandleMessage(server, IrcMessage::Parse(line));
        }
    }

    void Join(Server &server, const std::string &channel) {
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

    void Query(Server &server, const std::string &nick) {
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

    bool HandleCommand(const std::string &input) {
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

    void ApplyIcon() {
#if defined(__WXMSW__)
        wxIcon icon("appicon", wxBITMAP_TYPE_ICO_RESOURCE, 32, 32);
#else
        wxIcon icon(appicon);
#endif
        if (icon.IsOk()) {
            this->SetIcon(icon);
        }
    }

    void OnAddServer(wxCommandEvent &event) {
        ServerDialog dialog(this);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        auto server = this->AddServer(dialog.GetServer(), true);
        server->password = dialog.GetPassword();
        this->SaveAuthenticationPassword(*server);
        this->SaveServers();
        this->tree_->SelectItem(server->tree_item);
        this->Connect(*server);
    }

    void OnConnectServer(wxCommandEvent &event) {
        auto server = this->SelectedServer();
        if (server != nullptr) {
            this->Connect(*server);
        }
    }

    void OnEditServer(wxCommandEvent &event) {
        auto server = this->SelectedServer();
        if (server == nullptr || !server->saved) {
            return;
        }

        ServerDialog dialog(this, server->config);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }

        bool reconnect = server->desired_connected;
        auto old_config = server->config;
        if (server->state != ConnectionState::Disconnected) {
            this->Disconnect(*server, "Disconnected to apply server changes.");
        }
        auto old_account = server->config.account;
        auto updated_config = dialog.GetServer();
        updated_config.channels = server->config.channels;
        updated_config.queries = server->config.queries;
        server->config = std::move(updated_config);
        auto password = dialog.GetPassword();
        if (password.GetSize() != 0) {
            server->password = password;
        } else if (server->config.account != old_account) {
            server->password = wxSecretValue();
        }
        if (this->PasswordKey(old_config) != this->PasswordKey(server->config)) {
            this->DeleteAuthenticationPassword(old_config);
        }
        this->SaveAuthenticationPassword(*server);
        server->desired_connected = reconnect;
        this->UpdateServerLabel(*server);
        this->SaveServers();
        if (reconnect) {
            this->Connect(*server);
        }
    }

    void OnDisconnectServer(wxCommandEvent &event) {
        auto server = this->SelectedServer();
        if (server != nullptr) {
            this->Disconnect(*server, "Disconnected.");
        }
    }

    void OnDeleteServer(wxCommandEvent &event) {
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

    void OnShowCertificate(wxCommandEvent &event) {
        auto server = this->SelectedServer();
        if (server == nullptr || !server->tls_ready) {
            wxMessageBox("Select a connected TLS server first.", "TLS Certificate",
                    wxOK | wxICON_INFORMATION, this);
            return;
        }
        X509 *certificate = SSL_get1_peer_certificate(server->ssl);
        if (certificate == nullptr) {
            wxMessageBox("The server did not provide a certificate.", "TLS Certificate",
                    wxOK | wxICON_ERROR, this);
            return;
        }

        char subject[1024];
        char issuer[1024];
        X509_NAME_oneline(X509_get_subject_name(certificate), subject, sizeof(subject));
        X509_NAME_oneline(X509_get_issuer_name(certificate), issuer, sizeof(issuer));
        auto format_time = [](const ASN1_TIME *time) {
            BIO *bio = BIO_new(BIO_s_mem());
            ASN1_TIME_print(bio, time);
            char *data;
            auto size = BIO_get_mem_data(bio, &data);
            std::string result(data, size);
            BIO_free(bio);
            return result;
        };
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length;
        X509_digest(certificate, EVP_sha256(), digest, &length);
        std::ostringstream fingerprint;
        fingerprint << std::hex << std::setfill('0');
        for (unsigned int i = 0; i < length; ++i) {
            if (i != 0) {
                fingerprint << ':';
            }
            fingerprint << std::setw(2) << static_cast<int>(digest[i]);
        }
        auto details = "Subject: " + std::string(subject) + "\nIssuer: " + issuer +
                "\nValid from: " + format_time(X509_get0_notBefore(certificate)) +
                "\nValid until: " + format_time(X509_get0_notAfter(certificate)) +
                "\nSHA-256: " + fingerprint.str();
        X509_free(certificate);
        wxMessageBox(wxString::FromUTF8(details), "TLS Certificate", wxOK | wxICON_INFORMATION, this);
    }

    void CloseBuffer(Server &server, const std::string &target) {
        auto buffer = this->FindBuffer(server, target);
        if (buffer == nullptr) {
            return;
        }
        if (buffer->kind == BufferKind::Channel && buffer->channel_state == ChannelState::Joined) {
            this->SendLabeled(server, "PART " + target + " :Closed");
        }
        auto remove_target = [&](std::vector<std::string> &targets) {
            targets.erase(std::remove_if(targets.begin(), targets.end(), [&](const auto &saved) {
                return IrcEquals(saved, target, server.case_mapping);
            }), targets.end());
        };
        remove_target(server.config.channels);
        remove_target(server.config.queries);
        this->CloseNotification(server, target);
        auto found = std::find_if(server.buffers.begin(), server.buffers.end(), [&](const auto &entry) {
            return IrcEquals(entry.first, target, server.case_mapping);
        });
        server.buffers.erase(found);
        this->SaveServers();
        this->RebuildTree();
        this->tree_->SelectItem(server.tree_item);
    }

    void MoveBuffer(Server &server, const std::string &target, int direction) {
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
        auto position = std::distance(targets.begin(), found);
        auto destination = position + direction;
        if (destination < 0 || destination >= static_cast<long>(targets.size())) {
            return;
        }
        std::iter_swap(found, targets.begin() + destination);
        this->SaveServers();
        this->RebuildTree();
    }

    void OnPeopleMenu(wxContextMenuEvent &event) {
        auto server = this->SelectedServer();
        auto selection = this->people_->GetSelection();
        if (server == nullptr || selection == wxNOT_FOUND) {
            return;
        }
        auto nick = this->people_->GetString(selection).ToStdString(wxMBConvUTF8());
        while (!nick.empty() && server->prefix_symbols.find(nick[0]) != std::string::npos) {
            nick.erase(0, 1);
        }
        nick = nick.substr(0, nick.find(' '));

        wxMenu menu;
        auto message_id = menu.Append(wxID_ANY, "Message")->GetId();
        auto whois_id = menu.Append(wxID_ANY, "Whois")->GetId();
        menu.Bind(wxEVT_MENU, [this, server, nick](wxCommandEvent &event) {
            this->Query(*server, nick);
        }, message_id);
        menu.Bind(wxEVT_MENU, [this, server, nick](wxCommandEvent &event) {
            this->SendLabeled(*server, "WHOIS " + nick);
        }, whois_id);
        auto selected = this->SelectedItem();
        if (selected != nullptr && this->IsChannel(*server, selected->target) &&
                !IrcEquals(nick, server->config.nickname, server->case_mapping)) {
            auto kick_id = menu.Append(wxID_ANY, "Kick")->GetId();
            auto channel = selected->target;
            menu.Bind(wxEVT_MENU, [this, server, channel, nick](wxCommandEvent &event) {
                this->SendLabeled(*server, "KICK " + channel + " " + nick);
            }, kick_id);
        }
        this->PopupMenu(&menu);
    }

    void OnTreeMenu(wxTreeEvent &event) {
        if (!event.GetItem().IsOk()) {
            return;
        }
        this->tree_->SelectItem(event.GetItem());
        auto server = this->SelectedServer();
        if (server == nullptr) {
            return;
        }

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

        wxMenu menu;
        menu.Append(ID_EditServer, "Edit Server...");
        menu.AppendSeparator();
        menu.Append(ID_ConnectServer, "Connect");
        menu.Append(ID_DisconnectServer, "Disconnect");
        menu.AppendSeparator();
        menu.Append(ID_DeleteServer, "Delete Server...");
        menu.Enable(ID_EditServer, server->saved);
        menu.Enable(ID_ConnectServer, server->state == ConnectionState::Disconnected);
        menu.Enable(ID_DisconnectServer, server->state != ConnectionState::Disconnected);
        this->PopupMenu(&menu);
    }

    void OnTreeSelection(wxTreeEvent &event) {
        auto selected = this->SelectedItem();
        if (selected != nullptr && !selected->target.empty()) {
            auto buffer = this->FindBuffer(*selected->server, selected->target);
            if (buffer != nullptr) {
                this->MarkBufferRead(*selected->server, selected->target, *buffer);
                if (selected->server->saved) {
                    this->SaveServers();
                }
            }
        }
        this->DisplaySelection();
    }

    void OnActivate(wxActivateEvent &event) {
        if (event.GetActive()) {
            auto selected = this->SelectedItem();
            if (selected != nullptr && !selected->target.empty()) {
                auto buffer = this->FindBuffer(*selected->server, selected->target);
                if (buffer != nullptr) {
                    this->MarkBufferRead(*selected->server, selected->target, *buffer);
                    this->DisplaySelection();
                    if (selected->server->saved) {
                        this->SaveServers();
                    }
                }
            }
        }
        event.Skip();
    }

    void MaybeRequestOlderHistory() {
        if (this->chat_output_->GetScrollPos(wxVERTICAL) > 0) {
            return;
        }
        auto selected = this->SelectedItem();
        if (selected == nullptr || selected->target.empty() ||
                selected->server->state != ConnectionState::Connected) {
            return;
        }
        this->RequestOlderHistory(*selected->server, selected->target);
    }

    void OnChatMouseWheel(wxMouseEvent &event) {
        bool scrolling_up = event.GetWheelRotation() > 0;
        event.Skip();
        if (scrolling_up) {
            this->CallAfter([this]() {
                this->MaybeRequestOlderHistory();
            });
        }
    }

    void OnChatScroll(wxScrollWinEvent &event) {
        event.Skip();
        this->CallAfter([this]() {
            this->MaybeRequestOlderHistory();
        });
    }

    void OnTextUrl(wxTextUrlEvent &event) {
        if (event.GetMouseEvent().LeftUp()) {
            wxLaunchDefaultBrowser(this->chat_output_->GetRange(event.GetURLStart(), event.GetURLEnd()));
        }
    }

    InputHistory &SelectedInputHistory() {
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

    void RecordInput(InputHistory &history, const std::string &text) {
        if (history.entries.empty() || history.entries.back() != text) {
            history.entries.push_back(text);
        }
        history.position = history.entries.size();
        history.draft.clear();
    }

    void NavigateInputHistory(bool older) {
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

    void CompleteInput() {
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
                return;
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
                return;
            }
        }

        auto replacement = wxString::FromUTF8(this->completion_candidates_[this->completion_index_]);
        this->input_->Replace(this->completion_start_, this->completion_end_, replacement);
        this->completion_end_ = this->completion_start_ + replacement.size();
        this->input_->SetInsertionPoint(this->completion_end_);
    }

    void OnInput(wxCommandEvent &event) {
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

    void OnInputChanged(wxCommandEvent &event) {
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

    void OnInputKeyDown(wxKeyEvent &event) {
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
            this->CompleteInput();
            return;
        }
        this->completion_candidates_.clear();
        this->completion_start_ = -1;
        event.Skip();
    }

    void OnSocket(wxSocketEvent &event) {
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

    void OnTlsPoll(wxTimerEvent &event) {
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

    void OnHealthTimer(wxTimerEvent &event) {
        auto now = std::chrono::steady_clock::now();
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
                    this->Append(*server, entry.first, "History request timed out.");
                }
            }
            if (typing_changed && server.get() == this->SelectedServer()) {
                this->DisplaySelection();
            }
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

    void OnSettings(wxCommandEvent &event) {
        auto *editor = new wxPreferencesEditor;
        editor->AddPage(new SettingsPage(this->config_, [this]() {
            this->ApplyMessagePreferences();
            this->ApplyInputPreferences();
        }));
        editor->Show(this);
    }

    void OnIgnoreRules(wxCommandEvent &event) {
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

        auto *buttons = new wxBoxSizer(wxHORIZONTAL);
        auto *add = new wxButton(&dialog, wxID_ADD);
        auto *remove = new wxButton(&dialog, wxID_REMOVE);
        buttons->Add(add, 0, wxRIGHT, 6);
        buttons->Add(remove);
        buttons->AddStretchSpacer();
        buttons->Add(new wxButton(&dialog, wxID_CLOSE));
        sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);
        dialog.SetSizer(sizer);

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
        remove->Bind(wxEVT_BUTTON, [this, rules, &refresh](wxCommandEvent &event) {
            auto selection = rules->GetSelection();
            if (selection != wxNOT_FOUND) {
                this->ignore_rules_.erase(this->ignore_rules_.begin() + selection);
                refresh();
            }
        });
        dialog.Bind(wxEVT_BUTTON, [&dialog](wxCommandEvent &event) { dialog.EndModal(wxID_OK); }, wxID_CLOSE);
        dialog.ShowModal();

        this->SaveIgnoreRules();
        for (auto &server : this->servers_) {
            server->messages.erase(std::remove_if(server->messages.begin(), server->messages.end(),
                    [&](const auto &message) { return this->ShouldIgnore(*server, message); }), server->messages.end());
            for (auto &entry : server->buffers) {
                auto &messages = entry.second.messages;
                messages.erase(std::remove_if(messages.begin(), messages.end(),
                        [&](const auto &message) { return this->ShouldIgnore(*server, message); }), messages.end());
                this->RecalculateUnread(*server, entry.first, entry.second);
            }
        }
        this->DisplaySelection();
    }

    void SelectSearchMatch(const wxString &query) {
        auto transcript = this->chat_output_->GetValue().Lower();
        auto needle = query.Lower();
        long start;
        long end;
        this->chat_output_->GetSelection(&start, &end);
        auto position = transcript.find(needle, end);
        if (position == wxString::npos) {
            position = transcript.find(needle);
        }
        if (position == wxString::npos) {
            wxMessageBox("No matching message was found.", "Find", wxOK | wxICON_INFORMATION, this);
            return;
        }
        this->chat_output_->SetSelection(position, position + query.size());
        this->chat_output_->ShowPosition(position);
        this->chat_output_->SetFocus();
    }

    void OnFindBuffer(wxCommandEvent &event) {
        wxTextEntryDialog dialog(this, "Find text in the current buffer:", "Find in Buffer");
        if (dialog.ShowModal() == wxID_OK && !dialog.GetValue().empty()) {
            this->SelectSearchMatch(dialog.GetValue());
        }
    }

    void OnFindAllBuffers(wxCommandEvent &event) {
        wxTextEntryDialog query_dialog(this, "Find text in all buffers:", "Find All Buffers");
        if (query_dialog.ShowModal() != wxID_OK || query_dialog.GetValue().empty()) {
            return;
        }
        auto needle = query_dialog.GetValue().Lower();

        struct SearchResult {
            Server *server;
            std::string target;
            wxString line;
        };
        std::vector<SearchResult> results;
        wxArrayString choices;
        auto add_messages = [&](Server &server, const std::string &target,
                                    const std::vector<BufferMessage> &messages) {
            for (auto &message : messages) {
                auto line = wxString::FromUTF8(FormatBufferMessage(message));
                if (line.Lower().find(needle) == wxString::npos) {
                    continue;
                }
                auto location = target.empty() ? server.config.name : server.config.name + " / " + target;
                choices.Add(wxString::FromUTF8(location) + ": " + line);
                results.push_back({&server, target, line});
            }
        };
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
                this->tree_->SelectItem(buffer->tree_item);
            }
        }
        auto position = this->chat_output_->GetValue().find(result.line);
        if (position != wxString::npos) {
            this->chat_output_->SetSelection(position, position + result.line.size());
            this->chat_output_->ShowPosition(position);
            this->chat_output_->SetFocus();
        }
    }

    void OnExit(wxCommandEvent &event) {
        this->Close(true);
    }

    void OnShowLicenses(wxCommandEvent &event) {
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

    void ShowCommands() {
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
                "/help                Show this dialog",
                "IRC Commands",
                wxOK | wxICON_INFORMATION);
        dialog.ShowModal();
    }

    void OnShowCommands(wxCommandEvent &event) {
        this->ShowCommands();
    }

    void OnAbout(wxCommandEvent &event) {
        wxAboutDialogInfo info;
        info.SetName("IRC Client");
        info.SetVersion("1.0.0");
        info.SetDescription("IRCv3 desktop client.");
        info.AddDeveloper("Allan Riordan Boll");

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
};
}  // namespace

class IrcClientApp : public wxApp {
public:
    void OnInitCmdLine(wxCmdLineParser &parser) override {
        wxApp::OnInitCmdLine(parser);
        parser.AddOption(wxEmptyString, "config", "use an explicit settings file", wxCMD_LINE_VAL_STRING);
    }

    bool OnCmdLineParsed(wxCmdLineParser &parser) override {
        if (!wxApp::OnCmdLineParsed(parser)) {
            return false;
        }
        this->custom_config_ = parser.Found("config", &this->config_option_);
        return true;
    }

    bool OnInit() override {
        if (!wxApp::OnInit()) {
            return false;
        }
        wxStandardPaths::Get().SetFileLayout(wxStandardPaths::FileLayout_XDG);
        wxFileName config_file;
        if (this->custom_config_) {
            config_file.Assign(this->config_option_);
            config_file.MakeAbsolute();
            if (config_file.GetFullName().empty()) {
                wxLogError("The config path must name a file.");
                return false;
            }
        } else {
            config_file.AssignDir(wxStandardPaths::Get().GetUserConfigDir());
            config_file.AppendDir("ircclient");
            config_file.SetFullName("ircclient.conf");
        }

        if (!wxDirExists(config_file.GetPath()) &&
                !wxFileName::Mkdir(config_file.GetPath(), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) {
            wxLogError("Could not create config directory: " + config_file.GetPath());
            return false;
        }

        auto empty = wxEmptyString;
        auto *config = new wxFileConfig(
                "ircclient", empty, config_file.GetFullPath(), empty, wxCONFIG_USE_LOCAL_FILE);
        config->EnableAutoSave();
        wxConfigBase::Set(config);

        auto *frame = new MainFrame(
                config,
                config_file.GetFullPath().ToStdString(wxMBConvUTF8()),
                this->custom_config_);
        frame->Show();
        this->SetTopWindow(frame);
        return true;
    }

private:
    wxString config_option_;
    bool custom_config_ = false;
};

wxIMPLEMENT_APP(IrcClientApp);
