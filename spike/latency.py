#!/usr/bin/env python3
"""Latency of serial operations: the release build of the spike against libfuse's hello_ll.

statx is called with AT_STATX_FORCE_SYNC, so that every call reaches the daemon despite the attribute timeout.
open+read+close reaches it for OPEN and READ, because the page cache is dropped on every open.
"""

import ctypes
import os
import statistics
import time

import daemon

SPIKE = '/home/dev/build/release/spike/ufuse-spike'
CONFIGS = {
    'spike FdPoller, 2 workers': [SPIKE, '--threads', '2'],
    'spike FdPoller, 8 workers': [SPIKE, '--threads', '8'],
    'spike FdPoller, 1 worker': [SPIKE, '--threads', '1'],
    'spike Poller, 2 workers': [SPIKE, '--threads', '2', '--generic-poller'],
    'spike FdPoller, 2 workers, inline': [SPIKE, '--threads', '2', '--inline'],
    'hello_ll -s': ['hello_ll', '-f', '-s'],
    'hello_ll (multithreaded)': ['hello_ll', '-f'],
}
ROUNDS = 5
ITERATIONS = 20000
WARMUP = 2000

libc = ctypes.CDLL(None, use_errno=True)
AT_FDCWD = -100
AT_STATX_FORCE_SYNC = 0x2000
STATX_BASIC_STATS = 0x7FF


def force_stat(path):
    buffer = ctypes.create_string_buffer(256)
    if libc.statx(AT_FDCWD, path, AT_STATX_FORCE_SYNC, STATX_BASIC_STATS, buffer) != 0:
        raise OSError(ctypes.get_errno(), 'statx')


def open_read(path):
    fd = os.open(path, os.O_RDONLY)
    if os.read(fd, 4096) != b'Hello World!\n':
        raise RuntimeError('unexpected data')
    os.close(fd)


def measure(operation, path):
    samples = []
    for i in range(WARMUP + ITERATIONS):
        start = time.perf_counter_ns()
        operation(path)
        if i >= WARMUP:
            samples.append(time.perf_counter_ns() - start)
    samples.sort()
    return samples[len(samples) // 2] / 1000, samples[len(samples) * 99 // 100] / 1000


results = {name: {'statx': [], 'open+read': []} for name in CONFIGS}
for round_number in range(ROUNDS):
    # Interleaved, so that drift in CPU frequency affects every configuration alike.
    for name, command in CONFIGS.items():
        with daemon.running(command) as running:
            path = f'{running.mountpoint}/hello'.encode()
            results[name]['statx'].append(measure(force_stat, path))
            results[name]['open+read'].append(measure(open_read, path))
    print(f'round {round_number + 1}/{ROUNDS} done', flush=True)

print('\n| Daemon | statx p50 | statx p99 | open+read p50 | open+read p99 |')
print('| --- | --- | --- | --- | --- |')
for name, operations in results.items():
    cells = []
    for samples in operations.values():
        cells += [f'{statistics.median(s[i] for s in samples):.1f}' for i in (0, 1)]
    print(f'| {name} | ' + ' | '.join(cells) + ' |')
