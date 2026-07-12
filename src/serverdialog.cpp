#include "serverdialog.h"

#include <wx/utils.h>

ServerDialog::ServerDialog(wxWindow *parent) : ServerDialog(parent, ServerConfig(), false) {}

ServerDialog::ServerDialog(wxWindow *parent, const ServerConfig &server) : ServerDialog(parent, server, true) {}

ServerDialog::ServerDialog(wxWindow *parent, const ServerConfig &server, bool editing) : wxDialog(
        parent,
        wxID_ANY,
        editing ? "Edit IRC Server" : "Add IRC Server",
        wxDefaultPosition,
        wxDefaultSize,
        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), editing_(editing) {
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *fields = new wxFlexGridSizer(2, 5, 8);
    fields->AddGrowableCol(1);

    // Collect the saved server details.
    fields->Add(new wxStaticText(this, wxID_ANY, "Name"), 0, wxALIGN_CENTER_VERTICAL);
    this->name_ = new wxTextCtrl(this, wxID_ANY, editing ? wxString::FromUTF8(server.name) : "Local Ergo");
    fields->Add(this->name_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Host(s)"), 0, wxALIGN_CENTER_VERTICAL);
    this->host_ = new wxTextCtrl(this, wxID_ANY, editing ? wxString::FromUTF8(server.host) : "127.0.0.1");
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
    fields->Add(this->password_, 1, wxEXPAND);
    sizer->Add(fields, 0, wxEXPAND | wxALL, 12);

    auto *tls_options = new wxBoxSizer(wxVERTICAL);
    this->tls_ = new wxCheckBox(this, wxID_ANY, "Use TLS");
    this->tls_->SetValue(server.tls);
    tls_options->Add(this->tls_, 0, wxBOTTOM, 6);
    this->verify_tls_ = new wxCheckBox(this, wxID_ANY, "Verify TLS certificate");
    this->verify_tls_->SetValue(server.verify_tls);
    this->verify_tls_->Enable(server.tls);
    tls_options->Add(this->verify_tls_);
    sizer->Add(tls_options, 0, wxLEFT | wxRIGHT | wxBOTTOM, 12);
    this->tls_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent &event) {
        this->verify_tls_->Enable(this->tls_->GetValue());
    });

    auto *buttons = this->CreateSeparatedButtonSizer(wxOK | wxCANCEL);
    sizer->Add(buttons, 0, wxEXPAND | wxALL, 12);
    this->FindWindow(wxID_OK)->SetLabel(editing ? "&Save" : "&Connect");

    this->SetSizerAndFit(sizer);
    this->SetMinSize(wxSize(440, -1));
    this->CentreOnParent();
}

ServerConfig ServerDialog::GetServer() const {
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
    return server;
}

wxSecretValue ServerDialog::GetPassword() const {
    return wxSecretValue(this->password_->GetValue());
}

bool ServerDialog::TransferDataFromWindow() {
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
    if (this->account_->GetValue().empty() && !this->password_->GetValue().empty()) {
        wxMessageBox("Account and password must both be filled in for authentication.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (!this->editing_ && !this->account_->GetValue().empty() && this->password_->GetValue().empty()) {
        wxMessageBox("Account and password must both be filled in for authentication.",
                "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    if (!this->account_->GetValue().empty() && !this->tls_->GetValue()) {
        wxMessageBox("Account authentication requires TLS.", "Invalid Server", wxOK | wxICON_ERROR, this);
        return false;
    }
    return true;
}
