#!/usr/bin/env python3
"""Correctness checks of the spike against a real mount. Usage: check.py PRESET"""

import concurrent.futures
import contextlib
import errno
import os
import pathlib
import re
import subprocess
import sys
import threading
import time

import daemon

PRESET = sys.argv[1]
BINARY = f'/home/dev/build/{PRESET}/spike/ufuse-spike'
SUPPRESSIONS = pathlib.Path(__file__).resolve().parent.parent / 'tests/tsan.suppressions.txt'
ENV = {'TSAN_OPTIONS': f'suppressions={SUPPRESSIONS}'}
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)
        print(f'  FAIL: {message}')


def check_exit(running, label):
    """Stops the daemon, checks that it ended cleanly and returns its statistics."""
    code = running.stop()
    output = running.output()
    check(code == 0, f'{label}: exit code {code}')
    check(not os.path.ismount(running.mountpoint), f'{label}: still mounted')
    check(not daemon.sanitizer_report(output), f'{label}: sanitizer report:\n{output[:4000]}')
    check(not daemon.reaped_foreign_child(output), f'{label}: userver reaped a child of libfuse')
    for line in output.splitlines():
        if line.startswith('spike:'):
            print(f'  {line}')
    stats = {name: int(value) for name, value in re.findall(r'(\w+)=(\d+)', output.split('spike: requests')[-1])}
    check({'max_running', 'suspensions', 'migrations'} <= stats.keys(), f'{label}: no statistics')
    return stats


def read(path):
    with open(path, 'rb', buffering=0) as file:
        return file.read()


def parallel_reads(mountpoint, numbers):
    """Reads slow/N concurrently and returns the wall time."""
    barrier = threading.Barrier(len(numbers) + 1)

    def one(number):
        barrier.wait()
        return read(f'{mountpoint}/slow/{number}')

    with concurrent.futures.ThreadPoolExecutor(len(numbers)) as pool:
        futures = [pool.submit(one, number) for number in numbers]
        barrier.wait()
        start = time.monotonic()
        results = [future.result() for future in futures]
        elapsed = time.monotonic() - start
    check(results == [f'{n}\n'.encode() for n in numbers], 'wrong data from a slow file')
    return elapsed


for threads in (2, 8):
    for extra in ([], ['--generic-poller']):
        label = f'threads={threads} {"Poller" if extra else "FdPoller"}'
        print(label)
        with daemon.running([BINARY, '--threads', str(threads), *extra], ENV) as running:
            times = [parallel_reads(running.mountpoint, range(r * 200, r * 200 + 200)) for r in range(10)]
            print(f'  200 parallel 100 ms reads, 10 rounds: max {max(times):.3f} s')
            # The 1 s acceptance figure is for an uninstrumented build.
            check(PRESET != 'release' or max(times) < 1.0, f'{label}: {max(times):.3f} s')
            check(read(f'{running.mountpoint}/hello') == b'Hello World!\n', f'{label}: hello')
            stats = check_exit(running, label)
            # Each of the 2000 slow files suspends in its lookup and in its first read.
            check(stats.get('suspensions', 0) >= 4000, f'{label}: handlers did not suspend: {stats}')
            check(stats.get('max_running', 0) >= 100, f'{label}: requests did not overlap: {stats}')
            # userver pins coroutines to threads under TSan.
            check(PRESET == 'tsan' or stats.get('migrations', 0) > 0, f'{label}: no migrations: {stats}')

print('without FUSE_CAP_PARALLEL_DIROPS, for comparison')
with daemon.running([BINARY, '--serial-dirops'], ENV) as running:
    print(f'  200 parallel 100 ms reads: {parallel_reads(running.mountpoint, range(200)):.3f} s')
    check_exit(running, 'serial dirops')

for timeout_ms, expected in ((500, errno.ETIMEDOUT), (0, None)):
    label = f'hang, deadline {timeout_ms} ms'
    print(label)
    with daemon.running([BINARY, '--timeout-ms', str(timeout_ms)], ENV) as running:
        start = time.monotonic()
        try:
            read(f'{running.mountpoint}/hang')
            code = None
        except OSError as error:
            code = error.errno
        print(f'  read returned errno={code} after {time.monotonic() - start:.3f} s')
        check(code == expected, f'{label}: errno {code}, expected {expected}')
        check_exit(running, label)

print('SIGINT with 50 reads in flight')
with daemon.running([BINARY], ENV) as running:
    descriptors = [os.open(f'{running.mountpoint}/slow/{n}', os.O_RDONLY) for n in range(50)]
    barrier = threading.Barrier(len(descriptors) + 1)

    def read_once(descriptor):
        barrier.wait()
        try:
            return os.pread(descriptor, 100, 0)
        except OSError as error:
            return errno.errorcode[error.errno]

    with concurrent.futures.ThreadPoolExecutor(len(descriptors)) as pool:
        futures = [pool.submit(read_once, descriptor) for descriptor in descriptors]
        barrier.wait()
        time.sleep(0.05)  # half of the handler's 100 ms
        check_exit(running, 'SIGINT under load')
        results = [future.result(timeout=10) for future in futures]
    answered = sum(result == f'{n}\n'.encode() for n, result in enumerate(results))
    other = sorted({str(result) for n, result in enumerate(results) if result != f'{n}\n'.encode()})
    print(f'  {answered} of {len(results)} reads answered with data, other results: {other}')
    # The daemon waits for running handlers before it unmounts, so each read gets its reply.
    check(answered == len(results), f'SIGINT under load: {answered} of {len(results)} reads answered')
    for descriptor in descriptors:
        with contextlib.suppress(OSError):
            os.close(descriptor)

print('external unmount')
with daemon.running([BINARY], ENV) as running:
    subprocess.run(['fusermount3', '-u', running.mountpoint], check=True)
    running.process.wait(timeout=10)
    check_exit(running, 'external unmount')

print('OK' if not failures else f'{len(failures)} failure(s)')
sys.exit(1 if failures else 0)
