#include "set_attr.hpp"

#include <fuse_lowlevel.h>

namespace ufuse::impl {

SetAttrRequest MakeSetAttrRequest(const struct stat& attr, int to_set) {
    SetAttrRequest request;
    if (to_set & FUSE_SET_ATTR_MODE) {
        request.mode = attr.st_mode;
    }
    if (to_set & FUSE_SET_ATTR_UID) {
        request.uid = attr.st_uid;
    }
    if (to_set & FUSE_SET_ATTR_GID) {
        request.gid = attr.st_gid;
    }
    if (to_set & FUSE_SET_ATTR_SIZE) {
        request.size = attr.st_size;
    }
    // The kernel sends the NOW bit together with the plain one.
    if (to_set & FUSE_SET_ATTR_ATIME_NOW) {
        request.atime = TimeNow{};
    } else if (to_set & FUSE_SET_ATTR_ATIME) {
        request.atime = attr.st_atim;
    }
    if (to_set & FUSE_SET_ATTR_MTIME_NOW) {
        request.mtime = TimeNow{};
    } else if (to_set & FUSE_SET_ATTR_MTIME) {
        request.mtime = attr.st_mtim;
    }
    if (to_set & FUSE_SET_ATTR_CTIME) {
        request.ctime = attr.st_ctim;
    }
    return request;
}

}  // namespace ufuse::impl
