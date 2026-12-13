"""Measure resident native requests using inputs captured from the live guest."""
from statistics import median
import struct
import subprocess

from handoff import STACK_FRAME
from soak import compare


def replay(images, parts, requests, frames, routes, prefixes):
    # Isolate versions so a timed sample never recompiles a replaced callee.
    # The live test has already compared each committed prefix with QEMU.
    groups = {}
    for (version, limit), (entry, _), route, (done, result) in zip(
            requests, frames, routes, prefixes, strict=True):
        status = 'H' if route in 'CH' else route
        expected = status.encode() + bytes([done]) + (result if done else entry)
        groups.setdefault(version, []).append((bytes([limit]) + entry, expected))

    elapsed = 0
    for version, rows in groups.items():
        code = images[version]
        directory = struct.pack('<QB', 0x9000, len(parts)) + b''.join(
            struct.pack('<QB', 0x9000+start, end-start) + code[start:end] for start, end in parts)
        payload = directory + struct.pack('<H', len(rows)) + b''.join(row for row, _ in rows)
        out = subprocess.check_output(['./jit', '--replay'], input=payload, timeout=15)
        header = struct.Struct('<I5Q')
        width = STACK_FRAME + 2
        if len(out) != header.size + width*len(rows):
            raise RuntimeError('unexpected replay output size')
        repeats, *samples = header.unpack_from(out)
        if not repeats or not min(samples):
            raise RuntimeError('empty replay timing')
        elapsed += median(samples) / repeats
        for i, (_, expected) in enumerate(rows):
            start = header.size + i*width
            actual = out[start:start+width]
            if actual[:2] != expected[:2]:
                raise RuntimeError(f'replay version {version} row {i}: {actual[:2]!r} != {expected[:2]!r}')
            compare(i, f'replay version {version}', expected[2:], actual[2:])
    return elapsed


def check_invalid():
    directory = struct.pack('<QBQB', 0x9000, 1, 0x9000, 5) + bytes.fromhex('4883c007 c3')
    frame = bytes(STACK_FRAME)
    valid = directory + struct.pack('<HB', 1, 1) + frame
    bad = [valid[:i] for i in (0, 7, 8, 9, 17, 18, 22, 23, 24, 25, 26, len(valid)-1)]
    bad += [valid + b'x', directory + struct.pack('<H', 0), directory + struct.pack('<H', 257)]
    bad += [directory + struct.pack('<HB', 1, n) + frame for n in (0, 65, 255)]
    for i, payload in enumerate(bad):
        proc = subprocess.run(['./jit', '--replay'], input=payload, stdout=subprocess.PIPE, timeout=5)
        if proc.returncode != 2 or proc.stdout:
            raise RuntimeError(f'accepted invalid replay {i}')
    # The largest legal trace must process every row, including the
    # final bytes of private RAM. Each selects an unpublished caller.
    rows = []
    for i in range(256):
        entry = bytearray(frame)
        entry[8] = 8
        entry[-1] = i
        rows.append(bytes(entry))
    payload = directory + struct.pack('<H', len(rows)) + b''.join(b'\x40' + row for row in rows)
    out = subprocess.check_output(['./jit', '--replay'], input=payload, timeout=15)
    if out[struct.calcsize('<I5Q'):] != b''.join(b'U\x00' + row for row in rows):
        raise RuntimeError('maximum replay lost an input frame')
    print(f'PASS: {len(bad)} malformed replay requests and 256 zero-progress rows')
