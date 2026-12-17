; SPDX-License-Identifier: GPL-2.0-or-later
packet:
    ; PAINT_MULTI, 640x480 BGRA, one 5x4 rectangle. Then wait and fence.
    dd 0xc0069a00, 0x02f036da, (40<<22)|(fb>>10), 0, (640<<16)|480
    dd 0xff1a334d, (2<<16)|3, (5<<16)|4
    dd 0xc0002600, 0x11111111
    ; R300 passthrough from tests/r300-test.h. Draw a red triangle
    ; into the same BGRA surface, with an asymmetric diagonal.
%macro reg 2
    dd (%1)>>2, %2
%endmacro
%ifdef X1600
    reg 0x43e0, 0
    reg 0x43e4, 63|(63<<13)
%else
    reg 0x43e0, 1440|(1440<<13)
    reg 0x43e4, 1503|(1503<<13)
%endif
    reg 0x2140, 1<<8
    reg 0x20b4, 4
    reg 0x2150, 3|(1<<13)
    reg 0x21e0, 0xf688
    reg 0x2090, 1
%ifdef X1600
    ; RV530 OUT writes C0.rgba * 1 + 0. Indexed uploads advance per word.
    reg 0x4630, 0
    reg 0x4250, 0
    reg 0x4254, 0x00078105
    reg 0x4254, 0x00000100
    reg 0x4254, 0x00000100
    reg 0x4254, 0x00db0220
    reg 0x4254, 0x00c0c000
    reg 0x4254, 0x20490000
    reg 0x4250, 0x10000
    reg 0x4254, 0x3f800000
    reg 0x4254, 0
    reg 0x4254, 0
    reg 0x4254, 0x3f800000
%else
    reg 0x4600, 0
    reg 0x4604, 0
    reg 0x4608, 0
    reg 0x4610, 0
    reg 0x4614, 0
    reg 0x4618, 0
    reg 0x461c, 0x400000
    reg 0x4620, 0
    reg 0x46c0, (7<<26)|32
    reg 0x47c0, (1<<24)|32
    reg 0x48c0, (21<<7)|(20<<14)
    reg 0x49c0, 9|(17<<7)|(16<<14)
    reg 0x4c00, 0x3f0000
    reg 0x4c0c, 0x3f0000
%endif
    reg 0x4e0c, 15
    reg 0x4e28, fb
    reg 0x4e38, (6<<21)|640
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 16.0, 16.0, 0.0, 1.0
    dd 48.0, 16.0, 0.0, 1.0
    dd 16.0, 47.0, 0.0, 1.0
    ; Overlay a quarter-opacity blue triangle, preserving destination alpha.
%ifdef X1600
    reg 0x4250, 0x10000
    reg 0x4254, 0
    reg 0x4254, 0
    reg 0x4254, 0x3f800000
    reg 0x4254, 0x3e800000
%else
    reg 0x4c00, 0
    reg 0x4c08, 0x3f0000
    reg 0x4c0c, 0x3d0000
%endif
    reg 0x4e0c, 7
    reg 0x4e04, (39<<24)|(38<<16)|1
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 20.0, 20.0, 0.0, 1.0
    dd 36.0, 20.0, 0.0, 1.0
    dd 20.0, 35.0, 0.0, 1.0
%ifdef X1600
    ; Retail WindowServer unscaled LD + opaque OUT. Cross a texel
    ; boundary halfway along the top edge using nearest filtering.
    reg 0x4e0c, 15
    reg 0x4e04, 0
    reg 0x20b4, 8
    reg 0x2150, 0x21030003
    reg 0x21e0, 0xf688f688
    reg 0x2094, 4
    reg 0x4300, 4
    reg 0x4320, 0x10
    reg 0x4074, 0xc2040
    reg 0x4104, 1
    reg 0x4400, 0xa12
    reg 0x4480, 0x80000803
    reg 0x44c0, 0xaa0c
    reg 0x4500, 3
    reg 0x4540, 0x920000
    reg 0x4630, 0x10000
    reg 0x4250, 0
    reg 0x4254, 0x3807
    reg 0x4254, 0x0e400000
    reg 0x4254, 0xe4000400
    reg 0x4254, 0
    reg 0x4254, 0
    reg 0x4254, 0
    reg 0x4254, 0x78105
    reg 0x4254, 0x10040000
    reg 0x4254, 0x10040100
    reg 0x4254, 0xdb0220
    reg 0x4254, 0xc18000
    reg 0x4254, 0x20490000
    dd 0xc0183500, 4|(3<<4)|(3<<16)
    dd 50.0, 50.0, 0.0, 1.0, 1.5, 0.5, 0.0, 1.0
    dd 62.0, 50.0, 0.0, 1.0, 2.5, 0.5, 0.0, 1.0
    dd 50.0, 61.0, 0.0, 1.0, 1.5, 0.5, 0.0, 1.0
%ifdef FINDER_MAD
    ; The Snow Leopard single-sample fade at half intensity.
    reg 0x4250, 0x10001
    reg 0x4254, 0x3f000000
    reg 0x4254, 0
    reg 0x4254, 0
    reg 0x4254, 0
    reg 0x4250, 0
    dd (11<<16)|(1<<15)|(0x4254>>2)
    dd 0x7807, 0x0e400000, 0xe4000400, 0, 0, 0
    dd 0x78105, 0x10040400, 0x10040000, 0x2a20, 0xac000, 0x18220000
    dd 0xc0183500, 4|(3<<4)|(3<<16)
    dd 35.0, 50.0, 0.0, 1.0, 1.5, 0.5, 0.0, 1.0
    dd 47.0, 50.0, 0.0, 1.0, 2.5, 0.5, 0.0, 1.0
    dd 35.0, 61.0, 0.0, 1.0, 1.5, 0.5, 0.0, 1.0
%endif
    ; Projected X8 mask. (3,1,0,2) selects (1.5,0.5) after division.
    ; Two independent interpolators feed colour and texture coordinates.
    reg 0x20b4, 12
    reg 0x2150, 0x01030003
    reg 0x2154, 0x2203
    reg 0x21e4, 0xf688
    reg 0x2090, 3
    reg 0x4300, 0x40084
    reg 0x4320, 0x10030
    reg 0x44c0, 0x124000
    reg 0x4250, 0
    dd (11<<16)|(1<<15)|(0x4254>>2)
    dd 0x4007, 0x0ec00000, 0xe401e401, 0, 0, 0
    dd 0x78105, 0x10040000, 0x10000400, 0xdb0220, 0x68c000, 0x20490000
    dd 0xc0243500, 4|(3<<4)|(3<<16)
    dd 4.0, 50.0, 0.0, 1.0, 1.0, 1.0, 0.0, 0.5, 3.0, 1.0, 0.0, 2.0
    dd 16.0, 50.0, 0.0, 1.0, 1.0, 1.0, 0.0, 0.5, 3.0, 1.0, 0.0, 2.0
    dd 4.0, 61.0, 0.0, 1.0, 1.0, 1.0, 0.0, 0.5, 3.0, 1.0, 0.0, 2.0
    ; Normalized framebuffer lookup. Position and UV bypass the PVS.
    ; Only RS_COUNT supplies the two texture components.
    reg 0x20b4, 4
    reg 0x2150, 0x26010001
    reg 0x21e0, 0xfb08fb08
    reg 0x2090, 1
    reg 0x2094, 0
    reg 0x4300, 2
    reg 0x4320, 0x10
    reg 0x4074, 0xffe040
    reg 0x44c0, 0xa60c
    reg 0x4250, 0
    dd (11<<16)|(1<<15)|(0x4254>>2)
    dd 0x7803, 0x2400000, 0xe400e400, 0, 0, 0
    dd 0x78105, 0, 0, 0xdb0220, 0xc0c000, 0x20490000
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 25.0, 50.0, 0.625, 0.25
    dd 37.0, 50.0, 0.625, 0.25
    dd 25.0, 61.0, 0.625, 0.25
    ; WindowServer copies a framebuffer region using a single point.
    ; XY and a zero scalar share the stream with generated S,T.
    reg 0x4008, 0x10001
    reg 0x20b4, 3
    reg 0x2150, 0x26000001
    reg 0x21e0, 0xfb24fb08
    reg 0x4200, 0x3e800000
    reg 0x4204, 0x3f800000
    reg 0x4208, 0x3f400000
    reg 0x420c, 0
    reg 0x421c, (48<<16)|24
    dd 0xc0033500, 0x10031, 40.0, 6.0, 0.0
%endif
    dd 0x15e0>>2, 0x1234abcd
end_packet:
