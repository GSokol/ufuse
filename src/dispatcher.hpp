#pragma once

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>

#include <userver/concurrent/background_task_storage.hpp>
#include <userver/engine/single_consumer_event.hpp>

#include "channel.hpp"

namespace ufuse::impl {

struct DispatcherConfig {
    std::size_t max_in_flight;
    std::size_t max_pending;
    /// Deadline of one request from the start of its handler, none if zero.
    std::chrono::milliseconds request_timeout;
};

/// Admits requests and runs each in its own task.
class Dispatcher {
public:
    using Handler = std::function<void(const RequestBuffer&)>;
    using Rejecter = std::function<void(const RequestBuffer&, int error)>;

    /// @param process handles a request and replies to it
    /// @param reject replies with an error to a request that will not be processed
    Dispatcher(DispatcherConfig config, Handler process, Rejecter reject);
    ~Dispatcher();

    Dispatcher(const Dispatcher&) = delete;
    Dispatcher& operator=(const Dispatcher&) = delete;

    /// INIT, INTERRUPT and FORGETs are processed at once, on the caller. Others start a task or are queued.
    void Submit(RequestBuffer request);

    /// Suspends while the queue is full. Returns early if the current task is cancelled.
    void WaitForRoom();

    /// Rejects queued and future requests, cancels the running ones and waits for them.
    void Stop();

    std::size_t Running() const;
    std::size_t Pending() const;

private:
    /// True if the interrupted request was still queued, and is now answered.
    bool AnswerQueued(const RequestBuffer& interrupt);
    void StartLocked(RequestBuffer request);
    void Run(RequestBuffer request);
    void Finish();

    const DispatcherConfig config_;
    const Handler process_;
    const Rejecter reject_;

    // Never held across a suspension.
    mutable std::mutex mutex_;
    std::size_t running_ = 0;
    std::deque<RequestBuffer> pending_;
    bool stopped_ = false;

    userver::engine::SingleConsumerEvent room_;
    userver::concurrent::BackgroundTaskStorageCore tasks_;
};

}  // namespace ufuse::impl
