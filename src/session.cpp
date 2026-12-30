#include <ufuse/session.hpp>

#include <sys/stat.h>

#include <fcntl.h>

#include <cerrno>
#include <optional>
#include <stdexcept>
#include <utility>

#include <userver/engine/async.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/utils/strerror.hpp>

#include "channel.hpp"
#include "dispatcher.hpp"
#include "lowlevel_ops.hpp"

namespace ufuse {

namespace {

namespace engine = userver::engine;

void Validate(const SessionConfig& config) {
    if (config.mountpoint.empty()) {
        throw std::invalid_argument("ufuse: mountpoint is empty");
    }
    if (config.max_in_flight == 0 || config.max_pending == 0) {
        throw std::invalid_argument("ufuse: max_in_flight and max_pending must be positive");
    }
    if (config.max_write < 4096) {
        throw std::invalid_argument("ufuse: max_write must be at least 4096");
    }
}

fuse_session* Mount(const SessionConfig& config, impl::OpsContext& ops) {
    // libfuse reports mount failures only on stderr; name the common ones ourselves.
    struct stat st {};
    if (::stat(config.mountpoint.c_str(), &st) != 0) {
        throw std::runtime_error(
            "ufuse: cannot mount on " + config.mountpoint + ": " + std::string{userver::utils::strerror(errno)}
        );
    }
    if (!S_ISDIR(st.st_mode)) {
        throw std::runtime_error("ufuse: cannot mount on " + config.mountpoint + ": not a directory");
    }

    std::string options = "-ofsname=ufuse,nosuid,nodev,default_permissions";
    if (config.read_only) {
        options += ",ro";
    }
    if (config.allow_other) {
        options += ",allow_other";
    }
    char program[] = "ufuse";
    char* argv[] = {program, options.data(), nullptr};
    fuse_args args = FUSE_ARGS_INIT(2, argv);
    const auto& callbacks = impl::LowlevelOps();
    auto* session = fuse_session_new(&args, &callbacks, sizeof(callbacks), &ops);
    fuse_opt_free_args(&args);
    if (!session) {
        throw std::runtime_error("ufuse: fuse_session_new failed, see libfuse's message on stderr");
    }
    if (fuse_session_mount(session, config.mountpoint.c_str()) != 0) {
        fuse_session_destroy(session);
        throw std::runtime_error(
            "ufuse: mounting on " + config.mountpoint + " failed, see libfuse's message on stderr"
        );
    }
    return session;
}

}  // namespace

struct Session::Impl {
    SessionConfig config;
    engine::TaskProcessor& blocking;
    impl::OpsContext ops;
    fuse_session* session = nullptr;
    std::optional<impl::Channel> channel;
    std::optional<impl::Dispatcher> dispatcher;
    engine::TaskWithResult<void> reader;

    void Serve();
};

void Session::Impl::Serve() {
    const int fd = fuse_session_fd(session);
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    channel.emplace(session);
    dispatcher.emplace(
        impl::DispatcherConfig{config.max_in_flight, config.max_pending, config.request_timeout},
        [this](const impl::RequestBuffer& request) {
            fuse_buf buffer{};
            buffer.mem = request.Data();
            buffer.size = request.Size();
            fuse_session_process_buf(session, &buffer);
        },
        [this](const impl::RequestBuffer& request, int error) { channel->Reject(request, error); }
    );
    reader = engine::CriticalAsyncNoTracing([this] {
        while (auto request = channel->Receive()) {
            dispatcher->Submit(std::move(*request));
            dispatcher->WaitForRoom();
        }
    });
}

Session::Session(SessionConfig config, FileSystemBase& fs, engine::TaskProcessor& blocking_task_processor) {
    Validate(config);
    const auto max_write = config.max_write;
    const auto max_background = config.max_background;
    impl_.reset(new Impl{
        std::move(config),
        blocking_task_processor,
        {fs, max_write, max_background},
        nullptr,
        {},
        {},
        {},
    });
}

Session::~Session() { Stop(); }

void Session::Start() {
    if (impl_->session) {
        throw std::logic_error("ufuse: the session is already started");
    }
    // Cancellation would leave the mount task running with nobody to unmount.
    const engine::TaskCancellationBlocker no_cancel;
    impl_->session =
        engine::CriticalAsyncNoTracing(impl_->blocking, [this] { return Mount(impl_->config, impl_->ops); }).Get();
    impl_->Serve();
}

void Session::Stop() {
    if (!impl_->session) {
        return;
    }
    const engine::TaskCancellationBlocker no_cancel;
    impl_->reader.SyncCancel();
    impl_->reader = {};
    impl_->dispatcher->Stop();
    impl_->dispatcher.reset();
    impl_->channel.reset();
    engine::CriticalAsyncNoTracing(impl_->blocking, [this] {
        fuse_session_unmount(impl_->session);
        fuse_session_destroy(impl_->session);
    }).Get();
    impl_->session = nullptr;
}

bool Session::WaitExited(engine::Deadline deadline) {
    if (!impl_->reader.IsValid()) {
        return true;
    }
    [[maybe_unused]] const auto status = impl_->reader.WaitNothrowUntil(deadline);
    return impl_->reader.IsFinished();
}

}  // namespace ufuse
