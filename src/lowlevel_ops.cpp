#include "lowlevel_ops.hpp"

#include <algorithm>
#include <cerrno>

#include <userver/engine/task/cancel.hpp>
#include <userver/logging/log.hpp>

#include "reply.hpp"
#include "set_attr.hpp"

namespace ufuse::impl {

namespace {

namespace engine = userver::engine;

OpsContext& Ops(fuse_req_t req) { return *static_cast<OpsContext*>(fuse_req_userdata(req)); }

struct RequestState {
    engine::TaskCancellationToken token;
    std::atomic<bool> interrupted{false};
};

// Called with libfuse's request lock held, usually on the reader: only flags and wakes the handler.
void OnInterrupt(fuse_req_t, void* data) {
    auto& state = *static_cast<RequestState*>(data);
    state.interrupted = true;
    state.token.RequestCancel();
}

/// Runs `handler`, then `reply` with its value, or sends its error. A handler without a value needs no `reply`.
template <typename Handler, typename Reply>
void Handle(fuse_req_t req, std::string_view operation, Handler&& handler, Reply&& reply) {
    auto& ops = Ops(req);
    const auto* caller = fuse_req_ctx(req);
    const Context context{ops.next_request_id++, caller->uid, caller->gid, caller->pid};

    RequestState state{engine::current_task::GetCancellationToken()};
    fuse_req_interrupt_func(req, &OnInterrupt, &state);  // calls it at once if already interrupted
    const auto result = Invoke(operation, state.interrupted, [&] { return handler(ops.fs, context); });
    // Before replying, which frees the request. No callback is running once this returns.
    fuse_req_interrupt_func(req, nullptr, nullptr);

    if (!result) {
        fuse_reply_err(req, result.error().value);
    } else if constexpr (std::is_void_v<typename std::remove_cvref_t<decltype(result)>::value_type>) {
        reply();
    } else {
        reply(ops.fs, context, *result);
    }
}

/// For operations that succeed without data.
auto ReplyOk(fuse_req_t req) {
    return [req] { fuse_reply_err(req, 0); };
}

fuse_entry_param ToEntryParam(const Entry& entry) {
    fuse_entry_param param{};
    param.ino = static_cast<fuse_ino_t>(entry.ino);
    param.generation = entry.generation;
    param.attr = entry.attr.st;
    param.attr_timeout = entry.attr.timeout.count();
    param.entry_timeout = entry.entry_timeout.count();
    return param;
}

auto ReplyEntry(fuse_req_t req) {
    return [req](FileSystemBase& fs, const Context&, const Entry& entry) {
        const auto param = ToEntryParam(entry);
        // The kernel dropped the request, so it holds no reference.
        if (fuse_reply_entry(req, &param) == -ENOENT && param.ino != 0) {
            fs.Forget(entry.ino, 1);
        }
    };
}

auto ReplyAttr(fuse_req_t req) {
    return [req](FileSystemBase&, const Context&, const Attr& attr) {
        fuse_reply_attr(req, &attr.st, attr.timeout.count());
    };
}

void SetOpenResult(fuse_file_info& info, const OpenResult& opened) {
    info.fh = static_cast<std::uint64_t>(opened.fh);
    info.direct_io = opened.direct_io;
    info.keep_cache = opened.keep_cache;
}

Ino ToIno(fuse_ino_t ino) { return Ino{ino}; }

Fh ToFh(const fuse_file_info* info) { return Fh{info->fh}; }

void Init(void* userdata, fuse_conn_info* conn) {
    const auto& ops = *static_cast<OpsContext*>(userdata);
    // libfuse does not turn this on: without it the kernel sends one lookup or readdir per directory at a time.
    fuse_set_feature_flag(conn, FUSE_CAP_PARALLEL_DIROPS);
    // FUSE over io_uring would call the operations on libfuse's own threads, outside any coroutine. libfuse offers it
    // by default and turns it on with the environment variable FUSE_URING_ENABLE.
    fuse_unset_feature_flag(conn, FUSE_CAP_OVER_IO_URING);
    // libfuse's splice pipe is per thread, which coroutines sharing a thread could corrupt.
    fuse_unset_feature_flag(conn, FUSE_CAP_SPLICE_READ);
    fuse_unset_feature_flag(conn, FUSE_CAP_SPLICE_WRITE);
    fuse_unset_feature_flag(conn, FUSE_CAP_SPLICE_MOVE);
    // open(2) with O_TRUNC then truncates through SetAttr, so filesystems have one way to truncate.
    fuse_unset_feature_flag(conn, FUSE_CAP_ATOMIC_O_TRUNC);
    // Sets the size of request buffers. libfuse caps a value above the current buffer size.
    conn->max_write = static_cast<unsigned>(std::min<std::size_t>(conn->max_write, ops.max_write));
    conn->max_background = ops.max_background;
}

void Lookup(fuse_req_t req, fuse_ino_t parent, const char* name) {
    Handle(
        req,
        "lookup",
        [&](FileSystemBase& fs, const Context& context) { return fs.Lookup(context, ToIno(parent), name); },
        ReplyEntry(req)
    );
}

void Forget(fuse_req_t req, fuse_ino_t ino, std::uint64_t nlookup) {
    Ops(req).fs.Forget(ToIno(ino), nlookup);
    fuse_reply_none(req);
}

void ForgetMulti(fuse_req_t req, std::size_t count, fuse_forget_data* forgets) {
    for (std::size_t i = 0; i < count; ++i) {
        Ops(req).fs.Forget(ToIno(forgets[i].ino), forgets[i].nlookup);
    }
    fuse_reply_none(req);
}

void GetAttr(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    const auto fh = info ? std::optional{ToFh(info)} : std::nullopt;
    Handle(
        req,
        "getattr",
        [&](FileSystemBase& fs, const Context& context) { return fs.GetAttr(context, ToIno(ino), fh); },
        ReplyAttr(req)
    );
}

void SetAttr(fuse_req_t req, fuse_ino_t ino, struct stat* attr, int to_set, fuse_file_info* info) {
    const auto fh = info ? std::optional{ToFh(info)} : std::nullopt;
    const auto changes = MakeSetAttrRequest(*attr, to_set);
    Handle(
        req,
        "setattr",
        [&](FileSystemBase& fs, const Context& context) { return fs.SetAttr(context, ToIno(ino), changes, fh); },
        ReplyAttr(req)
    );
}

void ReadLink(fuse_req_t req, fuse_ino_t ino) {
    Handle(
        req,
        "readlink",
        [&](FileSystemBase& fs, const Context& context) { return fs.ReadLink(context, ToIno(ino)); },
        [req](FileSystemBase&, const Context&, const std::string& target) { fuse_reply_readlink(req, target.c_str()); }
    );
}

void StatFs(fuse_req_t req, fuse_ino_t ino) {
    Handle(
        req,
        "statfs",
        [&](FileSystemBase& fs, const Context& context) { return fs.StatFs(context, ToIno(ino)); },
        [req](FileSystemBase&, const Context&, const struct statvfs& stats) { fuse_reply_statfs(req, &stats); }
    );
}

void Open(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    Handle(
        req,
        "open",
        [&](FileSystemBase& fs, const Context& context) { return fs.Open(context, ToIno(ino), info->flags); },
        [&](FileSystemBase& fs, const Context& context, const OpenResult& opened) {
            SetOpenResult(*info, opened);
            // The kernel dropped the request, so it will not release the handle.
            if (fuse_reply_open(req, info) == -ENOENT) {
                fs.Release(context, ToIno(ino), opened.fh);
            }
        }
    );
}

void Read(fuse_req_t req, fuse_ino_t ino, std::size_t size, off_t offset, fuse_file_info* info) {
    Handle(
        req,
        "read",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.Read(context, ToIno(ino), ToFh(info), offset, size);
        },
        [&](FileSystemBase&, const Context&, const Buffer& data) {
            fuse_reply_buf(req, data.data(), std::min(data.size(), size));
        }
    );
}

void Release(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    const auto* caller = fuse_req_ctx(req);
    auto& ops = Ops(req);
    ops.fs.Release({ops.next_request_id++, caller->uid, caller->gid, caller->pid}, ToIno(ino), ToFh(info));
    fuse_reply_err(req, 0);
}

void OpenDir(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    Handle(
        req,
        "opendir",
        [&](FileSystemBase& fs, const Context& context) { return fs.OpenDir(context, ToIno(ino)); },
        [&](FileSystemBase& fs, const Context& context, Fh fh) {
            info->fh = static_cast<std::uint64_t>(fh);
            if (fuse_reply_open(req, info) == -ENOENT) {
                fs.ReleaseDir(context, ToIno(ino), fh);
            }
        }
    );
}

void ReadDir(fuse_req_t req, fuse_ino_t ino, std::size_t size, off_t offset, fuse_file_info* info) {
    Handle(
        req,
        "readdir",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.ReadDir(context, ToIno(ino), ToFh(info), offset, size);
        },
        [&](FileSystemBase&, const Context&, const DirPage& page) {
            const auto data = page.Data();
            if (data.size() > size) {
                // Cutting it would split an entry.
                LOG_ERROR() << "fuse readdir handler returned a page larger than the requested " << size << " bytes";
                fuse_reply_err(req, EIO);
                return;
            }
            fuse_reply_buf(req, data.data(), data.size());
        }
    );
}

void ReleaseDir(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    const auto* caller = fuse_req_ctx(req);
    auto& ops = Ops(req);
    ops.fs.ReleaseDir({ops.next_request_id++, caller->uid, caller->gid, caller->pid}, ToIno(ino), ToFh(info));
    fuse_reply_err(req, 0);
}

void Create(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode, fuse_file_info* info) {
    Handle(
        req,
        "create",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.Create(context, ToIno(parent), name, mode, info->flags);
        },
        [&](FileSystemBase& fs, const Context& context, const CreateResult& created) {
            const auto param = ToEntryParam(created.entry);
            SetOpenResult(*info, created.open);
            // The kernel dropped the request, so it will neither release the handle nor forget the inode.
            if (fuse_reply_create(req, &param, info) == -ENOENT) {
                fs.Release(context, created.entry.ino, created.open.fh);
                fs.Forget(created.entry.ino, 1);
            }
        }
    );
}

// write rather than write_buf, so that libfuse hands over the request buffer without copying.
void Write(fuse_req_t req, fuse_ino_t ino, const char* data, std::size_t size, off_t offset, fuse_file_info* info) {
    Handle(
        req,
        "write",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.Write(context, ToIno(ino), ToFh(info), std::string_view{data, size}, offset);
        },
        [&](FileSystemBase&, const Context&, std::size_t written) {
            if (written > size) {
                LOG_ERROR() << "fuse write handler reported " << written << " bytes of " << size;
                fuse_reply_err(req, EIO);
                return;
            }
            fuse_reply_write(req, written);
        }
    );
}

void Flush(fuse_req_t req, fuse_ino_t ino, fuse_file_info* info) {
    Handle(
        req,
        "flush",
        [&](FileSystemBase& fs, const Context& context) { return fs.Flush(context, ToIno(ino), ToFh(info)); },
        ReplyOk(req)
    );
}

void FSync(fuse_req_t req, fuse_ino_t ino, int data_only, fuse_file_info* info) {
    Handle(
        req,
        "fsync",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.FSync(context, ToIno(ino), ToFh(info), data_only != 0);
        },
        ReplyOk(req)
    );
}

void FSyncDir(fuse_req_t req, fuse_ino_t ino, int data_only, fuse_file_info* info) {
    Handle(
        req,
        "fsyncdir",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.FSyncDir(context, ToIno(ino), ToFh(info), data_only != 0);
        },
        ReplyOk(req)
    );
}

void MkDir(fuse_req_t req, fuse_ino_t parent, const char* name, mode_t mode) {
    Handle(
        req,
        "mkdir",
        [&](FileSystemBase& fs, const Context& context) { return fs.MkDir(context, ToIno(parent), name, mode); },
        ReplyEntry(req)
    );
}

void SymLink(fuse_req_t req, const char* target, fuse_ino_t parent, const char* name) {
    Handle(
        req,
        "symlink",
        [&](FileSystemBase& fs, const Context& context) { return fs.SymLink(context, ToIno(parent), name, target); },
        ReplyEntry(req)
    );
}

void Link(fuse_req_t req, fuse_ino_t ino, fuse_ino_t new_parent, const char* new_name) {
    Handle(
        req,
        "link",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.Link(context, ToIno(ino), ToIno(new_parent), new_name);
        },
        ReplyEntry(req)
    );
}

void Unlink(fuse_req_t req, fuse_ino_t parent, const char* name) {
    Handle(
        req,
        "unlink",
        [&](FileSystemBase& fs, const Context& context) { return fs.Unlink(context, ToIno(parent), name); },
        ReplyOk(req)
    );
}

void RmDir(fuse_req_t req, fuse_ino_t parent, const char* name) {
    Handle(
        req,
        "rmdir",
        [&](FileSystemBase& fs, const Context& context) { return fs.RmDir(context, ToIno(parent), name); },
        ReplyOk(req)
    );
}

void Rename(
    fuse_req_t req,
    fuse_ino_t parent,
    const char* name,
    fuse_ino_t new_parent,
    const char* new_name,
    unsigned flags
) {
    Handle(
        req,
        "rename",
        [&](FileSystemBase& fs, const Context& context) {
            return fs.Rename(context, ToIno(parent), name, ToIno(new_parent), new_name, flags);
        },
        ReplyOk(req)
    );
}

fuse_lowlevel_ops MakeOps() noexcept {
    fuse_lowlevel_ops ops{};
    ops.init = &Init;
    ops.lookup = &Lookup;
    ops.forget = &Forget;
    ops.forget_multi = &ForgetMulti;
    ops.getattr = &GetAttr;
    ops.readlink = &ReadLink;
    ops.statfs = &StatFs;
    ops.open = &Open;
    ops.read = &Read;
    ops.release = &Release;
    ops.opendir = &OpenDir;
    ops.readdir = &ReadDir;
    ops.releasedir = &ReleaseDir;
    ops.setattr = &SetAttr;
    ops.create = &Create;
    ops.write = &Write;
    ops.flush = &Flush;
    ops.fsync = &FSync;
    ops.fsyncdir = &FSyncDir;
    ops.mkdir = &MkDir;
    ops.symlink = &SymLink;
    ops.link = &Link;
    ops.unlink = &Unlink;
    ops.rmdir = &RmDir;
    ops.rename = &Rename;
    return ops;
}

}  // namespace

const fuse_lowlevel_ops& LowlevelOps() noexcept {
    static const fuse_lowlevel_ops ops = MakeOps();
    return ops;
}

}  // namespace ufuse::impl
