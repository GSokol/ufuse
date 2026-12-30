// A small read-only filesystem, and the daemon the mount tests run against.
//
//   /hello      static content
//   /slow/NAME  "NAME\n" after 100 ms
//   /hang       never answers: ends only by interrupt, request deadline or shutdown
//   /throw      the handler throws
//   /hide-hello, /hide-slow
//               never exist, but looking one up removes hello or slow/

#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>

#include <userver/engine/sleep.hpp>
#include <userver/engine/task/cancel.hpp>
#include <userver/engine/task/current_task.hpp>
#include <userver/logging/log.hpp>

#include <ufuse/file_system_base.hpp>
#include <ufuse/inode_table.hpp>

#include "../common/daemon.hpp"

namespace {

namespace engine = userver::engine;
using namespace std::chrono_literals;

constexpr std::string_view kHelloData = "Hello World!\n";
constexpr std::string_view kSlowPrefix = "slow/";
// What libfuse's high-level library reports for entries whose number it does not know.
constexpr ufuse::Ino kUnknownIno{0xffffffff};

std::unexpected<ufuse::Errno> Error(int value) { return std::unexpected(ufuse::Errno{value}); }

/// What the handlers did under concurrency, printed on exit for the mount tests.
struct Stats {
    std::atomic<std::size_t> suspensions{0};
    std::atomic<std::size_t> running{0};
    std::atomic<std::size_t> max_running{0};
    std::atomic<std::size_t> migrations{0};
};

/// Inodes are keyed by path relative to the root.
class HelloFs final : public ufuse::FileSystemBase {
public:
    explicit HelloFs(std::chrono::milliseconds entry_timeout) : entry_timeout_(entry_timeout) {}

    ufuse::Result<ufuse::Entry> Lookup(const ufuse::Context&, ufuse::Ino parent, std::string_view name) override {
        std::string key;
        if (parent == ufuse::kRootIno) {
            hello_hidden_ = hello_hidden_ || name == "hide-hello";
            slow_hidden_ = slow_hidden_ || name == "hide-slow";
            const bool exists =
                (name == "hello" && !hello_hidden_) || (name == "slow" && !slow_hidden_) || name == "hang" ||
                name == "throw";
            if (!exists) {
                return Error(ENOENT);
            }
            key = name;
        } else if (inodes_.Find(parent) == "slow") {
            SleepCounted(1ms);
            // `name` points into the request buffer and is read after the suspension on purpose.
            key = std::string{kSlowPrefix}.append(name);
        } else {
            return Error(ENOENT);
        }
        const auto ino = inodes_.Ref(key);
        return ufuse::Entry{ino, 0, MakeAttr(ino, key), entry_timeout_};
    }

    void Forget(ufuse::Ino ino, std::uint64_t nlookup) noexcept override { inodes_.Forget(ino, nlookup); }

    ufuse::Result<ufuse::Attr> GetAttr(const ufuse::Context&, ufuse::Ino ino, std::optional<ufuse::Fh>) override {
        if (ino == ufuse::kRootIno) {
            return MakeAttr(ino, "");
        }
        const auto key = inodes_.Find(ino);
        if (!key) {
            return Error(ENOENT);
        }
        return MakeAttr(ino, *key);
    }

    ufuse::Result<ufuse::OpenResult> Open(const ufuse::Context&, ufuse::Ino ino, int) override {
        // direct_io, or the page cache would end reads at the reported size of 0.
        return ufuse::OpenResult{.fh = NewHandle(), .direct_io = inodes_.Find(ino) != "hello"};
    }

    void Release(const ufuse::Context&, ufuse::Ino, ufuse::Fh fh) noexcept override { DropHandle(fh); }

    ufuse::Result<ufuse::Buffer> Read(
        const ufuse::Context&,
        ufuse::Ino ino,
        ufuse::Fh fh,
        off_t offset,
        std::size_t size
    ) override {
        if (!IsOpen(fh)) {
            return Error(EBADF);
        }
        const auto key = inodes_.Find(ino);
        if (!key) {
            return Error(ENOENT);
        }
        if (*key == "hello") {
            return Slice(kHelloData, offset, size);
        }
        if (key->starts_with(kSlowPrefix)) {
            if (offset == 0) {
                SleepCounted(100ms);  // stands for a backend call that runs to completion
            }
            return Slice(key->substr(kSlowPrefix.size()) + "\n", offset, size);
        }
        if (*key == "hang") {
            engine::InterruptibleSleepFor(24h);
            const std::string reason{ToString(engine::current_task::CancellationReason())};
            LOG_WARNING() << "hang cancelled: " << reason;
            throw std::runtime_error(reason);
        }
        throw std::runtime_error("this file always fails");
    }

    ufuse::Result<ufuse::Fh> OpenDir(const ufuse::Context&, ufuse::Ino) override { return NewHandle(); }

    void ReleaseDir(const ufuse::Context&, ufuse::Ino, ufuse::Fh fh) noexcept override { DropHandle(fh); }

    ufuse::Result<ufuse::DirPage> ReadDir(
        const ufuse::Context&,
        ufuse::Ino ino,
        ufuse::Fh,
        off_t offset,
        std::size_t size
    ) override {
        struct Item {
            std::string_view name;
            mode_t type;
        };
        static constexpr Item kRoot[] = {
            {".", S_IFDIR},
            {"..", S_IFDIR},
            {"hello", S_IFREG},
            {"slow", S_IFDIR},
            {"hang", S_IFREG},
            {"throw", S_IFREG},
        };
        // The files in slow/ are not listed, because every name exists.
        const std::size_t count = ino == ufuse::kRootIno ? std::size(kRoot) : 2;
        ufuse::DirPage page{size};
        for (auto i = static_cast<std::size_t>(offset); i < count; ++i) {
            if (!page.Add(kRoot[i].name, kUnknownIno, kRoot[i].type, static_cast<off_t>(i + 1))) {
                break;
            }
        }
        return page;
    }

    void PrintStats() const {
        std::fprintf(
            stderr,
            "hello: suspensions=%zu max_running=%zu migrations=%zu\n",
            stats_.suspensions.load(),
            stats_.max_running.load(),
            stats_.migrations.load()
        );
        const std::lock_guard lock{handles_mutex_};
        std::fprintf(stderr, "hello: inodes=%zu opened=%zu unreleased=%zu\n", inodes_.Size(), opened_, handles_.size());
    }

private:
    // The mutex is never held across a suspension.
    ufuse::Fh NewHandle() {
        const std::lock_guard lock{handles_mutex_};
        handles_.insert(++opened_);
        return ufuse::Fh{opened_};
    }

    bool IsOpen(ufuse::Fh fh) const {
        const std::lock_guard lock{handles_mutex_};
        return handles_.contains(static_cast<std::uint64_t>(fh));
    }

    void DropHandle(ufuse::Fh fh) noexcept {
        const std::lock_guard lock{handles_mutex_};
        handles_.erase(static_cast<std::uint64_t>(fh));
    }

    // A raw syscall, because the compiler may cache the thread id across the suspension.
    void SleepCounted(std::chrono::milliseconds duration) {
        const auto running = ++stats_.running;
        auto max = stats_.max_running.load();
        while (running > max && !stats_.max_running.compare_exchange_weak(max, running)) {
        }
        const auto before = ::syscall(SYS_gettid);
        engine::SleepFor(duration);
        ++stats_.suspensions;
        if (::syscall(SYS_gettid) != before) {
            ++stats_.migrations;
        }
        --stats_.running;
    }

    static ufuse::Attr MakeAttr(ufuse::Ino ino, std::string_view key) {
        ufuse::Attr attr;
        attr.timeout = 1s;
        attr.st.st_ino = static_cast<ino_t>(ino);
        if (key.empty() || key == "slow") {
            attr.st.st_mode = S_IFDIR | 0755;
            attr.st.st_nlink = 2;
        } else {
            attr.st.st_mode = S_IFREG | 0444;
            attr.st.st_nlink = 1;
            attr.st.st_size = key == "hello" ? kHelloData.size() : 0;
        }
        return attr;
    }

    static ufuse::Buffer Slice(std::string_view data, off_t offset, std::size_t size) {
        if (static_cast<std::size_t>(offset) >= data.size()) {
            return {};
        }
        return ufuse::Buffer{data.substr(static_cast<std::size_t>(offset), size)};
    }

    const std::chrono::milliseconds entry_timeout_;
    std::atomic<bool> hello_hidden_{false};
    std::atomic<bool> slow_hidden_{false};
    ufuse::InodeTable inodes_;
    Stats stats_;
    mutable std::mutex handles_mutex_;
    std::unordered_set<std::uint64_t> handles_;
    std::size_t opened_ = 0;
};

}  // namespace

int main(int argc, char** argv) { return example::Main<HelloFs>("ufuse-hello", argc, argv); }
