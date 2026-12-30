#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <ufuse/types.hpp>

namespace ufuse {

/// @brief Maps keys, such as paths, to inode numbers and counts the kernel's references to them.
///
/// Thread safe, and no method suspends, so Forget may be called from FileSystemBase::Forget.
class InodeTable {
public:
    /// The inode of `key`, with one more reference. Numbers start after kRootIno and are not reused.
    Ino Ref(std::string_view key);

    /// Drops `nlookup` references and removes the inode when none are left.
    void Forget(Ino ino, std::uint64_t nlookup) noexcept;

    std::optional<std::string> Find(Ino ino) const;

    std::size_t Size() const;

private:
    struct Hash : std::hash<std::string_view> {
        using is_transparent = void;
    };
    struct Node {
        std::string key;
        std::uint64_t references;
    };

    // Never held across a suspension: nothing below suspends.
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Ino, Hash, std::equal_to<>> by_key_;
    std::unordered_map<Ino, Node> by_ino_;
    std::uint64_t next_ = static_cast<std::uint64_t>(kRootIno) + 1;
};

}  // namespace ufuse
