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

Result<Attr> FileSystemBase::SetAttr(const Context&, Ino, const SetAttrRequest&, std::optional<Fh>) {
    return NotImplemented();
}

Result<CreateResult> FileSystemBase::Create(const Context&, Ino, std::string_view, mode_t, int) {
    return NotImplemented();
}

Result<std::size_t> FileSystemBase::Write(const Context&, Ino, Fh, std::string_view, off_t) { return NotImplemented(); }

Result<void> FileSystemBase::Flush(const Context&, Ino, Fh) { return NotImplemented(); }

Result<void> FileSystemBase::FSync(const Context&, Ino, Fh, bool) { return NotImplemented(); }

Result<void> FileSystemBase::FSyncDir(const Context&, Ino, Fh, bool) { return NotImplemented(); }

Result<Entry> FileSystemBase::MkDir(const Context&, Ino, std::string_view, mode_t) { return NotImplemented(); }

Result<Entry> FileSystemBase::SymLink(const Context&, Ino, std::string_view, std::string_view) {
    return NotImplemented();
}

Result<Entry> FileSystemBase::Link(const Context&, Ino, Ino, std::string_view) { return NotImplemented(); }

Result<void> FileSystemBase::Unlink(const Context&, Ino, std::string_view) { return NotImplemented(); }

Result<void> FileSystemBase::RmDir(const Context&, Ino, std::string_view) { return NotImplemented(); }

Result<void> FileSystemBase::Rename(const Context&, Ino, std::string_view, Ino, std::string_view, unsigned) {
    return NotImplemented();
}

}  // namespace ufuse
