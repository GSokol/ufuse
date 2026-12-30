#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include <ufuse/types.hpp>

namespace ufuse {

/// One reply to ReadDir: as many entries as fit into `size` bytes.
class DirPage {
public:
    /// @param size the size passed to ReadDir
    explicit DirPage(std::size_t size);

    /// Appends an entry. `next_off` is the offset ReadDir gets to continue after it and must not be 0.
    /// @returns false, leaving the page unchanged, if the entry does not fit
    [[nodiscard]] bool Add(std::string_view name, Ino ino, mode_t mode, off_t next_off);

    std::string_view Data() const noexcept { return data_; }

private:
    std::size_t size_;
    std::string data_;
};

}  // namespace ufuse
