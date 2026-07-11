#include "settingspage.h"

SettingsPanel::SettingsPanel(
        wxWindow *parent,
        wxConfigBase *config,
        std::function<void()> settings_changed) :
        wxPanel(parent), config_(config), settings_changed_(std::move(settings_changed)) {
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    this->hide_histserv_events_ = new wxCheckBox(this, wxID_ANY, "Hide HistServ join and quit messages");
    sizer->Add(this->hide_histserv_events_, 0, wxALL, 12);
    this->SetSizerAndFit(sizer);
}

bool SettingsPanel::TransferDataToWindow() {
    this->hide_histserv_events_->SetValue(this->config_->ReadBool("/hide_histserv_events", false));
    this->hide_histserv_events_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        if (wxPreferencesEditor::ShouldApplyChangesImmediately()) {
            this->TransferDataFromWindow();
        }
    });
    return true;
}

bool SettingsPanel::TransferDataFromWindow() {
    this->config_->Write("/hide_histserv_events", this->hide_histserv_events_->GetValue());
    this->config_->Flush();
    this->settings_changed_();
    return true;
}

SettingsPage::SettingsPage(wxConfigBase *config, std::function<void()> settings_changed) :
        wxStockPreferencesPage(Kind_General), config_(config), settings_changed_(std::move(settings_changed)) {}

wxWindow *SettingsPage::CreateWindow(wxWindow *parent) {
    return new SettingsPanel(parent, this->config_, this->settings_changed_);
}
