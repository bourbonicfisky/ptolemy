"""Eight-byte changes to the cooperative 400-byte stack frame."""
import struct

SIZE = 400
ALL = (1 << (SIZE // 8)) - 1


def encode(previous, current):
    if len(previous) != SIZE or len(current) != SIZE:
        raise ValueError('invalid stack frame size')
    mask = 0
    data = bytearray()
    for i in range(0, SIZE, 8):
        word = current[i:i+8]
        if previous[i:i+8] != word:
            mask |= 1 << (i // 8)
            data.extend(word)
    return struct.pack('<Q', mask) + data


def receive(read, previous, refresh):
    header = read(8)
    if len(header) != 8:
        raise ValueError('truncated change mask')
    mask = int.from_bytes(header, 'little')
    if mask > ALL or (refresh and mask != ALL):
        raise ValueError('invalid change mask or missing full refresh')
    if mask != ALL and (previous is None or len(previous) != SIZE):
        raise ValueError('missing reference frame')
    size = mask.bit_count() * 8
    data = read(size)
    if len(data) != size:
        raise ValueError('truncated frame payload')
    if mask == ALL:
        return data, 8 + size
    result = bytearray(previous)
    pos = 0
    while mask:
        bit = mask & -mask
        offset = (bit.bit_length() - 1) * 8
        result[offset:offset+8] = data[pos:pos+8]
        pos += 8
        mask ^= bit
    return bytes(result), 8 + size
