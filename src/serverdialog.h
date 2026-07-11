#ifndef SERVERDIALOG_H
#define SERVERDIALOG_H

#include <wx/wx.h>

#include <string>
#include <vector>

struct ServerConfig {
    std::string name;
    std::string host;
    int port = 6667;
    std::string nickname;
    bool auto_connect = false;
    std::vector<std::string> channels;
};

class ServerDialog : public wxDialog {
public:
    explicit ServerDialog(wxWindow *parent);

    ServerConfig GetServer() const;
    bool TransferDataFromWindow() override;

private:
    wxTextCtrl *name_;
    wxTextCtrl *host_;
    wxTextCtrl *port_;
    wxTextCtrl *nickname_;
    wxCheckBox *auto_connect_;
};

#endif  // SERVERDIALOG_H
