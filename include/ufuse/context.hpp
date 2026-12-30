#pragma once

#include <sys/types.h>

#include <cstdint>

namespace ufuse {

/// Who is asking. `pid` can be 0 across PID namespaces.
struct Context {
    std::uint64_t request_id;
    uid_t uid;
    gid_t gid;
    pid_t pid;
};

}  // namespace ufuse
