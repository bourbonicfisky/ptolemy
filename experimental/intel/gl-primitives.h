// Single immediate-mode draw, expanded to the host's bounded triangle list.
#pragma once
#include "gl-wire.h"

// OpenGL primitive tokens. Keep this assembler independent of the GL SDK.
enum { PT_TRIANGLES=4, PT_STRIP=5, PT_FAN=6, PT_QUADS=7 };

static inline int vertexLimit(unsigned mode) {
    switch (mode) {
        case PT_TRIANGLES: return VERTICES;
        case PT_STRIP:
        case PT_FAN: return VERTICES / 3 + 2;
        case PT_QUADS: return VERTICES / 6 * 4;
        default: return 0;
    }
}

static inline int assemble(Batch *batch, unsigned mode, const Vertex *input, int n) {
    if (n < 3 || n > vertexLimit(mode)) return 0;
    int used = 0;
    if (mode == PT_TRIANGLES) {
        if (n % 3) return 0;
        for (int i = 0; i < n; ++i) batch->v[used++] = input[i];
    } else if (mode == PT_QUADS) {
        if (n % 4) return 0;
        const int order[] = {0,1,2,0,2,3};
        for (int i = 0; i < n; i += 4)
            for (int j = 0; j < 6; ++j) batch->v[used++] = input[i + order[j]];
    } else {
        for (int i = 0; i < n-2; ++i) {
            // Alternate strip winding. Fans retain the first vertex as center.
            int swap = mode == PT_STRIP && (i & 1);
            batch->v[used++] = input[mode == PT_FAN ? 0 : i + swap];
            batch->v[used++] = input[i + 1 - swap];
            batch->v[used++] = input[i + 2];
        }
    }
    // Degenerate triangles keep the original wire format and tight bounds.
    for (int i = used; i < VERTICES; ++i) batch->v[i] = input[0];
    return used;
}
