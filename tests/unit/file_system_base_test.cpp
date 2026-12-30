#include <ufuse/file_system_base.hpp>

#include <cerrno>
#include <type_traits>

#include <userver/utest/utest.hpp>

namespace {

/// The base cannot be created on its own, so the defaults are tested through this.
struct Defaults : ufuse::FileSystemBase {};

// Copying through the base would slice off the filesystem. Subclasses may still be copyable.
static_assert(!std::is_copy_constructible_v<ufuse::FileSystemBase>);
static_assert(!std::is_copy_assignable_v<ufuse::FileSystemBase>);
static_assert(!std::is_move_constructible_v<ufuse::FileSystemBase>);
static_assert(!std::is_move_assignable_v<ufuse::FileSystemBase>);
static_assert(std::is_copy_constructible_v<Defaults> && std::is_copy_assignable_v<Defaults>);
static_assert(std::is_move_constructible_v<Defaults> && std::is_move_assignable_v<Defaults>);

template <typename T>
int Error(const ufuse::Result<T>& result) {
    return result ? 0 : result.error().value;
}

}  // namespace

TEST(FileSystemBase, DefaultsReportNotImplemented) {
    Defaults fs;
    const ufuse::Context context{};
    const ufuse::Ino ino{2};
    const ufuse::Fh fh{};
    EXPECT_EQ(Error(fs.Lookup(context, ino, "x")), ENOSYS);
    EXPECT_EQ(Error(fs.GetAttr(context, ino, std::nullopt)), ENOSYS);
    EXPECT_EQ(Error(fs.ReadLink(context, ino)), ENOSYS);
    EXPECT_EQ(Error(fs.Open(context, ino, 0)), ENOSYS);
    EXPECT_EQ(Error(fs.Read(context, ino, fh, 0, 10)), ENOSYS);
    EXPECT_EQ(Error(fs.OpenDir(context, ino)), ENOSYS);
    EXPECT_EQ(Error(fs.ReadDir(context, ino, fh, 0, 10)), ENOSYS);
}

// The kernel does not remember ENOSYS for statfs, so failing it would break df for every filesystem without one.
TEST(FileSystemBase, DefaultStatFsSucceeds) {
    Defaults fs;
    const auto stats = fs.StatFs(ufuse::Context{}, ufuse::kRootIno);
    ASSERT_TRUE(stats);
    EXPECT_EQ(stats->f_bsize, 512U);
    EXPECT_EQ(stats->f_namemax, 255U);
}

TEST(FileSystemBase, DefaultsForChangesReportNotImplemented) {
    Defaults fs;
    const ufuse::Context context{};
    const ufuse::Ino ino{2};
    const ufuse::Fh fh{};
    EXPECT_EQ(Error(fs.SetAttr(context, ino, {}, std::nullopt)), ENOSYS);
    EXPECT_EQ(Error(fs.Create(context, ino, "x", 0644, 0)), ENOSYS);
    EXPECT_EQ(Error(fs.Write(context, ino, fh, "data", 0)), ENOSYS);
    EXPECT_EQ(Error(fs.Flush(context, ino, fh)), ENOSYS);
    EXPECT_EQ(Error(fs.FSync(context, ino, fh, false)), ENOSYS);
    EXPECT_EQ(Error(fs.FSyncDir(context, ino, fh, false)), ENOSYS);
    EXPECT_EQ(Error(fs.MkDir(context, ino, "x", 0755)), ENOSYS);
    EXPECT_EQ(Error(fs.SymLink(context, ino, "x", "target")), ENOSYS);
    EXPECT_EQ(Error(fs.Link(context, ino, ino, "x")), ENOSYS);
    EXPECT_EQ(Error(fs.Unlink(context, ino, "x")), ENOSYS);
    EXPECT_EQ(Error(fs.RmDir(context, ino, "x")), ENOSYS);
    EXPECT_EQ(Error(fs.Rename(context, ino, "x", ino, "y", 0)), ENOSYS);
}
