#include <wx/cmdline.h>
#include <wx/fileconf.h>
#include <wx/filename.h>
#include <wx/snglinst.h>
#include <wx/stdpaths.h>
#include <wx/wx.h>

#include <openssl/evp.h>

#if defined(__WXGTK__)
#include <gdk/gdk.h>
#endif

#include <iomanip>
#include <sstream>

#include "ircclientframe.h"

namespace {
std::string ProfileHistoryDirectory(const std::string &config_path) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    EVP_Digest(
            config_path.data(), config_path.size(), digest, &length, EVP_sha256(), nullptr);
    std::ostringstream name;
    name << "profile_" << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < length; ++index) {
        name << std::setw(2) << static_cast<int>(digest[index]);
    }
    return name.str();
}
}  // namespace

class IrcClientApp : public wxApp {
public:
    void OnInitCmdLine(wxCmdLineParser &parser) override {
        wxApp::OnInitCmdLine(parser);
        parser.AddOption(wxEmptyString, "config", "use an explicit settings file", wxCMD_LINE_VAL_STRING);
    }

    bool OnCmdLineParsed(wxCmdLineParser &parser) override {
        if (!wxApp::OnCmdLineParsed(parser)) {
            return false;
        }
        this->custom_config_ = parser.Found("config", &this->config_option_);
        return true;
    }

    bool OnInit() override {
        if (!wxApp::OnInit()) {
            return false;
        }

#if defined(__WXGTK__)
        // Keep the desktop-file identity stable even when an AppImage filename changes.
        g_set_prgname("ircclient");
        gdk_set_program_class("Ircclient");
#endif

        // Resolve either the requested config file or the XDG default.
        wxStandardPaths::Get().SetFileLayout(wxStandardPaths::FileLayout_XDG);
        wxFileName config_file;
        if (this->custom_config_) {
            config_file.Assign(this->config_option_);
            config_file.MakeAbsolute();
            if (config_file.GetFullName().empty()) {
                wxLogError("The config path must name a file.");
                return false;
            }
        } else {
            config_file.AssignDir(wxStandardPaths::Get().GetUserConfigDir());
            config_file.AppendDir("ircclient");
            config_file.SetFullName("ircclient.conf");
        }

        // Ensure the config directory exists before opening the file.
        if (!wxDirExists(config_file.GetPath()) &&
                !wxFileName::Mkdir(config_file.GetPath(), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) {
            wxLogError("Could not create config directory: " + config_file.GetPath());
            return false;
        }

        // Prevent concurrent writers from sharing one profile and its runtime files.
        auto profile_id = ProfileHistoryDirectory(
                config_file.GetFullPath().ToStdString(wxMBConvUTF8()));
        if (!this->instance_checker_.Create(
                    "ircclient-" + wxString::FromUTF8(profile_id), config_file.GetPath())) {
            wxLogError("Could not create the profile lock.");
            return false;
        }
        if (this->instance_checker_.IsAnotherRunning()) {
            wxMessageBox(
                    "This IRC client profile is already open.",
                    "Profile Already Open",
                    wxOK | wxICON_ERROR);
            return false;
        }

        // Install the file-backed config as wxWidgets' application config.
        auto empty = wxEmptyString;
        auto *config = new wxFileConfig(
                "ircclient", empty, config_file.GetFullPath(), empty, wxCONFIG_USE_LOCAL_FILE);
        config->EnableAutoSave();
        wxConfigBase::Set(config);

        // Keep optional conversation history in the OS data area, outside configuration.
        wxFileName history_directory;
#if defined(__WXMSW__)
        history_directory.AssignDir(wxStandardPaths::Get().GetUserLocalDataDir());
#elif defined(__WXGTK__)
        wxString data_home;
        if (!wxGetEnv("XDG_DATA_HOME", &data_home) || data_home.empty()) {
            data_home = wxFileName::GetHomeDir() + "/.local/share";
        }
        history_directory.AssignDir(data_home);
        history_directory.AppendDir("ircclient");
#else
        history_directory.AssignDir(wxStandardPaths::Get().GetUserDataDir());
#endif
        history_directory.AppendDir("history");
        history_directory.AppendDir(wxString::FromUTF8(ProfileHistoryDirectory(
                config_file.GetFullPath().ToStdString(wxMBConvUTF8()))));

        // Create and show the application's main window.
        auto *frame = CreateIrcClientFrame(
                config,
                config_file.GetFullPath().ToStdString(wxMBConvUTF8()),
                (config_file.GetFullPath() + ".state").ToStdString(wxMBConvUTF8()),
                history_directory.GetFullPath().ToStdString(wxMBConvUTF8()),
                this->custom_config_);
        frame->Show();
        this->SetTopWindow(frame);
        return true;
    }

private:
    wxString config_option_;
    bool custom_config_ = false;
    wxSingleInstanceChecker instance_checker_;
};

wxIMPLEMENT_APP(IrcClientApp);
