"""Host-only media, clipboard protocol and display boundary checks."""
from pathlib import Path
import runpy
import stat
import tempfile
import unittest
from unittest.mock import Mock, patch
import zipfile

from snow_clip import Clipboard, HEADER, CHUNK, LIMIT
from snow_drop import Drops, TRAY, attach, prepare, unpack
from vm_storage import vm_root

probe = runpy.run_path(str(Path(__file__).with_name('kernel-probe.py')))


class DropTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=vm_root())
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_read_only(self):
        monitor = Mock()
        for ext in ['dmg', 'iso', 'toast', 'cdr', 'raw', 'img']:
            path = self.root / ('path with, commas.' + ext)
            path.write_bytes(b'contents')
            self.assertEqual(prepare([path], self.root), path)
            attach(monitor, path, 'vol')
            block, usb = monitor.command.call_args_list[-2:]
            self.assertTrue(block.kwargs['read-only'])
            self.assertTrue(block.kwargs['file']['read-only'])
            self.assertEqual(block.kwargs['file']['filename'], str(path))
            self.assertEqual(block.kwargs['driver'], 'dmg' if ext == 'dmg' else 'raw')
            self.assertEqual(usb.kwargs['drive'], 'vol')

    def test_rollback(self):
        monitor = Mock()
        monitor.command.side_effect = [None, ValueError('full'), None]
        with self.assertRaises(ValueError):
            attach(monitor, self.root/'image.iso', 'vol')
        monitor.command.assert_called_with('blockdev-del', **{'node-name':'vol'})

    def test_read_only_network_retry(self):
        unsupported = ValueError({'class': 'GenericError',
                                  'desc': 'Failed to lock byte 100: Operation not supported'})
        for optical in (False, True):
            monitor = Mock()
            monitor.command.side_effect = ([None, None, unsupported, None] + [None]*4 if optical
                                           else [None, unsupported, None, None, None])
            attach(monitor, self.root/'Game.toast', 'disc', optical)
            calls = monitor.command.call_args_list
            blocks = [c.kwargs for c in calls if c.args[0] == 'blockdev-add']
            self.assertNotIn('locking', blocks[0]['file'])
            self.assertEqual(blocks[1]['file']['locking'], 'off')
            self.assertTrue(all(b['read-only'] and b['file']['read-only'] for b in blocks))
            self.assertEqual([c.args[0] for c in calls].count('blockdev-del'), 1)
            self.assertEqual(calls[-1].args[0], 'blockdev-close-tray' if optical else 'device_add')

    def test_conflicting_lock_is_not_retried(self):
        monitor = Mock()
        monitor.command.side_effect = [None, ValueError({'desc': 'Failed to lock byte 100: Permission denied'}), None]
        with self.assertRaises(ValueError):
            attach(monitor, self.root/'image.toast', 'vol')
        self.assertEqual(monitor.command.call_count, 3)

    def test_tray_close_failure_rolls_back_and_reports_error(self):
        notify = Mock()
        drops = Drops(self.root, notify, None)
        self.addCleanup(drops.close)
        monitor = Mock()
        monitor.command.side_effect = [None, None, None, ValueError({'desc': 'tray failure'}), None, None]
        image = self.root/'disc.iso'
        image.write_bytes(bytes(2048))
        with patch.dict('os.environ', PT_DISC_TRAY='1'):
            drops.submit([image], insert=True)
            drops.job.result(timeout=2)
            drops.poll(monitor)
        self.assertEqual([c.args[0] for c in monitor.command.call_args_list[-2:]],
                         ['blockdev-remove-medium', 'blockdev-del'])
        self.assertIsNone(drops.disc)
        self.assertFalse(drops.mounted)
        self.assertFalse(drops.folder.exists())
        notify.assert_called_with('media-error', 'tray failure')

    def test_unsupported_lock_retry_is_bounded(self):
        monitor = Mock()
        monitor.command.side_effect = ValueError({'desc': 'Failed to lock byte 100: Operation not supported'})
        with self.assertRaises(ValueError):
            attach(monitor, self.root/'image.toast', 'vol')
        self.assertEqual(monitor.command.call_count, 2)

    @patch.dict('os.environ', PT_DISC_TRAY='1')
    def test_optical_reinsert_and_disconnect(self):
        drops = Drops(self.root, Mock(), None)
        self.addCleanup(drops.close)
        monitor = Mock()
        image = self.root/'game.TOAST'
        image.write_bytes(bytes(2048))
        def insert():
            drops.submit([image], insert=True)
            drops.job.result(timeout=2)
            drops.poll(monitor)
        insert()
        old = drops.disc
        monitor.command.assert_called_with('blockdev-close-tray', id=TRAY)
        monitor.command.return_value = [{'qdev': TRAY, 'tray_open': True}]
        insert()
        self.assertFalse(old.exists())
        self.assertEqual(drops.mounted, [drops.disc])
        monitor.command.return_value = [{'qdev': TRAY, 'tray_open': False}]
        insert()
        self.assertEqual(monitor.command.call_args.args[0], 'device_add')
        self.assertEqual(len(drops.mounted), 2)
        for _ in range(2):
            drops.disconnect(monitor)
            drops.poll(monitor)
        self.assertIsNone(drops.disc)
        self.assertEqual(drops.mounted, [])
        self.assertTrue(image.is_file())

    def test_unsafe_archives(self):
        path = self.root/'bad.zip'
        for name in ['../outside', '/absolute', 'link']:
            with zipfile.ZipFile(path, 'w') as z:
                info = zipfile.ZipInfo(name)
                if name == 'link':
                    info.external_attr = (stat.S_IFLNK | 0o777) << 16
                z.writestr(info, 'bad')
            with self.assertRaises(ValueError):
                unpack(path, self.root)

    def test_files(self):
        path = self.root/'a.txt'
        path.write_bytes(b'normal')
        folder = self.root/'Folder'
        folder.mkdir()
        (folder/'nested').write_bytes(b'nested')
        with patch('snow_drop.subprocess.run') as run:
            def check(args, **kwargs):
                self.assertEqual((args[4]/'Folder/nested').read_bytes(), b'nested')
                self.assertEqual((args[4]/'a.txt').read_bytes(), b'normal')
            run.side_effect = check
            prepare([path, folder], self.root)
        self.assertFalse((self.root/'files').exists())

    def test_zip(self):
        path = self.root/'good.zip'
        with zipfile.ZipFile(path, 'w') as z:
            z.writestr('folder/hello.txt', 'hi')
        unpack(path, self.root)
        self.assertEqual((self.root/'folder/hello.txt').read_text(), 'hi')

    def test_mac_zip_sidecars(self):
        path = self.root/'Finder.zip'
        with zipfile.ZipFile(path, 'w') as z:
            z.writestr('Folder/name', 'contents')
            z.writestr('__MACOSX/Folder/._name', 'metadata')
            with self.assertWarns(UserWarning):
                z.writestr('__MACOSX/Folder/._name', 'more')
        unpack(path, self.root)
        self.assertEqual((self.root/'Folder/name').read_text(), 'contents')
        self.assertFalse((self.root/'__MACOSX').exists())

    def test_preserve_ambiguous_archive(self):
        path = self.root/'app.zip'
        for link in [False, True]:
            with zipfile.ZipFile(path, 'w') as z:
                z.writestr('app', 'original')
                if link:
                    entry = zipfile.ZipInfo('alias')
                    entry.external_attr = (stat.S_IFLNK | 0o777) << 16
                    z.writestr(entry, 'app')
                else:
                    with self.assertWarns(UserWarning):
                        z.writestr('app', 'second')
            def check(args, **kwargs):
                self.assertFalse((args[4]/'app').exists())
                self.assertEqual((args[4]/path.name).read_bytes(), path.read_bytes())
            with patch('snow_drop.subprocess.run', side_effect=check):
                prepare([path], self.root)

    def test_links(self):
        link = self.root/'link'
        link.symlink_to(self.root)
        with self.assertRaises(ValueError):
            prepare([link], self.root)


class ClipboardTests(unittest.TestCase):
    def setUp(self):
        self.deliver = Mock()
        self.link = Clipboard(self.deliver)
        self.addCleanup(self.link.close)
        self.link.port = 1234
        self.link.last_seen = float('inf')

    def test_no_unsolicited_text(self):
        link = self.link
        link.reply(HEADER.pack(b'TEXT', link.seq, 0, 3)+b'bad')
        self.deliver.assert_not_called()
        link.request('copy')
        link.reply(HEADER.pack(b'ACK ', link.seq, 0, 0))
        link.reply(HEADER.pack(b'TEXT', link.seq, 1, 4)+b'bad')
        link.reply(HEADER.pack(b'TEXT', link.seq, 0, LIMIT+1)+b'bad')
        self.deliver.assert_called_once_with('marked', 'copy')

    def test_clipboard_chunks(self):
        link = self.link
        body = ('☃'*420).encode()
        link.request('paste', body, b'fixture')
        link.reply(HEADER.pack(b'DONE', link.seq, 0, len(body)))
        self.deliver.assert_not_called()
        link.reply(HEADER.pack(b'DONE', link.seq, CHUNK, len(body)))
        link.reply(HEADER.pack(b'DONE', link.seq, CHUNK, len(body)))  # duplicate
        self.deliver.assert_called_once_with('paste', b'fixture')
        link.request('copy')
        link.reply(HEADER.pack(b'ACK ', link.seq, 0, 0))
        for i in range(0, len(body), CHUNK):
            link.reply(HEADER.pack(b'TEXT', link.seq, i, len(body))+body[i:i+CHUNK])
        self.deliver.assert_called_with('copy', body)

    def test_no_helper(self):
        self.link.port = None
        self.link.request('paste', b'private')
        self.assertIsNone(self.link.pending_op)
        self.assertEqual(self.deliver.call_args.args[0], 'error')

    def test_local_copy_without_helper(self):
        for port in (None, 1234):
            self.link.port = port
            self.link.last_seen = -float('inf')
            for op in ('copy', 'cut'):
                self.deliver.reset_mock()
                self.link.request(op)
                self.deliver.assert_called_once_with('marked', op)
                self.assertIsNone(self.link.pending_op)

    def test_shortcuts(self):
        monitor = Mock()
        for key in (b'c', b'x', b'v', b'q'):
            probe['send_input'](monitor, b'key meta_l '+key)
        self.assertEqual(monitor.command.call_count, 3)
        probe['send_input'](monitor, b'force-quit-dialog')
        self.assertEqual([k['data'] for k in monitor.command.call_args.kwargs['keys']], ['meta_l', 'alt', 'esc'])

    def test_dhcp(self):
        link = self.link
        link.udp = Mock()
        for req, response in [(1, 2), (3, 5)]:
            link.dhcp(bytes(28)+link.guest+bytes(202)+bytes.fromhex('638253633501')+bytes([req,255]))
            packet = link.udp.call_args.args[2]
            self.assertEqual(packet[16:20], link.addr)
            self.assertEqual(packet[242], response)
            self.assertEqual(packet[28:34], link.guest)
