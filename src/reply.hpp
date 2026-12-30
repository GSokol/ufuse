#pragma once

#include <atomic>
#include <exception>
#include <string_view>
#include <utility>

#include <ufuse/result.hpp>

namespace ufuse::impl {

/// The errno for a handler that threw. Logs unless the exception follows from an interrupt or a deadline.
Errno ErrnoForException(std::string_view operation, bool interrupted, std::string_view what) noexcept;

/// `error` if it is an errno the kernel accepts, EIO otherwise.
Errno CheckedErrno(std::string_view operation, Errno error) noexcept;

/// Runs a handler and turns whatever it does into a result, so that no exception reaches libfuse.
template <typename Handler>
auto Invoke(std::string_view operation, const std::atomic<bool>& interrupted, Handler&& handler) noexcept {
    using Outcome = decltype(handler());
    try {
        Outcome outcome = std::forward<Handler>(handler)();
        if (!outcome) {
            return Outcome{std::unexpected(CheckedErrno(operation, outcome.error()))};
        }
        return outcome;
    } catch (const std::exception& error) {
        return Outcome{std::unexpected(ErrnoForException(operation, interrupted.load(), error.what()))};
    } catch (...) {
        return Outcome{std::unexpected(ErrnoForException(operation, interrupted.load(), "unknown exception"))};
    }
}

}  // namespace ufuse::impl
