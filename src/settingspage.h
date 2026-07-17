#ifndef SETTINGSPAGE_H
#define SETTINGSPAGE_H

#include <wx/config.h>
#include <wx/preferences.h>
#include <wx/spinctrl.h>
#include <wx/wx.h>

#include <functional>
#include <string>

class SettingsPanel : public wxPanel {
public:
    SettingsPanel(
            wxWindow *parent,
            wxConfigBase *config,
            const std::string &history_path,
            std::function<void()> settings_changed,
            std::function<void()> erase_history);

    bool TransferDataToWindow() override;
    bool TransferDataFromWindow() override;

private:
    wxConfigBase *config_;
    std::function<void()> settings_changed_;
    wxCheckBox *local_history_;
    wxCheckBox *hide_histserv_events_;
    wxCheckBox *notifications_;
    wxCheckBox *notify_channel_messages_;
    wxCheckBox *hide_notification_text_;
    wxSpinCtrl *protocol_trace_lines_;
};

class SettingsPage : public wxStockPreferencesPage {
public:
    SettingsPage(
            wxConfigBase *config,
            std::string history_path,
            std::function<void()> settings_changed,
            std::function<void()> erase_history);

    wxWindow *CreateWindow(wxWindow *parent) override;

private:
    wxConfigBase *config_;
    std::string history_path_;
    std::function<void()> settings_changed_;
    std::function<void()> erase_history_;
};

#endif  // SETTINGSPAGE_H
