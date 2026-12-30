#include <ufuse/dir_page.hpp>

#include <dirent.h>
#include <linux/fuse.h>
#include <sys/stat.h>

#include <cstring>
#include <string>
#include <vector>

#include <userver/utest/utest.hpp>

namespace {

struct Parsed {
    std::string name;
    std::uint64_t ino;
    std::uint64_t off;
    std::uint32_t type;
};

std::vector<Parsed> Parse(std::string_view data) {
    std::vector<Parsed> result;
    while (!data.empty()) {
        fuse_dirent entry{};
        std::memcpy(&entry, data.data(), FUSE_NAME_OFFSET);
        result.push_back({std::string{data.substr(FUSE_NAME_OFFSET, entry.namelen)}, entry.ino, entry.off, entry.type});
        data.remove_prefix(FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + entry.namelen));
    }
    return result;
}

}  // namespace

TEST(DirPage, EncodesEntriesForTheKernel) {
    ufuse::DirPage page{4096};
    // Not NUL terminated where the name ends.
    const std::string_view name = std::string_view{"hello world"}.substr(0, 5);
    EXPECT_TRUE(page.Add(name, ufuse::Ino{7}, S_IFREG, 1));
    EXPECT_TRUE(page.Add("sub", ufuse::Ino{8}, S_IFDIR, 2));

    const auto entries = Parse(page.Data());
    ASSERT_EQ(entries.size(), 2);
    EXPECT_EQ(entries[0].name, "hello");
    EXPECT_EQ(entries[0].ino, 7);
    EXPECT_EQ(entries[0].off, 1);
    EXPECT_EQ(entries[0].type, DT_REG);
    EXPECT_EQ(entries[1].name, "sub");
    EXPECT_EQ(entries[1].type, DT_DIR);
}

TEST(DirPage, RefusesAnEntryThatDoesNotFit) {
    ufuse::DirPage page{48};  // one short entry takes 32 bytes
    EXPECT_TRUE(page.Add("a", ufuse::Ino{2}, S_IFREG, 1));
    EXPECT_FALSE(page.Add("b", ufuse::Ino{3}, S_IFREG, 2));
    ASSERT_EQ(Parse(page.Data()).size(), 1);
    EXPECT_EQ(page.Data().size(), 32);
}
