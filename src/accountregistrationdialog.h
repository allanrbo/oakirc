#ifndef ACCOUNTREGISTRATIONDIALOG_H
#define ACCOUNTREGISTRATIONDIALOG_H

#include <wx/secretstore.h>
#include <wx/wx.h>

#include <functional>
#include <string>

#include "nickservsettingspanel.h"

class AccountRegistrationDialog : public wxDialog {
public:
    using Submit = std::function<void(
            const std::string &,
            int,
            const std::string &,
            const std::string &,
            const std::string &,
            bool,
            const wxSecretValue &,
            bool,
            bool)>;

    AccountRegistrationDialog(
            wxWindow *parent,
            const std::string &host,
            int port,
            const std::string &nickname,
            const std::string &account,
            bool verify_tls,
            bool always_on,
            bool auto_away,
            Submit submit);

    void AppendConsole(const wxString &message);
    void RegistrationFailed(const wxString &message);
    void RegistrationSucceeded();

private:
    void OnRegister(wxCommandEvent &event);

    Submit submit_;
    wxTextCtrl *host_;
    wxTextCtrl *port_;
    wxTextCtrl *nickname_;
    wxTextCtrl *account_;
    wxTextCtrl *email_;
    wxCheckBox *verify_tls_;
    wxTextCtrl *password_;
    wxTextCtrl *confirmation_;
    NickServSettingsPanel *nickserv_settings_;
    wxTextCtrl *console_;
    wxStaticText *status_;
    wxButton *register_;
};

#endif  // ACCOUNTREGISTRATIONDIALOG_H
