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
    reg 0x4e0c, 15
    reg 0x4e28, fb
    reg 0x4e38, (6<<21)|640
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 16.0, 16.0, 0.0, 1.0
    dd 48.0, 16.0, 0.0, 1.0
    dd 16.0, 47.0, 0.0, 1.0
    ; Overlay a quarter-opacity blue triangle, preserving destination alpha.
    reg 0x4c00, 0
    reg 0x4c08, 0x3f0000
    reg 0x4c0c, 0x3d0000
    reg 0x4e0c, 7
    reg 0x4e04, (39<<24)|(38<<16)|1
    dd 0xc00c3500, 4|(3<<4)|(3<<16)
    dd 20.0, 20.0, 0.0, 1.0
    dd 36.0, 20.0, 0.0, 1.0
    dd 20.0, 35.0, 0.0, 1.0
    dd 0x15e0>>2, 0x1234abcd
end_packet:
