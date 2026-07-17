#ifndef IRCCLIENTFRAME_INTERNAL_H
#define IRCCLIENTFRAME_INTERNAL_H

#include <wx/aboutdlg.h>
#include <wx/filename.h>
#include <wx/preferences.h>
#include <wx/secretstore.h>
#include <wx/spinctrl.h>
#include <wx/splitter.h>
#include <wx/timer.h>
#include <wx/treectrl.h>
#include <wx/wx.h>

#include <openssl/evp.h>

#if defined(__WXGTK__)
#include <gtk/gtk.h>
#endif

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
#include "accountregistrationdialog.h"
#include "ircmessage.h"
#include "joinchanneldialog.h"
#include "licenses.h"
#include "serverdialog.h"
#include "settingspage.h"
#include "userinformationdialog.h"

#if !wxUSE_SECRETSTORE
#error "wxWidgets must be built with secret store support"
#endif

// IDs shared by menus and worker events across frame implementation files.
enum
{
    ID_ShowLicenses = wxID_HIGHEST + 1,
    ID_ShowCommands,
    ID_AddServer,
    ID_EditServer,
    ID_ConnectServer,
    ID_DisconnectServer,
    ID_DeleteServer,
    ID_ProtocolTrace,
    ID_ShowCertificate,
    ID_JoinChannel,
    ID_FindBuffer,
    ID_FindNext,
    ID_FindPrevious,
    ID_FindAllBuffers,
    ID_IgnoreRules,
    ID_TransportEvent,
    ID_LocalHistoryEvent
};

class BufferTreeData : public wxTreeItemData {
public:
    BufferTreeData(Server *server, std::string target) : server(server), target(std::move(target)) {}

    Server *server;
    std::string target;
};

class TranscriptTextCtrl : public wxTextCtrl {
public:
    TranscriptTextCtrl(
            wxWindow *parent,
            wxWindowID id,
            const wxString &value,
            const wxPoint &position,
            const wxSize &size,
            long style) : wxTextCtrl(parent, id, value, position, size, style) {
#if defined(__WXGTK__)
        this->adjustment_ = gtk_scrolled_window_get_vadjustment(
                GTK_SCROLLED_WINDOW(this->GetHandle()));
        this->adjustment_handler_ = g_signal_connect(
                this->adjustment_, "changed", G_CALLBACK(OnAdjustmentChanged), this);
#endif
    }

    ~TranscriptTextCtrl() override {
#if defined(__WXGTK__)
        g_signal_handler_disconnect(this->adjustment_, this->adjustment_handler_);
#endif
    }

    void SetBottomFollowing(bool follow) {
        this->follow_bottom_ = follow;
#if defined(__WXGTK__)
        if (this->follow_bottom_) {
            this->PinBottom();
        } else {
            this->preserved_value_ = gtk_adjustment_get_value(this->adjustment_);
        }
#endif
    }

    void AppendTextFollowing(const wxString &value) {
#if defined(__WXGTK__)
        auto bottom = gtk_adjustment_get_upper(this->adjustment_) -
                gtk_adjustment_get_page_size(this->adjustment_);
        this->SetBottomFollowing(
                gtk_adjustment_get_value(this->adjustment_) >= bottom - 1);
        this->AppendText(value);
#else
        auto scroll = this->GetScrollPos(wxVERTICAL);
        auto bottom = this->GetScrollRange(wxVERTICAL) - this->GetScrollThumb(wxVERTICAL);
        this->SetBottomFollowing(scroll >= bottom - 1);
        this->AppendText(value);
        if (this->follow_bottom_) {
            this->ShowPosition(this->GetLastPosition());
        } else {
            this->SetScrollPos(wxVERTICAL, scroll);
        }
#endif
    }

private:
#if defined(__WXGTK__)
    static void OnAdjustmentChanged(GtkAdjustment *, gpointer data) {
        auto *transcript = static_cast<TranscriptTextCtrl *>(data);
        if (transcript->follow_bottom_) {
            transcript->PinBottom();
        } else {
            transcript->RestorePosition();
        }
    }

    void PinBottom() {
        auto bottom = gtk_adjustment_get_upper(this->adjustment_) -
                gtk_adjustment_get_page_size(this->adjustment_);
        gtk_adjustment_set_value(
                this->adjustment_,
                std::max(gtk_adjustment_get_lower(this->adjustment_), bottom));
    }

    void RestorePosition() {
        auto bottom = gtk_adjustment_get_upper(this->adjustment_) -
                gtk_adjustment_get_page_size(this->adjustment_);
        gtk_adjustment_set_value(
                this->adjustment_,
                std::min(this->preserved_value_,
                        std::max(gtk_adjustment_get_lower(this->adjustment_), bottom)));
    }

    GtkAdjustment *adjustment_ = nullptr;
    gulong adjustment_handler_ = 0;
    double preserved_value_ = 0;
#endif
    bool follow_bottom_ = true;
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

#endif  // IRCCLIENTFRAME_INTERNAL_H
