"""Private Ethernet link to the Snow Leopard text clipboard helper."""
import os
import socket
import struct
import time
from network import NetworkTest, checksum

LIMIT = 1024 * 1024
CHUNK = 1200
HEADER = struct.Struct('!4sIII')


class Clipboard(NetworkTest):
    # A point-to-point subnet with no default route, DNS or host listener.
    mac = bytes.fromhex('025054434c01')
    guest = bytes.fromhex('025054434c02')
    ip = socket.inet_aton('192.0.2.1')
    addr = socket.inet_aton('192.0.2.2')

    def __init__(self, deliver):
        super().__init__()
        self.deliver = deliver
        self.port = None
        self.transfer = None
        self.files_enabled = False
        self.last_seen = 0
        self.pending_op = None
        self.seq = int.from_bytes(os.urandom(4), 'big')

    def args(self):
        return ['-netdev', f'socket,id=clip,fd={self.child.fileno()}',
                '-device', 'e1000-82545em,netdev=clip,romfile=,mac=02:50:54:43:4c:02']

    def udp(self, src, dst, data, broadcast=False):
        target = b'\xff'*4 if broadcast else self.addr
        udp = struct.pack('!HHHH', src, dst, 8+len(data), 0) + data
        ip = struct.pack('!BBHHHBBH', 0x45, 0, 20+len(udp), 1, 0, 64, 17, 0) + self.ip + target
        self.send((b'\xff'*6 if broadcast else self.guest) + self.mac + b'\x08\x00'
                  + ip[:10] + checksum(ip) + ip[12:] + udp)

    def dhcp(self, req):
        if len(req) < 244 or req[28:34] != self.guest or req[236:240] != bytes.fromhex('63825363'):
            return
        pos = 240
        while pos+2 < len(req):
            tag, size = req[pos:pos+2]
            if tag == 255:
                return
            if tag == 53 and size == 1:
                kind = {1: 2, 3: 5}.get(req[pos+2])
                if kind:
                    packet = (b'\x02' + req[1:8] + bytes(8) + self.addr + self.ip + bytes(4)
                              + self.guest + bytes(202) + req[236:240] + bytes([53,1,kind,54,4])
                              + self.ip + bytes([1,4,255,255,255,252,51,4,0,1,81,128,255]))
                    self.udp(67, 68, packet.ljust(300, b'\0'), True)
                return
            pos += 1 if tag == 0 else 2+size

    def receive(self, frame):
        if len(frame) < 42 or frame[6:12] != self.guest:
            return
        if frame[12:22] == bytes.fromhex('08060001080006040001') and frame[38:42] == self.ip:
            self.send(self.guest + self.mac + bytes.fromhex('08060001080006040002')
                      + self.mac + self.ip + self.guest + frame[28:32])
            return
        if frame[12:15] != b'\x08\x00E' or frame[23] != 17 or int.from_bytes(frame[20:22],'big') & 0x3fff:
            return
        src, dst, length = struct.unpack('!HHH', frame[34:40])
        payload = frame[42:34+length]
        if (src, dst) == (68, 67):
            self.dhcp(payload)
        elif dst == 48521 and frame[26:34] == self.addr + self.ip:
            if payload in (b'PTCL1', b'PTCL2'):
                self.files_enabled = payload == b'PTCL2'
                if self.port is None:
                    print('Snow clipboard helper connected', flush=True)
                self.port = src
                self.last_seen = time.monotonic()
            elif src == self.port:
                if self.transfer and payload[:4] in (b'NEXT', b'SAVE', b'FERR'):
                    self.transfer.reply(payload)
                    self.last_seen = time.monotonic()
                else:
                    self.reply(payload)

    def can_drop(self):
        return self.files_enabled and self.port is not None and time.monotonic()-self.last_seen <= 5

    def request(self, op, data=b'', token=b''):
        if self.port is None or time.monotonic()-self.last_seen > 5:
            if op in ('copy', 'cut'):
                # Still issue the native guest shortcut when sharing isn't ready.
                self.deliver('marked', op)
            else:
                self.deliver('error', 'Open Ptolemy Clipboard on PTCLIP in Snow Leopard, then paste again.')
            return
        if op not in ('copy', 'cut', 'paste') or (op == 'paste' and not data):
            return
        if len(data) > LIMIT or self.pending_op:
            self.deliver('error', 'Clipboard busy or text exceeds 1 MiB')
            return
        self.seq = (self.seq+1) & 0xffffffff
        self.pending_op = op
        self.token = token
        self.marking = op != 'paste'
        self.data = data
        self.offset = 0
        self.total = None
        self.next_send = 0
        self.deadline = time.monotonic()+10

    def reply(self, payload):
        if not self.pending_op or len(payload) < HEADER.size:
            return
        kind, seq, offset, total = HEADER.unpack_from(payload)
        part = payload[HEADER.size:]
        if seq != self.seq or offset != self.offset:
            return
        if self.marking:
            if kind == b'ACK ':
                self.marking = False
                self.deliver('marked', self.pending_op)
                self.pending_op = 'copy'
                self.next_send = time.monotonic()+0.4
            return
        if kind == b'FAIL':
            self.pending_op = None
            self.deliver('error', 'Guest clipboard unavailable or text exceeds 1 MiB')
            return
        if self.pending_op == 'copy':
            if (kind != b'TEXT' or not self.offset < total <= LIMIT or self.total not in (None, total)
                    or len(part) != min(CHUNK, total-self.offset)):
                return
            self.total = total
            self.data += part
            self.offset += len(part)
        else:
            if kind != b'DONE' or total != len(self.data):
                return
            self.offset += min(CHUNK, total-self.offset)
        if self.offset == total:
            op, self.pending_op = self.pending_op, None
            self.deliver(op, self.data if op == 'copy' else self.token)
            self.data = b''
        self.deadline = time.monotonic()+10
        self.next_send = 0

    def poll(self):
        super().poll()
        now = time.monotonic()
        if not self.pending_op or now < self.next_send:
            return
        if now > self.deadline:
            self.pending_op = None
            self.data = b''
            self.deliver('error', 'Clipboard transfer timed out')
            return
        copy = self.pending_op == 'copy'
        kind = b'MARK' if self.marking else (b'GET ' if copy else b'PUT ')
        header = HEADER.pack(kind, self.seq, self.offset, 0 if copy else len(self.data))
        self.udp(48521, self.port, header + (b'' if copy else self.data[self.offset:self.offset+CHUNK]))
        self.next_send = now + 0.3
