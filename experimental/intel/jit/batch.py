"""Compare repeated linked calls with identical x86 execution under QEMU."""
from pathlib import Path
import os
import random
from statistics import median
import struct
import subprocess
import time

from handoff import HERE, STACK_FRAME, boot, compile_caller
from soak import compare
from replay import check_invalid, replay
from test_function_flags import reference


def program(version, caller=0):
    # CALL through an eight-entry table. The alternate table contains a
    # guest-only callee at index 5. Version 1 faults after CALL at index 4.
    call = bytes.fromhex('ff54d6') + bytes([64 if version == 2 else 0])
    load = bytes.fromhex('4c8b84d3 e0000000') if version == 1 else b'\x90' * 8
    # Advance and wrap the index. Pass this return value to the next call.
    tail = bytes.fromhex('488d5201 83e207 4883c0') + bytes([7 + caller]) + bytes.fromhex('4889c7 c3')
    body = (call + load + tail).ljust(32, b'\x90')
    first = bytes.fromhex('488d4711 480fc8 c3')
    second = bytes.fromhex('488d470d c3' if version == 3 else '488d4705 c3')
    return body + first.ljust(16, b'\x90') + second


IMAGES = [program(i) for i in range(3)]
PARTS = [(0, 27), (32, 40), (48, 53)]
MASK = (1 << 64) - 1


def prepare(plan, passes, images=IMAGES, chain=False, retry=0, after=1, shared=False):
    offsets = [sum(map(len, images[:i])) for i in range(len(images))]
    Path('images.bin').write_bytes(b''.join(images))
    Path('schedule.bin').write_bytes(b''.join(
        struct.pack('<QHBB', 0x9000, offsets[version], len(images[version]), count) for version, count in plan))
    subprocess.run(['nasm', '-DHANDOFF', '-DDISPATCH', '-DSTACK', '-DCALLBACK', '-DTABLE',
                    '-DREUSE', '-DBATCH', *(['-DSHARED'] if shared else []), *(['-DCHAIN'] if chain else []),
                    *([f'-DRETRY={retry}', f'-DAFTER={after}'] if retry else []), '-DDELTA', f'-DSOAK={passes}', '-I', str(HERE) + '/',
                    '-f', 'bin', HERE / 'guest.asm', '-o', 'swap.img'], check=True)
    with Path('swap.img').open('ab') as image:
        image.truncate(1024 * 1024)


def step(frame, version, caller=0):
    ram = STACK_FRAME - 256
    index = struct.unpack_from('<Q', frame, 24)[0]
    arg = struct.unpack_from('<Q', frame, 64)[0]
    if version == 2 and index == 5:
        value = arg + 9
    elif index & 1:
        value = int.from_bytes(((arg + 17) & MASK).to_bytes(8, 'little'), 'big')
    else:
        value = arg + (13 if version == 3 else 5)
    flags, result = reference('add', value & MASK, 7 + caller, 64, 2)
    struct.pack_into('<QQ', frame, 0, flags, result)
    struct.pack_into('<Q', frame, 24, (index+1) % 8)
    struct.pack_into('<Q', frame, 64, result)
    struct.pack_into('<Q', frame, ram+240, 0x9004 + caller*64)
    if version == 1:
        # The fixture initializes one word outside the worker window.
        word = frame[ram+224+index*8:ram+232+index*8] if index < 4 else struct.pack('<Q', 123)
        frame[40:48] = word


def run(plan, passes, native, images=IMAGES, parts=PARTS, chain=False, window=0, shared=False):
    schedule = plan * passes
    calls = [(0x9000, images[v]) for v, _ in schedule]
    metrics = {}
    options = dict(size=STACK_FRAME, segments=parts, reuse=True, delta=True, metrics=metrics,
                   batches=[n for _, n in schedule], window=window, shared=shared)
    start = time.monotonic()
    if native:
        with subprocess.Popen(['./jit', '--linked-chain' if chain else '--linked-batch'], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, bufsize=0) as worker:
            try:
                frames, routes = boot(calls, worker, **options)
                worker.stdin.close()
                if worker.wait(timeout=5):
                    raise RuntimeError('batch worker failed')
            finally:
                if worker.poll() is None:
                    worker.kill()
    else:
        frames, routes = boot(calls, **options)
    elapsed = time.monotonic() - start
    print(f'{"worker" if native else "control"} {len(frames)} handoffs, '
          f'{metrics["wire"]} bytes, {elapsed:.3f}s, {routes[:24]}', flush=True)
    metrics["seconds"] = elapsed
    return frames, routes, metrics


def chain_images():
    images = [program(v).ljust(64, b'\x90') + program(v, 1)[:27] for v in range(4)]
    return images, PARTS + [(64, 91)]


def check(plan, passes, reference_frames=None, *, chain=False):
    images, parts = chain_images() if chain else (IMAGES, PARTS)
    prepare(plan, passes, images, chain)
    control, _, _ = run(plan, passes, False, images, parts, chain)
    native, routes, metrics = run(plan, passes, True, images, parts, chain)
    previous = None
    position = 0
    for turn, (version, count) in enumerate(plan * passes):
        entry, result = control[turn]
        compare(turn, 'entry', entry, native[turn][0])
        compare(turn, 'continuation', result, native[turn][1])
        if previous is not None:
            compare(turn, 'feedback', previous, entry)
        if reference_frames is not None:
            compare(turn, 'single entry', reference_frames[position][0], entry)
            compare(turn, 'single result', reference_frames[position+count-1][1], result)
        position += count
        done, returned = metrics['prefixes'][turn]
        if reference_frames is not None and done:
            compare(turn, 'last native return', reference_frames[position-count+done-1][1], returned)
        frame = bytearray(entry)
        stop = count
        for i in range(count):
            index = struct.unpack_from('<Q', frame, 24)[0]
            if stop == count and ((version == 1 and index >= 4) or (version == 2 and index == 5)):
                stop = i
            caller = (frame[8] >> 3) & 1 if chain else 0
            if chain:
                metrics.setdefault('choices', set()).add((caller, i < stop))
            step(frame, version, caller)
            if i+1 == done:
                compare(turn, 'committed prefix', frame, returned)
        compare(turn, 'modeled result', frame, result)
        previous = result
        route = ('F' if version == 1 else 'U') if stop < count else (
            'C' if turn == 0 or plan[(turn-1) % len(plan)][0] != version else 'H')
        if done != stop or routes[turn] != route:
            raise RuntimeError(f'turn {turn} expected {route}/{stop}, got {routes[turn]}/{done}')
    return control, metrics


def check_compiled(mode):
    # A pinned Clang object supplies three independent images. The outer
    # caller leaves wrap(x) in RDI, which becomes the next input. Saved
    # RAX differs from RDI after the first invocation.
    code, wrap = compile_caller(mode)
    mix = 32 if mode == 'O2' else 20
    images = [code]
    parts = [(0, 20), (mix, mix+8), (wrap, len(code))]
    widths = [1, 2, 3, 7, 15, 31, 63, 64]
    plan = [(0, width) for width in widths]
    passes = 8
    prepare(plan, passes, images)
    control, _, _ = run(plan, passes, False, images, parts)
    native, routes, metrics = run(plan, passes, True, images, parts)
    if routes != 'C' + 'H' * (len(control)-1):
        raise RuntimeError('compiled batch did not stay resident')

    def swap(x):
        return int.from_bytes(((x+17) & MASK).to_bytes(8, 'little'), 'big')

    frame = bytearray(control[0][0])
    for turn, count in enumerate(widths * passes):
        compare(turn, 'compiled input', frame, control[turn][0])
        compare(turn, 'compiled worker input', frame, native[turn][0])
        for _ in range(count):
            saved = struct.unpack_from('<Q', frame, 8)[0]
            arg = struct.unpack_from('<Q', frame, 64)[0]
            first = (swap(arg) + 3) & MASK
            flags, answer = reference('add', swap(first), 7, 64, 2)
            struct.pack_into('<QQQ', frame, 0, flags, answer, saved)
            struct.pack_into('<Q', frame, 64, first)
            struct.pack_into('<4Q', frame, STACK_FRAME-40, 0x9000+wrap+6, saved, 0x900e, saved)
        done, returned = metrics['prefixes'][turn]
        if done != count:
            raise RuntimeError(f'incomplete compiled batch at {turn}')
        compare(turn, 'compiled worker', frame, returned)
        compare(turn, 'compiled QEMU', frame, control[turn][1])
        compare(turn, 'compiled continuation', frame, native[turn][1])
    print(f'PASS: {mode} {passes*sum(widths)} nested caller invocations in {len(control)} batches')


def check_mixed(trials):
    # Different widths rotate the starting callback index across passes.
    # Keep the first three rows stable to exercise resident code reuse.
    rng = random.Random(106)
    calls = partial = zero = 0
    for _ in range(trials):
        plan = [(0, 1), (0, 2), (0, 64), (1, 4)]
        plan.extend((rng.randrange(3), rng.randint(1, 64)) for _ in range(20))
        _, stats = check(plan, 5)
        for (_, limit), (done, _) in zip(plan * 5, stats['prefixes'], strict=True):
            calls += limit
            partial += 0 < done < limit
            zero += done == 0
    if not partial or not zero:
        raise RuntimeError('missing mixed batch recovery paths')
    print(f'PASS: {trials*120} mixed batches, {calls} invocations, {partial} partial, {zero} zero')


def check_retry():
    check_invalid()
    # With no worker every request completes just one local call, giving
    # an independent QEMU frame for every possible return and restart.
    plan = [(2, 64), (1, 16), (0, 4), (0, 4), (3, 7), (2, 17)]
    passes = 4
    _, original = check(plan, passes, chain=True)
    images, parts = chain_images()
    fixed = compare_retry(plan, passes, images, parts, original)
    if fixed[1][0] != fixed[2][0] or fixed[2][1] >= fixed[1][1]:
        raise RuntimeError('adaptive retry lost coverage or did not reduce handoffs')

    # Start at the beginning of a fault cluster. A wide last window
    # deliberately crosses back into supported calls.
    edge = compare_retry([(0, 4), (1, 12), (2, 16), (2, 8)], 2, images, parts)
    if edge[4][0] >= edge[1][0]:
        raise RuntimeError('missed the backoff coverage tradeoff')

    # A load outside the native window on every call, followed by
    # intermittent faults and a fully native row. Exercise cap and reset.
    images.append(images[1].replace(bytes.fromhex('e0000000'), bytes.fromhex('00010000')))
    stress = [(4, 64), (4, 3), (1, 17), (2, 33), (0, 11)]
    dense = compare_retry(stress, 2, images, parts)
    if dense[8][1] >= dense[1][1] // 2:
        raise RuntimeError('no sustained miss reduction')


def compare_retry(plan, passes, images, parts, original=None):
    # Keep instruction addresses identical for all caps. The guest-only
    # run always uses one local invocation per request.
    prepare(plan, passes, images, chain=True, retry=1)
    singles = [(v, n) for v, width in plan for n in range(width, 0, -1)]
    trace, _, _ = run(singles, passes, False, images, parts, chain=True)
    rounds = int(os.environ.get('PT_JIT_RETRY_ROUNDS', '1'))
    if not 1 <= rounds <= 25:
        raise ValueError('PT_JIT_RETRY_ROUNDS must be 1..25')
    policies = [(1, 1), (2, 1), (4, 1), (8, 1), (8, 4)]
    results, timings = {}, {}
    for trial in range(rounds):
        # Rotate which policy runs first across successive boots.
        offset = trial % len(policies)
        for cap, after in policies[offset:] + policies[:offset]:
            prepare(plan, passes, images, chain=True, retry=cap, after=after)
            key = cap if after == 1 else 'delayed'
            counts, live, native = verify_retry(plan, passes, images, parts, trace, cap, after, original)
            if results.setdefault(key, counts) != counts:
                raise RuntimeError('inconsistent retry counts across boots')
            timings.setdefault(key, []).append((live, native))
    if rounds > 1:
        for key, samples in timings.items():
            live, native = zip(*samples)
            print(f'MEDIAN: {len(trace)} calls, policy {key}, {rounds} runs, '
                  f'{median(live)*1000:.2f} ms live, {median(native):.0f} ns native replay')
    if results['delayed'][0] != results[1][0]:
        raise RuntimeError('delayed retry lost supported calls in fixture')
    return results


def retry_schedule(plan, passes, trace, cap, after):
    requests, stops = [], []
    baseline = recovered = pos = 0
    for version, width in plan * passes:
        left = width
        empty = 0
        while left:
            requests.append((version, left))
            done = 0
            while done < left:
                index = trace[pos+done][0][24]
                if version == 4 or (version == 1 and index >= 4) or (version == 2 and index == 5):
                    break
                done += 1
            if left == width:
                baseline += done
            else:
                recovered += done
            empty = 0 if done else empty + 1
            local = min(left-done, cap, 1 << max(0, empty-after))
            stops.append((done, local))
            pos += done + local
            left -= done + local

    return requests, stops, baseline, recovered


def validate_retry(requests, stops, trace, frames, routes, metrics):
    pos = 0
    for turn, ((version, limit), (expected, local), (done, returned)) in enumerate(
            zip(requests, stops, metrics['prefixes'], strict=True)):
        if done != expected or (done < limit and routes[turn] != ('U' if version == 2 else 'F')):
            raise RuntimeError(f'incorrect retry at {turn}: {routes[turn]}/{done}, expected {expected}')
        compare(turn, 'retry input', trace[pos][0], frames[turn][0])
        if done:
            compare(turn, 'retry prefix', trace[pos+done-1][1], returned)
        pos += done + local
        compare(turn, 'retry result', trace[pos-1][1], frames[turn][1])
    if pos != len(trace):
        raise RuntimeError('incomplete retry trace')


def verify_retry(plan, passes, images, parts, trace, cap, after, original):
    requests, stops, baseline, recovered = retry_schedule(plan, passes, trace, cap, after)
    frames, routes, metrics = run(requests, 1, True, images, parts, chain=True)
    validate_retry(requests, stops, trace, frames, routes, metrics)
    pos = len(trace)
    if original and baseline != sum(n for n, _ in original['prefixes']):
        raise RuntimeError('initial native runs differ from whole-remainder fallback')
    if not recovered:
        raise RuntimeError('incomplete retry trace')
    elapsed = replay(images, parts, requests, frames, routes, metrics['prefixes'])
    print(f'PASS: {pos} calls, retry cap {cap} after {after}, {baseline+recovered} native, '
          f'{pos-baseline-recovered} local, {len(requests)} handoffs, {metrics["wire"]} bytes, '
          f'{elapsed:.0f} ns native replay')
    return (baseline+recovered, len(requests)), metrics["seconds"], elapsed


def check_chain_trace():
    # The single-call control exposes the precise frame that must be
    # returned before QEMU executes the first unsupported invocation.
    plan = [(0, 1), (0, 7), (1, 8), (2, 8), (3, 4)]
    singles = [(v, 1) for v, width in plan for _ in range(width)]
    trace, _ = check(singles, 8, chain=True)
    _, stats = check(plan, 8, trace, chain=True)
    partial = sum(0 < done < width for (_, width), (done, _) in
                  zip(plan * 8, stats['prefixes'], strict=True))
    if not partial:
        raise RuntimeError('no partial chain in single-call comparison')
    print(f'PASS: {len(trace)} single-call QEMU frames, {partial} partial chain returns')


def check_chain():
    # Replace a shared callee at the same address. Force both a load fault
    # and an unknown target before returning to the original directory.
    plan = [(0, 64), (0, 1), (3, 63), (3, 64), (1, 4), (1, 8),
            (2, 8), (2, 5), (2, 3), (0, 8), (3, 9), (0, 7)]
    passes = 8
    _, stats = check(plan, passes, chain=True)
    if len(stats['choices']) != 4:
        raise RuntimeError('missing caller on native or fallback path')
    counts = [n for n, _ in stats['prefixes']]
    total = sum(n for _, n in plan) * passes
    if not {0, 4, 5, 64}.issubset(counts):
        raise RuntimeError('missing chain stop position')
    rng = random.Random(1064)
    mixed = [(0, 1), (0, 64)] + [(rng.randrange(4), rng.randint(1, 64)) for _ in range(22)]
    _, extra = check(mixed, passes, chain=True)
    counts.extend(n for n, _ in extra['prefixes'])
    total += sum(n for _, n in mixed) * passes
    print(f'PASS: {total} result-selected calls, {sum(counts)} native, '
          f'{total-sum(counts)} QEMU, both callers on each engine')


def main():
    check_retry()
    check_chain_trace()
    check_chain()
    for mode in ('Oz', 'O2'):
        check_compiled(mode)
    # Include a failure at the first invocation and another at the last.
    recovery = [(0, 4), (1, 4), (1, 5), (2, 3), (2, 6), (0, 2),
                (1, 8), (1, 8), (2, 8), (2, 8), (0, 64), (0, 8)]
    _, recovery_stats = check(recovery, 8)
    if not {0, 4, 5, 64}.issubset({n for n, _ in recovery_stats['prefixes']}):
        raise RuntimeError('incomplete recovery coverage')
    print('PASS: partial and zero completion, fallback and cached recovery', flush=True)

    # Same x86 bytes, inputs and callback count at every width. Check every
    # batch boundary against the corresponding single-call QEMU frame.
    groups = int(os.environ.get('PT_JIT_BATCH_GROUPS', '4'))
    if not 1 <= groups <= 512:
        raise ValueError('PT_JIT_BATCH_GROUPS must be 1..512')
    check_mixed(min(groups, 16))
    total = 256 * groups
    singles = None
    for width in (1, 4, 16, 64):
        rows = [(0, width)] * 4
        frames, metrics = check(rows, total // (4*width), singles)
        if width == 1:
            singles = frames
            baseline = metrics['wire']
        elif metrics['wire'] >= baseline:
            raise RuntimeError('batching failed to reduce serial traffic')
        print(f'PASS: {total} callbacks, width {width}, {metrics["wire"]} bytes, '
              f'{metrics["seconds"]:.3f}s including boot, '
              f'{1-metrics["wire"]/baseline:.1%} fewer bytes', flush=True)


if __name__ == '__main__':
    main()
