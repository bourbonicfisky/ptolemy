#pragma once
#include "gl-wire.h"
#include <math.h>

// The sample clears the entire color and depth buffer before every batch.
// Only pixels inside the projected bounds can differ from that clear.
typedef struct { int x, y, width, height; } PixelRect;

static inline PixelRect boundsForBatch(const Batch *input) {
    float minX = 1, minY = 1, maxX = -1, maxY = -1;
    for (int i = 0; i < VERTICES; ++i) {
        Vertex v = input->v[i];
        if (!(fabsf(v.x) <= 1 && fabsf(v.y) <= 1))
            return (PixelRect){0, 0, WIDTH, HEIGHT};
        minX = fminf(minX, v.x);
        minY = fminf(minY, v.y);
        maxX = fmaxf(maxX, v.x);
        maxY = fmaxf(maxY, v.y);
    }
    // Pad by one pixel on each side for rasterizer rounding.
    int left = fmaxf(0, floorf((1 + minX) * WIDTH / 2) - 1);
    int bottom = fmaxf(0, floorf((1 + minY) * HEIGHT / 2) - 1);
    int right = fminf(WIDTH, ceilf((1 + maxX) * WIDTH / 2) + 1);
    int top = fminf(HEIGHT, ceilf((1 + maxY) * HEIGHT / 2) + 1);
    return (PixelRect){left, bottom, right - left, top - bottom};
}
