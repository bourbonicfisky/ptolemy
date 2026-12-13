// Single-context immediate mode subset shared by the two cube clients.
#include "gl-bounds.h"
#include <arpa/inet.h>
#include <unistd.h>
#include <math.h>
#include <sys/time.h>

static int host;
static Batch batch;
static int count;
static float model[16], projection[16], color[3];
static Vertex quad[4];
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

static void beginQuads(GLenum mode) {
    if (mode != GL_QUADS) abort();
    count = 0;
    glGetFloatv(GL_MODELVIEW_MATRIX, model);
    glGetFloatv(GL_PROJECTION_MATRIX, projection);
}

static void setColor(const GLubyte *rgb) {
    for (int i = 0; i < 3; i++) color[i] = rgb[i] / 255.f;
}

static int tryVertex(const GLfloat *point) {
    float eye[4], clip[4];
    if (count >= 24) return 0;
    for (int i = 0; i < 4; i++)
        eye[i] = model[i]*point[0] + model[i+4]*point[1] + model[i+8]*point[2] + model[i+12];
    for (int i = 0; i < 4; i++)
        clip[i] = projection[i]*eye[0] + projection[i+4]*eye[1] +
                  projection[i+8]*eye[2] + projection[i+12]*eye[3];
    if (clip[3] != 1.f || !(fabsf(clip[0]) <= 1 && fabsf(clip[1]) <= 1 &&
                             fabsf(clip[2]) <= 1)) return 0;
    quad[count%4] = (Vertex){clip[0], clip[1], clip[2], color[0], color[1], color[2]};
    if (++count % 4 == 0) {
        const int indices[] = {0, 1, 2, 0, 2, 3};
        for (int i = 0; i < 6; ++i)
            batch.v[(count/4-1)*6+i] = quad[indices[i]];
    }
    return 1;
}

static void drawHostPixels(PixelRect rect) {
    glPushAttrib(GL_DEPTH_BUFFER_BIT | GL_CURRENT_BIT);
    glDisable(GL_DEPTH_TEST);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, WIDTH);
    glWindowPos2i(rect.x, rect.y);
    glDrawPixels(rect.width, rect.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels[rect.y][rect.x]);
    glPopClientAttrib();
    glPopAttrib();
}

#ifndef PT_GL_LIBRARY
static void emitVertex(const GLfloat *point) {
    if (!tryVertex(point)) abort();
}

static void presentHost(void) {
    if (count != 24 || !transfer(host, &batch, sizeof(batch), 1) ||
        !transfer(host, pixels, sizeof(pixels), 0)) {
        fputs("Host frame transfer failed\n", stderr);
        exit(1);
    }
    drawHostPixels(boundsForBatch(&batch));
}

#define glBegin beginQuads
#define glColor3ubv setColor
#define glVertex3fv emitVertex
#define glEnd presentHost
#endif
