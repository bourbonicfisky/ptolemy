"""Time equal guest work between completed returns in a persistent guest."""
import os
from pathlib import Path
from statistics import median, quantiles

from batch import chain_images, prepare, retry_schedule, run, validate_retry


def measure(plan, images, parts, trace, samples, cap, after, shared):
    passes = samples + 1
    prepare(plan, passes, images, chain=True, retry=cap, after=after, shared=shared)
    requests, stops, _, _ = retry_schedule(plan, passes, trace, cap, after)
    width, remainder = divmod(len(requests), passes)
    if remainder or requests != requests[:width]*passes or stops != stops[:width]*passes:
        raise RuntimeError('sample boundaries do not match guest passes')
    frames, routes, metrics = run(requests, 1, True, images, parts, chain=True, window=width, shared=shared)
    validate_retry(requests, stops, trace, frames, routes, metrics)
    if 'C' in routes[width:] or len(metrics['windows']) != samples:
        raise RuntimeError('unexpected cold return or incomplete sample')
    for total, worker, wire in metrics['windows']:
        if not 0 < worker <= total or not wire:
            raise RuntimeError('invalid timing window')
    return sum(done for done, _ in stops[:width]), width, metrics['windows']


def summarize(name, policy, native, width, windows):
    total, worker, wire = zip(*windows)
    q1, _, q3 = quantiles(total, n=4, method='inclusive')
    print(f'PASS: steady {name} {policy}, {native}/64 native, {width} handoffs, '
          f'{len(windows)} samples, median {median(total)/1e6:.3f} ms, '
          f'IQR {q1/1e6:.3f}-{q3/1e6:.3f} ms, worker {median(worker)/1e6:.3f} ms, '
          f'mean wire {sum(wire)/len(wire):.1f} bytes')
    print('  sample ns (total, worker, bytes)', windows)


def check_protocol(images, parts):
    # Reject mixed transports before accepting a frame. The code and
    # limit checks still apply even when the payload bypasses COM1.
    plan = [(0, 8)]
    existing = set(Path.cwd().glob('steady-*'))
    for guest_shared, host_shared, fault in (
            (False, True, 'missing handshake'),
            (True, False, 'missing handshake'),
            (True, True, 'invalid batch size'),
            (True, True, 'guest routine differs')):
        prepare(plan, 1, images, chain=True, retry=1, shared=guest_shared)
        expected = images.copy()
        if fault == 'guest routine differs':
            expected[0] = bytes([images[0][0] ^ 1]) + images[0][1:]
        requests = [(0, 7)] if fault == 'invalid batch size' else plan
        try:
            run(requests, 1, False, expected, parts, chain=True, shared=host_shared)
        except RuntimeError as exc:
            if not str(exc).startswith(fault):
                raise
        else:
            raise RuntimeError(f'accepted protocol mismatch: {fault}')
        if set(Path.cwd().glob('steady-*')) != existing:
            raise RuntimeError('mapping survived failed guest session')
    print('PASS: rejected transport, size and code mismatches and removed temporary mappings')


def check_replacement(images, parts):
    # Exercise all four code versions, a fully unsupported row and a
    # subsequent successful re-entry without resetting the guest.
    plan = [(0, 64), (0, 1), (3, 7), (1, 16), (2, 8), (4, 9), (0, 7)]
    passes = 3
    singles = [(v, n) for v, width in plan for n in range(width, 0, -1)]
    prepare(plan, passes, images, chain=True, retry=1)
    trace, _, _ = run(singles, passes, False, images, parts, chain=True)
    requests, stops, _, _ = retry_schedule(plan, passes, trace, 8, 4)
    reference = None
    for shared in (False, True):
        prepare(plan, passes, images, chain=True, retry=8, after=4, shared=shared)
        frames, routes, stats = run(requests, 1, True, images, parts, chain=True, shared=shared)
        validate_retry(requests, stops, trace, frames, routes, stats)
        if not set('CHFU').issubset(routes):
            raise RuntimeError('missing replacement or fallback route')
        observed = frames, routes, stats['prefixes']
        if shared:
            if observed != reference or stats['wire'] >= serial_bytes:
                raise RuntimeError('mapped frames changed results or failed to reduce COM1 traffic')
        else:
            reference = observed
            serial_bytes = stats['wire']
    print(f'PASS: {len(trace)} calls across code changes, {len(requests)} identical handoffs, '
          f'{serial_bytes} serial vs {stats["wire"]} mapped COM1 bytes')


def main():
    samples = int(os.environ.get('PT_JIT_STEADY_SAMPLES', '5'))
    rounds = int(os.environ.get('PT_JIT_STEADY_ROUNDS', '1'))
    if not 3 <= samples <= 64 or not 1 <= rounds <= 10:
        raise ValueError('steady samples must be 3..64 and rounds 1..10')
    images, parts = chain_images()
    images.append(images[1].replace(bytes.fromhex('e0000000'), bytes.fromhex('00010000')))
    check_protocol(images, parts)
    check_replacement(images, parts)
    policies = [('single', 1, 1), ('immediate', 8, 1), ('delayed', 8, 4)]
    policies = [(label + ('-mapped' if shared else '-serial'), cap, after, shared)
                for label, cap, after in policies for shared in (False, True)]
    for name, plan in [('isolated', [(2, 64)]), ('clustered', [(1, 4), (1, 60)]),
                       ('sustained', [(4, 64)])]:
        # One immutable directory per boot. The index wraps every eight
        # calls. The complete frame, including arithmetic feedback, persists.
        prepare(plan, samples+1, images, chain=True, retry=1)
        singles = [(v, n) for v, width in plan for n in range(width, 0, -1)]
        trace, _, _ = run(singles, samples+1, False, images, parts, chain=True)
        results = {}
        for boot in range(rounds):
            offset = boot % len(policies)
            for policy, cap, after, shared in policies[offset:] + policies[:offset]:
                native, width, windows = measure(plan, images, parts, trace, samples, cap, after, shared)
                prior = results.setdefault(policy, (native, width, []))
                if prior[:2] != (native, width):
                    raise RuntimeError('policy changed between boots')
                prior[2].extend(windows)
        for policy, result in results.items():
            summarize(name, policy, *result)


if __name__ == '__main__':
    main()
