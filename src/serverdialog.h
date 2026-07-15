#ifndef SERVERDIALOG_H
#define SERVERDIALOG_H

#include <wx/wx.h>
#include <wx/secretstore.h>

#include <string>
#include <vector>

#include "nickservsettingspanel.h"

struct ServerConfig {
    // Connection and account identity.
    std::string name;
    std::string host;
    int port = 6697;
    std::string nickname;
    std::string account;
    bool nickserv_always_on = true;
    bool nickserv_auto_away = true;

    // TLS trust and optional client credentials.
    bool tls = true;
    bool verify_tls = true;
    std::string tls_fingerprint;
    std::string client_certificate;
    std::string client_key;

    // Conversations restored when this server reconnects.
    std::vector<std::string> channels;
    std::vector<std::string> queries;
};

class ServerDialog : public wxDialog {
public:
    explicit ServerDialog(wxWindow *parent);
    ServerDialog(
            wxWindow *parent,
            const ServerConfig &server,
            bool password_set);

    ServerConfig GetServer() const;
    wxSecretValue GetPassword() const;
    bool RegisterRequested() const;
    bool TransferDataFromWindow() override;

private:
    ServerDialog(
            wxWindow *parent,
            const ServerConfig &server,
            bool editing,
            bool password_set);

    bool editing_;
    bool register_requested_ = false;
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
    NickServSettingsPanel *nickserv_settings_;
};

#endif  // SERVERDIALOG_H
