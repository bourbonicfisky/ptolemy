// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// The Snow Leopard graphics suite: one list for the guest program that
// runs the tests (guest-gfx.m) and for the host that names their results.
// X(identifier, name, tolerance, outliers): a pixel is an outlier when any
// channel differs from the reference by more than the tolerance (0–255);
// the test passes with at most that many of its 4096 pixels outlying.
//
// OpenGL scenes are drawn twice in the guest, by the accelerated renderer
// and by Apple's software renderer, and compared. Core Image filters are
// drawn through an accelerated context and by Core Image's software
// renderer. Quartz tests read the composited screen back.
#define GFX_TESTS(X) \
    X(QE_ENABLED,      "Quartz Extreme enabled on the main display",        0, 0) \
    X(GL_ACCELERATED,  "Accelerated OpenGL context, no software fallback",  0, 0) \
    X(GL_REFERENCE,    "Software reference context",                        0, 0) \
    X(GL_CLEAR,        "OpenGL clear and color mask",                       1, 0) \
    X(GL_SCISSOR,      "OpenGL scissor",                                    1, 0) \
    X(GL_FLAT,         "OpenGL flat quads and face culling",                1, 0) \
    X(GL_SMOOTH,       "OpenGL smooth shading",                             3, 8) \
    X(GL_EDGES,        "OpenGL triangle edges",                             3, 96) \
    X(GL_LINES,        "OpenGL lines and points",                           3, 96) \
    X(GL_TEX_NEAREST,  "OpenGL texture, nearest",                           1, 0) \
    X(GL_TEX_LINEAR,   "OpenGL texture, linear and wrap modes",             6, 16) \
    X(GL_TEX_MIPMAP,   "OpenGL mipmap levels",                              2, 0) \
    X(GL_TEX_RECT,     "OpenGL rectangle texture, nearest and linear",      6, 16) \
    X(GL_TEX_SUB,      "OpenGL texture updates and BGRA upload",            1, 0) \
    X(GL_BLEND,        "OpenGL alpha blending",                             2, 0) \
    X(GL_BLEND_EQ,     "OpenGL blend equations",                            2, 0) \
    X(GL_DEPTH,        "OpenGL depth test",                                 1, 0) \
    X(GL_STENCIL,      "OpenGL stencil",                                    1, 0) \
    X(GL_ALPHA_TEST,   "OpenGL alpha test",                                 1, 0) \
    X(GL_LIGHTING,     "OpenGL fixed-function lighting",                    4, 8) \
    X(GL_FOG,          "OpenGL fog",                                        4, 8) \
    X(GL_COMBINE,      "OpenGL multitexture combine",                       3, 0) \
    X(GL_VBO,          "OpenGL vertex buffers and indexed drawing",         1, 0) \
    X(GL_PIXELS,       "OpenGL glDrawPixels and glCopyTexSubImage2D",       1, 0) \
    X(GL_RTT,          "OpenGL render to texture",                          1, 0) \
    X(GL_ARBFP,        "OpenGL ARB fragment program, 2D and rectangle",     6, 16) \
    X(GL_ARBVP,        "OpenGL ARB vertex program",                         3, 8) \
    X(GL_GLSL,         "OpenGL GLSL shader",                                4, 16) \
    X(GL_GLSL_TEX,     "OpenGL GLSL texturing and uniforms",                4, 16) \
    X(GL_FLOAT_TEX,    "OpenGL float texture",                              3, 0) \
    X(CI_CONTEXT,      "Core Image context on the accelerated renderer",    0, 0) \
    X(CI_INVERT,       "Core Image CIColorInvert",                          3, 0) \
    X(CI_MATRIX,       "Core Image CIColorMatrix",                          3, 0) \
    X(CI_SEPIA,        "Core Image CISepiaTone over a gradient",            4, 40) \
    X(CI_BLUR,         "Core Image CIGaussianBlur",                         5, 40) \
    X(CI_TRANSFORM,    "Core Image CIAffineTransform",                      16, 40) \
    X(CI_COMPOSITE,    "Core Image CISourceOverCompositing",                4, 40) \
    X(CI_EXPOSURE,     "Core Image CIExposureAdjust",                       4, 40) \
    X(CI_HUE,          "Core Image CIHueAdjust",                            5, 40) \
    X(CI_BLOOM,        "Core Image CIBloom",                                6, 80) \
    X(CI_DISSOLVE,     "Core Image CIDissolveTransition",                   4, 40) \
    X(QE_WINDOW,       "Quartz window on screen",                           3, 0) \
    X(QE_TRANSLUCENT,  "Quartz translucent window compositing",             4, 0) \
    X(QE_GL_SURFACE,   "OpenGL surface composited on screen",               3, 0)

enum {
#define X(id, name, tolerance, outliers) GFX_##id,
    GFX_TESTS(X)
#undef X
    GFX_COUNT
};

// A result, as it crosses from guest to host in one register: status in the
// low byte, the worst channel difference, then the outlier count.
enum { GFX_FAIL = 0, GFX_PASS = 1, GFX_SKIP = 2, GFX_DONE_INDEX = 0xffff, GFX_LEAF = 0x50544751 };

// The pictures of a failed comparison follow it, a pixel per call: the
// index register holds GFX_PIXEL, the test, which picture (0 the one under
// test, 1 the reference) and the pixel's number, bottom row first.
enum { GFX_SIDE = 64, GFX_PIXELS = GFX_SIDE * GFX_SIDE, GFX_PIXEL = 0x40000000 };
#define GFX_PIXEL_INDEX(test, which, pixel) (GFX_PIXEL | (unsigned)(test) << 16 | (unsigned)(which) << 12 | (unsigned)(pixel))
