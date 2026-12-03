#ifndef LOCALHISTORYWORKER_H
#define LOCALHISTORYWORKER_H

#include <wx/event.h>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "localhistory.h"

enum class LocalHistoryEventType {
    Loaded,
    WriteFailed,
    Erased,
    EraseFailed
};

struct LocalHistoryEvent {
    LocalHistoryEventType type = LocalHistoryEventType::Loaded;
    unsigned long server_id = 0;
    std::string target;
    std::vector<BufferMessage> messages;
};

class LocalHistoryWorker {
public:
    LocalHistoryWorker(
            LocalHistoryStore *store,
            wxEvtHandler *event_target,
            int event_id);
    ~LocalHistoryWorker();

    void Load(unsigned long server_id, const ServerConfig &server, std::string target);
    void Append(unsigned long server_id, const ServerConfig &server, BufferMessage message);
    void EraseAll();
    void Shutdown();

private:
    enum class TaskType {
        Load,
        Append,
        EraseAll,
        Stop
    };

    struct Task {
        TaskType type = TaskType::Stop;
        unsigned long server_id = 0;
        ServerConfig server;
        std::string target;
        BufferMessage message;
    };

    LocalHistoryStore *store_;
    wxEvtHandler *event_target_;
    int event_id_;
    std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<Task> tasks_;
    size_t queued_appends_ = 0;
    bool stopping_ = false;
    std::thread thread_;

    bool Queue(Task &task);
    void Post(LocalHistoryEvent event);
    void Run();
};

#endif  // LOCALHISTORYWORKER_H
