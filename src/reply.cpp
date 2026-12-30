#include "reply.hpp"

#include <cerrno>

#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>

namespace ufuse::impl {

Errno ErrnoForException(std::string_view operation, bool interrupted, std::string_view what) noexcept {
    if (interrupted) {
        return {EINTR};
    }
    if (userver::engine::current_task::CancellationReason() == userver::engine::TaskCancellationReason::kDeadline) {
        return {ETIMEDOUT};
    }
    LOG_ERROR() << "fuse " << operation << " handler failed: " << what;
    return {EIO};
}

Errno CheckedErrno(std::string_view operation, Errno error) noexcept {
    // libfuse's limit. 0 would reach the kernel as success.
    if (error.value > 0 && error.value < 1000) {
        return error;
    }
    LOG_ERROR() << "fuse " << operation << " handler returned an invalid errno: " << error.value;
    return {EIO};
}

}  // namespace ufuse::impl
