#!/usr/bin/env python3
"""Mounts and unmounts repeatedly. Usage: mount_loop.py PRESET [--cycles N] [spike options]"""

import collections
import pathlib
import sys

import daemon

options = sys.argv[2:]
iterations = 40
if options[:1] == ['--cycles']:
    iterations = int(options[1])
    options = options[2:]
binary = f'/home/dev/build/{sys.argv[1]}/spike/ufuse-spike'
suppressions = pathlib.Path(__file__).resolve().parent.parent / 'tests/tsan.suppressions.txt'
env = {'TSAN_OPTIONS': f'suppressions={suppressions}'}

reasons = collections.Counter()
failed = 0
for _ in range(iterations):
    try:
        with daemon.running([binary, *options], env) as running:
            code = running.stop()
            output = running.output()
        found = {
            f'exit code {code}': code != 0,
            'userver reaped a child of libfuse': daemon.reaped_foreign_child(output),
            'sanitizer report': daemon.sanitizer_report(output),
        }
    except Exception as error:  # did not mount, or hung on exit
        print(str(error)[:300])
        found = {'did not mount or hung': True}
    failed += any(found.values())
    reasons.update(reason for reason, present in found.items() if present)
print(f'{failed} of {iterations} mount cycles failed', dict(reasons) if reasons else '')
