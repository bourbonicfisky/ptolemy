#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare native saved-session boots, without using a live overlay."""
import argparse
import bisect
from contextlib import closing
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import tempfile


def snapshot(source, dest):
    # The viewer holds an exclusive SQLite lock. Refuse an active session
    # instead of copying an inconsistent main file or waiting on backup().
    if any(Path(str(source) + suffix).exists() for suffix in ('-wal', '-shm', '-journal')):
        raise ValueError('Use a cleanly closed overlay with no SQLite sidecars')
    with closing(sqlite3.connect(source.resolve().as_uri() + '?mode=ro', uri=True, timeout=0)) as db:
        db.execute('PRAGMA trusted_schema=OFF')
        db.execute('BEGIN')
        if not db.execute('SELECT 1 FROM base_v1 WHERE id=1').fetchone():
            raise ValueError('Missing Snow Leopard base fingerprint')
        with closing(sqlite3.connect(dest)) as copy:
            db.backup(copy)


def frames(log, kernel):
    # These are return addresses. Attribute the byte before the return PC.
    pcs = re.findall(r'^Guest panic (?:format: .* cpu=\d+ caller=|frame \d+: )(0x[\da-f]+)', log, re.M)
    if not pcs:
        return []
    try:
        output = subprocess.check_output(['nm', '-arch', 'x86_64', '-n', str(kernel.resolve())],
                                         stderr=subprocess.DEVNULL, text=True, errors='replace')
    except (OSError, subprocess.CalledProcessError):
        return pcs
    symbols = sorted((int(pc, 16), name) for pc, name in
                     re.findall(r'^([\da-fA-F]+) [tT] (\S+)', output, re.M))
    addresses = [pc for pc, _ in symbols]
    result = []
    for raw in pcs:
        pc = int(raw, 16) - 1
        i = bisect.bisect_right(addresses, pc) - 1
        if 0 <= i < len(symbols) - 1 and pc - addresses[i] < 65536:
            raw += f' {symbols[i][1]}+{pc-addresses[i]:#x}'
        result.append(raw)
    return result


def report(log, rc, network, kernel, single=False):
    root = re.search(r'^guest \| BSD root: (disk\d+s\d+)', log, re.M)
    nic = re.search(r'^USB Ethernet config=(\d+).* tx=(\d+) rx=(\d+) errors=(\d+)$', log, re.M)
    ready = bool(nic and nic[1] == '1' and int(nic[2]) and int(nic[3]) and nic[4] == '0')
    panic = rc == 4 or 'Guest panic format:' in log or '  _panic\n' in log
    finder = re.search(r'^milestone finder host_ms=(\d+)', log, re.M)
    timing = {}
    for line in log.splitlines():
        if line.startswith(('AHCI service_us=', 'AHCI transactions=', 'AHCI max_service_us=', 'SMP timing ', 'Optics deferred_scans=')):
            timing.update((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', line))
        if line.startswith('milestone exit '):
            timing.update((k, int(v)) for k, v in re.findall(r'(warps|warped_guest_ms)=(\d+)', line))
    dual = 'SMP dual-vCPU enabled' in log
    # One processor runs on the host clock by default (PT_XNU_SMP_UNIPROCESSOR=0 is the instruction clock).
    cpu_ok = dual != single and (not single or 'One processor on the host clock' in log)
    passed = (rc == 0 and not panic and cpu_ok and 'Native panel 1920x1080' in log
              and 'PASS Finder,' in log and 'PASS guest pixels' in log and (ready if network else not nic))
    return dict(passed=passed, exit=rc, ethernet=network, root=root[1] if root else None,
                panic=panic, finder_ms=int(finder[1]) if finder else None, timing=timing,
                audio_warnings=log.count('WARNING: AppleUSBAudio'), frames=frames(log, kernel))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('app', 'disk', 'kernel', 'mkext', 'overlay', 'output'):
        parser.add_argument(arg, type=Path)
    parser.add_argument('--pairs', type=int, default=3)
    parser.add_argument('--single', action='store_true', help='Run the standard one-CPU control')
    parser.add_argument('--cold-shaders', action='store_true', help='Force Metal shader cache misses on each boot')
    parser.add_argument('--isolated-first', action='store_true', help='Start the first pair with isolated Ethernet')
    clock = parser.add_mutually_exclusive_group()
    clock.add_argument('--warp', action='store_true', help='Enable experimental SMP idle clock jumps')
    clock.add_argument('--no-warp', action='store_true', help='Explicitly disable SMP idle jumps (the default)')
    parser.add_argument('--async-commit', action='store_true', help='Test asynchronous saved writes')
    args = parser.parse_args()
    if args.single and (args.no_warp or args.warp or args.async_commit):
        parser.error('Clock and asynchronous commit tests require the SMP platform')
    if args.pairs < 1 or not os.environ.get('PT_OSK_FILE'):
        parser.error('Set PT_OSK_FILE and request at least one pair')
    app = args.app.resolve() / 'Contents'
    env = {k: v for k, v in os.environ.items() if not k.startswith('PT_') or k == 'PT_OSK_FILE'}
    if args.cold_shaders:
        env['OPTICS_SHADERS_COLD'] = '1'
        env.pop('OPTICS_PROGRAM_CACHE', None)
    if args.async_commit:
        env['PT_XNU_ASYNC_COMMIT'] = '1'
    env.update(PT_XNU_PANEL='1920x1080', PT_SNOW_TOOLS=str(app / 'Resources/guest-share'))
    if not args.single:
        env.update(PT_XNU_SMP='2', PT_XNU_SMP_HVF='1')
        if args.no_warp or args.warp:
            env['PT_XNU_SMP_WARP'] = '1' if args.warp else '0'
    if not Path(env['PT_SNOW_TOOLS']).is_file():
        parser.error('The primary app with the bundled sharing helper is required')
    args.output.mkdir(mode=0o700)
    failed = False
    with tempfile.TemporaryDirectory(dir=args.output) as work:
        base = Path(work) / 'base.sqlite'
        snapshot(args.overlay, base)
        for i in range(args.pairs):
            first = args.isolated_first ^ bool(i % 2)
            for network in (first, not first):
                name = f'{i+1:03d}-' + ('isolated' if network else 'offline')
                log = args.output / (name + '.log')
                with tempfile.TemporaryDirectory(dir=work) as run:
                    env['PT_XNU_OVERLAY'] = shutil.copyfile(str(base), str(Path(run) / 'session.sqlite'))
                    if network:
                        env['PT_SNOW_NET'] = 'isolated'
                    else:
                        env.pop('PT_SNOW_NET', None)
                    with log.open('xb') as stream:
                        try:
                            rc = subprocess.run([app / 'MacOS/ptolemy-snow', '--check-desktop', args.disk,
                                                 args.kernel, args.mkext], env=env, stdout=stream,
                                                stderr=subprocess.STDOUT, timeout=180).returncode
                        except subprocess.TimeoutExpired:
                            rc = 'timeout'
                text = log.read_text(errors='replace')
                row = report(text, rc, network, args.kernel, args.single)
                row['cold_shaders'] = bool(env.get('OPTICS_SHADERS_COLD'))
                row['async_commit'] = 'AHCI asynchronous saved writes enabled' in text
                if row['async_commit'] != args.async_commit:
                    row['passed'] = False
                if not args.single and not args.warp and row['timing'].get('warps') != 0:
                    row['passed'] = False
                failed |= not row['passed']
                line = json.dumps(dict(run=name, cpus=1 if args.single else 2,
                                       warp_enabled=args.warp, **row))
                print(line, flush=True)
                with (args.output / 'results.jsonl').open('a') as summary:
                    print(line, file=summary)
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
