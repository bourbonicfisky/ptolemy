// SPDX-License-Identifier: GPL-2.0-or-later
// The Snow Leopard graphics suite (gfx-tests.h). Run it in a logged-in
// 10.6 session: it prints one line per test and, under Ptolemy, hands
// each result to the host as numbers. On a real Mac it is a plain
// comparison of that Mac's renderer with Apple's software renderer.
#define GL_SILENCE_DEPRECATION
#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <OpenGL/CGLRenderers.h>
#import <OpenGL/gl.h>
#import <OpenGL/glext.h>
#include <dlfcn.h>
#include "gfx-tests.h"

enum { W = GFX_SIDE, H = GFX_SIDE, BYTES = W * H * 4 };

static const struct { const char *name; unsigned tolerance, outliers; } tests[GFX_COUNT] = {
#define X(id, name, tolerance, outliers) { name, tolerance, outliers },
    GFX_TESTS(X)
#undef X
};
static unsigned passed, failed, skipped;

// Numbers only cross to the host: no strings, no guest pointers.
static void tell(unsigned index, unsigned word)
{
    unsigned ax = GFX_LEAF, cx = index, dx = word;
    __asm__ volatile("cpuid" : "+a"(ax), "+c"(cx), "+d"(dx) : : "rbx", "memory");
}

static void result(unsigned index, unsigned status, unsigned worst, unsigned outliers, const char *note)
{
    static const char *const words[] = { "FAIL", "PASS", "SKIP" };
    if (status == GFX_PASS) passed++; else if (status == GFX_FAIL) failed++; else skipped++;
    printf("%s %s", words[status], tests[index].name);
    if (worst || outliers) printf(" (worst difference %u, %u pixels out)", worst, outliers);
    if (note) printf(": %s", note);
    putchar('\n');
    tell(index, status | (worst > 255 ? 255 : worst) << 8 | (outliers > 0x7fff ? 0x7fff : outliers) << 16);
}

static void compare(unsigned index, const unsigned char *got, const unsigned char *want)
{
    unsigned worst = 0, out = 0;
    for (unsigned i = 0; i < BYTES; i += 4) {
        unsigned most = 0;
        for (unsigned c = 0; c < 4; c++) {
            unsigned d = got[i+c] > want[i+c] ? got[i+c] - want[i+c] : want[i+c] - got[i+c];
            if (d > most) most = d;
        }
        if (most > worst) worst = most;
        out += most > tests[index].tolerance;
    }
    result(index, out <= tests[index].outliers ? GFX_PASS : GFX_FAIL, worst, out, NULL);
    if (out > tests[index].outliers)
        for (unsigned which = 0; which < 2; which++) {
            const unsigned char *p = which ? want : got;
            for (unsigned i = 0; i < GFX_PIXELS; i++, p += 4)
                tell(GFX_PIXEL_INDEX(index, which, i), p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24);
        }
}

// ---------------------------------------------------------------- OpenGL

typedef struct {
    CGLContextObj ctx;
    CGLPixelFormatObj fmt;
    GLuint fbo;
    int stencil;
} Renderer;
static Renderer fast, slow, *cur;

static int extension(const char *name)
{
    const char *all = (const char *)glGetString(GL_EXTENSIONS), *at = all;
    size_t n = strlen(name);
    while (at && (at = strstr(at, name))) {
        if ((at == all || at[-1] == ' ') && (at[n] == ' ' || !at[n])) return 1;
        at += n;
    }
    return 0;
}

static int renderer(Renderer *r, const CGLPixelFormatAttribute *attrs)
{
    GLint count = 0;
    if (CGLChoosePixelFormat(attrs, &r->fmt, &count) || !r->fmt || CGLCreateContext(r->fmt, NULL, &r->ctx) || !r->ctx ||
        CGLSetCurrentContext(r->ctx)) return 0;
    GLuint color, depth;
    glGenFramebuffersEXT(1, &r->fbo);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, r->fbo);
    glGenRenderbuffersEXT(1, &color);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, color);
    glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_RGBA8, W, H);
    glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, color);
    glGenRenderbuffersEXT(1, &depth);
    glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, depth);
    r->stencil = extension("GL_EXT_packed_depth_stencil");
    if (r->stencil) {
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH24_STENCIL8_EXT, W, H);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, depth);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, depth);
        r->stencil = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
    }
    if (!r->stencil) {
        // Separate depth and stencil storage, then depth alone.
        GLuint stencil;
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT24, W, H);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, depth);
        glGenRenderbuffersEXT(1, &stencil);
        glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, stencil);
        glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_STENCIL_INDEX8_EXT, W, H);
        glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, stencil);
        r->stencil = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
        if (!r->stencil)
            glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, 0);
        while (glGetError()) {}
    }
    return glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
}

static void target(Renderer *r)
{
    CGLSetCurrentContext(r->ctx);
    cur = r;
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, r->fbo);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, W, 0, H, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

// A scene returns 1 when drawn, 0 when this renderer lacks the feature
// and -1 when the renderer refused something it advertises.
typedef int (*Scene)(void);

static int render(Renderer *r, Scene scene, unsigned char *pixels)
{
    target(r);
    glClearColor(0, 0, 0, 0);
    glClearDepth(1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
    while (glGetError()) {}
    int drawn = scene();
    target(r);
    glPopClientAttrib();
    glPopAttrib();
    GLenum error = glGetError();
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    if (drawn > 0 && error) {
        printf("     OpenGL error 0x%x from the %s renderer\n", error, r == &fast ? "accelerated" : "software");
        return -1;
    }
    return drawn;
}

static void scene(unsigned index, Scene draw)
{
    static unsigned char a[BYTES], b[BYTES];
    if (!fast.ctx) { result(index, GFX_SKIP, 0, 0, "no accelerated context"); return; }
    int did = render(&fast, draw, a);
    if (did < 0) { result(index, GFX_FAIL, 0, 0, "the accelerated renderer reported an error"); return; }
    if (!did) { result(index, GFX_SKIP, 0, 0, "not offered by the accelerated renderer"); return; }
    if (!slow.ctx || render(&slow, draw, b) <= 0) { result(index, GFX_SKIP, 0, 0, "no software reference for this scene"); return; }
    compare(index, a, b);
}

static void quad(float x0, float y0, float x1, float y1)
{
    glBegin(GL_TRIANGLES);
    glTexCoord2f(0, 0); glVertex2f(x0, y0);
    glTexCoord2f(1, 0); glVertex2f(x1, y0);
    glTexCoord2f(1, 1); glVertex2f(x1, y1);
    glTexCoord2f(0, 0); glVertex2f(x0, y0);
    glTexCoord2f(1, 1); glVertex2f(x1, y1);
    glTexCoord2f(0, 1); glVertex2f(x0, y1);
    glEnd();
}

static void mapped(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1)
{
    glBegin(GL_TRIANGLES);
    glTexCoord2f(s0, t0); glVertex2f(x0, y0);
    glTexCoord2f(s1, t0); glVertex2f(x1, y0);
    glTexCoord2f(s1, t1); glVertex2f(x1, y1);
    glTexCoord2f(s0, t0); glVertex2f(x0, y0);
    glTexCoord2f(s1, t1); glVertex2f(x1, y1);
    glTexCoord2f(s0, t1); glVertex2f(x0, y1);
    glEnd();
}

// A fixed picture: red across, green up, blue in squares.
static void pattern(unsigned char *p, int w, int h, int cell)
{
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++, p += 4) {
        p[0] = (unsigned char)(x * 255 / (w > 1 ? w - 1 : 1));
        p[1] = (unsigned char)(y * 255 / (h > 1 ? h - 1 : 1));
        p[2] = ((x / cell + y / cell) & 1) ? 255 : 32;
        p[3] = 255;
    }
}

static GLuint texture(GLenum kind, int w, int h, const unsigned char *rgba, GLint filter)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(kind, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(kind, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(kind, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(kind, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(kind, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(kind, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static GLuint picture(int size, int cell, GLint filter)
{
    static unsigned char p[64 * 64 * 4];
    pattern(p, size, size, cell);
    GLuint t = texture(GL_TEXTURE_2D, size, size, p, filter);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    return t;
}

static int s_clear(void)
{
    glClearColor(0.25f, 0.5f, 0.75f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, W / 2, H);
    glClearColor(1, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    return 1;
}

static int s_scissor(void)
{
    glEnable(GL_SCISSOR_TEST);
    glScissor(8, 12, 40, 24);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glScissor(16, 16, 8, 8);
    glColor3f(0, 1, 0);
    quad(0, 0, W, H);
    glScissor(60, 60, 16, 16); // partly outside
    glColor3f(0, 0, 1);
    quad(0, 0, W, H);
    return 1;
}

static int s_flat(void)
{
    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) {
        glColor3ub((GLubyte)(x * 85), (GLubyte)(y * 85), (GLubyte)((x ^ y) * 85));
        quad(x * 16, y * 16, x * 16 + 16, y * 16 + 16);
    }
    glEnable(GL_CULL_FACE);
    glColor3f(1, 1, 1);
    quad(4, 4, 12, 12);          // counterclockwise: kept
    glBegin(GL_TRIANGLES);       // clockwise: culled
    glVertex2f(20, 4); glVertex2f(28, 12); glVertex2f(28, 4);
    glEnd();
    glCullFace(GL_FRONT);
    quad(36, 4, 44, 12);         // now culled
    return 1;
}

static int s_smooth(void)
{
    glShadeModel(GL_SMOOTH);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(0, 0);
    glColor3f(0, 1, 0); glVertex2f(W, 0);
    glColor3f(0, 0, 1); glVertex2f(W, H);
    glColor3f(1, 0, 0); glVertex2f(0, 0);
    glColor3f(0, 0, 1); glVertex2f(W, H);
    glColor3f(1, 1, 1); glVertex2f(0, H);
    glEnd();
    glShadeModel(GL_FLAT);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0); glVertex2f(24, 24);
    glColor3f(0, 1, 0); glVertex2f(40, 24);
    glColor3f(1, 1, 0); glVertex2f(40, 40);
    glEnd();
    return 1;
}

static int s_edges(void)
{
    glBegin(GL_TRIANGLES);
    glColor3f(1, 1, 1); glVertex2f(3.3f, 2.7f); glVertex2f(60.2f, 10.4f); glVertex2f(20.5f, 58.9f);
    glColor3f(1, 0, 0); glVertex2f(40.25f, 30.75f); glVertex2f(62.5f, 61.5f); glVertex2f(30.1f, 50.6f);
    glColor3f(0, 0, 1); glVertex2f(1.5f, 63.5f); glVertex2f(1.5f, 40.5f); glVertex2f(12.5f, 63.5f);
    glEnd();
    return 1;
}

static int s_lines(void)
{
    glColor3f(1, 1, 1);
    glBegin(GL_LINES);
    glVertex2f(4.5f, 10.5f); glVertex2f(60.5f, 10.5f);
    glVertex2f(20.5f, 4.5f); glVertex2f(20.5f, 60.5f);
    glColor3f(1, 0, 0);
    glVertex2f(4.5f, 20.5f); glVertex2f(60.5f, 50.5f);
    glEnd();
    glColor3f(0, 1, 0);
    glBegin(GL_LINE_STRIP);
    glVertex2f(30.5f, 30.5f); glVertex2f(50.5f, 30.5f); glVertex2f(50.5f, 44.5f); glVertex2f(30.5f, 44.5f);
    glEnd();
    glPointSize(4);
    glColor3f(0, 0, 1);
    glBegin(GL_POINTS);
    glVertex2f(40, 56); glVertex2f(8, 56); glVertex2f(56, 4);
    glEnd();
    return 1;
}

static int s_tex_nearest(void)
{
    GLuint t = picture(4, 1, GL_NEAREST);
    quad(0, 0, W, H);
    glDeleteTextures(1, &t);
    return 1;
}

static int s_tex_linear(void)
{
    GLuint t = picture(8, 2, GL_LINEAR);
    quad(0, 32, 32, 64);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    mapped(32, 32, 64, 64, 0, 0, 2, 2);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    mapped(0, 0, 64, 32, -1, 0, 2, 1);
    glDeleteTextures(1, &t);
    return 1;
}

static int s_tex_mipmap(void)
{
    static const unsigned char colors[5][4] = { {255,0,0,255}, {0,255,0,255}, {0,0,255,255}, {255,255,0,255}, {255,0,255,255} };
    static unsigned char level[16 * 16 * 4];
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    for (int l = 0, size = 16; l < 5; l++, size /= 2) {
        for (int i = 0; i < size * size; i++) memcpy(level + 4 * i, colors[l], 4);
        glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, level);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    quad(0, 0, 16, 16);      // level 0
    quad(20, 0, 28, 8);      // level 1
    quad(32, 0, 36, 4);      // level 2
    quad(40, 0, 42, 2);      // level 3
    quad(0, 24, 32, 56);     // magnified: level 0
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 2);
    quad(36, 24, 60, 48);    // level 2 as the base
    glDeleteTextures(1, &t);
    return 1;
}

static int s_tex_rect(void)
{
    if (!extension("GL_ARB_texture_rectangle") && !extension("GL_EXT_texture_rectangle")) return 0;
    static unsigned char p[32 * 16 * 4];
    pattern(p, 32, 16, 4);
    GLuint t = texture(GL_TEXTURE_RECTANGLE_ARB, 32, 16, p, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_RECTANGLE_ARB);
    mapped(8, 4, 40, 20, 0, 0, 32, 16);     // one texel per pixel
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    mapped(0, 28, 64, 60, 3.3f, 2.2f, 27.6f, 13.1f); // enlarged and filtered
    glDisable(GL_TEXTURE_RECTANGLE_ARB);
    glDeleteTextures(1, &t);
    return 1;
}

static int s_tex_sub(void)
{
    static unsigned char red[8 * 8 * 4];
    for (int i = 0; i < 64; i++) memcpy(red + 4 * i, (unsigned char[4]){200, 0, 0, 255}, 4);
    GLuint t = texture(GL_TEXTURE_2D, 8, 8, red, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    static unsigned bgra[16];
    for (int i = 0; i < 16; i++) bgra[i] = 0xff000000u | (unsigned)(i * 16) << 16 | (unsigned)(255 - i * 16) << 8 | 0x40u; // A R G B
    glTexSubImage2D(GL_TEXTURE_2D, 0, 2, 2, 4, 4, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, bgra);
    quad(0, 0, W, H);
    glDeleteTextures(1, &t);
    return 1;
}

static int s_blend(void)
{
    glColor3f(1, 0, 0); quad(0, 0, 32, 64);
    glColor3f(0, 0, 1); quad(32, 0, 64, 64);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0, 1, 0, 0.5f); quad(8, 40, 56, 60);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);          // premultiplied
    glColor4f(0.25f, 0.25f, 0.25f, 0.25f); quad(8, 22, 56, 38);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
    glColor4f(1, 1, 0, 0.75f); quad(8, 4, 56, 20);
    return 1;
}

static int s_blend_eq(void)
{
    if (!extension("GL_EXT_blend_minmax") || !extension("GL_EXT_blend_subtract")) return 0;
    glColor3f(0.5f, 0.5f, 0.5f); quad(0, 0, W, H);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glColor3f(0.25f, 0.75f, 0.375f);
    glBlendEquation(GL_FUNC_ADD); quad(0, 32, 32, 64);
    glBlendEquation(GL_FUNC_SUBTRACT); quad(32, 32, 64, 64);
    glBlendEquation(GL_FUNC_REVERSE_SUBTRACT); quad(0, 0, 32, 32);
    glBlendEquation(GL_MIN); quad(32, 0, 48, 32);
    glBlendEquation(GL_MAX); quad(48, 0, 64, 32);
    return 1;
}

static void deep(float x0, float y0, float x1, float y1, float z)
{
    glBegin(GL_TRIANGLES);
    glVertex3f(x0, y0, z); glVertex3f(x1, y0, z); glVertex3f(x1, y1, z);
    glVertex3f(x0, y0, z); glVertex3f(x1, y1, z); glVertex3f(x0, y1, z);
    glEnd();
}

static int s_depth(void)
{
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glColor3f(1, 0, 0); deep(8, 8, 40, 40, -0.2f);
    glColor3f(0, 1, 0); deep(24, 24, 56, 56, -0.6f);   // behind the red one
    glColor3f(0, 0, 1); deep(0, 30, 16, 64, 0.3f);     // in front of it
    glDepthFunc(GL_GREATER);
    glColor3f(1, 1, 0); deep(30, 0, 64, 30, -0.4f);    // only where something nearer was drawn
    glDepthFunc(GL_LEQUAL);
    glDepthMask(GL_FALSE);
    glColor3f(1, 0, 1); deep(44, 44, 60, 60, -0.6f);   // equal depth passes
    return 1;
}

static int s_stencil(void)
{
    if (!cur->stencil) return 0;
    glEnable(GL_STENCIL_TEST);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glStencilFunc(GL_ALWAYS, 1, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    quad(16, 16, 48, 48);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    quad(24, 24, 40, 40);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glStencilFunc(GL_EQUAL, 0, 0xff); glColor3f(1, 0, 0); quad(0, 0, W, H);
    glStencilFunc(GL_EQUAL, 1, 0xff); glColor3f(0, 1, 0); quad(0, 0, W, H);
    glStencilFunc(GL_EQUAL, 2, 0xff); glColor3f(0, 0, 1); quad(0, 0, W, H);
    return 1;
}

static int s_alpha_test(void)
{
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    static unsigned char p[8 * 8 * 4];
    pattern(p, 8, 8, 1);
    for (int i = 0; i < 64; i++) p[4 * i + 3] = ((i + i / 8) & 1) ? 255 : 64;
    GLuint t = texture(GL_TEXTURE_2D, 8, 8, p, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    quad(0, 0, W, H);
    glDeleteTextures(1, &t);
    return 1;
}

static int s_lighting(void)
{
    static const GLfloat where[] = {0.3f, 0.4f, 1, 0}, white[] = {1, 1, 1, 1}, dim[] = {0.1f, 0.1f, 0.15f, 1},
                         surface[] = {0.8f, 0.6f, 0.4f, 1};
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glShadeModel(GL_SMOOTH);
    glLightfv(GL_LIGHT0, GL_POSITION, where);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, white);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, dim);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, surface);
    glBegin(GL_TRIANGLES);
    glNormal3f(-1, -1, 1); glVertex2f(0, 0);
    glNormal3f(1, -1, 1); glVertex2f(W, 0);
    glNormal3f(1, 1, 1); glVertex2f(W, H);
    glNormal3f(-1, -1, 1); glVertex2f(0, 0);
    glNormal3f(1, 1, 1); glVertex2f(W, H);
    glNormal3f(-1, 1, 0.2f); glVertex2f(0, H);
    glEnd();
    return 1;
}

static int s_fog(void)
{
    static const GLfloat gray[] = {0.5f, 0.6f, 0.7f, 1};
    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0);
    glFogf(GL_FOG_END, 1);
    glFogfv(GL_FOG_COLOR, gray);
    glColor3f(1, 1, 1);
    deep(0, 0, 16, H, 0);
    deep(16, 0, 32, H, -0.25f);
    deep(32, 0, 48, H, -0.5f);
    deep(48, 0, 64, H, -0.9f);
    return 1;
}

static int s_combine(void)
{
    if (!extension("GL_ARB_multitexture") || !extension("GL_ARB_texture_env_combine")) return 0;
    static const GLfloat mix[] = {0, 0, 0, 0.25f};
    GLuint a = picture(8, 2, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glActiveTexture(GL_TEXTURE1);
    GLuint b = picture(4, 1, GL_NEAREST);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_PREVIOUS);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_TEXTURE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB, GL_CONSTANT);
    glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB, GL_SRC_ALPHA);
    glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
    glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_PREVIOUS);
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, mix);
    glColor3f(1, 0.5f, 0.75f);
    glBegin(GL_TRIANGLES);
    static const float v[6][2] = {{0,0},{1,0},{1,1},{0,0},{1,1},{0,1}};
    for (int i = 0; i < 6; i++) {
        glMultiTexCoord2f(GL_TEXTURE0, v[i][0], v[i][1]);
        glMultiTexCoord2f(GL_TEXTURE1, v[i][0], v[i][1]);
        glVertex2f(v[i][0] * W, v[i][1] * H);
    }
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glActiveTexture(GL_TEXTURE0);
    glDeleteTextures(1, &a);
    glDeleteTextures(1, &b);
    return 1;
}

static int s_vbo(void)
{
    if (!extension("GL_ARB_vertex_buffer_object")) return 0;
    GLfloat data[16][5];
    GLushort order[24];
    for (int q = 0; q < 4; q++) {
        float x = (q & 1) * 32, y = (q >> 1) * 32;
        static const float corner[4][2] = {{4,4},{28,4},{28,28},{4,28}};
        for (int c = 0; c < 4; c++) {
            GLfloat *v = data[q * 4 + c];
            v[0] = x + corner[c][0]; v[1] = y + corner[c][1];
            v[2] = (q & 1) ? 1 : 0.25f; v[3] = (q & 2) ? 1 : 0.25f; v[4] = c == 2 ? 1 : 0.5f;
        }
        static const GLushort tri[6] = {0, 1, 2, 0, 2, 3};
        for (int i = 0; i < 6; i++) order[q * 6 + i] = (GLushort)(q * 4 + tri[i]);
    }
    GLuint buffers[2];
    glGenBuffers(2, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof data, data, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof order, order, GL_STATIC_DRAW);
    glShadeModel(GL_FLAT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof data[0], (void *)0);
    glColorPointer(3, GL_FLOAT, sizeof data[0], (void *)(2 * sizeof(GLfloat)));
    glDrawElements(GL_TRIANGLES, 18, GL_UNSIGNED_SHORT, (void *)0);
    glDrawArrays(GL_TRIANGLE_FAN, 12, 4);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDeleteBuffers(2, buffers);
    return 1;
}

static int s_pixels(void)
{
    static unsigned char p[16 * 16 * 4];
    pattern(p, 16, 16, 4);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glRasterPos2i(4, 4);
    glDrawPixels(16, 16, GL_RGBA, GL_UNSIGNED_BYTE, p);
    GLuint t = texture(GL_TEXTURE_2D, 16, 16, NULL, GL_NEAREST);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, 16, 16);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glEnable(GL_TEXTURE_2D);
    quad(32, 32, 64, 64);
    glDeleteTextures(1, &t);
    return 1;
}

static int s_rtt(void)
{
    GLuint t = texture(GL_TEXTURE_2D, 32, 32, NULL, GL_NEAREST), inner;
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffersEXT(1, &inner);
    glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, inner);
    glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, t, 0);
    int complete = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT;
    if (complete) {
        glViewport(0, 0, 32, 32);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0, 32, 0, 32, -1, 1);
        glClearColor(1, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glColor3f(0, 0, 1);
        quad(0, 0, 16, 16);
        glColor3f(1, 0, 0);
        quad(20, 20, 28, 28);
    }
    glDeleteFramebuffersEXT(1, &inner);
    target(cur);
    if (complete) {
        glBindTexture(GL_TEXTURE_2D, t);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        glEnable(GL_TEXTURE_2D);
        quad(8, 8, 56, 56);
    }
    glDeleteTextures(1, &t);
    return complete ? 1 : -1;
}

static int assembly(GLenum kind, const char *text)
{
    GLint at = 0;
    glProgramStringARB(kind, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
    glGetIntegerv(GL_PROGRAM_ERROR_POSITION_ARB, &at);
    return at == -1;
}

static int s_arbfp(void)
{
    if (!extension("GL_ARB_fragment_program")) return 0;
    GLuint program, t = picture(8, 2, GL_NEAREST);
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, program);
    int ok = assembly(GL_FRAGMENT_PROGRAM_ARB,
        "!!ARBfp1.0\nTEMP c;\nTEX c, fragment.texcoord[0], texture[0], 2D;\nMUL c, c, program.local[0];\n"
        "ADD result.color, c, program.env[0];\nEND\n");
    if (ok) {
        glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 0, 1, 0.5f, 0.25f, 1);
        glProgramEnvParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 0, 0, 0.1f, 0.2f, 0);
        glEnable(GL_FRAGMENT_PROGRAM_ARB);
        quad(0, 0, W, H / 2);
        glDisable(GL_FRAGMENT_PROGRAM_ARB);
    }
    // A rectangle texture read by a program with a linear filter, as Core
    // Image reads its intermediate pictures.
    if (ok && (extension("GL_ARB_texture_rectangle") || extension("GL_EXT_texture_rectangle"))) {
        static unsigned char p[16 * 8 * 4];
        pattern(p, 16, 8, 2);
        GLuint r = texture(GL_TEXTURE_RECTANGLE_ARB, 16, 8, p, GL_LINEAR);
        ok = assembly(GL_FRAGMENT_PROGRAM_ARB,
            "!!ARBfp1.0\nTEMP c;\nTEX c, fragment.texcoord[0], texture[0], RECT;\n"
            "MAD result.color, c, program.local[0], program.local[1];\nEND\n");
        if (ok) {
            glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 0, 0.75f, 1, 0.5f, 1);
            glProgramLocalParameter4fARB(GL_FRAGMENT_PROGRAM_ARB, 1, 0.125f, 0, 0.25f, 0);
            glEnable(GL_FRAGMENT_PROGRAM_ARB);
            mapped(0, H / 2, W, H, 1.7f, 1.2f, 13.4f, 6.9f);
            glDisable(GL_FRAGMENT_PROGRAM_ARB);
        }
        glDeleteTextures(1, &r);
    }
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, 0);
    glDeleteProgramsARB(1, &program);
    glDeleteTextures(1, &t);
    return ok ? 1 : -1;
}

static int s_arbvp(void)
{
    if (!extension("GL_ARB_vertex_program")) return 0;
    GLuint program;
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, program);
    int ok = assembly(GL_VERTEX_PROGRAM_ARB,
        "!!ARBvp1.0\nPARAM mvp[4] = { state.matrix.mvp };\nTEMP p;\nADD p, vertex.position, program.local[1];\n"
        "DP4 result.position.x, mvp[0], p;\nDP4 result.position.y, mvp[1], p;\nDP4 result.position.z, mvp[2], p;\n"
        "DP4 result.position.w, mvp[3], p;\nMUL result.color, vertex.color, program.local[0];\nEND\n");
    if (ok) {
        glProgramLocalParameter4fARB(GL_VERTEX_PROGRAM_ARB, 0, 1, 0.5f, 0.75f, 1);
        glProgramLocalParameter4fARB(GL_VERTEX_PROGRAM_ARB, 1, 8, 4, 0, 0);
        glEnable(GL_VERTEX_PROGRAM_ARB);
        glShadeModel(GL_SMOOTH);
        glBegin(GL_TRIANGLES);
        glColor3f(1, 1, 1); glVertex2f(0, 0);
        glColor3f(1, 0, 0); glVertex2f(48, 0);
        glColor3f(0, 1, 1); glVertex2f(48, 48);
        glColor3f(1, 1, 1); glVertex2f(0, 0);
        glColor3f(0, 1, 1); glVertex2f(48, 48);
        glColor3f(0, 0, 1); glVertex2f(0, 48);
        glEnd();
        glDisable(GL_VERTEX_PROGRAM_ARB);
    }
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    glDeleteProgramsARB(1, &program);
    return ok ? 1 : -1;
}

static GLuint shaders(const char *vertex, const char *fragment)
{
    GLuint program = glCreateProgram();
    const char *text[2] = { vertex, fragment };
    GLint ok = 1;
    for (int i = 0; i < 2 && ok; i++) {
        GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, &text[i], NULL);
        glCompileShader(s);
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        glAttachShader(program, s);
        glDeleteShader(s);
    }
    if (ok) {
        glLinkProgram(program);
        glGetProgramiv(program, GL_LINK_STATUS, &ok);
    }
    if (!ok) { glDeleteProgram(program); return 0; }
    return program;
}

static int glsl(void)
{
    const char *version = (const char *)glGetString(GL_VERSION);
    return version && version[0] >= '2' && version[1] == '.';
}

static int s_glsl(void)
{
    if (!glsl()) return 0;
    GLuint program = shaders(
        "void main() { gl_Position = ftransform(); gl_FrontColor = gl_Color; }",
        "void main() { vec2 p = floor(gl_FragCoord.xy / 8.0); float c = mod(p.x + p.y, 2.0);"
        " gl_FragColor = vec4(c, gl_FragCoord.x / 64.0, gl_Color.b, 1.0); }");
    if (!program) return -1;
    glUseProgram(program);
    glShadeModel(GL_SMOOTH);
    glBegin(GL_TRIANGLES);
    glColor3f(0, 0, 0); glVertex2f(0, 0);
    glColor3f(0, 0, 0); glVertex2f(W, 0);
    glColor3f(0, 0, 1); glVertex2f(W, H);
    glColor3f(0, 0, 0); glVertex2f(0, 0);
    glColor3f(0, 0, 1); glVertex2f(W, H);
    glColor3f(0, 0, 1); glVertex2f(0, H);
    glEnd();
    glUseProgram(0);
    glDeleteProgram(program);
    return 1;
}

static int s_glsl_tex(void)
{
    if (!glsl()) return 0;
    GLuint program = shaders(
        "void main() { gl_Position = ftransform(); gl_TexCoord[0] = gl_MultiTexCoord0; }",
        "uniform sampler2D picture; uniform vec4 tint; uniform float lift;"
        " void main() { gl_FragColor = texture2D(picture, gl_TexCoord[0].st) * tint + vec4(0.0, 0.0, lift, 0.0); }");
    if (!program) return -1;
    GLuint t = picture(8, 2, GL_NEAREST);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "picture"), 0);
    glUniform4f(glGetUniformLocation(program, "tint"), 1, 0.5f, 0.5f, 1);
    glUniform1f(glGetUniformLocation(program, "lift"), 0.125f);
    quad(0, 0, W, H);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(1, &t);
    return 1;
}

// Unfiltered: the Radeon X1000 family has no filter for float textures and
// its driver programs none, where the software renderer would filter.
static int s_float_tex(void)
{
    if (!extension("GL_ARB_texture_float") || !extension("GL_ARB_fragment_program")) return 0;
    GLfloat p[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        p[4 * i] = (i % 4) * 1.25f; p[4 * i + 1] = (i / 4) * 1.25f; p[4 * i + 2] = 3.5f - i * 0.125f; p[4 * i + 3] = 4;
    }
    GLuint t, program;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F_ARB, 4, 4, 0, GL_RGBA, GL_FLOAT, p);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenProgramsARB(1, &program);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, program);
    int ok = assembly(GL_FRAGMENT_PROGRAM_ARB,
        "!!ARBfp1.0\nTEMP c;\nTEX c, fragment.texcoord[0], texture[0], 2D;\nMUL result.color, c, 0.25;\nEND\n");
    if (ok) {
        glEnable(GL_FRAGMENT_PROGRAM_ARB);
        quad(0, 0, W, H);
        glDisable(GL_FRAGMENT_PROGRAM_ARB);
    }
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, 0);
    glDeleteProgramsARB(1, &program);
    glDeleteTextures(1, &t);
    return ok ? 1 : -1;
}

// ------------------------------------------------------------ Core Image
// Core Image lived inside QuartzCore on 10.6: find its classes and
// constants there, by name.

@interface NSObject (CoreImageByName)
+ (id)filterWithName:(NSString *)name;
- (void)setDefaults;
- (void)drawImage:(id)image atPoint:(CGPoint)point fromRect:(CGRect)rect;
+ (id)contextWithCGLContext:(CGLContextObj)context pixelFormat:(CGLPixelFormatObj)format colorSpace:(CGColorSpaceRef)space options:(NSDictionary *)options;
+ (id)contextWithCGContext:(CGContextRef)context options:(NSDictionary *)options;
@end

static Class CIImageC, CIFilterC, CIColorC, CIVectorC, CIContextC;
static id gpu, soft;
static CGContextRef softTarget;
static unsigned char *softPixels;

static id color(CGFloat r, CGFloat g, CGFloat b, CGFloat a)
{
    return [CIColorC colorWithRed:r green:g blue:b alpha:a];
}

static id filter(NSString *name, id input)
{
    id f = [CIFilterC filterWithName:name];
    [f setDefaults];
    if (input) [f setValue:input forKey:@"inputImage"];
    return f;
}

static id output(id f) { return [f valueForKey:@"outputImage"]; }

static void image(unsigned index, id picture)
{
    static unsigned char a[BYTES], b[BYTES];
    if (!gpu || !soft) { result(index, GFX_SKIP, 0, 0, "no Core Image context"); return; }
    if (!picture) { result(index, GFX_FAIL, 0, 0, "the filter gave no image"); return; }
    target(&fast);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    [gpu drawImage:picture atPoint:CGPointZero fromRect:CGRectMake(0, 0, W, H)];
    glFlush();
    target(&fast);
    GLenum error = glGetError();
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, a);
    CGContextSetRGBFillColor(softTarget, 0, 0, 0, 1);
    CGContextFillRect(softTarget, CGRectMake(0, 0, W, H));
    [soft drawImage:picture atPoint:CGPointZero fromRect:CGRectMake(0, 0, W, H)];
    CGContextFlush(softTarget);
    for (int y = 0; y < H; y++) memcpy(b + y * W * 4, softPixels + (H - 1 - y) * W * 4, W * 4); // bottom row first
    if (error) { result(index, GFX_FAIL, 0, 0, "OpenGL error while Core Image drew"); return; }
    compare(index, a, b);
}

static void coreImage(void)
{
    void *qc = dlopen("/System/Library/Frameworks/QuartzCore.framework/QuartzCore", RTLD_NOW);
    NSString **working = qc ? dlsym(qc, "kCIContextWorkingColorSpace") : NULL;
    NSString **outputSpace = qc ? dlsym(qc, "kCIContextOutputColorSpace") : NULL;
    NSString **software = qc ? dlsym(qc, "kCIContextUseSoftwareRenderer") : NULL;
    CIImageC = NSClassFromString(@"CIImage"); CIFilterC = NSClassFromString(@"CIFilter");
    CIColorC = NSClassFromString(@"CIColor"); CIVectorC = NSClassFromString(@"CIVector");
    CIContextC = NSClassFromString(@"CIContext");
    // One linear RGB space from input to output, for both renderers: a
    // display profile would change the values being compared.
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceGenericRGBLinear);
    if (working && *working && outputSpace && *outputSpace && software && *software && CIContextC && rgb && fast.ctx) {
        gpu = [CIContextC contextWithCGLContext:fast.ctx pixelFormat:fast.fmt colorSpace:rgb
                  options:[NSDictionary dictionaryWithObjectsAndKeys:(id)rgb, *working, (id)rgb, *outputSpace, nil]];
        softPixels = calloc(BYTES, 1);
        softTarget = CGBitmapContextCreate(softPixels, W, H, 8, W * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
        if (softTarget)
            soft = [CIContextC contextWithCGContext:softTarget
                       options:[NSDictionary dictionaryWithObjectsAndKeys:(id)rgb, *working, (id)rgb, *outputSpace,
                                [NSNumber numberWithBool:YES], *software, nil]];
    }
    result(GFX_CI_CONTEXT, gpu && soft ? GFX_PASS : GFX_FAIL, 0, 0, NULL);
    if (!gpu || !soft) {
        for (unsigned i = GFX_CI_INVERT; i <= GFX_CI_DISSOLVE; i++) result(i, GFX_SKIP, 0, 0, "no Core Image context");
        return;
    }
    id checks = filter(@"CICheckerboardGenerator", nil);
    [checks setValue:[CIVectorC vectorWithX:0 Y:0] forKey:@"inputCenter"];
    [checks setValue:color(0.9, 0.2, 0.1, 1) forKey:@"inputColor0"];
    [checks setValue:color(0.1, 0.3, 0.8, 1) forKey:@"inputColor1"];
    [checks setValue:[NSNumber numberWithFloat:8] forKey:@"inputWidth"];
    [checks setValue:[NSNumber numberWithFloat:1] forKey:@"inputSharpness"];
    id squares = output(checks);
    id ramp = filter(@"CILinearGradient", nil);
    [ramp setValue:[CIVectorC vectorWithX:0 Y:0] forKey:@"inputPoint0"];
    [ramp setValue:[CIVectorC vectorWithX:W Y:H] forKey:@"inputPoint1"];
    [ramp setValue:color(0.05, 0.1, 0.6, 1) forKey:@"inputColor0"];
    [ramp setValue:color(1, 0.9, 0.2, 1) forKey:@"inputColor1"];
    id gradient = output(ramp);

    image(GFX_CI_INVERT, output(filter(@"CIColorInvert", squares)));
    id f = filter(@"CIColorMatrix", gradient);
    [f setValue:[CIVectorC vectorWithX:0.5 Y:0.25 Z:0 W:0] forKey:@"inputRVector"];
    [f setValue:[CIVectorC vectorWithX:0 Y:0.75 Z:0.25 W:0] forKey:@"inputGVector"];
    [f setValue:[CIVectorC vectorWithX:0.25 Y:0 Z:0.5 W:0] forKey:@"inputBVector"];
    [f setValue:[CIVectorC vectorWithX:0.1 Y:0 Z:0.05 W:0] forKey:@"inputBiasVector"];
    image(GFX_CI_MATRIX, output(f));
    f = filter(@"CISepiaTone", gradient);
    [f setValue:[NSNumber numberWithFloat:0.8f] forKey:@"inputIntensity"];
    image(GFX_CI_SEPIA, output(f));
    f = filter(@"CIGaussianBlur", squares);
    [f setValue:[NSNumber numberWithFloat:3] forKey:@"inputRadius"];
    image(GFX_CI_BLUR, output(f));
    // A soft picture: how a renderer treats a hard edge it has to resample
    // is its own choice (Apple's software renderer smooths it, a card does
    // not). The tolerance covers a card that cannot filter the float
    // picture in between, as the Radeon X1000 family cannot.
    id smooth = filter(@"CIGaussianBlur", squares);
    [smooth setValue:[NSNumber numberWithFloat:2] forKey:@"inputRadius"];
    f = filter(@"CIAffineTransform", output(smooth));
    NSAffineTransform *turn = [NSAffineTransform transform];
    [turn rotateByDegrees:30];
    [turn scaleBy:1.5];
    [f setValue:turn forKey:@"inputTransform"];
    image(GFX_CI_TRANSFORM, output(f));
    f = filter(@"CISourceOverCompositing", [CIImageC imageWithColor:color(0.2, 0.8, 0.3, 0.5)]);
    [f setValue:gradient forKey:@"inputBackgroundImage"];
    image(GFX_CI_COMPOSITE, output(f));
    f = filter(@"CIExposureAdjust", gradient);
    [f setValue:[NSNumber numberWithFloat:1] forKey:@"inputEV"];
    image(GFX_CI_EXPOSURE, output(f));
    f = filter(@"CIHueAdjust", squares);
    [f setValue:[NSNumber numberWithFloat:1] forKey:@"inputAngle"];
    image(GFX_CI_HUE, output(f));
    f = filter(@"CIBloom", squares);
    [f setValue:[NSNumber numberWithFloat:4] forKey:@"inputRadius"];
    [f setValue:[NSNumber numberWithFloat:0.8f] forKey:@"inputIntensity"];
    image(GFX_CI_BLOOM, output(f));
    f = filter(@"CIDissolveTransition", squares);
    [f setValue:gradient forKey:@"inputTargetImage"];
    [f setValue:[NSNumber numberWithFloat:0.4f] forKey:@"inputTime"];
    image(GFX_CI_DISSOLVE, output(f));
}

// ---------------------------------------------------------------- Quartz
// What the window server puts on screen, read back from the display.

static const unsigned char corner[4][3] = { {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {128, 128, 128} };

@interface Quadrants : NSView
@end
@implementation Quadrants
- (void)drawRect:(NSRect)dirty
{
    (void)dirty;
    for (int i = 0; i < 4; i++) {
        [[NSColor colorWithDeviceRed:corner[i][0] / 255.0 green:corner[i][1] / 255.0 blue:corner[i][2] / 255.0 alpha:1] set];
        NSRectFill(NSMakeRect((i & 1) * W / 2, (i >> 1) * H / 2, W / 2, H / 2));
    }
}
@end

static void expected(unsigned char *want, double keep, double add)
{
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        const unsigned char *c = corner[(x >= W / 2) + 2 * (y >= H / 2)];
        for (int k = 0; k < 3; k++) want[4 * (y * W + x) + k] = (unsigned char)(c[k] * keep + add + 0.5);
        want[4 * (y * W + x) + 3] = 255;
    }
}

static void settle(double seconds)
{
    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

// The screen under the test windows, bottom row first, as RGBA.
static int screen(unsigned display, CGRect where, unsigned char *out)
{
    void *cg = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_NOW);
    CGImageRef (*grab)(unsigned, CGRect) = cg ? dlsym(cg, "CGDisplayCreateImageForRect") : NULL;
    CGImageRef shot = grab ? grab(display, where) : NULL;
    if (!shot) return 0;
    CFDataRef data = CGDataProviderCopyData(CGImageGetDataProvider(shot));
    int ok = data && CGImageGetWidth(shot) == W && CGImageGetHeight(shot) == H && CGImageGetBitsPerPixel(shot) == 32;
    if (ok) {
        const unsigned char *p = CFDataGetBytePtr(data);
        size_t row = CGImageGetBytesPerRow(shot);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const unsigned char *s = p + (size_t)(H - 1 - y) * row + 4 * x; // stored B G R A, top row first
            unsigned char *d = out + 4 * (y * W + x);
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 255;
        }
    }
    if (data) CFRelease(data);
    CGImageRelease(shot);
    return ok;
}

static NSWindow *window(NSRect frame, int level)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:frame styleMask:0 backing:NSBackingStoreBuffered defer:NO];
    [w setLevel:level];
    [w setHasShadow:NO];
    [w setIgnoresMouseEvents:YES];
    return w;
}

static void quartz(unsigned display)
{
    static unsigned char got[BYTES], want[BYTES];
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSRect frame = NSMakeRect(160, 160, W, H);
    CGFloat tall = [[NSScreen mainScreen] frame].size.height;
    CGRect where = CGRectMake(frame.origin.x, tall - frame.origin.y - H, W, H);
    NSWindow *base = window(frame, NSScreenSaverWindowLevel);
    [base setContentView:[[[Quadrants alloc] initWithFrame:NSMakeRect(0, 0, W, H)] autorelease]];
    [base orderFrontRegardless];
    [base display];
    settle(1.5);
    expected(want, 1, 0);
    if (screen(display, where, got)) compare(GFX_QE_WINDOW, got, want);
    else result(GFX_QE_WINDOW, GFX_FAIL, 0, 0, "the screen could not be read back");

    NSWindow *veil = window(frame, NSScreenSaverWindowLevel + 1);
    [veil setOpaque:NO];
    [veil setBackgroundColor:[NSColor colorWithDeviceWhite:1 alpha:0.5]];
    [veil orderFrontRegardless];
    [veil display];
    settle(1.5);
    expected(want, 0.5, 127.5);
    if (screen(display, where, got)) compare(GFX_QE_TRANSLUCENT, got, want);
    else result(GFX_QE_TRANSLUCENT, GFX_FAIL, 0, 0, "the screen could not be read back");
    [veil orderOut:nil];
    [base orderOut:nil];

    // An OpenGL surface in a window: drawn by the card, placed by the window server.
    NSOpenGLPixelFormatAttribute attrs[] = { NSOpenGLPFAAccelerated, NSOpenGLPFANoRecovery, NSOpenGLPFADoubleBuffer,
                                             NSOpenGLPFAColorSize, 24, 0 };
    NSOpenGLPixelFormat *format = [[[NSOpenGLPixelFormat alloc] initWithAttributes:attrs] autorelease];
    NSOpenGLContext *gl = format ? [[[NSOpenGLContext alloc] initWithFormat:format shareContext:nil] autorelease] : nil;
    if (!gl) { result(GFX_QE_GL_SURFACE, GFX_SKIP, 0, 0, "no accelerated window context"); return; }
    NSWindow *surface = window(frame, NSScreenSaverWindowLevel);
    [surface orderFrontRegardless];
    [gl setView:[surface contentView]];
    [gl makeCurrentContext];
    for (int pass = 0; pass < 2; pass++) { // both buffers
        glViewport(0, 0, W, H);
        glEnable(GL_SCISSOR_TEST);
        for (int i = 0; i < 4; i++) {
            glScissor((i & 1) * W / 2, (i >> 1) * H / 2, W / 2, H / 2);
            glClearColor(corner[i][0] / 255.0f, corner[i][1] / 255.0f, corner[i][2] / 255.0f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glDisable(GL_SCISSOR_TEST);
        [gl flushBuffer];
        settle(0.75);
    }
    expected(want, 1, 0);
    if (screen(display, where, got)) compare(GFX_QE_GL_SURFACE, got, want);
    else result(GFX_QE_GL_SURFACE, GFX_FAIL, 0, 0, "the screen could not be read back");
    [NSOpenGLContext clearCurrentContext];
    [gl clearDrawable];
    [surface orderOut:nil];
}

int main(void)
{
    setbuf(stdout, NULL);
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    void *cg = dlopen("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices", RTLD_NOW);
    unsigned (*mainDisplay)(void) = cg ? dlsym(cg, "CGMainDisplayID") : NULL;
    unsigned (*usesGL)(unsigned) = cg ? dlsym(cg, "CGDisplayUsesOpenGLAcceleration") : NULL;
    unsigned (*mask)(unsigned) = cg ? dlsym(cg, "CGDisplayIDToOpenGLDisplayMask") : NULL;
    unsigned display = mainDisplay ? mainDisplay() : 0;
    result(GFX_QE_ENABLED, display && usesGL && usesGL(display) ? GFX_PASS : GFX_FAIL, 0, 0, NULL);

    CGLPixelFormatAttribute accelerated[] = { kCGLPFAAccelerated, kCGLPFANoRecovery, kCGLPFADisplayMask,
        (CGLPixelFormatAttribute)(mask && display ? mask(display) : 0), 0 };
    CGLPixelFormatAttribute software[] = { kCGLPFARendererID, (CGLPixelFormatAttribute)kCGLRendererGenericFloatID, 0 };
    GLint really = 0, virtualScreen = 0;
    int ok = mask && display && mask(display) && renderer(&fast, accelerated) &&
        !CGLGetVirtualScreen(fast.ctx, &virtualScreen) &&
        !CGLDescribePixelFormat(fast.fmt, virtualScreen, kCGLPFAAccelerated, &really) && really;
    if (!ok) fast.ctx = NULL;
    result(GFX_GL_ACCELERATED, ok ? GFX_PASS : GFX_FAIL, 0, 0, NULL);
    if (ok) printf("     %s, OpenGL %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    ok = renderer(&slow, software);
    if (!ok) slow.ctx = NULL;
    result(GFX_GL_REFERENCE, ok ? GFX_PASS : GFX_FAIL, 0, 0, NULL);
    if (ok) printf("     %s\n", glGetString(GL_RENDERER));

    scene(GFX_GL_CLEAR, s_clear);
    scene(GFX_GL_SCISSOR, s_scissor);
    scene(GFX_GL_FLAT, s_flat);
    scene(GFX_GL_SMOOTH, s_smooth);
    scene(GFX_GL_EDGES, s_edges);
    scene(GFX_GL_LINES, s_lines);
    scene(GFX_GL_TEX_NEAREST, s_tex_nearest);
    scene(GFX_GL_TEX_LINEAR, s_tex_linear);
    scene(GFX_GL_TEX_MIPMAP, s_tex_mipmap);
    scene(GFX_GL_TEX_RECT, s_tex_rect);
    scene(GFX_GL_TEX_SUB, s_tex_sub);
    scene(GFX_GL_BLEND, s_blend);
    scene(GFX_GL_BLEND_EQ, s_blend_eq);
    scene(GFX_GL_DEPTH, s_depth);
    scene(GFX_GL_STENCIL, s_stencil);
    scene(GFX_GL_ALPHA_TEST, s_alpha_test);
    scene(GFX_GL_LIGHTING, s_lighting);
    scene(GFX_GL_FOG, s_fog);
    scene(GFX_GL_COMBINE, s_combine);
    scene(GFX_GL_VBO, s_vbo);
    scene(GFX_GL_PIXELS, s_pixels);
    scene(GFX_GL_RTT, s_rtt);
    scene(GFX_GL_ARBFP, s_arbfp);
    scene(GFX_GL_ARBVP, s_arbvp);
    scene(GFX_GL_GLSL, s_glsl);
    scene(GFX_GL_GLSL_TEX, s_glsl_tex);
    scene(GFX_GL_FLOAT_TEX, s_float_tex);
    coreImage();
    CGLSetCurrentContext(NULL);
    if (display) quartz(display);
    else for (unsigned i = GFX_QE_WINDOW; i <= GFX_QE_GL_SURFACE; i++) result(i, GFX_SKIP, 0, 0, "no display");

    printf("%s graphics suite: %u passed, %u failed, %u skipped\n", failed ? "FAIL" : "PASS", passed, failed, skipped);
    tell(GFX_DONE_INDEX, passed | failed << 8 | skipped << 16);
    [pool drain];
    return failed != 0;
}
