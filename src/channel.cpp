#include "channel.hpp"

#include <linux/fuse.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <fuse_lowlevel.h>

#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>
#include <userver/utils/strerror.hpp>

namespace ufuse::impl {

namespace {

fuse_in_header Header(const RequestBuffer& request) noexcept {
    fuse_in_header header{};
    if (request.Size() >= sizeof(header)) {
        std::memcpy(&header, request.Data(), sizeof(header));
    }
    return header;
}

}  // namespace

RequestBuffer::RequestBuffer(RequestBuffer&& other) noexcept
    : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)) {}

RequestBuffer& RequestBuffer::operator=(RequestBuffer&& other) noexcept {
    RequestBuffer moved{std::move(other)};
    std::swap(data_, moved.data_);
    std::swap(size_, moved.size_);
    return *this;
}

RequestBuffer::~RequestBuffer() { std::free(data_); }

std::uint32_t RequestBuffer::Opcode() const noexcept { return Header(*this).opcode; }

std::uint64_t RequestBuffer::Unique() const noexcept { return Header(*this).unique; }

Channel::Channel(fuse_session* session) : session_(session), fd_(fuse_session_fd(session)) {}

Channel::~Channel() {
    poller_.Remove(fd_);
    std::free(scratch_);
}

std::optional<RequestBuffer> Channel::Receive() {
    while (!userver::engine::current_task::ShouldCancel() && !fuse_session_exited(session_)) {
        fuse_buf buffer{};
        buffer.mem = scratch_;
        const int result = fuse_session_receive_buf(session_, &buffer);
        scratch_ = buffer.mem;
        if (result > 0) {
            scratch_ = nullptr;
            return RequestBuffer{buffer.mem, static_cast<std::size_t>(result)};
        }
        if (result == -EAGAIN) {
            WaitForData();
        } else if (result < 0 && result != -EINTR) {
            LOG_ERROR() << "reading from /dev/fuse failed: " << userver::utils::strerror(-result);
            break;
        }
        // 0 means unmounted, which the loop condition sees.
    }
    return std::nullopt;
}

void Channel::Reject(const RequestBuffer& request, int error) noexcept {
    const fuse_out_header reply{sizeof(fuse_out_header), -error, request.Unique()};
    // Fails if the kernel already dropped the request or the filesystem is unmounted: nothing to do then.
    [[maybe_unused]] const auto written = ::write(fd_, &reply, sizeof(reply));
}

void Channel::WaitForData() {
    poller_.Add(fd_, userver::engine::io::Poller::Event::kRead);  // one-shot: re-armed every time
    userver::engine::io::Poller::Event event;
    [[maybe_unused]] const auto status = poller_.NextEvent(event, userver::engine::Deadline{});
}

}  // namespace ufuse::impl
