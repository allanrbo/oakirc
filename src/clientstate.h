#ifndef CLIENTSTATE_H
#define CLIENTSTATE_H

#include <wx/secretstore.h>
#include <wx/timer.h>
#include <wx/treectrl.h>
#include <wx/weakref.h>

#include <map>
#include <memory>
#include <string>

#include "ircstate.h"
#include "irctransport.h"
#include "saslclient.h"

struct Server : ServerState {
    // Own wxWidgets transport, credential, timer, and tree resources.
    unsigned long id = 0;
    std::unique_ptr<IrcTransport> transport;
    wxSecretValue password;
    wxSecretValue registration_password;
    std::unique_ptr<ScramSha256Client> scram;
    std::string sasl_challenge;
    int sasl_challenge_count = 0;
    std::unique_ptr<wxTimer> reconnect_timer;
    bool delete_after_transport_shutdown = false;
    wxTreeItemId tree_item;
    std::map<std::string, wxTreeItemId> buffer_tree_items;

    // Retain the optional protocol-trace window.
    wxWeakRef<wxFrame> protocol_trace_window;
    wxWeakRef<wxTextCtrl> protocol_trace_output;
};

#endif  // CLIENTSTATE_H
