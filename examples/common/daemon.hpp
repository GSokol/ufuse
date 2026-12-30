// What the example daemons share: options, and serving a filesystem until a signal or an unmount.

#pragma once

#include <sys/signalfd.h>
#include <unistd.h>

#include <charconv>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string_view>

#include <userver/engine/run_standalone.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/logging/log.hpp>
#include <userver/logging/logger.hpp>

#include <ufuse/session.hpp>

namespace example {

struct Options {
    ufuse::SessionConfig session;
    std::size_t threads = 2;
    std::chrono::milliseconds entry_timeout = std::chrono::seconds{1};
};

/// A number followed by `unit`, such as "5s".
inline std::optional<std::size_t> ParseNumber(std::string_view text, std::string_view unit = "") {
    std::size_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || std::string_view{end, text.data() + text.size()} != unit) {
        return std::nullopt;
    }
    return value;
}

inline std::optional<std::chrono::milliseconds> ParseDuration(std::string_view text) {
    if (const auto ms = ParseNumber(text, "ms")) {
        return std::chrono::milliseconds{*ms};
    }
    if (const auto s = ParseNumber(text, "s")) {
        return std::chrono::seconds{*s};
    }
    return std::nullopt;
}

inline std::optional<Options> ParseOptions(int argc, char** argv, Options options) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (!arg.starts_with("--")) {
            options.session.mountpoint = arg;
            continue;
        }
        if (++i == argc) {
            return std::nullopt;
        }
        const std::string_view value{argv[i]};
        if (arg == "--request-timeout" || arg == "--entry-timeout") {
            const auto duration = ParseDuration(value);
            if (!duration) {
                return std::nullopt;
            }
            (arg == "--request-timeout" ? options.session.request_timeout : options.entry_timeout) = *duration;
            continue;
        }
        const auto number = ParseNumber(value);
        if (!number) {
            return std::nullopt;
        }
        if (arg == "--threads" && *number > 0) {
            options.threads = *number;
        } else if (arg == "--max-in-flight") {
            options.session.max_in_flight = *number;
        } else if (arg == "--max-pending") {
            options.session.max_pending = *number;
        } else {
            return std::nullopt;
        }
    }
    if (options.session.mountpoint.empty()) {
        return std::nullopt;
    }
    return options;
}

/// The body of main(). `Fs` is constructed from the entry timeout and has PrintStats(), which runs on exit.
template <typename Fs>
int Main(const char* program, int argc, char** argv, Options defaults = {}) {
    namespace engine = userver::engine;
    const auto options = ParseOptions(argc, argv, std::move(defaults));
    if (!options) {
        std::fprintf(
            stderr,
            "usage: %s [--threads N] [--max-in-flight N] [--max-pending N] [--request-timeout N(ms|s)]\n"
            "       [--entry-timeout N(ms|s)] MOUNTPOINT\n",
            program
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

    // Without a logger userver discards its messages, including handler failures.
    const userver::logging::DefaultLoggerGuard logger{userver::logging::MakeStderrLogger(
        "default",
        userver::logging::Format::kTskv,
        userver::logging::Level::kWarning
    )};

    // See ufuse::Session: libfuse starts fusermount3, which userver's default ev loop would reap.
    engine::TaskProcessorPoolsConfig pools;
    pools.ev_default_loop_disabled = true;

    int result = 0;
    engine::RunStandalone(options->threads, pools, [&] {
        try {
            Fs fs{options->entry_timeout};
            ufuse::Session session{options->session, fs, engine::current_task::GetBlockingTaskProcessor()};
            session.Start();
            signalfd_siginfo info{};
            while (!session.WaitExited(engine::Deadline::FromDuration(std::chrono::milliseconds{50})) &&
                   ::read(signal_fd, &info, sizeof(info)) != sizeof(info))
            {
            }
            session.Stop();
            fs.PrintStats();
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            result = 1;
        }
    });
    ::close(signal_fd);
    return result;
}

}  // namespace example
