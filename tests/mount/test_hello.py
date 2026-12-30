"""ufuse-hello seen from another process, through the kernel."""

import concurrent.futures
import contextlib
import errno
import os
import re
import select
import signal
import subprocess
import sys
import threading
import time

import pytest

from conftest import BINARY, ENV, PRESET

# Sanitizer builds are slower; TSan by an order of magnitude.
SLOW_BUILD = PRESET == 'tsan'


def read(path):
    with open(path, 'rb', buffering=0) as file:
        return file.read()


def errno_of(operation):
    with pytest.raises(OSError) as error:
        operation()
    return error.value.errno


def read_all_at_once(mountpoint, names):
    barrier = threading.Barrier(len(names) + 1)

    def one(name):
        barrier.wait()
        return read(mountpoint / 'slow' / name)

    with concurrent.futures.ThreadPoolExecutor(len(names)) as pool:
        futures = [pool.submit(one, name) for name in names]
        barrier.wait()
        started = time.monotonic()
        results = [future.result(timeout=60) for future in futures]
    assert results == [f'{name}\n'.encode() for name in names]
    return time.monotonic() - started


def test_lists_the_directories(hello):
    assert sorted(os.listdir(hello.mountpoint)) == ['hang', 'hello', 'slow', 'throw']
    assert os.listdir(hello.mountpoint / 'slow') == []


def test_reads_files(hello):
    assert os.stat(hello.mountpoint / 'hello').st_size == 13
    assert read(hello.mountpoint / 'hello') == b'Hello World!\n'
    assert read(hello.mountpoint / 'slow' / 'abc') == b'abc\n'


def test_statfs(hello):
    stats = os.statvfs(hello.mountpoint)
    assert (stats.f_bsize, stats.f_namemax) == (512, 255)


def test_errors(hello):
    assert errno_of(lambda: read(hello.mountpoint / 'missing')) == errno.ENOENT
    assert errno_of(lambda: open(hello.mountpoint / 'hello', 'w')) == errno.EROFS
    assert errno_of(lambda: read(hello.mountpoint / 'throw')) == errno.EIO
    assert read(hello.mountpoint / 'hello') == b'Hello World!\n'


def test_many_slow_reads_overlap_on_two_workers(hello):
    elapsed = read_all_at_once(hello.mountpoint, [str(n) for n in range(200)])
    assert elapsed < (15 if SLOW_BUILD else 1.0)

    hello.process.send_signal(signal.SIGINT)
    assert hello.wait() == 0
    stats = re.search(r'hello: suspensions=(\d+) max_running=(\d+) migrations=(\d+)', hello.output())
    assert stats, hello.output()
    suspensions, max_running, migrations = map(int, stats.groups())
    # A lookup and a first read per file, each inside libfuse's request processing.
    assert suspensions == 400
    assert max_running >= 50
    # userver pins coroutines to threads under TSan.
    assert migrations > 0 or PRESET == 'tsan'


def test_admission_limits_serialise_without_losing_requests(start):
    daemon = start('--max-in-flight', '4', '--max-pending', '4')
    elapsed = read_all_at_once(daemon.mountpoint, [str(n) for n in range(64)])
    # 64 reads of 100 ms, at most 4 at a time.
    assert elapsed >= 1.5


# The caller handles SIGINT without SA_RESTART, so the read returns whatever the filesystem replies.
INTERRUPTED_READER = '''
import ctypes, os, signal, sys, time
signal.signal(signal.SIGINT, lambda *_: None)
libc = ctypes.CDLL(None, use_errno=True)
fd = os.open(sys.argv[1], os.O_RDONLY)
print('reading', flush=True)
result = libc.read(fd, ctypes.create_string_buffer(100), 100)
print(result, ctypes.get_errno(), time.monotonic(), flush=True)
'''


def test_interrupting_a_reader_cancels_its_handler(hello):
    reader = subprocess.Popen(
        [sys.executable, '-c', INTERRUPTED_READER, hello.mountpoint / 'hang'], stdout=subprocess.PIPE, text=True
    )
    try:
        assert reader.stdout.readline() == 'reading\n'
        time.sleep(0.5)
        interrupted = time.monotonic()
        reader.send_signal(signal.SIGINT)
        output, _ = reader.communicate(timeout=10)
    finally:
        reader.kill()
    result, code, returned = output.split()
    assert (int(result), int(code)) == (-1, errno.EINTR)
    assert float(returned) - interrupted < (1.0 if SLOW_BUILD else 0.1)
    assert 'hang cancelled: User request' in hello.output()


# Opens first and reads on request, so that the open does not have to wait for a handler slot.
GATED_READER = INTERRUPTED_READER.replace("print('reading', flush=True)\n", '''print('open', flush=True)
sys.stdin.readline()
print('reading', flush=True)
''')


def test_interrupting_a_queued_request(start):
    daemon = start('--max-in-flight', '1')
    command = [sys.executable, '-c', GATED_READER, daemon.mountpoint / 'hang']
    running, queued = [
        subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) for _ in range(2)
    ]
    try:
        for reader in (running, queued):
            assert reader.stdout.readline() == 'open\n'
        for reader in (running, queued):
            reader.stdin.write('go\n')
            reader.stdin.flush()
            assert reader.stdout.readline() == 'reading\n'
            time.sleep(0.3)
        interrupted = time.monotonic()
        queued.send_signal(signal.SIGINT)
        # Only the line: the process cannot exit yet, because its close() queues a FLUSH behind the running request.
        assert select.select([queued.stdout], [], [], 10)[0], 'the queued read was not interrupted'
        output = queued.stdout.readline()
        assert running.poll() is None
    finally:
        running.kill()
        queued.kill()
    result, code, returned = output.split()
    assert (int(result), int(code)) == (-1, errno.EINTR)
    assert float(returned) - interrupted < (1.0 if SLOW_BUILD else 0.1)


def test_full_queue_stops_the_reader(start):
    daemon = start('--max-in-flight', '1', '--max-pending', '1', '--request-timeout', '3s')
    command = [sys.executable, '-c', GATED_READER, daemon.mountpoint / 'hang']
    readers = [subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) for _ in range(3)]
    unread = readers[2]
    try:
        for reader in readers:
            assert reader.stdout.readline() == 'open\n'
        for reader in readers:
            reader.stdin.write('go\n')
            reader.stdin.flush()
            assert reader.stdout.readline() == 'reading\n'
            time.sleep(0.3)
        unread.send_signal(signal.SIGINT)
        # The third request is still in the kernel, so nothing can answer it, not even its interrupt, until the
        # first request's deadline makes room.
        assert not select.select([unread.stdout], [], [], 0.5)[0], 'read past a full queue'
        assert select.select([unread.stdout], [], [], 20)[0], 'the reader did not resume'
        result, code, _ = unread.stdout.readline().split()
    finally:
        for reader in readers:
            reader.kill()
    assert (int(result), int(code)) == (-1, errno.EINTR)


def accounting(daemon):
    """What the filesystem still holds once the kernel has sent its releases and forgets."""
    time.sleep(1.0 if SLOW_BUILD else 0.3)
    daemon.process.send_signal(signal.SIGINT)
    assert daemon.wait() == 0, daemon.output()
    found = re.search(r'hello: inodes=(\d+) opened=(\d+) unreleased=(\d+)', daemon.output())
    assert found, daemon.output()
    return tuple(map(int, found.groups()))


def test_handles_are_released(hello):
    for _ in range(3):
        read(hello.mountpoint / 'hello')
        os.listdir(hello.mountpoint)
    _, opened, unreleased = accounting(hello)
    assert (opened, unreleased) == (6, 0)


def test_inodes_are_forgotten(start):
    # Entries are revalidated at every use, so the kernel notices at once that slow/ is gone. It then drops the
    # directory and everything cached below it, which queues a FORGET for each inode, most of them in BATCH_FORGETs.
    daemon = start('--entry-timeout', '0s')
    os.stat(daemon.mountpoint / 'hello')
    for n in range(20):
        os.stat(daemon.mountpoint / 'slow' / str(n))
    assert errno_of(lambda: os.stat(daemon.mountpoint / 'hide-slow')) == errno.ENOENT
    assert errno_of(lambda: os.stat(daemon.mountpoint / 'slow')) == errno.ENOENT
    # A single inode, so a plain FORGET.
    assert errno_of(lambda: os.stat(daemon.mountpoint / 'hide-hello')) == errno.ENOENT
    assert errno_of(lambda: os.stat(daemon.mountpoint / 'hello')) == errno.ENOENT
    inodes, _, _ = accounting(daemon)
    assert inodes == 0


def test_request_deadline(start):
    daemon = start('--request-timeout', '1s')
    with concurrent.futures.ThreadPoolExecutor(1) as pool:
        started = time.monotonic()
        hang = pool.submit(errno_of, lambda: read(daemon.mountpoint / 'hang'))
        time.sleep(0.2)
        assert read(daemon.mountpoint / 'hello') == b'Hello World!\n'
        assert not hang.done()
        assert hang.result(timeout=10) == errno.ETIMEDOUT
    assert 1.0 <= time.monotonic() - started < 3.0


def stop_during_reads(daemon, count):
    """Sends SIGTERM while `count` slow files are being read, one read() each."""
    descriptors = [os.open(daemon.mountpoint / 'slow' / str(n), os.O_RDONLY) for n in range(count)]
    barrier = threading.Barrier(count + 1)

    def one(descriptor):
        barrier.wait()
        try:
            return os.pread(descriptor, 100, 0)
        except OSError as error:
            return errno.errorcode[error.errno]

    try:
        with concurrent.futures.ThreadPoolExecutor(count) as pool:
            futures = [pool.submit(one, descriptor) for descriptor in descriptors]
            barrier.wait()
            time.sleep(0.05)  # half of the handler's 100 ms
            daemon.process.send_signal(signal.SIGTERM)
            results = [future.result(timeout=30) for future in futures]
        assert daemon.wait() == 0, daemon.output()
    finally:
        for descriptor in descriptors:
            with contextlib.suppress(OSError):
                os.close(descriptor)
    assert not os.path.ismount(daemon.mountpoint)
    return results


def test_read_only_mount_rejects_changes(hello):
    assert errno_of(lambda: (hello.mountpoint / 'new').write_bytes(b'x')) == errno.EROFS
    assert errno_of(lambda: os.mkdir(hello.mountpoint / 'new')) == errno.EROFS
    assert errno_of(lambda: os.unlink(hello.mountpoint / 'hello')) == errno.EROFS


def test_sigterm_answers_running_requests(hello):
    results = stop_during_reads(hello, 50)
    assert results == [f'{n}\n'.encode() for n in range(50)]


def test_sigterm_fails_queued_requests(start):
    daemon = start('--max-in-flight', '4')
    results = stop_during_reads(daemon, 20)
    failed = [result for result in results if isinstance(result, str)]
    assert set(failed) == {'EIO'}
    assert 0 < len(failed) < 20


def test_external_unmount_ends_the_daemon(hello):
    subprocess.run(['fusermount3', '-u', hello.mountpoint], check=True)
    assert hello.wait() == 0


def test_mount_failure_is_reported(tmp_path):
    result = subprocess.run([BINARY, tmp_path / 'absent'], capture_output=True, text=True, timeout=30, env=ENV)
    assert result.returncode == 1
    assert 'absent: No such file or directory' in result.stderr
