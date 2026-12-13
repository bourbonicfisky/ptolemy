"""Pinned Core 2 objects and expected guest frame chains with frame pointers."""
import struct

# SHA-256 of unlinked __text, symbol offsets and Mach-O BRANCH relocations.
# Offsets are relative to the entry PC of the outer caller.
CASES = {
    ('caller', 'Oz'): ('e32e95f50042a462165d9cb2f585e25c75fadd4264a95767d53efb31db2e712f',
                       {'_mix': 23, '_wrap': 36}, {5: '_wrap', 13: '_mix', 41: '_mix'}),
    ('caller', 'O2'): ('948984ec2d769cc97fc94ecf53ccf2987931be41b59af03184f7f642147c70a2',
                       {'_mix': 32, '_wrap': 48}, {5: '_wrap', 13: '_mix', 53: '_mix'}),
    ('locals', 'Oz'): ('f6e8b61558750a19c9c35d5efa9d7270bcee85b915267bce33cb765531d392b5',
                       {'_mix': 47}, {21: '_mix'}),
    ('locals', 'O2'): ('4613b7cbbd685b5e4a2c682a4694da54e6375d37a8a0484facfdca1408085217',
                       {'_mix': 48}, {21: '_mix'}),
    ('byref', 'Oz'): ('0db86f41f8cf850b14a9178e121d3783e9cd85f05bde9223c4592f411864b9d5',
                      {'_combine': 37}, {23: '_combine'}),
    ('byref', 'O2'): ('800dff331e3d82a053f0cddf8a8de06ddc085ea510558ca320cd99834fb5b33f',
                      {'_combine': 48}, {21: '_combine'}),
    ('array_caller', 'Oz'): ('c127017e46c1ef7cd6d195a8dfc3f43146f44dda678c54b0bffdc968bcdadfbd',
                             {'_sum': 18}, {5: '_sum'}),
    ('array_caller', 'O2'): ('a04e9214c695c1f77df4c72a56839db3d294c1e9420f097769f952a3ba8d9b19',
                             {'_sum': 32}, {5: '_sum'}),
    ('redzone', 'Oz'): ('0a415b3e449a6710707ba4c25404e5a4be65bba8a3de9baf0d1efb1d5d8d8bc1',
                        {}, {}),
}


def check(name, mode, initial, result, count):
    mask = (1 << 64) - 1

    def swap(x):
        return int.from_bytes((x & mask).to_bytes(8, 'little'), 'big')

    arg, rbp = struct.unpack_from('<QQ', initial, 64)
    ram = bytearray(initial[-256:])
    struct.pack_into('<Q', ram, 240, rbp)
    if name == 'caller':
        wrap = CASES[name, mode][1]['_wrap']
        answer = swap(swap(arg + 17) + 3 + 17) + 7
        struct.pack_into('<4Q', ram, 208, 0x60e0, 0x9000 + wrap + 9, 0x60f0, 0x9011)
    elif name == 'locals':
        b = (arg + 5) & mask
        c = swap(arg + 17)
        answer = (arg ^ b) + c
        struct.pack_into('<QQ', ram, 192, 0x60f0, 0x9019)
        struct.pack_into('<3Q', ram, 216, arg, b, c)
    elif name == 'byref':
        saved = (arg + 5) & mask
        answer = swap(saved) + 7
        struct.pack_into('<QQ', ram, 208, 0x60f0, 0x901b if mode == 'Oz' else 0x9019)
        struct.pack_into('<Q', ram, 232, saved)
        if struct.unpack_from('<Q', result, 64)[0] != 0x60e8:
            raise RuntimeError('incorrect guest address passed by reference')
    elif name == 'array_caller':
        if arg != 0x6000 or struct.unpack_from('<Q', initial, 56)[0] != count:
            raise RuntimeError('incorrect array arguments')
        seed = struct.unpack_from('<Q', initial, 24)[0]
        answer = swap(seed + sum(struct.unpack_from('<16Q', ram)[:count])) + 7
        struct.pack_into('<QQ', ram, 224, 0x60f0, 0x9009)
    elif name == 'redzone':
        a = arg & 0xffffffff
        b = (a + 5) & 0xffffffff
        struct.pack_into('<II', ram, 232, a, b)
        answer = a ^ b
    else:
        raise ValueError(name)
    answer &= mask
    if (result[-256:] != ram or struct.unpack_from('<Q', result, 72)[0] != rbp or
            struct.unpack_from('<Q', result, 8)[0] != ((answer << 7) & mask | answer >> 57)):
        raise RuntimeError(f'{mode} {name} saved frame, RBP or return value mismatch')
