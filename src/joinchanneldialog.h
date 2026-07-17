#ifndef JOINCHANNELDIALOG_H
#define JOINCHANNELDIALOG_H

#include <wx/listctrl.h>
#include <wx/wx.h>

#include <functional>
#include <string>
#include <vector>

class JoinChannelDialog : public wxDialog {
public:
    JoinChannelDialog(wxWindow *parent, const std::string &server_name, std::function<void()> fetch);

    std::string GetChannel() const;
    void AddChannel(const std::string &channel, const std::string &users, const std::string &topic);
    void ClearChannels();
    bool TransferDataFromWindow() override;

private:
    wxTextCtrl *channel_;
    wxListCtrl *channels_;
    std::vector<std::string> channel_names_;
    size_t channel_bytes_ = 0;
};

#endif  // JOINCHANNELDIALOG_H
