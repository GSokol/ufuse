#pragma once

#include <expected>

#include <ufuse/types.hpp>

namespace ufuse {

/// `return std::unexpected(Errno{ENOENT});` reports a failure.
template <typename T>
using Result = std::expected<T, Errno>;

}  // namespace ufuse
