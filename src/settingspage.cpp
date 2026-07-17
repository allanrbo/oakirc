#include "settingspage.h"

SettingsPanel::SettingsPanel(
        wxWindow *parent,
        wxConfigBase *config,
        const std::string &history_path,
        std::function<void()> settings_changed,
        std::function<void()> erase_history) :
        wxPanel(parent), config_(config), settings_changed_(std::move(settings_changed)) {
    // Lay out the message and notification preferences.
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    this->local_history_ = new wxCheckBox(
            this, wxID_ANY, "Store channel and direct-message history locally");
    sizer->Add(this->local_history_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    auto *history_location = new wxStaticText(
            this, wxID_ANY, "Stored in " + wxString::FromUTF8(history_path));
    history_location->Wrap(600);
    sizer->Add(history_location, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    auto *erase = new wxButton(this, wxID_ANY, "Erase Local History...");
    erase->Bind(wxEVT_BUTTON, [erase_history](wxCommandEvent &event) {
        erase_history();
    });
    sizer->Add(erase, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->hide_histserv_events_ = new wxCheckBox(this, wxID_ANY, "Hide HistServ join and quit messages");
    sizer->Add(this->hide_histserv_events_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->notifications_ = new wxCheckBox(this, wxID_ANY, "Enable desktop notifications");
    sizer->Add(this->notifications_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->notify_channel_messages_ = new wxCheckBox(this, wxID_ANY, "Notify for all channel messages");
    sizer->Add(this->notify_channel_messages_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->hide_notification_text_ = new wxCheckBox(this, wxID_ANY, "Hide message text in notifications");
    sizer->Add(this->hide_notification_text_, 0, wxLEFT | wxRIGHT | wxTOP, 12);

    // Keep protocol trace retention explicit and bounded.
    auto *trace = new wxBoxSizer(wxHORIZONTAL);
    trace->Add(new wxStaticText(this, wxID_ANY, "Protocol trace lines"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    this->protocol_trace_lines_ = new wxSpinCtrl(this, wxID_ANY);
    this->protocol_trace_lines_->SetRange(100, 100000);
    trace->Add(this->protocol_trace_lines_);
    sizer->Add(trace, 0, wxALL, 12);
    this->SetSizerAndFit(sizer);
}

bool SettingsPanel::TransferDataToWindow() {
    // Load the current values before showing the preferences page.
    this->local_history_->SetValue(this->config_->ReadBool("/local_history", false));
    this->hide_histserv_events_->SetValue(this->config_->ReadBool("/hide_histserv_events", false));
    this->notifications_->SetValue(this->config_->ReadBool("/notifications", true));
    this->notify_channel_messages_->SetValue(this->config_->ReadBool("/notify_channel_messages", false));
    this->hide_notification_text_->SetValue(this->config_->ReadBool("/hide_notification_text", false));
    this->protocol_trace_lines_->SetValue(this->config_->ReadLong("/protocol_trace_lines", 2000));

    // Apply checkbox changes immediately on platforms that expect it.
    this->local_history_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    this->hide_histserv_events_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });

    // Keep dependent notification choices disabled with their parent setting.
    this->notifications_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        this->notify_channel_messages_->Enable(this->notifications_->GetValue());
        this->hide_notification_text_->Enable(this->notifications_->GetValue());
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    this->notify_channel_messages_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    this->hide_notification_text_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    this->protocol_trace_lines_->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    this->notify_channel_messages_->Enable(this->notifications_->GetValue());
    this->hide_notification_text_->Enable(this->notifications_->GetValue());
    return true;
}

bool SettingsPanel::TransferDataFromWindow() {
    // Persist one coherent snapshot, then refresh the visible messages.
    this->config_->Write("/local_history", this->local_history_->GetValue());
    this->config_->Write("/hide_histserv_events", this->hide_histserv_events_->GetValue());
    this->config_->Write("/notifications", this->notifications_->GetValue());
    this->config_->Write("/notify_channel_messages", this->notify_channel_messages_->GetValue());
    this->config_->Write("/hide_notification_text", this->hide_notification_text_->GetValue());
    this->config_->Write("/protocol_trace_lines", this->protocol_trace_lines_->GetValue());
    this->config_->Flush();
    this->settings_changed_();
    return true;
}

SettingsPage::SettingsPage(
        wxConfigBase *config,
        std::string history_path,
        std::function<void()> settings_changed,
        std::function<void()> erase_history) :
        wxStockPreferencesPage(Kind_General),
        config_(config),
        history_path_(std::move(history_path)),
        settings_changed_(std::move(settings_changed)),
        erase_history_(std::move(erase_history)) {}

wxWindow *SettingsPage::CreateWindow(wxWindow *parent) {
    return new SettingsPanel(
            parent,
            this->config_,
            this->history_path_,
            this->settings_changed_,
            this->erase_history_);
}
