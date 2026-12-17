// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

// One worker thread owns all HVF calls, including destruction.
typedef struct NativeFrame NativeFrame;
enum { REFERENCE, SMALL, MEDIUM, LARGE, FRAME_COUNT };
typedef struct { unsigned width, height; } Dimensions;
extern const Dimensions dimensions[FRAME_COUNT];
typedef struct { double x, y, zoom; } Viewport;
#define HOME_VIEW ((Viewport){-0.5, 0.0, 1.0})
typedef struct {
    const uint32_t *pixels; // valid until the next render
    uint32_t hash;
    double ms;
} FrameResult;
NativeFrame *frame_open(void);
bool frame_render(NativeFrame *, unsigned, Viewport, FrameResult *);
void frame_close(NativeFrame *);
int frame_test(void);
int frame_benchmark(void);
bool frame_preview(NativeFrame *, unsigned, Viewport, FrameResult *);
