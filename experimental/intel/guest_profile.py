# SPDX-License-Identifier: GPL-2.0-or-later
"""Relate guest CPU samples to gaps between changed rasters."""
from collections import Counter
from statistics import median

HEADER = 'us cpu lag_us active_us halted cpl space pc misses blocks translate_us rep_bytes'
MEMORY = 'copy_bytes copy_us fill_us copy_calls fill_calls empty_calls empty_us narrow_bytes pair_bytes'
PROFILE = HEADER + ' ' + MEMORY
TIMING = PROFILE + ' user_rdtsc user_divl user_wide_divl'
COUNTERS = TIMING.split()[8:]


def merged_spans(spans):
    """Union across vCPUs, so overlapping observation windows count once."""
    merged = []
    for start, end in sorted(spans):
        if merged and start <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], end)
        else:
            merged.append([start, end])
    return merged


def interval_us(spans):
    return sum(end - start for start, end in merged_spans(spans))


def clock_reads(sample, previous):
    # Heuristic on interval deltas, never on cumulative counters.
    # At least 1M user clock reads/s with a two-stage DIV signature
    # (one wide and two total divisions per read, within 1%).
    reads, divs, wide = (a - b for a, b in zip(sample[-3:], previous[-3:]))
    if (reads >= sample[0] - previous[0] and abs(divs - 2 * reads) * 100 <= 2 * reads
            and abs(wide - reads) * 100 <= reads):
        return reads
    return 0


class Window:
    def __init__(self, start, end):
        self.start, self.end = start, end
        self.delta = Counter()
        self.covered = Counter()
        self.busy = Counter()
        self.lag = []
        self.pages = Counter()
        self.pcs = Counter()
        self.busy_pages = Counter()
        self.busy_pcs = Counter()
        self.mode = Counter()
        self.clock_spans = []
        self.copy_spans = []
        self.clock_counts = Counter()

    def add(self, sample, previous):
        us, cpu, lag, active, halted, cpl, space, pc, *counts = sample
        # Drop the two intervals straddling the window boundaries. The
        # profiler observes the file after the first raster has been saved.
        if previous[0] < self.start * 1000 or us > self.end * 1000:
            return
        self.lag.append(lag)
        self.covered[cpu] += us - previous[0]
        dt = active - previous[3]
        self.busy[cpu] += dt
        for field, new, old in zip(COUNTERS, counts, previous[8:]):
            self.delta[field] += new - old
        if len(counts) == len(COUNTERS):
            reads = clock_reads(sample, previous)
            if reads:
                self.clock_spans.append((previous[0], us))
                self.clock_counts[cpu] += reads
            # Coarse overlap only. Even a single REP could be anywhere
            # in this interval. Include both forward and backward copies.
            index = 8 + COUNTERS.index('copy_bytes')
            if sample[index] > previous[index]:
                self.copy_spans.append((previous[0], us))
        # CPU time belongs to the interval. The PC and state are a
        # snapshot of its endpoint, so count those separately.
        mode = 'halted' if halted else ('user' if cpl == 3 else 'kernel')
        self.mode[mode] += 1
        if mode != 'halted':
            tag = space if cpl == 3 else 'kernel'
            self.pages[tag, pc & ~4095] += 1
            self.pcs[tag, pc] += 1
            # Timer wakeups can repeatedly sample an idle kernel PC.
            # Keep a separate view of endpoints after at least 80% CPU
            # occupancy, without charging the whole interval to that PC.
            if 5 * dt >= 4 * (us - previous[0]):
                self.busy_pages[tag, pc & ~4095] += 1
                self.busy_pcs[tag, pc] += 1

    def report(self, cpus):
        if not self.lag or set(self.covered) != cpus:
            raise ValueError('Missing CPU samples in comparison window')
        def top(counter):
            return [dict(space=space, pc=hex(pc), samples=n)
                    for (space, pc), n in counter.most_common(8)]
        duration = self.end - self.start
        timing = {}
        if 'user_rdtsc' in self.delta:
            clocks = interval_us(self.clock_spans)
            copies = interval_us(self.copy_spans)
            overlap = clocks + copies - interval_us(self.clock_spans + self.copy_spans)
            episodes = merged_spans(self.clock_spans)
            timing['clock_bursts'] = dict(
                episodes=len(episodes),
                first_offset_ms=(episodes[0][0] - self.start * 1000) / 1000 if episodes else None,
                longest_ms=max((b - a for a, b in episodes), default=0) / 1000,
                intervals=len(self.clock_spans), reads=sum(self.clock_counts.values()),
                reads_by_cpu=dict(self.clock_counts), coverage_ms=clocks / 1000,
                copy_coverage_ms=copies / 1000, overlap_ms=overlap / 1000)
        return dict(start_ms=self.start, duration_ms=duration, samples=len(self.lag),
                    min_coverage_pct=round(min(self.covered.values()) / (duration * 10), 1),
                    median_lag_us=median(self.lag), max_lag_us=max(self.lag),
                    cpu_ms={i: round(value / 1000, 2) for i, value in sorted(self.busy.items())},
                    total_cpu_ms=round(sum(self.busy.values()) / 1000, 2),
                    mode_samples=dict(self.mode), top_pages=top(self.pages), top_pcs=top(self.pcs),
                    busy_samples=sum(self.busy_pcs.values()), busy_pages=top(self.busy_pages),
                    busy_pcs=top(self.busy_pcs),
                    **timing, **self.delta)


def continuous_window(frames):
    # Longest run of changing rasters with no gap over 100 ms. Use the
    # same launch cutoff as the stall report. Prefer the earliest tie.
    best = None
    start = last = None
    for ms in frames:
        if ms < 8000:
            continue
        if last is None or ms - last > 100:
            start = ms
        last = ms
        if ms - start >= 5000 and (best is None or ms - start > best[1] - best[0]):
            best = start, ms
    return Window(*best) if best else None


def guest_report(path, frames):
    continuous = continuous_window(frames)
    # Omit the launch sequence. Pair each half-second or longer stall
    # with the same duration of preceding activity.
    windows = []
    for a, b in zip(frames, frames[1:]):
        if a >= 8000 and b - a >= 500 and 2 * a >= b:
            windows.append((Window(2 * a - b, a), Window(a, b)))
    previous = {}
    clock_spans = []
    spaces = {}
    with path.open() as f:
        header = f.readline().split()
        if header not in (HEADER.split(), PROFILE.split(), TIMING.split()):
            raise ValueError('Invalid guest profile header')
        columns = {name: i for i, name in enumerate(header)}
        for line in f:
            fields = line.split()
            if len(fields) != len(header):
                raise ValueError('Incomplete CPU sample')
            sample = [int(v, 16 if i in (6, 7) else 10) for i, v in enumerate(fields)]
            us, cpu, lag, active, halted, cpl, space = sample[:7]
            if min(sample) < 0 or halted > 1 or cpl > 3:
                raise ValueError('Invalid CPU state')
            if 'copy_bytes' in columns:
                rep, copy = sample[columns['rep_bytes']], sample[columns['copy_bytes']]
                narrow, pair = sample[columns['narrow_bytes']], sample[columns['pair_bytes']]
                if copy > rep or not pair <= narrow <= rep:
                    raise ValueError('Invalid REP byte counts')
            if 'user_divl' in columns:
                div, wide = sample[columns['user_divl']], sample[columns['user_wide_divl']]
                if wide > div:
                    raise ValueError('Invalid DIV counts')
            sample[6] = spaces.setdefault(space, len(spaces) + 1)
            old = previous.get(cpu)
            if old:
                if us <= old[0] or active < old[3] or any(x < y for x, y in zip(sample[8:], old[8:])):
                    raise ValueError('CPU profile clock or counter reset')
                # Preserve intervals straddling a changed raster here.
                # The matched before/gap counters exclude them by design.
                if 'user_rdtsc' in columns and clock_reads(sample, old):
                    clock_spans.append((old[0], us))
                if continuous and continuous.start * 1000 <= us <= continuous.end * 1000:
                    continuous.add(sample, old)
                for before, gap in windows:
                    if before.start * 1000 <= us <= gap.end * 1000:
                        (before if us <= before.end * 1000 else gap).add(sample, old)
            previous[cpu] = sample
    if not previous:
        raise ValueError('Empty CPU profile')
    cpus = set(previous)
    report = dict(guest_windows=[dict(before=before.report(cpus), gap=gap.report(cpus))
                                 for before, gap in windows])
    if 'user_rdtsc' in columns:
        episodes = merged_spans(clock_spans)
        for pair in report['guest_windows']:
            gap = pair['gap']
            start = gap['start_ms'] * 1000
            end = start + gap['duration_ms'] * 1000
            pair['clock_episodes'] = [
                dict(offset_ms=(a - start) / 1000, duration_ms=(b - a) / 1000,
                     inside_ms=(min(b, end) - max(a, start)) / 1000)
                for a, b in episodes if a < end and b > start]
    if continuous and set(continuous.covered) == cpus:
        summary = continuous.report(cpus)
        if summary['min_coverage_pct'] >= 95:
            report['guest_continuous'] = summary
    return report


def guest_windows(path, frames):
    return guest_report(path, frames)['guest_windows']
