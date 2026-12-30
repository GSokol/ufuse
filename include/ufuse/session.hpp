#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

#include <userver/engine/deadline.hpp>
#include <userver/engine/task/task_processor_fwd.hpp>

#include <ufuse/file_system_base.hpp>

namespace ufuse {

struct SessionConfig {
    /// An existing directory.
    std::string mountpoint;
    /// Handlers running at once.
    std::size_t max_in_flight = 256;
    /// Requests queued for a handler; when full, no more are read, which also delays interrupts.
    std::size_t max_pending = 1024;
    /// Deadline of one handler, none if zero.
    std::chrono::milliseconds request_timeout{30'000};
    /// Largest write request in bytes, at least 4096. Also the size of each request buffer.
    std::size_t max_write = 131072;
    /// The kernel's limit on background requests.
    unsigned max_background = 64;
    bool read_only = true;
    /// Needs `user_allow_other` in /etc/fuse.conf unless mounting as root.
    bool allow_other = false;
};

/// @brief A mounted filesystem that runs each request in its own coroutine.
///
/// libfuse runs `fusermount3` itself to mount and unmount. userver's default ev loop catches every child process of
/// the program, so whoever starts the engine must disable it, or debug builds abort and other builds log errors:
/// with engine::RunStandalone, set TaskProcessorPoolsConfig::ev_default_loop_disabled. subprocess::ProcessStarter
/// cannot be used in such a process. Component-based services cannot disable it and are not supported yet.
///
/// All methods need a coroutine context and must not be called concurrently. Code in the process must not access its
/// own mountpoint.
class Session {
public:
    /// @param fs must outlive the session
    /// @param blocking_task_processor runs mount and unmount
    /// @throws std::invalid_argument on an unusable config
    Session(SessionConfig config, FileSystemBase& fs, userver::engine::TaskProcessor& blocking_task_processor);

    /// Calls Stop().
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    /// Mounts and starts serving, on the current task processor.
    /// @throws std::runtime_error if mounting fails
    void Start();

    /// Fails queued requests with EIO, cancels running handlers, waits for them and unmounts. Safe to repeat.
    void Stop();

    /// Waits until requests are no longer read, for example after an external `fusermount3 -u`. Stop() is still
    /// needed then. @returns false on the deadline or if the current task is cancelled
    bool WaitExited(userver::engine::Deadline deadline);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace ufuse
