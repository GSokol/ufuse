#pragma once

#include <sys/stat.h>

#include <ufuse/types.hpp>

namespace ufuse::impl {

/// The fields of `attr` that the FUSE_SET_ATTR_* bits in `to_set` select.
SetAttrRequest MakeSetAttrRequest(const struct stat& attr, int to_set);

}  // namespace ufuse::impl
