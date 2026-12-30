# ufuse

A [userver](https://userver.tech) library that serves a Linux FUSE filesystem, with each request handled by its own
coroutine, on top of libfuse's low-level API. Handlers read like blocking code and suspend instead of holding a thread.

Early development. File and directory operations work, both reading and changing. There is no userver component or
metrics yet, and no xattrs, locks, mknod or fallocate.

## Using it

Subclass `ufuse::FileSystemBase`, override the operations you support and serve it with `ufuse::Session`;
[`examples/hello`](examples/hello/main.cpp) is a complete read-only program,
[`examples/memfs`](examples/memfs/main.cpp) a read-write one.

Whoever starts the userver engine **must disable its default ev loop**:

```cpp
userver::engine::TaskProcessorPoolsConfig pools;
pools.ev_default_loop_disabled = true;
userver::engine::RunStandalone(threads, pools, [&] { /* Session */ });
```

libfuse starts `fusermount3` itself, and the default loop catches every child process of the program: debug builds
abort and other builds log errors. Without that loop, userver's `subprocess::ProcessStarter` cannot be used in the same
process. Component-based services cannot disable it, so they are not supported yet.

Behaviour worth knowing:

- `Session::Stop` fails queued requests with `EIO`, cancels running handlers and waits for them. A handler that ignores
  cancellation delays it; there is no grace period yet.
- When `max_pending` requests are queued, no more are read, so interrupts wait too until a slot frees.
- `Forget` runs on the reader and must not suspend.
- Sessions are read-only unless `SessionConfig::read_only` is false.
- `Flush` runs on every `close()` and can report an error to the caller; `Release` cannot.
- `Session::Stop` can leave handles unreleased, so do not commit data only in `Release`.
- A filesystem without `FSync` or `FSyncDir` makes `fsync()` succeed without doing anything.
- `open()` with `O_TRUNC` arrives as `SetAttr` with a size of 0.
- Code in the daemon must not access its own mountpoint.

## Development

Requires Docker with Compose and `/dev/fuse` on the host. userver 3.3 and libfuse 3.18 are provided by the
dev container; the first build downloads and compiles userver.

```sh
make build        # build the library, the example and unit tests
make test         # run unit tests
make mount-test   # run tests against a real kernel mount
make format-check # check formatting; `make format` fixes it
make shell        # shell inside the container
```

Run the example inside `make shell`:

```sh
mkdir /tmp/mnt
/home/dev/build/debug/examples/hello/ufuse-hello /tmp/mnt &
cat /tmp/mnt/hello /tmp/mnt/slow/anything
kill %1
```

`ufuse-memfs`, in `examples/memfs`, takes the same arguments and keeps files in memory.

Presets: `debug` (default, ASan and UBSan), `release`, `tsan`, `clang-debug`, e.g. `make test PRESET=tsan`.
`tsan` builds with Clang, because userver does not detect TSan under GCC 13; it cannot test coroutines moving between
threads, because userver pins them there.
The container disables userver's coroutine stack usage monitor, which needs `userfaultfd`.
