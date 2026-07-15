#ifndef NICKSERVSETTINGSPANEL_H
#define NICKSERVSETTINGSPANEL_H

#include <wx/wx.h>

class NickServSettingsPanel : public wxPanel {
public:
    NickServSettingsPanel(wxWindow *parent, bool always_on, bool auto_away);

    bool AlwaysOn() const;
    bool AutoAway() const;
    void SetValues(bool always_on, bool auto_away);

private:
    wxCheckBox *always_on_;
    wxCheckBox *auto_away_;
};

#endif  // NICKSERVSETTINGSPANEL_H
