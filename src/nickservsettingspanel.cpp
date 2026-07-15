#include "nickservsettingspanel.h"

NickServSettingsPanel::NickServSettingsPanel(
            wxWindow *parent,
            bool always_on,
            bool auto_away) : wxPanel(parent) {
    auto *sizer = new wxStaticBoxSizer(wxVERTICAL, this, "Ergo NickServ settings");

    // Expose the two persistent Ergo account-presence settings.
    this->always_on_ = new wxCheckBox(
            this, wxID_ANY, "&Keep account online after disconnecting");
    this->always_on_->SetValue(always_on);
    sizer->Add(this->always_on_, 0, wxBOTTOM, 6);

    this->auto_away_ = new wxCheckBox(
            this, wxID_ANY, "Mark account &away when no clients are connected");
    this->auto_away_->SetValue(auto_away);
    sizer->Add(this->auto_away_);

    this->SetSizer(sizer);
}

bool NickServSettingsPanel::AlwaysOn() const {
    return this->always_on_->GetValue();
}

bool NickServSettingsPanel::AutoAway() const {
    return this->auto_away_->GetValue();
}

void NickServSettingsPanel::SetValues(bool always_on, bool auto_away) {
    this->always_on_->SetValue(always_on);
    this->auto_away_->SetValue(auto_away);
}
