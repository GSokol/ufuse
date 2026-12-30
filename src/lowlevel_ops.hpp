#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <fuse_lowlevel.h>

#include <ufuse/file_system_base.hpp>

namespace ufuse::impl {

/// The userdata of a fuse_session that uses LowlevelOps().
struct OpsContext {
    FileSystemBase& fs;
    std::size_t max_write;
    unsigned max_background;
    std::atomic<std::uint64_t> next_request_id{1};
};

/// Callbacks that run the matching FileSystemBase method and send exactly one reply.
const fuse_lowlevel_ops& LowlevelOps() noexcept;

}  // namespace ufuse::impl
