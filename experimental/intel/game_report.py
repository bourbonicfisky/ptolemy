#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Separate engine timedemo results from a full-screen validation capture."""
import argparse
from bisect import bisect_left, bisect_right
import json
import math
import re
from statistics import median
from pathlib import Path


def timedemo(game, text):
    if game == 'halo':
        # Timedemo.txt may contain multiple reports. Only read the newest.
        text = re.split(r'Date\s*/\s*Time:', text, flags=re.I)[-1]
        pattern = (r'\bFrames\s*=\s*(\d+)\s+Total Time\s*=\s*([\d.]+)s\s+'
                   r'Average frame rate\s*=\s*([\d.]+)\s*fps')
    elif game == 'doom3':
        pattern = r'(\d+) frames rendered in\s+([\d.]+) seconds\s*=\s*([\d.]+)\s*fps'
    elif game == 'quake3':
        pattern = r'(\d+) frames,\s+([\d.]+) seconds:\s+([\d.]+)\s*fps'
    else:
        raise ValueError('Unknown game')
    matches = re.findall(pattern, text, re.I)
    if not matches:
        raise ValueError('No complete timedemo result')
    frames, seconds, fps = matches[-1]
    frames, seconds, fps = int(frames), float(seconds), float(fps)
    if not frames or not seconds or not fps or not math.isclose(frames / seconds, fps, rel_tol=.02, abs_tol=.1):
        raise ValueError('Inconsistent timedemo result')
    result = dict(game=game, frames=frames, seconds=seconds, fps=fps,
                  mean_frame_ms=round(seconds * 1000 / frames, 2))
    if game == 'halo':
        resolution = re.search(r'Resolution\s*=\s*(\d+)\s*x\s*(\d+)', text, re.I)
        if resolution:
            result['resolution'] = 'x'.join(resolution.groups())
        throttle = re.search(r'^[ \t]*Framerate throttle[ \t]*=([^\r\n]*)', text, re.I | re.M)
        if throttle and throttle[1].strip():
            result['framerate_throttle'] = throttle[1].strip()
        thresholds = re.findall(r'Below\s+(\d+)fps\s*=\s*(\d+)%\s*\(time\)', text, re.I)
        result['time_below_fps_pct'] = {k: int(v) for k, v in thresholds}
        # Halo rounds the frame percentage to zero even during multi-second stalls.
        stalls = re.search(r'Below\s+5fps=[^\r\n]*?\(([\d.]+)s spent in (\d+) frames?\)', text, re.I)
        if stalls:
            elapsed, count = float(stalls[1]), int(stalls[2])
            if elapsed > seconds or count > frames:
                raise ValueError('Inconsistent Halo slow-frame totals')
            result['below_5fps'] = dict(seconds=elapsed, frames=count)
    return result


def renderer_profile(lines, resolution):
    """Sum full rate intervals only. GPU work can overlap command processing."""
    rate = re.compile(
        r'^optics-rate: (\d+\.\d+) s: draws (\d+), CP (\d+\.\d+) ms .*?'
        r'batches \d+, GPU (\d+\.\d+) ms;')
    active = False
    samples = []
    for line in lines:
        if line.startswith('TEST native image '):
            active = line.strip() == f'TEST native image {resolution}'
            if active:
                samples.clear()
        elif active and (match := rate.match(line)):
            samples.append(tuple(map(float, match.groups())))
    # The first delta may include desktop work before the resolution change.
    if active or len(samples) < 2:
        return None
    seconds, draws, cp, gpu = map(sum, zip(*samples[1:]))
    if not draws or not seconds:
        return None
    return dict(intervals=len(samples) - 1, seconds=round(seconds, 2), draws=int(draws),
                command_ms=round(cp, 1), gpu_ms=round(gpu, 1),
                command_us_per_draw=round(cp * 1000 / draws, 3),
                gpu_us_per_draw=round(gpu * 1000 / draws, 3))


def writeback_profile(lines, resolution):
    """Summarize OPTICS_RATE groups in the last matching full-screen interval."""
    if not resolution:
        raise ValueError('Write-back profiling needs a recorded game resolution')
    width, height = map(int, resolution.split('x'))
    # X1600 logs the surface pitch in pixels. A 32-bit 800-wide
    # framebuffer uses 832 pixels per 256-byte-aligned row.
    pitches = {width, (width + 63) & ~63}
    mode = re.compile(r'^TEST native image (\d+x\d+)$')
    group = re.compile(
        r'optics-frontend: write-backs \d+ \((\d+)x(\d+)\): per write-back, last 32: '
        r'readback\+commit ([\d.]+) ms, GPU wait ([\d.]+) ms, copy ([\d.]+) ms, '
        r'convert\+export ([\d.]+) ms')
    active = False
    samples = []
    for line in lines:
        switch = mode.match(line)
        if switch:
            active = switch[1] == resolution
            if active:
                samples.clear()
            continue
        if active:
            match = group.search(line)
            # The Radeon driver can allocate an extra row for the back buffer.
            if match and int(match[1]) in pitches and int(match[2]) in (height, height + 1):
                commit, wait, copy, export = map(float, match.groups()[2:])
                samples.append((commit, wait, copy + export, commit + wait + copy + export))
    if active or not samples:
        raise ValueError('Missing or incomplete full-screen OPTICS_RATE samples')
    fields = ('readback_commit', 'gpu_wait', 'copy_convert_export', 'total')
    return {'groups_of_32': len(samples), 'median_ms_per_writeback': {
        name: round(median(column), 3) for name, column in zip(fields, zip(*samples))}}


def counters(path):
    counts = {}
    for line in path.read_text().splitlines():
        if re.fullmatch(r'blits \d+ refused \d+ \(last GMC [0-9a-fA-F]+\); packets refused \d+ \(last opcode [0-9a-fA-F]+\)', line):
            if 'executed' in counts:
                return counts
            break
        match = re.fullmatch(r'\s*(\d+) (.+)', line)
        if not match or match[2] in counts:
            break
        counts[match[2]] = int(match[1])
    raise ValueError(f'Incomplete renderer counters in {path}')


def disk_windows(path, frames):
    """Bracket long gaps with whole sampling intervals, allowing for polling skew."""
    rows = [[int(v) for v in line.split('\t')] for line in path.read_text().splitlines()]
    if (len(rows) < 2 or any(len(row) != 9 for row in rows)
            or any(a[0] >= b[0] or any(y < x for x, y in zip(a, b))
                   for a, b in zip(rows, rows[1:]))):
        raise ValueError('Incomplete or reset game disk counters')
    times = [row[0] for row in rows]
    windows = []
    for start, end in zip(frames, frames[1:]):
        if end - start < 500:
            continue
        lo = bisect_right(times, start - 300) - 1
        hi = bisect_left(times, end + 300)
        if lo < 0 or hi == len(rows):
            continue
        delta = [y - x for x, y in zip(rows[lo], rows[hi])]
        windows.append(dict(gap_start_ms=start, gap_ms=end - start, sample_ms=delta[0],
                            read_bytes=delta[1], reads=delta[2], read_ms=delta[3] / 1e6,
                            write_bytes=delta[4], writes=delta[5], write_ms=delta[6] / 1e6,
                            flushes=delta[7], flush_ms=delta[8] / 1e6))
    return windows


def host_load(path, duration):
    """Summarize process CPU samples. One full logical CPU is 100%."""
    emulator, other = [], []
    previous = 0
    for line in path.read_text().splitlines():
        kind, stamp, engine, rest = line.split()
        # The sampler records the latest changed image. Several samples
        # during a stall can legitimately have the same timestamp.
        if kind != 'frame' or not previous <= int(stamp) <= duration:
            raise ValueError('Invalid host load timestamp')
        previous = int(stamp)
        for values, raw in ((emulator, engine), (other, rest)):
            value = float(raw)
            if not math.isfinite(value) or value < 0:
                raise ValueError('Invalid host CPU percentage')
            values.append(value)
    if not emulator:
        raise ValueError('No host CPU samples')
    return dict(samples=len(emulator), emulator_median_pct=round(median(emulator), 2),
                other_median_pct=round(median(other), 2), other_max_pct=max(other))


def validation(folder):
    # Changes on the shared scanout are not OpenGL swaps. This interval
    # includes loading and scene changes, unlike the game's timed window.
    events = [row.split('\t') for row in (folder / 'scanout.tsv').read_text().splitlines()]
    if len(events) < 4 or events[0] != ['start', '0'] or events[-1][0] != 'end':
        raise ValueError('No completed display mode switch')
    if any(len(row) != 2 or not row[1].isdigit() for row in events) or any(
            kind != 'frame' for kind, _ in events[1:-1]):
        raise ValueError('Unexpected scanout records')
    frames = [int(ms) for _, ms in events[1:-1]]
    duration = int(events[-1][1])
    gaps = sorted(b - a for a, b in zip(frames, frames[1:]))
    if gaps[0] < 0 or duration < frames[-1] or not duration:
        raise ValueError('Invalid scanout timestamps')
    start = counters(folder / 'start.log')
    end = counters(folder / 'end.log')
    delta = {key: end.get(key, 0) - start.get(key, 0) for key in start.keys() | end.keys()}
    if min(delta.values()) < 0 or not sum(delta.values()):
        raise ValueError('Renderer counters reset or unchanged')
    executed = delta.pop('executed')
    refused = sum(delta.values())
    report = {
        'fullscreen_ms': duration, 'changed_rasters': len(frames),
        'changed_raster_gaps_ms': {
            **{f'p{p}': gaps[math.ceil(p / 100 * len(gaps)) - 1] for p in (50, 95, 99)},
            'max': gaps[-1], 'over_100ms': sum(x > 100 for x in gaps)},
        'executed_draws': executed, 'rejected_draws': refused,
        'rejected_draw_pct': round(100 * refused / (executed + refused), 2),
        'reasons': {k: v for k, v in sorted(delta.items(), key=lambda x: -x[1]) if v},
        'screenshots': sorted((f.name for f in folder.glob('guest-*.png')),
                              key=lambda name: int(name[6:-4]))}
    if (folder / 'disk.tsv').exists():
        report['disk_windows'] = disk_windows(folder / 'disk.tsv', frames)
    if (folder / 'host-load.txt').exists():
        report['host_cpu'] = host_load(folder / 'host-load.txt', duration)
    if (folder / 'cpu.tsv').exists():
        from guest_profile import guest_report
        report.update(guest_report(folder / 'cpu.tsv', frames))
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('game', choices=['halo', 'quake3', 'doom3'])
    parser.add_argument('log', type=Path, help='Game timedemo text or console output')
    parser.add_argument('--capture', type=Path, help='Optional game capture folder for this run')
    parser.add_argument('--optics-log', type=Path, help='Optional OPTICS_RATE log with native mode switches')
    args = parser.parse_args()
    try:
        report = {'engine': timedemo(args.game, args.log.read_text(errors='replace'))}
        if args.capture:
            report['fullscreen_validation'] = validation(args.capture)
        if args.optics_log:
            with args.optics_log.open(errors='replace') as lines:
                report['writebacks'] = writeback_profile(lines, report['engine'].get('resolution'))
                lines.seek(0)
                renderer = renderer_profile(lines, report['engine']['resolution'])
                if renderer:
                    report['renderer'] = renderer
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
