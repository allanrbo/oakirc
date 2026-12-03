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
        wxDEFAULT_DIALOG_STYLE),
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
    for (auto *field : {this->host_, this->port_, this->account_}) {
        field->Bind(wxEVT_TEXT, [this](wxCommandEvent &event) {
            this->registered_password_ = wxSecretValue();
            this->password_->SetHint("");
            event.Skip();
        });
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

    // Keep proxy configuration limited to unauthenticated tunnel endpoints.
    fields->Add(new wxStaticText(this, wxID_ANY, "Proxy"), 0, wxALIGN_CENTER_VERTICAL);
    this->proxy_type_ = new wxChoice(this, wxID_ANY);
    this->proxy_type_->Append("None");
    this->proxy_type_->Append("SOCKS5");
    this->proxy_type_->Append("HTTP CONNECT");
    this->proxy_type_->SetSelection(server.proxy_type == "socks5" ? 1 : server.proxy_type == "http" ? 2 : 0);
    fields->Add(this->proxy_type_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Proxy host"), 0, wxALIGN_CENTER_VERTICAL);
    this->proxy_host_ = new wxTextCtrl(this, wxID_ANY, wxString::FromUTF8(server.proxy_host));
    fields->Add(this->proxy_host_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Proxy port"), 0, wxALIGN_CENTER_VERTICAL);
    this->proxy_port_ = new wxTextCtrl(
            this,
            wxID_ANY,
            server.proxy_port == 0 ? wxString() : wxString(std::to_string(server.proxy_port)));
    fields->Add(this->proxy_port_, 1, wxEXPAND);
    auto update_proxy_fields = [this]() {
        auto enabled = this->proxy_type_->GetSelection() != 0;
        this->proxy_host_->Enable(enabled);
        this->proxy_port_->Enable(enabled);
    };
    update_proxy_fields();
    this->proxy_type_->Bind(wxEVT_CHOICE, [update_proxy_fields](wxCommandEvent &event) {
        update_proxy_fields();
    });
    sizer->Add(tls_options, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
    this->tls_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        this->verify_tls_->Enable(this->tls_->GetValue());
    });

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
    server.tls = this->tls_->GetValue();
    server.verify_tls = this->verify_tls_->GetValue();
    server.tls_fingerprint = this->tls_fingerprint_->GetValue().ToStdString(wxMBConvUTF8());
    server.client_certificate = this->client_certificate_->GetValue().ToStdString(wxMBConvUTF8());
    server.client_key = this->client_key_->GetValue().ToStdString(wxMBConvUTF8());
    server.proxy_type = this->proxy_type_->GetSelection() == 1 ? "socks5" :
            this->proxy_type_->GetSelection() == 2 ? "http" : "";
    server.proxy_host = this->proxy_host_->GetValue().ToStdString(wxMBConvUTF8());
    long proxy_port = 0;
    this->proxy_port_->GetValue().ToLong(&proxy_port);
    server.proxy_port = proxy_port;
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
    bool certificate_set = !this->client_certificate_->GetValue().empty() &&
            !this->client_key_->GetValue().empty();
    if (!registering && this->account_->GetValue().empty() && password_set) {
        wxMessageBox("Account and password must both be filled in for authentication.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (!registering && !this->editing_ &&
            !this->account_->GetValue().empty() && !password_set && !certificate_set) {
        wxMessageBox("An account requires either a password or a client certificate.",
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
    long proxy_port;
    if (this->proxy_type_->GetSelection() != 0 &&
            (this->proxy_host_->GetValue().empty() ||
                    !this->proxy_port_->GetValue().ToLong(&proxy_port) ||
                    proxy_port < 1 || proxy_port > 65535)) {
        wxMessageBox("A proxy requires a host and a port between 1 and 65535.",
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

    // Retain the new secret without displaying it in the ordinary text field.
    this->registered_password_ = password;
    this->password_->Clear();
    this->password_->SetHint("Password stored");
    this->Layout();
}
