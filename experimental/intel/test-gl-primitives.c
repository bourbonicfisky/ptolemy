#include "gl-primitives.h"
#include <assert.h>
#include <stdio.h>

static void check(unsigned mode, int n, const char *order) {
    Vertex v[VERTICES] = {0};
    for (int i=0; i<VERTICES; i++) v[i].x = i;
    Batch b;
    int used = assemble(&b, mode, v, n);
    int i = 0;
    for (; order[i]; ++i) assert(b.v[i].x == order[i]-'0');
    assert(used == i);
    for (; i<VERTICES; i++) assert(b.v[i].x == 0);
}

int main(void) {
    check(PT_TRIANGLES, 6, "012345");
    check(PT_QUADS, 8, "012023456467");
    check(PT_STRIP, 6, "012213234435");
    check(PT_FAN, 6, "012023034045");
    Vertex v[VERTICES] = {0};
    Batch b;
    for (unsigned mode=4; mode<=7; ++mode) {
        int n = vertexLimit(mode);
        assert(assemble(&b, mode, v, n) == VERTICES);
        assert(!assemble(&b, mode, v, n+1));
        assert(!assemble(&b, mode, v, 2));
    }
    assert(!assemble(&b, PT_TRIANGLES, v, 5));
    assert(!assemble(&b, PT_QUADS, v, 6));
    assert(!assemble(&b, 42, v, 3));
    puts("PASS: triangle, quad, strip and fan ordering, padding and limits");
}
