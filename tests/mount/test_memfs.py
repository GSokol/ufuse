"""ufuse-memfs seen from another process, through the kernel."""

import concurrent.futures
import ctypes
import errno
import os
import pathlib
import re
import shutil
import signal
import stat
import subprocess
import sys
import time

import pytest

from conftest import PRESET

SLOW_BUILD = PRESET == 'tsan'
RENAME_NOREPLACE = 1
RENAME_EXCHANGE = 2
AT_FDCWD = -100


def errno_of(operation):
    with pytest.raises(OSError) as error:
        operation()
    return error.value.errno


def rename2(old, new, flags):
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.renameat2(AT_FDCWD, os.fsencode(old), AT_FDCWD, os.fsencode(new), flags) != 0:
        raise OSError(ctypes.get_errno(), os.strerror(ctypes.get_errno()))


@pytest.fixture
def root(memfs):
    return memfs.mountpoint


def test_creates_and_reads_back_a_file(root):
    (root / 'a').write_bytes(b'hello')
    assert (root / 'a').read_bytes() == b'hello'
    status = os.stat(root / 'a')
    assert (status.st_size, status.st_uid, status.st_nlink) == (5, os.getuid(), 1)
    assert os.listdir(root) == ['a']
    assert errno_of(lambda: os.open(root / 'a', os.O_CREAT | os.O_EXCL | os.O_WRONLY)) == errno.EEXIST


def test_overwrite_truncates_and_append_appends(root):
    (root / 'a').write_bytes(b'something long')
    (root / 'a').write_bytes(b'short')
    assert (root / 'a').read_bytes() == b'short'
    with open(root / 'a', 'ab') as file:
        file.write(b' and more')
    assert (root / 'a').read_bytes() == b'short and more'


def test_a_write_larger_than_one_request_arrives_whole(root):
    data = os.urandom(1 << 20)
    with open(root / 'a', 'wb', buffering=0) as file:
        assert file.write(data) == len(data)
    assert (root / 'a').read_bytes() == data


def test_writes_at_an_offset(root):
    with open(root / 'a', 'wb', buffering=0) as file:
        os.pwrite(file.fileno(), b'end', 10)
    assert (root / 'a').read_bytes() == b'\0' * 10 + b'end'


def test_changes_attributes(root):
    (root / 'a').write_bytes(b'0123456789')
    os.truncate(root / 'a', 4)
    assert (root / 'a').read_bytes() == b'0123'
    with open(root / 'a', 'r+b') as file:
        os.ftruncate(file.fileno(), 6)
    assert (root / 'a').read_bytes() == b'0123\0\0'
    os.chmod(root / 'a', 0o600)
    assert stat.S_IMODE(os.stat(root / 'a').st_mode) == 0o600
    os.utime(root / 'a', ns=(1_000_000_001, 2_000_000_002))
    status = os.stat(root / 'a')
    assert (status.st_atime_ns, status.st_mtime_ns) == (1_000_000_001, 2_000_000_002)
    os.utime(root / 'a')
    assert abs(os.stat(root / 'a').st_mtime - time.time()) < 60
    os.chown(root / 'a', -1, os.getgid())


def test_removes_files(root):
    (root / 'a').write_bytes(b'data')
    with open(root / 'a', 'r+b', buffering=0) as file:
        os.unlink(root / 'a')
        assert os.listdir(root) == []
        # The open file lives on without a name.
        assert file.read() == b'data'
        file.write(b' more')
        assert os.pread(file.fileno(), 100, 0) == b'data more'
    assert errno_of(lambda: os.stat(root / 'a')) == errno.ENOENT


def test_makes_and_removes_directories(root):
    os.mkdir(root / 'd', 0o750)
    assert stat.S_IMODE(os.stat(root / 'd').st_mode) == 0o750
    assert os.stat(root).st_nlink == 3
    (root / 'd' / 'a').write_bytes(b'x')
    assert errno_of(lambda: os.rmdir(root / 'd')) == errno.ENOTEMPTY
    os.unlink(root / 'd' / 'a')
    os.rmdir(root / 'd')
    assert os.listdir(root) == []
    assert os.stat(root).st_nlink == 2


def test_renames(root):
    os.mkdir(root / 'd')
    (root / 'a').write_bytes(b'a')
    os.rename(root / 'a', root / 'b')
    assert sorted(os.listdir(root)) == ['b', 'd']
    os.rename(root / 'b', root / 'd' / 'c')
    assert (root / 'd' / 'c').read_bytes() == b'a'
    (root / 'e').write_bytes(b'e')
    os.rename(root / 'e', root / 'd' / 'c')
    assert (root / 'd' / 'c').read_bytes() == b'e'
    assert os.listdir(root) == ['d']
    os.rename(root / 'd', root / 'f')
    assert (root / 'f' / 'c').read_bytes() == b'e'


def test_renames_onto_directories(root):
    os.mkdir(root / 'a')
    os.mkdir(root / 'b')
    (root / 'b' / 'x').write_bytes(b'x')
    assert errno_of(lambda: os.rename(root / 'a', root / 'b')) == errno.ENOTEMPTY
    os.rename(root / 'b', root / 'a')
    assert os.listdir(root / 'a') == ['x']
    assert os.stat(root).st_nlink == 3


def test_rename_flags(root):
    (root / 'a').write_bytes(b'a')
    os.mkdir(root / 'd')
    assert errno_of(lambda: rename2(root / 'a', root / 'd', RENAME_NOREPLACE)) == errno.EEXIST
    rename2(root / 'a', root / 'd', RENAME_EXCHANGE)
    assert (root / 'd').read_bytes() == b'a'
    assert os.path.isdir(root / 'a')


def test_links(root):
    os.symlink('target/elsewhere', root / 's')
    assert os.readlink(root / 's') == 'target/elsewhere'
    (root / 'a').write_bytes(b'a')
    os.link(root / 'a', root / 'b')
    assert os.stat(root / 'a').st_nlink == 2
    assert os.stat(root / 'a').st_ino == os.stat(root / 'b').st_ino
    os.unlink(root / 'a')
    assert (root / 'b').read_bytes() == b'a'
    assert os.stat(root / 'b').st_nlink == 1


def test_syncs(root):
    with open(root / 'a', 'wb') as file:
        file.write(b'a')
        file.flush()
        os.fsync(file.fileno())
        os.fdatasync(file.fileno())
    directory = os.open(root, os.O_RDONLY)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)


def test_close_reports_the_flush_error(root):
    descriptor = os.open(root / 'fail-flush', os.O_CREAT | os.O_WRONLY)
    os.write(descriptor, b'x')
    assert errno_of(lambda: os.close(descriptor)) == errno.EIO


def test_parallel_writes_overlap_and_keep_their_data(memfs):
    names = [f'slow-{n}' for n in range(20)]

    def one(name):
        (memfs.mountpoint / name).write_bytes(name.encode() * 1000)

    with concurrent.futures.ThreadPoolExecutor(len(names)) as pool:
        list(pool.map(one, names, timeout=60))
    for name in names:
        assert (memfs.mountpoint / name).read_bytes() == name.encode() * 1000
    _, _, _, max_writing = accounting(memfs)
    assert max_writing > 1


# The caller handles SIGINT without SA_RESTART, so the write returns whatever the filesystem replies.
INTERRUPTED_WRITER = '''
import ctypes, os, signal, sys
signal.signal(signal.SIGINT, lambda *_: None)
libc = ctypes.CDLL(None, use_errno=True)
fd = os.open(sys.argv[1], os.O_CREAT | os.O_WRONLY)
print('writing', flush=True)
result = libc.write(fd, b'x', 1)
print(result, ctypes.get_errno(), flush=True)
'''


def test_interrupting_a_writer(memfs):
    writer = subprocess.Popen(
        [sys.executable, '-c', INTERRUPTED_WRITER, memfs.mountpoint / 'hang-write'], stdout=subprocess.PIPE, text=True
    )
    try:
        assert writer.stdout.readline() == 'writing\n'
        time.sleep(0.5)
        writer.send_signal(signal.SIGINT)
        output, _ = writer.communicate(timeout=10)
    finally:
        writer.kill()
    assert tuple(map(int, output.split())) == (-1, errno.EINTR)


def test_copies_and_removes_a_tree(root, tmp_path):
    source = tmp_path / 'source'
    for directory in ('', 'a', 'a/b', 'c'):
        (source / directory).mkdir(exist_ok=True)
        for n in range(30):
            (source / directory / f'file-{n}').write_bytes(os.urandom(n * 100))
    (source / 'a' / 'link').symlink_to('b')

    def contents(top):
        return {
            str(path.relative_to(top)): os.readlink(path) if path.is_symlink() else path.is_file() and path.read_bytes()
            for path in sorted(pathlib.Path(top).rglob('*'))
        }

    shutil.copytree(source, root / 'tree', symlinks=True)
    assert contents(root / 'tree') == contents(source)
    shutil.copytree(root / 'tree', tmp_path / 'back', symlinks=True)
    assert contents(tmp_path / 'back') == contents(source)
    subprocess.run(['mv', root / 'tree', root / 'moved'], check=True)
    # rm reads a directory while removing from it.
    subprocess.run(['rm', '-r', root / 'moved'], check=True)
    assert os.listdir(root) == []


def accounting(daemon):
    """What the filesystem still holds once the kernel has sent its releases and forgets."""
    time.sleep(1.0 if SLOW_BUILD else 0.3)
    daemon.process.send_signal(signal.SIGINT)
    assert daemon.wait() == 0, daemon.output()
    found = re.search(r'memfs: inodes=(\d+) opened=(\d+) unreleased=(\d+) max_writing=(\d+)', daemon.output())
    assert found, daemon.output()
    return tuple(map(int, found.groups()))


def test_removed_inodes_and_handles_are_released(memfs):
    root = memfs.mountpoint
    os.mkdir(root / 'd')
    for n in range(50):
        (root / 'd' / str(n)).write_bytes(b'x')
    os.link(root / 'd' / '0', root / 'd' / 'link')
    os.symlink('0', root / 'd' / 'symlink')
    os.rename(root / 'd' / '1', root / 'd' / '2')
    with open(root / 'd' / '3', 'rb'):
        os.unlink(root / 'd' / '3')
    shutil.rmtree(root / 'd')
    inodes, opened, unreleased, _ = accounting(memfs)
    assert (inodes, unreleased) == (1, 0)  # the root
    assert opened > 50
