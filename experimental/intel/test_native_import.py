# SPDX-License-Identifier: GPL-2.0-or-later
import fcntl
import json
from pathlib import Path
import sqlite3
import struct
import tempfile
import unittest
from contextlib import closing

from native_import import CLUSTER, PAGE, migrate


class ImportTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        self.image = root / 'Test.qcow2'
        self.dest = root / 'native'
        save = root / 'Test.ptolemy-save'
        save.mkdir()
        self.meta = save / 'base.json'
        self.delta = save / 'changes.qcow2'
        data = bytearray(4 * CLUSTER)
        size = 3 * CLUSTER
        struct.pack_into('>IIQIIQIIQ', data, 0, 0x514649fb, 3, 0, 0, 16, size, 0, 1, CLUSTER)
        struct.pack_into('>I', data, 100, 104)
        self.image.write_bytes(data)
        info = self.image.stat()
        self.meta.write_text(json.dumps(dict(path=str(self.image), bytes=info.st_size,
                                        modified=info.st_mtime_ns, capacity=size, version=1)))
        backing = bytes(self.image)
        struct.pack_into('>QI', data, 8, 512, len(backing))
        data[512:512 + len(backing)] = backing
        struct.pack_into('>Q', data, CLUSTER, 2 * CLUSTER | (1 << 63))
        struct.pack_into('>QQQ', data, 2 * CLUSTER, 0, 1, 3 * CLUSTER | (1 << 63))
        data[-PAGE:] = b'x' * PAGE
        self.delta.write_bytes(data)

    def test_page_mapping_and_identity(self):
        before = self.delta.read_bytes()
        with closing(sqlite3.connect(migrate(self.image, self.dest))) as db:
            info = self.image.stat()
            fingerprint = self.image.read_bytes()[:104] + struct.pack(
                '<QQQ', info.st_size, *divmod(info.st_mtime_ns, 10**9))
            self.assertEqual(db.execute('SELECT fingerprint FROM base_v1 WHERE id=1').fetchone(), (fingerprint,))
            rows = dict(db.execute('SELECT id, data FROM pages'))
            self.assertEqual(set(rows), set(range(16, 48)))
            self.assertEqual(rows[16], bytes(PAGE))
            self.assertEqual(rows[47], b'x' * PAGE)
        self.assertEqual(before, self.delta.read_bytes())
        with self.assertRaises(FileExistsError):
            migrate(self.image, self.dest)

    def test_launcher_pair(self):
        result = migrate(self.image, self.dest, copy_base=True)
        disk = self.dest / self.image.name
        self.assertEqual(result.name, disk.name + '.ptolemy.sqlite')
        self.assertEqual(disk.read_bytes(), self.image.read_bytes())
        self.assertEqual(disk.stat().st_mtime_ns, self.image.stat().st_mtime_ns)
        self.assertFalse(disk.samefile(self.image))

    def test_busy_save(self):
        with self.meta.open('rb') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            with self.assertRaises(BlockingIOError):
                migrate(self.image, self.dest)

    def test_bad_descriptor_or_header(self):
        original = self.delta.read_bytes()
        for offset, value in [(512, 123), (72, 1), (2 * CLUSTER, 1 << 62),
                              (2 * CLUSTER, 4 * CLUSTER), (CLUSTER, 1)]:
            data = bytearray(original)
            struct.pack_into('>Q', data, offset, value)
            self.delta.write_bytes(data)
            dest = self.dest.with_name(str(value) + '-' + str(offset))
            with self.assertRaises(ValueError):
                migrate(self.image, dest)
            self.assertFalse((dest / 'changes.sqlite').exists())

    def test_changed_base(self):
        self.meta.write_text('{}')
        with self.assertRaises(ValueError):
            migrate(self.image, self.dest)
