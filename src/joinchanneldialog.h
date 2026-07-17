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
    void FinishChannels();
    bool TransferDataFromWindow() override;

private:
    struct ChannelRow {
        std::string channel;
        std::string users;
        std::string topic;
        long user_count = 0;
    };

    class ChannelList : public wxListCtrl {
    public:
        ChannelList(JoinChannelDialog *dialog);

        wxString OnGetItemText(long item, long column) const override;

    private:
        JoinChannelDialog *dialog_;
    };

    wxTextCtrl *channel_;
    ChannelList *channels_;
    wxButton *list_button_;
    wxStaticText *list_status_;
    std::vector<ChannelRow> channel_rows_;
    size_t channel_bytes_ = 0;
    size_t published_rows_ = 0;
    int sort_column_ = -1;
    bool sort_ascending_ = true;
    bool accepting_rows_ = false;
    bool publish_pending_ = false;

    void PublishRows();
    void SortRows();
};

#endif  // JOINCHANNELDIALOG_H
