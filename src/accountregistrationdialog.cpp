#include "accountregistrationdialog.h"

AccountRegistrationDialog::AccountRegistrationDialog(
            wxWindow *parent,
            const std::string &host,
            int port,
            const std::string &nickname,
            const std::string &account,
            bool verify_tls,
            Submit submit) :
        wxDialog(parent, wxID_ANY, "Register IRC Account"), submit_(std::move(submit)) {
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *fields = new wxFlexGridSizer(2, 5, 8);
    fields->AddGrowableCol(1);

    // Explain the standardized helper and set expectations for other networks.
    auto *introduction = new wxStaticText(
            this,
            wxID_ANY,
            "This optional helper uses the IRCv3 draft/account-registration capability. "
            "Not all servers support it; some use NickServ or another network-specific "
            "registration procedure.");
    introduction->Wrap(580);
    sizer->Add(introduction, 0, wxEXPAND | wxALL, 12);

    // Collect the complete secure connection and account identity in one place.
    fields->Add(new wxStaticText(this, wxID_ANY, "Host(s)"), 0, wxALIGN_CENTER_VERTICAL);
    this->host_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(host));
    fields->Add(this->host_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Port"), 0, wxALIGN_CENTER_VERTICAL);
    this->port_ = new wxTextCtrl(this, wxID_ANY, std::to_string(port));
    fields->Add(this->port_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Nickname"), 0, wxALIGN_CENTER_VERTICAL);
    this->nickname_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(nickname));
    fields->Add(this->nickname_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Account"), 0, wxALIGN_CENTER_VERTICAL);
    this->account_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(account));
    fields->Add(this->account_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Email"), 0, wxALIGN_CENTER_VERTICAL);
    this->email_ = new wxTextCtrl(this, wxID_ANY);
    this->email_->SetHint("Only required by some servers");
    fields->Add(this->email_, 1, wxEXPAND);
    fields->AddSpacer(1);
    this->verify_tls_ = new wxCheckBox(this, wxID_ANY, "&Verify TLS certificate");
    this->verify_tls_->SetValue(verify_tls);
    fields->Add(this->verify_tls_);
    fields->Add(new wxStaticText(this, wxID_ANY, "Password"), 0, wxALIGN_CENTER_VERTICAL);
    this->password_ = new wxTextCtrl(
            this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    fields->Add(this->password_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Confirm password"), 0, wxALIGN_CENTER_VERTICAL);
    this->confirmation_ = new wxTextCtrl(
            this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    fields->Add(this->confirmation_, 1, wxEXPAND);
    sizer->Add(fields, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);

    // Offer optional Ergo account settings only as part of this registration transaction.
    auto *ergo_settings = new wxStaticBoxSizer(
            wxVERTICAL, this, "Optional Ergo account settings");
    this->always_on_ = new wxCheckBox(
            this, wxID_ANY, "&Keep account online after disconnecting");
    this->always_on_->SetValue(true);
    ergo_settings->Add(this->always_on_, 0, wxLEFT | wxRIGHT, 8);
    ergo_settings->Add(
            new wxStaticText(
                    this,
                    wxID_ANY,
                    "Command: /msg NickServ SET always-on true <registration password>"),
            0,
            wxLEFT | wxRIGHT,
            24);
    ergo_settings->AddSpacer(8);
    this->auto_away_ = new wxCheckBox(
            this, wxID_ANY, "Mark account &away when no clients are connected");
    this->auto_away_->SetValue(true);
    ergo_settings->Add(this->auto_away_, 0, wxLEFT | wxRIGHT, 8);
    ergo_settings->Add(
            new wxStaticText(
                    this,
                    wxID_ANY,
                    "Command: /msg NickServ SET auto-away true <registration password>"),
            0,
            wxLEFT | wxRIGHT,
            24);
    ergo_settings->AddSpacer(8);
    sizer->Add(ergo_settings, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);

    // Keep connection and protocol progress visible inside the registration flow.
    sizer->Add(new wxStaticText(this, wxID_ANY, "Connection log"), 0, wxLEFT | wxRIGHT, 12);
    this->console_ = new wxTextCtrl(
            this,
            wxID_ANY,
            wxEmptyString,
            wxDefaultPosition,
            wxSize(-1, 140),
            wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2);
    this->console_->SetFont(wxFontInfo().Family(wxFONTFAMILY_TELETYPE));
    sizer->Add(this->console_, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    this->status_ = new wxStaticText(this, wxID_ANY, " ");
    sizer->Add(this->status_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);

    // Keep the modal open while the asynchronous server response is pending.
    auto *buttons = new wxStdDialogButtonSizer;
    this->register_ = new wxButton(this, wxID_OK, "&Register");
    buttons->AddButton(this->register_);
    buttons->AddButton(new wxButton(this, wxID_CANCEL));
    buttons->Realize();
    sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    this->register_->Bind(wxEVT_BUTTON, &AccountRegistrationDialog::OnRegister, this);
    this->register_->SetDefault();
    this->SetAffirmativeId(wxID_OK);

    this->SetSizerAndFit(sizer);
    this->SetMinSize(wxSize(620, 620));
    this->CentreOnParent();
    this->account_->SetFocus();
    this->account_->SelectAll();
}

void AccountRegistrationDialog::OnRegister(wxCommandEvent &event) {
    // Validate the connection, identity, and matching password before connecting.
    long port;
    if (this->host_->GetValue().empty() || this->nickname_->GetValue().empty() ||
            this->account_->GetValue().empty()) {
        this->status_->SetLabel("Host, nickname, and account are required.");
        return;
    }
    if (!this->port_->GetValue().ToLong(&port) || port < 1 || port > 65535) {
        this->status_->SetLabel("Port must be between 1 and 65535.");
        return;
    }
    if (this->account_->GetValue().find(' ') != wxString::npos ||
            this->email_->GetValue().find(' ') != wxString::npos) {
        this->status_->SetLabel("Account and email cannot contain spaces.");
        return;
    }
    if (this->password_->GetValue().empty()) {
        this->status_->SetLabel("Enter a password.");
        return;
    }
    if (this->password_->GetValue() != this->confirmation_->GetValue()) {
        this->status_->SetLabel("Passwords do not match.");
        return;
    }

    // Disable the complete form until connection or registration succeeds or fails.
    this->host_->Enable(false);
    this->port_->Enable(false);
    this->nickname_->Enable(false);
    this->account_->Enable(false);
    this->email_->Enable(false);
    this->verify_tls_->Enable(false);
    this->password_->Enable(false);
    this->confirmation_->Enable(false);
    this->always_on_->Enable(false);
    this->auto_away_->Enable(false);
    this->register_->Enable(false);
    this->status_->SetLabel("Connecting securely...");
    this->AppendConsole(
            "Connecting to " + this->host_->GetValue() + ":" + this->port_->GetValue() + " using TLS...");
    this->submit_(
            this->host_->GetValue().ToStdString(wxMBConvUTF8()),
            port,
            this->nickname_->GetValue().ToStdString(wxMBConvUTF8()),
            this->account_->GetValue().ToStdString(wxMBConvUTF8()),
            this->email_->GetValue().ToStdString(wxMBConvUTF8()),
            this->verify_tls_->GetValue(),
            wxSecretValue(this->password_->GetValue()),
            this->always_on_->GetValue(),
            this->auto_away_->GetValue());
}

void AccountRegistrationDialog::AppendConsole(const wxString &message) {
    this->console_->AppendText(message + "\n");
    this->console_->SetInsertionPointEnd();
}

void AccountRegistrationDialog::RegistrationFailed(const wxString &message) {
    // Restore the complete form so connection settings or credentials can be corrected.
    this->host_->Enable(true);
    this->port_->Enable(true);
    this->nickname_->Enable(true);
    this->account_->Enable(true);
    this->email_->Enable(true);
    this->verify_tls_->Enable(true);
    this->password_->Enable(true);
    this->confirmation_->Enable(true);
    this->always_on_->Enable(true);
    this->auto_away_->Enable(true);
    this->register_->Enable(true);
    this->status_->SetLabel(message);
    this->AppendConsole("Error: " + message);
    this->password_->SetFocus();
    this->password_->SelectAll();
    this->Layout();
}

void AccountRegistrationDialog::RegistrationSucceeded() {
    this->EndModal(wxID_OK);
}
