#ifndef SERVERDIALOG_H
#define SERVERDIALOG_H

#include <wx/wx.h>
#include <wx/secretstore.h>

#include <functional>

#include "serverconfig.h"

class ServerDialog : public wxDialog {
public:
    using RegisterAccount = std::function<bool(
            wxWindow *,
            ServerConfig &,
            wxSecretValue &)>;

    ServerDialog(wxWindow *parent, RegisterAccount register_account);
    ServerDialog(
            wxWindow *parent,
            const ServerConfig &server,
            bool password_set,
            RegisterAccount register_account);

    ServerConfig GetServer() const;
    wxSecretValue GetPassword() const;
    bool TransferDataFromWindow() override;

private:
    ServerDialog(
            wxWindow *parent,
            const ServerConfig &server,
            bool editing,
            bool password_set,
            RegisterAccount register_account);

    bool editing_;
    RegisterAccount register_account_;
    wxSecretValue registered_password_;
    wxTextCtrl *name_;
    wxTextCtrl *host_;
    wxTextCtrl *port_;
    wxTextCtrl *nickname_;
    wxTextCtrl *account_;
    wxTextCtrl *password_;
    wxCheckBox *tls_;
    wxCheckBox *verify_tls_;
    wxTextCtrl *tls_fingerprint_;
    wxTextCtrl *client_certificate_;
    wxTextCtrl *client_key_;
    wxChoice *proxy_type_;
    wxTextCtrl *proxy_host_;
    wxTextCtrl *proxy_port_;

    bool Validate(bool registering);
    void UseRegisteredAccount(const ServerConfig &server, const wxSecretValue &password);
};

#endif  // SERVERDIALOG_H
