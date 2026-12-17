# SPDX-License-Identifier: GPL-2.0-or-later
"""Import a stopped Ptolemy saved session into a new native overlay directory."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import sqlite3
import stat
import struct
from contextlib import closing

CLUSTER = 65536
PAGE = 4096
ENTRIES = CLUSTER // 8


def source(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        os.close(fd)
        raise ValueError("Expected regular file")
    return os.fdopen(fd, 'rb')


def read(file, offset, size):
    data = os.pread(file.fileno(), size, offset)
    if len(data) != size:
        raise ValueError("Truncated image")
    return data


def header(file, backing=b''):
    data = read(file, 0, 104)
    magic, version, off, length, bits, capacity, crypt, count, l1 = struct.unpack_from(
        '>IIQIIQIIQ', data)
    hsize = int.from_bytes(data[100:], 'big')
    if (magic != 0x514649fb or version != 3 or bits != 16 or crypt or
            not 104 <= hsize <= CLUSTER or any(data[60:80]) or
            not 0 < capacity <= 1 << 44 or capacity % PAGE or
            count != (capacity - 1) // (CLUSTER * ENTRIES) + 1 or
            not l1 or l1 % CLUSTER or l1 + count * 8 > os.fstat(file.fileno()).st_size):
        raise ValueError("Expected clean v3 Ptolemy disk without snapshots")
    if (length != len(backing) or (not length and off) or
            (length and (off < hsize or off + length > CLUSTER or
                         read(file, off, length) != backing))):
        raise ValueError("Unexpected backing image")
    return data, capacity, count, l1


def pages(file, capacity, count, l1):
    length = os.fstat(file.fileno()).st_size

    def entries(offset, size, level):
        for i, (raw,) in enumerate(struct.iter_unpack('>Q', read(file, offset, size))):
            if not raw:
                continue
            pos = raw & ((1 << 63) - 1)
            zero = level == 2 and pos & 1
            if zero:
                pos &= ~1
            if (pos >> 56 or pos % CLUSTER or (not pos and not zero)
                    or pos + CLUSTER > length):
                raise ValueError("Invalid or unsupported cluster descriptor")
            yield i, 0 if zero else pos

    for i, table in entries(l1, count * 8, 1):
        for j, pos in entries(table, CLUSTER, 2):
            offset = (i * ENTRIES + j) * CLUSTER
            if offset >= capacity:
                raise ValueError("Cluster beyond virtual disk")
            # Explicit zeroes override the base. Missing entries inherit it.
            data = read(file, pos, CLUSTER) if pos else bytes(CLUSTER)
            for at in range(0, min(CLUSTER, capacity - offset), PAGE):
                yield (offset + at) // PAGE, data[at:at + PAGE]


def migrate(image, destination, copy_base=False):
    image = image.resolve(strict=True)
    save = image.with_suffix('.ptolemy-save')
    if save.is_symlink():
        raise ValueError("Unexpected save symlink")
    with source(save / 'base.json') as meta, source(image) as base, source(save / 'changes.qcow2') as delta:
        fcntl.flock(meta, fcntl.LOCK_EX | fcntl.LOCK_NB)
        info = os.fstat(base.fileno())
        saved = os.fstat(delta.fileno())
        data, size, _, _ = header(base)
        _, capacity, count, l1 = header(delta, os.fsencode(image))
        if capacity != size or json.loads(meta.read(8193)) != dict(
                path=str(image), bytes=info.st_size, modified=info.st_mtime_ns,
                capacity=size, version=1):
            raise ValueError("Save does not match base")
        key = data + struct.pack('<QQQ', info.st_size, *divmod(info.st_mtime_ns, 10**9))
        destination.mkdir(mode=0o700)
        temp = destination / 'import.partial'
        copied = destination / image.name
        result = destination / (image.name + '.ptolemy.sqlite' if copy_base else 'changes.sqlite')
        if copy_base:
            # Keep the copied disk invisible to the launcher until its save is ready.
            pending = destination / 'disk.partial'
            with pending.open('xb') as output:
                os.fchmod(output.fileno(), 0o600)
                shutil.copyfileobj(base, output, 4 << 20)
                output.flush()
                os.fsync(output.fileno())
            os.utime(pending, ns=(info.st_atime_ns, info.st_mtime_ns))
            if pending.stat().st_mtime_ns != info.st_mtime_ns:
                raise ValueError("Destination cannot preserve disk timestamp")
        temp.touch(mode=0o600, exist_ok=False)
        with closing(sqlite3.connect(temp)) as db:
            db.executescript("""
                PRAGMA page_size=32768;
                BEGIN IMMEDIATE;
                CREATE TABLE base_v1(id INTEGER PRIMARY KEY, fingerprint BLOB NOT NULL);
                CREATE TABLE pages(id INTEGER PRIMARY KEY, data BLOB NOT NULL);
            """)
            db.execute("INSERT INTO base_v1 VALUES(1,?)", (key,))
            db.executemany("INSERT INTO pages VALUES(?,?)", pages(delta, capacity, count, l1))
            for file, before in ((base, info), (delta, saved)):
                after = os.fstat(file.fileno())
                if before.st_mtime_ns != after.st_mtime_ns or before.st_size != after.st_size:
                    raise ValueError("Source changed during import")
            db.commit()
            if db.execute('PRAGMA quick_check').fetchall() != [('ok',)]:
                raise ValueError("Database check failed")
        temp.rename(result)
        if copy_base:
            pending.rename(copied)
        return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('destination', type=Path)
    parser.add_argument('--copy-base', action='store_true',
                        help='create a new disk and companion save for the native app')
    args = parser.parse_args()
    print(migrate(args.image, args.destination, args.copy_base))
