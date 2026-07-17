#include "joinchanneldialog.h"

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
    // Build the channel entry and native report-style server list.
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    auto *entry = new wxBoxSizer(wxHORIZONTAL);
    entry->Add(new wxStaticText(this, wxID_ANY, "Channel"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    this->channel_ = new wxTextCtrl(this, wxID_ANY);
    entry->Add(this->channel_, 1, wxEXPAND);
    sizer->Add(entry, 0, wxEXPAND | wxALL, 12);

    this->channels_ = new wxListCtrl(
            this,
            wxID_ANY,
            wxDefaultPosition,
            wxDefaultSize,
            wxLC_REPORT | wxLC_SINGLE_SEL);
    this->channels_->AppendColumn("Channel", wxLIST_FORMAT_LEFT, 160);
    this->channels_->AppendColumn("Users", wxLIST_FORMAT_RIGHT, 70);
    this->channels_->AppendColumn("Topic", wxLIST_FORMAT_LEFT, 420);
    sizer->Add(this->channels_, 1, wxEXPAND | wxLEFT | wxRIGHT, 12);

    // Fetch LIST results on demand and use the selected row as the entry value.
    auto *buttons = new wxBoxSizer(wxHORIZONTAL);
    auto *list = new wxButton(this, wxID_ANY, "&List Channels");
    buttons->Add(list);
    buttons->AddStretchSpacer();
    auto *dialog_buttons = this->CreateButtonSizer(wxOK | wxCANCEL);
    buttons->Add(dialog_buttons);
    this->FindWindow(wxID_OK)->SetLabel("&Join");
    sizer->Add(buttons, 0, wxEXPAND | wxALL, 12);
    list->Bind(wxEVT_BUTTON, [this, fetch = std::move(fetch)](wxCommandEvent &event) {
        this->ClearChannels();
        fetch();
    });
    this->channels_->Bind(wxEVT_LIST_ITEM_SELECTED, [this](wxListEvent &event) {
        auto row = this->channels_->GetItemData(event.GetIndex());
        this->channel_->SetValue(wxString::FromUTF8(this->channel_rows_[row].channel));
    });
    this->channels_->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent &event) {
        auto row = this->channels_->GetItemData(event.GetIndex());
        this->channel_->SetValue(wxString::FromUTF8(this->channel_rows_[row].channel));
        this->EndModal(wxID_OK);
    });
    this->channels_->Bind(wxEVT_LIST_COL_CLICK, [this](wxListEvent &event) {
        auto column = event.GetColumn();
        this->sort_ascending_ = column == this->sort_column_ ? !this->sort_ascending_ : true;
        this->sort_column_ = column;
        this->channels_->SortItems(CompareChannels, reinterpret_cast<wxIntPtr>(this));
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
    auto row_bytes = channel.size() + users.size() + topic.size();
    if (this->channels_->GetItemCount() >= 30000 ||
            this->channel_bytes_ + row_bytes > 100 * 1024 * 1024) {
        return;
    }

    // Append the row and retain its exact channel name independently of display text.
    ChannelRow channel_row{channel, users, topic};
    wxString::FromUTF8(users).ToLong(&channel_row.user_count);
    this->channel_rows_.push_back(std::move(channel_row));
    auto row = this->channels_->InsertItem(this->channels_->GetItemCount(), wxString::FromUTF8(channel));
    this->channels_->SetItem(row, 1, wxString::FromUTF8(users));
    this->channels_->SetItem(row, 2, wxString::FromUTF8(topic));
    this->channels_->SetItemData(row, this->channel_rows_.size() - 1);
    this->channel_bytes_ += row_bytes;
}

void JoinChannelDialog::ClearChannels() {
    this->channels_->DeleteAllItems();
    this->channel_rows_.clear();
    this->channel_bytes_ = 0;
    this->sort_column_ = -1;
    this->sort_ascending_ = true;
}

int wxCALLBACK JoinChannelDialog::CompareChannels(wxIntPtr left, wxIntPtr right, wxIntPtr data) {
    auto *dialog = reinterpret_cast<JoinChannelDialog *>(data);
    auto &a = dialog->channel_rows_[left];
    auto &b = dialog->channel_rows_[right];
    int result = 0;
    if (dialog->sort_column_ == 1) {
        if (a.user_count < b.user_count) {
            result = -1;
        } else if (a.user_count > b.user_count) {
            result = 1;
        }
    } else {
        const auto &a_text = dialog->sort_column_ == 0 ? a.channel : a.topic;
        const auto &b_text = dialog->sort_column_ == 0 ? b.channel : b.topic;
        result = wxString::FromUTF8(a_text).CmpNoCase(wxString::FromUTF8(b_text));
    }
    if (result == 0) {
        result = wxString::FromUTF8(a.channel).CmpNoCase(wxString::FromUTF8(b.channel));
    }
    return dialog->sort_ascending_ ? result : -result;
}

bool JoinChannelDialog::TransferDataFromWindow() {
    if (this->channel_->GetValue().empty()) {
        wxMessageBox("Enter or select a channel.", "Join Channel", wxOK | wxICON_ERROR, this);
        return false;
    }
    return true;
}
