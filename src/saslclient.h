#ifndef SASLCLIENT_H
#define SASLCLIENT_H

#include <cstddef>
#include <string>

std::string GenerateScramNonce();
std::string SaslBase64Encode(const std::string &value);
bool SaslBase64Decode(const std::string &value, std::string &decoded);

class ScramSha256Client {
public:
    std::string Start(const std::string &account, const std::string &nonce);
    bool Continue(
            const std::string &server_first,
            const char *password,
            size_t password_size,
            std::string &client_final,
            std::string &error);
    bool Finish(const std::string &server_final, std::string &error);

private:
    std::string client_nonce_;
    std::string client_first_bare_;
    std::string expected_server_signature_;
};

#endif  // SASLCLIENT_H
