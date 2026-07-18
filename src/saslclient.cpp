#include "saslclient.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <array>
#include <charconv>
#include <map>
#include <sstream>
#include <vector>

namespace {
bool ParseAttributes(const std::string &message, std::map<char, std::string> &attributes) {
    std::istringstream parts(message);
    std::string part;
    while (std::getline(parts, part, ',')) {
        if (part.size() < 3 || part[1] != '=' || attributes.count(part[0]) != 0) {
            return false;
        }
        attributes[part[0]] = part.substr(2);
    }
    return !attributes.empty();
}

std::array<unsigned char, 32> HmacSha256(
        const unsigned char *key,
        size_t key_size,
        const std::string &value) {
    std::array<unsigned char, 32> result;
    unsigned int result_size = 0;
    HMAC(
            EVP_sha256(),
            key,
            static_cast<int>(key_size),
            reinterpret_cast<const unsigned char *>(value.data()),
            value.size(),
            result.data(),
            &result_size);
    return result;
}
}  // namespace

std::string GenerateScramNonce() {
    std::array<unsigned char, 18> random;
    if (RAND_bytes(random.data(), random.size()) != 1) {
        return {};
    }
    std::string bytes(reinterpret_cast<const char *>(random.data()), random.size());
    auto nonce = SaslBase64Encode(bytes);
    while (!nonce.empty() && nonce.back() == '=') {
        nonce.pop_back();
    }
    return nonce;
}

std::string SaslBase64Encode(const std::string &value) {
    if (value.empty()) {
        return {};
    }
    std::string encoded(4 * ((value.size() + 2) / 3), '\0');
    EVP_EncodeBlock(
            reinterpret_cast<unsigned char *>(encoded.data()),
            reinterpret_cast<const unsigned char *>(value.data()),
            value.size());
    return encoded;
}

bool SaslBase64Decode(const std::string &value, std::string &decoded) {
    if (value.empty() || value.size() % 4 != 0) {
        return false;
    }
    std::string result(3 * (value.size() / 4), '\0');
    auto size = EVP_DecodeBlock(
            reinterpret_cast<unsigned char *>(result.data()),
            reinterpret_cast<const unsigned char *>(value.data()),
            value.size());
    if (size < 0) {
        return false;
    }
    if (!value.empty() && value.back() == '=') {
        --size;
        if (value.size() >= 2 && value[value.size() - 2] == '=') {
            --size;
        }
    }
    result.resize(size);
    decoded = std::move(result);
    return true;
}

std::string ScramSha256Client::Start(const std::string &account, const std::string &nonce) {
    std::string escaped_account;
    for (char character : account) {
        if (character == ',') {
            escaped_account += "=2C";
        } else if (character == '=') {
            escaped_account += "=3D";
        } else {
            escaped_account += character;
        }
    }
    this->client_nonce_ = nonce;
    this->client_first_bare_ = "n=" + escaped_account + ",r=" + nonce;
    this->expected_server_signature_.clear();
    return "n,," + this->client_first_bare_;
}

bool ScramSha256Client::Continue(
        const std::string &server_first,
        const char *password,
        size_t password_size,
        std::string &client_final,
        std::string &error) {
    // Validate the server nonce, salt, and bounded iteration count.
    std::map<char, std::string> attributes;
    if (!ParseAttributes(server_first, attributes) || attributes.count('r') == 0 ||
            attributes.count('s') == 0 || attributes.count('i') == 0 ||
            attributes['r'].size() <= this->client_nonce_.size() ||
            attributes['r'].compare(0, this->client_nonce_.size(), this->client_nonce_) != 0) {
        error = "The server sent an invalid SCRAM challenge.";
        return false;
    }
    unsigned int iterations = 0;
    auto parsed = std::from_chars(
            attributes['i'].data(),
            attributes['i'].data() + attributes['i'].size(),
            iterations);
    if (parsed.ec != std::errc() || parsed.ptr != attributes['i'].data() + attributes['i'].size() ||
            iterations == 0 || iterations > 1000000) {
        error = "The server sent an invalid SCRAM iteration count.";
        return false;
    }
    std::string salt;
    if (!SaslBase64Decode(attributes['s'], salt)) {
        error = "The server sent an invalid SCRAM salt.";
        return false;
    }

    // Derive the client proof and the server signature required for mutual authentication.
    std::array<unsigned char, 32> salted_password;
    if (PKCS5_PBKDF2_HMAC(
                password,
                password_size,
                reinterpret_cast<const unsigned char *>(salt.data()),
                salt.size(),
                iterations,
                EVP_sha256(),
                salted_password.size(),
                salted_password.data()) != 1) {
        error = "Could not derive the SCRAM authentication proof.";
        return false;
    }
    auto client_key = HmacSha256(
            salted_password.data(), salted_password.size(), "Client Key");
    std::array<unsigned char, 32> stored_key;
    unsigned int stored_key_size = 0;
    EVP_Digest(
            client_key.data(),
            client_key.size(),
            stored_key.data(),
            &stored_key_size,
            EVP_sha256(),
            nullptr);
    auto final_without_proof = "c=biws,r=" + attributes['r'];
    auto auth_message = this->client_first_bare_ + "," + server_first + "," + final_without_proof;
    auto client_signature = HmacSha256(
            stored_key.data(), stored_key.size(), auth_message);
    for (size_t index = 0; index < client_key.size(); ++index) {
        client_key[index] ^= client_signature[index];
    }
    auto server_key = HmacSha256(
            salted_password.data(), salted_password.size(), "Server Key");
    auto server_signature = HmacSha256(
            server_key.data(), server_key.size(), auth_message);

    // Retain only the expected server verifier after wiping derived password material.
    client_final = final_without_proof + ",p=" + SaslBase64Encode(std::string(
            reinterpret_cast<const char *>(client_key.data()), client_key.size()));
    this->expected_server_signature_.assign(
            reinterpret_cast<const char *>(server_signature.data()), server_signature.size());
    OPENSSL_cleanse(salted_password.data(), salted_password.size());
    OPENSSL_cleanse(client_key.data(), client_key.size());
    OPENSSL_cleanse(stored_key.data(), stored_key.size());
    OPENSSL_cleanse(client_signature.data(), client_signature.size());
    OPENSSL_cleanse(server_key.data(), server_key.size());
    OPENSSL_cleanse(server_signature.data(), server_signature.size());
    return true;
}

bool ScramSha256Client::Finish(const std::string &server_final, std::string &error) {
    std::map<char, std::string> attributes;
    if (!ParseAttributes(server_final, attributes)) {
        error = "The server sent an invalid final SCRAM response.";
        return false;
    }
    if (attributes.count('e') != 0) {
        error = "SCRAM authentication failed: " + attributes['e'];
        return false;
    }
    std::string verifier;
    if (attributes.count('v') == 0 || !SaslBase64Decode(attributes['v'], verifier) ||
            verifier.size() != this->expected_server_signature_.size() ||
            CRYPTO_memcmp(
                    verifier.data(),
                    this->expected_server_signature_.data(),
                    verifier.size()) != 0) {
        error = "The server's SCRAM identity could not be verified.";
        return false;
    }
    OPENSSL_cleanse(
            this->expected_server_signature_.data(),
            this->expected_server_signature_.size());
    this->expected_server_signature_.clear();
    return true;
}
