#include "settingspage.h"

SettingsPanel::SettingsPanel(
        wxWindow *parent,
        wxConfigBase *config,
        std::function<void()> settings_changed) :
        wxPanel(parent), config_(config), settings_changed_(std::move(settings_changed)) {
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    this->hide_histserv_events_ = new wxCheckBox(this, wxID_ANY, "Hide HistServ join and quit messages");
    sizer->Add(this->hide_histserv_events_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->spell_check_ = new wxCheckBox(this, wxID_ANY, "Check spelling while typing");
    sizer->Add(this->spell_check_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->notifications_ = new wxCheckBox(this, wxID_ANY, "Enable desktop notifications");
    sizer->Add(this->notifications_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->notify_channel_messages_ = new wxCheckBox(this, wxID_ANY, "Notify for all channel messages");
    sizer->Add(this->notify_channel_messages_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    this->hide_notification_text_ = new wxCheckBox(this, wxID_ANY, "Hide message text in notifications");
    sizer->Add(this->hide_notification_text_, 0, wxALL, 12);
    this->SetSizerAndFit(sizer);
}

bool SettingsPanel::TransferDataToWindow() {
    this->hide_histserv_events_->SetValue(this->config_->ReadBool("/hide_histserv_events", false));
    this->spell_check_->SetValue(this->config_->ReadBool("/spell_check", true));
    this->notifications_->SetValue(this->config_->ReadBool("/notifications", true));
    this->notify_channel_messages_->SetValue(this->config_->ReadBool("/notify_channel_messages", false));
    this->hide_notification_text_->SetValue(this->config_->ReadBool("/hide_notification_text", false));
    this->hide_histserv_events_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    this->spell_check_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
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
    this->notify_channel_messages_->Enable(this->notifications_->GetValue());
    this->hide_notification_text_->Enable(this->notifications_->GetValue());
    return true;
}

bool SettingsPanel::TransferDataFromWindow() {
    this->config_->Write("/hide_histserv_events", this->hide_histserv_events_->GetValue());
    this->config_->Write("/spell_check", this->spell_check_->GetValue());
    this->config_->Write("/notifications", this->notifications_->GetValue());
    this->config_->Write("/notify_channel_messages", this->notify_channel_messages_->GetValue());
    this->config_->Write("/hide_notification_text", this->hide_notification_text_->GetValue());
    this->config_->Flush();
    this->settings_changed_();
    return true;
}

SettingsPage::SettingsPage(wxConfigBase *config, std::function<void()> settings_changed) :
        wxStockPreferencesPage(Kind_General), config_(config), settings_changed_(std::move(settings_changed)) {}

wxWindow *SettingsPage::CreateWindow(wxWindow *parent) {
    return new SettingsPanel(parent, this->config_, this->settings_changed_);
}
