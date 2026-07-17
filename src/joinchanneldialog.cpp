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
        this->channel_->SetValue(wxString::FromUTF8(this->channel_names_[event.GetIndex()]));
    });
    this->channels_->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent &event) {
        this->channel_->SetValue(wxString::FromUTF8(this->channel_names_[event.GetIndex()]));
        this->EndModal(wxID_OK);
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
    auto row = this->channels_->InsertItem(this->channels_->GetItemCount(), wxString::FromUTF8(channel));
    this->channels_->SetItem(row, 1, wxString::FromUTF8(users));
    this->channels_->SetItem(row, 2, wxString::FromUTF8(topic));
    this->channel_names_.push_back(channel);
    this->channel_bytes_ += row_bytes;
}

void JoinChannelDialog::ClearChannels() {
    this->channels_->DeleteAllItems();
    this->channel_names_.clear();
    this->channel_bytes_ = 0;
}

bool JoinChannelDialog::TransferDataFromWindow() {
    if (this->channel_->GetValue().empty()) {
        wxMessageBox("Enter or select a channel.", "Join Channel", wxOK | wxICON_ERROR, this);
        return false;
    }
    return true;
}
