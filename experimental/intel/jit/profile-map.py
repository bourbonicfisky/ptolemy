# SPDX-License-Identifier: GPL-2.0-or-later
"""Rank precise-step families from one PT_XNU_PROFILE build log."""
import argparse
import csv
import re
import sys
from bisect import bisect_right
from collections import Counter

FAMILIES = {
    **{f"{op:02x}": "MOV moffs" for op in range(0xa0, 0xa4)},
    "0fbd": "BSR", "f30f2a": "CVTSI2SS", "f20f2a": "CVTSI2SD",
    "dd": "x87 DD", "db": "x87 DB", "d9": "x87 D9", "0f01": "system group",
    "a6": "CMPSB", "ae": "SCASB", "89": "MOV", "f6": "group 3 arithmetic",
    "0f85": "JNE", "0f05": "SYSCALL", "0f07": "SYSRET", "0f18": "PREFETCH",
    "660f63": "PACKSSWB", "660f67": "PACKUSWB", "660f6b": "PACKSSDW",
    "0f2e": "UCOMISS", "0f2f": "COMISS", "660f2e": "UCOMISD", "660f2f": "COMISD",
    "0fae": "extended state/fence group", "0f31": "RDTSC", "0fac": "SHRD immediate",
    "11": "ADC", "13": "ADC", "1b": "SBB", "83": "group 1 immediate",
    "ff": "group 5", "f30f11": "MOVSS", "f30f59": "MULSS", "f30f58": "ADDSS",
    "f30f5c": "SUBSS", "f30f5e": "DIVSS", "f20f5c": "SUBSD", "f20f5e": "DIVSD",
    "f20f59": "MULSD", "f20f58": "ADDSD",
    "0fb0": "CMPXCHG byte", "0fc0": "XADD byte", "0fc1": "XADD",
    "0fb1": "CMPXCHG", "9c": "PUSHF", "9d": "POPF", "fa": "CLI",
    "fb": "STI", "c1": "rotate/shift immediate", "f7": "group 3 arithmetic",
    "660f70": "PSHUFD", "f30f10": "MOVSS", "660f60": "PUNPCKLBW",
    "660fd7": "PMOVMSKB", "0f59": "MULPS", "0fbc": "BSF", "19": "SBB",
    "69": "IMUL immediate", "90": "NOP/PAUSE/XCHG", "660fe7": "MOVNTDQ",
    "660ff5": "PMADDWD", "660fe5": "PMULHW", "660fe4": "PMULHUW",
    "660f73": "packed quadword/byte shifts", "660f72": "packed dword shifts",
    "0f58": "ADDPS", "8b": "MOV", "660fd5": "PMULLW",
    "8c": "MOV from segment", "99": "CWD/CDQ/CQO",
    "0f00": "selector group", "0f06": "CLTS", "0f09": "WBINVD",
    "0f20": "MOV from control register", "0f30": "WRMSR", "0f32": "RDMSR",
    "0f34": "SYSENTER", "0f35": "SYSEXIT", "0fa2": "CPUID",
    "0fad": "SHRD CL", "0fa5": "SHLD CL", "0fc2": "CMPPS", "660fc2": "CMPPD",
    "660fe6": "CVTTPD2DQ", "f20fe6": "CVTPD2DQ", "f30fe6": "CVTDQ2PD",
    "f20f70": "PSHUFLW", "f30f70": "PSHUFHW", "0f5b": "CVTDQ2PS",
    "f20f12": "MOVDDUP", "660f7c": "HADDPD", "f20f7c": "HADDPS",
    "8e": "MOV segment", "0f22": "MOV to control register", "cf": "IRET",
    "0f50": "MOVMSKPS", "660f50": "MOVMSKPD", "660f5b": "CVTPS2DQ",
    "f30f5b": "CVTTPS2DQ", "f20f2c": "CVTTSD2SI", "f30f2c": "CVTTSS2SI",
    "f20f2d": "CVTSD2SI", "f30f2d": "CVTSS2SI", "660f3a": "0F 3A group",
    "d8": "x87 D8", "de": "x87 DE", "dc": "x87 DC", "df": "x87 DF",
    "f30f5d": "MINSS", "f30f5f": "MAXSS", "eb": "JMP short",
    "event": "no opcode decoded",
    **{f"0f{op:02x}": "BSWAP" for op in range(0xc8, 0xd0)},
}
MODES = ("k64", "u64", "u32", "k32")


def read_profile(lines, retries_only=False, summary=False):
    retries = Counter()
    by_opcode = Counter()
    counts = Counter()
    total = None
    for line in lines:
        if line.startswith("ARM64 translated="):
            if total is not None:
                raise ValueError("expected one boot per log")
            native, total = map(int, line.split()[1].split("=")[1].split("/"))
            for field in line.split()[2:]:
                if field.startswith("precise=") and int(field.split("=")[1]) != total-native:
                    raise ValueError("inconsistent precise total")
        if line.startswith("retry "):
            _, mode, op, cause, n = line.split()
            if cause not in ("empty", "root", "index", "changed", "split", "other") or int(n) <= 0:
                raise ValueError("invalid retry record")
            retries[cause, op, mode] += int(n)
            by_opcode[op, mode] += int(n)
        if line.startswith("precise "):
            _, reason, mode, op, n = line.split()
            if mode not in MODES or not re.fullmatch(r"event|(?:(?:66|f2|f3)?0f)?[0-9a-f]{2}", op):
                raise ValueError("invalid profile record")
            if int(n) <= 0 or reason not in ("guard", "fetch", "cold", "decode", "budget", "simd", "string", "exit"):
                raise ValueError("invalid precise count or reason")
            counts[reason, op, mode] += int(n)
    if total is None or not 0 <= native <= total or total <= 0 or sum(counts.values()) != total - native:
        raise ValueError("missing or incomplete profile")
    if retries or retries_only or summary:
        exits = {(op, mode): n for (reason, op, mode), n in counts.items() if reason == "exit"}
        if by_opcode != exits:
            raise ValueError("missing or incomplete retry breakdown")
    if summary:
        # Integer counts are authoritative even when display rounding gives 100%.
        totals = Counter()
        for (reason, _, _), steps in counts.items():
            totals[reason] += steps
        return native, total, totals
    return retries if retries_only else counts


def frame_gaps(log):
    """Export the measured interval alongside each gap, longest first."""
    fields = "us sampled_us steps user compat ticks compiled flushes recovery exits commands sectors kicks stage".split()
    disk_fields = ["disk_us", "write_us", "commit_us", "written"]
    cpu_fields = ["compile_us", "waits", "cr3", "irqs", "faults", "changed", "refilled"]
    rows = []
    for line in log:
        if not line.startswith("frame-gap "):
            continue
        parts = line.split()[1:]
        # Earlier launch-only probes did not record a stage.
        if len(parts) == len(fields)-1:
            parts.append("stage=4")
        keys = fields if len(parts) == len(fields) else fields + disk_fields
        if len(parts) > len(keys):
            keys = keys + cpu_fields
        if len(parts) != len(keys) or any(not re.fullmatch(key + r"=[0-9]+", part)
                                          for key, part in zip(keys, parts)):
            raise ValueError("invalid frame-gap record")
        row = dict(zip(keys, (int(part.split("=")[1]) for part in parts)))
        if "disk_us" in row:
            if not row["commit_us"] <= row["write_us"] <= row["disk_us"]:
                raise ValueError("inconsistent disk timing")
            if row["sampled_us"]:
                row["disk_percent"] = f'{100 * row["disk_us"] / row["sampled_us"]:.2f}'
        if "compile_us" in row:
            if row["refilled"] > row["changed"] or row["user"] > row["steps"]:
                raise ValueError("inconsistent CPU timing counts")
            row["kernel_steps"] = row["steps"] - row["user"]
            if row["sampled_us"]:
                row["compile_percent"] = f'{100 * row["compile_us"] / row["sampled_us"]:.2f}'
        if row["stage"] > 4 or not row["compat"] <= row["user"] <= row["steps"] or row["recovery"] > row["steps"]:
            raise ValueError("inconsistent frame-gap counts")
        rows.append(row)
    if not rows:
        raise ValueError("no frame-gap samples found")
    writer = csv.DictWriter(sys.stdout, fieldnames=fields + disk_fields + ["disk_percent"] +
                            cpu_fields + ["kernel_steps", "compile_percent"])
    writer.writeheader()
    writer.writerows(sorted(rows, key=lambda row: row["us"], reverse=True))


def halo_window(log):
    """Difference cumulative frontend counters using the measured host clock."""
    previous = None
    rows = []
    complete = False
    clocks = []
    for line in log:
        if line.startswith("halo-clock "):
            match = re.fullmatch(r"halo-clock us=(\d+) ticks=(\d+) flips=(\d+) copies=(\d+) "
                                 r"targets=(\d+) reads=(\d+) acks=(\d+) waits=(\d+)", line.strip())
            if not match or complete or previous is None or len(clocks) != len(rows):
                raise ValueError("invalid halo-clock record")
            clock = tuple(map(int, match.groups()))
            if clock[0] != previous[0] or (not clocks and any(clock)):
                raise ValueError("misaligned halo-clock sample")
            if clocks and any(a < b for a, b in zip(clock, clocks[-1])):
                raise ValueError("nonmonotonic halo-clock sample")
            clocks.append(clock)
            continue
        if line.startswith("Halo observation complete,") and rows:
            complete = True
        if not line.startswith("halo-window "):
            continue
        match = re.fullmatch(r"halo-window us=(\d+) frames=(\d+) draws=(\d+) steps=(\d+) blocks=(\d+)",
                             line.strip())
        if not match or complete:
            raise ValueError("invalid halo-window record")
        sample = tuple(map(int, match.groups()))
        if previous is None:
            if any(sample):
                raise ValueError("missing halo-window origin")
        else:
            delta = tuple(a-b for a, b in zip(sample, previous))
            elapsed, frames, draws, steps, blocks = delta
            if elapsed <= 0 or min(delta) < 0:
                raise ValueError("nonmonotonic halo-window sample")
            rows.append((sample[0], elapsed, frames, draws, steps, blocks,
                         f"{frames*1e6/elapsed:.3f}", f"{sample[1]*1e6/sample[0]:.3f}"))
        previous = sample
    if not complete or not previous[1] or not previous[2]:
        raise ValueError("incomplete halo-window measurement")
    fields = ("end_us", "interval_us", "frames", "draws", "steps", "blocks",
              "published_fps", "cumulative_fps")
    if clocks:
        if len(clocks) != len(rows)+1:
            raise ValueError("incomplete halo-clock measurement")
        fields += ("ticks", "flips", "copies", "targets", "vblank_reads", "vblank_acks",
                   "waits", "guest_seconds_per_host_second", "frames_per_guest_second",
                   "end_guest_seconds", "cumulative_guest_speed")
        for i, row in enumerate(rows):
            delta = tuple(a-b for a, b in zip(clocks[i+1][1:], clocks[i][1:]))
            ticks = delta[0]
            # The virtual TSC advances at 2 GHz, including idle jumps.
            rows[i] = row + delta + (f"{ticks/(row[1]*2000):.6f}",
                                     f"{row[2]*2e9/ticks:.3f}" if ticks else "",
                                     f"{clocks[i+1][1]/2e9:.6f}",
                                     f"{clocks[i+1][1]/(row[0]*2000):.6f}")
    writer = csv.writer(sys.stdout)
    writer.writerow(fields)
    writer.writerows(rows)


def user_gaps(log):
    """Group stalled intervals by starting address space, mode and 4 KiB code page."""
    groups = {}
    for line in log:
        if not line.startswith("user-gap "):
            continue
        match = re.fullmatch(
            r"user-gap stage=([234]) bits=(32|64) root=([0-9a-f]{1,16}) pc=([0-9a-f]{1,16}) "
            r"interval_ns=(\d+) steps=(\d+) blocks=(\d+)", line.strip())
        if not match:
            raise ValueError("invalid user-gap record")
        stage, bits, root, pc, ns, steps, blocks = match.groups()
        address = int(pc, 16)
        if address >= 1 << int(bits) or not int(steps):
            raise ValueError("inconsistent user-gap sample")
        key = stage, bits, hex(int(root, 16)), hex(address & ~4095)
        values = groups.setdefault(key, Counter())
        values.update(samples=1, interval_ns=int(ns), steps=int(steps), blocks=int(blocks))
    if not groups:
        raise ValueError("no user-gap samples found")
    writer = csv.writer(sys.stdout)
    writer.writerow(("stage", "bits", "root", "page", "samples", "interval_ns", "steps", "blocks"))
    for key, values in sorted(groups.items(), key=lambda item: -item[1]["interval_ns"]):
        writer.writerow((*key, values["samples"], values["interval_ns"], values["steps"], values["blocks"]))


def kernel_gaps(log, symbols):
    """Attribute periodic guest PCs to the nearest preceding text symbol."""
    names = {}
    for line in symbols:
        match = re.fullmatch(r"([0-9a-fA-F]{16}) (.) (.+)", line.strip())
        if match:
            addr, kind, name = match.groups()
            names[int(addr, 16)] = name if kind in "tT" else "unknown"
    addresses = sorted(names)
    if not any(name != "unknown" for name in names.values()):
        raise ValueError("missing kernel text symbols")
    rows = []
    for line in log:
        if not line.startswith("kernel-gap "):
            continue
        match = re.fullmatch(r"kernel-gap us=(\d+) stage=(\d+) intervals=(\d+) pcs=((?: [0-9a-f]{16})*)", line.strip())
        if not match:
            raise ValueError("invalid kernel-gap record")
        us, stage, intervals, pcs = match.groups()
        counts = Counter()
        for pc in pcs.split():
            index = bisect_right(addresses, int(pc, 16)) - 1
            counts[names[addresses[index]] if index >= 0 else "unknown"] += 1
        total = sum(counts.values())
        if not total <= int(intervals) <= 511 or not int(intervals):
            raise ValueError("inconsistent kernel-gap counts")
        for name, samples in counts.most_common() or [("none", 0)]:
            rows.append((int(us), stage, intervals, total, samples, name))
    if not rows:
        raise ValueError("no kernel-gap samples found")
    writer = csv.writer(sys.stdout)
    writer.writerow(("us", "stage", "intervals", "kernel_samples", "samples", "symbol"))
    writer.writerows(sorted(rows, key=lambda row: row[0], reverse=True))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=str)
    parser.add_argument("--mode", choices=MODES,
                        help="rank only the specified execution mode, across all guest processes")
    parser.add_argument("--frame-gaps", action="store_true",
                        help="export frame stalls and guest activity from PT_XNU_FRAME_PROFILE")
    parser.add_argument("--halo-window", action="store_true",
                        help="report frame publications during PT_XNU_HALO_SECONDS, including pauses")
    parser.add_argument("--user-gaps", action="store_true",
                        help="group stalled intervals by starting user address space and code page")
    parser.add_argument("--kernel-gaps", metavar="SYMBOLS",
                        help="rank kernel samples per stall using nm -arch x86_64 -n output")
    parser.add_argument("--retries", action="store_true",
                        help="rank causes of block exits requiring a precise step")
    parser.add_argument("--summary", action="store_true",
                        help="report exact translated and fallback counts for the entire run")
    parser.add_argument("--require-full", action="store_true",
                        help="fail if even one step used the precise path")
    parser.add_argument("--reject-decode", action="append", choices=sorted(set(FAMILIES) - {"event"}),
                        metavar="OPCODE", help="fail on a decode miss for this opcode in any mode (repeatable)")
    args = parser.parse_args()
    summary = args.summary or args.require_full
    reports = sum(bool(x) for x in (args.halo_window, args.frame_gaps, args.kernel_gaps, args.user_gaps))
    if reports and (reports > 1 or summary or args.mode or args.retries or args.reject_decode):
        parser.error("each frame report requires a separate invocation")
    if summary and (args.mode or args.retries):
        parser.error("full coverage requires the unfiltered profile")
    if args.reject_decode and (summary or args.mode or args.retries):
        parser.error("--reject-decode requires the unfiltered opcode ranking")
    with open(args.log, encoding="utf-8", errors="replace") as log:
        if args.halo_window:
            return halo_window(log)
        if args.user_gaps:
            return user_gaps(log)
        if args.kernel_gaps:
            with open(args.kernel_gaps, encoding="utf-8") as symbols:
                return kernel_gaps(log, symbols)
        if args.frame_gaps:
            return frame_gaps(log)
        # Validate totals for the entire run before filtering by guest mode.
        counts = read_profile(log, args.retries, summary)
    if summary:
        native, total, reasons = counts
        print(f"translated={native}/{total} precise={total-native} full={native == total}")
        for reason, count in reasons.most_common():
            print(f"{reason} {count}")
        if args.require_full and native != total:
            raise SystemExit(1)
        return
    selected = (args.mode,) if args.mode else MODES
    rows = []
    for reason, op in {(r, o) for r, o, m in counts if m in selected}:
        modes = [counts[reason, op, m] for m in selected]
        rows.append((sum(modes), reason, op, FAMILIES.get(op, ""), *modes))
    output = csv.writer(sys.stdout)
    output.writerow(("steps", "reason", "opcode", "family", *selected))
    output.writerows(sorted(rows, reverse=True))
    if args.reject_decode:
        misses = sorted(op for _, reason, op, *_ in rows
                        if reason == "decode" and op in args.reject_decode)
        if misses:
            raise SystemExit("decode misses for " + ", ".join(misses))


if __name__ == "__main__":
    main()
