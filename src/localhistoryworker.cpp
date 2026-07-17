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

void LocalHistoryWorker::Queue(Task task) {
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->stopping_) {
            return;
        }
        this->tasks_.push_back(std::move(task));
    }
    this->condition_.notify_one();
}

void LocalHistoryWorker::Load(
        unsigned long server_id,
        ServerConfig server,
        std::string target) {
    Task task;
    task.type = TaskType::Load;
    task.server_id = server_id;
    task.server = std::move(server);
    task.target = std::move(target);
    this->Queue(std::move(task));
}

void LocalHistoryWorker::Append(
        unsigned long server_id,
        ServerConfig server,
        BufferMessage message) {
    Task task;
    task.type = TaskType::Append;
    task.server_id = server_id;
    task.server = std::move(server);
    task.message = std::move(message);
    this->Queue(std::move(task));
}

void LocalHistoryWorker::EraseAll() {
    Task task;
    task.type = TaskType::EraseAll;
    this->Queue(std::move(task));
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
