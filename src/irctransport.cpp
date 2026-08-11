#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "irctransport.h"

#include <wx/thread.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <iomanip>
#include <optional>
#include <sstream>

#include "ircmessage.h"

namespace {
#ifdef _WIN32
using SocketHandle = SOCKET;
using SocketLength = int;
constexpr SocketHandle InvalidSocket = INVALID_SOCKET;
#else
using SocketHandle = int;
using SocketLength = socklen_t;
constexpr SocketHandle InvalidSocket = -1;
#endif

std::string OpenSslError(const std::string &message) {
    unsigned long code = ERR_get_error();
    if (code == 0) {
        return message;
    }
    char detail[256];
    ERR_error_string_n(code, detail, sizeof(detail));
    return message + ": " + detail;
}

std::string Lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return std::tolower(c);
    });
    return value;
}

bool SetNonblocking(SocketHandle socket) {
#ifdef _WIN32
    u_long enabled = 1;
    return ioctlsocket(static_cast<SOCKET>(socket), FIONBIO, &enabled) == 0;
#else
    int enabled = 1;
    return ioctl(socket, FIONBIO, &enabled) == 0;
#endif
}

void CloseSocket(SocketHandle socket) {
#ifdef _WIN32
    closesocket(socket);
#else
    close(socket);
#endif
}

bool SocketWouldBlock() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

bool SocketConnectInProgress() {
#ifdef _WIN32
    auto error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS || error == WSAEALREADY;
#else
    return errno == EINPROGRESS || errno == EALREADY;
#endif
}

bool WaitForSocket(SocketHandle socket, bool read, int milliseconds) {
    fd_set sockets;
    FD_ZERO(&sockets);
    FD_SET(socket, &sockets);
    timeval timeout = {milliseconds / 1000, (milliseconds % 1000) * 1000};
#ifdef _WIN32
    return select(0, read ? &sockets : nullptr, read ? nullptr : &sockets, nullptr, &timeout) > 0;
#else
    return select(socket + 1, read ? &sockets : nullptr, read ? nullptr : &sockets, nullptr, &timeout) > 0;
#endif
}

bool SocketConnected(SocketHandle socket) {
    int error = 0;
    SocketLength length = sizeof(error);
    return getsockopt(
                   socket,
                   SOL_SOCKET,
                   SO_ERROR,
#ifdef _WIN32
                   reinterpret_cast<char *>(&error),
#else
                   &error,
#endif
                   &length) == 0 &&
            error == 0;
}

bool IsIpLiteral(const std::string &host) {
    in_addr ipv4;
    in6_addr ipv6;
    return inet_pton(AF_INET, host.c_str(), &ipv4) == 1 ||
            inet_pton(AF_INET6, host.c_str(), &ipv6) == 1;
}

std::string CommandName(const std::string &line) {
    auto command_start = line.empty() || line[0] != '@' ? 0 : line.find(' ');
    if (command_start == std::string::npos) {
        return "";
    }
    if (command_start != 0) {
        ++command_start;
    }
    auto command_end = line.find(' ', command_start);
    return Lowercase(line.substr(command_start, command_end - command_start));
}

bool IsChatCommand(const std::string &line) {
    auto command = CommandName(line);
    return command == "privmsg" || command == "notice" || command == "tagmsg" ||
            command == "batch";
}

bool IsPriorityCommand(const std::string &line) {
    auto command = CommandName(line);
    return command == "ping" || command == "pong" || command == "cap" ||
            command == "authenticate";
}

std::string CertificateDetails(X509 *certificate) {
    // Format the certificate identity and validity period.
    char subject[1024];
    char issuer[1024];
    X509_NAME_oneline(X509_get_subject_name(certificate), subject, sizeof(subject));
    X509_NAME_oneline(X509_get_issuer_name(certificate), issuer, sizeof(issuer));
    auto format_time = [](const ASN1_TIME *time) {
        BIO *bio = BIO_new(BIO_s_mem());
        ASN1_TIME_print(bio, time);
        char *data;
        auto size = BIO_get_mem_data(bio, &data);
        std::string result(data, size);
        BIO_free(bio);
        return result;
    };

    // Add the conventional colon-separated SHA-256 fingerprint.
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length;
    X509_digest(certificate, EVP_sha256(), digest, &length);
    std::ostringstream fingerprint;
    fingerprint << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < length; ++i) {
        if (i != 0) {
            fingerprint << ':';
        }
        fingerprint << std::setw(2) << static_cast<int>(digest[i]);
    }

    return "Subject: " + std::string(subject) + "\nIssuer: " + issuer +
            "\nValid from: " + format_time(X509_get0_notBefore(certificate)) +
            "\nValid until: " + format_time(X509_get0_notAfter(certificate)) +
            "\nSHA-256: " + fingerprint.str();
}
}  // namespace

struct IrcTransport::Connection {
    SocketHandle socket = InvalidSocket;
    SSL_CTX *ssl_context = nullptr;
    SSL *ssl = nullptr;
    std::string received;
    std::string certificate_details;
    bool tls = false;

    ~Connection() {
        if (ssl != nullptr) {
            SSL_shutdown(ssl);
            SSL_free(ssl);
        }
        if (ssl_context != nullptr) {
            SSL_CTX_free(ssl_context);
        }
        if (socket != InvalidSocket) {
            CloseSocket(socket);
        }
    }
};

struct IrcTransport::ResolvedAddress {
    int family = AF_UNSPEC;
    uint32_t ipv4 = 0;
    std::array<unsigned char, 16> ipv6 = {};
};

struct IrcTransport::ResolverRequest {
    std::string host;
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
    std::vector<ResolvedAddress> addresses;
};

IrcTransport::IrcTransport(wxEvtHandler *event_target, int event_id, void *owner) :
        event_target_(event_target), event_id_(event_id), owner_(owner), thread_(&IrcTransport::Run, this) {}

IrcTransport::~IrcTransport() {
    this->Shutdown();
}

bool IrcTransport::Cancelled(unsigned long generation) const {
    return this->stop_requested_.load() || this->requested_generation_.load() != generation;
}

bool IrcTransport::Queue(Command command) {
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->stopping_) {
            return false;
        }
        size_t command_limit = command.chat ? 1000 : 1100;
        size_t byte_limit = command.chat ? 1024 * 1024 : 2 * 1024 * 1024;
        if (this->commands_.size() >= command_limit ||
                this->queued_bytes_ + command.line.size() > byte_limit) {
            return false;
        }
        this->queued_bytes_ += command.line.size();
        this->commands_.push_back(std::move(command));
    }
    this->condition_.notify_one();
    return true;
}

void IrcTransport::Connect(IrcTransportConfig config, unsigned long generation) {
    this->requested_generation_.store(generation);
    Command command;
    command.type = CommandType::Connect;
    command.generation = generation;
    command.config = std::move(config);
    this->Queue(std::move(command));
}

bool IrcTransport::Send(std::string line, unsigned long generation) {
    Command command;
    command.type = CommandType::Send;
    command.generation = generation;
    command.line = std::move(line);
    command.chat = IsChatCommand(command.line);
    command.priority = IsPriorityCommand(command.line);
    return this->Queue(std::move(command));
}

void IrcTransport::Disconnect(unsigned long generation) {
    this->requested_generation_.store(generation);
    Command command;
    command.type = CommandType::Disconnect;
    command.generation = generation;
    this->Queue(std::move(command));
}

void IrcTransport::ShutdownAfterPendingWrites() {
    // Place shutdown behind queued sends and report completion without blocking the UI.
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->stopping_) {
            return;
        }
        this->stopping_ = true;
        Command command;
        command.type = CommandType::Shutdown;
        command.generation = this->requested_generation_.load();
        command.notify = true;
        this->commands_.push_back(std::move(command));
    }
    this->condition_.notify_one();
}

void IrcTransport::Shutdown() {
    this->stop_requested_.store(true);
    bool notify = false;
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (!this->stopping_) {
            this->stopping_ = true;
            this->commands_.clear();
            this->queued_bytes_ = 0;
            Command command;
            command.type = CommandType::Shutdown;
            this->commands_.push_back(std::move(command));
            notify = true;
        }
    }
    if (notify) {
        this->condition_.notify_one();
    }
    if (this->thread_.joinable()) {
        this->thread_.join();
    }
}

void IrcTransport::Post(IrcTransportEvent event) {
    event.owner = this->owner_;
    wxThreadEvent thread_event(wxEVT_THREAD, this->event_id_);
    thread_event.SetPayload(std::move(event));
    wxQueueEvent(this->event_target_, thread_event.Clone());
}

bool IrcTransport::QueueLines(
        std::vector<std::string> lines,
        unsigned long generation) {
    bool post_event = false;
    {
        std::lock_guard<std::mutex> lock(this->pending_lines_mutex_);
        if (this->pending_lines_generation_ != generation) {
            this->pending_lines_.clear();
            this->pending_line_bytes_ = 0;
            this->pending_lines_generation_ = generation;
            this->lines_event_pending_ = false;
        }
        size_t bytes = 0;
        for (auto &line : lines) {
            bytes += line.size();
        }
        if (this->pending_lines_.size() + lines.size() > 5000 ||
                this->pending_line_bytes_ + bytes > 5 * 1024 * 1024) {
            return false;
        }
        this->pending_line_bytes_ += bytes;
        for (auto &line : lines) {
            this->pending_lines_.push_back(std::move(line));
        }
        if (!this->lines_event_pending_) {
            this->lines_event_pending_ = true;
            post_event = true;
        }
    }
    if (post_event) {
        IrcTransportEvent event;
        event.generation = generation;
        event.type = IrcTransportEventType::Lines;
        this->Post(std::move(event));
    }
    return true;
}

std::vector<std::string> IrcTransport::TakeLines(unsigned long generation) {
    std::lock_guard<std::mutex> lock(this->pending_lines_mutex_);
    if (this->pending_lines_generation_ != generation) {
        return {};
    }
    std::vector<std::string> lines;
    lines.swap(this->pending_lines_);
    this->pending_line_bytes_ = 0;
    this->lines_event_pending_ = false;
    return lines;
}

std::vector<IrcTransport::ResolvedAddress> IrcTransport::Resolve(
        const Command &command,
        std::string &error) {
    auto resolve_host = command.config.proxy_type.empty() ?
            command.config.host : command.config.proxy_host;

    // Reuse one unresolved request so repeated reconnects cannot accumulate stuck threads.
    bool start_request = this->resolver_ == nullptr || this->resolver_->host != resolve_host;
    if (!start_request) {
        std::lock_guard<std::mutex> lock(this->resolver_->mutex);
        start_request = this->resolver_->done;
    }
    if (start_request) {
        this->resolver_ = std::make_shared<ResolverRequest>();
        this->resolver_->host = resolve_host;
        auto request = this->resolver_;
        std::thread([request]() {
            addrinfo hints = {};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo *addresses = nullptr;
            auto result = getaddrinfo(request->host.c_str(), nullptr, &hints, &addresses);

            // Copy every usable result before releasing resolver-owned storage.
            if (result == 0) {
                for (auto *entry = addresses; entry != nullptr; entry = entry->ai_next) {
                    ResolvedAddress resolved;
                    resolved.family = entry->ai_family;
                    if (entry->ai_family == AF_INET) {
                        auto *address = reinterpret_cast<sockaddr_in *>(entry->ai_addr);
                        resolved.ipv4 = ntohl(address->sin_addr.s_addr);
                    } else if (entry->ai_family == AF_INET6) {
                        auto *address = reinterpret_cast<sockaddr_in6 *>(entry->ai_addr);
                        std::copy(
                                std::begin(address->sin6_addr.s6_addr),
                                std::end(address->sin6_addr.s6_addr),
                                resolved.ipv6.begin());
                    } else {
                        continue;
                    }
                    request->addresses.push_back(resolved);
                }
            }
            if (addresses != nullptr) {
                freeaddrinfo(addresses);
            }
            {
                std::lock_guard<std::mutex> lock(request->mutex);
                request->done = true;
            }
            request->condition.notify_all();
        }).detach();
    }

    // Wait with cancellation and a hard deadline outside the uninterruptible resolver call.
    auto request = this->resolver_;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    std::unique_lock<std::mutex> lock(request->mutex);
    while (!request->done) {
        if (this->Cancelled(command.generation)) {
            error = "Connection cancelled.";
            return {};
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "DNS lookup timed out for " + resolve_host + ".";
            return {};
        }
        request->condition.wait_for(lock, std::chrono::milliseconds(100));
    }
    if (request->addresses.empty()) {
        error = "DNS lookup failed for " + resolve_host + ".";
        return {};
    }

    return request->addresses;
}

bool IrcTransport::ProxyWrite(
        Connection &connection,
        const std::string &data,
        unsigned long generation,
        std::string &error) {
    size_t offset = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (offset < data.size()) {
        if (this->Cancelled(generation)) {
            error = "Connection cancelled.";
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "Proxy write timed out.";
            return false;
        }
        auto count = ::send(
                connection.socket,
                data.data() + offset,
                static_cast<int>(data.size() - offset),
                0);
        if (count < 0 && SocketWouldBlock()) {
            WaitForSocket(connection.socket, false, 100);
            continue;
        }
        if (count <= 0) {
            error = "Proxy connection closed while writing.";
            return false;
        }
        offset += count;
    }
    return true;
}

bool IrcTransport::ProxyRead(
        Connection &connection,
        size_t size,
        unsigned long generation,
        std::string &data,
        std::string &error) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (data.size() < size) {
        if (this->Cancelled(generation)) {
            error = "Connection cancelled.";
            return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "Proxy response timed out.";
            return false;
        }
        std::array<char, 512> buffer;
        auto wanted = std::min(buffer.size(), size - data.size());
        auto count = ::recv(
                connection.socket, buffer.data(), static_cast<int>(wanted), 0);
        if (count < 0 && SocketWouldBlock()) {
            WaitForSocket(connection.socket, true, 100);
            continue;
        }
        if (count <= 0) {
            error = "Proxy connection closed while reading.";
            return false;
        }
        data.append(buffer.data(), count);
    }
    return true;
}

bool IrcTransport::OpenProxyTunnel(
        Connection &connection,
        const Command &command,
        std::string &error) {
    if (command.config.proxy_type == "socks5") {
        // Negotiate an unauthenticated SOCKS5 connection using proxy-side DNS.
        if (!this->ProxyWrite(connection, std::string("\x05\x01\x00", 3), command.generation, error)) {
            return false;
        }
        std::string greeting;
        if (!this->ProxyRead(connection, 2, command.generation, greeting, error) ||
                greeting != std::string("\x05\x00", 2)) {
            error = "SOCKS5 proxy does not allow unauthenticated connections.";
            return false;
        }
        if (command.config.host.empty() || command.config.host.size() > 255) {
            error = "IRC hostname is too long for SOCKS5.";
            return false;
        }
        std::string request("\x05\x01\x00\x03", 4);
        request += static_cast<char>(command.config.host.size());
        request += command.config.host;
        request += static_cast<char>((command.config.port >> 8) & 0xff);
        request += static_cast<char>(command.config.port & 0xff);
        if (!this->ProxyWrite(connection, request, command.generation, error)) {
            return false;
        }
        std::string reply;
        if (!this->ProxyRead(connection, 4, command.generation, reply, error) ||
                static_cast<unsigned char>(reply[0]) != 5 || reply[1] != 0) {
            error = "SOCKS5 proxy rejected the IRC connection.";
            return false;
        }
        size_t address_size = 0;
        auto address_type = static_cast<unsigned char>(reply[3]);
        if (address_type == 1) {
            address_size = 4;
        } else if (address_type == 4) {
            address_size = 16;
        } else if (address_type == 3) {
            if (!this->ProxyRead(connection, 5, command.generation, reply, error)) {
                return false;
            }
            address_size = static_cast<unsigned char>(reply[4]);
        } else {
            error = "SOCKS5 proxy returned an invalid address type.";
            return false;
        }
        return this->ProxyRead(
                connection, reply.size() + address_size + 2, command.generation, reply, error);
    }

    // Establish an unauthenticated HTTP CONNECT tunnel and bound its response headers.
    auto authority = command.config.host.find(':') == std::string::npos ? command.config.host :
            "[" + command.config.host + "]";
    authority += ":" + std::to_string(command.config.port);
    auto request = "CONNECT " + authority + " HTTP/1.1\r\nHost: " + authority + "\r\n\r\n";
    if (!this->ProxyWrite(connection, request, command.generation, error)) {
        return false;
    }
    std::string response;
    while (response.find("\r\n\r\n") == std::string::npos && response.size() < 8192) {
        if (!this->ProxyRead(connection, response.size() + 1, command.generation, response, error)) {
            return false;
        }
    }
    auto line_end = response.find("\r\n");
    auto status = response.substr(0, line_end);
    bool connected = status.size() >= 12 &&
            (status.rfind("HTTP/1.0 ", 0) == 0 || status.rfind("HTTP/1.1 ", 0) == 0) &&
            status.compare(9, 3, "200") == 0 && (status.size() == 12 || status[12] == ' ');
    if (response.find("\r\n\r\n") == std::string::npos ||
            !connected) {
        error = "HTTP proxy rejected the IRC connection.";
        return false;
    }
    return true;
}

std::unique_ptr<IrcTransport::Connection> IrcTransport::Open(
        const Command &command,
        std::string &error) {
    auto addresses = this->Resolve(command, error);
    if (addresses.empty()) {
        return nullptr;
    }
    if (this->Cancelled(command.generation)) {
        error = "Connection cancelled.";
        return nullptr;
    }

    // Try each resolved address within one bounded connection deadline.
    auto connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    auto connect_port = command.config.proxy_type.empty() ?
            command.config.port : command.config.proxy_port;
    std::unique_ptr<Connection> connection;
    for (auto &address : addresses) {
        auto candidate = std::make_unique<Connection>();
        candidate->socket = socket(address.family, SOCK_STREAM, 0);
        if (candidate->socket == InvalidSocket || !SetNonblocking(candidate->socket)) {
            continue;
        }

        // Start one native nonblocking connection so cancellation and deadlines remain effective.
        sockaddr_storage native_address = {};
        SocketLength native_length;
        if (address.family == AF_INET) {
            auto *ipv4 = reinterpret_cast<sockaddr_in *>(&native_address);
            ipv4->sin_family = AF_INET;
            ipv4->sin_port = htons(connect_port);
            ipv4->sin_addr.s_addr = htonl(address.ipv4);
            native_length = sizeof(*ipv4);
        } else {
            auto *ipv6 = reinterpret_cast<sockaddr_in6 *>(&native_address);
            ipv6->sin6_family = AF_INET6;
            ipv6->sin6_port = htons(connect_port);
            std::copy(address.ipv6.begin(), address.ipv6.end(), ipv6->sin6_addr.s6_addr);
            native_length = sizeof(*ipv6);
        }
        bool connected = ::connect(
                candidate->socket,
                reinterpret_cast<sockaddr *>(&native_address),
                native_length) == 0;
        if (!connected && !SocketConnectInProgress()) {
            continue;
        }

        auto address_deadline = addresses.size() == 1 ? connect_deadline :
                std::min(connect_deadline, std::chrono::steady_clock::now() + std::chrono::seconds(5));
        while (!connected &&
                std::chrono::steady_clock::now() < address_deadline) {
            if (this->Cancelled(command.generation)) {
                error = "Connection cancelled.";
                return nullptr;
            }
            if (WaitForSocket(candidate->socket, false, 100)) {
                connected = SocketConnected(candidate->socket);
                if (!connected) {
                    break;
                }
            }
        }
        if (connected) {
            connection = std::move(candidate);
            break;
        }
        if (std::chrono::steady_clock::now() >= connect_deadline) {
            break;
        }
    }
    if (connection == nullptr) {
        error = std::chrono::steady_clock::now() >= connect_deadline ?
                "TCP connection timed out." : "TCP connection failed for every resolved address.";
        return nullptr;
    }

    if (!command.config.proxy_type.empty() &&
            !this->OpenProxyTunnel(*connection, command, error)) {
        return nullptr;
    }
    if (!command.config.tls) {
        return connection;
    }

    // Configure TLS trust and the optional client certificate.
    connection->tls = true;
    connection->ssl_context = SSL_CTX_new(TLS_client_method());
    if (connection->ssl_context == nullptr ||
            SSL_CTX_set_min_proto_version(connection->ssl_context, TLS1_2_VERSION) != 1) {
        error = OpenSslError("Could not initialize TLS");
        return nullptr;
    }
    bool system_verification = command.config.verify_tls && command.config.tls_fingerprint.empty();
    if (system_verification && SSL_CTX_set_default_verify_paths(connection->ssl_context) != 1) {
        error = OpenSslError("Could not load TLS certificate authorities");
        return nullptr;
    }
    SSL_CTX_set_verify(
            connection->ssl_context, system_verification ? SSL_VERIFY_PEER : SSL_VERIFY_NONE, nullptr);
    if (!command.config.client_certificate.empty() &&
            (SSL_CTX_use_certificate_chain_file(
                     connection->ssl_context, command.config.client_certificate.c_str()) != 1 ||
                    SSL_CTX_use_PrivateKey_file(
                            connection->ssl_context,
                            command.config.client_key.c_str(),
                            SSL_FILETYPE_PEM) != 1 ||
                    SSL_CTX_check_private_key(connection->ssl_context) != 1)) {
        error = OpenSslError("Could not load the TLS client certificate");
        return nullptr;
    }

    // Complete the nonblocking TLS handshake inside the worker.
    connection->ssl = SSL_new(connection->ssl_context);
    bool sni_ok = connection->ssl != nullptr &&
            (IsIpLiteral(command.config.host) ||
                    SSL_set_tlsext_host_name(connection->ssl, command.config.host.c_str()) == 1);
    if (!sni_ok ||
            SSL_set_fd(connection->ssl, static_cast<int>(connection->socket)) != 1) {
        error = OpenSslError("Could not initialize the TLS connection");
        return nullptr;
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (true) {
        if (this->Cancelled(command.generation)) {
            error = "Connection cancelled.";
            return nullptr;
        }
        int result = SSL_connect(connection->ssl);
        if (result == 1) {
            break;
        }
        int ssl_error = SSL_get_error(connection->ssl, result);
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "TLS handshake timed out.";
            return nullptr;
        }
        if (ssl_error == SSL_ERROR_WANT_READ) {
            WaitForSocket(connection->socket, true, 100);
        } else if (ssl_error == SSL_ERROR_WANT_WRITE) {
            WaitForSocket(connection->socket, false, 100);
        } else {
            error = OpenSslError("TLS handshake failed");
            auto verify_result = SSL_get_verify_result(connection->ssl);
            if (system_verification && verify_result != X509_V_OK) {
                error += ": " + std::string(X509_verify_cert_error_string(verify_result));
            }
            return nullptr;
        }
    }

    // Verify the certificate against a pin or the system trust store.
    X509 *certificate = SSL_get1_peer_certificate(connection->ssl);
    if (certificate != nullptr) {
        connection->certificate_details = CertificateDetails(certificate);
    }
    std::string certificate_error;
    if ((command.config.verify_tls || !command.config.tls_fingerprint.empty()) && certificate == nullptr) {
        certificate_error = "The server did not provide a TLS certificate.";
    } else if (!command.config.tls_fingerprint.empty()) {
        unsigned char digest[EVP_MAX_MD_SIZE];
        unsigned int length;
        bool digest_ok = X509_digest(certificate, EVP_sha256(), digest, &length) == 1;
        std::ostringstream fingerprint;
        fingerprint << std::hex << std::setfill('0');
        for (unsigned int i = 0; digest_ok && i < length; ++i) {
            fingerprint << std::setw(2) << static_cast<int>(digest[i]);
        }
        auto expected = Lowercase(command.config.tls_fingerprint);
        expected.erase(std::remove(expected.begin(), expected.end(), ':'), expected.end());
        if (!digest_ok) {
            certificate_error = "Could not calculate the server certificate fingerprint.";
        } else if (fingerprint.str() != expected) {
            certificate_error = "The server certificate does not match the trusted SHA-256 fingerprint.";
        }
    } else if (command.config.verify_tls) {
        auto verify_result = SSL_get_verify_result(connection->ssl);
        bool ip_literal = IsIpLiteral(command.config.host);
        int matches = ip_literal ? X509_check_ip_asc(certificate, command.config.host.c_str(), 0) :
                                   X509_check_host(
                                           certificate,
                                           command.config.host.c_str(),
                                           command.config.host.size(),
                                           0,
                                           nullptr);
        if (verify_result != X509_V_OK) {
            certificate_error = "TLS certificate verification failed: " +
                    std::string(X509_verify_cert_error_string(verify_result)) + ".";
        } else if (matches != 1) {
            certificate_error = "The TLS certificate is not valid for " + command.config.host + ".";
        }
    }
    X509_free(certificate);
    if (!certificate_error.empty()) {
        error = std::move(certificate_error);
        return nullptr;
    }
    return connection;
}

bool IrcTransport::Write(
        Connection &connection,
        const std::string &line,
        unsigned long generation,
        std::string &error) {
    auto data = line + "\r\n";
    auto finish = [&](bool result) {
        std::fill(data.begin(), data.end(), '\0');
        return result;
    };
    size_t offset = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (offset < data.size()) {
        if (this->Cancelled(generation)) {
            error = "Connection cancelled.";
            return finish(false);
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            error = "Connection write timed out.";
            return finish(false);
        }
        int count;
        if (connection.tls) {
            count = SSL_write(connection.ssl, data.data() + offset, data.size() - offset);
            if (count <= 0) {
                int ssl_error = SSL_get_error(connection.ssl, count);
                if (ssl_error == SSL_ERROR_WANT_READ) {
                    WaitForSocket(connection.socket, true, 100);
                    continue;
                }
                if (ssl_error == SSL_ERROR_WANT_WRITE) {
                    WaitForSocket(connection.socket, false, 100);
                    continue;
                }
                error = OpenSslError("TLS write failed");
                return finish(false);
            }
        } else {
            count = static_cast<int>(::send(
                    connection.socket,
                    data.data() + offset,
                    static_cast<int>(data.size() - offset),
                    0));
            if (count <= 0) {
                if (count < 0 && SocketWouldBlock()) {
                    WaitForSocket(connection.socket, false, 100);
                    continue;
                }
                error = "TCP write failed.";
                return finish(false);
            }
        }
        offset += count;
    }
    return finish(true);
}

bool IrcTransport::Read(
        Connection &connection,
        unsigned long generation,
        std::vector<std::string> &lines,
        std::string &error) {
    if (this->Cancelled(generation)) {
        error = "Connection cancelled.";
        return false;
    }

    // Wait briefly so commands remain responsive without polling continuously.
    if ((!connection.tls || SSL_pending(connection.ssl) == 0) &&
            !WaitForSocket(connection.socket, true, 25)) {
        return true;
    }

    // Drain all currently available bytes from the socket.
    char buffer[4096];
    while (true) {
        if (this->Cancelled(generation)) {
            error = "Connection cancelled.";
            return false;
        }
        int count;
        if (connection.tls) {
            count = SSL_read(connection.ssl, buffer, sizeof(buffer));
            if (count <= 0) {
                int ssl_error = SSL_get_error(connection.ssl, count);
                if (ssl_error == SSL_ERROR_WANT_READ) {
                    break;
                }
                if (ssl_error == SSL_ERROR_WANT_WRITE) {
                    WaitForSocket(connection.socket, false, 100);
                    continue;
                }
                error = ssl_error == SSL_ERROR_ZERO_RETURN ? "Connection closed." :
                                                             OpenSslError("TLS read failed");
                return false;
            }
        } else {
            count = static_cast<int>(::recv(
                    connection.socket, buffer, sizeof(buffer), 0));
            if (count <= 0) {
                if (count < 0 && SocketWouldBlock()) {
                    break;
                }
                error = "Connection closed.";
                return false;
            }
        }
        connection.received.append(buffer, count);

        // Extract incrementally so complete traffic cannot inflate the fragment buffer.
        auto complete = ExtractIrcLines(connection.received);
        for (auto &line : complete) {
            if (line.size() > 65536) {
                error = "IRC line exceeds the 64 KiB safety limit.";
                return false;
            }
            lines.push_back(std::move(line));
        }
        if (connection.received.size() > 65536) {
            error = "IRC line exceeds the 64 KiB safety limit.";
            return false;
        }
        if (lines.size() >= 1000) {
            break;
        }

        // TLS records may be short, so only stop when SSL_read reports WANT_READ.
        if (!connection.tls && count < static_cast<int>(sizeof(buffer))) {
            break;
        }
    }
    return true;
}

void IrcTransport::Run() {
    std::unique_ptr<Connection> connection;
    unsigned long generation = 0;
    double chat_tokens = 5.0;
    auto token_update = std::chrono::steady_clock::now();

    while (true) {
        // Select one command so large outgoing bursts cannot starve socket reads.
        std::optional<Command> command;
        {
            std::unique_lock<std::mutex> lock(this->mutex_);
            if (connection == nullptr) {
                this->condition_.wait(lock, [&]() {
                    return !this->commands_.empty();
                });
            } else {
                this->condition_.wait_for(lock, std::chrono::milliseconds(10), [&]() {
                    return !this->commands_.empty();
                });
            }

            // Refill one chat token every 750 ms, up to a five-message burst.
            auto now = std::chrono::steady_clock::now();
            auto elapsed = std::chrono::duration<double>(now - token_update).count();
            chat_tokens = std::min(5.0, chat_tokens + elapsed / 0.75);
            token_update = now;

            // Let PING/CAP/SASL control traffic pass a throttled chat command.
            auto selected = this->commands_.end();
            if (!this->commands_.empty() &&
                    (connection == nullptr || !this->commands_.front().chat || chat_tokens >= 1.0)) {
                selected = this->commands_.begin();
            } else {
                selected = std::find_if(this->commands_.begin(), this->commands_.end(),
                        [](const Command &queued) {
                            return queued.priority;
                        });
            }
            if (selected != this->commands_.end()) {
                if (selected->chat && connection != nullptr) {
                    chat_tokens -= 1.0;
                }
                this->queued_bytes_ -= selected->line.size();
                command.emplace(std::move(*selected));
                this->commands_.erase(selected);
            }
        }

        // Apply the selected command while the worker exclusively owns the connection.
        if (command.has_value() && command->type == CommandType::Shutdown) {
            if (command->notify && !this->stop_requested_.load()) {
                IrcTransportEvent event;
                event.generation = command->generation;
                event.type = IrcTransportEventType::Stopped;
                this->Post(std::move(event));
            }
            return;
        }
        if (command.has_value() && command->type == CommandType::Disconnect) {
            generation = command->generation;
            connection.reset();
        } else if (command.has_value() && command->type == CommandType::Connect) {
            generation = command->generation;
            connection.reset();
            std::string error;
            connection = this->Open(*command, error);
            if (this->Cancelled(generation)) {
                connection.reset();
            } else {
                IrcTransportEvent event;
                event.generation = generation;
                if (connection == nullptr) {
                    event.type = IrcTransportEventType::Failed;
                    event.message = std::move(error);
                } else {
                    event.type = IrcTransportEventType::Connected;
                    event.certificate_details = connection->certificate_details;
                }
                this->Post(std::move(event));
            }
        } else if (command.has_value() && command->type == CommandType::Send &&
                connection != nullptr && command->generation == generation) {
            std::string error;
            if (!this->Write(*connection, command->line, generation, error)) {
                connection.reset();
                if (!this->Cancelled(generation)) {
                    IrcTransportEvent event;
                    event.generation = generation;
                    event.type = IrcTransportEventType::Closed;
                    event.message = std::move(error);
                    this->Post(std::move(event));
                }
            }
        }
        if (command.has_value() && command->type == CommandType::Send) {
            std::fill(command->line.begin(), command->line.end(), '\0');
        }

        // Coalesce complete IRC lines into one bounded pending UI event.
        if (connection != nullptr) {
            std::vector<std::string> lines;
            std::string error;
            if (!this->Read(*connection, generation, lines, error)) {
                connection.reset();
                if (!this->Cancelled(generation)) {
                    IrcTransportEvent event;
                    event.generation = generation;
                    event.type = IrcTransportEventType::Closed;
                    event.message = std::move(error);
                    this->Post(std::move(event));
                }
            } else if (!lines.empty() && !this->QueueLines(std::move(lines), generation)) {
                connection.reset();
                IrcTransportEvent event;
                event.generation = generation;
                event.type = IrcTransportEventType::Closed;
                event.message = "Incoming event queue exceeded its safety limit.";
                this->Post(std::move(event));
            }
        }
    }
}
