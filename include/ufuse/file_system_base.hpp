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

/// @brief The operations of a filesystem. Override the ones it supports.
///
/// Every operation runs in its own coroutine and may suspend. Operations run concurrently, also for the same inode.
/// Names, targets and written data are valid only until
/// the method returns. An exception becomes EIO, or EINTR or ETIMEDOUT if the caller
/// interrupted the request or its deadline passed. Defaults other than StatFs fail with ENOSYS, after which the kernel
/// stops sending some of them: Open, OpenDir, Flush, FSync and FSyncDir then succeed without a request, so a
/// filesystem that relies on file handles must override Open and OpenDir. Without Create, creating a file fails with
/// ENOSYS. A read-only session (SessionConfig::read_only) gets no changing operations at all.
class FileSystemBase {
public:
    virtual ~FileSystemBase() = default;

    /// Each successful reply adds a kernel reference to the inode, which Forget drops.
    virtual Result<Entry> Lookup(const Context&, Ino parent, std::string_view name);

    /// Must be fast, thread safe and must not suspend: it runs on the reader coroutine, and on a request's coroutine
    /// if the kernel dropped that request.
    virtual void Forget(Ino, std::uint64_t nlookup) noexcept;

    virtual Result<Attr> GetAttr(const Context&, Ino, std::optional<Fh>);
    virtual Result<std::string> ReadLink(const Context&, Ino);
    /// By default reports a filesystem of size zero, so that statfs(2) and df work.
    virtual Result<struct statvfs> StatFs(const Context&, Ino);
    /// chmod, chown, truncate and utimens. Returns the attributes after the change.
    virtual Result<Attr> SetAttr(const Context&, Ino, const SetAttrRequest&, std::optional<Fh>);

    virtual Result<OpenResult> Open(const Context&, Ino, int flags);
    virtual Result<Buffer> Read(const Context&, Ino, Fh, off_t offset, std::size_t size);
    virtual void Release(const Context&, Ino, Fh) noexcept;

    /// Creates a regular file and opens it. The reply counts as a Lookup of the new inode.
    virtual Result<CreateResult> Create(const Context&, Ino parent, std::string_view name, mode_t mode, int flags);
    /// `data` points into the request buffer. @returns the number of bytes written, at most data.size()
    virtual Result<std::size_t> Write(const Context&, Ino, Fh, std::string_view data, off_t offset);
    /// Runs on every close(2) of a descriptor, so possibly several times per Open. The last chance to report an error
    /// to the caller: the result of Release is not seen. Make data durable here or in FSync, not in Release, which a
    /// stopping session may never call.
    virtual Result<void> Flush(const Context&, Ino, Fh);
    virtual Result<void> FSync(const Context&, Ino, Fh, bool data_only);

    virtual Result<Fh> OpenDir(const Context&, Ino);
    virtual Result<DirPage> ReadDir(const Context&, Ino, Fh, off_t offset, std::size_t size);
    virtual void ReleaseDir(const Context&, Ino, Fh) noexcept;
    virtual Result<void> FSyncDir(const Context&, Ino, Fh, bool data_only);

    /// MkDir, SymLink and Link count as a Lookup of the returned inode, like Lookup itself.
    virtual Result<Entry> MkDir(const Context&, Ino parent, std::string_view name, mode_t mode);
    virtual Result<Entry> SymLink(const Context&, Ino parent, std::string_view name, std::string_view target);
    virtual Result<Entry> Link(const Context&, Ino, Ino new_parent, std::string_view new_name);
    virtual Result<void> Unlink(const Context&, Ino parent, std::string_view name);
    virtual Result<void> RmDir(const Context&, Ino parent, std::string_view name);
    /// `flags` are those of renameat2(2), such as RENAME_NOREPLACE and RENAME_EXCHANGE. Fail the ones you do not
    /// support with EINVAL.
    virtual Result<void> Rename(
        const Context&,
        Ino parent,
        std::string_view name,
        Ino new_parent,
        std::string_view new_name,
        unsigned flags
    );

protected:
    // Protected, so that a filesystem cannot be copied or moved through this class, which would slice it.
    FileSystemBase() = default;
    FileSystemBase(const FileSystemBase&) = default;
    FileSystemBase& operator=(const FileSystemBase&) = default;
    FileSystemBase(FileSystemBase&&) = default;
    FileSystemBase& operator=(FileSystemBase&&) = default;
};

}  // namespace ufuse
