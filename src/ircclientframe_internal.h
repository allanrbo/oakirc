#ifndef IRCCLIENTFRAME_INTERNAL_H
#define IRCCLIENTFRAME_INTERNAL_H

#include <wx/aboutdlg.h>
#include <wx/filename.h>
#include <wx/preferences.h>
#include <wx/secretstore.h>
#include <wx/socket.h>
#include <wx/spinctrl.h>
#include <wx/splitter.h>
#include <wx/timer.h>
#include <wx/treectrl.h>
#include <wx/wx.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#if !defined(__WXMSW__)
#include "../graphics/appicon/appicon.xpm"
#endif

#include "ircclientframe.h"
#include "ircmessage.h"
#include "licenses.h"
#include "serverdialog.h"
#include "settingspage.h"

#if !wxUSE_SECRETSTORE
#error "wxWidgets must be built with secret store support"
#endif

// IDs shared by menu and socket events across frame implementation files.
enum
{
    ID_ShowLicenses = wxID_HIGHEST + 1,
    ID_ShowCommands,
    ID_AddServer,
    ID_EditServer,
    ID_ConnectServer,
    ID_DisconnectServer,
    ID_DeleteServer,
    ID_ShowCertificate,
    ID_FindBuffer,
    ID_FindAllBuffers,
    ID_IgnoreRules,
    ID_ServerSocket
};

class BufferTreeData : public wxTreeItemData {
public:
    BufferTreeData(Server *server, std::string target) : server(server), target(std::move(target)) {}

    Server *server;
    std::string target;
};

class SubtleSplitterWindow : public wxSplitterWindow {
public:
    using wxSplitterWindow::wxSplitterWindow;

    void DrawSash(wxDC &dc) override {
        // Paint the draggable sash with the native panel colour.
        auto size = this->GetClientSize();
        auto sash_size = this->GetSashSize();
        auto sash_position = this->GetSashPosition();
        wxRect sash = this->GetSplitMode() == wxSPLIT_VERTICAL ?
                wxRect(sash_position, 0, sash_size, size.y) :
                wxRect(0, sash_position, size.x, sash_size);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxSystemSettings::GetColour(wxSYS_COLOUR_3DFACE));
        dc.DrawRectangle(sash);
    }
};

inline std::string Lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return std::tolower(c);
    });
    return value;
}

inline bool IsNoisyHistServText(const std::string &text) {
    return text.find(" joined the channel") != std::string::npos || text.find(" quit (") != std::string::npos;
}

inline std::string CurrentTimestamp() {
    return (wxDateTime::Now().ToUTC().FormatISOCombined('T') + ".000Z").ToStdString(wxMBConvUTF8());
}

inline wxString OpenSslError(const wxString &message) {
    unsigned long code = ERR_get_error();
    if (code == 0) {
        return message;
    }
    char detail[256];
    ERR_error_string_n(code, detail, sizeof(detail));
    return message + ": " + wxString::FromUTF8(detail);
}

#endif  // IRCCLIENTFRAME_INTERNAL_H
