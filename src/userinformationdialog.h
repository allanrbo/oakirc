#ifndef USERINFORMATIONDIALOG_H
#define USERINFORMATIONDIALOG_H

#include <wx/wx.h>

#include "ircmessage.h"
#include "ircstate.h"

class UserInformationDialog : public wxDialog {
public:
    UserInformationDialog(wxWindow *parent, const Person &person, bool connected);

    bool HandleWhoisReply(const IrcMessage &message);

private:
    wxStaticText *account_;
    wxStaticText *username_;
    wxStaticText *hostname_;
    wxStaticText *status_;
    wxTextCtrl *details_;
    bool received_reply_ = false;

    void AppendDetail(const std::string &label, const std::string &value);
};

#endif  // USERINFORMATIONDIALOG_H
