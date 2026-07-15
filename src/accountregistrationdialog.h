#ifndef ACCOUNTREGISTRATIONDIALOG_H
#define ACCOUNTREGISTRATIONDIALOG_H

#include <wx/secretstore.h>
#include <wx/wx.h>

#include <functional>
#include <string>

class AccountRegistrationDialog : public wxDialog {
public:
    using Submit = std::function<void(const wxSecretValue &, bool)>;

    AccountRegistrationDialog(wxWindow *parent, const std::string &account, Submit submit);

    void RegistrationFailed(const wxString &message);
    void RegistrationSucceeded();

private:
    void OnRegister(wxCommandEvent &event);

    Submit submit_;
    wxTextCtrl *password_;
    wxTextCtrl *confirmation_;
    wxCheckBox *always_on_;
    wxStaticText *status_;
    wxButton *register_;
};

#endif  // ACCOUNTREGISTRATIONDIALOG_H
