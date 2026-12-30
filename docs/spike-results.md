# Milestone 1 spike results

The spike (`spike/main.cpp`) is one reader coroutine that reads `/dev/fuse` and starts one coroutine per request, which
calls `fuse_session_process_buf`. Measured with userver 3.3 and libfuse 3.18.3 in the dev container, on Linux 7.3.10,
Intel Core Ultra 9 185H (`powersave` governor).

The spike and its scripts were removed once the core library replaced them; commit `1c3e4a2` has them, and the
`spike/` paths below refer to that commit.

## Verdict

The design holds: libfuse works with handlers that suspend and resume on other threads. The extra wakeups cost roughly
6 to 10 µs per `statx` and 14 to 24 µs per open+read compared with libfuse's `hello_ll`, which is up to four times
slower than its single-threaded mode. We expect that to be small next to a network backend's round trip; it matters for
metadata-heavy work on fast backends. One problem needs a decision before the component milestone: see
[userver reaps fusermount3](#userver-reaps-fusermount3).

## Correctness under suspension and migration

`spike/check.py PRESET` passes on `release`, `debug` (ASan, UBSan), `clang-debug` and `tsan`:

- 200 parallel reads with a 100 ms handler, 10 rounds, 2 and 8 workers: all data correct, at most 0.15 s per round
  (`tsan`: up to 4.5 s), with up to 200 requests in flight. With 2 workers about half of the suspensions resumed on
  another thread, with 8 about 87 %.
- A lookup handler reads `name`, which points into the request buffer, after suspending.
- `SIGINT` with 50 reads in flight: all 50 reads get their data, then the daemon unmounts and exits cleanly. The
  shutdown waits for running handlers. A *later* request is never served, so a reader that reads again until EOF (such
  as `cat`) gets an error. A shutdown test has to check a single `read()`.
- `fusermount3 -u` from outside: the daemon exits cleanly.

The script fails if requests do not suspend or overlap, or, except under TSan, never migrate.

**TSan does not cover migration.** userver built with TSan pins each coroutine to one thread (`TaskQueueTSan`), so the
`tsan` runs showed zero migrations. Migration safety rests on the other three presets.

## Latency

Serial operations from one client, p50 in microseconds, `release`. Each run is the median of 5 interleaved rounds of
20,000 calls (`spike/latency.py`); the table gives the range over 4 runs. `statx` forces a `GETATTR` round trip.

| Daemon | statx | open+read |
| --- | --- | --- |
| spike FdPoller, 1 worker | 13.3–13.7 | 27.3–30.4 |
| spike FdPoller, 2 workers | 14.9–15.4 | 30.3–31.8 |
| spike FdPoller, 8 workers | 15.5–16.1 | 29.2–29.8 |
| spike Poller, 2 workers | 15.1–15.5 | 29.5–32.0 |
| spike FdPoller, 2 workers, no task per request | 11.0–11.5 | 22.6–23.6 |
| libfuse `hello_ll -s` | 5.3–7.1 | 7.5–8.7 |
| libfuse `hello_ll` (multithreaded) | 5.1–9.4 | 12.4–17.3 |

Spike with 2 workers against `hello_ll`, compared within each run:

| Baseline | statx | open+read |
| --- | --- | --- |
| multithreaded | +6 to +10 µs (1.6x to 3.0x) | +14 to +19 µs (1.8x to 2.5x) |
| `-s` | +8 to +10 µs (2.1x to 2.8x) | +22 to +24 µs (3.5x to 4.2x) |

- The `hello_ll` figures vary a lot between runs, so the ratios are rough. Nothing is pinned to a CPU; we suspect
  thread placement on this hybrid processor. The spike's own figures are stable.
- Starting a task per request costs about 4 µs of a `statx`.
- `engine::io::Poller` is as fast as `FdPoller`. **Use `Poller`**: it is fully public, while `FdPoller` needs
  `GetEventThread()`, which userver marks as internal. `Poller` is one-shot, so it is re-armed before every wait.
- Not measured: throughput and latency under concurrent load.

### The core library

The same script against `ufuse-hello`, p50 in microseconds, 2 runs:

| Daemon | statx | open+read |
| --- | --- | --- |
| ufuse-hello, 2 workers | 15.8–16.0 | 32.7–32.8 |
| spike Poller, 2 workers | 14.8–15.6 | 26.5–31.9 |
| libfuse `hello_ll -s` | 9.1–9.2 | 7.8–8.0 |
| libfuse `hello_ll` (multithreaded) | 5.4–9.3 | 16.1–17.2 |

What the library adds to the spike (inode table, interrupt registration, error mapping) costs about 1 µs per
`statx`. The open+read runs disagree, because the spike's own figure moved.

## Deadlines and task processors

- `engine::current_task::SetDeadline` cancels a handler in `InterruptibleSleepFor` after 0.501 s of a 500 ms deadline,
  with reason `kDeadline`; the spike replies `ETIMEDOUT`. `SleepFor` is not interrupted by cancellation.
- Under `RunStandalone`, `GetBlockingTaskProcessor()` is the task processor the handlers run on, so mounting there
  occupies a worker for the duration.
- Clang 19 builds and passes. Clang 18 was not usable (no `std::expected` with GCC 13's libstdc++).

## Findings that change the design

### userver reaps fusermount3

libfuse starts `fusermount3` with `posix_spawn` to mount and unmount. userver's default ev loop handles `SIGCHLD` for
every child of the process and asserts on children that `ProcessStarter` did not create.

- In `debug` the assertion aborts the daemon: 14 of 200 mount cycles did not mount (a shorter run had 2 of 40, another
  0 of 40). It is a race with libfuse's own `waitpid`. Under TSan the assertion's stack trace once deadlocked with a
  race report, and the daemon hung.
- In `release` userver only logs an error: 36 and 26 of 200 cycles in two runs. All of them still mounted and exited
  cleanly, because libfuse ignores the result of its `waitpid`. **The message is visible only with a logger**: under
  `RunStandalone` userver discards log messages unless the application installs one. An earlier version of the spike
  had none and wrongly showed no problem in `release`.
- `TaskProcessorPoolsConfig::ev_default_loop_disabled = true` avoids it (0 of 40 failures on each preset). userver's
  `utest` sets the same. To reproduce: `spike/mount_loop.py PRESET [--cycles N] [--default-ev-loop]`.
- **The price:** without the default loop, userver's `subprocess::ProcessStarter` cannot be used in the same process.
  Its constructor asks for that loop and fails an invariant (read in the source, not run). A `RunStandalone`
  application that starts subprocesses through userver has to keep the loop, and then gets the behaviour above.
- **A component-based service cannot set it**: static config `components_manager.event_thread_pool` accepts only
  `threads`. This affects `MountComponent`, not `Session` under `RunStandalone`.

Options for the component, none tried yet:

1. Run `fusermount3` through userver's `ProcessStarter`, receive the descriptor, and pass `/dev/fd/N` to
   `fuse_session_mount`. Public APIs only, but ufuse would own the mount protocol and unmounting. Component-based
   services keep the default loop, so `ProcessStarter` is available where this is needed.
2. Change userver upstream: ignore unknown children, or expose the option in static config.

### Parallel directory operations are off by default

libfuse does not enable `FUSE_CAP_PARALLEL_DIROPS`, so the kernel sends one lookup or readdir per directory at a time.
200 parallel reads took 0.34 s instead of 0.11 s. ufuse must set it in `init`.

### Request buffer size

libfuse's buffer is `max_write` plus a header, about 1 MiB unless `init` lowers `max_write`. The spec's memory estimate
assumes the 128 KiB setting is applied. Raising `max_write` in `init` has no effect beyond the current buffer size:
libfuse caps it (`do_init` in `lib/fuse_lowlevel.c`).
