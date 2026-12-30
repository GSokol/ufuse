#include "dispatcher.hpp"

#include <linux/fuse.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <userver/engine/async.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/utest/utest.hpp>

namespace {

namespace engine = userver::engine;
using namespace std::chrono_literals;
using ufuse::impl::Dispatcher;
using ufuse::impl::DispatcherConfig;
using ufuse::impl::RequestBuffer;

RequestBuffer Request(std::uint64_t unique, std::uint32_t opcode = FUSE_LOOKUP) {
    fuse_in_header header{};
    header.len = sizeof(header);
    header.opcode = opcode;
    header.unique = unique;
    void* data = std::malloc(sizeof(header));
    std::memcpy(data, &header, sizeof(header));
    return RequestBuffer{data, sizeof(header)};
}

DispatcherConfig Config(std::size_t max_in_flight, std::size_t max_pending, std::chrono::milliseconds timeout = 0ms) {
    return {max_in_flight, max_pending, timeout};
}

RequestBuffer Interrupt(std::uint64_t target) {
    fuse_in_header header{};
    header.len = sizeof(header) + sizeof(fuse_interrupt_in);
    header.opcode = FUSE_INTERRUPT;
    header.unique = 1000 + target;
    const fuse_interrupt_in body{target};
    auto* data = static_cast<char*>(std::malloc(header.len));
    std::memcpy(data, &header, sizeof(header));
    std::memcpy(data + sizeof(header), &body, sizeof(body));
    return RequestBuffer{data, header.len};
}

/// Handlers wait until the gate opens or their task is cancelled.
struct Recorder {
    std::mutex mutex;
    std::vector<std::uint64_t> started;
    std::vector<std::uint64_t> rejected;
    std::atomic<bool> open{false};
    std::atomic<int> finished{0};
    std::atomic<int> cancelled{0};

    Dispatcher::Handler Process() {
        return [this](const RequestBuffer& request) {
            {
                const std::lock_guard lock{mutex};
                started.push_back(request.Unique());
            }
            while (!open && !engine::current_task::ShouldCancel()) {
                engine::InterruptibleSleepFor(1ms);
            }
            if (engine::current_task::ShouldCancel()) {
                ++cancelled;
            }
            ++finished;
        };
    }

    Dispatcher::Rejecter Reject() {
        return [this](const RequestBuffer& request, int) {
            const std::lock_guard lock{mutex};
            rejected.push_back(request.Unique());
        };
    }

    std::size_t Started() {
        const std::lock_guard lock{mutex};
        return started.size();
    }
};

template <typename Predicate>
bool Eventually(Predicate predicate) {
    const auto deadline = engine::Deadline::FromDuration(5s);
    while (!predicate()) {
        if (deadline.IsReached()) {
            return false;
        }
        engine::SleepFor(1ms);
    }
    return true;
}

}  // namespace

TEST(RequestBuffer, ReadsTheHeaderAndMoves) {
    auto first = Request(9, FUSE_READ);
    EXPECT_EQ(first.Opcode(), FUSE_READ);
    EXPECT_EQ(first.Unique(), 9);
    const RequestBuffer second{std::move(first)};
    EXPECT_EQ(second.Unique(), 9);
    EXPECT_EQ(first.Data(), nullptr);  // NOLINT(bugprone-use-after-move)
    EXPECT_EQ(RequestBuffer{}.Opcode(), 0);
}

UTEST(Dispatcher, RunsUpToTheLimitAndQueuesTheRestInOrder) {
    Recorder recorder;
    Dispatcher dispatcher{Config(2, 10), recorder.Process(), recorder.Reject()};
    for (std::uint64_t i = 1; i <= 5; ++i) {
        dispatcher.Submit(Request(i));
    }
    ASSERT_TRUE(Eventually([&] { return recorder.Started() == 2; }));
    engine::SleepFor(20ms);
    EXPECT_EQ(recorder.Started(), 2);
    EXPECT_EQ(dispatcher.Running(), 2);
    EXPECT_EQ(dispatcher.Pending(), 3);

    recorder.open = true;
    ASSERT_TRUE(Eventually([&] { return recorder.finished == 5; }));
    EXPECT_EQ(recorder.started, (std::vector<std::uint64_t>{1, 2, 3, 4, 5}));
    ASSERT_TRUE(Eventually([&] { return dispatcher.Running() == 0; }));
}

UTEST(Dispatcher, ProcessesControlRequestsAtOnceDespiteTheLimits) {
    std::vector<std::uint32_t> inline_opcodes;
    std::atomic<bool> open{false};
    Dispatcher dispatcher{
        Config(1, 1),
        [&](const RequestBuffer& request) {
            if (request.Opcode() == FUSE_LOOKUP) {
                while (!open && !engine::current_task::ShouldCancel()) {
                    engine::InterruptibleSleepFor(1ms);
                }
            } else {
                inline_opcodes.push_back(request.Opcode());
            }
        },
        [](const RequestBuffer&, int) {}
    };
    dispatcher.Submit(Request(1));
    dispatcher.Submit(Request(2));
    const std::vector<std::uint32_t> control{FUSE_INIT, FUSE_INTERRUPT, FUSE_FORGET, FUSE_BATCH_FORGET};
    for (const auto opcode : control) {
        dispatcher.Submit(Request(3, opcode));
    }
    // Without yielding: they ran on this task.
    EXPECT_EQ(inline_opcodes, control);
    EXPECT_EQ(dispatcher.Pending(), 1);
    open = true;
}

UTEST(Dispatcher, WaitForRoomSuspendsWhileTheQueueIsFull) {
    Recorder recorder;
    Dispatcher dispatcher{Config(1, 2), recorder.Process(), recorder.Reject()};
    dispatcher.Submit(Request(1));
    dispatcher.Submit(Request(2));
    dispatcher.WaitForRoom();  // one queued of two: room
    dispatcher.Submit(Request(3));

    auto reader = engine::AsyncNoTracing([&] { dispatcher.WaitForRoom(); });
    engine::SleepFor(20ms);
    EXPECT_FALSE(reader.IsFinished());

    recorder.open = true;
    ASSERT_TRUE(Eventually([&] { return reader.IsFinished(); }));
    EXPECT_LT(dispatcher.Pending(), 2);
}

UTEST(Dispatcher, WaitForRoomReturnsWhenCancelled) {
    Recorder recorder;
    Dispatcher dispatcher{Config(1, 1), recorder.Process(), recorder.Reject()};
    dispatcher.Submit(Request(1));
    dispatcher.Submit(Request(2));
    auto reader = engine::AsyncNoTracing([&] { dispatcher.WaitForRoom(); });
    engine::SleepFor(10ms);
    reader.SyncCancel();
    EXPECT_TRUE(reader.IsFinished());
}

UTEST(Dispatcher, StopRejectsQueuedRequestsAndWaitsForRunningOnes) {
    Recorder recorder;
    Dispatcher dispatcher{Config(2, 10), recorder.Process(), recorder.Reject()};
    for (std::uint64_t i = 1; i <= 5; ++i) {
        dispatcher.Submit(Request(i));
    }
    ASSERT_TRUE(Eventually([&] { return recorder.Started() == 2; }));

    dispatcher.Stop();
    EXPECT_EQ(recorder.finished, 2);
    EXPECT_EQ(recorder.cancelled, 2);
    EXPECT_EQ(recorder.Started(), 2);
    EXPECT_EQ(recorder.rejected, (std::vector<std::uint64_t>{3, 4, 5}));
    EXPECT_EQ(dispatcher.Running(), 0);
    EXPECT_EQ(dispatcher.Pending(), 0);

    dispatcher.Submit(Request(6));
    EXPECT_EQ(recorder.rejected.back(), 6);
    dispatcher.Stop();  // again is harmless
}

UTEST(Dispatcher, StopRunsAdmittedRequestsThatHaveNotStarted) {
    Recorder recorder;
    Dispatcher dispatcher{Config(8, 10), recorder.Process(), recorder.Reject()};
    for (std::uint64_t i = 1; i <= 3; ++i) {
        dispatcher.Submit(Request(i));
    }
    // No yield yet: every request still needs its reply.
    dispatcher.Stop();
    EXPECT_EQ(recorder.finished + static_cast<int>(recorder.rejected.size()), 3);
}

UTEST(Dispatcher, GivesEachRequestItsOwnDeadline) {
    std::vector<engine::TaskCancellationReason> reasons;
    Dispatcher dispatcher{
        Config(1, 10, 20ms),
        [&](const RequestBuffer& request) {
            if (request.Unique() == 1) {
                engine::InterruptibleSleepFor(5s);
            }
            reasons.push_back(engine::current_task::CancellationReason());
        },
        [](const RequestBuffer&, int) {}
    };
    dispatcher.Submit(Request(1));
    dispatcher.Submit(Request(2));  // starts when 1 has been cancelled, and must not inherit that
    ASSERT_TRUE(Eventually([&] { return reasons.size() == 2; }));
    EXPECT_EQ(reasons[0], engine::TaskCancellationReason::kDeadline);
    EXPECT_EQ(reasons[1], engine::TaskCancellationReason::kNone);
}

UTEST(Dispatcher, FreesTheSlotWhenProcessingThrows) {
    std::atomic<int> calls{0};
    Dispatcher dispatcher{
        Config(1, 10),
        [&](const RequestBuffer&) {
            ++calls;
            throw std::runtime_error("boom");
        },
        [](const RequestBuffer&, int) {}
    };
    dispatcher.Submit(Request(1));
    dispatcher.Submit(Request(2));
    ASSERT_TRUE(Eventually([&] { return calls == 2 && dispatcher.Running() == 0; }));
}

UTEST_MT(Dispatcher, HandlesEveryRequestUnderConcurrency, 4) {
    std::atomic<int> running{0};
    std::atomic<int> max_running{0};
    std::atomic<int> done{0};
    Dispatcher dispatcher{
        Config(8, 4),
        [&](const RequestBuffer& request) {
            const int now = ++running;
            int seen = max_running.load();
            while (now > seen && !max_running.compare_exchange_weak(seen, now)) {
            }
            if (request.Unique() % 3 == 0) {
                engine::SleepFor(1ms);
            }
            --running;
            ++done;
        },
        [](const RequestBuffer&, int) {}
    };
    for (std::uint64_t i = 0; i < 2000; ++i) {
        dispatcher.Submit(Request(i));
        dispatcher.WaitForRoom();
        ASSERT_LE(dispatcher.Pending(), 4);
    }
    ASSERT_TRUE(Eventually([&] { return done == 2000; }));
    EXPECT_LE(max_running.load(), 8);
    EXPECT_GT(max_running.load(), 1);
}

UTEST(Dispatcher, InterruptOfAQueuedRequestAnswersItAtOnce) {
    std::vector<std::uint64_t> processed;
    std::vector<std::pair<std::uint64_t, int>> rejected;
    std::atomic<bool> open{false};
    Dispatcher dispatcher{
        Config(1, 10),
        [&](const RequestBuffer& request) {
            processed.push_back(request.Unique());
            while (request.Opcode() == FUSE_LOOKUP && !open && !engine::current_task::ShouldCancel()) {
                engine::InterruptibleSleepFor(1ms);
            }
        },
        [&](const RequestBuffer& request, int error) { rejected.emplace_back(request.Unique(), error); }
    };
    dispatcher.Submit(Request(1));
    dispatcher.Submit(Request(2));
    dispatcher.Submit(Request(3));
    ASSERT_TRUE(Eventually([&] { return processed.size() == 1; }));

    dispatcher.Submit(Interrupt(2));
    EXPECT_EQ(rejected, (std::vector<std::pair<std::uint64_t, int>>{{2, EINTR}}));
    EXPECT_EQ(dispatcher.Pending(), 1);
    // Not passed on: nothing would ever consume it.
    EXPECT_EQ(processed, (std::vector<std::uint64_t>{1}));

    // A running request is interrupted by its handler's libfuse callback.
    dispatcher.Submit(Interrupt(1));
    EXPECT_EQ(processed, (std::vector<std::uint64_t>{1, 1001}));

    open = true;
    ASSERT_TRUE(Eventually([&] { return dispatcher.Running() == 0; }));
    EXPECT_EQ(processed, (std::vector<std::uint64_t>{1, 1001, 3}));
}
