#ifndef SETTINGSPAGE_H
#define SETTINGSPAGE_H

#include <wx/config.h>
#include <wx/preferences.h>
#include <wx/spinctrl.h>
#include <wx/wx.h>

#include <functional>

class SettingsPanel : public wxPanel {
public:
    SettingsPanel(wxWindow *parent, wxConfigBase *config, std::function<void()> settings_changed);

    bool TransferDataToWindow() override;
    bool TransferDataFromWindow() override;

private:
    wxConfigBase *config_;
    std::function<void()> settings_changed_;
    wxCheckBox *hide_histserv_events_;
    wxCheckBox *notifications_;
    wxCheckBox *notify_channel_messages_;
    wxCheckBox *hide_notification_text_;
    wxSpinCtrl *protocol_trace_lines_;
};

class SettingsPage : public wxStockPreferencesPage {
public:
    SettingsPage(wxConfigBase *config, std::function<void()> settings_changed);

    wxWindow *CreateWindow(wxWindow *parent) override;

private:
    wxConfigBase *config_;
    std::function<void()> settings_changed_;
};

#endif  // SETTINGSPAGE_H
