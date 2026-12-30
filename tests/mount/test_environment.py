"""Checks that the environment allows mounting, using libfuse's own example."""

import os
import subprocess
import time


def test_libfuse_example_mounts(tmp_path):
    daemon = subprocess.Popen(['hello_ll', '-f', str(tmp_path)])
    try:
        deadline = time.monotonic() + 5
        while not os.path.ismount(tmp_path):
            assert daemon.poll() is None, 'hello_ll exited before mounting'
            assert time.monotonic() < deadline, 'mount did not appear'
            time.sleep(0.01)
        assert (tmp_path / 'hello').read_text() == 'Hello World!\n'
    finally:
        subprocess.run(['fusermount3', '-u', str(tmp_path)], check=False)
        daemon.wait(timeout=5)
