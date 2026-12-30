#pragma once

#include <string_view>

namespace ufuse {

/// Version of the libfuse library loaded at run time.
std::string_view LibfuseVersion() noexcept;

}  // namespace ufuse
