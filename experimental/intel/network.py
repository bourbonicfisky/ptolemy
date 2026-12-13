"""Opt-in Snow Leopard Ethernet. No bridges, host listeners or port forwards."""
import os
import select
import socket
import struct
import time


def network_args(peer=None):
    legacy = os.environ.get('PT_OFFLINE_NIC', '0')
    if legacy not in ('0', '1'):
        raise SystemExit('PT_OFFLINE_NIC must be 0 or 1')
    mode = os.environ.get('PT_NETWORK', 'offline' if legacy == '1' else 'none')
    if mode not in ('none', 'offline', 'isolated', 'nat'):
        raise SystemExit('PT_NETWORK must be none, offline, isolated or nat')
    if legacy == '1' and mode != 'offline':
        raise SystemExit('Unset PT_OFFLINE_NIC before choosing another network mode')
    if os.environ.get('PT_NET_TEST', '0') not in ('0', '1'):
        raise SystemExit('PT_NET_TEST must be 0 or 1')
    test = os.environ.get('PT_NET_TEST') == '1'
    if test and mode != 'isolated':
        raise SystemExit('PT_NET_TEST requires PT_NETWORK=isolated')
    if mode == 'none':
        return []
    device = 'e1000-82545em,id=offline-nic,romfile='
    if mode == 'offline':
        return ['-device', device]
    backend = 'user,id=snow-net,ipv6=off,restrict=' + ('on' if mode == 'isolated' else 'off')
    args = ['-netdev', backend, '-device', 'e1000-82545em,id=ethernet,netdev=snow-net,romfile=']
    if test:
        args = ['-netdev', backend,
                '-netdev', 'hubport,id=router,hubid=0,netdev=snow-net',
                '-netdev', f'socket,id=test-peer,fd={peer.fileno()}',
                '-netdev', 'hubport,id=test-port,hubid=0,netdev=test-peer',
                '-netdev', 'hubport,id=guest-port,hubid=0',
                '-device', 'e1000-82545em,id=ethernet,netdev=guest-port,romfile=']
    print('Intel 82545EM network:', mode, flush=True)
    return args


def observe_lease(states, data):
    """Match DHCP transaction ID, MAC and assigned address through first ARP."""
    if data[12:20] == bytes.fromhex('0806000108000604') and len(data) >= 42:
        for (mac, _), (phase, addr) in states.items():
            if phase == 5 and data[6:12] == data[22:28] == mac and data[28:32] == addr:
                return mac, addr
    if data[12:15] != b'\x08\x00\x45' or data[23:24] != b'\x11' or len(data) < 285:
        return
    packet = data[42:34+int.from_bytes(data[38:40], 'big')]
    if packet[236:240] != b'\x63\x82\x53\x63' or packet[1:3] != b'\x01\x06':
        return
    key = packet[28:34], packet[4:8]
    phase, addr = states.get(key, (0, None))
    i = 240
    while i < len(packet):
        tag = packet[i]
        i += 1
        if tag == 0:
            continue
        if tag == 255 or i >= len(packet):
            break
        n = packet[i]
        i += 1
        if tag != 53 or n != 1:
            i += n
            continue
        kind = packet[i:i+1]
        client = data[34:38] == b'\x00D\x00C' and packet[0] == 1 and key[0] == data[6:12]
        server = data[34:38] == b'\x00C\x00D' and packet[0] == 2
        if client and kind == b'\x01':
            states[key] = (1, None)
        elif server and kind == b'\x02' and phase == 1:
            states[key] = (2, packet[16:20])
        elif client and kind == b'\x03' and phase == 2:
            states[key] = (3, addr)
        elif server and kind == b'\x05' and phase == 3 and packet[16:20] == addr != bytes(4):
            states[key] = (5, addr)
        break


def checksum(data):
    total = sum(word for word, in struct.iter_unpack('!H', data + bytes(len(data) % 2)))
    while total >> 16:
        total = (total & 65535) + (total >> 16)
    return struct.pack('!H', total ^ 65535)


class NetworkTest:
    """An isolated Ethernet peer on a process-local QEMU socketpair."""
    mac = bytes.fromhex('025054000099')
    ip = socket.inet_aton('10.0.2.99')

    def __init__(self):
        self.socket, self.child = socket.socketpair()
        self.socket.settimeout(0.25)
        self.pending = b''
        self.states = {}
        self.lease = None
        self.next_ping = 0
        self.token = os.urandom(32)
        self.passed = False

    def close(self):
        self.child.close()
        self.socket.close()

    def send(self, frame):
        self.socket.sendall(struct.pack('!I', len(frame)) + frame)

    def receive(self, data):
        if not self.lease:
            self.lease = observe_lease(self.states, data)
            if self.lease:
                print('PASS: DHCP and ARP from', socket.inet_ntoa(self.lease[1]), flush=True)
            return
        mac, addr = self.lease
        if data[6:12] != mac:
            return
        if data[12:22] == bytes.fromhex('08060001080006040001') and data[38:42] == self.ip:
            self.send(mac + self.mac + bytes.fromhex('08060001080006040002')
                      + self.mac + self.ip + mac + addr)
        if (data[:6] == self.mac and data[12:15] == b'\x08\x00\x45' and data[23:24] == b'\x01'
                and data[26:34] == addr + self.ip and data[34:36] == bytes(2)
                and data[38:74] == b'PT01' + self.token and checksum(data[34:74]) == bytes(2)):
            if not self.passed:
                print("Received isolated ICMP reply", flush=True)
            self.passed = True

    def poll(self):
        # QEMU stream network framing uses a big-endian 32-bit byte count.
        if select.select([self.socket], [], [], 0)[0]:
            self.pending += self.socket.recv(65536)
        while len(self.pending) >= 4:
            size = int.from_bytes(self.pending[:4], 'big')
            if not 14 <= size <= 65535:
                raise ValueError('Invalid Ethernet frame size')
            if len(self.pending) < size + 4:
                break
            self.receive(self.pending[4:4+size])
            self.pending = self.pending[4+size:]
        if self.lease and not self.passed and time.monotonic() >= self.next_ping:
            mac, addr = self.lease
            echo = b'\x08\0\0\0PT01' + self.token
            ip = struct.pack('!BBHHHBBH', 0x45, 0, 20+len(echo), 1, 0, 64, 1, 0) + self.ip + addr
            self.send(mac + self.mac + b'\x08\x00' + ip[:10] + checksum(ip) + ip[12:]
                      + echo[:2] + checksum(echo) + echo[4:])
            self.next_ping = time.monotonic() + 2
