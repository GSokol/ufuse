#include <ufuse/inode_table.hpp>

namespace ufuse {

Ino InodeTable::Ref(std::string_view key) {
    const std::lock_guard lock{mutex_};
    if (const auto found = by_key_.find(key); found != by_key_.end()) {
        ++by_ino_.at(found->second).references;
        return found->second;
    }
    const Ino ino{next_++};
    by_ino_.emplace(ino, Node{std::string{key}, 1});
    by_key_.emplace(std::string{key}, ino);
    return ino;
}

void InodeTable::Forget(Ino ino, std::uint64_t nlookup) noexcept {
    const std::lock_guard lock{mutex_};
    const auto found = by_ino_.find(ino);
    if (found == by_ino_.end()) {
        return;
    }
    if (found->second.references > nlookup) {
        found->second.references -= nlookup;
        return;
    }
    by_key_.erase(found->second.key);
    by_ino_.erase(found);
}

std::optional<std::string> InodeTable::Find(Ino ino) const {
    const std::lock_guard lock{mutex_};
    const auto found = by_ino_.find(ino);
    if (found == by_ino_.end()) {
        return std::nullopt;
    }
    return found->second.key;
}

std::size_t InodeTable::Size() const {
    const std::lock_guard lock{mutex_};
    return by_ino_.size();
}

}  // namespace ufuse
