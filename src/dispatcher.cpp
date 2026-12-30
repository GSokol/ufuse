#include "dispatcher.hpp"

#include <linux/fuse.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

#include <userver/engine/async.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>

namespace ufuse::impl {

namespace {

namespace engine = userver::engine;

/// Requests that release resources, or cancel other requests, must not wait behind the ones they would unblock.
bool BypassesLimits(std::uint32_t opcode) {
    return opcode == FUSE_INIT || opcode == FUSE_INTERRUPT || opcode == FUSE_FORGET || opcode == FUSE_BATCH_FORGET;
}

void CallLogging(const Dispatcher::Handler& handler, const RequestBuffer& request) noexcept {
    try {
        handler(request);
    } catch (const std::exception& error) {
        LOG_ERROR() << "fuse request " << request.Unique() << " failed: " << error.what();
    }
}

}  // namespace

Dispatcher::Dispatcher(DispatcherConfig config, Handler process, Rejecter reject)
    : config_(config), process_(std::move(process)), reject_(std::move(reject)) {}

Dispatcher::~Dispatcher() { Stop(); }

void Dispatcher::Submit(RequestBuffer request) {
    if (request.Opcode() == FUSE_INTERRUPT && AnswerQueued(request)) {
        return;
    }
    if (BypassesLimits(request.Opcode())) {
        CallLogging(process_, request);
        return;
    }
    {
        const std::lock_guard lock{mutex_};
        if (!stopped_) {
            if (running_ < config_.max_in_flight) {
                StartLocked(std::move(request));
            } else {
                pending_.push_back(std::move(request));
            }
            return;
        }
    }
    reject_(request, EIO);
}

void Dispatcher::WaitForRoom() {
    while (true) {
        {
            const std::lock_guard lock{mutex_};
            if (stopped_ || pending_.size() < config_.max_pending) {
                return;
            }
        }
        if (!room_.WaitForEvent()) {
            return;  // cancelled
        }
    }
}

void Dispatcher::Stop() {
    std::deque<RequestBuffer> queued;
    {
        const std::lock_guard lock{mutex_};
        stopped_ = true;
        queued.swap(pending_);
    }
    for (const auto& request : queued) {
        reject_(request, EIO);
    }
    const engine::TaskCancellationBlocker no_cancel;
    tasks_.CancelAndWait();
    room_.Send();
}

std::size_t Dispatcher::Running() const {
    const std::lock_guard lock{mutex_};
    return running_;
}

std::size_t Dispatcher::Pending() const {
    const std::lock_guard lock{mutex_};
    return pending_.size();
}

// libfuse does not know a request it has not been given, so it would hold the interrupt until that request got a
// slot, and the caller would stay blocked as long.
bool Dispatcher::AnswerQueued(const RequestBuffer& interrupt) {
    fuse_interrupt_in target{};
    if (interrupt.Size() < sizeof(fuse_in_header) + sizeof(target)) {
        return false;
    }
    std::memcpy(&target, static_cast<const char*>(interrupt.Data()) + sizeof(fuse_in_header), sizeof(target));

    RequestBuffer request;
    {
        const std::lock_guard lock{mutex_};
        const auto found = std::ranges::find(pending_, target.unique, &RequestBuffer::Unique);
        if (found == pending_.end()) {
            return false;
        }
        request = std::move(*found);
        pending_.erase(found);
    }
    reject_(request, EINTR);
    return true;
}

// Under the mutex so that Stop cannot dispose of the task storage in between. Starting a task does not suspend.
void Dispatcher::StartLocked(RequestBuffer request) {
    ++running_;
    // Critical: a request dropped by overload protection would never be answered.
    tasks_.Detach(engine::CriticalAsyncNoTracing([this, request = std::move(request)]() mutable {
        Run(std::move(request));
    }));
}

void Dispatcher::Run(RequestBuffer request) {
    if (config_.request_timeout.count() > 0) {
        engine::current_task::SetDeadline(engine::Deadline::FromDuration(config_.request_timeout));
    }
    CallLogging(process_, request);
    request = {};  // freed before the next request is admitted
    Finish();
}

// The next queued request gets a new task, because cancellation belongs to the task.
void Dispatcher::Finish() {
    {
        const std::lock_guard lock{mutex_};
        --running_;
        if (stopped_ || pending_.empty()) {
            return;
        }
        auto next = std::move(pending_.front());
        pending_.pop_front();
        StartLocked(std::move(next));
    }
    room_.Send();
}

}  // namespace ufuse::impl
