#include "userinformationdialog.h"

UserInformationDialog::UserInformationDialog(
        wxWindow *parent,
        const Person &person,
        bool connected) :
        wxDialog(parent, wxID_ANY, "User Information - " + wxString::FromUTF8(person.nick)) {
    // Lay out the user state already known by the client.
    auto fields = new wxFlexGridSizer(2, 8, 12);
    fields->AddGrowableCol(1);
    auto add_field = [&](const wxString &name, wxStaticText *value) {
        fields->Add(new wxStaticText(this, wxID_ANY, name), 0, wxALIGN_CENTER_VERTICAL);
        fields->Add(value, 0, wxEXPAND | wxALIGN_CENTER_VERTICAL);
    };
    add_field("Nickname:", new wxStaticText(this, wxID_ANY, wxString::FromUTF8(person.nick)));
    wxString account = "Unknown";
    if (person.account == "0" || person.account == "*") {
        account = "Not authenticated";
    } else if (!person.account.empty()) {
        account = wxString::FromUTF8(person.account);
    }
    account_ = new wxStaticText(this, wxID_ANY, account);
    add_field("Account:", account_);
    username_ = new wxStaticText(this, wxID_ANY,
            person.username.empty() ? "Unknown" : wxString::FromUTF8(person.username));
    add_field("Username:", username_);
    hostname_ = new wxStaticText(this, wxID_ANY,
            person.hostname.empty() ? "Unknown" : wxString::FromUTF8(person.hostname));
    add_field("Hostname:", hostname_);
    status_ = new wxStaticText(this, wxID_ANY,
            connected ? "Checking..." : "Unknown (not connected)");
    add_field("Status:", status_);
    add_field("Privileges:", new wxStaticText(this, wxID_ANY,
            person.prefixes.empty() ? "None" : wxString::FromUTF8(person.prefixes)));

    // Reserve a separate area for the additional fields returned by WHOIS.
    details_ = new wxTextCtrl(
            this,
            wxID_ANY,
            connected ? "Waiting for WHOIS reply..." : "Connect to refresh this information.",
            wxDefaultPosition,
            wxSize(500, 160),
            wxTE_MULTILINE | wxTE_READONLY);
    auto content = new wxBoxSizer(wxVERTICAL);
    content->Add(fields, 0, wxEXPAND | wxALL, 12);
    content->Add(new wxStaticText(this, wxID_ANY, "WHOIS details:"), 0, wxLEFT | wxRIGHT, 12);
    content->Add(details_, 1, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    content->Add(CreateSeparatedButtonSizer(wxOK), 0, wxEXPAND | wxALL, 12);
    SetSizerAndFit(content);
    CentreOnParent();
}

void UserInformationDialog::AppendDetail(const std::string &label, const std::string &value) {
    if (!received_reply_) {
        details_->Clear();
        received_reply_ = true;
    }
    details_->AppendText(wxString::FromUTF8(label + value + "\n"));
}

bool UserInformationDialog::HandleWhoisReply(const IrcMessage &message) {
    // Update the cached identity fields from the standard WHOIS user reply.
    if (message.command == "311" && message.params.size() >= 6) {
        username_->SetLabel(wxString::FromUTF8(message.params[2]));
        hostname_->SetLabel(wxString::FromUTF8(message.params[3]));
        AppendDetail("Real name: ", message.params[5]);
        Layout();
        return true;
    }
    if (message.command == "330" && message.params.size() >= 3) {
        account_->SetLabel(wxString::FromUTF8(message.params[2]));
        AppendDetail("Account: ", message.params[2]);
        Layout();
        return true;
    }
    if (message.command == "301" && message.params.size() >= 3) {
        status_->SetLabel("Away");
        AppendDetail("Away: ", message.params.back());
        Layout();
        return true;
    }

    // Present the remaining common WHOIS fields without leaking them into chat.
    if (message.command == "312" && message.params.size() >= 4) {
        AppendDetail("Server: ", message.params[2] + " (" + message.params[3] + ")");
        return true;
    }
    if (message.command == "317" && message.params.size() >= 3) {
        AppendDetail("Idle: ", message.params[2] + " seconds");
        return true;
    }
    if (message.command == "319" && message.params.size() >= 3) {
        AppendDetail("Channels: ", message.params[2]);
        return true;
    }
    if (message.command == "318") {
        if (status_->GetLabel() == "Checking...") {
            status_->SetLabel("Online");
            Layout();
        }
        AppendDetail("", "WHOIS complete.");
        return true;
    }
    if (message.command == "401" && message.params.size() >= 3) {
        account_->SetLabel("");
        username_->SetLabel("");
        hostname_->SetLabel("");
        status_->SetLabel("Offline");
        AppendDetail("Error: ", message.params.back());
        Layout();
        return true;
    }
    if (message.command == "402" && message.params.size() >= 3) {
        status_->SetLabel("Unknown");
        AppendDetail("Error: ", message.params.back());
        Layout();
        return true;
    }

    // Preserve useful server-specific WHOIS additions as descriptive text.
    if (message.command == "276" || message.command == "307" || message.command == "310" ||
            message.command == "313" || message.command == "320" || message.command == "335" ||
            message.command == "338" || message.command == "378" || message.command == "379" ||
            message.command == "671") {
        AppendDetail("", message.params.back());
        return true;
    }
    return false;
}
