#include "accountregistrationdialog.h"

AccountRegistrationDialog::AccountRegistrationDialog(
            wxWindow *parent,
            const std::string &account,
            Submit submit) :
        wxDialog(parent, wxID_ANY, "Register IRC Account"), submit_(std::move(submit)) {
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *fields = new wxFlexGridSizer(2, 5, 8);
    fields->AddGrowableCol(1);

    // Show the account name and collect the password twice.
    fields->Add(new wxStaticText(this, wxID_ANY, "Account"), 0, wxALIGN_CENTER_VERTICAL);
    fields->Add(new wxStaticText(this, wxID_ANY, wxString::FromUTF8(account)), 0, wxALIGN_CENTER_VERTICAL);
    fields->Add(new wxStaticText(this, wxID_ANY, "Password"), 0, wxALIGN_CENTER_VERTICAL);
    this->password_ = new wxTextCtrl(
            this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    fields->Add(this->password_, 1, wxEXPAND);
    fields->Add(new wxStaticText(this, wxID_ANY, "Confirm password"), 0, wxALIGN_CENTER_VERTICAL);
    this->confirmation_ = new wxTextCtrl(
            this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
    fields->Add(this->confirmation_, 1, wxEXPAND);
    sizer->Add(fields, 0, wxEXPAND | wxALL, 12);

    // Offer the common NickServ command while stating its exact server-side effect.
    this->always_on_ = new wxCheckBox(
            this, wxID_ANY, "Ask NickServ to keep this account online after disconnecting");
    this->always_on_->SetValue(true);
    sizer->Add(this->always_on_, 0, wxLEFT | wxRIGHT, 12);
    sizer->Add(
            new wxStaticText(
                    this,
                    wxID_ANY,
                    "Sends SET always-on true, allowing the server to buffer offline messages if supported."),
            0,
            wxLEFT | wxRIGHT | wxBOTTOM,
            12);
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

    this->SetSizerAndFit(sizer);
    this->SetMinSize(wxSize(480, -1));
    this->CentreOnParent();
    this->password_->SetFocus();
}

void AccountRegistrationDialog::OnRegister(wxCommandEvent &event) {
    // Reject empty or mismatched passwords without starting a network request.
    if (this->password_->GetValue().empty()) {
        this->status_->SetLabel("Enter a password.");
        return;
    }
    if (this->password_->GetValue() != this->confirmation_->GetValue()) {
        this->status_->SetLabel("Passwords do not match.");
        return;
    }

    // Disable resubmission until the server returns success or failure.
    this->password_->Enable(false);
    this->confirmation_->Enable(false);
    this->always_on_->Enable(false);
    this->register_->Enable(false);
    this->status_->SetLabel("Registering account...");
    this->submit_(wxSecretValue(this->password_->GetValue()), this->always_on_->GetValue());
}

void AccountRegistrationDialog::RegistrationFailed(const wxString &message) {
    // Let the user correct the password and retry after a structured failure.
    this->password_->Enable(true);
    this->confirmation_->Enable(true);
    this->always_on_->Enable(true);
    this->register_->Enable(true);
    this->status_->SetLabel(message);
    this->password_->SetFocus();
    this->password_->SelectAll();
    this->Layout();
}

void AccountRegistrationDialog::RegistrationSucceeded() {
    this->EndModal(wxID_OK);
}
