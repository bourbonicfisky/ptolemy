"""Host-only checks. Run with python3 -B -m unittest test_kernel_probe."""
import os
from pathlib import Path
import runpy
import tempfile
import unittest

from unittest.mock import Mock, patch

from vm_storage import require_nonboot, vm_root

probe = runpy.run_path(str(Path(__file__).with_name('kernel-probe.py')))


class BootProbeTests(unittest.TestCase):
    def test_task_snapshot_stops_on_cycle_and_filters_names(self):
        monitor = object.__new__(probe['Monitor'])
        base = 0xffffff800a600000
        entries = [b'WindowServer', b'other', b'LCA', b'fontd', b'ReportCrash']
        links = {probe['ALLPROC']: base}
        names = {}
        for index, name in enumerate(entries):
            address = base + index * 4096
            links[address] = address + 4096 if index + 1 < len(entries) else base
            names[address + probe['PROC_NAME']] = name.ljust(16, b'\0')

        def snapshot(command, **args):
            address = int(args['command-line'].split()[-1], 16)
            data = names[address]
            words = [int.from_bytes(data[i:i+8], 'little') for i in (0, 8)]
            return f'{address:x}: {words[0]:#018x} {words[1]:#018x}'

        monitor.command = snapshot
        monitor.read = lambda address, width: links[address]
        self.assertEqual(monitor.startup_tasks(), ['LCA', 'ReportCrash', 'WindowServer', 'fontd'])

    def test_unreadable_task_list(self):
        monitor = object.__new__(probe['Monitor'])
        monitor.read = lambda address, width: None
        self.assertEqual(monitor.startup_tasks(), [])

    def test_optional_smc_file(self):
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / 'sample'
            token = b'x' * 64

            def inspect(args, pass_fds, **kwargs):
                self.assertNotIn(token.decode(), ' '.join(args))
                self.assertIn(token, os.read(pass_fds[0], 512))

            with patch.dict(os.environ, PT_OSK_FILE=str(source)), \
                    patch('subprocess.Popen', side_effect=inspect) as launch:
                for ending in (b'', b'\n', b'\r\n'):
                    source.write_bytes(token + ending)
                    probe['start_guest'](['qemu'])
                for invalid in (token[:-1], token + b'x', token[:-1] + b'"', token + b'\n\n'):
                    source.write_bytes(invalid)
                    with self.assertRaisesRegex(SystemExit, 'Invalid PT_OSK_FILE'):
                        probe['start_guest'](['qemu'])
                self.assertEqual(launch.call_count, 3)

    def test_display_input(self):
        monitor = Mock()
        send = probe['send_input']
        send(monitor, b'key ret')
        monitor.command.assert_called_once_with('send-key', keys=[dict(type='qcode', data='ret')])
        for action, pressed in ((b'down', True), (b'up', False)):
            monitor.reset_mock()
            send(monitor, action + b' 0 32767')
            monitor.command.assert_called_once_with('input-send-event', events=[
                dict(type='abs', data=dict(axis='x', value=0)),
                dict(type='abs', data=dict(axis='y', value=32767)),
                dict(type='btn', data=dict(button='left', down=pressed))])

    def test_invalid_display_input(self):
        monitor = Mock()
        for line in (b'', b'key reset', b'key ret extra', b'move -1 0',
                     b'down 1 32768', b'up 1', b'click 10 20'):
            probe['send_input'](monitor, line)
        monitor.command.assert_not_called()


class StorageTests(unittest.TestCase):
    def test_boot_volume_rejected(self):
        with self.assertRaisesRegex(SystemExit, 'boot volume'):
            require_nonboot('/')

    def test_missing_target_never_falls_back(self):
        with tempfile.TemporaryDirectory() as parent:
            missing = Path(parent) / 'missing'
            with patch.dict(os.environ, PT_VM_ROOT=str(missing)):
                with self.assertRaisesRegex(SystemExit, 'unavailable'):
                    vm_root()
            self.assertFalse(missing.exists())

    def test_boot_volume_alias_rejected(self):
        with patch.dict(os.environ, PT_VM_ROOT='/System/../' if Path('/System').exists() else '/'):
            with self.assertRaisesRegex(SystemExit, 'boot volume'):
                vm_root()
