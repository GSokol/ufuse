// A read-write filesystem in memory, and the daemon the mount tests of changing operations run against.
//
// Files whose names have these prefixes when created behave specially:
//   slow-*       a write takes 50 ms, and reads the data only afterwards
//   hang-*       a write never answers: ends only by interrupt, request deadline or shutdown
//   fail-flush*  close() fails with EIO

#include <fcntl.h>
#include <linux/fs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>

#include <ufuse/file_system_base.hpp>

#include "../common/daemon.hpp"

namespace {

namespace engine = userver::engine;
using namespace std::chrono_literals;

constexpr off_t kMaxFileSize = 256 * 1024 * 1024;

std::unexpected<ufuse::Errno> Error(int value) { return std::unexpected(ufuse::Errno{value}); }

timespec Now() {
    timespec now{};
    ::clock_gettime(CLOCK_REALTIME, &now);
    return now;
}

struct Node {
    mode_t mode = 0;
    uid_t uid = 0;
    gid_t gid = 0;
    timespec atime{};
    timespec mtime{};
    timespec ctime{};
    nlink_t nlink = 0;
    /// References the kernel holds. The node lives while this or nlink is not zero.
    std::uint64_t lookups = 0;
    /// File content or symlink target.
    std::string data;
    std::map<std::string, ufuse::Ino, std::less<>> children;
    /// Of a directory, for "..".
    ufuse::Ino parent{};
    bool slow = false;
    bool hang = false;
    bool fail_flush = false;

    bool IsDir() const { return S_ISDIR(mode); }
};

struct DirItem {
    std::string name;
    ufuse::Ino ino;
    mode_t type;
};

/// One mutex guards everything and is never held across a suspension.
class MemFs final : public ufuse::FileSystemBase {
public:
    explicit MemFs(std::chrono::milliseconds cache_timeout) : cache_timeout_(cache_timeout) {
        auto& root = nodes_[ufuse::kRootIno];
        root = MakeNode(S_IFDIR | 0755, ::getuid(), ::getgid());
        root.nlink = 2;
        root.parent = ufuse::kRootIno;
    }

    ufuse::Result<ufuse::Entry> Lookup(const ufuse::Context&, ufuse::Ino parent, std::string_view name) override {
        const std::lock_guard lock{mutex_};
        const auto ino = FindChild(parent, name);
        if (!ino) {
            return Error(ENOENT);
        }
        return MakeEntry(*ino);
    }

    void Forget(ufuse::Ino ino, std::uint64_t nlookup) noexcept override {
        const std::lock_guard lock{mutex_};
        const auto found = nodes_.find(ino);
        if (found != nodes_.end()) {
            found->second.lookups -= std::min(nlookup, found->second.lookups);
            FreeIfUnused(ino);
        }
    }

    ufuse::Result<ufuse::Attr> GetAttr(const ufuse::Context&, ufuse::Ino ino, std::optional<ufuse::Fh>) override {
        const std::lock_guard lock{mutex_};
        if (!nodes_.contains(ino)) {
            return Error(ENOENT);
        }
        return MakeAttr(ino);
    }

    ufuse::Result<ufuse::Attr>
    SetAttr(const ufuse::Context&, ufuse::Ino ino, const ufuse::SetAttrRequest& changes, std::optional<ufuse::Fh>)
        override {
        const std::lock_guard lock{mutex_};
        const auto found = nodes_.find(ino);
        if (found == nodes_.end()) {
            return Error(ENOENT);
        }
        auto& node = found->second;
        const auto now = Now();
        if (changes.size) {
            if (*changes.size > kMaxFileSize) {
                return Error(EFBIG);
            }
            node.data.resize(static_cast<std::size_t>(*changes.size));
            node.mtime = now;
        }
        if (changes.mode) {
            node.mode = (node.mode & S_IFMT) | (*changes.mode & ~S_IFMT);
        }
        node.uid = changes.uid.value_or(node.uid);
        node.gid = changes.gid.value_or(node.gid);
        const auto time = [&](const ufuse::TimeChange& change) {
            const auto* given = std::get_if<timespec>(&change);
            return given ? *given : now;
        };
        if (changes.atime) {
            node.atime = time(*changes.atime);
        }
        if (changes.mtime) {
            node.mtime = time(*changes.mtime);
        }
        node.ctime = changes.ctime.value_or(now);
        return MakeAttr(ino);
    }

    ufuse::Result<std::string> ReadLink(const ufuse::Context&, ufuse::Ino ino) override {
        const std::lock_guard lock{mutex_};
        const auto found = nodes_.find(ino);
        if (found == nodes_.end() || !S_ISLNK(found->second.mode)) {
            return Error(EINVAL);
        }
        return found->second.data;
    }

    ufuse::Result<ufuse::OpenResult> Open(const ufuse::Context&, ufuse::Ino ino, int) override {
        const std::lock_guard lock{mutex_};
        if (!nodes_.contains(ino)) {
            return Error(ENOENT);
        }
        return ufuse::OpenResult{.fh = NewHandle()};
    }

    ufuse::Result<ufuse::CreateResult> Create(
        const ufuse::Context& context,
        ufuse::Ino parent,
        std::string_view name,
        mode_t mode,
        int
    ) override {
        const std::lock_guard lock{mutex_};
        auto node = MakeNode(S_IFREG | (mode & ~S_IFMT), context.uid, context.gid);
        node.slow = name.starts_with("slow-");
        node.hang = name.starts_with("hang-");
        node.fail_flush = name.starts_with("fail-flush");
        const auto entry = Add(parent, name, std::move(node));
        if (!entry) {
            return std::unexpected(entry.error());
        }
        return ufuse::CreateResult{*entry, {.fh = NewHandle()}};
    }

    ufuse::Result<ufuse::Buffer> Read(const ufuse::Context&, ufuse::Ino ino, ufuse::Fh, off_t offset, std::size_t size)
        override {
        const std::lock_guard lock{mutex_};
        const auto found = nodes_.find(ino);
        if (found == nodes_.end()) {
            return Error(ENOENT);
        }
        const std::string_view data = found->second.data;
        if (static_cast<std::size_t>(offset) >= data.size()) {
            return ufuse::Buffer{};
        }
        return ufuse::Buffer{data.substr(static_cast<std::size_t>(offset), size)};
    }

    ufuse::Result<std::size_t> Write(
        const ufuse::Context&,
        ufuse::Ino ino,
        ufuse::Fh,
        std::string_view data,
        off_t offset
    ) override {
        std::unique_lock lock{mutex_};
        auto found = nodes_.find(ino);
        if (found == nodes_.end()) {
            return Error(ENOENT);
        }
        const bool slow = found->second.slow;
        const bool hang = found->second.hang;
        if (slow || hang) {
            lock.unlock();
            Delay(hang ? std::chrono::milliseconds{24h} : 50ms);
            lock.lock();
            // The map may have changed during the sleep.
            found = nodes_.find(ino);
            if (found == nodes_.end()) {
                return Error(ENOENT);
            }
        }
        if (offset > kMaxFileSize - static_cast<off_t>(data.size())) {
            return Error(EFBIG);
        }
        auto& node = found->second;
        const auto start = static_cast<std::size_t>(offset);
        if (node.data.size() < start + data.size()) {
            node.data.resize(start + data.size());
        }
        node.data.replace(start, data.size(), data);
        node.mtime = node.ctime = Now();
        return data.size();
    }

    ufuse::Result<void> Flush(const ufuse::Context&, ufuse::Ino ino, ufuse::Fh) override {
        const std::lock_guard lock{mutex_};
        const auto found = nodes_.find(ino);
        if (found != nodes_.end() && found->second.fail_flush) {
            return Error(EIO);
        }
        return {};
    }

    // Nothing to do: the data is as durable as it gets.
    ufuse::Result<void> FSync(const ufuse::Context&, ufuse::Ino, ufuse::Fh, bool) override { return {}; }

    ufuse::Result<void> FSyncDir(const ufuse::Context&, ufuse::Ino, ufuse::Fh, bool) override { return {}; }

    void Release(const ufuse::Context&, ufuse::Ino, ufuse::Fh fh) noexcept override {
        const std::lock_guard lock{mutex_};
        handles_.erase(fh);
    }

    ufuse::Result<ufuse::Fh> OpenDir(const ufuse::Context&, ufuse::Ino) override {
        const std::lock_guard lock{mutex_};
        return NewHandle();
    }

    ufuse::Result<ufuse::DirPage> ReadDir(
        const ufuse::Context&,
        ufuse::Ino ino,
        ufuse::Fh fh,
        off_t offset,
        std::size_t size
    ) override {
        const std::lock_guard lock{mutex_};
        const auto handle = handles_.find(fh);
        const auto found = nodes_.find(ino);
        if (handle == handles_.end() || found == nodes_.end()) {
            return Error(EBADF);
        }
        // Offsets index a snapshot, so that removing entries during a listing, as rm -r does, skips none.
        auto& items = handle->second;
        if (offset == 0) {
            items = {{".", ino, S_IFDIR}, {"..", found->second.parent, S_IFDIR}};
            for (const auto& [name, child] : found->second.children) {
                items.push_back({name, child, nodes_.at(child).mode});
            }
        }
        ufuse::DirPage page{size};
        for (auto i = static_cast<std::size_t>(offset); i < items.size(); ++i) {
            if (!page.Add(items[i].name, items[i].ino, items[i].type, static_cast<off_t>(i + 1))) {
                break;
            }
        }
        return page;
    }

    void ReleaseDir(const ufuse::Context&, ufuse::Ino, ufuse::Fh fh) noexcept override {
        const std::lock_guard lock{mutex_};
        handles_.erase(fh);
    }

    ufuse::Result<ufuse::Entry> MkDir(
        const ufuse::Context& context,
        ufuse::Ino parent,
        std::string_view name,
        mode_t mode
    ) override {
        const std::lock_guard lock{mutex_};
        return Add(parent, name, MakeNode(S_IFDIR | (mode & ~S_IFMT), context.uid, context.gid));
    }

    ufuse::Result<ufuse::Entry> SymLink(
        const ufuse::Context& context,
        ufuse::Ino parent,
        std::string_view name,
        std::string_view target
    ) override {
        const std::lock_guard lock{mutex_};
        auto node = MakeNode(S_IFLNK | 0777, context.uid, context.gid);
        node.data = target;
        return Add(parent, name, std::move(node));
    }

    ufuse::Result<ufuse::Entry> Link(
        const ufuse::Context&,
        ufuse::Ino ino,
        ufuse::Ino new_parent,
        std::string_view new_name
    ) override {
        const std::lock_guard lock{mutex_};
        const auto found = nodes_.find(ino);
        const auto parent = nodes_.find(new_parent);
        if (found == nodes_.end() || parent == nodes_.end() || parent->second.nlink == 0) {
            return Error(ENOENT);
        }
        if (parent->second.children.contains(new_name)) {
            return Error(EEXIST);
        }
        parent->second.children.emplace(new_name, ino);
        Touch(parent->second);
        ++found->second.nlink;
        found->second.ctime = Now();
        return MakeEntry(ino);
    }

    ufuse::Result<void> Unlink(const ufuse::Context&, ufuse::Ino parent, std::string_view name) override {
        const std::lock_guard lock{mutex_};
        const auto ino = FindChild(parent, name);
        if (!ino) {
            return Error(ENOENT);
        }
        if (nodes_.at(*ino).IsDir()) {
            return Error(EISDIR);
        }
        Remove(parent, name);
        return {};
    }

    ufuse::Result<void> RmDir(const ufuse::Context&, ufuse::Ino parent, std::string_view name) override {
        const std::lock_guard lock{mutex_};
        const auto ino = FindChild(parent, name);
        if (!ino) {
            return Error(ENOENT);
        }
        const auto& node = nodes_.at(*ino);
        if (!node.IsDir()) {
            return Error(ENOTDIR);
        }
        if (!node.children.empty()) {
            return Error(ENOTEMPTY);
        }
        Remove(parent, name);
        return {};
    }

    // The kernel rejects moves of a directory into itself and between files and directories.
    ufuse::Result<void> Rename(
        const ufuse::Context&,
        ufuse::Ino parent,
        std::string_view name,
        ufuse::Ino new_parent,
        std::string_view new_name,
        unsigned flags
    ) override {
        const std::lock_guard lock{mutex_};
        const auto source = FindChild(parent, name);
        const auto target = FindChild(new_parent, new_name);
        if (!source || !nodes_.contains(new_parent)) {
            return Error(ENOENT);
        }
        if (flags == RENAME_EXCHANGE) {
            if (!target) {
                return Error(ENOENT);
            }
            Detach(parent, name);
            Detach(new_parent, new_name);
            Attach(parent, name, *target);
            Attach(new_parent, new_name, *source);
            return {};
        }
        if (flags != 0 && flags != RENAME_NOREPLACE) {
            return Error(EINVAL);
        }
        if (target) {
            if (flags == RENAME_NOREPLACE) {
                return Error(EEXIST);
            }
            if (*target == *source) {
                return {};
            }
            if (!nodes_.at(*target).children.empty()) {
                return Error(ENOTEMPTY);
            }
            Remove(new_parent, new_name);
        }
        Detach(parent, name);
        Attach(new_parent, new_name, *source);
        return {};
    }

    void PrintStats() const {
        const std::lock_guard lock{mutex_};
        std::fprintf(
            stderr,
            "memfs: inodes=%zu opened=%zu unreleased=%zu max_writing=%zu\n",
            nodes_.size(),
            opened_,
            handles_.size(),
            max_writing_
        );
    }

private:
    static Node MakeNode(mode_t mode, uid_t uid, gid_t gid) {
        Node node;
        node.mode = mode;
        node.uid = uid;
        node.gid = gid;
        node.atime = node.mtime = node.ctime = Now();
        return node;
    }

    static void Touch(Node& directory) { directory.mtime = directory.ctime = Now(); }

    /// Stands for a slow backend. Cancelled by an interrupt, and then the write fails.
    void Delay(std::chrono::milliseconds duration) {
        {
            const std::lock_guard lock{mutex_};
            max_writing_ = std::max(max_writing_, ++writing_);
        }
        engine::InterruptibleSleepFor(duration);
        {
            const std::lock_guard lock{mutex_};
            --writing_;
        }
        if (engine::current_task::ShouldCancel()) {
            throw std::runtime_error("write cancelled");
        }
    }

    // Everything below needs the mutex.

    std::optional<ufuse::Ino> FindChild(ufuse::Ino parent, std::string_view name) const {
        const auto directory = nodes_.find(parent);
        if (directory == nodes_.end()) {
            return std::nullopt;
        }
        const auto child = directory->second.children.find(name);
        if (child == directory->second.children.end()) {
            return std::nullopt;
        }
        return child->second;
    }

    ufuse::Result<ufuse::Entry> Add(ufuse::Ino parent, std::string_view name, Node node) {
        const auto directory = nodes_.find(parent);
        // A removed directory that something still holds open takes no new entries.
        if (directory == nodes_.end() || directory->second.nlink == 0) {
            return Error(ENOENT);
        }
        if (directory->second.children.contains(name)) {
            return Error(EEXIST);
        }
        const ufuse::Ino ino{next_ino_++};
        // A directory's own "." counts as a link.
        node.nlink = node.IsDir() ? 1 : 0;
        nodes_.emplace(ino, std::move(node));
        Attach(parent, name, ino);
        return MakeEntry(ino);
    }

    /// Adds the name. The child gains the link, and its parent one for a subdirectory's "..".
    void Attach(ufuse::Ino parent, std::string_view name, ufuse::Ino ino) {
        auto& directory = nodes_.at(parent);
        auto& node = nodes_.at(ino);
        directory.children.emplace(name, ino);
        Touch(directory);
        ++node.nlink;
        node.ctime = Now();
        if (node.IsDir()) {
            node.parent = parent;
            ++directory.nlink;
        }
    }

    /// The reverse of Attach. The node stays, even without links.
    void Detach(ufuse::Ino parent, std::string_view name) {
        auto& directory = nodes_.at(parent);
        const auto child = directory.children.find(name);
        auto& node = nodes_.at(child->second);
        directory.children.erase(child);
        Touch(directory);
        --node.nlink;
        node.ctime = Now();
        if (node.IsDir()) {
            --directory.nlink;
        }
    }

    /// Detaches a file or an empty directory for good.
    void Remove(ufuse::Ino parent, std::string_view name) {
        const auto ino = *FindChild(parent, name);
        Detach(parent, name);
        auto& node = nodes_.at(ino);
        if (node.IsDir()) {
            node.nlink = 0;
        }
        FreeIfUnused(ino);
    }

    void FreeIfUnused(ufuse::Ino ino) {
        const auto found = nodes_.find(ino);
        if (ino != ufuse::kRootIno && found->second.nlink == 0 && found->second.lookups == 0) {
            nodes_.erase(found);
        }
    }

    ufuse::Attr MakeAttr(ufuse::Ino ino) const {
        const auto& node = nodes_.at(ino);
        ufuse::Attr attr;
        attr.timeout = cache_timeout_;
        attr.st.st_ino = static_cast<ino_t>(ino);
        attr.st.st_mode = node.mode;
        attr.st.st_nlink = node.nlink;
        attr.st.st_uid = node.uid;
        attr.st.st_gid = node.gid;
        attr.st.st_size = static_cast<off_t>(node.data.size());
        attr.st.st_blocks = (attr.st.st_size + 511) / 512;
        attr.st.st_atim = node.atime;
        attr.st.st_mtim = node.mtime;
        attr.st.st_ctim = node.ctime;
        return attr;
    }

    /// An entry for a reply, which adds a kernel reference.
    ufuse::Entry MakeEntry(ufuse::Ino ino) {
        ++nodes_.at(ino).lookups;
        return ufuse::Entry{ino, 0, MakeAttr(ino), cache_timeout_};
    }

    ufuse::Fh NewHandle() {
        const ufuse::Fh fh{++opened_};
        handles_.emplace(fh, std::vector<DirItem>{});
        return fh;
    }

    const std::chrono::milliseconds cache_timeout_;
    mutable std::mutex mutex_;
    std::unordered_map<ufuse::Ino, Node> nodes_;
    std::uint64_t next_ino_ = static_cast<std::uint64_t>(ufuse::kRootIno) + 1;
    /// Open handles, with the listing of a directory handle.
    std::unordered_map<ufuse::Fh, std::vector<DirItem>> handles_;
    std::size_t opened_ = 0;
    std::size_t writing_ = 0;
    std::size_t max_writing_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    example::Options defaults;
    defaults.session.read_only = false;
    return example::Main<MemFs>("ufuse-memfs", argc, argv, std::move(defaults));
}
