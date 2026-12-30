#pragma once

#include <sys/stat.h>
#include <sys/types.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace ufuse {

/// Inode number, chosen by the filesystem.
enum class Ino : std::uint64_t {};

/// File handle, chosen by the filesystem in Open and OpenDir.
enum class Fh : std::uint64_t {};

inline constexpr Ino kRootIno{1};

/// A positive errno value, the expected way for an operation to fail.
struct Errno {
    int value;
};

/// How long the kernel may cache something without asking again.
using CacheTimeout = std::chrono::duration<double>;

struct Attr {
    struct stat st {};
    CacheTimeout timeout{0};
};

struct Entry {
    Ino ino{};
    std::uint64_t generation = 0;
    Attr attr;
    CacheTimeout entry_timeout{0};
};

struct OpenResult {
    Fh fh{};
    /// Bypass the page cache: reads reach the filesystem whatever st_size says.
    bool direct_io = false;
    /// Keep cached data from earlier opens.
    bool keep_cache = false;
};

/// Set a timestamp to the current time.
struct TimeNow {};

using TimeChange = std::variant<TimeNow, timespec>;

/// What SetAttr changes. Empty fields stay as they are.
struct SetAttrRequest {
    std::optional<mode_t> mode;
    std::optional<uid_t> uid;
    std::optional<gid_t> gid;
    /// Truncate or extend, also how open(2) with O_TRUNC arrives.
    std::optional<off_t> size;
    std::optional<TimeChange> atime;
    std::optional<TimeChange> mtime;
    std::optional<timespec> ctime;
};

struct CreateResult {
    Entry entry;
    OpenResult open;
};

/// Data returned by Read.
using Buffer = std::string;

}  // namespace ufuse
