"""Host-only checks. Run with python3 -B -m unittest test_kernel_probe."""
from contextlib import ExitStack
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest

from unittest.mock import Mock, patch

from vm_storage import platform_id, require_nonboot, target_args, vm_root

probe = runpy.run_path(str(Path(__file__).with_name('kernel-probe.py')))


class BootProbeTests(unittest.TestCase):
    def test_disk_probe_only_samples_during_game(self):
        with tempfile.TemporaryDirectory() as root:
            folder = Path(root)
            sampler = probe['GameDiskProbe'](folder)
            m = Mock()
            m.command.return_value = [
                {'device': 'private', 'stats': dict.fromkeys(sampler.fields, value)}
                for value in (3, 7)]
            sampler.poll(m, 0)
            (folder / 'scanout.tsv').write_text('start\t0\n')
            sampler.poll(m, 1)
            sampler.poll(m, 1.15)
            sampler.poll(m, 1.25)
            (folder / 'end.log').touch()
            sampler.poll(m, 2)
            self.assertEqual(m.command.call_count, 2)
            self.assertEqual((folder / 'disk.tsv').read_text().splitlines(),
                             [t + '\t10' * 8 for t in ('0', '250')])

    def test_early_shell_prompt_only(self):
        header = 'UEFI Interactive Shell v2.2\n'
        prompt = ('\x1b[17;01HPress \x1b[1mESC\x1b[0m in 5 seconds to skip '
                  '\x1b[1mstartup.nsh\x1b[0m or any other key to continue.')
        waiting = probe['shell_countdown']
        self.assertTrue(waiting(header + prompt))
        self.assertTrue(waiting(header + prompt + prompt.replace('5 seconds', '4 seconds')))
        for log in (prompt, header + prompt[:-1], header + prompt + '\nboot.efi',
                    header + prompt + prompt.replace('5 seconds', '1 seconds'),
                    header + 'x' * 8192 + prompt):
            with self.subTest(log=log[-100:]):
                self.assertFalse(waiting(log))

    def test_shell_input_preserves_log(self):
        serial = Path('/Volumes/VM Tests/serial')
        args = ['-serial', f'file:{serial}', '-display', 'none']
        with ExitStack() as stack:
            reader, writer = probe['shell_input'](stack, args, serial)
            self.assertEqual(args, ['-chardev', f'file,id=ptboot,path={serial},input-path=/dev/fd/{reader.fileno()}',
                                    '-serial', 'chardev:ptboot', '-display', 'none'])
            writer.write(b' ')
            writer.close()
            self.assertEqual(reader.read(), b' ')
            with self.assertRaises(ValueError):
                probe['shell_input'](stack, ['-serial', 'stdio'], serial)
        self.assertTrue(reader.closed)

    def test_cpu_sampling(self):
        with patch.object(subprocess, 'run') as run, patch('builtins.print') as output:
            run.return_value = subprocess.CompletedProcess([], 0, ' 1:20.50  22.1  4096\n')
            probe['sample_cpu'](123, 5.123)
            run.assert_called_once_with(['/bin/ps', '-o', 'time=,pcpu=,rss=', '-p', '123'],
                                        capture_output=True, text=True)
            output.assert_called_once_with('CPU_SAMPLE', 5.12, '1:20.50  22.1  4096', flush=True)
            run.return_value = subprocess.CompletedProcess([], 1, '')
            probe['sample_cpu'](123, 10)
            output.assert_called_once()

    def test_monitor_disconnect_during_shutdown(self):
        with subprocess.Popen([sys.executable, '-c', 'pass'], stdin=subprocess.PIPE) as guest:
            guest.wait(timeout=4)
            guest.stdin.write(b'pending QMP request')
            with self.assertRaises(BrokenPipeError):
                guest.stdin.flush()
            probe['monitor_closed'](guest, None)
            self.assertTrue(guest.stdin.closed)

    def test_early_shutdown_never_passes_timed_probe(self):
        guest = Mock()
        guest.wait.return_value = 0
        with self.assertRaisesRegex(SystemExit, 'before timed observation'):
            probe['monitor_closed'](guest, 60)
        guest.wait.return_value = 1
        with self.assertRaisesRegex(SystemExit, 'status 1'):
            probe['monitor_closed'](guest, None)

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

    def test_motion_order(self):
        sequence = [b'move 1 1', b'move 2 2', b'down 2 2', b'move 3 3',
                    b'move 4 4', b'up 4 4', b'key ret', b'move 5 5']
        self.assertEqual(list(probe['coalesced'](sequence)),
                         [sequence[i] for i in (1, 2, 4, 5, 6, 7)])

    def test_live_frame_descriptor(self):
        args = ['-device', 'usb-tablet', '-device', 'pt-optics-x1600-trace,id=rv530']
        with tempfile.TemporaryFile() as stream:
            probe['attach_scanout'](args, stream)
            self.assertEqual(os.fstat(stream.fileno()).st_size, 4096 + 1024 * 768 * 4)
            self.assertEqual(args[1], 'usb-tablet')
            self.assertTrue(args[3].endswith(',frame-fd=' + str(stream.fileno())))

    def test_native_cursor_adds_only_the_hardware_plane(self):
        args = ['-device', 'pt-optics-x1600-trace,id=rv530']
        with tempfile.TemporaryFile() as stream:
            probe['attach_scanout'](args, stream, cursor=True)
            self.assertEqual(os.fstat(stream.fileno()).st_size, 4096 + 1024 * 768 * 4 + 64 * 64 * 4)

    def test_wide_frame_with_cursor(self):
        for w, h in [(1280, 800), (1600, 900), (1920, 1080)]:
            with patch.dict(os.environ, PT_RESOLUTION=f'{w}x{h}'), tempfile.TemporaryFile() as stream:
                probe['attach_scanout'](['pt-optics-x1600-trace,id=rv530'], stream, cursor=True)
                self.assertEqual(os.fstat(stream.fileno()).st_size, 4096 + w * h * 4 + 64 * 64 * 4)
        with patch.dict(os.environ, PT_RESOLUTION='1280x768'), self.assertRaises(ValueError):
            probe['attach_scanout'](['pt-optics-x1600-trace,id=rv530'], Mock())

    def test_frame_notification_never_waits(self):
        with ExitStack() as stack:
            ready, notify = probe['notification_pipe'](stack)
            self.assertFalse(os.get_blocking(ready.fileno()))
            self.assertFalse(os.get_blocking(notify.fileno()))
            self.assertIsNone(ready.read(64))
            notify.write(b'FF')
            self.assertEqual(ready.read(64), b'FF')
            notify.close()
            self.assertEqual(ready.read(64), b'')

    def test_display_descriptor_order(self):
        work = Path('/test')
        for expected in [(), (9,), (9, 15), (9, 15, 21)]:
            with self.subTest(expected=expected), patch.object(subprocess, 'Popen') as launch, \
                    patch.object(os, 'set_blocking'), patch.dict(probe['Display'].__init__.__globals__, {'Drops': Mock()}):
                streams = [Mock() for _ in expected]
                for stream, fd in zip(streams, expected):
                    stream.fileno.return_value = fd
                probe['Display'](work, None, *streams)
                launch.assert_called_once_with(
                    [work / 'display', work / 'preview.ppm', *map(str, expected)],
                    stdout=subprocess.PIPE, pass_fds=expected)

    def test_shared_display_skips_screendump_and_repeated_queries(self):
        display, monitor = Mock(), Mock()
        display.clip = None
        display.proc.poll.return_value = None
        display.pending = b''
        display.next_tablet_check = 0
        display.proc.stdout.read.side_effect = [b'move 10 10\n', None, b'down 11 11\nup 11 11\n', None]
        monitor.command.return_value = [dict(index=1, absolute=True, current=True)]
        for _ in range(2):
            probe['Display'].update(display, monitor)
        self.assertEqual([c.args[0] for c in monitor.command.call_args_list],
                         ['query-mice', 'input-send-event', 'input-send-event', 'input-send-event'])

    def test_typed_paste(self):
        monitor = Mock()
        send = probe['send_input']
        for line in (b'type ret', b'type tab', b'type shift esc', b'type ctrl c', b'type meta_l v',
                     b'type shift', b'type shift backspace', b'type a b', b'type shift shift a'):
            send(monitor, line)
        monitor.command.assert_not_called()
        for line, keys in [(b'type spc', ['spc']), (b'type shift 1', ['shift', '1']), (b'type x', ['x'])]:
            send(monitor, line)
            monitor.command.assert_called_once_with('send-key', keys=[dict(type='qcode', data=k) for k in keys],
                                                    **{'hold-time': 40})
            monitor.reset_mock()

    def test_display_input(self):
        monitor = Mock()
        send = probe['send_input']
        send(monitor, b'key ret')
        monitor.command.assert_called_once_with('send-key', keys=[dict(type='qcode', data='ret')])
        for key in (b'a', b'9', b'backspace', b'grave_accent'):
            monitor.reset_mock()
            send(monitor, b'key shift ' + key)
            monitor.command.assert_called_once_with('send-key', keys=[
                dict(type='qcode', data='shift'), dict(type='qcode', data=key.decode())])
        for action, pressed in ((b'down', True), (b'up', False)):
            monitor.reset_mock()
            send(monitor, action + b' 0 32767')
            monitor.command.assert_called_once_with('input-send-event', events=[
                dict(type='abs', data=dict(axis='x', value=0)),
                dict(type='abs', data=dict(axis='y', value=32767)),
                dict(type='btn', data=dict(button='left', down=pressed))])

    def test_select_absolute_device(self):
        monitor = Mock()
        tablet = dict(index=4, absolute=True, current=False)
        monitor.command.side_effect = [[tablet], '', [dict(tablet, current=True)]]
        self.assertTrue(probe['select_tablet'](monitor))
        self.assertEqual(monitor.command.call_args_list[1].kwargs, {'command-line': 'mouse_set 4'})
        monitor.command.side_effect = [[]]
        self.assertFalse(probe['select_tablet'](monitor))

    def test_extended_input(self):
        for action, button, states in ((b'rightdown', 'right', [True]), (b'rightup', 'right', [False]),
                                       (b'wheelup', 'wheel-up', [True, False]),
                                       (b'wheeldown', 'wheel-down', [True, False])):
            monitor = Mock()
            probe['send_input'](monitor, action + b' 100 200')
            events = monitor.command.call_args.kwargs['events']
            self.assertEqual(events[2:], [dict(type='btn', data=dict(button=button, down=x))
                                          for x in states])
        for key in ('pgup', 'pgdn', 'home', 'end', 'kp_enter'):
            monitor = Mock()
            probe['send_input'](monitor, b'key ' + key.encode())
            monitor.command.assert_called_once_with('send-key', keys=[dict(type='qcode', data=key)])

    def test_held_key(self):
        for key in ('w', 'shift'):
            for action in (b'press', b'release'):
                monitor = Mock()
                probe['send_input'](monitor, action + b' ' + key.encode())
                monitor.command.assert_called_once_with('input-send-event', events=[
                    dict(type='key', data=dict(key=dict(type='qcode', data=key), down=action == b'press'))])

    def test_invalid_display_input(self):
        monitor = Mock()
        for line in (b'', b'key reset', b'press reset', b'release meta_l', b'press w d', b'key shift', b'key ctrl a', b'key shift reset', b'key ret extra', b'type kp_enter', b'move -1 0',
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


class TargetTests(unittest.TestCase):
    def test_platform_identity(self):
        with tempfile.TemporaryDirectory() as folder:
            a, b = (Path(folder) / name for name in ('test one.qcow2', 'copy.qcow2'))
            a.touch()
            b.touch()
            identity = platform_id(a)
            self.assertEqual(identity.version, 5)
            self.assertEqual(identity, platform_id(str(a)))
            self.assertNotEqual(identity, platform_id(b))
            self.assertEqual(a.stat().st_size, 0)

    def test_opt_in_and_conflicts(self):
        with patch.dict(os.environ, PT_TARGET='', PT_NEW_DISK_GIB=''):
            self.assertEqual(target_args(None), [])
            for size in ('0', '-1', '1G', '2049', '1.5'):
                os.environ['PT_NEW_DISK_GIB'] = size
                with self.assertRaisesRegex(SystemExit, 'integer'):
                    target_args(None)
            os.environ.update(PT_TARGET='old.qcow2', PT_NEW_DISK_GIB='32')
            with self.assertRaisesRegex(SystemExit, 'not both'):
                target_args(None)

    def test_reject_devices_and_missing_files(self):
        for path in ('/dev/null', '/missing/target.qcow2'):
            with patch.dict(os.environ, PT_TARGET=path, PT_NEW_DISK_GIB=''):
                with self.assertRaisesRegex(SystemExit, 'regular'):
                    target_args(None)

    def test_target_headers(self):
        import struct
        with tempfile.TemporaryDirectory() as folder:
            image = Path(folder) / 'blank,one.qcow2'
            with patch.dict(os.environ, PT_TARGET=str(image), PT_NEW_DISK_GIB=''), \
                    patch('vm_storage.require_nonboot', side_effect=lambda p: p):
                image.write_bytes(b'not qcow2')
                with self.assertRaisesRegex(SystemExit, 'header'):
                    target_args(None)
                for version, backing, features in ((3, 0, 4), (2, 104, 0), (1, 0, 0)):
                    header = bytearray(104)
                    struct.pack_into('>4sIQ', header, 0, b'QFI\xfb', version, backing)
                    struct.pack_into('>Q', header, 72, features)
                    image.write_bytes(header)
                    with self.assertRaisesRegex(SystemExit, 'standalone'):
                        target_args(None)
                struct.pack_into('>I', header, 4, 3)
                image.write_bytes(header)
                args = target_args(None)
                self.assertIn('blank,,one.qcow2', args[1])
                self.assertNotIn('snapshot=', args[1])
                with patch.dict(os.environ, PT_SNAPSHOT='1'):
                    self.assertIn('snapshot=on,file=', target_args(None)[1])
                self.assertIn('bus=ide.1', args[3])


class SessionTests(unittest.TestCase):
    def test_launcher_session(self):
        display = Mock()
        display.proc.poll.return_value = 0
        with patch.dict(os.environ, {'PT_LAUNCHER': '1'}, clear=True):
            self.assertIsNone(probe['observation_seconds'](True))
            self.assertEqual(probe['observation_seconds'](False), 90)
            with self.assertRaises(SystemExit) as closed:
                probe['Display'].update(display, None)
            self.assertEqual(closed.exception.code, 0)
            display.proc.poll.return_value = 1
            with self.assertRaisesRegex(SystemExit, 'Preview closed'):
                probe['Display'].update(display, None)

    def test_snapshot_requires_target(self):
        for value in ('1', 'true', 'off'):
            with patch.dict(os.environ, {'PT_SNAPSHOT': value}, clear=True):
                with self.assertRaisesRegex(SystemExit, 'PT_SNAPSHOT'):
                    target_args(None)

    def test_writable_window_has_no_automatic_cutoff(self):
        seconds = probe['observation_seconds']
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(seconds(True), 600)
            self.assertEqual(seconds(False), 90)
            for option in ('PT_TARGET', 'PT_NEW_DISK_GIB'):
                with patch.dict(os.environ, {option: '32'}):
                    self.assertIsNone(seconds(True))
                    self.assertEqual(seconds(False), 90)
                    os.environ['PT_OBSERVE_SECONDS'] = '45'
                    self.assertEqual(seconds(True), 45)
                    os.environ['PT_OBSERVE_SECONDS'] = '0'
                    with self.assertRaises(SystemExit):
                        seconds(True)
