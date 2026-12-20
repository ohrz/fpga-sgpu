/* -----------------------------------------------------------------------------
 * File       : sgpugl_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Tests of sgpuGL (doc/GL_PROFILE.md section 8). The program
 *              uses the ref back end (sgpu_ref, 256 x 256, no file) and
 *              glReadPixels. Parts:
 *                a  queries: strings, limits, the default state
 *                b  error codes (and the first error rule of glGetError)
 *                c  matrices against double (random sequences)
 *                d  flat shading: the color of the provoking vertex
 *                   (table 2.10) for TRIANGLES, STRIP, FAN, DrawElements
 *                e  cull: winding, glFrontFace, glCullFace
 *                f  blend map: all supported factor pairs against the GL
 *                   formula in double (+-1); unsupported pairs counted
 *                g  order rule: one order for each draw call (Z test, Z
 *                   write, no blend), one order for each primitive (else),
 *                   saturation at 0xEFFF with the counter
 *                h  depth test: the near triangle wins, in each draw order
 *                i  light: the hardware model and the CPU model against the
 *                   GL light equation in double (+-2 for each channel)
 *                j  near plane and guard band clip: a mesh through the near
 *                   plane, additive blend, each pixel at most once, no hole
 *                   inside (water tight)
 *                k  CAPS fall backs: CPU setup bit-identical, flat and
 *                   painter's order counted
 *                l  depth functions (G_ZFUNC): each function near, equal and
 *                   far, with and without Z write
 *                t  point parameters: defaults, errors, queries, the drawn
 *                   size against the formula of section 3.3
 *              Exit code 0 if all tests pass.
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"
#include "sgpu_ref.h"
#include "sgpu_tri.h"
#include "sgpugl.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define W 256
#define H 256

static unsigned fails, checks;
static EGLDisplay dpy;
static EGLSurface surf;
static EGLContext ctx;
static EGLConfig cfg_rgb;
static uint8_t img[W * H * 4];

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        checks++;                                                                                                    \
        if (!(cond)) {                                                                                               \
            fails++;                                                                                                 \
            printf("FAIL %s:%d: ", __func__, __LINE__);                                                              \
            printf(__VA_ARGS__);                                                                                     \
            printf("\n");                                                                                            \
        }                                                                                                            \
    } while (0)

/* a new context with the default state */
static void fresh(void)
{
    if (ctx != EGL_NO_CONTEXT) {
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy, ctx);
    }
    ctx = eglCreateContext(dpy, cfg_rgb, EGL_NO_CONTEXT, NULL);
    eglMakeCurrent(dpy, surf, surf, ctx);
}

static void snap(void) { glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, img); }

/* pixel (x, y) of the last snap, GL window coordinates (y from the bottom) */
static const uint8_t *px(int x, int y) { return &img[((size_t)y * W + (size_t)x) * 4]; }

static GLfixed fx(double v) { return (GLfixed)lround(v * 65536.0); }

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static double rnd(double lo, double hi)
{
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return lo + (hi - lo) * (double)(rng >> 11) / 9007199254740992.0;
}

static uint32_t logic_result(unsigned op, uint32_t s, uint32_t d)
{
    switch (op) {
    case 0: return 0;
    case 1: return s & d;
    case 2: return s & ~d;
    case 3: return s;
    case 4: return ~s & d;
    case 5: return d;
    case 6: return s ^ d;
    case 7: return s | d;
    case 8: return ~(s | d);
    case 9: return ~(s ^ d);
    case 10: return ~d;
    case 11: return s | ~d;
    case 12: return ~s;
    case 13: return ~s | d;
    case 14: return ~(s & d);
    default: return UINT32_MAX;
    }
}

/* -------------------------------------------------------------- a: queries */

static void part_a(void)
{
    fresh();
    const char *v = (const char *)glGetString(GL_VERSION), *e = (const char *)glGetString(GL_EXTENSIONS);
    CHECK(v && !strncmp(v, "OpenGL ES-CL 1.1", 16), "GL_VERSION %s", v ? v : "(null)");
    CHECK(e && strstr(e, "GL_SGPU_frame_stats"), "GL_EXTENSIONS %s", e ? e : "(null)");
    GLint i[4];
    glGetIntegerv(GL_MAX_LIGHTS, i);
    CHECK(i[0] >= 8, "MAX_LIGHTS %d", i[0]);
    glGetIntegerv(GL_MAX_MODELVIEW_STACK_DEPTH, i);
    CHECK(i[0] >= 16, "MAX_MODELVIEW_STACK_DEPTH %d", i[0]);
    glGetIntegerv(GL_MAX_PROJECTION_STACK_DEPTH, i);
    CHECK(i[0] >= 2, "MAX_PROJECTION_STACK_DEPTH %d", i[0]);
    glGetIntegerv(GL_MAX_TEXTURE_UNITS, i);
    CHECK(i[0] >= 1, "MAX_TEXTURE_UNITS %d", i[0]);
    glGetIntegerv(GL_SUBPIXEL_BITS, i);
    CHECK(i[0] >= 4, "SUBPIXEL_BITS %d", i[0]);
    glGetIntegerv(GL_DEPTH_BITS, i);
    CHECK(i[0] == 16, "DEPTH_BITS %d", i[0]);
    glGetIntegerv(GL_VIEWPORT, i);
    CHECK(i[0] == 0 && i[1] == 0 && i[2] == W && i[3] == H, "VIEWPORT %d %d %d %d", i[0], i[1], i[2], i[3]);
    glGetIntegerv(GL_CULL_FACE_MODE, i);
    CHECK(i[0] == GL_BACK, "CULL_FACE_MODE %x", i[0]);
    glGetIntegerv(GL_FRONT_FACE, i);
    CHECK(i[0] == GL_CCW, "FRONT_FACE %x", i[0]);
    glGetIntegerv(GL_SHADE_MODEL, i);
    CHECK(i[0] == GL_SMOOTH, "SHADE_MODEL %x", i[0]);
    glGetIntegerv(GL_DEPTH_FUNC, i);
    CHECK(i[0] == GL_LESS, "DEPTH_FUNC %x", i[0]);
    glGetIntegerv(GL_BLEND_SRC, i);
    glGetIntegerv(GL_BLEND_DST, i + 1);
    CHECK(i[0] == GL_ONE && i[1] == GL_ZERO, "BLEND %x %x", i[0], i[1]);
    GLboolean b;
    glGetBooleanv(GL_DEPTH_WRITEMASK, &b);
    CHECK(b == GL_TRUE, "DEPTH_WRITEMASK %d", b);
    CHECK(glIsEnabled(GL_DITHER) && !glIsEnabled(GL_DEPTH_TEST) && !glIsEnabled(GL_LIGHTING), "default enables");
    GLfixed f[4];
    glGetLightxv(GL_LIGHT0, GL_DIFFUSE, f);
    CHECK(f[0] == 65536 && f[3] == 65536, "LIGHT0 DIFFUSE %d", f[0]);
    glGetLightxv(GL_LIGHT1, GL_DIFFUSE, f);
    CHECK(f[0] == 0 && f[3] == 65536, "LIGHT1 DIFFUSE %d", f[0]);
    glGetLightxv(GL_LIGHT0, GL_POSITION, f);
    CHECK(f[0] == 0 && f[2] == 65536 && f[3] == 0, "LIGHT0 POSITION");
    glGetMaterialxv(GL_FRONT, GL_AMBIENT, f);
    CHECK(abs(f[0] - 13107) <= 1, "MATERIAL AMBIENT %d", f[0]);
    glGetFixedv(GL_LIGHT_MODEL_AMBIENT, f);
    CHECK(abs(f[0] - 13107) <= 1, "LIGHT_MODEL_AMBIENT %d", f[0]);
    glGetFixedv(GL_DEPTH_RANGE, f);
    CHECK(f[0] == 0 && f[1] == 65536, "DEPTH_RANGE");
    glGetFixedv(GL_CURRENT_COLOR, f);
    CHECK(f[0] == 65536 && f[3] == 65536, "CURRENT_COLOR");
    glGetIntegerv(GL_MODELVIEW_STACK_DEPTH, i);
    CHECK(i[0] == 1, "MODELVIEW_STACK_DEPTH %d", i[0]);
    /* glEnable / glIsEnabled round trip, client arrays */
    glEnable(GL_CULL_FACE);
    glEnableClientState(GL_NORMAL_ARRAY);
    CHECK(glIsEnabled(GL_CULL_FACE) && glIsEnabled(GL_NORMAL_ARRAY), "enable round trip");
    /* buffer objects */
    GLuint bo;
    glGenBuffers(1, &bo);
    glBindBuffer(GL_ARRAY_BUFFER, bo);
    glBufferData(GL_ARRAY_BUFFER, 64, NULL, GL_DYNAMIC_DRAW);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, i);
    glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_USAGE, i + 1);
    CHECK(i[0] == 64 && i[1] == GL_DYNAMIC_DRAW, "BUFFER_SIZE %d USAGE %x", i[0], i[1]);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, i);
    CHECK(i[0] == (GLint)bo && glIsBuffer(bo), "ARRAY_BUFFER_BINDING");
    glDeleteBuffers(1, &bo);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, i);
    CHECK(i[0] == 0 && !glIsBuffer(bo), "binding after delete %d", i[0]);
    /* the texture stub is counted; stencil state is implemented */
    glBindTexture(GL_TEXTURE_2D, 1);
    glStencilFunc(GL_ALWAYS, 0, 0xFF);
    CHECK(sgl_cur->st.ignored >= 1, "ignored %u", sgl_cur->st.ignored);
    CHECK(glGetError() == GL_NO_ERROR, "no error in part a");
    printf("a: queries done\n");
}

/* ---------------------------------------------------------------- b: errors */

static void part_b(void)
{
    fresh();
    glEnable(0x1234);
    CHECK(glGetError() == GL_INVALID_ENUM, "glEnable bad cap");
    CHECK(glGetError() == GL_NO_ERROR, "error cleared");
    glViewport(0, 0, -1, 10);
    CHECK(glGetError() == GL_INVALID_VALUE, "glViewport negative");
    glPopMatrix();
    CHECK(glGetError() == GL_STACK_UNDERFLOW, "pop at depth 1");
    for (int k = 0; k < SGL_MV_DEPTH - 1; k++)
        glPushMatrix();
    CHECK(glGetError() == GL_NO_ERROR, "push to the maximum depth");
    glPushMatrix();
    CHECK(glGetError() == GL_STACK_OVERFLOW, "push over the maximum depth");
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glPushMatrix();
    CHECK(glGetError() == GL_STACK_OVERFLOW, "projection stack depth 2");
    glMatrixMode(0x9999);
    CHECK(glGetError() == GL_INVALID_ENUM, "glMatrixMode bad");
    glMaterialx(GL_FRONT, GL_SHININESS, 0);
    CHECK(glGetError() == GL_INVALID_ENUM, "glMaterial GL_FRONT");
    glMaterialx(GL_FRONT_AND_BACK, GL_SHININESS, 129 * 65536);
    CHECK(glGetError() == GL_INVALID_VALUE, "shininess > 128");
    glLightx(GL_LIGHT0, GL_SPOT_CUTOFF, 100 * 65536);
    CHECK(glGetError() == GL_INVALID_VALUE, "spot cutoff 100");
    glLightx(GL_LIGHT0 + 8, GL_SPOT_CUTOFF, 0);
    CHECK(glGetError() == GL_INVALID_ENUM, "GL_LIGHT8");
    glDrawArrays(0x20, 0, 3);
    CHECK(glGetError() == GL_INVALID_ENUM, "glDrawArrays bad mode");
    glDrawArrays(GL_TRIANGLES, 0, -1);
    CHECK(glGetError() == GL_INVALID_VALUE, "glDrawArrays count -1");
    glDrawElements(GL_TRIANGLES, 3, 0x1405 /* GL_UNSIGNED_INT, not in ES 1.1 */, NULL);
    CHECK(glGetError() == GL_INVALID_ENUM, "glDrawElements GL_UNSIGNED_INT");
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBufferData(GL_ARRAY_BUFFER, 4, NULL, GL_STATIC_DRAW);
    CHECK(glGetError() == GL_INVALID_OPERATION, "glBufferData without a buffer");
    glFrustumx(-65536, 65536, -65536, 65536, 0, 65536);
    CHECK(glGetError() == GL_INVALID_VALUE, "glFrustum near 0");
    glOrthox(0, 0, -65536, 65536, 0, 65536);
    CHECK(glGetError() == GL_INVALID_VALUE, "glOrtho left = right");
    glVertexPointer(5, GL_FIXED, 0, NULL);
    CHECK(glGetError() == GL_INVALID_VALUE, "glVertexPointer size 5");
    glColorPointer(4, GL_SHORT, 0, NULL);
    CHECK(glGetError() == GL_INVALID_ENUM, "glColorPointer GL_SHORT");
    glBlendFunc(GL_SRC_COLOR, GL_ZERO);
    CHECK(glGetError() == GL_INVALID_ENUM, "glBlendFunc src GL_SRC_COLOR");
    glClear(0x1);
    CHECK(glGetError() == GL_INVALID_VALUE, "glClear bad bit");
    /* the first error stays until glGetError */
    glEnable(0x1234);
    glViewport(0, 0, -1, -1);
    CHECK(glGetError() == GL_INVALID_ENUM, "first error kept");
    CHECK(glGetError() == GL_NO_ERROR, "no error after read");
    printf("b: error codes done\n");
}

/* -------------------------------------------------------------- c: matrices */

static void dmul(double r[16], const double a[16], const double b[16])
{
    double t[16];
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++) {
            double s = 0;
            for (int k = 0; k < 4; k++)
                s += a[k * 4 + rr] * b[c * 4 + k];
            t[c * 4 + rr] = s;
        }
    memcpy(r, t, sizeof t);
}

static void part_c(void)
{
    double maxe = 0, maxe_p = 0;
    for (int seq = 0; seq < 2000; seq++) {
        fresh();
        double m[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        int n = 1 + (int)rnd(0, 6);
        double mag = 1;
        for (int k = 0; k < n; k++) {
            double o[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
            int op = (int)rnd(0, 3);
            if (op == 0) {
                double a = rnd(-360, 360), x = rnd(-1, 1), y = rnd(-1, 1), z = rnd(-1, 1);
                GLfixed A = fx(a), X = fx(x), Y = fx(y), Z = fx(z);
                glRotatex(A, X, Y, Z);
                a = A / 65536.0 * M_PI / 180, x = X / 65536.0, y = Y / 65536.0, z = Z / 65536.0;
                double l = sqrt(x * x + y * y + z * z);
                if (l == 0)
                    continue;
                x /= l, y /= l, z /= l;
                double c = cos(a), s = sin(a);
                o[0] = x * x * (1 - c) + c, o[4] = x * y * (1 - c) - z * s, o[8] = x * z * (1 - c) + y * s;
                o[1] = y * x * (1 - c) + z * s, o[5] = y * y * (1 - c) + c, o[9] = y * z * (1 - c) - x * s;
                o[2] = x * z * (1 - c) - y * s, o[6] = y * z * (1 - c) + x * s, o[10] = z * z * (1 - c) + c;
            } else if (op == 1) {
                GLfixed X = fx(rnd(-50, 50)), Y = fx(rnd(-50, 50)), Z = fx(rnd(-50, 50));
                glTranslatex(X, Y, Z);
                o[12] = X / 65536.0, o[13] = Y / 65536.0, o[14] = Z / 65536.0;
            } else {
                GLfixed X = fx(rnd(0.5, 2)), Y = fx(rnd(0.5, 2)), Z = fx(rnd(0.5, 2));
                glScalex(X, Y, Z);
                o[0] = X / 65536.0, o[5] = Y / 65536.0, o[10] = Z / 65536.0;
                mag *= 2;
            }
            dmul(m, m, o);
        }
        GLfixed g[16];
        glGetFixedv(GL_MODELVIEW_MATRIX, g);
        /* error relative to the magnitude of the matrix: each GLfixed entry of a step has a rounding error of
         * 1/2 LSB, the next steps multiply it by the matrix entries (translations up to 50 x 6 steps) */
        double e = 0, mm = 1;
        for (int i = 0; i < 16; i++) {
            double d = fabs(g[i] / 65536.0 - m[i]) * 65536.0;
            e = d > e ? d : e;
            mm = fabs(m[i]) > mm ? fabs(m[i]) : mm;
        }
        e /= mm * mag;
        maxe = e > maxe ? e : maxe;
        CHECK(e <= 2.0 * n, "modelview sequence %d (%d steps): error %.2f LSB x max(1, |M|)", seq, n, e);
        /* projection */
        glMatrixMode(GL_PROJECTION);
        double l = rnd(-4, -0.1), r = rnd(0.1, 4), bb = rnd(-4, -0.1), t = rnd(0.1, 4), nn = rnd(0.1, 10),
               ff = nn + rnd(1, 100);
        GLfixed L = fx(l), R = fx(r), B = fx(bb), T = fx(t), N = fx(nn), F = fx(ff);
        double P[16] = { 0 };
        l = L / 65536.0, r = R / 65536.0, bb = B / 65536.0, t = T / 65536.0, nn = N / 65536.0, ff = F / 65536.0;
        if (seq & 1) {
            glFrustumx(L, R, B, T, N, F);
            P[0] = 2 * nn / (r - l), P[8] = (r + l) / (r - l), P[5] = 2 * nn / (t - bb), P[9] = (t + bb) / (t - bb);
            P[10] = -(ff + nn) / (ff - nn), P[14] = -2 * ff * nn / (ff - nn), P[11] = -1;
        } else {
            glOrthox(L, R, B, T, N, F);
            P[0] = 2 / (r - l), P[12] = -(r + l) / (r - l), P[5] = 2 / (t - bb), P[13] = -(t + bb) / (t - bb);
            P[10] = -2 / (ff - nn), P[14] = -(ff + nn) / (ff - nn), P[15] = 1;
        }
        glGetFixedv(GL_PROJECTION_MATRIX, g);
        e = 0;
        for (int i = 0; i < 16; i++) {
            double d = fabs(g[i] / 65536.0 - P[i]) * 65536.0;
            e = d > e ? d : e;
        }
        maxe_p = e > maxe_p ? e : maxe_p;
        CHECK(e <= 1.0, "projection %d (%s): error %.2f LSB", seq, seq & 1 ? "frustum" : "ortho", e);
    }
    printf("c: matrices: 2000 sequences, modelview max error %.2f LSB x max(1, |M|), frustum/ortho max error %.2f LSB\n",
           maxe, maxe_p);
}

/* ------------------------------------------------------- d: flat shading */

/* draws with flat shading, no light; vertex k has the color col[k] */
static void flat_setup(void)
{
    fresh();
    glShadeModel(GL_FLAT);
    glMatrixMode(GL_PROJECTION);
    glOrthox(0, W << 16, 0, H << 16, -65536, 65536);   /* object coordinates = window pixels */
    glMatrixMode(GL_MODELVIEW);
    glClearColorx(0, 0, 0, 65536);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void part_d(void)
{
    /* 6 vertices in a zig-zag strip, each with its own color */
    static GLfixed v[6][2];
    static GLubyte col[6][4];
    for (int k = 0; k < 6; k++) {
        v[k][0] = (40 + 40 * (k / 2)) << 16;
        v[k][1] = (k % 2 ? 200 : 40) << 16;
        col[k][0] = (GLubyte)(30 * k + 20), col[k][1] = (GLubyte)(200 - 30 * k), col[k][2] = (GLubyte)(40 * k);
        col[k][3] = 255;
    }
    for (int mode = 0; mode < 4; mode++) {
        flat_setup();
        glVertexPointer(2, GL_FIXED, 0, v);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        static const GLushort fan_ix[5] = { 1, 0, 2, 4, 5 };
        static const GLubyte tri_ix[6] = { 0, 2, 1, 3, 1, 2 };
        if (mode == 0)
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 6);
        else if (mode == 1)
            glDrawElements(GL_TRIANGLE_FAN, 5, GL_UNSIGNED_SHORT, fan_ix);
        else if (mode == 2)
            glDrawArrays(GL_TRIANGLES, 0, 6);
        else
            glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, tri_ix);
        snap();
        unsigned ntri = mode >= 2 ? 2 : mode == 1 ? 3 : 4;
        for (unsigned i = 0; i < ntri; i++) {
            unsigned a, b, c, pv;
            if (mode == 0)
                a = i, b = i + 1, c = i + 2, pv = i + 2;
            else if (mode == 1)
                a = fan_ix[0], b = fan_ix[i + 1], c = fan_ix[i + 2], pv = fan_ix[i + 2];
            else if (mode == 2)
                a = 3 * i, b = 3 * i + 1, c = 3 * i + 2, pv = 3 * i + 2;
            else
                a = tri_ix[3 * i], b = tri_ix[3 * i + 1], c = tri_ix[3 * i + 2], pv = tri_ix[3 * i + 2];
            int x = (int)((v[a][0] + v[b][0] + v[c][0]) / 3 >> 16), y = (int)((v[a][1] + v[b][1] + v[c][1]) / 3 >> 16);
            const uint8_t *p = px(x, y);
            /* overlap of the fan and triangles: the later triangle wins (same order, list position) */
            CHECK(p[0] == col[pv][0] && p[1] == col[pv][1] && p[2] == col[pv][2],
                  "mode %d triangle %u: pixel %d %d %d, provoking vertex %u color %d %d %d", mode, i, p[0], p[1], p[2],
                  pv, col[pv][0], col[pv][1], col[pv][2]);
        }
    }
    printf("d: flat shading (table 2.10) done\n");
}

/* ------------------------------------------------------------------ e: cull */

static int draw_one(const GLfixed v[3][2])
{
    glClear(GL_COLOR_BUFFER_BIT);
    glVertexPointer(2, GL_FIXED, 0, v);
    glEnableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_COLOR_ARRAY);
    glColor4x(65536, 65536, 65536, 65536);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    snap();
    return px(100, 80)[0] == 255;
}

static void part_e(void)
{
    /* counter-clockwise in window coordinates (y up) */
    static const GLfixed ccw[3][2] = { { 50 << 16, 50 << 16 }, { 200 << 16, 50 << 16 }, { 100 << 16, 200 << 16 } };
    static const GLfixed cw[3][2] = { { 50 << 16, 50 << 16 }, { 100 << 16, 200 << 16 }, { 200 << 16, 50 << 16 } };
    flat_setup();
    CHECK(draw_one(ccw) && draw_one(cw), "no cull: both drawn");
    glEnable(GL_CULL_FACE);
    CHECK(draw_one(ccw) && !draw_one(cw), "cull back, CCW front");
    glFrontFace(GL_CW);
    CHECK(!draw_one(ccw) && draw_one(cw), "cull back, CW front");
    glCullFace(GL_FRONT);
    CHECK(draw_one(ccw) && !draw_one(cw), "cull front, CW front");
    glCullFace(GL_FRONT_AND_BACK);
    CHECK(!draw_one(ccw) && !draw_one(cw), "cull front and back");
    /* a mirror (negative scale) changes the winding in the window */
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glTranslatex(256 << 16, 0, 0);
    glScalex(-65536, 65536, 65536);
    CHECK(!draw_one(ccw) && draw_one(cw), "mirror: a CCW object triangle is CW in the window");
    printf("e: cull done\n");
}

/* ----------------------------------------------------------------- f: blend */

static double gl_factor(GLenum f, double as, double cs, double ad)
{
    (void)cs, (void)ad;
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_ALPHA: return as;
    case GL_ONE_MINUS_SRC_ALPHA: return 1 - as;
    default: return -1;
    }
}

static void part_f(void)
{
    static const GLenum fac[4] = { GL_ZERO, GL_ONE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };
    static const GLfixed q[4][2] = { { 0, 0 }, { W << 16, 0 }, { W << 16, H << 16 }, { 0, H << 16 } };
    int maxd = 0;
    for (int s = 0; s < 4; s++)
        for (int d = 0; d < 4; d++)
            for (int t = 0; t < 6; t++) {
                flat_setup();
                double bg[3] = { rnd(0, 1), rnd(0, 1), rnd(0, 1) }, c[4] = { rnd(0, 1), rnd(0, 1), rnd(0, 1), rnd(0, 1) };
                GLubyte bgb[3], cb[4];
                for (int k = 0; k < 3; k++)
                    bgb[k] = (GLubyte)lround(bg[k] * 255);
                for (int k = 0; k < 4; k++)
                    cb[k] = (GLubyte)lround(c[k] * 255);
                glClearColorx(bgb[0] * 65536 / 255, bgb[1] * 65536 / 255, bgb[2] * 65536 / 255, 65536);
                glClear(GL_COLOR_BUFFER_BIT);
                glEnable(GL_BLEND);
                glBlendFunc(fac[s], fac[d]);
                glColor4ub(cb[0], cb[1], cb[2], cb[3]);
                glVertexPointer(2, GL_FIXED, 0, q);
                glEnableClientState(GL_VERTEX_ARRAY);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                snap();
                const uint8_t *p = px(W / 2, H / 2);
                double as = cb[3] / 255.0;
                for (int k = 0; k < 3; k++) {
                    double v = cb[k] / 255.0 * gl_factor(fac[s], as, 0, 0) + bgb[k] / 255.0 * gl_factor(fac[d], as, 0, 0);
                    int e = (int)lround((v > 1 ? 1 : v) * 255);
                    int diff = abs(e - p[k]);
                    maxd = diff > maxd ? diff : maxd;
                    CHECK(diff <= 1, "blend %x %x channel %d: %d, GL %d", fac[s], fac[d], k, p[k], e);
                }
                CHECK(sgl_cur->st.unsupported == 0, "supported pair counted as unsupported");
            }
    /* an unsupported factor: counted, drawn as GL_ONE */
    flat_setup();
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_ZERO);
    glVertexPointer(2, GL_FIXED, 0, q);
    glEnableClientState(GL_VERTEX_ARRAY);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
    CHECK(sgl_cur->st.unsupported > 0 && glGetError() == GL_NO_ERROR, "GL_DST_COLOR counted (%u)",
          sgl_cur->st.unsupported);
    printf("f: blend map: 16 factor pairs x 6 colors, max difference %d (GL formula in double)\n", maxd);
}

/* ----------------------------------------------------------------- g: order */

static unsigned list_orders(uint32_t *ord, unsigned max)
{
    unsigned n = 0;
    for (size_t u = 0; u < sgl_cur->units && n < max;) {
        const struct sgpu_entry *e = &sgl_cur->list[u];
        ord[n++] = sgpu_order(e);
        u += sgpu_units(e);
    }
    return n;
}

static void part_g(void)
{
    static GLfixed v[30][3];
    for (int k = 0; k < 30; k++) {
        v[k][0] = (20 + 7 * k) << 16;
        v[k][1] = (k % 2 ? 200 : 40) << 16;
        v[k][2] = -(k << 11);
    }
    uint32_t o[64];
    for (int mode = 0; mode < 3; mode++) {
        flat_setup();
        glDisable(GL_DITHER);
        glVertexPointer(3, GL_FIXED, 0, v);
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnable(GL_DEPTH_TEST);
        if (mode == 1)
            glEnable(GL_BLEND);
        if (mode == 2)
            glDepthMask(GL_FALSE);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 30);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 30);
        unsigned n = list_orders(o, 64);
        /* entry 0: the clear RECT (order 0) */
        int incr = 1;
        for (unsigned k = 2; k < n; k++)
            incr &= o[k] > o[k - 1];
        if (mode == 0)
            CHECK(n == 57 && o[0] == 0 && o[1] == o[28] && o[29] == o[56] && o[29] == o[1] + 1,
                  "Z test + Z write: one order for each draw call (n %u, %u %u %u %u)", n, o[0], o[1], o[28], o[29]);
        else
            CHECK(n == 57 && incr, "mode %d: one order for each primitive (n %u)", mode, n);
    }
    /* saturation */
    flat_setup();
    glEnable(GL_BLEND);
    static GLfixed tv[3][2] = { { 10 << 16, 10 << 16 }, { 12 << 16, 10 << 16 }, { 10 << 16, 12 << 16 } };
    glVertexPointer(2, GL_FIXED, 0, tv);
    glEnableClientState(GL_VERTEX_ARRAY);
    for (int k = 0; k < 0xF000 + 10; k++)
        glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(sgl_cur->st.order_overflow >= 10, "order overflow counted (%u)", sgl_cur->st.order_overflow);
    uint32_t mx = 0;
    for (size_t u = 0; u < sgl_cur->units; u += sgpu_units(&sgl_cur->list[u]))
        mx = sgpu_order(&sgl_cur->list[u]) > mx ? sgpu_order(&sgl_cur->list[u]) : mx;
    CHECK(mx == SGL_ORDER_MAX, "maximum order %x", mx);
    printf("g: order rule done (draw call / primitive / saturation at %x: %u counted)\n", mx,
           sgl_cur->st.order_overflow);
}

/* ----------------------------------------------------------------- h: depth */

static void part_h(void)
{
    /* two overlapping quads; glOrtho(.., -1, 1): z_ndc = -z_eye, thus red at z_eye = +0.5 is near, green at -0.5 far */
    static const GLfixed red[4][3] = { { 0, 0, 32768 }, { 200 << 16, 0, 32768 }, { 200 << 16, 200 << 16, 32768 },
                                       { 0, 200 << 16, 32768 } };
    static const GLfixed grn[4][3] = { { 50 << 16, 50 << 16, -32768 }, { 250 << 16, 50 << 16, -32768 },
                                       { 250 << 16, 250 << 16, -32768 }, { 50 << 16, 250 << 16, -32768 } };
    for (int order = 0; order < 2; order++) {
        flat_setup();
        glEnable(GL_DEPTH_TEST);
        glEnableClientState(GL_VERTEX_ARRAY);
        for (int k = 0; k < 2; k++) {
            int r = (k == 0) != (order == 1);
            glColor4x(r ? 65536 : 0, r ? 0 : 65536, 0, 65536);
            glVertexPointer(3, GL_FIXED, 0, r ? red : grn);
            glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        }
        snap();
        const uint8_t *p = px(100, 100);
        CHECK(p[0] == 255 && p[1] == 0, "draw order %d: near quad must win, pixel %d %d", order, p[0], p[1]);
        p = px(225, 225);
        CHECK(p[1] == 255, "draw order %d: far quad outside the near quad", order);
    }
    printf("h: depth test done\n");
}

/* a quad over the full screen in the color, at the eye z (near: positive) */
static void z_quad(GLfixed z, GLfixed r, GLfixed g, GLfixed b, int twice)
{
    GLfixed v[8][3] = { { 0, 0, z }, { 256 << 16, 0, z }, { 256 << 16, 256 << 16, z }, { 0, 256 << 16, z } };
    static const GLubyte ix[12] = { 0, 1, 2, 0, 2, 3, 0, 1, 2, 0, 2, 3 };
    glColor4x(r, g, b, 65536);
    glVertexPointer(3, GL_FIXED, sizeof v[0], v);
    glDrawElements(GL_TRIANGLES, twice ? 12 : 6, GL_UNSIGNED_BYTE, ix);
}

static void part_color_mask(void)
{
    for (unsigned m = 0; m < 16; m++) {
        flat_setup();
        sgl_cur->overlay = 1;
        glEnableClientState(GL_VERTEX_ARRAY);
        glClearColorx(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glColorMask(m & 1, m & 2, m & 4, m & 8);
        z_quad(0, 65536, 65536, 65536, 0);
        snap();
        for (unsigned k = 0; k < 4; k++)
            CHECK(px(35, 91)[k] == ((m >> k & 1) ? 255 : 0), "color mask %x channel %u", m, k);
        CHECK(!sgl_cur->st.unsupported, "mask %x counted unsupported", m);
    }
    flat_setup();
    glEnableClientState(GL_VERTEX_ARRAY);
    z_quad(0, 65536, 0, 0, 0);
    glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
    glClearColorx(0, 65536, 65536, 65536);
    glClear(GL_COLOR_BUFFER_BIT);
    snap();
    CHECK(px(35, 91)[0] == 255 && px(35, 91)[1] == 255 && !px(35, 91)[2], "masked clear");
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 64, 64);
    glClearColorx(0, 0, 0, 65536);
    glClear(GL_COLOR_BUFFER_BIT);
    snap();
    CHECK(px(35, 50)[0] == 255 && !px(35, 50)[1] && px(35, 91)[1] == 255, "masked scissor");
    flat_setup();
    sgl_cur->color_mask = 0;
    glEnableClientState(GL_VERTEX_ARRAY);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    z_quad(0, 65536, 65536, 65536, 0);
    snap();
    CHECK(sgl_cur->st.unsupported && px(35, 91)[1] == 255, "legacy mask fallback");
}

static void part_effects(void)
{
    flat_setup();
    glEnableClientState(GL_VERTEX_ARRAY);
    GLfixed plane[] = { 65536, 0, 0, 0 }, eye[4];
    glTranslatex(128<<16, 0, 0);
    glClipPlanex(GL_CLIP_PLANE0, plane);
    glLoadIdentity();
    glGetClipPlanex(GL_CLIP_PLANE0, eye);
    CHECK(eye[0] == 65536 && eye[3] == -(128<<16), "eye plane");
    glEnable(GL_CLIP_PLANE0);
    z_quad(0, 65536, 0, 0, 0);
    snap();
    CHECK(!px(127, 80)[0] && px(128, 80)[0] == 255, "user clip");
    const GLfixed vertices[][2] = { { 32<<16, 32<<16 }, { 128<<16, 32<<16 }, { 128<<16, 128<<16 } };
    const GLushort idx[] = { 0, 1, 2 };
    flat_setup();
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FIXED, 0, vertices);
    glDrawArrays(GL_POINTS, 0, 1);
    snap();
    unsigned pixels = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            pixels += px(x, y)[0] != 0;
    CHECK(pixels == 1, "single point covers %u pixels", pixels);
    glPointSizex(0);
    CHECK(glGetError() == GL_INVALID_VALUE, "zero point size");
    glLineWidthx(-1);
    CHECK(glGetError() == GL_INVALID_VALUE, "negative line width");
    for (GLenum mode = GL_POINTS; mode <= GL_LINE_STRIP; mode++) {
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FIXED, 0, vertices);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_FRONT_AND_BACK);
        glLineWidthx(4<<16);
        glPointSizex(4<<16);
        glScissor(0, 0, 129, 256);
        glEnable(GL_SCISSOR_TEST);
        if (mode == GL_LINES)
            glDrawArrays(mode, 0, 3);
        else
            glDrawElements(mode, 3, GL_UNSIGNED_SHORT, idx);
        snap();
        CHECK(px(32, 32)[0] == 255 && !px(129, 32)[0], "stroke %u scissor", mode);
        CHECK(!!px(64, 32)[0] == (mode != GL_POINTS), "horizontal %u", mode);
        CHECK(!!px(128, 64)[0] == (mode == GL_LINE_LOOP || mode == GL_LINE_STRIP), "vertical %u", mode);
        CHECK(!!px(64, 64)[0] == (mode == GL_LINE_LOOP), "loop %u", mode);
    }
    const GLenum modes[] = { GL_LINEAR, GL_EXP, GL_EXP2 };
    const int expected[] = { 128, 155, 199 };
    const GLfixed blue[] = { 0, 0, 65536, 0 };
    for (int i = 0; i < 3; i++) {
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnable(GL_FOG);
        glFogx(GL_FOG_MODE, modes[i]);
        glFogxv(GL_FOG_COLOR, blue);
        glTranslatex(0, 0, -32768);
        z_quad(0, 65536, 0, 0, 0);
        snap();
        const uint8_t *p = px(80, 120);
        /* GL_EXP and GL_EXP2: the fog table (GL 154.7 and 198.6) allows 1 */
        CHECK(abs(p[0] - expected[i]) <= (i ? 1 : 0) && abs(p[2] - (i ? 255 - expected[i] : 128)) <= (i ? 1 : 0),
              "fog mode %x: %d %d", modes[i], p[0], p[2]);
    }
    /* GL_LINEAR against GL: random ranges and depths (eye z in -1 .. 1 of the projection), the fixed point model of
     * the transform unit (sgpu_xf_fog_f) on the CPU path */
    unsigned fseed = 12345u, fworst = 0;
    for (int n = 0; n < 60; n++) {
        fseed = fseed * 1103515245u + 12345u;
        double start = (double)(fseed >> 16 & 0xFFFF) / 65536.0 * 1.2 - 0.4;
        fseed = fseed * 1103515245u + 12345u;
        double r = (n & 3) == 0 ? 0.002 + (double)(fseed >> 16 & 0xFFFF) / 65536.0 * 0.02
                                : 0.05 + (double)(fseed >> 16 & 0xFFFF) / 65536.0 * 1.5;
        fseed = fseed * 1103515245u + 12345u;
        double dist = (double)(fseed >> 16 & 0xFFFF) / 65536.0 * 0.95;
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnable(GL_FOG);
        glFogx(GL_FOG_MODE, GL_LINEAR);
        glFogx(GL_FOG_START, (GLfixed)(start * 65536.0));
        glFogx(GL_FOG_END, (GLfixed)((start + r) * 65536.0));
        glFogxv(GL_FOG_COLOR, blue);
        glTranslatex(0, 0, -(GLfixed)(dist * 65536.0));
        z_quad(0, 65536, 0, 0, 0);
        snap();
        double fs = (GLfixed)(start * 65536.0) / 65536.0, fe = (GLfixed)((start + r) * 65536.0) / 65536.0;
        double dz = (GLfixed)(dist * 65536.0) / 65536.0, f = (fe - dz) / (fe - fs);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        const uint8_t *p = px(80, 120);
        int er = abs(p[0] - (int)(255.0 * f + 0.5)), eb = abs(p[2] - (int)(255.0 * (1 - f) + 0.5));
        unsigned e = (unsigned)(er > eb ? er : eb);
        if (e > fworst)
            fworst = e;
        CHECK(e <= 2, "linear fog %g .. %g at %g: %d %d, GL %g", fs, fe, dz, p[0], p[2], f);
    }
    printf("f: GL_LINEAR fog, 60 random cases, max difference %u\n", fworst);
    /* GL_EXP and GL_EXP2 against GL: random densities and depths, the fog table of the transform unit
     * (sgpu_xf_fog_f, G_XF_FOG_EXP) on the CPU path */
    fworst = 0;
    for (int n = 0; n < 80; n++) {
        GLenum mode = n & 1 ? GL_EXP2 : GL_EXP;
        fseed = fseed * 1103515245u + 12345u;
        double dens = exp(-2.0 + (double)(fseed >> 16 & 0xFFFF) / 65536.0 * 4.5);   /* 0.14 .. 12 */
        fseed = fseed * 1103515245u + 12345u;
        double dist = (double)(fseed >> 16 & 0xFFFF) / 65536.0 * 0.95;
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnable(GL_FOG);
        glFogx(GL_FOG_MODE, (GLfixed)mode);
        glFogx(GL_FOG_DENSITY, (GLfixed)(dens * 65536.0));
        glFogxv(GL_FOG_COLOR, blue);
        glTranslatex(0, 0, -(GLfixed)(dist * 65536.0));
        z_quad(0, 65536, 0, 0, 0);
        snap();
        double de = (GLfixed)(dens * 65536.0) / 65536.0, x = de * ((GLfixed)(dist * 65536.0) / 65536.0);
        double f = mode == GL_EXP2 ? exp(-x * x) : exp(-x);
        const uint8_t *p = px(80, 120);
        int er = abs(p[0] - (int)(255.0 * f + 0.5)), eb = abs(p[2] - (int)(255.0 * (1 - f) + 0.5));
        unsigned e = (unsigned)(er > eb ? er : eb);
        if (e > fworst)
            fworst = e;
        CHECK(e <= 2, "fog %x density %g at %g: %d %d, GL %g", mode, de, x / de, p[0], p[2], f);
    }
    printf("f: GL_EXP and GL_EXP2 fog, 80 random cases, max difference %u\n", fworst);
    for (int i = -1; i <= 1; i++) {
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnable(GL_DEPTH_TEST);
        z_quad(0, 65536, 0, 0, 0);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffsetx(0, i * 65536);
        z_quad(0, 0, 65536, 0, 0);
        snap();
        CHECK(px(80, 120)[1] == (i < 0 ? 255 : 0), "offset %d", i);
    }
    flat_setup();
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnable(GL_DEPTH_TEST);
    const GLfixed slope[][3] = { {0, 0, 0}, {256<<16, 0, 32768}, {0, 256<<16, 0} };
    glVertexPointer(3, GL_FIXED, 0, slope);
    glColor4x(65536, 0, 0, 65536);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffsetx(-65536, 0);
    glColor4x(0, 65536, 0, 65536);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    snap();
    CHECK(px(80, 80)[1] == 255, "slope offset");
    flat_setup();
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnable(GL_DEPTH_TEST);
    glClearDepthx(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDepthFunc(GL_GREATER);
    z_quad(0, 65536, 0, 0, 0);
    glClearDepthx(65536);
    glDepthMask(GL_FALSE);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDepthMask(GL_TRUE);
    glScissor(0, 0, 128, 128);
    glEnable(GL_SCISSOR_TEST);
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glDepthFunc(GL_LESS);
    z_quad(-32768, 0, 65536, 0, 0);
    snap();
    CHECK(px(64, 64)[1] == 255 && px(192, 64)[0] == 255 && px(64, 192)[0] == 255,
          "scissored depth clear");
    CHECK(!sgl_cur->st.unsupported, "depth clear unsupported");
}

static void part_logic_stencil(void)
{
    const GLfixed cc = (GLfixed)((204u * 65536u + 127u) / 255u);
    const GLfixed aa = (GLfixed)((170u * 65536u + 127u) / 255u);
    for (unsigned op = 0; op < 16; op++) {
        flat_setup();
        glClearColorx(cc, cc, cc, 65536);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_COLOR_LOGIC_OP);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ZERO, GL_ONE);   /* logic must take precedence */
        glLogicOp(GL_CLEAR + op);
        glColor4x(aa, aa, aa, 65536);
        glEnableClientState(GL_VERTEX_ARRAY);
        z_quad(0, aa, aa, aa, 0);
        CHECK(sgl_cur->st.triangles == 2 && sgl_cur->units > 0 && glGetError() == GL_NO_ERROR,
              "logic draw did not queue (triangles %u, units %zu)", sgl_cur->st.triangles, sgl_cur->units);
        GLint mode = 0;
        glGetIntegerv(GL_LOGIC_OP_MODE, &mode);
        CHECK(mode == (GLint)(GL_CLEAR + op), "logic mode %u query %x", op, mode);
        snap();
        uint32_t want = logic_result(op, 0xFFAAAAAAu, 0xFFCCCCCCu);
        const uint8_t *p = px(128, 128);
        CHECK(p[0] == (uint8_t)(want >> 16) && p[1] == (uint8_t)(want >> 8) &&
              p[2] == (uint8_t)want && p[3] == 255, "logic op %u: got %02x%02x%02x%02x want %08x",
              op, p[0], p[1], p[2], p[3], want);
    }
    flat_setup();
    glClearColorx(cc, cc, cc, 65536);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_COLOR_LOGIC_OP);
    glLogicOp(GL_XOR);
    glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_TRUE);
    glColor4x(aa, aa, aa, 65536);
    glEnableClientState(GL_VERTEX_ARRAY);
    z_quad(0, aa, aa, aa, 0);
    snap();
    CHECK(px(128, 128)[0] == 0x66 && px(128, 128)[1] == 0xCC && px(128, 128)[2] == 0x66,
          "masked XOR");
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColorx(cc, cc, cc, 65536);
    glClear(GL_COLOR_BUFFER_BIT);
    z_quad(0, aa, aa, aa, 0);
    z_quad(0, aa, aa, aa, 0);
    snap();
    CHECK(px(128, 128)[0] == 0xCC && px(128, 128)[1] == 0xCC && px(128, 128)[2] == 0xCC,
          "two XOR draws did not restore destination");
    glLogicOp(0xDEAD);
    CHECK(glGetError() == GL_INVALID_ENUM, "invalid logic enum");

    flat_setup();
    GLint bits = 0;
    glGetIntegerv(GL_STENCIL_BITS, &bits);
    CHECK(bits == 1, "stencil bits %d", bits);
    glClearColorx(0, 0, 0, 65536);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    glStencilMask(1);
    glStencilFunc(GL_ALWAYS, 1, 1);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColor4x(65536, 0, 0, 65536);
    glEnableClientState(GL_VERTEX_ARRAY);
    z_quad(0, 65536, 0, 0, 0);
    glStencilFunc(GL_EQUAL, 1, 1);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glColor4x(0, 65536, 0, 65536);
    z_quad(0, 0, 65536, 0, 0);
    glStencilFunc(GL_EQUAL, 0, 1);
    glColor4x(0, 0, 65536, 65536);
    z_quad(0, 0, 0, 65536, 0);
    snap();
    CHECK(px(128, 128)[0] == 0 && px(128, 128)[1] == 255 && px(128, 128)[2] == 0,
          "stencil test/replace");

    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_EQUAL, 0, 1);
    glColor4x(65536, 65536, 0, 65536);
    z_quad(0, 65536, 65536, 0, 0);
    snap();
    CHECK(px(128, 128)[0] == 255 && px(128, 128)[1] == 255 && px(128, 128)[2] == 0,
          "ordered stencil clear");
    glStencilMask(0);
    glClearStencil(1);
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_EQUAL, 0, 1);
    glColor4x(0, 0, 65536, 65536);
    z_quad(0, 0, 0, 65536, 0);
    snap();
    CHECK(px(128, 128)[2] == 255, "stencil write mask clear");
    CHECK(!sgl_cur->st.unsupported, "logic/stencil counted unsupported");
    glStencilFunc(0xDEAD, 0, 1);
    CHECK(glGetError() == GL_INVALID_ENUM, "invalid stencil function");
    glStencilOp(GL_KEEP, 0xDEAD, GL_KEEP);
    CHECK(glGetError() == GL_INVALID_ENUM, "invalid stencil operation");
}

/* ------------------------------------------- p: G_BLEND_FULL blend factors */

/* GL 4.1.8 factor of one color channel (RGB visual: destination alpha 1) */
static double gl_factor_full(GLenum f, double cs, double as, double cd, double ad)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_COLOR: return cs;
    case GL_ONE_MINUS_SRC_COLOR: return 1 - cs;
    case GL_DST_COLOR: return cd;
    case GL_ONE_MINUS_DST_COLOR: return 1 - cd;
    case GL_SRC_ALPHA: return as;
    case GL_ONE_MINUS_SRC_ALPHA: return 1 - as;
    case GL_DST_ALPHA: return ad;
    case GL_ONE_MINUS_DST_ALPHA: return 1 - ad;
    case GL_SRC_ALPHA_SATURATE: return as < 1 - ad ? as : 1 - ad;
    default: return -1;
    }
}

static void part_blend_full(void)
{
    static const GLenum sf[9] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA,
                                  GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_SRC_ALPHA_SATURATE };
    static const GLenum df[8] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
                                  GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
    static const GLfixed q[4][2] = { { 0, 0 }, { W << 16, 0 }, { W << 16, H << 16 }, { 0, H << 16 } };
    int maxd = 0;
    unsigned coded = 0;
    for (int s = 0; s < 9; s++)
        for (int d = 0; d < 8; d++)
            for (int t = 0; t < 4; t++) {
                flat_setup();
                sgl_cur->blend_hw = 1;
                GLubyte bgb[3], cb[4];
                for (int k = 0; k < 3; k++)
                    bgb[k] = (GLubyte)lround(rnd(0, 1) * 255);
                for (int k = 0; k < 4; k++)
                    cb[k] = (GLubyte)lround(rnd(0, 1) * 255);
                if (t == 0)
                    cb[3] = 0, bgb[0] = 255;
                if (t == 1)
                    cb[3] = 255, bgb[1] = 0;
                glClearColorx(bgb[0] * 65536 / 255, bgb[1] * 65536 / 255, bgb[2] * 65536 / 255, 65536);
                glClear(GL_COLOR_BUFFER_BIT);
                glEnable(GL_BLEND);
                glBlendFunc(sf[s], df[d]);
                glColor4ub(cb[0], cb[1], cb[2], cb[3]);
                glVertexPointer(2, GL_FIXED, 0, q);
                glEnableClientState(GL_VERTEX_ARRAY);
                glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
                for (size_t u = 0; u < sgl_cur->units; u += sgpu_units(&sgl_cur->list[u]))
                    if ((sgpu_op(&sgl_cur->list[u]) == SGPU_OP_TRAP && sgpu_trap_blend_code(&sgl_cur->list[u])) ||
                        (sgpu_op(&sgl_cur->list[u]) == SGPU_OP_TRI &&
                         ((sgpu_tri_raster(&sgl_cur->list[u]).cont >> 5) & 0x7Fu)))   /* SGPU_CAPS3_RASTER */
                        coded++;
                CHECK(sgl_cur->st.unsupported == 0, "pair %x %x counted as unsupported", sf[s], df[d]);
                snap();
                const uint8_t *p = px(W / 2, H / 2);
                double as = cb[3] / 255.0;
                for (int k = 0; k < 3; k++) {
                    double cs = cb[k] / 255.0, cd = bgb[k] / 255.0;
                    double v = cs * gl_factor_full(sf[s], cs, as, cd, 1) + cd * gl_factor_full(df[d], cs, as, cd, 1);
                    int e = (int)lround((v > 1 ? 1 : v) * 255);
                    int diff = abs(e - p[k]);
                    maxd = diff > maxd ? diff : maxd;
                    CHECK(diff <= 1, "full blend %x %x channel %d: %d, GL %d", sf[s], df[d], k, p[k], e);
                }
            }
    /* without the option the extended pairs stay unsupported (part f), with it they use codes */
    CHECK(coded > 0, "no TRAP or TRI carried a blend code");
    sgl_cur->blend_hw = 0;
    printf("p: G_BLEND_FULL: 72 factor pairs x 4 colors, max difference %d, %u coded entries\n", maxd, coded);
}

/* D3, G_TEXTURE: the one-bit texture (alpha >= 128) of GL_ALPHA textures, nearest, against GL */
static uint8_t tex_img[64 * 32 * 4];

static void tex_setup(void)
{
    flat_setup();
    sgl_cur->tex_hw = 1, sgl_cur->tex_wbits = 8, sgl_cur->tex_hbits = 6;
}

/* a parallelogram: corner p (window coordinates), edges a and b, texture coordinates s0 + s per edge */
static void tex_quad(const double p[2], const double a[2], const double b[2], const double st0[2],
                     const double sa[2], const double sb[2])
{
    GLfixed v[4][2], t[4][2];
    for (int k = 0; k < 4; k++) {
        int ka = k == 1 || k == 2, kb = k >= 2;
        for (int j = 0; j < 2; j++) {
            v[k][j] = fx(p[j] + ka * a[j] + kb * b[j]);
            t[k][j] = fx(st0[j] + ka * sa[j] + kb * sb[j]);
        }
    }
    glVertexPointer(2, GL_FIXED, 0, v);
    glTexCoordPointer(2, GL_FIXED, 0, t);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

/* the texel of window pixel (x, y) of tex_quad, -1 outside (or within 0.02 of an edge or a texel border) */
static int tex_expect(int x, int y, const double p[2], const double a[2], const double b[2], const double st0[2],
                      const double sa[2], const double sb[2], unsigned tw, unsigned th, int bpp)
{
    double cx = x + 0.5 - p[0], cy = y + 0.5 - p[1];
    double det = a[0] * b[1] - a[1] * b[0];
    double u = (cx * b[1] - cy * b[0]) / det, w = (a[0] * cy - a[1] * cx) / det;
    if (u < 0.02 || u > 0.98 || w < 0.02 || w > 0.98)
        return u < -0.02 || u > 1.02 || w < -0.02 || w > 1.02 ? -2 : -1;
    double s = (st0[0] + u * sa[0] + w * sb[0]) * tw, t = (st0[1] + u * sa[1] + w * sb[1]) * th;
    if (fabs(s - floor(s + 0.5)) < 0.02 || fabs(t - floor(t + 0.5)) < 0.02)
        return -1;
    long is = ((long)floor(s) % (long)tw + (long)tw) % (long)tw, it = ((long)floor(t) % (long)th + (long)th) % (long)th;
    return tex_img[((size_t)it * tw + (size_t)is) * (size_t)bpp + (size_t)bpp - 1] >= 128;
}

static void part_texture(void)
{
    static const unsigned tw = 64, th = 32;
    for (size_t k = 0; k < sizeof tex_img; k++)
        tex_img[k] = (GLubyte)(rnd(0, 1) < 0.5 ? 0 : 255);
    struct { double p[2], a[2], b[2], st0[2], sa[2], sb[2]; int mode; } q[] = {
        /* 1:1, scaled 3x, rotated 30 degrees, repeated 2 x 3 times, alpha test, REPLACE */
        { { 10, 10 }, { 64, 0 }, { 0, 32 }, { 0, 0 }, { 1, 0 }, { 0, 1 }, 0 },
        { { 80, 10 }, { 150, 0 }, { 0, 75 }, { 0.1, 0.2 }, { 0.5, 0 }, { 0, 0.5 }, 0 },
        { { 60, 100 }, { 110.85, 64 }, { -40, 69.28 }, { 0, 0 }, { 1, 0 }, { 0, 1 }, 1 },
        { { 140, 100 }, { 100, 0 }, { 0, 90 }, { -0.3, 0.1 }, { 2, 0 }, { 0, 3 }, 2 },
        { { 10, 180 }, { 120, 10 }, { -5, 60 }, { 0.3, 0.3 }, { 1, 0.2 }, { 0, 1 }, 3 },
    };
    unsigned checked = 0;
    for (unsigned n = 0; n < sizeof q / sizeof *q; n++)
        for (int fmt = 0; fmt < 2; fmt++) {
            tex_setup();
            int bpp = fmt ? 4 : 1;
            GLenum f = fmt ? GL_RGBA : GL_ALPHA;
            if (fmt)
                for (size_t k = 0; k < (size_t)tw * th; k++)
                    tex_img[4 * k] = tex_img[4 * k + 1] = tex_img[4 * k + 2] = 255;
            GLuint name;
            glGenTextures(1, &name);
            glBindTexture(GL_TEXTURE_2D, name);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, (GLint)f, (GLsizei)tw, (GLsizei)th, 0, f, GL_UNSIGNED_BYTE, tex_img);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glEnable(GL_TEXTURE_2D);
            glClearColorx(fx(0.2), fx(0.3), fx(0.4), 65536);
            glClear(GL_COLOR_BUFFER_BIT);
            int mode = q[n].mode;
            if (mode == 1) {
                glEnable(GL_ALPHA_TEST);
                glAlphaFuncx(GL_GREATER, fx(0.5));
            } else {
                glEnable(GL_BLEND);
                glBlendFunc(mode == 3 ? GL_ONE : GL_SRC_ALPHA, mode == 3 ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE_MINUS_SRC_ALPHA);
            }
            if (mode == 3) {
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
            }
            GLubyte cb[4] = { 250, 120, 10, (GLubyte)(mode == 0 || mode == 2 ? 160 : 255) };
            glColor4ub(cb[0], cb[1], cb[2], cb[3]);
            tex_quad(q[n].p, q[n].a, q[n].b, q[n].st0, q[n].sa, q[n].sb);
            CHECK(sgl_cur->st.ignored == 0 && sgl_cur->st.unsupported == 0, "texture quad %u fmt %d: ignored %u",
                  n, fmt, sgl_cur->st.ignored);
            unsigned textured = 0;
            for (size_t u = 0; u < sgl_cur->units; u += sgpu_units(&sgl_cur->list[u]))
                if (sgpu_op(&sgl_cur->list[u]) == SGPU_OP_TRAP && (sgl_cur->list[u + 1].w[0] & SGPU_TRAP_TEX))
                    textured++;
            CHECK(textured > 0, "texture quad %u: no textured TRAP", n);
            snap();
            unsigned bad = 0;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    int e = tex_expect(x, y, q[n].p, q[n].a, q[n].b, q[n].st0, q[n].sa, q[n].sb, tw, th, bpp);
                    if (e == -1)
                        continue;
                    const double bg[3] = { 0.2, 0.3, 0.4 };
                    double as = mode == 3 ? 1.0 : cb[3] / 255.0;
                    const uint8_t *pp = px(x, y);
                    for (int k = 0; k < 3; k++) {
                        double cs = (mode == 3 && fmt) ? 1.0 : cb[k] / 255.0;
                        double v = e == 1 ? (mode == 1 ? cs : cs * as + bg[k] * (1 - as)) : bg[k];
                        int want = (int)lround(v * 255);
                        if (abs(want - pp[k]) > 1 && bad++ < 4)
                            CHECK(0, "texture quad %u fmt %d pixel (%d, %d) channel %d: %d, GL %d", n, fmt, x, y, k,
                                  pp[k], want);
                    }
                    checked++;
                }
            CHECK(bad == 0, "texture quad %u fmt %d: %u wrong channels", n, fmt, bad);
            glDeleteTextures(1, &name);
        }
    /* G_TEX_A4: alpha in multiples of 17 (exact), modulated with the vertex alpha, blended */
    {
        unsigned bad4 = 0, n4 = 0;
        for (int mode = 0; mode < 3; mode++) {
            tex_setup();
            sgl_cur->tex_a4 = 1, sgl_cur->blend_hw = 1;
            for (size_t k = 0; k < (size_t)tw * th; k++)
                tex_img[k] = (GLubyte)(17 * (int)rnd(0, 16));
            GLuint name;
            glGenTextures(1, &name);
            glBindTexture(GL_TEXTURE_2D, name);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, (GLsizei)tw, (GLsizei)th, 0, GL_ALPHA, GL_UNSIGNED_BYTE, tex_img);
            glEnable(GL_TEXTURE_2D);
            glClearColorx(fx(0.2), fx(0.3), fx(0.4), 65536);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_BLEND);
            GLenum sfac = mode == 2 ? GL_ZERO : GL_SRC_ALPHA, dfac = mode == 0 ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE;
            glBlendFunc(sfac, dfac);
            GLubyte cb[4] = { 250, 120, 10, (GLubyte)(mode ? 255 : 200) };
            glColor4ub(cb[0], cb[1], cb[2], cb[3]);
            const double p[2] = { 20, 30 }, a[2] = { 192, 0 }, b[2] = { 0, 96 }, st0[2] = { 0, 0 }, sa[2] = { 1, 0 },
                         sb[2] = { 0, 1 };
            unsigned fb0 = sgl_cur->st.fallback;
            tex_quad(p, a, b, st0, sa, sb);
            CHECK(sgl_cur->st.ignored == 0 && sgl_cur->st.fallback == fb0, "A4 mode %d: ignored %u fallback %u", mode,
                  sgl_cur->st.ignored, sgl_cur->st.fallback - fb0);
            snap();
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++) {
                    int e = tex_expect(x, y, p, a, b, st0, sa, sb, tw, th, 1);
                    if (e == -1)
                        continue;
                    double at = 0;
                    if (e >= 0) {
                        double cx = x + 0.5 - p[0], cy = y + 0.5 - p[1];
                        unsigned is = (unsigned)(cx / a[0] * tw), it = (unsigned)(cy / b[1] * th);
                        at = tex_img[it * tw + is] / 255.0;
                    }
                    const double bg[3] = { 0.2, 0.3, 0.4 };
                    double as = cb[3] / 255.0 * at;
                    const uint8_t *pp = px(x, y);
                    for (int k = 0; k < 3; k++) {
                        double cs = cb[k] / 255.0;
                        double fs = sfac == GL_ZERO ? 0 : as, fd = dfac == GL_ONE ? 1 : 1 - as;
                        double v = e >= 0 && at > 0 ? cs * fs + bg[k] * fd : bg[k];
                        int want = (int)lround((v > 1 ? 1 : v) * 255);
                        if (abs(want - pp[k]) > 1 && bad4++ < 4)
                            CHECK(0, "A4 mode %d pixel (%d, %d) channel %d: %d, GL %d (alpha %.3f)", mode, x, y, k, pp[k],
                                  want, at);
                        n4++;
                    }
                }
            glDeleteTextures(1, &name);
        }
        CHECK(bad4 == 0, "A4: %u wrong channels", bad4);
        printf("q: G_TEX_A4: 3 blend modes, %u channels against GL\n", n4);
        tex_setup();
        sgl_cur->tex_a4 = 0, sgl_cur->blend_hw = 0;
        for (size_t k = 0; k < sizeof tex_img; k++)
            tex_img[k] = (GLubyte)(rnd(0, 1) < 0.5 ? 0 : 255);
    }
    /* no blending and no alpha test: untextured (exact in RGB), a second texture in a frame is counted */
    tex_setup();
    GLuint names[2];
    glGenTextures(2, names);
    for (int k = 0; k < 2; k++) {
        glBindTexture(GL_TEXTURE_2D, names[k]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 64, 32, 0, GL_ALPHA, GL_UNSIGNED_BYTE, tex_img);
    }
    glEnable(GL_TEXTURE_2D);
    static const double p0[2] = { 0, 0 }, a0[2] = { 64, 0 }, b0[2] = { 0, 32 }, s0[2] = { 0, 0 }, sa0[2] = { 1, 0 },
                        sb0[2] = { 0, 1 };
    glColor4ub(255, 255, 255, 255);
    tex_quad(p0, a0, b0, s0, sa0, sb0);
    CHECK(sgl_cur->st.ignored == 0, "opaque alpha texture counted as ignored");
    snap();
    CHECK(px(5, 5)[0] == 255 && px(40, 20)[0] == 255, "opaque alpha texture not drawn untextured");
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    tex_quad(p0, a0, b0, s0, sa0, sb0);
    CHECK(sgl_cur->st.ignored == 0, "first texture of the frame ignored");
    glBindTexture(GL_TEXTURE_2D, names[0]);
    tex_quad(p0, a0, b0, s0, sa0, sb0);
    CHECK(sgl_cur->st.ignored == 1, "second texture of a frame not counted (%u)", sgl_cur->st.ignored);
    /* SRC_ALPHA / ONE_MINUS_SRC_ALPHA with a depth write: textured (glyphs), counted as fallback; ONE /
     * ONE_MINUS_SRC_ALPHA: alpha 0 adds the color in GL, textured and counted as ignored */
    for (int k = 0; k < 2; k++) {
        tex_setup();
        glBindTexture(GL_TEXTURE_2D, names[0]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 64, 32, 0, GL_ALPHA, GL_UNSIGNED_BYTE, tex_img);
        glEnable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glBlendFunc(k ? GL_ONE : GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (!k) {
            glEnable(GL_DEPTH_TEST);
            glDepthMask(GL_TRUE);
        }
        unsigned fb0 = sgl_cur->st.fallback;
        tex_quad(p0, a0, b0, s0, sa0, sb0);
        unsigned textured = 0;
        for (size_t u = 0; u < sgl_cur->units; u += sgpu_units(&sgl_cur->list[u]))
            if (sgpu_op(&sgl_cur->list[u]) == SGPU_OP_TRAP && (sgl_cur->list[u + 1].w[0] & SGPU_TRAP_TEX))
                textured++;
        CHECK(textured > 0, "texture case %d drawn untextured", k);
        if (k)
            CHECK(sgl_cur->st.ignored == 1, "ONE / ONE_MINUS_SRC_ALPHA texture not counted (%u)", sgl_cur->st.ignored);
        else
            CHECK(sgl_cur->st.ignored == 0 && sgl_cur->st.fallback > fb0, "depth write with texture not counted");
    }
    glDeleteTextures(2, names);
    sgl_cur->tex_hw = 0;
    printf("q: G_TEXTURE: 5 quads x 2 formats, %u pixels against GL nearest\n", checked);
}

/* D1 n-bit stencil (8 bits): random rectangles with random GL stencil state against a CPU model of GL */
/* D2, G_PATTERN: an independent model of the patterns in window coordinates, coverage 0 .. 15 */
static unsigned pat_model(unsigned mode, int x, int y)
{
    static const int bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    unsigned type = mode & 7u, dir = (mode >> 3) & 3u, k = (mode >> 5) & 7u, w = (mode >> 8) & 31u;
    int inv = (mode >> 13) & 1, n = 1 << k, b = bayer[y & 3][x & 3];
#define MOD(v) ((((v) % n) + n) % n)
    int cov;
    switch (type) {
    case 1: cov = ((x >> k) + (y >> k)) & 1; break;
    case 2: cov = MOD(dir == 0 ? x : dir == 1 ? y : dir == 2 ? x + y : x - y) < (int)w; break;
    case 3: cov = MOD(x) < (int)w || MOD(y) < (int)w; break;
    case 4: cov = dir == 0 ? MOD(x + y) < (int)w : dir == 1 ? MOD(x - y) < (int)w
                                                              : (MOD(x + y) < (int)w || MOD(x - y) < (int)w); break;
    case 5: cov = MOD(x) < (int)w && MOD(y) < (int)w; break;
    case 6: cov = b < (int)w; break;
    default: {
        int g = x / n;
        g = g > 16 ? 16 : g;
        if (dir & 1) {
            int t = g > 15 ? 15 : g;
            return (unsigned)(inv ? 15 - t : t);
        }
        cov = b < g;
    }
    }
#undef MOD
    return (cov ^ inv) ? 15u : 0u;
}

static void pat_rect(int x0, int y0, int x1, int y1)
{
    GLfixed v[4][2] = { { x0 << 16, y0 << 16 }, { x1 << 16, y0 << 16 }, { x1 << 16, y1 << 16 }, { x0 << 16, y1 << 16 } };
    glVertexPointer(2, GL_FIXED, 0, v);
    glEnableClientState(GL_VERTEX_ARRAY);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

static void part_pattern(void)
{
    static const unsigned modes[] = {
        SGPU_PATTERN(SGPU_PATTERN_CHECKER, 0, 0, 0, 0), SGPU_PATTERN(SGPU_PATTERN_CHECKER, 0, 3, 0, 1),
        SGPU_PATTERN(SGPU_PATTERN_STRIPES, 0, 2, 1, 0), SGPU_PATTERN(SGPU_PATTERN_STRIPES, 1, 3, 3, 0),
        SGPU_PATTERN(SGPU_PATTERN_STRIPES, 2, 4, 5, 0), SGPU_PATTERN(SGPU_PATTERN_STRIPES, 3, 3, 2, 1),
        SGPU_PATTERN(SGPU_PATTERN_GRID, 0, 4, 1, 0), SGPU_PATTERN(SGPU_PATTERN_HATCH, 0, 3, 1, 0),
        SGPU_PATTERN(SGPU_PATTERN_HATCH, 1, 2, 1, 0), SGPU_PATTERN(SGPU_PATTERN_HATCH, 2, 3, 2, 0),
        SGPU_PATTERN(SGPU_PATTERN_DOTS, 0, 3, 2, 0), SGPU_PATTERN(SGPU_PATTERN_BAYER, 0, 0, 5, 0),
        SGPU_PATTERN(SGPU_PATTERN_BAYER, 0, 0, 16, 1), SGPU_PATTERN(SGPU_PATTERN_GRADIENT, 0, 4, 0, 0),
    };
    unsigned bad = 0, n = 0;
    for (unsigned m = 0; m < sizeof modes / sizeof *modes; m++) {
        flat_setup();
        sgl_cur->pat_hw = 1;
        glColor4ub(250, 120, 10, 255);
        sgpuPatternSGPU(modes[m]);
        pat_rect(8, 8, 200, 150);
        sgpuPatternSGPU(0);
        CHECK(sgl_cur->st.unsupported == 0 && sgl_cur->st.ignored == 0, "pattern %#x: unsupported %u ignored %u",
              modes[m], sgl_cur->st.unsupported, sgl_cur->st.ignored);
        snap();
        for (int y = 0; y < 160; y++)
            for (int x = 0; x < 210; x++) {
                int in = x >= 8 && x < 200 && y >= 8 && y < 150;
                int cov = in && pat_model(modes[m], x, y);
                const uint8_t *p = px(x, y);
                int ok = cov ? p[0] == 250 && p[1] == 120 && p[2] == 10 : p[0] == 0 && p[1] == 0 && p[2] == 0;
                if (!ok && bad++ < 4)
                    CHECK(0, "pattern %#x pixel (%d, %d): %d %d %d, model %d", modes[m], x, y, p[0], p[1], p[2], cov);
                n++;
            }
    }
    /* coverage gradient blended: source alpha A * t / 15 */
    {
        flat_setup();
        sgl_cur->pat_hw = 1, sgl_cur->blend_hw = 1;
        glClearColorx(fx(0.2), fx(0.3), fx(0.4), 65536);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4ub(250, 120, 10, 255);
        unsigned mode = SGPU_PATTERN(SGPU_PATTERN_GRADIENT, 1, 3, 0, 0), fb0 = sgl_cur->st.fallback;
        sgpuPatternSGPU(mode);
        pat_rect(0, 20, 160, 40);
        sgpuPatternSGPU(0);
        CHECK(sgl_cur->st.fallback == fb0, "gradient coverage: fallback %u", sgl_cur->st.fallback - fb0);
        snap();
        const double bg[3] = { 0.2, 0.3, 0.4 }, cs[3] = { 250 / 255.0, 120 / 255.0, 10 / 255.0 };
        for (int y = 20; y < 40; y++)
            for (int x = 0; x < 160; x++) {
                double as = pat_model(mode, x, y) / 15.0;
                for (int k = 0; k < 3; k++) {
                    int want = (int)lround((cs[k] * as + bg[k] * (1 - as)) * 255);
                    if (abs(want - px(x, y)[k]) > 1 && bad++ < 4)
                        CHECK(0, "gradient pixel (%d, %d) channel %d: %d, GL %d", x, y, k, px(x, y)[k], want);
                    n++;
                }
            }
        glDisable(GL_BLEND);
        sgl_cur->blend_hw = 0;
    }
    /* points and lines: drawn pixels only where the pattern covers, holes where it does not */
    for (int prim = 0; prim < 2; prim++) {
        flat_setup();
        sgl_cur->pat_hw = 1;
        glColor4ub(250, 120, 10, 255);
        unsigned mode = SGPU_PATTERN(SGPU_PATTERN_CHECKER, 0, 1, 0, 0);
        sgpuPatternSGPU(mode);
        GLfixed v[2][2] = { { fx(60.5), fx(100.5) }, { fx(180.5), fx(130.5) } };
        glVertexPointer(2, GL_FIXED, 0, v);
        glEnableClientState(GL_VERTEX_ARRAY);
        if (prim) {
            glLineWidthx(fx(6));
            glDrawArrays(GL_LINES, 0, 2);
        } else {
            glPointSizex(fx(24));
            glDrawArrays(GL_POINTS, 0, 2);
        }
        sgpuPatternSGPU(0);
        snap();
        unsigned drawn = 0, wrong = 0;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                if (px(x, y)[0] == 250) {
                    drawn++;
                    wrong += !pat_model(mode, x, y);
                }
        CHECK(wrong == 0 && drawn > 200, "pattern %s: %u drawn pixels, %u not covered by the pattern",
              prim ? "lines" : "points", drawn, wrong);
        bad += wrong;
        n += drawn;
    }
    /* a pattern replaces a texture (ignored); without G_PATTERN not masked (unsupported) */
    {
        tex_setup();
        sgl_cur->pat_hw = 1;
        static GLubyte one[4] = { 255, 255, 255, 255 };
        GLuint name;
        glGenTextures(1, &name);
        glBindTexture(GL_TEXTURE_2D, name);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 2, 2, 0, GL_ALPHA, GL_UNSIGNED_BYTE, one);
        glEnable(GL_TEXTURE_2D);
        sgpuPatternSGPU(SGPU_PATTERN(SGPU_PATTERN_CHECKER, 0, 0, 0, 0));
        pat_rect(8, 8, 40, 40);
        CHECK(sgl_cur->st.ignored == 1, "pattern + texture: ignored %u", sgl_cur->st.ignored);
        glDisable(GL_TEXTURE_2D);
        glDeleteTextures(1, &name);
        sgl_cur->pat_hw = 0;
        pat_rect(8, 8, 40, 40);
        CHECK(sgl_cur->st.unsupported == 1, "no G_PATTERN: unsupported %u", sgl_cur->st.unsupported);
        sgpuPatternSGPU(0x4000);
        CHECK(glGetError() == GL_INVALID_VALUE, "mode 0x4000 accepted");
        sgpuPatternSGPU(0);
        sgl_cur->tex_hw = 0;
    }
    CHECK(bad == 0, "pattern: %u wrong pixels", bad);
    printf("s: G_PATTERN: %u modes and a blended coverage gradient, %u pixels against the model\n",
           (unsigned)(sizeof modes / sizeof *modes), n);
}

static void part_stencil8(void)
{
    static const GLenum fn[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    static const GLenum ops[6] = { GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT };
    static uint8_t sten[W * H];
    static uint32_t col[W * H];
    unsigned frames = 40, bad = 0;
    for (unsigned f = 0; f < frames; f++) {
        flat_setup();
        sgl_cur->stencil_hw = 1, sgl_cur->stencil_bits = 8;
        GLint bits = 0;
        glGetIntegerv(GL_STENCIL_BITS, &bits);
        CHECK(bits == 8, "GL_STENCIL_BITS %d", bits);
        unsigned cv = (unsigned)lround(rnd(0, 255)), cw = f % 3 ? 0xFFu : (unsigned)lround(rnd(0, 255));
        if (f % 4 == 1 || f % 4 == 2)
            cv = f % 4 == 1 ? 254u : 1u, cw = 0xFFu;   /* INCR and DECR reach the limits */
        glClearStencil((GLint)cv);
        glStencilMask(cw);
        glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        for (unsigned i = 0; i < W * H; i++)
            sten[i] = (uint8_t)(cv & cw), col[i] = 0;
        glEnable(GL_STENCIL_TEST);
        glEnableClientState(GL_VERTEX_ARRAY);
        for (unsigned r = 0; r < 12; r++) {
            int x0 = (int)rnd(0, W - 8), y0 = (int)rnd(0, H - 8);
            int x1 = x0 + 8 + (int)rnd(0, W - 8 - x0), y1 = y0 + 8 + (int)rnd(0, H - 8 - y0);
            GLenum func = fn[(int)rnd(0, 8)];
            int ref = (int)rnd(-20, 280);
            unsigned vm = rnd(0, 1) < 0.5 ? 0xFFu : (unsigned)rnd(0, 256), wm = rnd(0, 1) < 0.5 ? 0xFFu : (unsigned)rnd(0, 256);
            GLenum sf = ops[(int)rnd(0, 6)], zf = ops[(int)rnd(0, 6)], zp = ops[(int)rnd(0, 6)];
            if (r < 4)
                func = GL_ALWAYS, zp = rnd(0, 1) < 0.5 ? GL_INCR : GL_DECR;   /* counts first */
            glStencilFunc(func, ref, vm);
            glStencilMask(wm);
            glStencilOp(sf, zf, zp);
            uint8_t c[3] = { (uint8_t)rnd(0, 256), (uint8_t)rnd(0, 256), (uint8_t)rnd(0, 256) };
            glColor4ub(c[0], c[1], c[2], 255);
            GLfixed v[4][2] = { { x0 << 16, y0 << 16 }, { x1 << 16, y0 << 16 }, { x1 << 16, y1 << 16 }, { x0 << 16, y1 << 16 } };
            glVertexPointer(2, GL_FIXED, 0, v);
            glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
            unsigned rr = ref < 0 ? 0u : ref > 255 ? 255u : (unsigned)ref;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) {
                    uint8_t *s0 = &sten[y * W + x];
                    unsigned a = rr & vm, b = *s0 & vm;
                    int pass = func == GL_NEVER ? 0 : func == GL_LESS ? a < b : func == GL_EQUAL ? a == b :
                               func == GL_LEQUAL ? a <= b : func == GL_GREATER ? a > b : func == GL_NOTEQUAL ? a != b :
                               func == GL_GEQUAL ? a >= b : 1;
                    GLenum op = pass ? zp : sf;   /* no depth test: depth passes */
                    unsigned o = *s0, n = o;
                    switch (op) {
                    case GL_ZERO: n = 0; break;
                    case GL_REPLACE: n = rr; break;
                    case GL_INCR: n = o < 255 ? o + 1 : 255; break;
                    case GL_DECR: n = o ? o - 1 : 0; break;
                    case GL_INVERT: n = ~o & 255u; break;
                    default: break;
                    }
                    *s0 = (uint8_t)((o & ~wm) | (n & wm));
                    if (pass)
                        col[y * W + x] = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | c[2];
                }
            (void)zf;
        }
        CHECK(sgl_cur->st.unsupported == 0, "frame %u: %u unsupported", f, sgl_cur->st.unsupported);
        snap();
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const uint8_t *p = px(x, y);
                uint32_t got = (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
                if (got != col[y * W + x] && bad++ < 4)
                    CHECK(0, "stencil8 frame %u pixel (%d, %d): %06x, GL %06x", f, x, y, got, col[y * W + x]);
            }
    }
    CHECK(bad == 0, "stencil8: %u wrong pixels", bad);
    /* more than 16 states in a frame: counted */
    flat_setup();
    sgl_cur->stencil_hw = 1, sgl_cur->stencil_bits = 8;
    glEnable(GL_STENCIL_TEST);
    glEnableClientState(GL_VERTEX_ARRAY);
    for (int k = 0; k < 17; k++) {
        glStencilFunc(GL_EQUAL, k, 0xFF);
        z_quad(0, 65536, 0, 0, 0);
    }
    CHECK(sgl_cur->st.unsupported > 0, "17 stencil states not counted");
    sgl_cur->stencil_bits = 1;
    printf("r: n-bit stencil: %u frames x 12 random rectangles against GL (8 bits)\n", frames);
}

static void part_z(void)
{
    /* each depth function of G_ZFUNC: a quad at the eye depth 0, then one near, equal or far */
    static const GLenum fn[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    int had = sgl_cur->zfunc, n = 0;
    for (int hw = 0; hw < 2; hw++)
        for (unsigned f = 0; f < 8; f++)
            for (int k = -1; k <= 1; k++)            /* near (less), equal, far (greater) */
                for (int mask = 0; mask < 2; mask++) {
                    if (!hw && f > 1)
                        continue;                    /* without the option the other functions are not exact */
                    flat_setup();
                    sgl_cur->zfunc = hw;   /* fresh() binds the context again */
                    glEnable(GL_DEPTH_TEST);
                    glEnableClientState(GL_VERTEX_ARRAY);
                    glDepthMask(GL_TRUE);
                    glDepthFunc(GL_LESS);
                    z_quad(0, 65536, 0, 0, 0);
                    glDepthFunc(fn[f]);
                    glDepthMask(mask ? GL_TRUE : GL_FALSE);
                    z_quad(-k * 32768, 0, 65536, 0, f == 2 || f == 5);   /* k < 0: nearer */
                    int pass = fn[f] == GL_NEVER ? 0 : fn[f] == GL_LESS ? k < 0 : fn[f] == GL_EQUAL ? k == 0
                             : fn[f] == GL_LEQUAL ? k <= 0 : fn[f] == GL_GREATER ? k > 0 : fn[f] == GL_NOTEQUAL ? k != 0
                             : fn[f] == GL_GEQUAL ? k >= 0 : 1;
                    /* a third quad between the two shows the Z that was written */
                    glDepthMask(GL_TRUE);
                    glDepthFunc(GL_LESS);
                    z_quad(-k * 16384, 0, 0, 65536, 0);
                    int zv = pass && mask ? 2 * k : 0;             /* in steps of 16384, larger: farther */
                    int blue = k < zv;                             /* the third quad is at the step k */
                    snap();
                    const uint8_t *p = px(100, 120);
                    CHECK(p[2] == (blue ? 255 : 0) && p[1] == (pass && !blue ? 255 : 0) && p[0] == (!pass && !blue ? 255 : 0),
                          "zfunc %d func %x depth %d mask %d: pixel %d %d %d", hw, fn[f], k, mask, p[0], p[1], p[2]);
                    n++;
                }
    sgl_cur->zfunc = had;
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    printf("l: depth functions done (%d cases)\n", n);
}

/* ----------------------------------------------------------------- i: light */

struct dlight {
    double pos[4], amb[3], dif[3], spec[3], sdir[3], sexp, scut, k[3];
};

static void norm(double v[3])
{
    double l = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 0)
        v[0] /= l, v[1] /= l, v[2] /= l;
}

/* GL light equation (2.12.1), eye space, one light, the normal n (unit, eye), the vertex V (eye) */
static void dlit(const struct dlight *L, const double n[3], const double V[3], const double ma[3], const double md[3],
                 const double ms[3], double shin, const double lma[3], double out[3])
{
    double Lv[3], att = 1, spot = 1;
    if (L->pos[3] == 0) {
        memcpy(Lv, L->pos, sizeof Lv);
        norm(Lv);
    } else {
        double d[3] = { L->pos[0] / L->pos[3] - V[0], L->pos[1] / L->pos[3] - V[1], L->pos[2] / L->pos[3] - V[2] };
        double dist = sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        memcpy(Lv, d, sizeof Lv);
        norm(Lv);
        att = 1.0 / (L->k[0] + L->k[1] * dist + L->k[2] * dist * dist);
    }
    if (L->scut != 180) {
        double sd[3] = { L->sdir[0], L->sdir[1], L->sdir[2] };
        norm(sd);
        double ca = -(Lv[0] * sd[0] + Lv[1] * sd[1] + Lv[2] * sd[2]);
        spot = ca < cos(L->scut * M_PI / 180) ? 0 : pow(ca, L->sexp);
    }
    double nd = n[0] * Lv[0] + n[1] * Lv[1] + n[2] * Lv[2];
    nd = nd < 0 ? 0 : nd;
    double h[3] = { Lv[0], Lv[1], Lv[2] + 1 };
    norm(h);
    double nh = n[0] * h[0] + n[1] * h[1] + n[2] * h[2];
    double sp = nd > 0 ? (nh > 0 ? pow(nh, shin) : (shin == 0 ? 1 : 0)) : 0;
    for (int c = 0; c < 3; c++) {
        double v = ma[c] * lma[c] + att * spot * (ma[c] * L->amb[c] + nd * md[c] * L->dif[c] + sp * ms[c] * L->spec[c]);
        out[c] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
}

static void part_i(void)
{
    int maxd[2] = { 0, 0 }, cnt[2] = { 0, 0 };
    static const GLfixed q[4][3] = { { 0, 0, 0 }, { W << 16, 0, 0 }, { W << 16, H << 16, 0 }, { 0, H << 16, 0 } };
    for (int t = 0; t < 400; t++) {
        flat_setup();
        int kind = t % 4;   /* 0, 1: directional diffuse (hardware model); 2: specular; 3: positional / spot */
        struct dlight L;
        memset(&L, 0, sizeof L);
        double n[3] = { rnd(-1, 1), rnd(-1, 1), rnd(0.2, 1) };
        norm(n);
        L.pos[0] = rnd(-1, 1), L.pos[1] = rnd(-1, 1), L.pos[2] = rnd(0.1, 1), L.pos[3] = 0;
        if (kind == 3)
            L.pos[0] *= 300, L.pos[1] *= 300, L.pos[2] = 50, L.pos[3] = 1;
        for (int c = 0; c < 3; c++)
            L.amb[c] = rnd(0, 0.3), L.dif[c] = rnd(0.3, 1), L.spec[c] = kind >= 2 ? rnd(0, 1) : 0;
        L.scut = 180, L.k[0] = 1;
        if (kind == 3) {
            L.k[1] = rnd(0, 0.01);
            if (t % 8 == 3)
                L.scut = 60, L.sexp = rnd(0, 8), L.sdir[0] = -L.pos[0], L.sdir[1] = -L.pos[1], L.sdir[2] = -50;
        }
        double ma[3], md[3], ms[3], lma[3] = { 0.2, 0.2, 0.2 }, shin = kind >= 2 ? rnd(0, 64) : 0;
        for (int c = 0; c < 3; c++)
            ma[c] = rnd(0, 1), md[c] = rnd(0, 1), ms[c] = kind >= 2 ? rnd(0, 1) : 0;
        GLfixed f[4];
        /* quantize the values as the driver does (GLfixed) */
#define QV(a, k) (f[k] = fx(a[k]), a[k] = f[k] / 65536.0)
        for (int c = 0; c < 3; c++) {
            QV(ma, c), QV(md, c), QV(ms, c), QV(L.amb, c), QV(L.dif, c), QV(L.spec, c);
        }
        GLfixed ga[4] = { fx(ma[0]), fx(ma[1]), fx(ma[2]), 65536 }, gd[4] = { fx(md[0]), fx(md[1]), fx(md[2]), 65536 };
        GLfixed gs[4] = { fx(ms[0]), fx(ms[1]), fx(ms[2]), 65536 };
        glMaterialxv(GL_FRONT_AND_BACK, GL_AMBIENT, ga);
        glMaterialxv(GL_FRONT_AND_BACK, GL_DIFFUSE, gd);
        glMaterialxv(GL_FRONT_AND_BACK, GL_SPECULAR, gs);
        glMaterialx(GL_FRONT_AND_BACK, GL_SHININESS, fx(shin));
        shin = fx(shin) / 65536.0;
        GLfixed la[4] = { fx(L.amb[0]), fx(L.amb[1]), fx(L.amb[2]), 65536 };
        GLfixed ld[4] = { fx(L.dif[0]), fx(L.dif[1]), fx(L.dif[2]), 65536 };
        GLfixed ls[4] = { fx(L.spec[0]), fx(L.spec[1]), fx(L.spec[2]), 65536 };
        GLfixed lp[4] = { fx(L.pos[0]), fx(L.pos[1]), fx(L.pos[2]), fx(L.pos[3]) };
        for (int c = 0; c < 4; c++)
            L.pos[c] = lp[c] / 65536.0;
        /* the light position in eye coordinates: set it with the identity modelview */
        glLightxv(GL_LIGHT0, GL_AMBIENT, la);
        glLightxv(GL_LIGHT0, GL_DIFFUSE, ld);
        glLightxv(GL_LIGHT0, GL_SPECULAR, ls);
        glLightxv(GL_LIGHT0, GL_POSITION, lp);
        if (kind == 3) {
            glLightx(GL_LIGHT0, GL_LINEAR_ATTENUATION, fx(L.k[1]));
            L.k[1] = fx(L.k[1]) / 65536.0;
            if (L.scut != 180) {
                GLfixed sd[3] = { fx(L.sdir[0]), fx(L.sdir[1]), fx(L.sdir[2]) };
                glLightxv(GL_LIGHT0, GL_SPOT_DIRECTION, sd);
                glLightx(GL_LIGHT0, GL_SPOT_CUTOFF, fx(L.scut));
                glLightx(GL_LIGHT0, GL_SPOT_EXPONENT, fx(L.sexp));
                for (int c = 0; c < 3; c++)
                    L.sdir[c] = sd[c] / 65536.0;
                L.sexp = fx(L.sexp) / 65536.0;
            }
        }
        glEnable(GL_LIGHTING);
        glEnable(GL_LIGHT0);
        glEnable(GL_NORMALIZE);
        GLfixed gn[3] = { fx(n[0]), fx(n[1]), fx(n[2]) };
        glNormal3x(gn[0], gn[1], gn[2]);
        n[0] = gn[0] / 65536.0, n[1] = gn[1] / 65536.0, n[2] = gn[2] / 65536.0;
        norm(n);
        glVertexPointer(3, GL_FIXED, 0, q);
        glEnableClientState(GL_VERTEX_ARRAY);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
        int hw = sgl_cur->light_hw;
        snap();
        /* the provoking vertex of triangle 1 of the fan is vertex 3: (0, H, 0) in eye coordinates (identity) */
        double V[3] = { 0, H, 0 }, out[3];
        dlit(&L, n, V, ma, md, ms, shin, lma, out);
        const uint8_t *p = px(W / 2 - 20, H / 2 + 20);   /* in triangle 1 (0, 2, 3) */
        for (int c = 0; c < 3; c++) {
            int e = (int)lround(out[c] * 255), d = abs(e - p[c]);
            maxd[hw] = d > maxd[hw] ? d : maxd[hw];
            CHECK(d <= 2, "light test %d (kind %d, %s model) channel %d: %d, GL %d", t, kind, hw ? "hardware" : "CPU",
                  c, p[c], e);
        }
        cnt[hw]++;
        CHECK(hw == (kind <= 1), "test %d kind %d: hardware model %d", t, kind, hw);
    }
    printf("i: light: hardware model %d tests max difference %d, CPU model %d tests max difference %d (GL formula)\n",
           cnt[1], maxd[1], cnt[0], maxd[0]);
}

/* ------------------------------------------------------------------- j: clip */

static void part_j(void)
{
    /* a large mesh on a plane through the near plane and over the guard band; additive blend: each pixel 16 */
    const int N = 24;
    static GLfixed v[25 * 25][3];
    static GLushort ix[24 * 24 * 6];
    unsigned holes_all = 0, doubles_all = 0, pix_all = 0, clipped_all = 0;
    for (int t = 0; t < 40; t++) {
        fresh();
        glMatrixMode(GL_PROJECTION);
        glFrustumx(-65536, 65536, -65536, 65536, 65536, 100 << 16);
        glMatrixMode(GL_MODELVIEW);
        glClearColorx(0, 0, 0, 65536);
        glClear(GL_COLOR_BUFFER_BIT);
        /* plane: y = a + b z + c x, in eye space; the mesh covers x, z in [-60, 60] x [-60, 10] */
        double a = rnd(-3, -0.5), b = rnd(-0.3, 0.3), c = rnd(-0.3, 0.3), sx = rnd(80, 300), z0 = rnd(2, 20);
        for (int i = 0; i <= N; i++)
            for (int j = 0; j <= N; j++) {
                double x = -sx + 2 * sx * j / N + rnd(-1, 1) * (j && j < N), z = z0 - 80.0 * i / N;
                v[i * (N + 1) + j][0] = fx(x);
                v[i * (N + 1) + j][1] = fx(a + b * z + c * x);
                v[i * (N + 1) + j][2] = fx(z);
            }
        int k = 0;
        for (int i = 0; i < N; i++)
            for (int j = 0; j < N; j++) {
                GLushort p = (GLushort)(i * (N + 1) + j), q = (GLushort)(p + N + 1);
                ix[k++] = p, ix[k++] = (GLushort)(p + 1), ix[k++] = q;
                ix[k++] = (GLushort)(p + 1), ix[k++] = (GLushort)(q + 1), ix[k++] = q;
            }
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        glColor4ub(16, 16, 16, 255);
        glVertexPointer(3, GL_FIXED, 0, v);
        glEnableClientState(GL_VERTEX_ARRAY);
        glDrawElements(GL_TRIANGLES, k, GL_UNSIGNED_SHORT, ix);
        clipped_all += sgl_cur->st.clipped;
        snap();
        /* expected coverage of each pixel center: the ray of the pixel hits the plane at a point inside the mesh and
         * between near and far; pixels within 1.5 pixels of the border of this region are not checked */
        for (int y = 0; y < H; y++)
            for (int xx = 0; xx < W; xx++) {
                int inside = 1, border = 0;
                for (int dy = -1; dy <= 1 && !border; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        double wx = (xx + 0.5 + 1.5 * dx) / W * 2 - 1, wy = (y + 0.5 + 1.5 * dy) / H * 2 - 1;
                        /* ray (wx s, wy s, -s), s > 0: wy s = a + b (-s) + c wx s -> s = a / (wy + b - c wx) */
                        double den = wy + b - c * wx, s = den != 0 ? a / den : -1;
                        double X = wx * s, Z = -s;
                        int in = s >= 1 && s <= 100 && X > -sx + 1 && X < sx - 1 && Z < z0 && Z > z0 - 80;
                        if (dx == 0 && dy == 0)
                            inside = in;
                        else if (in != inside)
                            border = 1;
                    }
                const uint8_t *p = px(xx, y);
                if (p[0] > 16)
                    doubles_all++;
                if (!border && inside) {
                    pix_all++;
                    if (p[0] != 16)
                        holes_all++;
                }
            }
    }
    CHECK(clipped_all > 0, "no triangle through the clip");
    CHECK(doubles_all == 0, "double pixels: %u", doubles_all);
    CHECK(holes_all == 0, "holes inside: %u of %u", holes_all, pix_all);
    printf("j: clip: 40 meshes, %u clipped triangles, %u pixels inside checked, holes %u, double pixels %u\n",
           clipped_all, pix_all, holes_all, doubles_all);
}

/* -------------------------------------------------------------- k: CAPS */

static void scene_k(uint32_t caps)
{
    fresh();
    sgl_cur->caps = caps;
    glMatrixMode(GL_PROJECTION);
    glFrustumx(-65536, 65536, -65536, 65536, 65536, 50 << 16);
    glMatrixMode(GL_MODELVIEW);
    glClearColorx(0, 0, 0, 65536);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    static GLfixed v[16][3];
    static GLubyte col[16][4];
    uint64_t r = 12345;
    for (int k = 0; k < 16; k++) {
        r = r * 6364136223846793005ull + 1442695040888963407ull;
        v[k][0] = (GLfixed)((int32_t)(r >> 40) % (6 << 16));
        v[k][1] = (GLfixed)((int32_t)(r >> 20) % (6 << 16));
        v[k][2] = -(GLfixed)((3 << 16) + (int32_t)((r >> 8) & 0x7FFFF) * 8);
        col[k][0] = (GLubyte)(r >> 3), col[k][1] = (GLubyte)(r >> 13), col[k][2] = (GLubyte)(r >> 23);
        col[k][3] = 255;
    }
    glVertexPointer(3, GL_FIXED, 0, v);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDrawArrays(GL_TRIANGLES, 0, 15);
    /* a triangle through the near plane: the clip gives a polygon */
    static const GLfixed nv[3][3] = { { -(3 << 16), -(2 << 16), 2 << 16 }, { 3 << 16, -(2 << 16), -(6 << 16) },
                                      { 0, 3 << 16, -(6 << 16) } };
    glShadeModel(GL_FLAT);
    glVertexPointer(3, GL_FIXED, 0, nv);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    snap();
}

static void part_k(void)
{
    static uint8_t ref[W * H * 4];
    const uint32_t full = 0x0400081Fu;
    scene_k(full);
    memcpy(ref, img, sizeof ref);
    CHECK(sgl_cur->st.fallback == 0, "full CAPS: fall backs %u", sgl_cur->st.fallback);
    /* without TRI Z/G (bit 4): CPU setup of the planes, TRAP entries with S, Z, G; the same pixels */
    scene_k(full & ~SGPU_CAPS_TRI_ZG);
    CHECK(!memcmp(ref, img, sizeof ref) && sgl_cur->st.fallback > 0, "without TRI Z/G: image %s, fall backs %u",
          memcmp(ref, img, sizeof ref) ? "differs" : "same", sgl_cur->st.fallback);
    /* without the hardware setup: TRAP entries without S */
    scene_k(full & ~(SGPU_CAPS_HW_SETUP | SGPU_CAPS_TRI_ZG));
    CHECK(!memcmp(ref, img, sizeof ref), "without HW_SETUP: image %s", memcmp(ref, img, sizeof ref) ? "differs" : "same");
    /* A clipped flat triangle stays a fan even with the legacy CAPS bits. */
    scene_k(full | SGPU_CAPS_HW_POLY | SGPU_CAPS_POLY_Z);
    CHECK(!memcmp(ref, img, sizeof ref), "legacy polygon CAPS must not change the image");
    /* CPU scanline fallback retains depth and smooth color without a framebuffer. */
    static struct sgpu_entry sorted[4096], rows[W * H + 1];
    static uint32_t expected[W * H], actual[W * H];
    size_t units = sgpu_list_build(sorted, 4096, sgl_cur->list, sgl_cur->units);
    size_t runs = units ? sgpu_ref_scanline_list(sorted, units, W, H, full, rows, W * H + 1) : 0;
    CHECK(runs && sgpu_ref_render_caps(sorted, units, W, H, expected, full) >= 0 &&
          sgpu_ref_render_caps(rows, runs, W, H, actual, 0) >= 0 &&
          !memcmp(expected, actual, sizeof expected), "scanline CPU fallback differs from the reference");
    CHECK(units && !sgpu_ref_scanline_list(sorted, units, W, H, full, rows, 1),
          "scanline CPU fallback accepted an undersized list");
    /* without Gouraud: flat */
    scene_k(full & ~SGPU_CAPS_GOURAUD);
    CHECK(sgl_cur->st.fallback > 0, "without GOURAUD: fall backs %u", sgl_cur->st.fallback);
    /* without the Z buffer: painter's order */
    scene_k(full & ~SGPU_CAPS_ZBUFFER);
    CHECK(sgl_cur->st.fallback > 0, "without ZBUFFER: fall backs %u", sgl_cur->st.fallback);
    setenv("SGPU_STRICT", "1", 1);
    scene_k(full);
    unsetenv("SGPU_STRICT");
    glEnable(GL_TEXTURE_2D);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(!eglSwapBuffers(dpy, surf) && glGetError() == GL_NO_ERROR,
          "strict triangle profile did not reject a textured frame");
    eglGetError();
    printf("k: triangle setup and scanline software fallbacks done\n");
}

/* part t: point parameters (ES 1.1 section 3.3). The expected width comes from the GL formula in double, from the
 * values as passed: derived = clamp(size / sqrt(a + b d + c d^2)) on MIN .. MAX (den <= 0: infinite), then rounded to
 * whole pixels and limited to the aliased range 1 .. 64. flat_setup: eye coordinates are window coordinates, so the
 * eye distance of a point (x, y, 0) is sqrt(x^2 + y^2). */
static unsigned pp_ties;

static int pp_expect(double size, const double att[3], double lo, double hi, double d)
{
    const double den = att[0] + att[1] * d + att[2] * d * d;
    double v = den > 0 ? size / sqrt(den) : HUGE_VAL;
    v = v < lo ? lo : v > hi ? hi : v;
    if (v >= 64)
        return 64;
    pp_ties += fabs(v - floor(v) - 0.5) < 0.01;   /* the test avoids sizes near a rounding tie */
    const int w = (int)floor(v + 0.5);
    return w < 1 ? 1 : w;
}

/* the drawn pixels of the last snap: number and bounding box */
static unsigned pp_box(int *wx, int *wy)
{
    int x0 = W, y0 = H, x1 = -1, y1 = -1;
    unsigned n = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (px(x, y)[0]) {
                n++;
                x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
                y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
            }
    *wx = x1 - x0 + 1, *wy = y1 - y0 + 1;
    return n;
}

/* one point at (x, y) with size and the parameters (fixed, as passed to GL); 1 if its square is w x w */
static int pp_point(double x, double y, double size, const GLfixed att[3], GLfixed lo, GLfixed hi, int *got, int *want)
{
    flat_setup();
    glEnableClientState(GL_VERTEX_ARRAY);
    const GLfixed v[2] = { fx(x), fx(y) };
    glVertexPointer(2, GL_FIXED, 0, v);
    glPointSizex(fx(size));
    glPointParameterxv(GL_POINT_DISTANCE_ATTENUATION, att);
    glPointParameterx(GL_POINT_SIZE_MIN, lo);
    glPointParameterx(GL_POINT_SIZE_MAX, hi);
    glDrawArrays(GL_POINTS, 0, 1);
    snap();
    const double a[3] = { att[0] / 65536.0, att[1] / 65536.0, att[2] / 65536.0 };
    *want = pp_expect(fx(size) / 65536.0, a, lo / 65536.0, hi / 65536.0, sqrt(x * x + y * y));
    int wx, wy;
    unsigned n = pp_box(&wx, &wy);
    *got = wx;
    return glGetError() == GL_NO_ERROR && n == (unsigned)(*want * *want) && wx == *want && wy == *want;
}

static void part_point_param(void)
{
    /* the default state */
    fresh();
    GLfixed f[4] = { -7, -7, -7, -7 };
    GLint iv[4];
    glGetFixedv(GL_POINT_SIZE_MIN, f);
    CHECK(f[0] == 0, "default POINT_SIZE_MIN %d", f[0]);
    glGetFixedv(GL_POINT_SIZE_MAX, f);
    CHECK(f[0] == 64 << 16, "default POINT_SIZE_MAX %d", f[0]);
    glGetFixedv(GL_POINT_FADE_THRESHOLD_SIZE, f);
    CHECK(f[0] == 65536, "default POINT_FADE_THRESHOLD_SIZE %d", f[0]);
    glGetFixedv(GL_POINT_DISTANCE_ATTENUATION, f);
    CHECK(f[0] == 65536 && !f[1] && !f[2] && f[3] == -7, "default POINT_DISTANCE_ATTENUATION %d %d %d %d",
          f[0], f[1], f[2], f[3]);
    glGetIntegerv(GL_POINT_SIZE_MAX, iv);
    CHECK(iv[0] == 64, "default POINT_SIZE_MAX (integer) %d", iv[0]);
    glGetIntegerv(GL_POINT_DISTANCE_ATTENUATION, iv);
    CHECK(iv[0] == 1 && !iv[1] && !iv[2], "default attenuation (integer) %d %d %d", iv[0], iv[1], iv[2]);
#ifdef SGPUGL_FLOAT_API
    GLfloat fl[3];
    glGetFloatv(GL_POINT_SIZE_MAX, fl);
    CHECK(fl[0] == 64.0f, "default POINT_SIZE_MAX (float) %g", fl[0]);
    glGetFloatv(GL_POINT_FADE_THRESHOLD_SIZE, fl);
    CHECK(fl[0] == 1.0f, "default threshold (float) %g", fl[0]);
#endif
    CHECK(glGetError() == GL_NO_ERROR, "default queries");

    /* set and get; 0 is a valid size and threshold */
    const GLfixed att0[3] = { fx(0.5), fx(-0.25), fx(1.0 / 1024) };
    glPointParameterxv(GL_POINT_DISTANCE_ATTENUATION, att0);
    glPointParameterx(GL_POINT_SIZE_MIN, fx(2));
    glPointParameterx(GL_POINT_SIZE_MAX, fx(30.5));
    glPointParameterxv(GL_POINT_FADE_THRESHOLD_SIZE, (const GLfixed[]){ 0 });
    CHECK(glGetError() == GL_NO_ERROR && sgl_cur->st.ignored == 0, "valid point parameters: ignored %u",
          sgl_cur->st.ignored);
    /* invalid calls: an error and no change */
    glPointParameterx(GL_POINT_DISTANCE_ATTENUATION, 65536);
    CHECK(glGetError() == GL_INVALID_ENUM, "attenuation in glPointParameterx");
    glPointParameterx(GL_POINT_SIZE, 65536);
    CHECK(glGetError() == GL_INVALID_ENUM, "GL_POINT_SIZE in glPointParameterx");
    glPointParameterxv(GL_FOG_MODE, (const GLfixed[]){ 65536, 65536, 65536 });
    CHECK(glGetError() == GL_INVALID_ENUM, "GL_FOG_MODE in glPointParameterxv");
    glPointParameterx(GL_POINT_SIZE_MIN, -1);
    CHECK(glGetError() == GL_INVALID_VALUE, "negative POINT_SIZE_MIN");
    glPointParameterxv(GL_POINT_SIZE_MAX, (const GLfixed[]){ -65536 });
    CHECK(glGetError() == GL_INVALID_VALUE, "negative POINT_SIZE_MAX");
    glPointParameterx(GL_POINT_FADE_THRESHOLD_SIZE, -1);
    CHECK(glGetError() == GL_INVALID_VALUE, "negative threshold");
#ifdef SGPUGL_FLOAT_API
    glPointParameterf(GL_POINT_SIZE_MAX, -1e-7f);   /* rounds to 0 in 16.16, still negative */
    CHECK(glGetError() == GL_INVALID_VALUE, "small negative POINT_SIZE_MAX (float)");
    glPointParameterfv(GL_POINT_FADE_THRESHOLD_SIZE, (const GLfloat[]){ -2.0f });
    CHECK(glGetError() == GL_INVALID_VALUE, "negative threshold (float)");
    glPointParameterf(GL_POINT_DISTANCE_ATTENUATION, 1.0f);
    CHECK(glGetError() == GL_INVALID_ENUM, "attenuation in glPointParameterf");
#endif
    glGetFixedv(GL_POINT_DISTANCE_ATTENUATION, f);
    CHECK(f[0] == att0[0] && f[1] == att0[1] && f[2] == att0[2], "attenuation after errors %d %d %d", f[0], f[1], f[2]);
    glGetFixedv(GL_POINT_SIZE_MIN, f);
    CHECK(f[0] == fx(2), "POINT_SIZE_MIN after errors %d", f[0]);
    glGetFixedv(GL_POINT_SIZE_MAX, f);
    CHECK(f[0] == fx(30.5), "POINT_SIZE_MAX after errors %d", f[0]);
    glGetFixedv(GL_POINT_FADE_THRESHOLD_SIZE, f);
    CHECK(f[0] == 0, "threshold after errors %d", f[0]);
    glGetIntegerv(GL_POINT_SIZE_MAX, iv);
    CHECK(iv[0] == 31, "POINT_SIZE_MAX 30.5 (integer, rounded) %d", iv[0]);
#ifdef SGPUGL_FLOAT_API
    glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, (const GLfloat[]){ 0.0f, 0.5f, 0.25f });
    glGetFloatv(GL_POINT_DISTANCE_ATTENUATION, fl);
    CHECK(fl[0] == 0.0f && fl[1] == 0.5f && fl[2] == 0.25f, "attenuation (float) %g %g %g", fl[0], fl[1], fl[2]);
    glPointParameterf(GL_POINT_SIZE_MIN, 3.25f);
    glGetFloatv(GL_POINT_SIZE_MIN, fl);
    CHECK(fl[0] == 3.25f && glGetError() == GL_NO_ERROR, "POINT_SIZE_MIN (float) %g", fl[0]);
#endif

    /* the drawn size against the formula */
    const GLfixed def[3] = { 65536, 0, 0 }, quad[3] = { 0, 0, 64 }, lin[3] = { 65536, 4096, 0 },
                  big[3] = { 4096, 0, 0 }, zero[3] = { 0, 0, 0 }, neg[3] = { -65536, 0, 0 };
    const GLfixed max64 = 64 << 16;
    struct { double x, y, size; const GLfixed *att; GLfixed lo, hi; const char *what; } cs[] = {
        { 128, 128, 9, def, 0, max64, "default" },
        { 30, 40, 32, quad, 0, max64, "c d^2, d 50" },
        { 60, 80, 32, quad, 0, max64, "c d^2, d 100" },
        { 90, 120, 32, quad, 0, max64, "c d^2, d 150" },
        { 30, 40, 20, lin, 0, max64, "a + b d, d 50" },
        { 90, 120, 20, lin, 0, max64, "a + b d, d 150" },
        { 30, 40, 32, quad, 0, fx(12), "MAX clamp" },
        { 90, 120, 32, quad, fx(8), max64, "MIN clamp" },
        { 128, 128, 64, big, 0, max64, "64 clamp" },
        { 128, 128, 64, big, 0, fx(200), "64 clamp, MAX 200" },
        { 128, 128, 2, zero, 0, fx(10), "a + b d + c d^2 = 0" },
        { 128, 128, 2, neg, 0, fx(10), "a + b d + c d^2 < 0" },
        { 128, 128, 2, neg, 0, max64, "a + b d + c d^2 < 0, MAX 64" },
        { 128, 128, 1, def, fx(8), max64, "MIN clamp without attenuation" },
        { 128, 128, 20, def, 0, fx(6.25), "MAX clamp without attenuation" },
        { 128, 128, 70, def, 0, max64, "size 70 without attenuation" },
        { 128, 128, 0.3, def, 0, max64, "size 0.3 without attenuation" },
        { 128, 128, 2, zero, fx(20), fx(10), "a + b d + c d^2 = 0, MIN 20 > MAX 10" },
        { 90, 120, 32, quad, fx(20), fx(10), "c d^2, d 150, MIN 20 > MAX 10" },
        { 128, 128, 1, def, fx(20), fx(10), "MIN 20 > MAX 10 without attenuation" },
    };
    int w[sizeof cs / sizeof *cs];
    for (unsigned k = 0; k < sizeof cs / sizeof *cs; k++) {
        int want;
        CHECK(pp_point(cs[k].x, cs[k].y, cs[k].size, cs[k].att, cs[k].lo, cs[k].hi, &w[k], &want),
              "point %s: width %d, expected %d", cs[k].what, w[k], want);
    }
    CHECK(w[1] == 20 && w[2] == 10 && w[3] == 7 && w[4] == 10 && w[5] == 6 && w[6] == 12 && w[7] == 8 && w[8] == 64 &&
          w[10] == 10 && w[12] == 64 && w[13] == 8 && w[14] == 6 && w[15] == 64 && w[16] == 1 && w[17] == 10 &&
          w[18] == 20 && w[19] == 20,
          "point widths of the table");
    CHECK(w[1] > w[2] && w[2] > w[3], "the far point is smaller: %d %d %d", w[1], w[2], w[3]);
    /* perspective: a point at the object origin, moved by the modelview matrix (eye z and an off-axis x), against
     * the formula with the Euclidean eye distance */
    {
        const double tr[][3] = { { 0, 0, -2 }, { 0, 0, -4 }, { 0, 0, -8 }, { 3, 0, -4 }, { -2, 1.5, -6 } };
        int pw[5];
        for (int k = 0; k < 5; k++) {
            fresh();
            glClearColorx(0, 0, 0, 65536);
            glClear(GL_COLOR_BUFFER_BIT);
            glMatrixMode(GL_PROJECTION);
            glFrustumx(-65536, 65536, -65536, 65536, 65536, 100 << 16);
            glMatrixMode(GL_MODELVIEW);
            glTranslatex(fx(tr[k][0]), fx(tr[k][1]), fx(tr[k][2]));
            glEnableClientState(GL_VERTEX_ARRAY);
            const GLfixed v[3] = { 0, 0, 0 };
            glVertexPointer(3, GL_FIXED, 0, v);
            glPointSizex(fx(32));
            glPointParameterxv(GL_POINT_DISTANCE_ATTENUATION, (const GLfixed[]){ 0, 0, 65536 });
            glDrawArrays(GL_POINTS, 0, 1);
            snap();
            const double a[3] = { 0, 0, 1 };
            const double d = sqrt(tr[k][0] * tr[k][0] + tr[k][1] * tr[k][1] + tr[k][2] * tr[k][2]);
            const int want = pp_expect(32, a, 0, 64, d);
            int wx, wy;
            const unsigned n = pp_box(&wx, &wy);
            pw[k] = wx;
            CHECK(n == (unsigned)(want * want) && wx == want && wy == want,
                  "perspective point at (%g, %g, %g): %u pixels, %d x %d, expected %d", tr[k][0], tr[k][1], tr[k][2], n,
                  wx, wy, want);
        }
        /* 32 / d: 16, 8, 4; off the axis d = 5 gives 6 (|z| would give 8), d = 6.5 gives 5 */
        CHECK(pw[0] == 16 && pw[1] == 8 && pw[2] == 4 && pw[3] == 6 && pw[4] == 5, "perspective widths %d %d %d %d %d",
              pw[0], pw[1], pw[2], pw[3], pw[4]);
    }
#ifdef SGPUGL_FLOAT_API
    /* the float form gives the same size as case "c d^2, d 100" */
    {
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        const GLfixed v[2] = { fx(60), fx(80) };
        glVertexPointer(2, GL_FIXED, 0, v);
        glPointSize(32.0f);
        glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, (const GLfloat[]){ 0.0f, 0.0f, 1.0f / 1024 });
        glPointParameterf(GL_POINT_FADE_THRESHOLD_SIZE, 20.0f);   /* no effect on the size (no multisample) */
        glDrawArrays(GL_POINTS, 0, 1);
        snap();
        int wx, wy;
        unsigned n = pp_box(&wx, &wy);
        CHECK(n == 100 && wx == 10 && wy == 10, "float attenuation, threshold 20: %u pixels, %d x %d", n, wx, wy);
    }
#endif
    /* the defaults set again: the same pixels and entries as a new context */
    static uint8_t ref[W * H * 4];
    const GLfixed pts[][2] = { { fx(3), fx(5) }, { fx(40.5), fx(70.25) }, { fx(128), fx(128) }, { fx(250), fx(9) },
                               { fx(255.5), fx(200) }, { fx(-2), fx(100) } };
    unsigned entries[2];
    for (int pass = 0; pass < 2; pass++) {
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        glVertexPointer(2, GL_FIXED, 0, pts);
        if (pass) {
            glPointParameterxv(GL_POINT_DISTANCE_ATTENUATION, quad);
            glPointParameterx(GL_POINT_SIZE_MIN, fx(3));
            glPointParameterx(GL_POINT_SIZE_MAX, fx(9));
            glPointParameterxv(GL_POINT_DISTANCE_ATTENUATION, def);
            glPointParameterx(GL_POINT_SIZE_MIN, 0);
            glPointParameterx(GL_POINT_SIZE_MAX, max64);
        }
        const unsigned e0 = sgl_cur->st.entries;
        for (int s = 1; s <= 7; s += 3) {
            glPointSizex(fx(s + 0.4));
            glDrawArrays(GL_POINTS, 0, 6);
        }
        entries[pass] = sgl_cur->st.entries - e0;
        snap();
        if (!pass)
            memcpy(ref, img, sizeof ref);
    }
    CHECK(!memcmp(ref, img, sizeof ref) && entries[0] == entries[1] && entries[0] > 0,
          "defaults set again: image %s, entries %u %u", memcmp(ref, img, sizeof ref) ? "differs" : "same",
          entries[0], entries[1]);
    /* a draw call of 64 points 10 pixels right of the scissor box (the box test of stroke_box_out; the centers stay in
     * the view volume): attenuation makes them 32 pixels wide, each reaches 6 columns into the box */
    {
        flat_setup();
        glEnableClientState(GL_VERTEX_ARRAY);
        static GLfixed far[64][2];
        for (int i = 0; i < 64; i++)
            far[i][0] = fx(210), far[i][1] = fx(20 + 2 * i);
        glVertexPointer(2, GL_FIXED, 0, far);
        glScissor(0, 0, 200, H);
        glEnable(GL_SCISSOR_TEST);
        glPointParameterxv(GL_POINT_DISTANCE_ATTENUATION, (const GLfixed[]){ 64, 0, 0 });
        glDrawArrays(GL_POINTS, 0, 64);
        snap();
        int wx, wy;
        unsigned n = pp_box(&wx, &wy);
        CHECK(wx == 6 && px(194, 100)[0] && !px(193, 100)[0] && n == 6u * (32 + 2 * 63),
              "64 points beyond the scissor box: %u pixels, %d x %d", n, wx, wy);
    }
    CHECK(pp_ties == 0, "%u expected sizes near a rounding tie", pp_ties);
    printf("t: point parameters: defaults, errors, queries, %u sizes and 5 perspective points against the GL "
           "formula\n", (unsigned)(sizeof cs / sizeof *cs));
}

int main(int argc, char **argv)
{
    const char *only = argc > 1 ? argv[1] : NULL;
    setenv("SGPU_BACKEND", "ref", 1);
    setenv("SGPU_REF_OUT", "", 1);
    setenv("SGPU_REF_SIZE", "256x256", 1);
    setenv("SGPU_CAPS", "0x0400183f", 1);
    setenv("SGPU_CAPS2", "0xC0400000", 1);
    /* SGPU_CHECK_CAPS3: another CAPS3, for example 0x00040003 (SGPU_CAPS3_RASTER: TRI with raster fields) */
    const char *c3 = getenv("SGPU_CHECK_CAPS3");
    setenv("SGPU_CAPS3", c3 && *c3 ? c3 : "0x00000003", 1);
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint n;
    static const EGLint attr[] = { EGL_ALPHA_SIZE, 0, EGL_NONE };
    if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, attr, &cfg_rgb, 1, &n) || n < 1) {
        printf("FAIL: EGL\n");
        return 1;
    }
    surf = eglCreateWindowSurface(dpy, cfg_rgb, (EGLNativeWindowType)0, NULL);
    void (*parts[])(void) = { part_a, part_b, part_c, part_d, part_e, part_f, part_g, part_h, part_i, part_j, part_k, part_z,
                              part_effects, part_color_mask, part_logic_stencil, part_blend_full,
                              part_texture, part_stencil8, part_pattern, part_point_param };
    for (unsigned k = 0; k < sizeof parts / sizeof *parts; k++)
        if (!only || strchr(only, 'a' + (int)k))
            parts[k]();
    eglTerminate(dpy);
    printf("%s (%u checks, %u failures)\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
