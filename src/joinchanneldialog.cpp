#include "joinchanneldialog.h"

#include <algorithm>

JoinChannelDialog::ChannelList::ChannelList(JoinChannelDialog *dialog) :
        wxListCtrl(
                dialog,
                wxID_ANY,
                wxDefaultPosition,
                wxDefaultSize,
                wxLC_REPORT | wxLC_SINGLE_SEL | wxLC_VIRTUAL),
        dialog_(dialog) {}

wxString JoinChannelDialog::ChannelList::OnGetItemText(long item, long column) const {
    if (item < 0 || static_cast<size_t>(item) >= this->dialog_->channel_rows_.size()) {
        return "";
    }
    auto &row = this->dialog_->channel_rows_[item];
    if (column == 0) {
        return wxString::FromUTF8(row.channel);
    }
    if (column == 1) {
        return wxString::FromUTF8(row.users);
    }
    return wxString::FromUTF8(row.topic);
}

JoinChannelDialog::JoinChannelDialog(
        wxWindow *parent,
        const std::string &server_name,
        std::function<void()> fetch) :
        wxDialog(
                parent,
                wxID_ANY,
                "Join Channel - " + wxString::FromUTF8(server_name),
                wxDefaultPosition,
                wxSize(700, 450),
                wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER) {
    // Build the channel entry and virtual report-style server list.
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *entry = new wxBoxSizer(wxHORIZONTAL);
    entry->Add(new wxStaticText(this, wxID_ANY, "Channel"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    this->channel_ = new wxTextCtrl(this, wxID_ANY);
    entry->Add(this->channel_, 1, wxEXPAND);
    sizer->Add(entry, 0, wxEXPAND | wxALL, 12);

    this->channels_ = new ChannelList(this);
    this->channels_->AppendColumn("Channel", wxLIST_FORMAT_LEFT, 160);
    this->channels_->AppendColumn("Users", wxLIST_FORMAT_RIGHT, 70);
    this->channels_->AppendColumn("Topic", wxLIST_FORMAT_LEFT, 420);
    sizer->Add(this->channels_, 1, wxEXPAND | wxLEFT | wxRIGHT, 12);
    this->list_status_ = new wxStaticText(this, wxID_ANY, "");
    sizer->Add(this->list_status_, 0, wxLEFT | wxRIGHT | wxTOP, 12);

    // Fetch LIST results on demand and use the selected row as the entry value.
    auto *buttons = new wxBoxSizer(wxHORIZONTAL);
    this->list_button_ = new wxButton(this, wxID_ANY, "&List Channels");
    buttons->Add(this->list_button_);
    buttons->AddStretchSpacer();
    auto *dialog_buttons = this->CreateButtonSizer(wxOK | wxCANCEL);
    buttons->Add(dialog_buttons);
    this->FindWindow(wxID_OK)->SetLabel("&Join");
    sizer->Add(buttons, 0, wxEXPAND | wxALL, 12);
    this->list_button_->Bind(wxEVT_BUTTON, [this, fetch = std::move(fetch)](wxCommandEvent &event) {
        if (this->accepting_rows_) {
            this->accepting_rows_ = false;
            this->list_button_->SetLabel("&List Channels");
            this->list_status_->SetLabel(
                    "Stopped at " + std::to_string(this->channel_rows_.size()) + " channels");
            return;
        }
        this->ClearChannels();
        this->accepting_rows_ = true;
        this->list_button_->SetLabel("&Stop");
        this->list_status_->SetLabel("Loading channels...");
        fetch();
    });
    this->channels_->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent &event) {
        this->channel_->SetValue(wxString::FromUTF8(this->channel_rows_[event.GetIndex()].channel));
    });
    this->channels_->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent &event) {
        this->channel_->SetValue(wxString::FromUTF8(this->channel_rows_[event.GetIndex()].channel));
        this->EndModal(wxID_OK);
    });
    this->channels_->Bind(wxEVT_LIST_COL_CLICK, [this](wxListEvent &event) {
        auto column = event.GetColumn();
        this->sort_ascending_ = column == this->sort_column_ ? !this->sort_ascending_ : true;
        this->sort_column_ = column;
        this->SortRows();
    });

    this->SetSizer(sizer);
    this->channel_->SetFocus();
    this->CentreOnParent();
}

std::string JoinChannelDialog::GetChannel() const {
    return this->channel_->GetValue().ToStdString(wxMBConvUTF8());
}

void JoinChannelDialog::AddChannel(
        const std::string &channel,
        const std::string &users,
        const std::string &topic) {
    if (!this->accepting_rows_) {
        return;
    }
    auto row_bytes = channel.size() + users.size() + topic.size();
    if (this->channel_rows_.size() >= 30000 ||
            this->channel_bytes_ + row_bytes > 100 * 1024 * 1024) {
        this->accepting_rows_ = false;
        this->list_button_->SetLabel("&List Channels");
        this->list_status_->SetLabel("Channel list stopped at its safety limit");
        return;
    }

    // Append the row and retain its exact channel name independently of display text.
    ChannelRow channel_row{channel, users, topic};
    wxString::FromUTF8(users).ToLong(&channel_row.user_count);
    this->channel_rows_.push_back(std::move(channel_row));
    this->channel_bytes_ += row_bytes;
    if (!this->publish_pending_) {
        this->publish_pending_ = true;
        this->CallAfter([this]() {
            this->PublishRows();
        });
    }
}

void JoinChannelDialog::ClearChannels() {
    this->channels_->SetItemCount(0);
    this->channel_rows_.clear();
    this->channel_bytes_ = 0;
    this->published_rows_ = 0;
    this->sort_column_ = -1;
    this->sort_ascending_ = true;
}

void JoinChannelDialog::FinishChannels() {
    if (!this->accepting_rows_) {
        return;
    }
    this->accepting_rows_ = false;
    this->list_button_->SetLabel("&List Channels");
    this->list_status_->SetLabel(
            "Loaded " + std::to_string(this->channel_rows_.size()) + " channels");
    if (this->sort_column_ >= 0) {
        this->SortRows();
    }
}

void JoinChannelDialog::PublishRows() {
    this->published_rows_ = std::min(this->published_rows_ + 500, this->channel_rows_.size());
    this->channels_->SetItemCount(this->published_rows_);
    if (this->accepting_rows_) {
        this->list_status_->SetLabel(
                "Loading channels... " + std::to_string(this->channel_rows_.size()));
    }
    if (this->published_rows_ < this->channel_rows_.size()) {
        this->CallAfter([this]() {
            this->PublishRows();
        });
    } else {
        this->publish_pending_ = false;
    }
}

void JoinChannelDialog::SortRows() {
    std::stable_sort(this->channel_rows_.begin(), this->channel_rows_.end(), [&](const auto &a, const auto &b) {
        int result = 0;
        if (this->sort_column_ == 1) {
            if (a.user_count < b.user_count) {
                result = -1;
            } else if (a.user_count > b.user_count) {
                result = 1;
            }
        } else {
            const auto &a_text = this->sort_column_ == 0 ? a.channel : a.topic;
            const auto &b_text = this->sort_column_ == 0 ? b.channel : b.topic;
            result = wxString::FromUTF8(a_text).CmpNoCase(wxString::FromUTF8(b_text));
        }
        if (result == 0) {
            result = wxString::FromUTF8(a.channel).CmpNoCase(wxString::FromUTF8(b.channel));
        }
        return this->sort_ascending_ ? result < 0 : result > 0;
    });
    if (this->published_rows_ != 0) {
        this->channels_->RefreshItems(0, this->published_rows_ - 1);
    }
}

bool JoinChannelDialog::TransferDataFromWindow() {
    if (this->channel_->GetValue().empty()) {
        wxMessageBox("Enter or select a channel.", "Join Channel", wxOK | wxICON_ERROR, this);
        return false;
    }
    return true;
}
