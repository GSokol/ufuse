#include <ufuse/file_system_base.hpp>

#include <cerrno>

namespace ufuse {

namespace {

std::unexpected<Errno> NotImplemented() { return std::unexpected(Errno{ENOSYS}); }

}  // namespace

Result<Entry> FileSystemBase::Lookup(const Context&, Ino, std::string_view) { return NotImplemented(); }

void FileSystemBase::Forget(Ino, std::uint64_t) noexcept {}

Result<Attr> FileSystemBase::GetAttr(const Context&, Ino, std::optional<Fh>) { return NotImplemented(); }

Result<std::string> FileSystemBase::ReadLink(const Context&, Ino) { return NotImplemented(); }

Result<struct statvfs> FileSystemBase::StatFs(const Context&, Ino) {
    // What libfuse replies for a filesystem without statfs.
    struct statvfs stats {};
    stats.f_bsize = 512;
    stats.f_namemax = 255;
    return stats;
}

Result<OpenResult> FileSystemBase::Open(const Context&, Ino, int) { return NotImplemented(); }

Result<Buffer> FileSystemBase::Read(const Context&, Ino, Fh, off_t, std::size_t) { return NotImplemented(); }

void FileSystemBase::Release(const Context&, Ino, Fh) noexcept {}

Result<Fh> FileSystemBase::OpenDir(const Context&, Ino) { return NotImplemented(); }

Result<DirPage> FileSystemBase::ReadDir(const Context&, Ino, Fh, off_t, std::size_t) { return NotImplemented(); }

void FileSystemBase::ReleaseDir(const Context&, Ino, Fh) noexcept {}

}  // namespace ufuse
