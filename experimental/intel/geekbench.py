#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Time the visible Geekbench 3 workloads in the isolated Snow Leopard test VM."""
import argparse
import csv
import hashlib
import statistics
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

# Green-channel fingerprints of the English progress label at 1920x1080.
# Keep the order explicit. An unknown, skipped or reordered workload must
# never silently be attributed to the previous subtest.
REGION = (926, 434, 210, 19)
END = 'Uploading results'
WORKLOADS = {
    'e079e31e008e978e': 'AES',
    '3cc72d7a5931af46': 'Twofish',
    '36d12bdf7f9a137e': 'SHA1',
    '0ef791053a260914': 'SHA2',
    '352a982fb4537af1': 'BZip2 Compress',
    '414ccd83c6c204f7': 'BZip2 Decompress',
    '8ab46d1a5b15e3fc': 'JPEG Compress',
    'd915e1547c26b8bb': 'JPEG Decompress',
    '191d51cb4859616c': 'PNG Compress',
    '29a824bd1aaf14db': 'PNG Decompress',
    'fe0cdb9d7eaf76c8': 'Sobel',
    'ffe858111988e2cc': 'Lua',
    '6a20f860b3ab0ece': 'Dijkstra',
    '07eb546e8a4f7cbf': 'BlackScholes',
    'cbe2cffdc557ab05': 'Mandelbrot',
    'c322649ad5416f59': 'Sharpen Filter',
    '162d34e4243ad117': 'Blur Filter',
    '5493ff7b8200279d': 'SGEMM',
    '4c43816f5e98ba48': 'DGEMM',
    '4a84193a8d6f66fb': 'SFFT',
    '8ff335379b8e2d3c': 'DFFT',
    '26fe60d9102701be': 'N-Body',
    'c65910cb7d93c004': 'Ray Trace',
    'bb849bfb92ae43e8': 'Stream Copy',
    '936ae9e6ec103437': 'Stream Scale',
    '47fa298b6e6b4238': 'Stream Add',
    'c53be55913098312': 'Stream Triad',
    '8a1eb5148760ef65': END,
}


def fingerprint(pixels):
    return hashlib.sha256(pixels).hexdigest()[:16]


@dataclass(frozen=True)
class Sample:
    ns: int
    previous: int
    cpu0: int
    cpu1: int
    label: str


def sample(line):
    _, ns, previous, cpu0, cpu1, width, height, raw = line.split()
    pixels = bytes.fromhex(raw)
    if (int(width), int(height)) != REGION[2:] or len(pixels) != REGION[2] * REGION[3]:
        raise ValueError('Unexpected label geometry')
    return Sample(int(ns), int(previous), int(cpu0), int(cpu1), fingerprint(pixels))


def command(directory, text):
    # The test controller has exclusive use of this directory.
    with tempfile.NamedTemporaryFile(dir=directory, delete=False, mode='w') as request:
        request.write(text + '\n')
    path = Path(request.name)
    try:
        if (directory / 'cmd').exists():
            raise ValueError('Another test command is pending')
        path.rename(directory / 'cmd')
    finally:
        path.unlink(missing_ok=True)
    deadline = time.monotonic() + 10
    while (directory / 'cmd').exists():
        if time.monotonic() >= deadline:
            raise TimeoutError(f'VM did not consume {text!r}')
        time.sleep(0.03)


def check_ready(directory):
    # Check both the architecture selector and the Run Benchmarks button.
    # Use a temporary path because a full screenshot can include user data.
    with tempfile.TemporaryDirectory(dir=directory) as tmp:
        shot = Path(tmp) / 'ready.ppm'
        if len(str(shot).encode()) > 1000:
            raise ValueError('Test directory path too long')
        command(directory, f'shot {shot}')
        deadline = time.monotonic() + 10
        header = b'P6 1920 1080 255\n'
        while not shot.exists() or shot.stat().st_size < len(header) + 1920 * 1080 * 3:
            if time.monotonic() >= deadline:
                raise ValueError('Expected a 1920x1080 Snow Leopard panel')
            time.sleep(0.05)
        data = shot.read_bytes()
    if not data.startswith(header):
        raise ValueError('Unexpected screen format')
    rgb = data[len(header):]
    for x, y, w, h, expected in [(887, 596, 190, 25, '565cdb1106638447'),
                                  (1040, 638, 130, 22, '45eefbf9025fc44f')]:
        crop = b''.join(rgb[3*(1920*j+x)+1:3*(1920*j+x+w):3] for j in range(y, y+h))
        if fingerprint(crop) != expected:
            raise ValueError('Center the English Geekbench 3 Intel (32-bit) window and dismiss any sheets')


def record(directory, timeout):
    directory = directory.resolve()
    log = directory / 'log'
    messages = log.read_text(errors='replace').splitlines()
    if not any(line.startswith('Test control offline cpus=') for line in messages):
        raise ValueError('Use an offline profiling runner with PT_SNOW_NET=isolated')
    if any(line.startswith(('label-click ', 'label-end ')) for line in messages):
        raise ValueError('Use a fresh log for each run')
    check_ready(directory)
    with log.open(errors='replace') as stream:
        stream.seek(0, 2)
        command(directory, 'watch ' + ' '.join(map(str, REGION)))
        deadline = time.monotonic() + timeout
        try:
            command(directory, 'click 1100 648')
            partial = ''
            while time.monotonic() < deadline:
                partial += stream.readline()
                if not partial.endswith('\n'):
                    time.sleep(0.05)
                    continue
                line, partial = partial, ''
                if line.startswith('label '):
                    name = WORKLOADS.get(sample(line).label)
                    if name:
                        print(name, file=sys.stderr, flush=True)
                    if name == END:
                        break
            else:
                raise TimeoutError('No results screen before timeout')
        finally:
            command(directory, 'unwatch')
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if stream.readline().startswith('label-end '):
                return log
            time.sleep(0.05)
        raise ValueError('No monitor summary')


@dataclass(frozen=True)
class Run:
    click: int
    events: list
    samples: int
    max_gap: int
    scan_ns: int
    cpus: int

    def rows(self):
        for left, right in zip(self.events, self.events[1:]):
            yield (WORKLOADS[left.label], (left.ns-self.click)/1e9,
                   (right.ns-left.ns)/1e9, (right.previous-left.ns)/1e9,
                   (right.ns-left.previous)/1e9, right.cpu0-left.cpu0, right.cpu1-left.cpu1)
        end = self.events[-1]
        yield ('Total from click', 0, (end.ns-self.click)/1e9, (end.previous-self.click)/1e9,
               (end.ns-self.click)/1e9, '', '')


def read_run(lines):
    events = []
    click = summary = None
    cpus = 0
    for line in lines:
        if line.startswith('Test control offline cpus='):
            cpus = int(line.split('=')[1])
        elif line.startswith('label-click '):
            if click is not None:
                raise ValueError('Multiple benchmark clicks')
            click = int(line.split()[1])
        elif line.startswith('label-end '):
            if summary is not None:
                raise ValueError('Multiple watches in one log')
            summary = tuple(map(int, line.split()[1:]))
        elif line.startswith('label ') and click is not None:
            if summary is not None:
                raise ValueError('Unexpected second watch')
            event = sample(line)
            # The sheet animates into position before the first workload.
            if not events and event.label not in WORKLOADS:
                continue
            name = WORKLOADS.get(event.label)
            if name is None:
                raise ValueError(f'Unrecognized label {event.label} after {WORKLOADS[events[-1].label]}')
            if events:
                last = events[-1]
                if event.previous < last.ns or event.cpu0 < last.cpu0 or event.cpu1 < last.cpu1:
                    raise ValueError('Clock or instruction counter went backwards')
            if event.ns <= event.previous or event.previous < click:
                raise ValueError('Invalid transition timestamps')
            events.append(event)
    if not summary or len(summary) != 3 or not events or WORKLOADS[events[-1].label] != END:
        raise ValueError('Incomplete run or missing unwatch')
    if [e.label for e in events] != list(WORKLOADS):
        raise ValueError('Missing, repeated or reordered workload')
    return Run(click, events, *summary, cpus)


HEADERS = ('workload', 'start_s', 'elapsed_s', 'low_s', 'high_s', 'cpu0_steps', 'cpu1_steps',
           'vm_ginst_per_s')


def report(run, output):
    csvout = csv.writer(output)
    csvout.writerow(HEADERS)
    for name, start, elapsed, low, high, cpu0, cpu1 in run.rows():
        rate = round((cpu0 + cpu1) / elapsed / 1e9, 3) if cpu0 != '' else ''
        csvout.writerow([name, *(round(t, 4) for t in (start, elapsed, low, high)), cpu0, cpu1, rate])
    print(f'{run.samples} samples, longest gap {run.max_gap/1e6:.1f} ms, '
          f'{run.scan_ns/1e9:.3f} s spent scanning', file=sys.stderr)


def compare(pairs, output):
    # Pair by trial, not by rank. Use non-overlapping transition brackets
    # for the win counts. These are sampling bounds, not confidence intervals.
    if len({run.cpus for pair in pairs for run in pair}) != 1:
        raise ValueError('Compare runs with matching virtual processor counts')
    csvout = csv.writer(output)
    csvout.writerow(('workload', 'pairs', 'before_median_s', 'after_median_s',
                     'median_paired_change_pct', 'min_change_pct', 'max_change_pct',
                     'faster', 'overlap', 'slower'))
    for rows in zip(*(run.rows() for pair in pairs for run in pair)):
        before, after = rows[::2], rows[1::2]
        changes = [100*(b[2]/a[2]-1) for a, b in zip(before, after)]
        faster = sum(b[4] < a[3] for a, b in zip(before, after))
        slower = sum(a[4] < b[3] for a, b in zip(before, after))
        csvout.writerow((before[0][0], len(pairs),
                         round(statistics.median(a[2] for a in before), 4),
                         round(statistics.median(b[2] for b in after), 4),
                         round(statistics.median(changes), 2), round(min(changes), 2),
                         round(max(changes), 2), faster, len(pairs)-faster-slower, slower))


def load(path):
    with path.open(errors='replace') as stream:
        return read_run(stream)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest='action', required=True)
    capture = actions.add_parser('record', help='start a ready, isolated 32-bit trial and emit CSV')
    capture.add_argument('directory', type=Path, help='exclusive test control directory containing log')
    capture.add_argument('--timeout', type=float, default=360)
    actions.add_parser('report', help='rebuild CSV from a saved log').add_argument('log', type=Path)
    diff = actions.add_parser('compare', help='compare matched runs, one --pair per repetition')
    diff.add_argument('--pair', nargs=2, action='append', required=True, type=Path,
                      metavar=('BEFORE_LOG', 'AFTER_LOG'))
    args = parser.parse_args()
    try:
        if args.action == 'compare':
            compare([(load(a), load(b)) for a, b in args.pair], sys.stdout)
        else:
            log = record(args.directory, args.timeout) if args.action == 'record' else args.log
            report(load(log), sys.stdout)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == '__main__':
    main()
