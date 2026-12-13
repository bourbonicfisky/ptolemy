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

// Both renderers clear to RGBA (9,14,31,255). The guest has already
// cleared the window. Trim empty columns independently in each band.
enum { BAND_HEIGHT = 8, MAX_BANDS = (HEIGHT + BAND_HEIGHT - 1) / BAND_HEIGHT };

static inline int clearPixel(const uint8_t p[4]) {
    return p[0] == 9 && p[1] == 14 && p[2] == 31 && p[3] == 255;
}

static inline int trimBands(PixelRect area, const uint8_t image[HEIGHT][WIDTH][4],
                            PixelRect out[MAX_BANDS]) {
    int count = 0;
    for (int y = area.y; y < area.y + area.height; y += BAND_HEIGHT) {
        int end = y + BAND_HEIGHT;
        if (end > area.y + area.height) end = area.y + area.height;
        int left = area.x + area.width, right = area.x;
        for (int row = y; row < end; ++row) {
            int x = area.x;
            while (x < left && clearPixel(image[row][x])) ++x;
            left = x;
            if (left == area.x + area.width) continue;
            x = area.x + area.width;
            while (x > right && clearPixel(image[row][x-1])) --x;
            right = x;
            if (left == area.x && right == area.x + area.width) break;
        }
        if (left >= right) continue;
        PixelRect *last = count ? &out[count-1] : NULL;
        if (last && last->y + last->height == y && last->x == left && last->width == right-left)
            last->height += end-y;
        else
            out[count++] = (PixelRect){left, y, right-left, end-y};
    }
    return count;
}
