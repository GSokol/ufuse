#include <ufuse/inode_table.hpp>

#include <userver/utest/utest.hpp>

TEST(InodeTable, SameKeySameInodeAfterRoot) {
    ufuse::InodeTable table;
    const auto a = table.Ref("a");
    EXPECT_NE(a, ufuse::kRootIno);
    EXPECT_NE(a, ufuse::Ino{0});
    EXPECT_EQ(table.Ref("a"), a);
    EXPECT_NE(table.Ref("b"), a);
    EXPECT_EQ(table.Find(a), "a");
    EXPECT_EQ(table.Size(), 2);
}

TEST(InodeTable, RemovedWhenTheLastReferenceIsForgotten) {
    ufuse::InodeTable table;
    const auto a = table.Ref("a");
    table.Ref("a");
    table.Ref("a");
    table.Forget(a, 2);
    EXPECT_EQ(table.Find(a), "a");
    table.Forget(a, 1);
    EXPECT_EQ(table.Find(a), std::nullopt);
    EXPECT_EQ(table.Size(), 0);
    // A new inode, not the old number.
    EXPECT_NE(table.Ref("a"), a);
}

TEST(InodeTable, ToleratesUnknownInodesAndExcessForgets) {
    ufuse::InodeTable table;
    table.Forget(ufuse::kRootIno, 5);
    const auto a = table.Ref("a");
    table.Forget(a, 100);
    EXPECT_EQ(table.Size(), 0);
}
