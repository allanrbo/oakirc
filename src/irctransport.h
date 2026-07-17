#ifndef IRCTRANSPORT_H
#define IRCTRANSPORT_H

#include <wx/event.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct IrcTransportConfig {
    std::string host;
    long port = 0;
    bool tls = false;
    bool verify_tls = true;
    std::string tls_fingerprint;
    std::string client_certificate;
    std::string client_key;
};

class wxSockAddress;

enum class IrcTransportEventType {
    Connected,
    Lines,
    Failed,
    Closed,
    Stopped
};

struct IrcTransportEvent {
    void *owner = nullptr;
    unsigned long generation = 0;
    IrcTransportEventType type = IrcTransportEventType::Failed;
    std::vector<std::string> lines;
    std::string message;
    std::string certificate_details;
};

class IrcTransport {
public:
    IrcTransport(wxEvtHandler *event_target, int event_id, void *owner);
    ~IrcTransport();

    void Connect(IrcTransportConfig config, unsigned long generation);
    void Send(std::string line, unsigned long generation);
    void Disconnect(unsigned long generation);
    void ShutdownAfterPendingWrites();
    void Shutdown();

private:
    enum class CommandType {
        Connect,
        Send,
        Disconnect,
        Shutdown
    };

    struct Command {
        CommandType type = CommandType::Shutdown;
        unsigned long generation = 0;
        IrcTransportConfig config;
        std::string line;
        bool notify = false;
    };

    struct Connection;
    struct ResolverRequest;

    wxEvtHandler *event_target_;
    int event_id_;
    void *owner_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<Command> commands_;
    bool stopping_ = false;
    std::atomic<bool> stop_requested_ = false;
    std::atomic<unsigned long> requested_generation_ = 0;
    std::shared_ptr<ResolverRequest> resolver_;
    std::thread thread_;

    bool Cancelled(unsigned long generation) const;
    void Queue(Command command);
    void Post(IrcTransportEvent event);
    std::unique_ptr<wxSockAddress> Resolve(const Command &command, std::string &error);
    std::unique_ptr<Connection> Open(const Command &command, std::string &error);
    bool Write(
            Connection &connection,
            const std::string &line,
            unsigned long generation,
            std::string &error);
    bool Read(
            Connection &connection,
            unsigned long generation,
            std::vector<std::string> &lines,
            std::string &error);
    void Run();
};

#endif  // IRCTRANSPORT_H
