// Single-context immediate mode subset shared by the demo clients.
#include "gl-bounds.h"
#include "gl-primitives.h"
#include <arpa/inet.h>
#include <unistd.h>
#include <math.h>
#include <sys/time.h>

static int host;
static Batch batch;
static int count;
static float model[16], projection[16], color[3];
static Vertex input[VERTICES];
static GLenum primitive;
static unsigned char pixels[HEIGHT][WIDTH][4];

static int openHost(int port) {
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    inet_pton(AF_INET, "10.0.2.2", &address.sin_addr);

    host = socket(AF_INET, SOCK_STREAM, 0);
    if (host < 0) return 0;
    int enabled = 1;
    setsockopt(host, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
    struct timeval timeout = {8, 0};
    setsockopt(host, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(host, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (!connect(host, (void *)&address, sizeof(address))) return 1;
    close(host);
    host = -1;
    return 0;
}

static void beginPrimitive(GLenum mode) {
    primitive = mode;
    count = 0;
    GLfloat current[4];
    glGetFloatv(GL_CURRENT_COLOR, current);
    for (int i = 0; i < 3; ++i) color[i] = current[i];
    glGetFloatv(GL_MODELVIEW_MATRIX, model);
    glGetFloatv(GL_PROJECTION_MATRIX, projection);
}

static void setColor(const GLubyte *rgb) {
    for (int i = 0; i < 3; i++) color[i] = rgb[i] / 255.f;
}

static int tryVertex(const GLfloat *point) {
    float eye[4], clip[4];
    if (count >= vertexLimit(primitive)) return 0;
    for (int i = 0; i < 3; ++i)
        if (!(color[i] >= 0 && color[i] <= 1)) return 0;
    for (int i = 0; i < 4; i++)
        eye[i] = model[i]*point[0] + model[i+4]*point[1] + model[i+8]*point[2] + model[i+12];
    for (int i = 0; i < 4; i++)
        clip[i] = projection[i]*eye[0] + projection[i+4]*eye[1] +
                  projection[i+8]*eye[2] + projection[i+12]*eye[3];
    if (clip[3] != 1.f || !(fabsf(clip[0]) <= 1 && fabsf(clip[1]) <= 1 &&
                             fabsf(clip[2]) <= 1)) return 0;
    input[count++] = (Vertex){clip[0], clip[1], clip[2], color[0], color[1], color[2]};
    return 1;
}

static unsigned drawHostPixels(PixelRect rect, int bands) {
    PixelRect regions[MAX_BANDS];
    regions[0] = rect;
    int n = bands ? trimBands(rect, pixels, regions) : 1;
    unsigned submitted = 0;
    glPushAttrib(GL_DEPTH_BUFFER_BIT | GL_CURRENT_BIT);
    glDisable(GL_DEPTH_TEST);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, WIDTH);
    for (int i = 0; i < n; ++i) {
        PixelRect r = regions[i];
        glWindowPos2i(r.x, r.y);
        glDrawPixels(r.width, r.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels[r.y][r.x]);
        submitted += r.width * r.height;
    }
    glPopClientAttrib();
    glPopAttrib();
    return submitted;
}

#ifndef PT_GL_LIBRARY
static void emitVertex(const GLfloat *point) {
    if (!tryVertex(point)) abort();
}

static void presentHost(void) {
    if (!assemble(&batch, primitive, input, count) || !transfer(host, &batch, sizeof(batch), 1) ||
        !transfer(host, pixels, sizeof(pixels), 0)) {
        fputs("Host frame transfer failed\n", stderr);
        exit(1);
    }
    drawHostPixels(boundsForBatch(&batch), 0);
}

#define glBegin beginPrimitive
#define glColor3ubv setColor
#define glVertex3fv emitVertex
#define glEnd presentHost
#endif
