"""Check the precise-step ranker with mixed guest processes and CPU modes."""
import csv
import io
import runpy
import sys
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import mock_open, patch

rank = runpy.run_path(str(Path(__file__).parent / 'jit/profile-map.py'))
PROFILE = """ARM64 translated=950/1000 (95%)
precise decode k64 0fb1 40
precise decode u32 0fb1 1
precise decode u32 0fc1 6
precise exit u64 8b 3
"""


class NativeProfileTests(unittest.TestCase):
    def rows(self, *args, data=PROFILE):
        stream = io.StringIO()
        with patch.object(sys, 'argv', ['profile-map.py', 'test.log', *args]), \
                patch('builtins.open', mock_open(read_data=data)), redirect_stdout(stream):
            rank['main']()
        return list(csv.DictReader(io.StringIO(stream.getvalue())))

    def test_hvf_budgets(self):
        cpu0 = "HVF cpu0 slice limit log2 (calls/budget stops): 4:5/3 5:5/1; budget stops with nothing run=2\n"
        cpu1 = "HVF cpu1 slice limit log2 (calls/budget stops): 17:14/1; budget stops with nothing run=0\n"
        first, second = self.rows("--hvf-budgets", data=cpu1 + cpu0)
        self.assertEqual(first, dict(cpu="0", calls="10", calls_under_32="5", budget_stops="4",
                                     empty_calls="2", empty_pct="20.0"))
        self.assertEqual(second["empty_calls"], "0")
        for bad in (PROFILE, cpu0 + cpu0, cpu0[:-3], cpu0.replace("run=2", "run=5"),
                    cpu0.replace("5/3", "5/6"), cpu0.replace("5:5", "4:5")):
            with self.assertRaises(SystemExit):
                self.rows("--hvf-budgets", data=bad)

    def test_av_gaps(self):
        def sample(us, frame, count, audible, active=1):
            return (f"halo-av us={us} frames={frame} draws=2 sectors=3 disk_us=4 input={count} "
                    f"nonzero={audible} rendered={count} missing=0 active={active}\n")
        data = (sample(0, 0, 10, 5) + sample(90000, 0, 20, 10) +
                sample(110000, 1, 30, 15) + sample(210000, 1, 40, 15) +
                sample(230000, 2, 50, 20) + sample(340000, 2, 50, 20, 0))
        gap, tail = self.rows("--av-gaps", data=data)
        self.assertEqual((gap["duration_us"], gap["input"], gap["nonzero"], gap["tail"]),
                         ("100000", "10", "0", "0"))
        self.assertEqual((tail["input"], tail["active_throughout"], tail["tail"]), ("0", "0", "1"))
        def work(us, n):
            return (f"halo-work us={us} cpu0={n} cpu1={2*n} user0=1 compat0=1 compile0_us=0 "
                    f"priming={n} starts={n} latency={2048 if n==1 else 1536}\n")
        first = work(0, 1) + sample(0, 0, 10, 5)
        last = work(130000, 2) + sample(130000, 0, 15, 10)
        row, = self.rows("--av-gaps", data=first + last)
        self.assertEqual((row["cpu0"], row["cpu1"], row["priming"], row["starts"]), ("1", "2", "1", "1"))
        for bad in (first + data, first + last + work(200000, 3), first + last.replace("us=130000", "us=1", 1)):
            with self.assertRaises(ValueError):
                self.rows("--av-gaps", data=bad)
        for bad in ("", data + data, data + sample(350000, 2, 51, 25), data + "halo-av partial"):
            with self.assertRaises(ValueError):
                self.rows("--av-gaps", data=bad)

    def test_scene_pcs(self):
        data = "Guest process Halo pid=42\n"
        for us, frame in [(0, 1), (110000, 1), (140000, 2), (160000, 3)]:
            data += (f"halo-av us={us} frames={frame} draws=1 sectors=0 disk_us=0 input=1 "
                     "nonzero=1 rendered=1 missing=0 active=1\n")
        data += ("scene-pc cpu=0 us=1000 pid=42 mode=2 pc=1234\n"
                 "scene-pc cpu=0 us=110000 pid=42 mode=2 pc=1234\n"
                 "scene-pc cpu=0 us=150000 pid=42 mode=2 pc=1234\n"
                 "scene-pc cpu=1 us=1000 pid=0 mode=1 pc=ffffff8000000000\n")
        out = io.StringIO()
        with redirect_stdout(out):
            rank["scene_pcs"](io.StringIO(data))
        first, outside, peer = csv.DictReader(io.StringIO(out.getvalue()))
        self.assertEqual((first["gap_start_us"], first["samples"], first["halo"]), ("0", "2", "1"))
        self.assertEqual(outside["gap_start_us"], "outside")
        self.assertEqual((peer["cpu"], peer["mode"], peer["halo"]), ("1", "k64", "0"))
        for bad in ("scene-pc truncated cpu=0", "scene-pc cpu=1 us=99 pid=42 mode=2 pc=1234"):
            with self.assertRaises(ValueError):
                rank["scene_pcs"](io.StringIO(data+bad))

    def test_scene_peers(self):
        data = "Guest process Halo pid=42\n"
        for us in (0, 200000):
            data += (f"halo-av us={us} frames=1 draws=1 sectors=0 disk_us=0 input=1 "
                     "nonzero=1 rendered=1 missing=0 active=1\n")
        data += ("scene-pc cpu=0 us=1000 pid=42 mode=2 pc=1234 thread=ab sectors=100\n"
                 "scene-pc cpu=0 us=5000 pid=42 mode=2 pc=1234 thread=ab sectors=18446744073709551615\n"
                 "scene-pc cpu=0 us=9000 pid=50 mode=2 pc=1234\n"
                 "scene-pc cpu=1 us=800 pid=42 mode=1 pc=5678 thread=cd sectors=100\n"
                 "scene-pc cpu=1 us=1300 pid=0 mode=1 pc=abcd\n")
        out = io.StringIO()
        with redirect_stdout(out):
            rank["scene_pcs"](io.StringIO(data), 0x1234)
        first, missing = csv.DictReader(io.StringIO(out.getvalue()))
        self.assertEqual((first["peer_pc"], first["peer_thread"], first["peer_delta_us"]),
                         ("0x5678", "cd", "-200"))
        self.assertEqual((first["thread"], first["sectors"]), ("ab", "100"))
        self.assertEqual((missing["peer_pc"], missing["sectors"]), ("", ""))

    def test_audio_window(self):
        start = ("CoreAudio ready host_us=20 produced=50 nonzero=20 queued=9 rendered=40 "
                 "callbacks=7 dropped=1 underruns=1 missing=12\n")
        end = ("CoreAudio done host_us=320 produced=66 nonzero=32 queued=1 rendered=64 "
               "callbacks=9 dropped=1 underruns=2 missing=14\n")
        complete = "Halo observation complete, audio frames=66 nonzero=32\n"
        data = start + complete + end
        row, = self.rows("--audio-window", data=data)
        self.assertEqual((row["rendered"], row["dropped"], row["missing"]), ("24", "0", "2"))
        prime = "Audio priming ready frames=100\n"
        refill = "Audio priming done frames=539\n"
        row, = self.rows("--audio-window", data=prime + start + complete + refill + end)
        self.assertEqual((row["priming"], row["gap_ms"]), ("439", "10.0"))
        self.assertNotIn("gap_ms", self.rows("--audio-window", data=data)[0])
        adjust = "Audio adjustment ready expanded=1 compressed=0 buffered=20\n"
        done = "Audio adjustment done expanded=4 compressed=0 buffered=23\n"
        row, = self.rows("--audio-window", data=adjust + start + complete + done + end)
        self.assertEqual(row["expanded"], "3")
        for bad in (prime + data, prime + start + complete + refill.replace("539", "99") + end,
                    data + data, start + end, complete + start + end, data.replace("rendered=64", "rendered=40"),
                    data.replace("missing=14", "missing=1"), adjust + data, data.replace("nonzero=32", "nonzero=20")):
            with self.assertRaises(ValueError):
                self.rows("--audio-window", data=bad)

    def test_halo_window(self):
        origin = "halo-window us=0 frames=0 draws=0 steps=0 blocks=0\n"
        run = "halo-window us=1500000 frames=18 draws=50 steps=200 blocks=22\n"
        pause = "halo-window us=2000000 frames=18 draws=50 steps=220 blocks=25\n"
        end = "Halo observation complete, audio frames=50100 nonzero=45000\n"
        data = origin + PROFILE + run + pause + end
        active, idle = self.rows("--halo-window", data=data)
        self.assertEqual(active["published_fps"], "12.000")
        self.assertEqual((idle["published_fps"], idle["cumulative_fps"]), ("0.000", "9.000"))
        self.assertEqual((idle["steps"], idle["blocks"]), ("20", "3"))
        for bad in (PROFILE, run + end, origin + end, origin + run, data + pause,
                    origin + run + run + end, data.replace("steps=220", "steps=199")):
            with self.assertRaises(ValueError):
                self.rows("--halo-window", data=bad)
        with patch.object(sys, "stderr", io.StringIO()), self.assertRaises(SystemExit):
            self.rows("--halo-window", "--user-gaps", data=data)

    def test_halo_clock(self):
        origin = "halo-window us=0 frames=0 draws=0 steps=0 blocks=0\n"
        zero = "halo-clock us=0 ticks=0 flips=0 copies=0 targets=0 reads=0 acks=0 waits=0\n"
        run = "halo-window us=1000000 frames=15 draws=180 steps=300 blocks=20\n"
        clock = "halo-clock us=1000000 ticks=500000000 flips=8 copies=2 targets=3 reads=4 acks=5 waits=6\n"
        end = "Halo observation complete, audio frames=50100 nonzero=45000\n"
        data = origin + zero + run + clock + end
        row, = self.rows("--halo-window", data=data)
        self.assertEqual((row["guest_seconds_per_host_second"], row["frames_per_guest_second"]),
                         ("0.250000", "60.000"))
        self.assertEqual(row["flips"], "8")
        # The VM can pause while host time continues. Keep that interval in
        # the total, and leave its undefined guest frame rate blank.
        paused = (run + clock).replace("us=1000000", "us=3000000")
        _, row = self.rows("--halo-window", data=data.replace(end, paused + end))
        self.assertEqual((row["ticks"], row["flips"], row["frames_per_guest_second"]),
                         ("0", "0", ""))
        self.assertEqual((row["end_guest_seconds"], row["cumulative_guest_speed"]),
                         ("0.250000", "0.083333"))
        for bad in (data.replace(clock, ""), data.replace(zero, ""), data.replace("acks=0", "acks=1"),
                    data.replace(clock, clock.replace("us=1000000", "us=2")), data + clock):
            with self.assertRaises(ValueError):
                self.rows("--halo-window", data=bad)

    def test_user_gaps(self):
        record = "user-gap stage=4 bits=32 root=a000 pc=ffff0010 interval_ns=500 steps=100 blocks=8\n"
        other = record.replace("a000", "b000")
        data = record + PROFILE + record.replace("0010", "0abc") + other + record.replace("stage=4", "stage=3")
        hot, second, third = self.rows("--user-gaps", data=data)
        self.assertEqual((hot["page"], hot["samples"], hot["interval_ns"], hot["blocks"]),
                         ("0xffff0000", "2", "1000", "16"))
        self.assertEqual((second["root"], third["stage"]), ("0xb000", "3"))
        for bad in (PROFILE, record.replace("pc=f", "pc=1f"), record.replace("steps=100", "steps=0"),
                    record.replace("root=a", "root=g")):
            with self.assertRaises(ValueError):
                self.rows("--user-gaps", data=bad)
        with patch.object(sys, "stderr", io.StringIO()), self.assertRaises(SystemExit):
            self.rows("--user-gaps", "--frame-gaps", data=data)

    def test_kernel_gaps(self):
        symbols = ["ffffff8000202000 T _first", "ffffff8000202100 T _second",
                   "ffffff8000202200 S _data"]
        record = ("kernel-gap us=250000 stage=3 intervals=5 pcs= ffffff8000202100 "
                  "ffffff80002021ff ffffff8000202200 ffffff8000201fff")
        empty = "kernel-gap us=150000 stage=2 intervals=1 pcs="
        stream = io.StringIO()
        with redirect_stdout(stream):
            rank["kernel_gaps"]([empty, record], symbols)
        rows = list(csv.DictReader(io.StringIO(stream.getvalue())))
        self.assertEqual([(r["symbol"], r["samples"]) for r in rows],
                         [("_second", "2"), ("unknown", "2"), ("none", "0")])
        self.assertEqual(rows[0]["kernel_samples"], "4")
        for bad in (record.replace("intervals=5", "intervals=3"), record + " bad"):
            with self.assertRaises(ValueError):
                rank["kernel_gaps"]([bad], symbols)

    def test_frame_gaps(self):
        record = ("frame-gap us=140000 sampled_us=136003 steps=90 user=62 compat=31 ticks=93 "
                  "compiled=100 flushes=0 recovery=3 exits=20 commands=4 sectors=8 kicks=1\n")
        data = record + PROFILE + record.replace("140000", "230000").replace("kicks=1", "kicks=1 stage=2")
        rows = self.rows('--frame-gaps', data=data)
        self.assertEqual([r['us'] for r in rows], ['230000', '140000'])
        self.assertEqual([r['stage'] for r in rows], ['2', '4'])
        self.assertEqual(rows[1]['sampled_us'], '136003')
        disk = record.rstrip() + " stage=3 disk_us=68000 write_us=65000 commit_us=61000 written=8\n"
        mixed = self.rows('--frame-gaps', data=disk + record)
        self.assertEqual(mixed[0]["disk_percent"], "50.00")
        self.assertEqual(mixed[1]["disk_percent"], "")
        for bad in (disk.replace("65000", "50000"), disk.replace("68000", "1000"), PROFILE, record[:-9], record.replace("compat=31", "compat=88")):
            with self.assertRaises(ValueError):
                self.rows('--frame-gaps', data=bad)
        with patch.object(sys, 'stderr', io.StringIO()), self.assertRaises(SystemExit):
            self.rows('--frame-gaps', '--require-full', data=data)

    def test_scheduling_samples(self):
        record = ("frame-gap us=200000 sampled_us=195000 steps=900 user=625 compat=310 ticks=50000 "
                  "compiled=110 flushes=0 recovery=3 exits=20 commands=4 sectors=8 kicks=1 stage=2 "
                  "disk_us=800 write_us=700 commit_us=400 written=10 "
                  "compile_us=19500 waits=4 cr3=8 irqs=11 faults=1 changed=30 refilled=28\n")
        row, = self.rows("--frame-gaps", data=record)
        self.assertEqual(row["kernel_steps"], "275")
        self.assertEqual(row["compile_percent"], "10.00")
        self.assertEqual(row["cr3"], "8")
        for bad in ("refilled=31", "refilled=-1", ""):
            with self.assertRaises(ValueError):
                self.rows("--frame-gaps", data=record.replace("refilled=28", bad))

    def test_opcode_regression(self):
        data = PROFILE.replace('0fb1 1', 'cf 1').replace('exit u64 8b', 'exit u64 0fae')
        with self.assertRaisesRegex(SystemExit, 'decode misses for cf'):
            self.rows('--reject-decode', '8e', '--reject-decode', 'cf', data=data)
        self.assertEqual(self.rows('--reject-decode', '0fae', data=data), self.rows(data=data))
        with patch.object(sys, 'stderr', io.StringIO()):
            for args in [('--mode', 'k64'), ('--summary',), ('--retries',), ('--reject-decode', 'typo')]:
                with self.assertRaises(SystemExit) as error:
                    self.rows('--reject-decode', 'cf', *args, data=data)
                self.assertEqual(error.exception.code, 2)

    def test_default_columns(self):
        rows = self.rows()
        self.assertEqual([row['steps'] for row in rows], ['41', '6', '3'])
        self.assertEqual(list(rows[0])[-4:], ['k64', 'u64', 'u32', 'k32'])

    def test_ranks_selected_mode_only(self):
        rows = self.rows('--mode', 'u32')
        self.assertEqual([(row['family'], row['steps']) for row in rows],
                         [('XADD', '6'), ('CMPXCHG', '1')])
        self.assertNotIn('k64', rows[0])
        self.assertEqual(self.rows('--mode', 'k32'), [])

    def test_validates_unselected_counts(self):
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            self.rows('--mode', 'u32', data=PROFILE.replace('0fb1 40', '0fb1 39'))

    def test_retry_totals_and_filtering(self):
        data = PROFILE + 'retry u64 8b index 2\nretry u64 8b changed 1\n'
        self.assertEqual(self.rows(data=data), self.rows())
        rows = self.rows('--retries', '--mode', 'u64', data=data)
        self.assertEqual([(row['reason'], row['steps']) for row in rows],
                         [('index', '2'), ('changed', '1')])
        self.assertEqual(self.rows('--retries', '--mode', 'u32', data=data), [])
        for incomplete in (PROFILE, data.replace('index 2', 'index 1'),
                           data.replace('u64 8b changed', 'u32 8b changed')):
            with self.assertRaisesRegex(ValueError, 'retry breakdown'):
                self.rows('--retries', '--mode', 'u32', data=incomplete)

    def test_summary_checks_precise_and_retry_totals(self):
        with self.assertRaisesRegex(ValueError, 'retry breakdown'):
            self.rows('--summary')
        with self.assertRaisesRegex(ValueError, 'inconsistent precise total'):
            self.rows('--require-full', data="ARM64 translated=42/42 (100%) precise=1\n")
        data = PROFILE.replace('(95%)', '(95%) precise=50') + 'retry u64 8b split 3\n'
        with self.assertRaises(SystemExit) as err:
            self.rows('--require-full', data=data)
        self.assertEqual(err.exception.code, 1)

    def test_full_requires_exact_count(self):
        almost = "ARM64 translated=999999/1000000 (100.00%)\nprecise guard k64 event 1\n"
        with self.assertRaises(SystemExit) as err:
            self.rows('--require-full', data=almost)
        self.assertEqual(err.exception.code, 1)
        self.assertEqual(self.rows('--require-full', data="ARM64 translated=42/42 (100%)\n"), [])
        for malformed in ("0/0", "42/41"):
            with self.assertRaises(ValueError):
                self.rows('--require-full', data="ARM64 translated=" + malformed + "\n")
