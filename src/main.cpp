#include <wx/aboutdlg.h>
#include <wx/wx.h>

#if !defined(__WXMSW__)
#include "../graphics/appicon/appicon.xpm"
#endif

#include "licenses.h"

namespace {
enum
{
    ID_ShowLicenses = wxID_HIGHEST + 1
};

class MainFrame : public wxFrame {
public:
    MainFrame() : wxFrame(nullptr, wxID_ANY, "IRC Client") {
        this->CreateMenus();
        this->CreateContent();
        this->ApplyIcon();
        this->SetMinSize(wxSize(720, 480));
        this->SetSize(wxSize(1000, 650));
        this->Centre();
    }

private:
    void CreateMenus() {
        auto *menu_bar = new wxMenuBar;

        auto *file_menu = new wxMenu;
        file_menu->Append(wxID_EXIT, "E&xit\tCtrl-Q");
        menu_bar->Append(file_menu, "&File");

        auto *help_menu = new wxMenu;
        help_menu->Append(ID_ShowLicenses, "&Licenses");
        help_menu->Append(wxID_ABOUT);
        menu_bar->Append(help_menu, "&Help");

        this->SetMenuBar(menu_bar);

        this->Bind(wxEVT_MENU, &MainFrame::OnExit, this, wxID_EXIT);
        this->Bind(wxEVT_MENU, &MainFrame::OnShowLicenses, this, ID_ShowLicenses);
        this->Bind(wxEVT_MENU, &MainFrame::OnAbout, this, wxID_ABOUT);
    }

    void CreateContent() {
        auto *panel = new wxPanel(this);
        auto *window_sizer = new wxBoxSizer(wxHORIZONTAL);

        // Show networks and channels on the left.
        auto *channel_sizer = new wxBoxSizer(wxVERTICAL);
        auto *channels = new wxListBox(panel, wxID_ANY);
        channel_sizer->Add(channels, 1, wxEXPAND);
        window_sizer->Add(channel_sizer, 0, wxEXPAND | wxALL, 8);

        // Keep the conversation and message entry in the center.
        auto *chat_sizer = new wxBoxSizer(wxVERTICAL);
        auto *chat_output = new wxTextCtrl(
                panel,
                wxID_ANY,
                wxEmptyString,
                wxDefaultPosition,
                wxDefaultSize,
                wxTE_MULTILINE | wxTE_READONLY);
        chat_sizer->Add(chat_output, 1, wxEXPAND | wxBOTTOM, 8);
        chat_sizer->Add(new wxTextCtrl(panel, wxID_ANY), 0, wxEXPAND);
        window_sizer->Add(chat_sizer, 1, wxEXPAND | wxTOP | wxBOTTOM, 8);

        // Show the people in the active channel on the right.
        auto *people_sizer = new wxBoxSizer(wxVERTICAL);
        auto *people = new wxListBox(panel, wxID_ANY);
        people_sizer->Add(people, 1, wxEXPAND);
        window_sizer->Add(people_sizer, 0, wxEXPAND | wxALL, 8);

        channels->SetMinSize(wxSize(180, -1));
        people->SetMinSize(wxSize(180, -1));
        panel->SetSizer(window_sizer);
    }

    void ApplyIcon() {
#if defined(__WXMSW__)
        wxIcon icon("appicon", wxBITMAP_TYPE_ICO_RESOURCE, 32, 32);
#else
        wxIcon icon(appicon);
#endif
        if (icon.IsOk()) {
            this->SetIcon(icon);
        }
    }

    void OnExit(wxCommandEvent &event) {
        this->Close(true);
    }

    void OnShowLicenses(wxCommandEvent &event) {
        wxDialog dialog(
                this,
                wxID_ANY,
                "Licenses",
                wxDefaultPosition,
                wxSize(640, 480),
                wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);

        auto *sizer = new wxBoxSizer(wxVERTICAL);
        auto *text = new wxTextCtrl(
                &dialog,
                wxID_ANY,
                wxString::FromUTF8(kLicensesText),
                wxDefaultPosition,
                wxDefaultSize,
                wxTE_MULTILINE | wxTE_READONLY | wxBORDER_NONE);
        text->SetMinSize(wxSize(600, 440));
        sizer->Add(text, 1, wxEXPAND | wxALL, 10);
        dialog.SetSizer(sizer);
        dialog.CentreOnParent();
        dialog.ShowModal();
    }

    void OnAbout(wxCommandEvent &event) {
        wxAboutDialogInfo info;
        info.SetName("IRC Client");
        info.SetVersion("1.0.0");
        info.SetDescription("IRCv3 desktop client.");
        info.AddDeveloper("Allan Riordan Boll");

        auto icon = this->GetIcon();
        if (!icon.IsOk()) {
#if defined(__WXMSW__)
            icon.LoadFile("appicon", wxBITMAP_TYPE_ICO_RESOURCE);
#else
            icon.CopyFromBitmap(wxBitmap(appicon));
#endif
        }
        if (icon.IsOk()) {
            info.SetIcon(icon);
        }

        wxAboutBox(info, this);
    }
};
}  // namespace

class IrcClientApp : public wxApp {
public:
    bool OnInit() override {
        auto *frame = new MainFrame();
        frame->Show();
        this->SetTopWindow(frame);
        return true;
    }
};

wxIMPLEMENT_APP(IrcClientApp);
