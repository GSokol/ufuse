#include "reply.hpp"

#include <atomic>
#include <cerrno>
#include <stdexcept>

#include <userver/engine/async.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/utest/utest.hpp>

namespace {

namespace engine = userver::engine;
using ufuse::Errno;
using ufuse::Result;

int Code(const std::atomic<bool>& interrupted, Result<int> (*handler)()) {
    const auto result = ufuse::impl::Invoke("test", interrupted, handler);
    return result ? 0 : result.error().value;
}

Result<int> Throw() { throw std::runtime_error("backend failed"); }

}  // namespace

UTEST(Invoke, PassesValuesAndErrnoThrough) {
    const std::atomic<bool> interrupted{false};
    const auto value = ufuse::impl::Invoke("test", interrupted, [] { return Result<int>{42}; });
    ASSERT_TRUE(value);
    EXPECT_EQ(*value, 42);
    EXPECT_EQ(Code(interrupted, [] { return Result<int>{std::unexpected(Errno{ENOENT})}; }), ENOENT);
}

UTEST(Invoke, ReplacesErrnoTheKernelWouldNotAccept) {
    const std::atomic<bool> interrupted{false};
    // 0 would be sent as success without the data the kernel expects.
    EXPECT_EQ(Code(interrupted, [] { return Result<int>{std::unexpected(Errno{0})}; }), EIO);
    EXPECT_EQ(Code(interrupted, [] { return Result<int>{std::unexpected(Errno{-ENOENT})}; }), EIO);
    EXPECT_EQ(Code(interrupted, [] { return Result<int>{std::unexpected(Errno{5000})}; }), EIO);
}

UTEST(Invoke, ExceptionIsAnIoError) {
    const std::atomic<bool> interrupted{false};
    EXPECT_EQ(Code(interrupted, &Throw), EIO);
    EXPECT_EQ(Code(interrupted, []() -> Result<int> { throw 1; }), EIO);
}

UTEST(Invoke, ExceptionAfterInterruptIsEintr) {
    const std::atomic<bool> interrupted{true};
    EXPECT_EQ(Code(interrupted, &Throw), EINTR);
}

UTEST(Invoke, ExceptionAfterDeadlineIsEtimedout) {
    const std::atomic<bool> interrupted{false};
    engine::current_task::SetDeadline(engine::Deadline::FromDuration(std::chrono::milliseconds{10}));
    engine::InterruptibleSleepFor(std::chrono::seconds{5});
    EXPECT_EQ(Code(interrupted, &Throw), ETIMEDOUT);
}

UTEST(Invoke, ExceptionAfterShutdownCancellationIsAnIoError) {
    const std::atomic<bool> interrupted{false};
    engine::current_task::RequestCancel();
    EXPECT_EQ(Code(interrupted, &Throw), EIO);
}
