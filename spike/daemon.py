"""Starts a FUSE daemon on a temporary directory."""

import contextlib
import os
import signal
import subprocess
import tempfile
import time


def reaped_foreign_child(output):
    """True if userver caught a child it did not start: an assertion in debug, only a log message in release."""
    return "Don't use 'system'" in output


def sanitizer_report(output):
    # The colon matters: userver itself logs the words "Thread Sanitizer".
    return 'Sanitizer:' in output or 'runtime error:' in output


class Daemon:
    def __init__(self, command, env=None):
        self.mountpoint = tempfile.mkdtemp()
        self.log = tempfile.TemporaryFile(mode='w+')
        self.process = subprocess.Popen(
            [*command, self.mountpoint], stderr=self.log, env={**os.environ, **(env or {})}
        )
        deadline = time.monotonic() + 30
        while not os.path.ismount(self.mountpoint):
            if self.process.poll() is not None or time.monotonic() > deadline:
                self.process.kill()
                raise RuntimeError(f'{command} did not mount:\n{self.output()}')
            time.sleep(0.01)

    def output(self):
        self.log.seek(0)
        return self.log.read()

    def stop(self):
        if self.process.poll() is None:
            self.process.send_signal(signal.SIGINT)
        try:
            return self.process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.process.kill()
            raise


@contextlib.contextmanager
def running(command, env=None):
    daemon = Daemon(command, env)
    try:
        yield daemon
    finally:
        daemon.stop()
        subprocess.run(['fusermount3', '-quz', daemon.mountpoint], check=False, stderr=subprocess.DEVNULL)
