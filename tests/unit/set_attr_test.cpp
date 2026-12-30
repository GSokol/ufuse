#include "set_attr.hpp"

#include <variant>

#include <fuse_lowlevel.h>

#include <userver/utest/utest.hpp>

namespace {

using ufuse::impl::MakeSetAttrRequest;

struct stat Stat() {
    struct stat st {};
    st.st_mode = S_IFREG | 0640;
    st.st_uid = 11;
    st.st_gid = 12;
    st.st_size = 13;
    st.st_atim = {14, 1};
    st.st_mtim = {15, 2};
    st.st_ctim = {16, 3};
    return st;
}

}  // namespace

TEST(SetAttr, NothingToSetLeavesEveryFieldEmpty) {
    const auto request = MakeSetAttrRequest(Stat(), 0);
    EXPECT_FALSE(request.mode);
    EXPECT_FALSE(request.uid);
    EXPECT_FALSE(request.gid);
    EXPECT_FALSE(request.size);
    EXPECT_FALSE(request.atime);
    EXPECT_FALSE(request.mtime);
    EXPECT_FALSE(request.ctime);
}

TEST(SetAttr, EachBitSelectsItsField) {
    EXPECT_EQ(MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_MODE).mode, mode_t{S_IFREG | 0640});
    EXPECT_EQ(MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_UID).uid, uid_t{11});
    EXPECT_EQ(MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_GID).gid, gid_t{12});
    EXPECT_EQ(MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_SIZE).size, off_t{13});
    EXPECT_EQ(MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_CTIME).ctime->tv_sec, 16);
    EXPECT_FALSE(MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_SIZE).mode);
}

TEST(SetAttr, TimesAreAGivenTimeOrNow) {
    const auto given = MakeSetAttrRequest(Stat(), FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_MTIME);
    EXPECT_EQ(std::get<timespec>(*given.atime).tv_sec, 14);
    EXPECT_EQ(std::get<timespec>(*given.mtime).tv_nsec, 2);

    // The kernel sends the NOW bit together with the plain one.
    const auto now = MakeSetAttrRequest(
        Stat(),
        FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_ATIME_NOW | FUSE_SET_ATTR_MTIME | FUSE_SET_ATTR_MTIME_NOW
    );
    EXPECT_TRUE(std::holds_alternative<ufuse::TimeNow>(*now.atime));
    EXPECT_TRUE(std::holds_alternative<ufuse::TimeNow>(*now.mtime));
}
