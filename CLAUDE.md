# ufuse

See [README.md](README.md) for what the library does and how to build it. All builds and tools run in the dev
container, through `make`.

## Before committing

All of these must pass:

```sh
make format-check   # `make format` fixes what it reports
make test           # unit tests
make mount-test     # tests against a real kernel mount
```

Format with the container's clang-format (the `make` targets), not the host's: other versions disagree.

For changes to concurrency, shutdown or object lifetimes, also run `make test mount-test PRESET=tsan`.
