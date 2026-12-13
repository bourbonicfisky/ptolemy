"""Host tests for the QEMU Ethernet peer and RAM display."""
import os
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import Mock, patch

from network import NetworkTest, checksum, network_args, observe_lease
import scanout

MAC = bytes.fromhex('525400123456')
IP = bytes([10, 0, 2, 15])


def dhcp(kind, xid=b'snow', addr=IP):
    client = kind in (1, 3)
    packet = bytearray(240)
    packet[:3] = bytes([1 if client else 2, 1, 6])
    packet[4:8] = xid
    packet[16:20] = bytes(4) if client else addr
    packet[28:34] = MAC
    packet[236:] = bytes.fromhex('63825363') + bytes([0, 53, 1, kind, 255])
    udp = struct.pack('!HHHH', 68 if client else 67, 67 if client else 68, 8+len(packet), 0)
    return (bytes(6) + (MAC if client else bytes(6)) + b'\x08\x00\x45' + bytes(8)
            + b'\x11' + bytes(10) + udp + packet)


def arp(addr):
    return bytes(6) + MAC + bytes.fromhex('08060001080006040001') + MAC + addr + bytes(6) + IP


class NetworkTests(unittest.TestCase):
    @patch.dict(os.environ, {}, clear=True)
    def test_network_modes(self):
        self.assertEqual(network_args(), [])
        os.environ['PT_OFFLINE_NIC'] = '1'
        self.assertNotIn('-netdev', network_args())
        os.environ['PT_NETWORK'] = 'nat'
        with self.assertRaises(SystemExit):
            network_args()
        del os.environ['PT_OFFLINE_NIC']
        self.assertIn('restrict=off', network_args()[1])
        os.environ['PT_NET_TEST'] = '1'
        with self.assertRaises(SystemExit):
            network_args()
        os.environ['PT_NETWORK'] = 'isolated'
        peer = NetworkTest()
        self.addCleanup(peer.close)
        args = network_args(peer.child)
        self.assertIn('restrict=on', args[1])
        self.assertNotIn('hostfwd', ' '.join(args))
        os.environ['PT_NETWORK'] = 'bridge'
        with self.assertRaises(SystemExit):
            network_args()

    def test_address_and_transaction_must_match(self):
        states = {}
        for packet in (dhcp(1), dhcp(2), dhcp(3), dhcp(5, xid=b'bad!'),
                       dhcp(5, addr=bytes(4)), arp(IP), dhcp(5), arp(bytes(4))):
            self.assertIsNone(observe_lease(states, packet))
        self.assertEqual(observe_lease(states, arp(IP)), (MAC, IP))

    def test_stream_and_echo(self):
        peer = NetworkTest()
        self.addCleanup(peer.close)
        peer.child.settimeout(1)
        frames = [dhcp(k) for k in [1, 2, 3, 5]] + [arp(IP)]
        stream = b''.join(struct.pack('!I', len(p)) + p for p in frames)
        peer.child.sendall(stream[:3])
        peer.poll()
        self.assertIsNone(peer.lease)
        peer.child.sendall(stream[3:])
        peer.poll()
        self.assertEqual(peer.lease, (MAC, IP))
        request = peer.child.recv(1024)[4:]
        self.assertEqual(checksum(request[14:34]), bytes(2))
        self.assertEqual(checksum(request[34:]), bytes(2))
        reply = peer.mac + MAC + request[12:26] + IP + peer.ip
        echo = bytes(4) + request[38:]
        reply += bytes(2) + checksum(echo) + echo[4:]
        peer.receive(reply[:-1])
        self.assertFalse(peer.passed)
        peer.receive(reply)
        self.assertTrue(peer.passed)


class DisplayTests(unittest.TestCase):
    @patch.dict(os.environ, {}, clear=True)
    def test_mode_limits(self):
        args = ['-machine', 'q35,accel=tcg', '-m', '4096']
        self.assertFalse(scanout.configure(args, Path('.')))
        os.environ['PT_VIDEO'] = 'ramfb'
        for key, value in [('PT_RAM_MB', '4096'), ('PT_RESOLUTION', '1280x800')]:
            with patch.dict(os.environ, {key: value}), self.assertRaises(SystemExit):
                scanout.configure(args, Path('.'))
        self.assertTrue(scanout.configure(args, Path('.')))
        self.assertEqual(args[3], '2048')
        self.assertIn('ramfb', args)

    def test_publication_requires_exact_pixels_and_resumes_vm(self):
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            monitor = Mock()
            geometry = (4096, 4096, 1024, 768, 32)
            with self.assertRaises(ValueError):
                scanout.verify(monitor, work, (2**31, *geometry[1:]))
            monitor.command.assert_not_called()
            with self.assertRaises(FileNotFoundError):
                scanout.verify(monitor, work, geometry)
            monitor.command.assert_called_with('cont')
            count = 1024*768
            (work / 'guest.ram').write_bytes(bytes(4096) + b'\x01\x02\x03\xff'*count)
            ppm = work / 'verify.ppm'
            ppm.write_bytes(b'P6\n1024 768\n255\n' + bytes(count*3))
            self.assertFalse(scanout.verify(monitor, work, geometry))
            self.assertFalse((work / 'offset').exists())
            ppm.write_bytes(b'P6\n1024 768\n255\n' + b'\x03\x02\x01'*count)
            self.assertTrue(scanout.verify(monitor, work, geometry))
            self.assertEqual((work / 'offset').read_text(), '4096')
