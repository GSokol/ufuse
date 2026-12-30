// Milestone 1 spike: one reader coroutine, one coroutine per FUSE request. Throwaway code.

#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <fcntl.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <fuse_lowlevel.h>

#include <userver/concurrent/background_task_storage.hpp>
#include <userver/engine/async.hpp>
#include <userver/engine/io/fd_poller.hpp>
#include <userver/engine/io/poller.hpp>
#include <userver/engine/run_standalone.hpp>
#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/logging/log.hpp>
#include <userver/logging/logger.hpp>

namespace {

namespace engine = userver::engine;
using namespace std::chrono_literals;

constexpr fuse_ino_t kHello = 2;
constexpr fuse_ino_t kSlowDir = 3;
constexpr fuse_ino_t kHang = 4;
constexpr fuse_ino_t kSlowBase = 1000;
constexpr std::string_view kHelloData = "Hello World!\n";

struct Options {
    std::string mountpoint;
    std::size_t threads = 2;
    bool generic_poller = false;
    bool inline_processing = false;
    std::chrono::milliseconds timeout{0};
    bool serial_dirops = false;
    bool default_ev_loop = false;
};

struct Stats {
    bool serial_dirops = false;
    std::atomic<std::size_t> requests{0};
    std::atomic<std::size_t> running{0};
    std::atomic<std::size_t> max_running{0};
    std::atomic<std::size_t> suspensions{0};
    std::atomic<std::size_t> migrations{0};
};

Stats& GetStats(fuse_req_t req) { return *static_cast<Stats*>(fuse_req_userdata(req)); }

// Suspends and records whether the coroutine resumed on another thread. A raw syscall, because the compiler may
// cache pthread_self() across the suspension.
void SleepCounted(fuse_req_t req, std::chrono::milliseconds duration) {
    const auto before = ::syscall(SYS_gettid);
    engine::SleepFor(duration);
    auto& stats = GetStats(req);
    ++stats.suspensions;
    if (::syscall(SYS_gettid) != before) {
        ++stats.migrations;
    }
}

std::optional<struct stat> Stat(fuse_ino_t ino) {
    struct stat st {};
    st.st_ino = ino;
    if (ino == FUSE_ROOT_ID || ino == kSlowDir) {
        st.st_mode = S_IFDIR | 0755;
        st.st_nlink = 2;
    } else if (ino == kHello || ino == kHang || ino >= kSlowBase) {
        st.st_mode = S_IFREG | 0444;
        st.st_nlink = 1;
        st.st_size = ino == kHello ? kHelloData.size() : 0;
    } else {
        return std::nullopt;
    }
    return st;
}

void Init(void* userdata, fuse_conn_info* conn) {
    // libfuse does not turn this on: without it the kernel sends one lookup or readdir per directory at a time.
    if (!static_cast<Stats*>(userdata)->serial_dirops) {
        fuse_set_feature_flag(conn, FUSE_CAP_PARALLEL_DIROPS);
    }
    fuse_unset_feature_flag(conn, FUSE_CAP_SPLICE_READ);
    fuse_unset_feature_flag(conn, FUSE_CAP_SPLICE_WRITE);
    fuse_unset_feature_flag(conn, FUSE_CAP_SPLICE_MOVE);
    // Lowered so that request buffers are small; libfuse would cap a larger value to the buffer size anyway.
    conn->max_write = std::min(conn->max_write, 128U * 1024);
}

void Lookup(fuse_req_t req, fuse_ino_t parent, const char* name) {
    fuse_ino_t ino = 0;
    if (parent == FUSE_ROOT_ID) {
        const std::string_view view{name};
        ino = view == "hello" ? kHello : view == "slow" ? kSlowDir : view == "hang" ? kHang : 0;
    } else if (parent == kSlowDir) {
        SleepCounted(req, 1ms);
        // `name` points into the request buffer and is read after the suspension on purpose.
        fuse_ino_t number = 0;
        const auto* end = name + std::strlen(name);
        const auto [ptr, error] = std::from_chars(name, end, number);
        if (error == std::errc{} && ptr == end) {
            ino = kSlowBase + number;
        }
    }

    const auto st = Stat(ino);
    if (!st) {
        fuse_reply_err(req, ENOENT);
        return;
    }
    fuse_entry_param entry{};
    entry.ino = ino;
    entry.attr = *st;
    entry.attr_timeout = 1.0;  // the same timeouts as libfuse's hello_ll
    entry.entry_timeout = 1.0;
    fuse_reply_entry(req, &entry);
}

void GetAttr(fuse_req_t req, fuse_ino_t ino, fuse_file_info*) {
    const auto st = Stat(ino);
    if (!st) {
        fuse_reply_err(req, ENOENT);
        return;
    }
    fuse_reply_attr(req, &*st, 1.0);
}

void Open(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    // Without direct_io the page cache would serialise readers of one file and hide the sizes we return.
    info->direct_io = ino != kHello;
    fuse_reply_open(req, info);
}

void Reply(fuse_req_t req, std::string_view data, off_t offset, std::size_t size) {
    const auto begin = std::min(static_cast<std::size_t>(offset), data.size());
    fuse_reply_buf(req, data.data() + begin, std::min(size, data.size() - begin));
}

void Read(fuse_req_t req, fuse_ino_t ino, std::size_t size, off_t offset, fuse_file_info*) {
    if (ino == kHello) {
        Reply(req, kHelloData, offset, size);
    } else if (ino >= kSlowBase) {
        if (offset == 0) {
            SleepCounted(req, 100ms);
        }
        Reply(req, std::to_string(ino - kSlowBase) + "\n", offset, size);
    } else {
        const auto start = std::chrono::steady_clock::now();
        engine::InterruptibleSleepFor(3s);
        const auto reason = engine::current_task::CancellationReason();
        const auto reason_name = std::string{ToString(reason)};
        const std::chrono::duration<double> slept = std::chrono::steady_clock::now() - start;
        std::fprintf(
            stderr,
            "spike: hang woke after %.3f s, cancellation reason: %s\n",
            slept.count(),
            reason_name.c_str()
        );
        if (reason == engine::TaskCancellationReason::kDeadline) {
            fuse_reply_err(req, ETIMEDOUT);
        } else {
            Reply(req, "woke\n", offset, size);
        }
    }
}

fuse_lowlevel_ops MakeOps() {
    fuse_lowlevel_ops ops{};
    ops.init = &Init;
    ops.lookup = &Lookup;
    ops.getattr = &GetAttr;
    ops.open = &Open;
    ops.read = &Read;
    return ops;
}

class Buffer {
public:
    Buffer() = default;
    Buffer(Buffer&& other) noexcept : buf_(std::exchange(other.buf_, {})) {}
    Buffer& operator=(Buffer&& other) noexcept {
        std::swap(buf_, other.buf_);
        return *this;
    }
    ~Buffer() { std::free(buf_.mem); }

    fuse_buf* Get() { return &buf_; }

private:
    fuse_buf buf_{};
};

class FdPollerWaiter {
public:
    explicit FdPollerWaiter(int fd) : poller_(engine::current_task::GetEventThread()) {
        poller_.Reset(fd, engine::io::FdPoller::Kind::kRead);
    }
    ~FdPollerWaiter() { poller_.Invalidate(); }

    // false on cancellation
    bool Wait() { return poller_.Wait(engine::Deadline{}).has_value(); }

private:
    engine::io::FdPoller poller_;
};

class GenericPollerWaiter {
public:
    explicit GenericPollerWaiter(int fd) : fd_(fd) {}
    ~GenericPollerWaiter() { poller_.Remove(fd_); }

    bool Wait() {
        poller_.Add(fd_, engine::io::Poller::Event::kRead);  // one-shot: re-armed every time
        engine::io::Poller::Event event;
        return poller_.NextEvent(event, engine::Deadline{}) == engine::io::Poller::Status::kSuccess;
    }

private:
    const int fd_;
    engine::io::Poller poller_;
};

void Process(fuse_session* session, Stats& stats, Buffer& buffer) {
    ++stats.requests;
    const auto running = ++stats.running;
    auto max = stats.max_running.load();
    while (running > max && !stats.max_running.compare_exchange_weak(max, running)) {
    }
    fuse_session_process_buf(session, buffer.Get());
    --stats.running;
}

template <typename Waiter>
void ReadLoop(
    fuse_session* session,
    Stats& stats,
    const Options& options,
    userver::concurrent::BackgroundTaskStorageCore& tasks
) {
    Waiter waiter{fuse_session_fd(session)};
    Buffer buffer;
    while (!engine::current_task::ShouldCancel()) {
        const int result = fuse_session_receive_buf(session, buffer.Get());
        if (result == -EINTR) {
            continue;
        }
        if (result == -EAGAIN) {
            if (!waiter.Wait()) {
                break;
            }
            continue;
        }
        if (result <= 0) {
            if (result < 0 || fuse_session_exited(session)) {
                break;
            }
            continue;
        }
        if (options.inline_processing) {
            Process(session, stats, buffer);  // diagnostic: what the task hop costs
            continue;
        }
        tasks.Detach(engine::CriticalAsyncNoTracing(
            [session, &stats, &options, request = std::exchange(buffer, Buffer{})]() mutable {
                if (options.timeout.count() > 0) {
                    engine::current_task::SetDeadline(engine::Deadline::FromDuration(options.timeout));
                }
                Process(session, stats, request);
            }
        ));
    }
}

void Run(const Options& options, int signal_fd) {
    Stats stats;
    stats.serial_dirops = options.serial_dirops;
    const auto ops = MakeOps();
    char program[] = "ufuse-spike";
    char flag[] = "-ofsname=ufuse-spike";
    char* argv[] = {program, flag, nullptr};
    fuse_args args = FUSE_ARGS_INIT(2, argv);
    auto* session = fuse_session_new(&args, &ops, sizeof(ops), &stats);
    fuse_opt_free_args(&args);
    if (!session) {
        throw std::runtime_error("fuse_session_new failed");
    }

    auto& blocking = engine::current_task::GetBlockingTaskProcessor();
    std::fprintf(
        stderr,
        "spike: blocking task processor is %s the current one\n",
        &blocking == &engine::current_task::GetTaskProcessor() ? "the same as" : "different from"
    );

    const int mounted =
        engine::CriticalAsyncNoTracing(blocking, [&] {
            return fuse_session_mount(session, options.mountpoint.c_str());
        }).Get();
    if (mounted != 0) {
        fuse_session_destroy(session);
        throw std::runtime_error("fuse_session_mount failed");
    }
    const int fd = fuse_session_fd(session);
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);

    userver::concurrent::BackgroundTaskStorageCore tasks;
    auto reader = engine::CriticalAsyncNoTracing([&] {
        if (options.generic_poller) {
            ReadLoop<GenericPollerWaiter>(session, stats, options, tasks);
        } else {
            ReadLoop<FdPollerWaiter>(session, stats, options, tasks);
        }
    });

    {
        engine::io::FdPoller poller{engine::current_task::GetEventThread()};
        poller.Reset(signal_fd, engine::io::FdPoller::Kind::kRead);
        while (!reader.IsFinished() && !poller.Wait(engine::Deadline::FromDuration(100ms))) {
        }
        poller.Invalidate();
    }

    reader.SyncCancel();
    const auto deadline = engine::Deadline::FromDuration(5s);
    while (tasks.ActiveTasksApprox() > 0 && !deadline.IsReached()) {
        engine::SleepFor(1ms);
    }
    tasks.CancelAndWait();

    engine::CriticalAsyncNoTracing(blocking, [&] { fuse_session_unmount(session); }).Get();
    fuse_session_destroy(session);

    std::fprintf(
        stderr,
        "spike: requests=%zu max_running=%zu suspensions=%zu migrations=%zu\n",
        stats.requests.load(),
        stats.max_running.load(),
        stats.suspensions.load(),
        stats.migrations.load()
    );
}

}  // namespace

int main(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--threads" && i + 1 < argc) {
            options.threads = std::stoul(argv[++i]);
        } else if (arg == "--timeout-ms" && i + 1 < argc) {
            options.timeout = std::chrono::milliseconds{std::stoul(argv[++i])};
        } else if (arg == "--generic-poller") {
            options.generic_poller = true;
        } else if (arg == "--serial-dirops") {
            options.serial_dirops = true;
        } else if (arg == "--default-ev-loop") {
            options.default_ev_loop = true;
        } else if (arg == "--inline") {
            options.inline_processing = true;
        } else {
            options.mountpoint = arg;
        }
    }
    if (options.mountpoint.empty()) {
        std::fprintf(
            stderr,
            "usage: ufuse-spike [--threads N] [--generic-poller] [--inline] [--serial-dirops] [--default-ev-loop] "
            "[--timeout-ms N] MOUNTPOINT\n"
        );
        return 2;
    }

    // Blocked before any thread exists, so that they arrive only through the signalfd.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    const int signal_fd = ::signalfd(-1, &signals, SFD_CLOEXEC | SFD_NONBLOCK);

    // Without a logger userver discards its messages, including the only sign in a release build that it has reaped
    // a child it did not start.
    const userver::logging::DefaultLoggerGuard logger{userver::logging::MakeStderrLogger(
        "default", userver::logging::Format::kTskv, userver::logging::Level::kWarning
    )};

    // libfuse spawns fusermount3 itself. userver's default ev loop reaps every child of the process and asserts on the
    // ones it did not start.
    engine::TaskProcessorPoolsConfig pools;
    pools.ev_default_loop_disabled = !options.default_ev_loop;
    engine::RunStandalone(options.threads, pools, [&] { Run(options, signal_fd); });
    ::close(signal_fd);
    return 0;
}
