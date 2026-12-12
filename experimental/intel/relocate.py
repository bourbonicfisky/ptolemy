"""Relocate the PEI and DXE volumes and LockBox of one UTM OVMF build.
Only use with a disposable, S3-disabled Q35 guest. No changes to the source.
"""
from pathlib import Path
import hashlib
import lzma
import struct
import sys

SHA = "d23e35c96cbf47468e5c7c2ce82cfa0c825d4e916bb6bacbf3d8d81556350fe3"
DELTA = 32 << 20


def shift(image, offsets):
    for pos in offsets:
        address, = struct.unpack_from("<I", image, pos)
        if address not in (0x806000, 0x80600c, 0x806fdc, 0x820000, 0x820028,
                           0x900000, 0x900028, 0x90002c, 0x1500000):
            raise ValueError(f"Unexpected address at {pos:#x}")
        struct.pack_into("<I", image, pos, address + DELTA)


def relocate(data):
    if hashlib.sha256(data).hexdigest() != SHA:
        raise ValueError("Unsupported OVMF build. Refusing to relocate.")
    image = bytearray(data)
    # SEC copy destinations, FV header checks and PEI entry. Leave the
    # initial stack and decompression scratch buffers at their original bases.
    shift(image, [0x34bdbe, 0x34bfb7, 0x34bfc7, 0x34c012, 0x34c033, 0x34c045])
    fv = bytearray(lzma.decompress(data[0xa8:0xe9427], format=lzma.FORMAT_ALONE))
    # Platform PEI memory bounds, FV HOBs and LockBox storage.
    shift(fv, [0xc237, 0xc245, 0xc3d2, 0xc3e1, 0xc55d, 0xc580, 0xc585,
               0xc5ca, 0xc5e2, 0xc603])
    # LockBox references in PEI and DXE.
    shift(fv, [0x10112, 0x1011d, 0x10124, 0x10131,
               0x202453, 0x20245e, 0x202469, 0x202470, 0x20247d,
               0x208bb4, 0x208bbf, 0x208bca, 0x208bd1, 0x208bde])
    # PEI modules execute in place. Rebase their PE32+ DIR64 fixups.
    for pe in (0x240, 0x65c0, 0x8440, 0x8cc0, 0x9240, 0xd8c0, 0xf4c0, 0x10640):
        base = pe - 0x80
        old, = struct.unpack_from("<Q", fv, pe + 48)
        if old != 0x820000 + base - 0x80:
            raise ValueError("Unexpected PEI image base")
        struct.pack_into("<Q", fv, pe + 48, old + DELTA)
        rva, size = struct.unpack_from("<II", fv, pe + 176)
        pos = base + rva
        limit = pos + size
        while pos < limit:
            page, length = struct.unpack_from("<II", fv, pos)
            if length < 8 or pos + length > limit:
                raise ValueError("Invalid relocation block")
            for offset in range(pos+8, pos+length, 2):
                fix, = struct.unpack_from("<H", fv, offset)
                if fix >> 12 == 0:
                    continue
                if fix >> 12 != 10:
                    raise ValueError("Unsupported relocation")
                target = base + page + (fix & 4095)
                value, = struct.unpack_from("<Q", fv, target)
                struct.pack_into("<Q", fv, target, value + DELTA)
            pos += length
    packed = lzma.compress(fv, format=lzma.FORMAT_ALONE, preset=6)
    packed = packed[:5] + struct.pack("<Q", len(fv)) + packed[13:]
    end = 0xa8 + len(packed)
    if end > 0x348000 or any(b != 255 for b in data[0xe9427:0x348000]):
        raise ValueError("Unexpected firmware volume layout")
    image[0xa8:0x348000] = packed + b'\xff' * (0x348000-end)
    for pos, base in [(0x8c, 0x78), (0x90, 0x90)]:
        image[pos:pos+3] = (end-base).to_bytes(3, 'little')
    image[0x88] = 0
    image[0x88] = -sum(image[0x78:0x89] + image[0x8a:0x8f]) & 255
    return image


if __name__ == "__main__":
    result = relocate(Path(sys.argv[1]).read_bytes())
    with open(sys.argv[2], "xb") as out:
        out.write(result)
