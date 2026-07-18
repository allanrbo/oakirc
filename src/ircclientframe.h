#ifndef IRCCLIENTFRAME_H
#define IRCCLIENTFRAME_H

#include <wx/config.h>
#include <wx/notifmsg.h>
#include <wx/srchctrl.h>
#include <wx/wx.h>

#include <memory>
#include <string>
#include <vector>

#include "clientstate.h"
#include "ircsession.h"
#include "localhistory.h"
#include "localhistoryworker.h"

class BufferTreeData;
class TranscriptTextCtrl;
class JoinChannelDialog;
class AccountRegistrationDialog;
class UserInformationDialog;
class wxSplitterWindow;

class IrcClientFrame : public wxFrame {
public:
    IrcClientFrame(
            wxConfigBase *config,
            std::string config_path,
            std::string state_path,
            std::string history_path,
            bool show_config_name);
    ~IrcClientFrame() override;

private:
    struct RenderedMessageRange {
        long start = 0;
        long end = 0;
        std::string message_id;
        std::string sender;
        std::string target;
    };

    // Own the persistent config and primary widgets.
    wxConfigBase *config_;
    std::string config_path_;
    std::unique_ptr<wxConfigBase> state_;
    LocalHistoryStore local_history_;
    std::unique_ptr<LocalHistoryWorker> local_history_worker_;
    bool local_history_enabled_;
    bool local_history_error_reported_ = false;
    wxTreeCtrl *tree_;
    wxSearchCtrl *buffer_filter_;
    wxTextCtrl *topic_;
    wxButton *topic_view_button_;
    wxButton *topic_button_;
    TranscriptTextCtrl *chat_output_;
    wxTextCtrl *input_;
    wxListBox *people_;
    wxSplitterWindow *channel_splitter_;
    wxSplitterWindow *people_splitter_;
    wxTreeItemId tree_root_;

    // Retain connection health, server, view, and input state.
    wxTimer health_timer_;
    std::vector<std::unique_ptr<Server>> servers_;
    unsigned long next_server_id_ = 0;
    std::vector<Person> displayed_people_;
    IrcSession session_;
    InputHistory input_history_;
    std::vector<std::string> completion_candidates_;
    size_t completion_index_ = 0;
    long completion_start_ = -1;
    long completion_end_ = -1;
    std::string rendered_date_;
    std::vector<RenderedMessageRange> rendered_message_ranges_;
    std::string connection_status_;
    std::string typing_indicator_;
    std::string search_query_;
    unsigned long search_server_id_ = 0;
    std::string search_target_;
    std::optional<size_t> search_message_index_;
    std::optional<BufferMessage> search_anchor_;
    int search_waiting_direction_ = 0;
    std::string search_fetched_range_;
    bool search_reveal_pending_ = false;
    std::chrono::steady_clock::time_point last_status_update_;
    Server *status_server_ = nullptr;
    ConnectionState status_connection_state_ = ConnectionState::Disconnected;
    size_t protocol_trace_limit_ = 2000;
    wxString config_warning_;

    // Keep the one active desktop notification and ignore rules.
    std::unique_ptr<wxNotificationMessage> notification_;
    Server *notification_server_ = nullptr;
    std::string notification_target_;
    std::vector<IgnoreRule> ignore_rules_;
    JoinChannelDialog *join_dialog_ = nullptr;
    Server *join_dialog_server_ = nullptr;
    AccountRegistrationDialog *registration_dialog_ = nullptr;
    Server *registration_server_ = nullptr;
    UserInformationDialog *user_information_dialog_ = nullptr;
    Server *user_information_server_ = nullptr;
    std::string user_information_nick_;

    // Construct the frame and persist application settings.
    void CreateMenus();
    void CreateContent();
    void LoadIgnoreRules();
    void SaveIgnoreRules();
    bool ShouldIgnore(const Server &server, const BufferMessage &message) const;
    bool ShouldHideMessage(const Server &server, const BufferMessage &message) const;
    void LoadServers();
    void SaveServers();
    std::string RuntimeServerPath(const ServerConfig &server) const;
    std::string RuntimeHostPath(const std::string &host) const;
    void SaveHistoryCheckpoint(const Server &server);
    void SaveDiscoveredQueries(const Server &server);
    Server *CreateServer(const ServerConfig &config, bool saved);
    Server *AddServer(const ServerConfig &config, bool saved);
    void ApplyIcon();
    void OnExit(wxCommandEvent &event);

    // Maintain the buffer tree and visible transcript.
    bool IsChannel(const Server &server, const std::string &target) const;
    bool BufferMatchesFilter(const std::string &target) const;
    wxTreeItemId BufferTreeItem(const Server &server, const std::string &target) const;
    void AddBufferTreeItem(Server &server, const std::string &target, Buffer &buffer);
    void RebuildTree();
    Buffer &EnsureBuffer(Server &server, const std::string &target, BufferKind kind);
    void UpdateBufferLabel(Server &server, const std::string &target, Buffer &buffer);
    void ShowWelcome();
    void UpdateServerLabel(Server &server);
    BufferTreeData *SelectedItem() const;
    Server *SelectedServer() const;
    void DisplaySelection();
    void UpdateTopic();
    void UpdatePeople(const Buffer *buffer);
    void UpdateTypingStatus(const Buffer *buffer);
    void RenderStatus();
    void ApplyMessagePreferences();
    void EraseLocalHistory();

    // Render structured messages with IRC formatting.
    wxTextAttr MessageStyle() const;
    wxColour IrcColour(const std::string &value, const wxColour &fallback) const;
    wxColour NickColour(const std::string &nick) const;
    void AppendStyledText(const std::string &text, const wxTextAttr &style);
    void AppendFormattedText(const std::string &text, const wxTextAttr &base);
    void AppendRenderedMessage(const BufferMessage &message);
    void RenderMessages(const Server &server, const std::vector<BufferMessage> &messages);
    void RenderBuffer(Server &server, const std::string &target, Buffer &buffer);

    // Normalize, deduplicate, and store incoming messages.
    BufferMessage MessageFromIrc(
            Server &server,
            const std::string &target,
            MessageType type,
            const IrcMessage &source,
            const std::string &text) const;
    bool HasMessage(const Server &server, const BufferMessage &candidate) const;
    void RebuildMessageIndex(Server &server);
    void EnforceMessageLimit(Server &server);
    void LoadLocalHistory(Server &server, const std::string &target, Buffer &buffer);
    void StoreLocalHistory(const Server &server, const BufferMessage &message);
    void OnLocalHistoryEvent(wxThreadEvent &event);
    void Append(Server &server, BufferMessage message);
    void Append(Server &server, const std::string &target, const wxString &text);
    void SetChannelsOffline(Server &server);

    // Track highlights, notifications, and durable read state.
    bool ContainsHighlight(const Server &server, const std::string &text) const;
    void CloseNotification(Server &server, const std::string &target);
    void OnNotificationClick(wxCommandEvent &event);
    void MaybeShowNotification(
            Server &server,
            const std::string &target,
            const Buffer &buffer,
            const BufferMessage &message);
    bool IsBufferAtBottom(const Buffer &buffer) const;
    void MarkBufferRead(Server &server, const std::string &target, Buffer &buffer);
    void RecalculateUnread(Server &server, const std::string &target, Buffer &buffer);
    void OnTreeSelection(wxTreeEvent &event);
    void OnTreeKeyDown(wxKeyEvent &event);
    void OnActivate(wxActivateEvent &event);
    void MaybeMoveBufferWindow(int direction);
    void OnChatMouseWheel(wxMouseEvent &event);
    void OnChatScroll(wxScrollWinEvent &event);
    void OnChatSize(wxSizeEvent &event);
    void OnChatCharacter(wxKeyEvent &event);
    void OnChatContextMenu(wxContextMenuEvent &event);
    void OnTextUrl(wxTextUrlEvent &event);

    // Request, merge, and paginate IRCv3 history.
    bool CanRequestHistory(const Server &server) const;
    const BufferMessage *HistoryBoundary(const Buffer &buffer, bool oldest) const;
    std::string HistoryReference(const Server &server, const BufferMessage *message) const;
    void RequestLatestHistory(Server &server, const std::string &target);
    void RequestCatchupHistory(Server &server, const std::string &target, const std::string &reference);
    void RequestHistorySince(Server &server, const std::string &target, const std::string &timestamp);
    void RequestOlderHistory(Server &server, const std::string &target);
    void RequestNewerHistory(Server &server, const std::string &target);
    void RequestHistoryTargets(Server &server, const std::string &upper_timestamp);
    void MergeHistory(Server &server, HistoryBatch batch);

    // Establish and maintain TCP, TLS, and IRC registration.
    void ConnectionFailed(Server &server, const wxString &message);
    void RegisterWithIrc(Server &server);
    void SendNickServSetting(Server &server, const std::string &name);
    wxString PasswordKey(const ServerConfig &server) const;
    bool SaveAuthenticationPassword(Server &server);
    bool DeleteAuthenticationPassword(const ServerConfig &server);
    bool GetAuthenticationPassword(Server &server);
    void Connect(Server &server);
    void StartConnection(Server &server);
    void Disconnect(Server &server, const wxString &reason);
    void ScheduleReconnect(Server &server);

    // Send IRC output and compose single or multiline messages.
    bool Send(Server &server, const std::string &line);
    std::string LabelLine(
            Server &server,
            const std::string &line,
            std::string *response_label = nullptr);
    bool SendLabeled(Server &server, const std::string &line);
    void TraceProtocol(Server &server, bool incoming, const std::string &line);
    void AppendProtocolTraceLine(TranscriptTextCtrl &output, const ProtocolTraceEntry &entry);
    void AppendLocalMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action,
            const std::string &response_label);
    void MarkPendingEchoesUnconfirmed(Server &server);
    bool SendSingleMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action,
            const std::string &tags = "");
    bool SendMultilineMessage(
            Server &server,
            const std::string &target,
            const std::string &text,
            bool action,
            const std::string &tags = "");
    bool SendComposedMessage(
            Server &server,
            const std::string &target,
            std::string text,
            bool action,
            const std::string &tags = "");

    // Negotiate IRCv3 capabilities, SASL, and STS.
    void EndCapabilityNegotiation(Server &server);
    void SendSaslResponse(Server &server);
    void HandleSaslChallenge(Server &server, const std::string &chunk);
    bool ApplyStsPolicy(Server &server, const std::string &value);
    void HandleCapabilityMessage(Server &server, const IrcMessage &message);
    void OnTransportEvent(wxThreadEvent &event);
    void UpdateConnectionStatus(std::chrono::steady_clock::time_point now);
    void OnHealthTimer(wxTimerEvent &event);

    // Maintain people and dispatch incoming IRC command families.
    void AddPerson(Server &server, Buffer &buffer, std::string nick);
    void UpdatePerson(
            Server &server,
            const std::string &nick,
            const std::string &account,
            const std::string &username,
            const std::string &hostname,
            std::optional<bool> away);
    void RemovePerson(Server &server, Buffer &buffer, const std::string &nick);
    Buffer *FindBuffer(Server &server, const std::string &target);
    void SetChannelState(Server &server, const std::string &channel, ChannelState state);

    // Apply server state and dispatch incoming IRC command families.
    void HandleISupport(Server &server, const IrcMessage &message);
    void HandleMode(Server &server, const IrcMessage &message);
    void RenameNick(Server &server, const std::string &old_nick, const std::string &new_nick);
    void HandleConnectionMessage(Server &server, const IrcMessage &message);
    bool HandleBatchMessage(Server &server, const IrcMessage &message);
    void HandleUserStateMessage(Server &server, const IrcMessage &message);
    void HandleMembershipMessage(Server &server, const IrcMessage &message);
    void HandleChannelStateMessage(Server &server, const IrcMessage &message);
    void HandleStandardReplyMessage(Server &server, const IrcMessage &message);
    void HandleModernMessage(Server &server, const IrcMessage &message);
    bool HandleJoinErrorMessage(Server &server, const IrcMessage &message);
    void HandleChatMessage(Server &server, const IrcMessage &message);
    void HandleMessage(Server &server, const IrcMessage &message);

    // Interpret user input, commands, history, and completion.
    void Join(Server &server, const std::string &channel);
    void Query(Server &server, const std::string &nick);
    bool SendReply(
            Server &server,
            const std::string &target,
            const std::string &message_id,
            const std::string &text);
    bool SendReaction(
            Server &server,
            const std::string &target,
            const std::string &message_id,
            const std::string &reaction);
    bool HandleCommand(const std::string &input);
    InputHistory &SelectedInputHistory();
    void RecordInput(InputHistory &history, const std::string &text);
    void NavigateInputHistory(bool older);
    bool CompleteInput();
    void OnInput(wxCommandEvent &event);
    void OnInputChanged(wxCommandEvent &event);
    void OnInputKeyDown(wxKeyEvent &event);

    // Handle server, buffer, settings, search, and help dialogs.
    void OnAddServer(wxCommandEvent &event);
    void OnConnectServer(wxCommandEvent &event);
    void OnEditServer(wxCommandEvent &event);
    void OnDisconnectServer(wxCommandEvent &event);
    void OnDeleteServer(wxCommandEvent &event);
    bool RegisterAccount(
            wxWindow *parent,
            ServerConfig &config,
            wxSecretValue &password);
    bool ShowAccountRegistration(
            wxWindow *parent,
            Server &server,
            const std::string &account);
    void OnShowCertificate(wxCommandEvent &event);
    void OnJoinChannel(wxCommandEvent &event);
    void OnViewTopic(wxCommandEvent &event);
    void OnChangeTopic(wxCommandEvent &event);
    void OnProtocolTrace(wxCommandEvent &event);
    void ShowProtocolTrace(Server &server);
    bool HandleUserInformationReply(Server &server, const IrcMessage &message);
    void CloseBuffer(Server &server, const std::string &target);
    void MoveBuffer(Server &server, const std::string &target, int direction);
    void OnPeopleMenu(wxContextMenuEvent &event);
    void OnTreeMenu(wxTreeEvent &event);

    // Handle settings, ignore rules, and transcript search.
    void OnSettings(wxCommandEvent &event);
    void OnIgnoreRules(wxCommandEvent &event);
    void StartBufferSearch(int direction);
    void FindBufferMatch(int direction);
    void ContinueBufferSearchAfterHistory(
            Server &server,
            const std::string &target,
            const std::string &oldest_timestamp,
            const std::string &newest_timestamp);
    void OnFindBuffer(wxCommandEvent &event);
    void OnFindNext(wxCommandEvent &event);
    void OnFindPrevious(wxCommandEvent &event);
    void OnFindAllBuffers(wxCommandEvent &event);

    // Show license, command, and application information.
    void OnShowLicenses(wxCommandEvent &event);
    void ShowCommands();
    void OnShowCommands(wxCommandEvent &event);
    void OnAbout(wxCommandEvent &event);
};

wxFrame *CreateIrcClientFrame(
        wxConfigBase *config,
        std::string config_path,
        std::string state_path,
        std::string history_path,
        bool show_config_name);

#endif  // IRCCLIENTFRAME_H
