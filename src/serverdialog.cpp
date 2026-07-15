#include "serverdialog.h"

#include <wx/utils.h>

#include <algorithm>

ServerDialog::ServerDialog(
            wxWindow *parent,
            RegisterAccount register_account) :
        ServerDialog(parent, ServerConfig(), false, false, std::move(register_account)) {}

ServerDialog::ServerDialog(
            wxWindow *parent,
            const ServerConfig &server,
            bool password_set,
            RegisterAccount register_account) :
        ServerDialog(parent, server, true, password_set, std::move(register_account)) {}

ServerDialog::ServerDialog(
            wxWindow *parent,
            const ServerConfig &server,
            bool editing,
            bool password_set,
            RegisterAccount register_account) : wxDialog(
        parent,
        wxID_ANY,
        editing ? "Edit IRC Server" : "Add IRC Server",
        wxDefaultPosition,
        wxDefaultSize,
        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
        editing_(editing), register_account_(std::move(register_account)) {
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *fields = new wxFlexGridSizer(2, 5, 8);
    fields->AddGrowableCol(1);

    // Collect the connection and authentication details.
    fields->Add(new wxStaticText(this, wxID_ANY, "Name"), 0, wxALIGN_CENTER_VERTICAL);
    this->name_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.name));
    fields->Add(this->name_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Host(s)"), 0, wxALIGN_CENTER_VERTICAL);
    this->host_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.host));
    fields->Add(this->host_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Port"), 0, wxALIGN_CENTER_VERTICAL);
    this->port_ = new wxTextCtrl(this, wxID_ANY, std::to_string(server.port));
    fields->Add(this->port_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Nickname"), 0, wxALIGN_CENTER_VERTICAL);
    this->nickname_ = new wxTextCtrl(
            this, wxID_ANY, editing ? wxString::FromUTF8(server.nickname) : wxGetUserId());
    fields->Add(this->nickname_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Account"), 0, wxALIGN_CENTER_VERTICAL);
    this->account_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.account));
    fields->Add(this->account_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Password"), 0, wxALIGN_CENTER_VERTICAL);
    this->password_ = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    if (password_set) {
        this->password_->SetHint("Password stored");
    }
    fields->Add(this->password_, 1, wxEXPAND);
    sizer->Add(fields, 0, wxEXPAND | wxALL, 12);

    // Add certificate verification and client-certificate controls.
    auto *tls_options = new wxBoxSizer(wxVERTICAL);
    this->tls_ = new wxCheckBox(this, wxID_ANY, "Use &TLS");
    this->tls_->SetValue(server.tls);
    tls_options->Add(this->tls_, 0, wxBOTTOM, 6);
    this->verify_tls_ = new wxCheckBox(this, wxID_ANY, "&Verify TLS certificate");
    this->verify_tls_->SetValue(server.verify_tls);
    this->verify_tls_->Enable(server.tls);
    tls_options->Add(this->verify_tls_);
    fields->Add(new wxStaticText(this, wxID_ANY, "Trusted SHA-256 fingerprint"), 0, wxALIGN_CENTER_VERTICAL);
    this->tls_fingerprint_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.tls_fingerprint));
    fields->Add(this->tls_fingerprint_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Client certificate"), 0, wxALIGN_CENTER_VERTICAL);
    this->client_certificate_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.client_certificate));
    fields->Add(this->client_certificate_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Client private key"), 0, wxALIGN_CENTER_VERTICAL);
    this->client_key_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.client_key));
    fields->Add(this->client_key_, 1, wxEXPAND);
    sizer->Add(tls_options, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
    this->tls_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        this->verify_tls_->Enable(this->tls_->GetValue());
    });

    // Share persistent Ergo account settings with the registration dialog.
    this->nickserv_settings_ = new NickServSettingsPanel(
            this, server.nickserv_always_on, server.nickserv_auto_away);
    sizer->Add(this->nickserv_settings_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 12);

    // Open account registration without ending the server editor modal.
    auto *register_button = new wxButton(this, wxID_ANY, "&Register New Account...");
    sizer->Add(register_button, 0, wxALIGN_RIGHT | wxLEFT | wxRIGHT | wxBOTTOM, 12);
    register_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent &event) {
        if (!this->Validate(true)) {
            return;
        }
        auto server = this->GetServer();
        wxSecretValue password;
        if (this->register_account_(this, server, password)) {
            this->UseRegisteredAccount(server, password);
        }
    });

    // Finish the native dialog layout and choose the action label.
    auto *buttons = this->CreateSeparatedButtonSizer(wxOK | wxCANCEL);
    sizer->Add(buttons, 0, wxEXPAND | wxALL, 12);
    this->FindWindow(wxID_OK)->SetLabel(editing ? "&Save" : "&Connect");

    this->SetSizerAndFit(sizer);
    this->SetMinSize(wxSize(440, -1));
    this->CentreOnParent();
    this->name_->SetFocus();
}

ServerConfig ServerDialog::GetServer() const {
    // Copy the editable connection fields into a fresh config.
    ServerConfig server;
    server.name = this->name_->GetValue().ToStdString(wxMBConvUTF8());
    server.host = this->host_->GetValue().ToStdString(wxMBConvUTF8());
    long port;
    this->port_->GetValue().ToLong(&port);
    server.port = port;
    server.nickname = this->nickname_->GetValue().ToStdString(wxMBConvUTF8());
    server.account = this->account_->GetValue().ToStdString(wxMBConvUTF8());
    server.nickserv_always_on = this->nickserv_settings_->AlwaysOn();
    server.nickserv_auto_away = this->nickserv_settings_->AutoAway();
    server.tls = this->tls_->GetValue();
    server.verify_tls = this->verify_tls_->GetValue();
    server.tls_fingerprint = this->tls_fingerprint_->GetValue().ToStdString(wxMBConvUTF8());
    server.client_certificate = this->client_certificate_->GetValue().ToStdString(wxMBConvUTF8());
    server.client_key = this->client_key_->GetValue().ToStdString(wxMBConvUTF8());
    return server;
}

wxSecretValue ServerDialog::GetPassword() const {
    if (!this->password_->GetValue().empty()) {
        return wxSecretValue(this->password_->GetValue());
    }
    return this->registered_password_;
}

bool ServerDialog::TransferDataFromWindow() {
    return this->Validate(false);
}

bool ServerDialog::Validate(bool registering) {
    // Validate the required connection fields first.
    long port;
    if (this->name_->GetValue().empty() || this->host_->GetValue().empty() ||
            this->nickname_->GetValue().empty()) {
        wxMessageBox("Name, host, and nickname are required.", "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (!this->port_->GetValue().ToLong(&port) || port < 1 || port > 65535) {
        wxMessageBox("Port must be between 1 and 65535.", "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }

    // Require a complete, TLS-protected account login.
    bool password_set = !this->password_->GetValue().empty() ||
            this->registered_password_.GetSize() != 0;
    if (!registering && this->account_->GetValue().empty() && password_set) {
        wxMessageBox("Account and password must both be filled in for authentication.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (!registering && !this->editing_ &&
            !this->account_->GetValue().empty() && !password_set) {
        wxMessageBox("Account and password must both be filled in for authentication.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (!registering &&
            !this->account_->GetValue().empty() && !this->tls_->GetValue()) {
        wxMessageBox("Account authentication requires TLS.", "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }

    // Validate optional certificate pinning and client credentials.
    auto fingerprint = this->tls_fingerprint_->GetValue();
    fingerprint.Replace(":", "");
    if (!fingerprint.empty() && (fingerprint.size() != 64 ||
            !std::all_of(fingerprint.begin(), fingerprint.end(), [](wxUniChar c) { return wxIsxdigit(c); }))) {
        wxMessageBox("The trusted fingerprint must contain 64 hexadecimal SHA-256 digits.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (this->client_certificate_->GetValue().empty() != this->client_key_->GetValue().empty()) {
        wxMessageBox("Client certificate and private key must both be filled in.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    return true;
}

void ServerDialog::UseRegisteredAccount(
            const ServerConfig &server,
            const wxSecretValue &password) {
    // Bring connection and account values changed by registration back into this form.
    this->host_->SetValue(wxString::FromUTF8(server.host));
    this->port_->SetValue(std::to_string(server.port));
    this->nickname_->SetValue(wxString::FromUTF8(server.nickname));
    this->account_->SetValue(wxString::FromUTF8(server.account));
    this->tls_->SetValue(server.tls);
    this->verify_tls_->SetValue(server.verify_tls);
    this->verify_tls_->Enable(server.tls);
    this->nickserv_settings_->SetValues(
            server.nickserv_always_on, server.nickserv_auto_away);

    // Retain the new secret without displaying it in the ordinary text field.
    this->registered_password_ = password;
    this->password_->Clear();
    this->password_->SetHint("Password stored");
    this->Layout();
}
