/* -----------------------------------------------------------------------------
 * File       : sgpugl_xf_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Random scenes for the sgpuGL back end of the transform and
 *              light unit (G_HW_XFORM, gl_backend_hw.c). The program runs
 *              with the host back end hwsim: for each frame the job model
 *              (sgpu_xf_job) and the list sort with expansion
 *              (sgpu_list_sort_ix_ref) must give the sorted list of the
 *              software path, bit for bit. The draw calls have random
 *              state: matrices (also through the near plane and far out of
 *              the guard band), primitives, arrays and indices, normals,
 *              colors, lights (directional, two sides, color material),
 *              cull, blend, color mask, alpha test, depth, shading,
 *              viewport and scissor, order hint; with XF_RASTER set also
 *              logic op and stencil (SGPU_CAPS3_XF_RASTER; the result counts
 *              the draw calls of the unit for each raster field), with
 *              XF_FOG set also fog (SGPU_CAPS3_XF_FOG, with
 *              SGPU_CAPS3_XF_FOG_EXP also GL_EXP and GL_EXP2); with XF_EBO
 *              set the indices are in buffer objects that several draw
 *              calls use; with XF_OPAQUE set most draw calls are opaque
 *              with GL_LESS and depth write, with some other draw calls and
 *              clears between them (runs for the front to back order,
 *              SGPU_FRONT=2: compare the pictures of the dumps). SGPU_CAPS,
 *              SGPU_CAPS2 and SGPU_CAPS3 select the modelled bitstream (see
 *              gl_backend_hw.c).
 *
 *              With SGPU_BACKEND=hw and SGPU_XF_COMPARE=1 the frames go to
 *              the hardware; the back end prints the result of the compare
 *              and the exit code says nothing about it.
 *
 *              usage: sgpugl_xf_check [-n frames] [-d draws] [-s seed]
 *              Exit code 0 if all frames are equal and the unit got draw
 *              calls.
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gl_backend_hw.h"
#include "sgpugl.h"

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void)
{
    rs ^= rs << 13, rs ^= rs >> 7, rs ^= rs << 17;
    return (uint32_t)(rs >> 16);
}
static unsigned ri(unsigned n) { return n ? rnd() % n : 0; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() & 0xFFFFFF) / 16777216.0f; }
static int rp(unsigned pct) { return ri(100) < pct; }

#define MAXV 700
static float pos[MAXV * 4], nrm[MAXV * 3];
static GLfixed posx[MAXV * 4];
static int16_t poss[MAXV * 4], nrms[MAXV * 3];
static int8_t posb[MAXV * 4], nrmb[MAXV * 3];
static uint8_t col[MAXV * 4];
static uint16_t idx16[3 * MAXV];
static uint8_t idx8[3 * MAXV];

static const GLenum bsrc[] = { GL_ZERO, GL_ONE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_COLOR };
static const GLenum bdst[] = { GL_ZERO, GL_ONE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_COLOR };
static const GLenum afun[] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
static const GLenum dfun[] = { GL_LESS, GL_LESS, GL_LEQUAL, GL_ALWAYS, GL_NEVER, GL_GREATER };

static void state(int W, int H)
{
    /* viewport, scissor */
    if (rp(8)) {
        glViewport((GLint)ri(W / 4), (GLint)ri(H / 4), (GLsizei)(W / 2 + ri(W / 4)), (GLsizei)(H / 2 + ri(H / 4)));
    } else {
        glViewport(0, 0, W, H);
    }
    if (rp(5)) {
        glEnable(GL_SCISSOR_TEST);
        glScissor((GLint)ri(W / 3), (GLint)ri(H / 3), (GLsizei)(W / 2), (GLsizei)(H / 2));
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    sgpuHint(SGPU_ORDER_HINT, rp(5) ? SGPU_ORDER_DEPTH : SGPU_ORDER_AUTO);
    /* projection, modelview */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    float n = rf(0.3f, 3.0f), f = n + rf(5.0f, 300.0f), a = (float)W / (float)H;
    if (rp(10))
        glOrthof(-10 * a, 10 * a, -10, 10, -n, f);
    else
        glFrustumf(-n * 0.6f * a, n * 0.6f * a, -n * 0.6f, n * 0.6f, n, f);
    if (rp(10))
        glDepthRangef(rf(0, 0.5f), rf(0.5f, 1));
    else
        glDepthRangef(0, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    unsigned zc = ri(10);
    float dz = zc == 0 ? rf(0, n * 1.5f) : zc == 1 ? rf(f * 0.8f, f * 1.3f) : rf(n * 3, f * 0.7f);
    float sp = rp(10) ? 3.0f : 0.5f;
    glTranslatef(rf(-sp, sp) * dz, rf(-sp, sp) * dz * 0.6f, -dz);
    glRotatef(rf(0, 360), rf(-1, 1), rf(-1, 1), rf(-1, 1));
    if (rp(30)) {
        float s = rf(0.2f, 3.0f);
        glScalef(s, rp(20) ? s * rf(0.5f, 2) : s, s);
    }
    /* light */
    if (rp(60)) {
        glEnable(GL_LIGHTING);
        unsigned nl = rp(10) ? 1 + ri(8) : 1 + ri(3);
        for (unsigned i = 0; i < 8; i++) {
            if (i < nl) {
                glEnable(GL_LIGHT0 + i);
                float p[4] = { rf(-1, 1), rf(-1, 1), rf(0, 1), rp(getenv("XF_POS") ? 40 : 8) ? 1.0f : 0.0f };
                if (p[3] != 0)
                    p[0] *= rf(1, 10) * dz, p[1] *= rf(1, 10) * dz, p[2] = -dz * rf(-.3f, 1.5f);
                float d[4] = { rf(0, 1), rf(0, 1), rf(0, 1), 1 }, am[4] = { rf(0, 0.3f), rf(0, 0.3f), rf(0, 0.3f), 1 };
                glLightfv(GL_LIGHT0 + i, GL_POSITION, p);
                glLightfv(GL_LIGHT0 + i, GL_DIFFUSE, d);
                glLightfv(GL_LIGHT0 + i, GL_AMBIENT, am);
                float sp4[4] = { 0, 0, 0, 1 };
                if (rp(30))
                    sp4[0] = rf(0, 1), sp4[1] = rf(0, 1), sp4[2] = rf(0, 1);
                glLightfv(GL_LIGHT0 + i, GL_SPECULAR, sp4);
                if (p[3] != 0) {
                    float sd[3] = { rf(-1, 1), rf(-1, 1), rf(-1, 1) };
                    glLightf(GL_LIGHT0 + i, GL_CONSTANT_ATTENUATION, rp(10) ? 0.0f : rf(.2f, 2));
                    glLightf(GL_LIGHT0 + i, GL_LINEAR_ATTENUATION, rp(50) ? 0.0f : rf(0, .3f));
                    glLightf(GL_LIGHT0 + i, GL_QUADRATIC_ATTENUATION, rp(50) ? 0.0f : rf(0, .05f));
                    glLightfv(GL_LIGHT0 + i, GL_SPOT_DIRECTION, sd);
                    glLightf(GL_LIGHT0 + i, GL_SPOT_EXPONENT, rp(30) ? 0.0f : rf(0, 128));
                    glLightf(GL_LIGHT0 + i, GL_SPOT_CUTOFF, rp(40) ? rf(0, 90) : 180.0f);
                } else {
                    glLightf(GL_LIGHT0 + i, GL_SPOT_CUTOFF, rp(3) ? 30.0f : 180.0f);
                }
            } else {
                glDisable(GL_LIGHT0 + i);
            }
        }
        float ma[4] = { rf(0, 1), rf(0, 1), rf(0, 1), 1 }, md[4] = { rf(0, 1), rf(0, 1), rf(0, 1), rp(70) ? 1 : rf(0, 1) };
        float me[4] = { rp(20) ? rf(0, 0.3f) : 0, 0, rp(20) ? rf(0, 0.3f) : 0, 1 }, ms[4] = { 0, 0, 0, 1 };
        if (rp(40))
            ms[0] = rf(0, 1), ms[1] = rf(0, 1), ms[2] = rf(0, 1);
        glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, rp(15) ? 0.0f : rp(15) ? 128.0f : rf(0, 128));
        glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, ma);
        glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, md);
        glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, me);
        glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, ms);
        float lm[4] = { rf(0, 0.3f), rf(0, 0.3f), rf(0, 0.3f), 1 };
        glLightModelfv(GL_LIGHT_MODEL_AMBIENT, lm);
        glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, rp(30) ? 1.0f : 0.0f);
        if (rp(40))
            glEnable(GL_COLOR_MATERIAL);
        else
            glDisable(GL_COLOR_MATERIAL);
        if (rp(50))
            glEnable(GL_NORMALIZE);
        else
            glDisable(GL_NORMALIZE);
    } else {
        glDisable(GL_LIGHTING);
        glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, rp(20) ? 1.0f : 0.0f);
    }
    /* raster state */
    if (rp(50)) {
        glEnable(GL_CULL_FACE);
        glCullFace(rp(70) ? GL_BACK : rp(50) ? GL_FRONT : GL_FRONT_AND_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    glFrontFace(rp(70) ? GL_CCW : GL_CW);
    if (rp(30)) {
        glEnable(GL_BLEND);
        glBlendFunc(bsrc[ri(5)], bdst[ri(5)]);
    } else {
        glDisable(GL_BLEND);
    }
    unsigned cm = ri(20);
    glColorMask(cm != 0, cm != 0, cm != 0 && cm != 1, GL_TRUE);
    if (rp(15)) {
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(afun[ri(8)], rf(0, 1));
    } else {
        glDisable(GL_ALPHA_TEST);
    }
    if (rp(70)) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(dfun[ri(6)]);
    } else {
        glDisable(GL_DEPTH_TEST);
    }
    glDepthMask(rp(80) ? GL_TRUE : GL_FALSE);
    glShadeModel(rp(70) ? GL_SMOOTH : GL_FLAT);
    if (getenv("XF_FOG")) {
        /* fog (SGPU_CAPS3_XF_FOG): GL_LINEAR on the unit, EXP and EXP2 with SGPU_CAPS3_XF_FOG_EXP (else on the
         * CPU); density 0 is GL_LINEAR with f = 256 */
        if (rp(40)) {
            glEnable(GL_FOG);
            glFogf(GL_FOG_MODE, rp(40) ? GL_LINEAR : rp(50) ? GL_EXP : GL_EXP2);
            float s0 = rf(-2.0f, 20.0f);
            glFogf(GL_FOG_START, s0);
            glFogf(GL_FOG_END, rp(3) ? s0 : s0 + rf(0.5f, 200.0f));
            glFogf(GL_FOG_DENSITY, rp(5) ? 0.0f : rp(50) ? rf(0.01f, 0.5f) : rf(0.5f, 8.0f));
            const GLfloat fc[4] = { rf(0, 1), rf(0, 1), rf(0, 1), 1 };
            glFogfv(GL_FOG_COLOR, fc);
        } else {
            glDisable(GL_FOG);
        }
    }
    if (getenv("XF_RASTER")) {
        /* the raster fields of the unit (SGPU_CAPS3_XF_RASTER): logic op and stencil */
        static const GLenum lop[] = { GL_XOR, GL_OR, GL_AND_REVERSE, GL_INVERT, GL_COPY_INVERTED, GL_NAND };
        static const GLenum sop[] = { GL_KEEP, GL_ZERO, GL_REPLACE, GL_INVERT, GL_INCR, GL_DECR };
        if (rp(12)) {
            glEnable(GL_COLOR_LOGIC_OP);
            glLogicOp(lop[ri(6)]);
        } else {
            glDisable(GL_COLOR_LOGIC_OP);
        }
        if (rp(20)) {
            glEnable(GL_STENCIL_TEST);
            glStencilFunc(afun[ri(8)], (GLint)ri(4), 0xFFu);
            glStencilOp(sop[ri(6)], sop[ri(6)], sop[ri(6)]);
        } else {
            glDisable(GL_STENCIL_TEST);
        }
    }
}

/* XF_OPAQUE: draw calls that can change places (xf_front of gl_backend_hw.c), and clears inside the frame */
static void opaque(int W, int H)
{
    if (rp(3)) {
        glEnable(GL_SCISSOR_TEST);
        glScissor((GLint)ri((unsigned)W / 2u), (GLint)ri((unsigned)H / 2u), W / 3, H / 3);
        glDepthMask(GL_TRUE);
        glClear(rp(50) ? GL_DEPTH_BUFFER_BIT : GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
    } else if (rp(1)) {
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    if (rp(12))
        return;
    glDisable(GL_BLEND);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
}

/* XF_EBO: the indices in buffer objects, several draw calls with the same ones (the job has them once for each frame),
 * also with a part of them, after a change of the buffer, after a glClear that drops the job, and between draw calls
 * that fall back */
static void draw_ebo(GLenum mode, unsigned cnt, int bytes)
{
    static GLuint buf[3];
    static unsigned have[3], lim[3];   /* indices in the buffer, vertices they need */
    static int type8[3];
    const unsigned b = ri(3), sz = bytes ? 1u : 2u;
    unsigned top = 0;
    if (!buf[0])
        glGenBuffers(3, buf);
    for (unsigned k = 0; k < cnt; k++) {
        unsigned v = bytes ? idx8[k] : idx16[k];
        top = v > top ? v : top;
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf[b]);
    /* the content of an earlier draw call stays if the vertices of this one are enough for it */
    if (!have[b] || lim[b] > top || rp(50)) {
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(cnt * sz), bytes ? (const void *)idx8 : (const void *)idx16,
                     GL_STATIC_DRAW);
        have[b] = cnt, lim[b] = top, type8[b] = bytes;
    }
    glPushMatrix();
    for (unsigned i = 1 + ri(4); i; i--) {
        const unsigned s = type8[b] ? 1u : 2u, n = have[b];
        const unsigned at = n > 12 && rp(25) ? 3 * ri(n / 6) : 0;
        glDrawElements(mode, (GLsizei)(n - at), type8[b] ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT,
                       (const void *)(uintptr_t)(at * s));
        if (rp(40) && type8[b] == bytes && have[b] == cnt) {
            /* other indices at the same place: the first ones in the reverse order */
            const unsigned m = cnt < 60 ? cnt : 60;
            uint8_t t[120];
            for (unsigned k = 0; k < m; k++)
                memcpy(t + k * s, (bytes ? idx8 : (const uint8_t *)idx16) + (m - 1 - k) * s, s);
            glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr)(m * s), t);
        }
        if (rp(2))
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glTranslatef(rf(-2, 2), rf(-2, 2), rf(-2, 2));
    }
    glPopMatrix();
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
}

static void draw(void)
{
    unsigned nv = rp(5) ? 300 + ri(MAXV - 300) : 3 + ri(120);
    float sz = rf(0.3f, 6.0f), big = rp(3) ? 3e4f : 1.0f;
    int alpha_var = rp(15);
    uint8_t a0 = (uint8_t)(rp(60) ? 255 : ri(256));
    for (unsigned i = 0; i < nv; i++) {
        for (int k = 0; k < 3; k++)
            pos[4 * i + k] = rf(-sz, sz) * big;
        pos[4 * i + 3] = rp(2) ? 1.0f : rf(0.5f, 2);
        float nn[3] = { rf(-1, 1), rf(-1, 1), rf(-1, 1) };
        for (int k = 0; k < 3; k++) {
            nrm[3 * i + k] = nn[k];
            nrms[3 * i + k] = (int16_t)(nn[k] * 32000);
            nrmb[3 * i + k] = (int8_t)(nn[k] * 120);
        }
        for (int k = 0; k < 4; k++) {
            posx[4 * i + k] = (GLfixed)(pos[4 * i + k] * 65536.0f);
            poss[4 * i + k] = (int16_t)(pos[4 * i + k] > 32767 ? 32767 : pos[4 * i + k] < -32768 ? -32768 : pos[4 * i + k]);
            posb[4 * i + k] = (int8_t)(pos[4 * i + k] > 127 ? 127 : pos[4 * i + k] < -128 ? -128 : pos[4 * i + k]);
        }
        col[4 * i] = (uint8_t)rnd(), col[4 * i + 1] = (uint8_t)rnd(), col[4 * i + 2] = (uint8_t)rnd();
        col[4 * i + 3] = alpha_var ? (uint8_t)rnd() : a0;
    }
    /* vertex array */
    GLint size = rp(85) ? 3 : rp(50) ? 2 : 4;
    unsigned vt = ri(10);
    if (vt < 6)
        glVertexPointer(size, GL_FLOAT, 0, pos), glVertexPointer(size, GL_FLOAT, 16, pos);
    else if (vt < 8)
        glVertexPointer(size, GL_FIXED, 16, posx);
    else if (vt < 9)
        glVertexPointer(size, GL_SHORT, 8, poss);
    else
        glVertexPointer(size, GL_BYTE, 4, posb);
    glEnableClientState(GL_VERTEX_ARRAY);
    if (rp(70)) {
        unsigned t = ri(3);
        if (t == 0)
            glNormalPointer(GL_FLOAT, 0, nrm);
        else if (t == 1)
            glNormalPointer(GL_SHORT, 0, nrms);
        else
            glNormalPointer(GL_BYTE, 0, nrmb);
        glEnableClientState(GL_NORMAL_ARRAY);
    } else {
        glDisableClientState(GL_NORMAL_ARRAY);
        glNormal3f(rf(-1, 1), rf(-1, 1), rf(-1, 1));
    }
    if (rp(60)) {
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
        glEnableClientState(GL_COLOR_ARRAY);
    } else {
        glDisableClientState(GL_COLOR_ARRAY);
        glColor4f(rf(0, 1), rf(0, 1), rf(0, 1), (float)a0 / 255.0f);
    }
    GLenum mode = ri(3) == 0 ? GL_TRIANGLES : ri(2) ? GL_TRIANGLE_STRIP : GL_TRIANGLE_FAN;
    unsigned it = ri(3);
    if (it == 0) {
        unsigned first = ri(nv / 3 + 1), cnt = nv - first;
        if (cnt >= 3)
            glDrawArrays(mode, (GLint)first, (GLsizei)cnt);
    } else {
        unsigned lo = ri(nv / 2), span = nv - lo;
        if (it == 1 && lo + span > 256) {
            lo = lo > 255 ? 0 : lo;
            span = 256 - lo < span ? 256 - lo : span;
        }
        unsigned cnt = 3 + ri(3 * span);
        for (unsigned k = 0; k < cnt; k++) {
            unsigned v = lo + ri(span);
            idx16[k] = (uint16_t)v, idx8[k] = (uint8_t)v;
        }
        if (getenv("XF_EBO"))
            draw_ebo(mode, cnt, it == 1);
        else
            glDrawElements(mode, (GLsizei)cnt, it == 1 ? GL_UNSIGNED_BYTE : GL_UNSIGNED_SHORT,
                           it == 1 ? (const void *)idx8 : (const void *)idx16);
    }
}

int main(int argc, char *argv[])
{
    long frames = 200, draws = 30;
    int opt;
    while ((opt = getopt(argc, argv, "n:d:s:h")) != -1) {
        switch (opt) {
        case 'n': frames = atol(optarg); break;
        case 'd': draws = atol(optarg); break;
        case 's': rs = 88172645463325252ull ^ (uint64_t)strtoull(optarg, NULL, 0) * 0x9E3779B97F4A7C15ull; break;
        default:
            fprintf(stderr, "usage: %s [-n frames] [-d draws] [-s seed]\n", argv[0]);
            return opt == 'h' ? 0 : 1;
        }
    }
    setenv("SGPU_BACKEND", "hwsim", 0);
    const int hwsim = !strcmp(getenv("SGPU_BACKEND"), "hwsim");
    static const EGLint attr0[] = { EGL_RED_SIZE, 1, EGL_DEPTH_SIZE, 1, EGL_NONE };
    static const EGLint attr1[] = { EGL_RED_SIZE, 1, EGL_DEPTH_SIZE, 1, EGL_STENCIL_SIZE, 1, EGL_NONE };
    const EGLint *attr = getenv("XF_RASTER") ? attr1 : attr0;
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint n;
    EGLConfig cfg;
    if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, attr, &cfg, 1, &n) || n < 1)
        return 1;
    EGLSurface surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)0, NULL);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx))
        return 1;
    EGLint W, H;
    eglQuerySurface(dpy, surf, EGL_WIDTH, &W);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &H);
    for (long f = 0; f < frames; f++) {
        glViewport(0, 0, W, H);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.1f, 0.1f, 0.2f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | (getenv("XF_RASTER") ? GL_STENCIL_BUFFER_BIT : 0u));
        for (long d = 0; d < draws; d++) {
            state(W, H);
            if (getenv("XF_OPAQUE"))
                opaque(W, H);
            draw();
        }
        eglSwapBuffers(dpy, surf);
    }
    if (!hwsim) {   /* the compare of the back end (SGPU_XF_COMPARE=1) gives the result at the end */
        eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(dpy, ctx);
        eglDestroySurface(dpy, surf);
        eglTerminate(dpy);
        return 0;
    }
    unsigned r[5 + SGL_XF_FB_N];
    sgl_hwsim_result(r);
    static const char *nm[SGL_XF_FB_N] = { "view", "depth_order", "order", "light", "setup", "array",
                                           "size", "range", "alpha", "clip", "mem" };
    printf("sgpugl_xf_check: %u frames, %u equal, %u differ, %u tie frames, %u draw calls of the unit (of %ld)", r[0],
           r[1], r[2], r[4], r[3], frames * draws);
    for (int i = 0; i < SGL_XF_FB_N; i++)
        printf(", %s %u", nm[i], r[5 + i]);
    /* a frame with more units than the list buffer (4 MiB) is not submitted (as SORT_DROP of the back end sw) */
    printf(", too large %ld", frames - (long)r[0]);
    int ok = r[2] == 0 && r[1] + r[4] == r[0] && r[0] > 0 && r[3] > 0;
    unsigned rn[7];
    sgl_xf_raster_counts(rn);
    if (getenv("XF_FOG")) {
        printf(", fog %u (EXP/EXP2 %u)", rn[5], rn[6]);
        ok &= rn[5] > 0;
        /* SGPU_CAPS3_XF_FOG_EXP: GL_EXP and GL_EXP2 must reach the unit */
        const char *c3 = getenv("SGPU_CAPS3");
        if (c3 && (strtoul(c3, NULL, 0) & SGPU_CAPS3_XF_FOG_EXP))
            ok &= rn[6] > 0;
    }
    if (getenv("XF_RASTER")) {
        /* each raster field the scenes make must have reached the unit (not only the fall back) */
        static const char *rk[5] = { "preserve", "logic", "blend code", "stencil", "scissor" };
        printf(", raster");
        for (int i = 0; i < 5; i++)
            printf(" %s %u", rk[i], rn[i]);
        ok &= rn[0] > 0 && rn[1] > 0 && rn[2] > 0 && rn[3] > 0;   /* scissor: view_clip falls back (FB_VIEW) */
    }
    printf("\n%s\n", ok ? "PASS" : "FAIL");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    return ok ? 0 : 1;
}
