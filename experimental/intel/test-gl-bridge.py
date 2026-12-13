"""Build and run the fixed-function OpenGL bridge on an Apple silicon host."""
import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import re
import socket
import subprocess
import tempfile

from vm_storage import require_nonboot, vm_root


FRAME = 480 * 360 * 4


def compare_scenes(local, remote):
    for data in (local, remote):
        if len(data) != 3 * FRAME:
            raise ValueError(f"Expected three RGBA captures, got {len(data)} bytes")
    seen = set()
    for i, name in enumerate(("triangles", "fan", "strip")):
        a, b = (buf[i*FRAME:(i+1)*FRAME] for buf in (local, remote))
        rgb = a[0::4] + a[1::4] + a[2::4]
        if rgb in seen:
            raise ValueError(f"{name}: repeated scene")
        seen.add(rgb)
        colors = {a[j:j+3] for j in range(0, FRAME, 4)}
        if len(colors) < 1000:
            raise ValueError(f"{name}: missing gradient")
        # The guest pixel format has no guaranteed alpha channel.
        errors = [max(abs(a[j+k] - b[j+k]) for k in range(3))
                  for j in range(0, FRAME, 4)]
        bad = sum(e > 1 for e in errors)
        print(f"{name}: {bad}/{len(errors)} pixels outside tolerance, max RGB delta {max(errors)}")
        if bad:
            raise ValueError(f"{name}: RGB delta above one")


def save_scenes(top_down):
    folder = Path(tempfile.mkdtemp(prefix='gl-scenes-', dir=vm_root()))
    for i, name in enumerate(('octahedron', 'fan', 'strip')):
        rgba = top_down[i*FRAME:(i+1)*FRAME]
        rgb = bytearray(480 * 360 * 3)
        for c in range(3):
            rgb[c::3] = rgba[c::4]
        (folder / f'{name}.ppm').write_bytes(b'P6\n480 360\n255\n' + rgb)
    print(f"Verified host images in {folder}")


def receive(sender):
    with sender.accept()[0] as client:
        client.settimeout(30)
        with client.makefile("rb") as stream:
            return stream.read(3 * FRAME + 1)


def read_report(sender):
    # The guest writes the four runs to one stream with stderr merged.
    sender.settimeout(60)
    with sender.accept()[0] as client:
        client.settimeout(90)
        with client.makefile('rb') as stream:
            data = stream.read(16385)
    if len(data) > 16384:
        raise ValueError("Oversized timing report")
    return data.decode('ascii')


def benchmark_report(log, display=False):
    # Native, bridge, bridge, native. Require successful presentation and
    # all host frames for the two offloaded runs before reporting results.
    reports = log.split("Benchmark ")
    if len(reports) != 5 or "Host disconnected" in log or "Host unavailable" in log:
        raise ValueError("Incomplete benchmark or local fallback")
    if display and (log.count("Host display acknowledged first frame") != 2 or
                    len(re.findall(r"^Mean pixels submitted (\d+)$", log, re.M)) != 2 or
                    log.count("Mean pixels submitted 0\n") != 2):
        raise ValueError("Host display was not active for both runs")
    rows = []
    for mode, part in zip(("local", "bridge", "bridge", "local"), reports[1:]):
        match = re.match(r"240 frames in (\d+\.\d+) seconds\n", part)
        received = re.findall(r"^Ptolemy received (\d+) host frames$", part, re.M)
        if (not match or float(match[1]) <= 0 or
                part.count("Presented 240 frames using ") != 1 or
                received != (["240"] if mode == "bridge" else [])):
            raise ValueError("Invalid benchmark frame count, mode or time")
        seconds = float(match[1])
        if display and mode == "bridge":
            mode = "host"
        rows.append(f"{mode},240,{seconds:.6f},{240/seconds:.3f}")
    print("mode,frames,guest_seconds,frames_per_guest_second")
    print("\n".join(rows))
    return [240, 240]


def read_timings(sender, runs=False):
    log = read_report(sender)
    received = re.findall(r'^Ptolemy received (\d+) host frames$', log, re.M)
    presented = re.findall(r'^Presented (\d+) frames using ', log, re.M)
    timings = re.findall(r'^Mean ms geometry (\d+\.\d+) exchange (\d+\.\d+) decode (\d+\.\d+) '
                         r'draw (\d+\.\d+)\nMean pixels submitted (\d+)$', log, re.M)
    if len(timings) != 4 or len(received) != 4 or received != presented or "0" in received:
        raise ValueError("Missing guest timings or local fallback")
    print("mode,frames,pixels,geometry_ms,exchange_ms,decode_ms,draw_ms")
    labels = ('runs', 'mixed') if runs else ('bounded', 'bands')
    for mode, frames, values in zip(labels + labels[::-1], received, timings):
        print(','.join((mode, frames, values[4], *values[:4])))
    return list(map(int, received))


def deliver(work, port, options):
    name = "pt-shapes" if options.shapes else "pt-cube"
    guest = work / name
    subprocess.run(['clang', '-arch', 'x86_64', '-mmacosx-version-min=10.6',
                    '-nostdlib', '-Wl,-e,_start', '-Wl,-no_pie', '-Wall', '-O2',
                    '-lSystem', '-framework', 'Cocoa', '-framework', 'OpenGL',
                    '-lobjc', *(['-DPT_SHAPES'] if options.shapes else []),
                    *([] if options.library else [f'-DPT_GL_HOST={port}']), 'guest-window.m', 'guest-start.s',
                    '-o', guest], check=True)
    files = [guest]
    if options.library:
        dylib = work / 'pt.dylib'
        subprocess.run(['clang', '-arch', 'x86_64', '-mmacosx-version-min=10.6', '-dynamiclib',
                        '-O2', '-Wall', '-Werror', '-framework', 'OpenGL', f'-DPT_GL_PORT={port}',
                        'gl-library.c', '-o', dylib], check=True)
        files.append(dylib)
    with socket.socket() as sender:
        sender.bind(('127.0.0.1', 0))
        sender.listen(2)
        sender.settimeout(210)
        print('Run in the disposable installer Terminal within three minutes', flush=True)
        source = f"/dev/tcp/10.0.2.2/{sender.getsockname()[1]}"
        command = f"cd /var/tmp && cat < {source} > {name} && chmod +x {name} && "
        if options.library:
            command += f"cat < {source} > pt.dylib && "
            if options.parity:
                command += f"PT_CAPTURE=1 ./{name} 3>{source} && "
                command += "PT_SCENES=1 " if options.display else "PT_CAPTURE=1 "
            if options.overlay:
                command += "PT_OVERLAY=1 "
            if options.display:
                command += "PT_HOST_DISPLAY=1 "
            command += "DYLD_INSERT_LIBRARIES=./pt.dylib "
        if options.bands and not options.compare:
            command += "PT_GL_BANDS=1 "
        if options.verify:
            command += "PT_GL_VERIFY=1 "
        if options.benchmark:
            setup, _, launch = command.rpartition(' && ')
            local = f"PT_BENCH=1 ./{name}"
            remote = f"PT_BENCH=1 {launch}./{name}"
            print(f"{setup} && ( {local} && {remote} && {remote} && {local} ) >{source} 2>&1", flush=True)
        elif options.compare:
            # Each process gets the same library and GL workload. Reverse
            # the order in the second pair to reduce warm-up bias.
            setup, _, launch = command.rpartition(' && ')
            if options.compare_runs:
                order, flags, report = "1 2 3 4", "PT_GL_FULL=0 PT_GL_BANDS=1", f" >{source} 2>&1"
            elif options.bands:
                order, flags, report = "0 1 1 0", "PT_GL_FULL=0 PT_GL_BANDS=$f", f" >{source} 2>&1"
            else:
                order, flags, report = "1 0 0 1", "PT_GL_FULL=$f PT_GL_BANDS=0", ""
            print(f"{setup} && for f in {order}; do {flags} {launch}./{name}; done{report}", flush=True)
        else:
            print(command + f"./{name}" + (f" 3>{source}" if options.parity and not options.display else ""), flush=True)
        for file in files:
            client, _ = sender.accept()
            with client:
                client.settimeout(8)
                client.sendall(file.read_bytes())
        if options.benchmark:
            return benchmark_report(read_report(sender), options.display)
        if options.compare and (options.bands or options.compare_runs):
            return read_timings(sender, options.compare_runs)
        if options.parity:
            sender.settimeout(45)
            local = receive(sender)
            if options.display:
                (work / 'local.rgba').write_bytes(local)
            else:
                compare_scenes(local, receive(sender))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--reference', action='store_true', help='Use CPU rasterization instead of Metal')
    parser.add_argument('--guest', action='store_true', help='Serve the demo to a running NAT guest')
    parser.add_argument('--library', action='store_true', help='Use a separate GL library and compressed frames')
    parser.add_argument('--compare', action='store_true', help='Compare full and bounded pixel draws in four runs')
    parser.add_argument('--verify', action='store_true', help='Compare the first guest back buffer to the host pixels')
    parser.add_argument('--shapes', action='store_true', help='Run smooth triangles, fan and strip scenes')
    parser.add_argument('--parity', action='store_true', help='Compare three local and bridged scenes')
    parser.add_argument('--bands', action='store_true',
                        help='Trim empty columns per band, or compare against a single rectangle')
    parser.add_argument('--compare-runs', action='store_true',
                        help='Compare plain runs with mixed literal and run encoding over four runs')
    parser.add_argument('--benchmark', action='store_true',
                        help='Time 240 identical frames locally and through the bridge without event waits')
    display = parser.add_mutually_exclusive_group()
    display.add_argument('--host-display', action='store_true', help='Present in a separate host window')
    display.add_argument('--overlay', action='store_true', help='Publish to PT_GL_OVERLAY for the desktop preview')
    display.add_argument('--offscreen', action='store_true', help='Build host images without a window')
    parser.add_argument('--save-scenes', action='store_true', help='Keep verified host images on the VM volume')
    options = parser.parse_args()
    options.display = options.host_display or options.offscreen or options.overlay
    if options.overlay:
        if not os.getenv("PT_GL_OVERLAY"):
            parser.error('--overlay requires PT_GL_OVERLAY set to a private directory')
        if options.benchmark or options.parity:
            parser.error('Use --offscreen for isolated parity and timing')
        folder = require_nonboot(os.environ['PT_GL_OVERLAY'])
        if not folder.is_dir():
            parser.error('PT_GL_OVERLAY must point to an existing private directory')
        overlay = folder / 'gl.rgba'

    if options.save_scenes and not (options.display and options.parity):
        parser.error('--save-scenes requires --parity and --host-display or --offscreen')
    if options.display:
        if options.compare or options.compare_runs or options.bands or options.verify:
            parser.error('Host presentation has no guest pixel return. Use --parity for host verification.')
        options.guest = options.library = True
    if options.benchmark:
        if options.compare or options.compare_runs or options.bands or options.verify or options.parity:
            parser.error('--benchmark only accepts --shapes and renderer selection')
        options.guest = options.library = True
    if options.compare_runs:
        if options.compare or options.bands:
            parser.error('--compare-runs cannot be combined with --compare or --bands')
        options.compare = options.guest = options.library = True
    if options.parity:
        if options.compare:
            parser.error('--parity cannot run with --compare')
        options.library = options.guest = options.shapes = True
    if options.bands and not options.library:
        parser.error('--bands requires --library')
    if options.shapes and not options.library:
        parser.error('--shapes requires --library')
    if options.verify and not options.library:
        parser.error('--verify requires --library')
    if options.compare and not options.library:
        parser.error('--compare requires --library')
    if options.library and not options.guest:
        parser.error('--library requires --guest')
    os.chdir(Path(__file__).resolve().parent)
    with ExitStack() as resources, tempfile.TemporaryDirectory(dir=vm_root()) as folder:
        work = Path(folder)
        os.environ['TMPDIR'] = folder + '/'
        exe = work / 'gl-host'
        subprocess.run(['clang', '-Wall', '-Werror', '-O2', '-fobjc-arc', '-framework',
                        'Metal', '-framework', 'AppKit', 'gl-host.m', '-o', exe], check=True)
        args = [exe] + (['--reference'] if options.reference else [])
        if not options.guest:
            return subprocess.run(args, timeout=30).returncode
        if options.benchmark:
            args.append('--benchmark')
        if options.compare:
            args.append('--compare-runs' if options.compare_runs else '--compare')
        env = os.environ.copy()
        env.pop('PT_DISPLAY_CAPTURE', None)
        env.pop('PT_OVERLAY_FD', None)
        descriptors = ()
        if options.overlay:
            try:
                shared = resources.enter_context(overlay.open('xb'))
            except FileExistsError:
                parser.error('Overlay already exists. Choose a separate directory for this session.')
            resources.callback(overlay.unlink, missing_ok=True)
            descriptors = (shared.fileno(),)
            env['PT_OVERLAY_FD'] = str(shared.fileno())
        if options.display:
            args.append('--host-display' if options.host_display else '--offscreen')
            if options.parity:
                env['PT_DISPLAY_CAPTURE'] = str(work / 'host.rgba')
        elif options.library:
            args.append('--packed')
        with subprocess.Popen(args + ['--serve'], stdout=subprocess.PIPE, text=True, env=env, pass_fds=descriptors) as host:
            try:
                rendered = []
                expected = None
                for line in host.stdout:
                    if line.startswith('PORT '):
                        expected = deliver(work, int(line.split()[1]), options)
                    else:
                        if line.startswith('Rendered '):
                            rendered.append(int(line.split()[1]))
                        print(line, end='', flush=True)
                result = host.wait()
                if result != 0:
                    return result
                if expected is not None and expected != rendered:
                    raise RuntimeError(f"Guest frames {expected} differ from host batches {rendered}")
                if options.parity and rendered != [3]:
                    raise RuntimeError(f"Expected three host batches, received {rendered}")
                if options.parity and options.display:
                    top_down = (work / 'host.rgba').read_bytes()
                    if len(top_down) != 3 * FRAME:
                        raise ValueError('Missing host display capture')
                    stride = 480 * 4
                    bottom_up = b''.join(top_down[i:i+stride] for base in range(0, len(top_down), FRAME)
                                         for i in range(base+FRAME-stride, base-1, -stride))
                    compare_scenes((work / 'local.rgba').read_bytes(), bottom_up)
                    if options.save_scenes:
                        save_scenes(top_down)
                return result
            finally:
                if host.poll() is None:
                    host.kill()


if __name__ == '__main__':
    raise SystemExit(main())
