#ifndef SERVERCONFIG_H
#define SERVERCONFIG_H

#include <string>
#include <vector>

struct ServerConfig {
    // Connection and account identity.
    std::string name;
    std::string host;
    int port = 6697;
    std::string nickname;
    std::string account;

    // TLS trust and optional client credentials.
    bool tls = true;
    bool verify_tls = true;
    std::string tls_fingerprint;
    std::string client_certificate;
    std::string client_key;

    // Optional unauthenticated proxy tunnel.
    std::string proxy_type;
    std::string proxy_host;
    int proxy_port = 0;

    // Conversations restored when this server reconnects.
    std::vector<std::string> channels;
    std::vector<std::string> queries;
};

#endif  // SERVERCONFIG_H
