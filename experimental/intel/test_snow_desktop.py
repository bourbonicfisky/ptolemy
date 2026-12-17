"""Host regression tests for the private Desktop transfer protocol."""
import hashlib
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest.mock import Mock
from snow_clip import CHUNK, HEADER
from snow_drop import Drops, Transfer, desktop_source
from vm_storage import vm_root


class DesktopTests(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory(dir=vm_root())
        self.addCleanup(root.cleanup)
        self.folder = Path(root.name)
        self.source = self.folder / 'test.zip'
        self.link = Mock()
        self.link.port = 48522

    def start(self, data):
        self.source.write_bytes(data)
        path, name = desktop_source(self.source, self.folder)
        self.assertEqual((path, name), (self.source, self.source.name))
        file = Transfer(path, name, self.link)
        self.addCleanup(file.source.close)
        file.pump()
        self.assertEqual(self.link.udp.call_args.args[2][16:], b'test.zip')
        file.reply(HEADER.pack(b'NEXT', file.seq, 0, len(data)))
        return file

    def test_retry_does_not_double_hash(self):
        data = bytes(range(256)) * 140
        file = self.start(data)
        file.pump()
        self.assertEqual(file.sent, CHUNK * 24)
        file.reply(HEADER.pack(b'NEXT', file.seq, len(data), len(data)))
        self.assertEqual(file.acked, 0)
        file.reply(HEADER.pack(b'NEXT', file.seq, CHUNK * 8, len(data)))
        file.retry = 0
        file.pump()
        self.assertEqual(file.sent, len(data))
        file.reply(HEADER.pack(b'NEXT', file.seq, len(data), len(data)))
        file.pump()
        self.assertEqual(self.link.udp.call_args.args[2][16:], hashlib.sha256(data).digest())
        file.reply(HEADER.pack(b'SAVE', file.seq, len(data), len(data)))
        self.assertTrue(file.done)

    def test_empty_and_stale(self):
        file = self.start(b'')
        file.pump()
        self.assertEqual(self.link.udp.call_args.args[2][:4], b'HASH')
        file.reply(HEADER.pack(b'SAVE', file.seq ^ 1, 0, 0))
        self.assertFalse(file.done)
        file.reply(HEADER.pack(b'FERR', file.seq, 0, 0))
        with self.assertRaises(ValueError):
            file.pump()

    def test_folder(self):
        folder = self.folder / '-Folder'
        folder.mkdir()
        (folder / 'notes').write_bytes(b'notes')
        path, name = desktop_source(folder, self.folder)
        self.assertEqual(name, '-Folder.tar')
        with tarfile.open(path) as archive:
            self.assertEqual(archive.extractfile('-Folder/notes').read(), b'notes')
        link = self.folder / 'link'
        link.symlink_to(folder)
        with self.assertRaises(ValueError):
            desktop_source(link, self.folder)

    def test_no_implicit_insert(self):
        notify = Mock()
        drops = Drops(self.folder, notify, self.link)
        self.addCleanup(drops.close)
        self.link.can_drop.return_value = False
        drops.submit([self.source])
        drops.poll(Mock())
        self.assertEqual(notify.call_args.args[0], 'status')
        self.assertIsNone(drops.job)
        self.link.can_drop.return_value = True
        self.source.write_bytes(b'zip')
        drops.poll(Mock())
        drops.job.result()
        monitor = Mock()
        drops.poll(monitor)
        monitor.command.assert_not_called()
        self.assertEqual(drops.transfer.name, 'test.zip')
        self.assertFalse(list(self.folder.rglob('*.iso')))
