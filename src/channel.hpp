#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include <userver/engine/io/poller.hpp>

struct fuse_session;

namespace ufuse::impl {

/// One request as read from /dev/fuse. Owns the malloc'd memory, which handler arguments point into.
class RequestBuffer {
public:
    RequestBuffer() noexcept = default;
    RequestBuffer(void* data, std::size_t size) noexcept : data_(data), size_(size) {}
    RequestBuffer(RequestBuffer&& other) noexcept;
    RequestBuffer& operator=(RequestBuffer&& other) noexcept;
    ~RequestBuffer();

    void* Data() const noexcept { return data_; }
    std::size_t Size() const noexcept { return size_; }

    /// The kernel's operation code and request id, 0 if the buffer is too short to have a header.
    std::uint32_t Opcode() const noexcept;
    std::uint64_t Unique() const noexcept;

private:
    void* data_ = nullptr;
    std::size_t size_ = 0;
};

/// Reads requests from a mounted session, whose descriptor must be non-blocking. For one reader coroutine.
class Channel {
public:
    explicit Channel(fuse_session* session);
    ~Channel();

    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    /// The next request. Suspends only when the kernel has none. Empty when the filesystem was unmounted or the
    /// current task is cancelled.
    std::optional<RequestBuffer> Receive();

    /// Replies with `error` to a request that will not be processed.
    void Reject(const RequestBuffer& request, int error) noexcept;

private:
    void WaitForData();

    fuse_session* const session_;
    const int fd_;
    // libfuse's receive buffer, kept while there is nothing to read.
    void* scratch_ = nullptr;
    userver::engine::io::Poller poller_;
};

}  // namespace ufuse::impl
