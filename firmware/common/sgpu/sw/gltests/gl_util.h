/* Small helpers for the pure OpenGL ES 1.1 test scenes: vectors, a look-at matrix, triangle meshes, buffers. Only
 * <GLES/gl.h> and the C library. */
#ifndef GL_UTIL_H
#define GL_UTIL_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <GLES/gl.h>

#define U_PI 3.14159265358979323846f

typedef struct { float x, y, z; } v3;
static inline v3 V3(float x, float y, float z) { v3 r = { x, y, z }; return r; }
static inline v3 vadd(v3 a, v3 b) { return V3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline v3 vsub(v3 a, v3 b) { return V3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline v3 vmul(v3 a, float s) { return V3(a.x * s, a.y * s, a.z * s); }
static inline float vdot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline v3 vcross(v3 a, v3 b) { return V3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline v3 vunit(v3 a) { float l = sqrtf(vdot(a, a)); return l > 1e-9f ? vmul(a, 1.f / l) : a; }
static inline float u_clamp(float x, float a, float b) { return x < a ? a : (x > b ? b : x); }

/* deterministic random numbers */
static inline float u_rnd(uint32_t *s)
{
    *s = *s * 1664525u + 1013904223u;
    return (float)(*s >> 8) / 16777216.f;
}

/* the camera: eye looks at the point at (up is +y); the projection with the vertical field of view in degrees */
static inline void u_camera(v3 eye, v3 at, float fovy, float znear, float zfar, int w, int h)
{
    float t = znear * tanf(fovy * U_PI / 360.f), r = t * (float)w / (float)(h > 0 ? h : 1);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustumf(-r, r, -t, t, znear, zfar);
    glMatrixMode(GL_MODELVIEW);
    v3 f = vunit(vsub(at, eye)), s = vunit(vcross(f, V3(0, 1, 0))), u = vcross(s, f);
    float m[16] = { s.x, u.x, -f.x, 0, s.y, u.y, -f.y, 0, s.z, u.z, -f.z, 0, -vdot(s, eye), -vdot(u, eye), vdot(f, eye), 1 };
    glLoadMatrixf(m);
}

/* a mesh with positions and normals; indices of 16 bits (at most 65535 vertices) */
struct vtx { float p[3], n[3]; };
struct mesh { struct vtx *v; uint16_t *ix; unsigned nv, ni, cv, ci; };

static inline unsigned m_vertex(struct mesh *m, v3 p, v3 n)
{
    if (m->nv == m->cv) {
        m->cv = m->cv ? m->cv * 2 : 1024;
        m->v = (struct vtx *)realloc(m->v, m->cv * sizeof *m->v);
    }
    struct vtx *q = &m->v[m->nv];
    q->p[0] = p.x, q->p[1] = p.y, q->p[2] = p.z;
    q->n[0] = n.x, q->n[1] = n.y, q->n[2] = n.z;
    return m->nv++;
}
static inline void m_tri(struct mesh *m, unsigned a, unsigned b, unsigned c)
{
    if (m->ni + 3 > m->ci) {
        m->ci = m->ci ? m->ci * 2 : 3072;
        m->ix = (uint16_t *)realloc(m->ix, m->ci * sizeof *m->ix);
    }
    m->ix[m->ni++] = (uint16_t)a, m->ix[m->ni++] = (uint16_t)b, m->ix[m->ni++] = (uint16_t)c;
}
static inline void m_quad(struct mesh *m, unsigned a, unsigned b, unsigned c, unsigned d)
{
    m_tri(m, a, b, c);
    m_tri(m, a, c, d);
}
static inline void m_free(struct mesh *m)
{
    free(m->v), free(m->ix);
    memset(m, 0, sizeof *m);
}

/* a grid of (nu + 1) x (nv + 1) vertices from a function of (u, v) in [0, 1], with the normal from the function.
 * The front faces are on the side of the normal (flip 0). Until 2026-12-04 flip 0 gave the opposite winding: with
 * back face cull, spheres and tori showed their inner far wall. */
typedef void (*surf_fn)(float u, float v, v3 *p, v3 *n, void *arg);
static inline void m_surface(struct mesh *m, int nu, int nv, surf_fn f, void *arg, int flip)
{
    unsigned base = m->nv;
    for (int j = 0; j <= nv; j++)
        for (int i = 0; i <= nu; i++) {
            v3 p, n;
            f((float)i / (float)nu, (float)j / (float)nv, &p, &n, arg);
            m_vertex(m, p, n);
        }
    for (int j = 0; j < nv; j++)
        for (int i = 0; i < nu; i++) {
            unsigned a = base + (unsigned)(j * (nu + 1) + i), b = a + 1, c = a + (unsigned)(nu + 1), d = c + 1;
            if (flip)                    /* the front face on the side opposite to the normal */
                m_quad(m, a, b, d, c);
            else                         /* counter-clockwise seen from the side of the normal */
                m_quad(m, a, c, d, b);
        }
}

static void sphere_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    float r = *(float *)arg, a = u * 2 * U_PI, b = (v - .5f) * U_PI;
    *n = V3(cosf(b) * cosf(a), sinf(b), cosf(b) * sinf(a));
    *p = vmul(*n, r);
}
static inline void m_sphere(struct mesh *m, float r, int slices, int stacks) { m_surface(m, slices, stacks, sphere_fn, &r, 0); }

struct torus_arg { float R, r; };
static void torus_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    struct torus_arg *t = (struct torus_arg *)arg;
    float a = u * 2 * U_PI, b = v * 2 * U_PI;
    *n = V3(cosf(b) * cosf(a), sinf(b), cosf(b) * sinf(a));
    *p = V3((t->R + t->r * cosf(b)) * cosf(a), t->r * sinf(b), (t->R + t->r * cosf(b)) * sinf(a));
}
static inline void m_torus(struct mesh *m, float R, float r, int ring, int tube)
{
    struct torus_arg t = { R, r };
    m_surface(m, ring, tube, torus_fn, &t, 0);
}

/* a cone or cylinder around +y from y0 (radius r0) to y1 (radius r1), smooth normals; capped: a disk at y0 */
static inline void m_cone(struct mesh *m, float y0, float y1, float r0, float r1, int sides, int rings, int cap)
{
    float dr = r0 - r1, dy = y1 - y0, nl = sqrtf(dr * dr + dy * dy), ny = dr / nl, nr = dy / nl;
    unsigned base = m->nv;
    for (int j = 0; j <= rings; j++) {
        float t = (float)j / (float)rings, r = r0 + (r1 - r0) * t, y = y0 + dy * t;
        for (int i = 0; i <= sides; i++) {
            float a = (float)i / (float)sides * 2 * U_PI;
            m_vertex(m, V3(r * cosf(a), y, r * sinf(a)), V3(nr * cosf(a), ny, nr * sinf(a)));
        }
    }
    for (int j = 0; j < rings; j++)
        for (int i = 0; i < sides; i++) {
            unsigned a = base + (unsigned)(j * (sides + 1) + i), b = a + 1, c = a + (unsigned)(sides + 1), d = c + 1;
            m_quad(m, a, c, d, b);   /* counter-clockwise seen from outside */
        }
    if (cap) {
        unsigned ctr = m_vertex(m, V3(0, y0, 0), V3(0, -1, 0)), first = m->nv;
        for (int i = 0; i <= sides; i++) {
            float a = (float)i / (float)sides * 2 * U_PI;
            m_vertex(m, V3(r0 * cosf(a), y0, r0 * sinf(a)), V3(0, -1, 0));
        }
        for (int i = 0; i < sides; i++)
            m_tri(m, ctr, first + (unsigned)i, first + (unsigned)i + 1);
    }
}

/* the buffers of a mesh */
struct gbuf { GLuint vb, ib; unsigned ni; };
static inline struct gbuf g_upload(const struct mesh *m)
{
    struct gbuf b;
    glGenBuffers(1, &b.vb);
    glBindBuffer(GL_ARRAY_BUFFER, b.vb);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(m->nv * sizeof *m->v), m->v, GL_STATIC_DRAW);
    glGenBuffers(1, &b.ib);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b.ib);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(m->ni * sizeof *m->ix), m->ix, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    b.ni = m->ni;
    return b;
}
/* position and normal arrays on (the client states stay enabled) */
static inline void g_draw(const struct gbuf *b)
{
    glBindBuffer(GL_ARRAY_BUFFER, b->vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b->ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct vtx), (const void *)0);
    glNormalPointer(GL_FLOAT, sizeof(struct vtx), (const void *)(3 * sizeof(float)));
    glDrawElements(GL_TRIANGLES, (GLsizei)b->ni, GL_UNSIGNED_SHORT, (const void *)0);
}
static inline void g_free(struct gbuf *b)
{
    glDeleteBuffers(1, &b->vb);
    glDeleteBuffers(1, &b->ib);
    memset(b, 0, sizeof *b);
}

#endif
