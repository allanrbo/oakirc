#ifndef SETTINGSPAGE_H
#define SETTINGSPAGE_H

#include <wx/config.h>
#include <wx/preferences.h>
#include <wx/wx.h>

class SettingsPanel : public wxPanel {
public:
    SettingsPanel(wxWindow *parent, wxConfigBase *config);

    bool TransferDataToWindow() override;
    bool TransferDataFromWindow() override;

private:
    wxConfigBase *config_;
    wxCheckBox *hide_histserv_events_;
};

class SettingsPage : public wxStockPreferencesPage {
public:
    explicit SettingsPage(wxConfigBase *config);

    wxWindow *CreateWindow(wxWindow *parent) override;

private:
    wxConfigBase *config_;
};

#endif  // SETTINGSPAGE_H
