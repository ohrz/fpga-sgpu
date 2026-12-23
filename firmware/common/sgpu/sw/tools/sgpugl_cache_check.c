/* -----------------------------------------------------------------------------
 * File       : sgpugl_cache_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-12-22
 * Description: The driver keeps the records of meshes over frames (clusters
 *              and batches of gl_backend_hw.c) and writes changing client
 *              arrays in one pass. This program changes the sources of
 *              these records in each way that OpenGL ES 1.1 has, at places
 *              where an old copy would be visible: buffer objects
 *              (glBufferData, glBufferSubData, a deleted name that is used
 *              again), client arrays at the same address, indices, ranges,
 *              formats and state, also between two draw calls of a frame,
 *              and more meshes than the driver keeps. The meshes are partly
 *              in front of the near plane, thus the driver cuts them into
 *              leaves. Each case runs with opaque draw calls (they can
 *              change places) and with blending (they keep their sequence).
 *
 *              Back end hwsim: each frame of the unit must have the sorted
 *              list of the software path, which reads all arrays again.
 *              With SGPU_BACKEND=hw SGPU_XF_COMPARE=1 the back end prints
 *              the result of the compare; the exit code says nothing then.
 *
 *              usage: sgpugl_cache_check [-v] [-c case]
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gl_backend_hw.h"
#include "sgpugl.h"

#define NU 48u
#define NV 24u
#define NVTX ((NU + 1u) * (NV + 1u))
#define NIDX (6u * NU * NV)

struct vtx {
    float p[3], n[3];
    uint8_t c[4];
};

static EGLDisplay dpy;
static EGLSurface surf;
static EGLint W, H;
static int blend, verbose;
static struct vtx mesh[NVTX], soup[NIDX];
static uint16_t ix[NIDX];

/* a sphere with waves; k: another form */
static void mesh_make(struct vtx *v, unsigned k)
{
    for (unsigned j = 0; j <= NV; j++)
        for (unsigned i = 0; i <= NU; i++, v++) {
            const float a = 6.2831853f * (float)i / NU, b = 3.1415927f * ((float)j / NV - .5f);
            const float r = 1.f + .15f * sinf(5.f * a + (float)k) * cosf(3.f * b + .7f * (float)k);
            v->n[0] = cosf(a) * cosf(b), v->n[1] = sinf(b), v->n[2] = sinf(a) * cosf(b);
            for (int q = 0; q < 3; q++)
                v->p[q] = r * v->n[q];
            v->c[0] = (uint8_t)(60u + 40u * k + 3u * i), v->c[1] = (uint8_t)(9u * j + 31u * k), v->c[2] = (uint8_t)(200u - 50u * k);
            v->c[3] = 255;
        }
}

static void index_make(uint16_t *x, int flip)
{
    for (unsigned j = 0; j < NV; j++)
        for (unsigned i = 0; i < NU; i++) {
            const uint16_t a = (uint16_t)(j * (NU + 1u) + i), b = (uint16_t)(a + 1u), c = (uint16_t)(a + NU + 1u), d = (uint16_t)(c + 1u);
            *x++ = a, *x++ = flip ? b : c, *x++ = flip ? c : b;
            *x++ = b, *x++ = flip ? d : c, *x++ = flip ? c : d;
        }
}

static void soup_make(unsigned k)
{
    static struct vtx m[NVTX];
    mesh_make(m, k);
    for (unsigned i = 0; i < NIDX; i++)
        soup[i] = m[ix[i]];
}

static void frame_begin(void)
{
    glClearColor(.1f, .1f, .2f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void frame_end(void) { eglSwapBuffers(dpy, surf); }

static void state_init(int bl)
{
    static const float pos[4] = { .4f, .7f, .6f, 0.f };
    blend = bl;
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    const float a = (float)W / (float)H;
    glFrustumf(-.5f * a, .5f * a, -.5f, .5f, 1.f, 60.f);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(bl ? GL_FALSE : GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_LIGHTING);
    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glShadeModel(GL_SMOOTH);
    if (bl)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glColor4f(1.f, 1.f, 1.f, 1.f);
}

/* through the near plane: the driver cuts the mesh. at 1: another place */
static void place(int at, float turn)
{
    glLoadIdentity();
    glTranslatef(at ? -1.1f : .7f, at ? .5f : -.2f, at ? -1.9f : -1.6f);
    glRotatef(turn, .3f, 1.f, .1f);
}

static void arrays(const void *base)
{
    const uint8_t *b = base;
    glVertexPointer(3, GL_FLOAT, sizeof(struct vtx), b);
    glNormalPointer(GL_FLOAT, sizeof(struct vtx), b + offsetof(struct vtx, n));
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct vtx), b + offsetof(struct vtx, c));
}

static GLuint vbo_make(const void *d, size_t n)
{
    GLuint b;
    glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)n, d, GL_STATIC_DRAW);
    return b;
}

static GLuint ebo_make(const void *d, size_t n)
{
    GLuint b;
    glGenBuffers(1, &b);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)n, d, GL_STATIC_DRAW);
    return b;
}

static void draw_ix(const void *p, unsigned n) { glDrawElements(GL_TRIANGLES, (GLsizei)n, GL_UNSIGNED_SHORT, p); }

#define WARM 5u    /* the third use has clusters, the fourth one reads the records that stay */
#define TURN(f) (11.f * (float)(f))

/* the usual frame: one mesh from the bound buffers */
static void one(unsigned f, unsigned n)
{
    frame_begin();
    place(0, TURN(f));
    draw_ix(NULL, n);
    frame_end();
}

static GLuint vb, eb;
static void begin_vbo(void)
{
    mesh_make(mesh, 0);
    index_make(ix, 0);
    vb = vbo_make(mesh, sizeof mesh);
    eb = ebo_make(ix, sizeof ix);
    arrays(NULL);
    for (unsigned f = 0; f < WARM; f++)
        one(f, NIDX);
}

static void end_vbo(void)
{
    glDeleteBuffers(1, &vb);
    glDeleteBuffers(1, &eb);
}

static void c_subdata(void)
{
    begin_vbo();
    for (unsigned k = 1; k < 4; k++) {   /* one part, then all, then only the colors */
        if (k == 3)
            for (unsigned i = 0; i < NVTX; i++)
                mesh[i].c[0] ^= 0xFFu;
        else
            mesh_make(mesh, k);
        const unsigned n = k == 1 ? NVTX / 2u : NVTX;
        glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(n * sizeof *mesh), mesh);
        for (unsigned f = 0; f < WARM; f++)
            one(f, NIDX);
    }
    end_vbo();
}

static void c_one_vertex(void)
{
    begin_vbo();
    for (unsigned i = 0; i < NVTX; i += 97u) {   /* one vertex of the mesh moves out */
        struct vtx v = mesh[i];
        for (int q = 0; q < 3; q++)
            v.p[q] *= 1.6f;
        glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(i * sizeof v), sizeof v, &v);
        one(i, NIDX);
        one(i, NIDX);
        one(i, NIDX);
    }
    end_vbo();
}

static void c_bufferdata(void)
{
    begin_vbo();
    for (unsigned k = 1; k < 4; k++) {
        mesh_make(mesh, k);
        glBufferData(GL_ARRAY_BUFFER, sizeof mesh, mesh, GL_STATIC_DRAW);
        for (unsigned f = 0; f < WARM; f++)
            one(f, NIDX);
    }
    end_vbo();
}

/* one half of the mesh is far outside, then the other one: the old boxes would hide the wrong half */
static void c_half_moves(void)
{
    begin_vbo();
    for (unsigned k = 0; k < 4; k++) {
        mesh_make(mesh, k);
        for (unsigned i = 0; i < NVTX; i++)
            if ((i / (NU + 1u) <= NV / 2u) == (k & 1u))
                mesh[i].p[1] += 40.f;
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof mesh, mesh);
        for (unsigned f = 0; f < WARM; f++)
            one(f, NIDX);
    }
    end_vbo();
}

static void c_same_name(void)
{
    begin_vbo();
    for (unsigned k = 1; k < 4; k++) {
        const GLuint old = vb, olde = eb;
        glDeleteBuffers(1, &vb);
        glDeleteBuffers(1, &eb);
        mesh_make(mesh, k);
        index_make(ix, k == 2);
        vb = vbo_make(mesh, sizeof mesh);
        eb = ebo_make(ix, sizeof ix);
        if (vb != old && vb != olde)
            fprintf(stderr, "sgpugl_cache_check: the names are not used again: this case tests nothing\n"), exit(1);
        arrays(NULL);
        for (unsigned f = 0; f < WARM; f++)
            one(f, NIDX);
    }
    end_vbo();
}

static void c_indices(void)
{
    begin_vbo();
    for (unsigned k = 0; k < 4; k++) {
        index_make(ix, 0);
        if (k < 3)   /* a hole at another place */
            memset(ix + 6u * NU * (4u + 5u * k), 0, 12u * NU * sizeof *ix);
        if (k & 1u)
            glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof ix, ix);
        else
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof ix, ix, GL_STATIC_DRAW);
        for (unsigned f = 0; f < WARM; f++)
            one(f, NIDX);
    }
    end_vbo();
    /* client indices at the same address */
    index_make(ix, 0);
    vb = vbo_make(mesh, sizeof mesh);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    arrays(NULL);
    for (unsigned k = 0; k < 4; k++) {
        if (k)
            memset(ix + 6u * NU * (3u + 5u * k), 0, 6u * NU * sizeof *ix);
        for (unsigned f = 0; f < WARM; f++) {
            frame_begin();
            place(0, TURN(f));
            draw_ix(ix, NIDX);
            frame_end();
        }
    }
    glDeleteBuffers(1, &vb);
}

static void c_ranges(void)
{
    begin_vbo();
    for (unsigned f = 0; f < 4u * WARM; f++) {   /* other parts of the same buffers, with a turn of its own */
        const unsigned r0 = (f / 2u) % 5u, n = NIDX - 6u * NU * (r0 + f % 3u);
        frame_begin();
        place(0, TURN(f));
        draw_ix((const void *)(uintptr_t)(6u * NU * r0 * sizeof *ix), n);
        place(1, TURN(f));
        draw_ix(NULL, n);
        frame_end();
    }
    end_vbo();
    soup_make(0);
    vb = vbo_make(soup, sizeof soup);
    arrays(NULL);
    for (unsigned f = 0; f < 4u * WARM; f++) {
        const unsigned first = 3u * 40u * ((f / 3u) % 4u);
        frame_begin();
        place(0, TURN(f));
        glDrawArrays(GL_TRIANGLES, (GLint)first, (GLsizei)(NIDX - first));
        frame_end();
    }
    glDeleteBuffers(1, &vb);
}

static void c_pointers(void)
{
    /* the same buffer: another offset, another stride, colors from another place */
    static struct vtx two[2u * NVTX];
    mesh_make(two, 0);
    mesh_make(two + NVTX, 2);
    index_make(ix, 0);
    vb = vbo_make(two, sizeof two);
    eb = ebo_make(ix, sizeof ix);
    for (unsigned f = 0; f < 6u * WARM; f++) {
        const unsigned k = f / WARM;
        arrays((const void *)(uintptr_t)(k == 1 || k == 4 ? sizeof mesh : 0u));
        if (k == 2)
            glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct vtx), (const void *)(uintptr_t)(sizeof mesh + offsetof(struct vtx, c)));
        if (k == 3)
            glVertexPointer(3, GL_FLOAT, 2 * sizeof(struct vtx), NULL);
        one(f, NIDX);
    }
    end_vbo();
}

static void c_state(void)
{
    begin_vbo();
    for (unsigned f = 0; f < 12u * WARM; f++) {
        const unsigned k = f / WARM;
        glCullFace(k == 1 ? GL_FRONT : GL_BACK);
        glFrontFace(k == 2 ? GL_CW : GL_CCW);
        if (k == 3)
            glDisable(GL_CULL_FACE);
        else
            glEnable(GL_CULL_FACE);
        if (k == 4 || k == 5)
            glEnable(GL_ALPHA_TEST), glAlphaFunc(GL_GREATER, k == 4 ? .5f : 1.f);
        else
            glDisable(GL_ALPHA_TEST);
        /* one color for the mesh, a new one in each second frame */
        if (k == 6 || k == 7 || k == 10)
            glDisableClientState(GL_COLOR_ARRAY), glColor4f(.3f + .1f * (float)(f / 2u % 4u), .5f, .9f, k == 7 ? .25f * (float)(f % 4u) : 1.f);
        else
            glEnableClientState(GL_COLOR_ARRAY);
        if (k == 7)
            glEnable(GL_ALPHA_TEST), glAlphaFunc(GL_GREATER, .3f);
        if (k >= 8 && k <= 10)
            glEnable(GL_LIGHTING), glEnableClientState(GL_NORMAL_ARRAY);
        else
            glDisable(GL_LIGHTING), glDisableClientState(GL_NORMAL_ARRAY);
        glShadeModel(k == 9 ? GL_FLAT : GL_SMOOTH);
        glDepthFunc(k == 11 ? GL_LEQUAL : GL_LESS);
        one(f, NIDX);
    }
    end_vbo();
}

static void c_view(void)
{
    begin_vbo();
    for (unsigned f = 0; f < 4u * WARM; f++) {
        if (f % WARM == 2)
            glViewport(0, 0, W - (EGLint)(8u * (f / WARM)), H);
        frame_begin();
        glLoadIdentity();   /* in and out of the view, and through the near plane */
        glTranslatef(3.4f * sinf(.7f * (float)f), .8f * cosf((float)f), -1.6f - 1.4f * cosf(.45f * (float)f));
        glRotatef(TURN(f), .2f, .5f, 1.f);
        draw_ix(NULL, NIDX);
        frame_end();
    }
    end_vbo();
}

static void c_two_in_frame(void)
{
    begin_vbo();
    for (unsigned f = 0; f < 4u * WARM; f++) {   /* a change between two draw calls of one frame */
        frame_begin();
        place(0, TURN(f));
        mesh_make(mesh, f % 3u);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof mesh, mesh);
        draw_ix(NULL, NIDX);
        place(1, TURN(f));
        draw_ix(NULL, NIDX);
        mesh_make(mesh, 3u + f % 2u);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof mesh, mesh);
        draw_ix(NULL, NIDX);
        frame_end();
    }
    end_vbo();
}

/* triangles without indices from client arrays; every: frames between two changes (at the same address) */
static void client(unsigned frames, unsigned every, int in_frame, int part)
{
    index_make(ix, 0);
    soup_make(0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    arrays(soup);
    for (unsigned f = 0; f < frames; f++) {
        if (f && f % every == 0) {
            if (part)   /* one triangle */
                for (unsigned i = 0; i < 3; i++)
                    for (int q = 0; q < 3; q++)
                        soup[3u * (37u * f % (NIDX / 3u)) + i].p[q] *= 1.7f;
            else
                soup_make(f / every);
        }
        frame_begin();
        glLoadIdentity();
        glTranslatef(.3f, -.3f, -2.1f);   /* most leaves are in the view */
        glRotatef(TURN(f), .3f, 1.f, .1f);
        glDrawArrays(GL_TRIANGLES, 0, NIDX);
        if (in_frame) {
            soup_make(f + 7u);
            place(1, TURN(f));
            glDrawArrays(GL_TRIANGLES, 0, NIDX);
            soup_make(f / every);
        }
        frame_end();
    }
}

static void c_client_each(void) { client(20, 1, 0, 0); }
static void c_client_in_frame(void) { client(20, 1, 1, 0); }
static void c_client_rare(void) { client(130, 42, 0, 0); }   /* the hashes start after 31 uses */
static void c_client_triangle(void) { client(130, 42, 0, 1); }
static void c_client_moves(void)
{
    static struct vtx *p[2];
    index_make(ix, 0);
    for (unsigned k = 0; k < 2; k++) {
        soup_make(k + 1u);
        p[k] = malloc(sizeof soup);
        memcpy(p[k], soup, sizeof soup);
    }
    for (unsigned f = 0; f < 90; f++) {   /* two arrays in turns, then other ranges of one */
        arrays(p[f < 45 ? f / 2u % 2u : 0u]);
        frame_begin();
        glLoadIdentity();
        glTranslatef(.3f, -.3f, -2.1f);
        glRotatef(TURN(f), .3f, 1.f, .1f);
        const unsigned first = f < 45 ? 0u : 96u * (f / 5u % 4u);
        glDrawArrays(GL_TRIANGLES, (GLint)first, (GLsizei)(NIDX - first));
        frame_end();
    }
    free(p[0]), free(p[1]);
}

/* more meshes than the driver keeps, each with its own buffers; some change */
static void c_many(void)
{
    enum { N = 40 };
    GLuint b[N];
    index_make(ix, 0);
    eb = ebo_make(ix, sizeof ix);
    for (unsigned i = 0; i < N; i++) {
        mesh_make(mesh, i % 5u);
        b[i] = vbo_make(mesh, sizeof mesh);
    }
    for (unsigned f = 0; f < 24; f++) {
        const unsigned n = f < 8 ? N : f < 16 ? 12u : 20u;   /* 16 meshes stay */
        frame_begin();
        for (unsigned i = 0; i < n; i++) {
            glBindBuffer(GL_ARRAY_BUFFER, b[i]);
            if (f % 4u == 3u && i % 5u == 2u) {
                mesh_make(mesh, i + f);
                glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof mesh, mesh);
            }
            arrays(NULL);
            glLoadIdentity();
            glTranslatef(1.6f - 3.2f * (float)(i % 2u), .8f - .4f * (float)(i % 5u), -1.7f - .2f * (float)(i % 6u));
            glRotatef(TURN(f + i) + 1.f, .3f, 1.f, .1f);
            draw_ix(NULL, NIDX - 6u * (i % 3u));   /* three meshes for the same indices */
        }
        frame_end();
    }
    glDeleteBuffers(N, b);
    glDeleteBuffers(1, &eb);
}

/* A triangle through the near plane with its last vertex on the right side of the view volume, less than a half of 1/16
 * pixel outside: the unit gives it to the clip of the driver (sgl_clip_case), which must class the vertex as the unit does. */
static void c_edge(void)
{
    mesh_make(mesh, 1);
    index_make(ix, 0);
    vb = vbo_make(mesh, sizeof mesh);
    eb = ebo_make(ix, sizeof ix);
    arrays(NULL);
    for (unsigned f = 0; f < 3; f++) {
        frame_begin();
        glLoadIdentity();
        glTranslatef(1.6f, .8f - .4f, -1.7f);
        glRotatef(TURN(11), .3f, 1.f, .1f);
        draw_ix(NULL, NIDX);
        frame_end();
    }
    end_vbo();
}

static const struct {
    const char *name;
    void (*f)(void);
} cases[] = {
    { "glBufferSubData", c_subdata },
    { "one vertex", c_one_vertex },
    { "glBufferData", c_bufferdata },
    { "half of the mesh moves", c_half_moves },
    { "deleted name again", c_same_name },
    { "indices", c_indices },
    { "ranges", c_ranges },
    { "pointers", c_pointers },
    { "state", c_state },
    { "view", c_view },
    { "change in a frame", c_two_in_frame },
    { "client, each frame", c_client_each },
    { "client, in a frame", c_client_in_frame },
    { "client, rare", c_client_rare },
    { "client, one triangle", c_client_triangle },
    { "client, other array", c_client_moves },
    { "many meshes", c_many },
    { "clip at the edge", c_edge },
};

int main(int argc, char *argv[])
{
    int opt, only = -1;
    while ((opt = getopt(argc, argv, "vc:h")) != -1) {
        switch (opt) {
        case 'v': verbose = 1; break;
        case 'c': only = atoi(optarg); break;
        default: fprintf(stderr, "usage: %s [-v] [-c case]\n", argv[0]); return opt == 'h' ? 0 : 1;
        }
    }
    setenv("SGPU_BACKEND", "hwsim", 0);
    const int hwsim = !strcmp(getenv("SGPU_BACKEND"), "hwsim");
    static const EGLint attr[] = { EGL_RED_SIZE, 1, EGL_DEPTH_SIZE, 1, EGL_NONE };
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint n;
    EGLConfig cfg;
    if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, attr, &cfg, 1, &n) || n < 1)
        return 1;
    surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)0, NULL);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx))
        return 1;
    eglQuerySurface(dpy, surf, EGL_WIDTH, &W);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &H);
    unsigned was[5 + SGL_XF_FB_N] = { 0 }, r[5 + SGL_XF_FB_N] = { 0 };
    int ok = 1;
    for (unsigned i = 0; i < 2u * sizeof cases / sizeof *cases; i++) {
        if (only >= 0 && i / 2u != (unsigned)only)
            continue;
        state_init((int)(i & 1u));
        cases[i / 2u].f();
        if (glGetError())
            ok = 0, fprintf(stderr, "sgpugl_cache_check: GL error in %s\n", cases[i / 2u].name);
        if (!hwsim)
            continue;
        sgl_hwsim_result(r);
        /* equal orders do not occur here, thus a frame with a tie is a fail too */
        const unsigned fr = r[0] - was[0], bad = r[2] - was[2] + r[4] - was[4], dr = r[3] - was[3];
        if (bad || !fr || !dr || verbose)
            printf("%-22s %-7s %4u frames, %3u differ, %4u draw calls of the unit\n", cases[i / 2u].name, i & 1u ? "blend" : "opaque",
                   fr, bad, dr);
        ok &= !bad && fr && dr;
        memcpy(was, r, sizeof was);
    }
    if (hwsim)
        printf("sgpugl_cache_check: %u frames, %u equal, %u draw calls of the unit\n%s\n", r[0], r[1], r[3], ok ? "PASS" : "FAIL");
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    return hwsim && !ok;
}
