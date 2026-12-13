// Opt-in Snow Leopard library for the unmodified, single-threaded cube binary.
// Only the four calls used by this sample are translated. No system changes.
#define GL_SILENCE_DEPRECATION
#define PT_GL_LIBRARY
#include <OpenGL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include "gl-client.h"
#include "gl-runs.h"
#include "gl-timing.h"

static int active, connected;
static unsigned frames;
static int fullFrame;
static uint64_t start, geometryTicks, exchangeTicks, decodeTicks, drawTicks, pixelCount;
static GLubyte rgb[3], savedColor[24][3];
static GLfloat savedPoint[24][3];
static uint8_t packet[FRAME_BYTES];

static void begin(GLenum mode) {
    if (mode == GL_QUADS && connected != -1) {
        GLint viewport[4];
        glGetIntegerv(GL_VIEWPORT, viewport);
        if (!viewport[0] && !viewport[1] && viewport[2] == WIDTH && viewport[3] == HEIGHT) {
            if (!connected) {
                connected = openHost(PT_GL_PORT) ? 1 : -1;
                const char *option = getenv("PT_GL_FULL");
                fullFrame = option && !strcmp(option, "1");
            }
            if (connected == 1) {
                start = mach_absolute_time();
                active = 1;
                beginQuads(mode);
                return;
            }
            fputs("Host unavailable, using local OpenGL\n", stderr);
        }
    }
    glBegin(mode);
}

static void paint(const GLubyte *value) {
    if (!active) { glColor3ubv(value); return; }
    memcpy(rgb, value, sizeof(rgb));
    setColor(value);
}

// Replay the original calls if the submitted batch cannot be translated.
static void replay(void) {
    active = 0;
    glBegin(GL_QUADS);
    for (int i = 0; i < count; i++) {
        glColor3ubv(savedColor[i]);
        glVertex3fv(savedPoint[i]);
    }
    glColor3ubv(rgb);
}

static void vertex(const GLfloat *point) {
    if (!active) { glVertex3fv(point); return; }
    int index = count;
    if (!tryVertex(point)) {
        replay();
        glVertex3fv(point);
        return;
    }
    memcpy(savedPoint[index], point, sizeof(savedPoint[index]));
    memcpy(savedColor[index], rgb, sizeof(rgb));
}

// This diagnostic synchronizes with GL. Keep it out of normal timing runs.
static void verifyBackBuffer(void) {
    static GLubyte actual[HEIGHT][WIDTH][4];
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ROW_LENGTH, WIDTH);
    glReadPixels(0, 0, WIDTH, HEIGHT, GL_RGBA, GL_UNSIGNED_BYTE, actual);
    glPopClientAttrib();
    GLenum error = glGetError();
    unsigned mismatches = 0;
    for (int y=0; y<HEIGHT; y++) for (int x=0; x<WIDTH; x++) {
        for (int c=0; c<3; c++) {
            if (abs(actual[y][x][c] - pixels[y][x][c]) > 1) {
                mismatches++;
                break;
            }
        }
    }
    fprintf(stderr, "Back buffer %u RGB mismatches of %d pixels, GL error %u\n",
            mismatches, WIDTH * HEIGHT, error);
    if (error || mismatches) exit(1);
}

static void end(void) {
    if (!active) { glEnd(); return; }
    if (count != 24) { replay(); glEnd(); return; }
    uint32_t size;
    PixelRect rect = fullFrame ? (PixelRect){0, 0, WIDTH, HEIGHT} : boundsForBatch(&batch);
    uint64_t prepared = mach_absolute_time();
    int received = transfer(host, &batch, sizeof(batch), 1) && transfer(host, &size, 4, 0) &&
                   size <= FRAME_BYTES && transfer(host, packet, size, 0);
    uint64_t arrived = mach_absolute_time();
    if (!received || !unpackFrame((uint8_t *)pixels, packet, size)) {
        close(host);
        connected = -1;
        fputs("Host disconnected, replaying on local OpenGL\n", stderr);
        replay();
        glEnd();
        return;
    }
    active = 0;
    glColor3ubv(rgb);
    uint64_t decoded = mach_absolute_time();
    drawHostPixels(rect);
    drawTicks += mach_absolute_time() - decoded;
    geometryTicks += prepared - start;
    exchangeTicks += arrived - prepared;
    decodeTicks += decoded - arrived;
    pixelCount += rect.width * rect.height;
    if (++frames == 1) {
        fputs("Ptolemy received first host frame\n", stderr);
        const char *verify = getenv("PT_GL_VERIFY");
        if (verify && !strcmp(verify, "1")) verifyBackBuffer();
    }
}

__attribute__((destructor)) static void finish(void) {
    if (connected == 1) close(host);
    if (frames) {
        fprintf(stderr, "Mean ms geometry %.3f exchange %.3f decode %.3f draw %.3f\n",
                meanMillis(geometryTicks, frames), meanMillis(exchangeTicks, frames),
                meanMillis(decodeTicks, frames), meanMillis(drawTicks, frames));
        fprintf(stderr, "Mean pixels submitted %.0f\n", (double)pixelCount / frames);
    }
    fprintf(stderr, "Ptolemy received %u host frames\n", frames);
}

__attribute__((used, section("__DATA,__interpose")))
static const struct { const void *replacement, *original; } bindings[] = {
    {begin, glBegin}, {paint, glColor3ubv}, {vertex, glVertex3fv}, {end, glEnd}
};
