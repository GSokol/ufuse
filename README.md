# ufuse

A userver module that serves a Linux FUSE filesystem, with each request handled by a userver coroutine.
Early development: only the build scaffolding exists.

## Development

Requires Docker with Compose and `/dev/fuse` on the host. userver 3.3 and libfuse 3.18 are provided by the
dev container; the first build downloads and compiles userver.

```sh
make build        # build the library and unit tests
make test         # run unit tests
make mount-test   # run tests against a real kernel mount
make shell        # shell inside the container
```

Presets: `debug` (default, ASan and UBSan), `release`, `tsan`, `clang-debug`, e.g. `make test PRESET=tsan`.
`tsan` builds with Clang, because userver does not detect TSan under GCC 13.
The container disables userver's coroutine stack usage monitor, which needs `userfaultfd`.
