#pragma once

#include <sys/statvfs.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <ufuse/context.hpp>
#include <ufuse/dir_page.hpp>
#include <ufuse/result.hpp>
#include <ufuse/types.hpp>

namespace ufuse {

/// @brief The operations of a read-only filesystem. Override the ones it supports.
///
/// Every operation runs in its own coroutine and may suspend. Operations run concurrently, also for the same inode.
/// `name` is valid only until the method returns. An exception becomes EIO, or EINTR or ETIMEDOUT if the caller
/// interrupted the request or its deadline passed. Defaults other than StatFs fail with ENOSYS, after which the kernel
/// stops sending some of them.
class FileSystemBase {
public:
    virtual ~FileSystemBase() = default;

    /// Each successful reply adds a kernel reference to the inode, which Forget drops.
    virtual Result<Entry> Lookup(const Context&, Ino parent, std::string_view name);

    /// Runs on the reader coroutine: must be fast and must not suspend.
    virtual void Forget(Ino, std::uint64_t nlookup) noexcept;

    virtual Result<Attr> GetAttr(const Context&, Ino, std::optional<Fh>);
    virtual Result<std::string> ReadLink(const Context&, Ino);
    /// By default reports a filesystem of size zero, so that statfs(2) and df work.
    virtual Result<struct statvfs> StatFs(const Context&, Ino);

    virtual Result<OpenResult> Open(const Context&, Ino, int flags);
    virtual Result<Buffer> Read(const Context&, Ino, Fh, off_t offset, std::size_t size);
    virtual void Release(const Context&, Ino, Fh) noexcept;

    virtual Result<Fh> OpenDir(const Context&, Ino);
    virtual Result<DirPage> ReadDir(const Context&, Ino, Fh, off_t offset, std::size_t size);
    virtual void ReleaseDir(const Context&, Ino, Fh) noexcept;
};

}  // namespace ufuse
