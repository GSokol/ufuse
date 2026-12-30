#include <ufuse/version.hpp>

#include <fuse_lowlevel.h>

namespace ufuse {

std::string_view LibfuseVersion() noexcept { return fuse_pkgversion(); }

}  // namespace ufuse
