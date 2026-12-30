"""Runs ufuse-hello or ufuse-memfs on a temporary directory. The preset to test comes from UFUSE_PRESET."""

import os
import pathlib
import signal
import subprocess
import tempfile
import threading
import time

import pytest

PRESET = os.environ.get('UFUSE_PRESET', 'debug')
BUILD = pathlib.Path(os.environ.get('UFUSE_BUILD_ROOT', '/home/dev/build')) / PRESET
BINARY = BUILD / 'examples/hello/ufuse-hello'
MEMFS = BUILD / 'examples/memfs/ufuse-memfs'
SUPPRESSIONS = pathlib.Path(__file__).resolve().parent.parent / 'tsan.suppressions.txt'
ENV = {**os.environ, 'TSAN_OPTIONS': f'suppressions={SUPPRESSIONS}'}
# userver catching a child of libfuse, and sanitizer reports. The colon matters: userver logs "Thread Sanitizer".
# Killing a stuck daemon aborts the connection, so that readers blocked in the kernel fail instead of hanging the run.
WATCHDOG_SECONDS = 90
FORBIDDEN = ("Don't use 'system'", 'Sanitizer:', 'runtime error:')


class Daemon:
    def __init__(self, arguments, binary):
        self.mountpoint = pathlib.Path(tempfile.mkdtemp())
        self.log = tempfile.TemporaryFile(mode='w+')
        self.process = subprocess.Popen([binary, *arguments, self.mountpoint], stderr=self.log, env=ENV)
        self.watchdog = threading.Timer(WATCHDOG_SECONDS, self.process.kill)
        self.watchdog.daemon = True
        self.watchdog.start()
        deadline = time.monotonic() + 30
        while not os.path.ismount(self.mountpoint):
            if self.process.poll() is not None or time.monotonic() > deadline:
                self.process.kill()
                raise RuntimeError(f'{binary.name} did not mount:\n{self.output()}')
            time.sleep(0.01)

    def output(self):
        self.log.seek(0)
        return self.log.read()

    def wait(self):
        return self.process.wait(timeout=30)

    def close(self):
        try:
            if self.process.poll() is None:
                self.process.send_signal(signal.SIGINT)
            code = self.wait()
            assert code == 0, self.output()
            assert not os.path.ismount(self.mountpoint), 'left mounted'
            found = [text for text in FORBIDDEN if text in self.output()]
            assert not found, self.output()[:6000]
        finally:
            self.watchdog.cancel()
            if self.process.poll() is None:
                self.process.kill()
            subprocess.run(['fusermount3', '-quz', self.mountpoint], check=False, stderr=subprocess.DEVNULL)


@pytest.fixture
def start():
    daemons = []

    def make(*arguments, binary=BINARY):
        daemons.append(Daemon(arguments, binary))
        return daemons[-1]

    yield make
    for daemon in daemons:
        daemon.close()


@pytest.fixture
def hello(start):
    return start()


@pytest.fixture
def memfs(start):
    return start(binary=MEMFS)
