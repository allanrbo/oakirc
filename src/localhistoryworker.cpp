#include "localhistoryworker.h"

#include <algorithm>

LocalHistoryWorker::LocalHistoryWorker(
        LocalHistoryStore *store,
        wxEvtHandler *event_target,
        int event_id) :
        store_(store),
        event_target_(event_target),
        event_id_(event_id),
        thread_(&LocalHistoryWorker::Run, this) {}

LocalHistoryWorker::~LocalHistoryWorker() {
    this->Shutdown();
}

bool LocalHistoryWorker::Queue(Task &task) {
    bool dropped_append = false;
    unsigned long dropped_server_id = 0;
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->stopping_) {
            return false;
        }

        // Retain recent writes while bounding remote-message backlog and total queued work.
        if (this->queued_appends_ >= 1000 || this->tasks_.size() >= 30000) {
            auto oldest_append = std::find_if(
                    this->tasks_.begin(), this->tasks_.end(), [](const auto &queued) {
                        return queued.type == TaskType::Append;
                    });
            if (oldest_append == this->tasks_.end()) {
                return false;
            }
            dropped_append = true;
            dropped_server_id = oldest_append->server_id;
            this->tasks_.erase(oldest_append);
            --this->queued_appends_;
        }
        if (task.type == TaskType::Append) {
            ++this->queued_appends_;
        }
        this->tasks_.push_back(std::move(task));
    }
    this->condition_.notify_one();
    if (dropped_append) {
        LocalHistoryEvent event;
        event.type = LocalHistoryEventType::WriteFailed;
        event.server_id = dropped_server_id;
        this->Post(std::move(event));
    }
    return true;
}

void LocalHistoryWorker::Load(
        unsigned long server_id,
        const ServerConfig &server,
        std::string target) {
    Task task;
    task.type = TaskType::Load;
    task.server_id = server_id;
    task.server.host = server.host;
    task.server.port = server.port;
    task.server.nickname = server.nickname;
    task.server.account = server.account;
    task.target = std::move(target);
    if (!this->Queue(task)) {
        LocalHistoryEvent event;
        event.type = LocalHistoryEventType::Loaded;
        event.server_id = server_id;
        event.target = std::move(task.target);
        this->Post(std::move(event));
    }
}

void LocalHistoryWorker::Append(
        unsigned long server_id,
        const ServerConfig &server,
        BufferMessage message) {
    Task task;
    task.type = TaskType::Append;
    task.server_id = server_id;
    task.server.host = server.host;
    task.server.port = server.port;
    task.server.nickname = server.nickname;
    task.server.account = server.account;
    task.message = std::move(message);
    if (!this->Queue(task)) {
        LocalHistoryEvent event;
        event.type = LocalHistoryEventType::WriteFailed;
        event.server_id = server_id;
        event.target = std::move(task.message.target);
        this->Post(std::move(event));
    }
}

void LocalHistoryWorker::EraseAll() {
    Task task;
    task.type = TaskType::EraseAll;
    if (!this->Queue(task)) {
        LocalHistoryEvent event;
        event.type = LocalHistoryEventType::EraseFailed;
        this->Post(std::move(event));
    }
}

void LocalHistoryWorker::Shutdown() {
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->stopping_) {
            return;
        }
        this->stopping_ = true;
        this->tasks_.erase(
                std::remove_if(this->tasks_.begin(), this->tasks_.end(), [](const auto &task) {
                    return task.type == TaskType::Load;
                }),
                this->tasks_.end());
        Task stop;
        stop.type = TaskType::Stop;
        this->tasks_.push_back(std::move(stop));
    }
    this->condition_.notify_one();
    if (this->thread_.joinable()) {
        this->thread_.join();
    }
}

void LocalHistoryWorker::Post(LocalHistoryEvent event) {
    wxThreadEvent thread_event(wxEVT_THREAD, this->event_id_);
    thread_event.SetPayload(std::move(event));
    wxQueueEvent(this->event_target_, thread_event.Clone());
}

void LocalHistoryWorker::Run() {
    while (true) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(this->mutex_);
            this->condition_.wait(lock, [this]() {
                return !this->tasks_.empty();
            });
            task = std::move(this->tasks_.front());
            this->tasks_.pop_front();
            if (task.type == TaskType::Append) {
                --this->queued_appends_;
            }
        }

        if (task.type == TaskType::Stop) {
            return;
        }
        if (task.type == TaskType::Load) {
            LocalHistoryEvent event;
            event.type = LocalHistoryEventType::Loaded;
            event.server_id = task.server_id;
            event.target = std::move(task.target);
            event.messages = this->store_->Load(task.server, event.target);
            this->Post(std::move(event));
        } else if (task.type == TaskType::Append &&
                !this->store_->Append(task.server, task.message)) {
            LocalHistoryEvent event;
            event.type = LocalHistoryEventType::WriteFailed;
            event.server_id = task.server_id;
            event.target = std::move(task.message.target);
            this->Post(std::move(event));
        } else if (task.type == TaskType::EraseAll) {
            LocalHistoryEvent event;
            event.type = this->store_->EraseAll() ?
                    LocalHistoryEventType::Erased : LocalHistoryEventType::EraseFailed;
            this->Post(std::move(event));
        }
    }
}
