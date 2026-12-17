"""Host-only regression checks for saved and temporary Snow Leopard sessions."""
from contextlib import ExitStack
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
from vm_storage import target_args, vm_root


class SavedSessions(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=vm_root())
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.work = self.root / 'work'
        self.work.mkdir()
        self.image = self.root / 'Snow Leopard.qcow2'
        self.header = bytearray(104)
        struct.pack_into('>4sI', self.header, 0, b'QFI\xfb', 3)
        struct.pack_into('>Q', self.header, 24, 32 << 30)
        self.image.write_bytes(self.header)
        self.save = self.root / 'Snow Leopard.ptolemy-save'
        self.overlay = self.save / 'changes.qcow2'
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)
        self.stack.enter_context(patch.dict(os.environ, PT_TARGET=str(self.image),
                                            PT_SNAPSHOT='1', PT_SAVE_CHANGES='1'))
        self.create = self.stack.enter_context(patch('vm_storage.subprocess.run', side_effect=self.make))

    def make(self, args, check):
        self.assertTrue(check)
        self.assertEqual(args[args.index('-b')+1], self.image)
        header = self.header.copy()
        path = os.fsencode(self.image)
        struct.pack_into('>QI', header, 8, len(header), len(path))
        args[-2].write_bytes(header + path)

    def test_resume_read_only_base_and_lock(self):
        with ExitStack() as session:
            args = target_args(self.work, session)
            self.assertEqual(args[0], '-blockdev')
            node = json.loads(args[1])
            self.assertTrue(node['backing']['read-only'])
            self.assertTrue(node['backing']['file']['read-only'])
            self.assertEqual(node['backing']['file']['filename'], str(self.image))
            self.assertEqual(node['file']['filename'], str(self.overlay))
            with self.assertRaisesRegex(SystemExit, 'already running'):
                target_args(self.work, self.stack)
        self.assertEqual(target_args(self.work, self.stack), args)
        self.create.assert_called_once()
        self.assertEqual(self.image.read_bytes(), self.header)

    def test_temporary_does_not_touch_save(self):
        with patch.dict(os.environ, PT_SAVE_CHANGES='0'):
            self.assertIn('snapshot=on', target_args(self.work)[1])
        self.assertFalse(self.save.exists())
        with patch.dict(os.environ, PT_SNAPSHOT='0'):
            with self.assertRaises(SystemExit):
                target_args(self.work, self.stack)
        self.create.assert_not_called()

    def test_changed_base_and_tampered_backing(self):
        with ExitStack() as session:
            target_args(self.work, session)
        original = self.overlay.read_bytes()
        self.overlay.write_bytes(original[:-1] + b'x')
        with ExitStack() as session, self.assertRaisesRegex(SystemExit, 'different disk'):
            target_args(self.work, session)
        self.overlay.write_bytes(original)
        self.image.write_bytes(self.header + b'x')
        with self.assertRaisesRegex(SystemExit, 'base disk changed'):
            target_args(self.work, self.stack)
        self.create.assert_called_once()

    def test_no_symlink_or_missing_save_files(self):
        self.save.symlink_to(self.work, target_is_directory=True)
        with self.assertRaisesRegex(SystemExit, 'Unsafe'):
            target_args(self.work, self.stack)
        self.save.unlink()
        self.save.mkdir()
        with self.assertRaisesRegex(SystemExit, 'incomplete'):
            target_args(self.work, self.stack)
        self.create.assert_not_called()
