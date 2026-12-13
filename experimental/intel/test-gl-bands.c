#include "gl-bounds.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t image[HEIGHT][WIDTH][4], copy[HEIGHT][WIDTH][4];
static const uint8_t clear[] = {9,14,31,255};

static int check(PixelRect area) {
    PixelRect regions[MAX_BANDS];
    int n = trimBands(area, image, regions);
    assert(n >= 0 && n <= MAX_BANDS);
    for (int y=0; y<HEIGHT; ++y)
        for (int x=0; x<WIDTH; ++x) memcpy(copy[y][x], clear, 4);
    int next = area.y;
    for (int i=0; i<n; ++i) {
        PixelRect r = regions[i];
        assert(r.x >= area.x && r.y >= next && r.width > 0 && r.height > 0);
        assert(r.x+r.width <= area.x+area.width && r.y+r.height <= area.y+area.height);
        next = r.y+r.height;
        for (int y=r.y; y<next; ++y)
            memcpy(copy[y][r.x], image[y][r.x], 4*r.width);
    }
    assert(!memcmp(image, copy, sizeof(image)));
    return n;
}

int main(void) {
    PixelRect full = {0,0,WIDTH,HEIGHT};
    assert(check(full) == 1);
    for (int y=0; y<HEIGHT; ++y)
        for (int x=0; x<WIDTH; ++x) memcpy(image[y][x], clear, 4);
    assert(check(full) == 0);
    image[9][22][0]++;
    image[26][22][1]++;
    assert(check((PixelRect){22,9,1,18}) == 2);
    for (int y=0; y<HEIGHT; ++y) image[y][y%2 ? 0 : WIDTH-1][2]++;
    assert(check(full) == 1);
    for (int y=0; y<HEIGHT; ++y) {
        for (int x=0; x<WIDTH; ++x) memcpy(image[y][x], clear, 4);
        image[y][y][3]--;
    }
    assert(check(full) == MAX_BANDS);
    puts("PASS: band reconstruction, empty gaps, clipping and coalescing");
}
