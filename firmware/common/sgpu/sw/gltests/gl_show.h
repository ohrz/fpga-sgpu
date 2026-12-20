/* Helpers for the show scenes (pure OpenGL ES 1.1, no textures): meshes with a color for each vertex, 4 x 4 matrices
 * to bake many objects into one buffer, value noise, a sky gradient, camera-facing glow discs. Only <GLES/gl.h>, gl_util.h
 * and the C library. The detail of a picture without textures comes from the geometry and from the vertex colors. */
#ifndef GL_SHOW_H
#define GL_SHOW_H

#include "gl_util.h"

/* ---- colors ---------------------------------------------------------------------------------------------------- */
typedef struct { float r, g, b, a; } col;
static inline col C4(float r, float g, float b, float a) { col c = { r, g, b, a }; return c; }
static inline col C3(float r, float g, float b) { return C4(r, g, b, 1); }
static inline float u_mix(float a, float b, float t) { return a + (b - a) * t; }
static inline float u_sat(float x) { return u_clamp(x, 0.f, 1.f); }
static inline float u_step(float a, float b, float x)      /* smooth step from a to b */
{
    float t = u_sat((x - a) / (b - a));
    return t * t * (3.f - 2.f * t);
}
static inline col c_mix(col a, col b, float t) { return C4(u_mix(a.r, b.r, t), u_mix(a.g, b.g, t), u_mix(a.b, b.b, t), u_mix(a.a, b.a, t)); }
static inline col c_mul(col a, float s) { return C4(a.r * s, a.g * s, a.b * s, a.a); }
static inline col c_hsv(float h, float s, float v)         /* h in [0, 1) */
{
    float f = (h - floorf(h)) * 6.f, k = f - floorf(f), p = v * (1 - s), q = v * (1 - s * k), t = v * (1 - s * (1 - k));
    switch ((int)f) {
    case 0: return C3(v, t, p);
    case 1: return C3(q, v, p);
    case 2: return C3(p, v, t);
    case 3: return C3(p, q, v);
    case 4: return C3(t, p, v);
    default: return C3(v, p, q);
    }
}

/* ---- noise (deterministic, the same on each machine) ----------------------------------------------------------- */
static inline float u_hash2(int x, int y)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (float)((h ^ (h >> 16)) & 0xFFFFFF) / 16777215.f;
}
static inline float u_hash3(int x, int y, int z) { return u_hash2(x + z * 57, y + z * 131); }
static inline float u_noise2(float x, float y)             /* value noise, 0 .. 1 */
{
    int xi = (int)floorf(x), yi = (int)floorf(y);
    float fx = x - (float)xi, fy = y - (float)yi, ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
    return u_mix(u_mix(u_hash2(xi, yi), u_hash2(xi + 1, yi), ux), u_mix(u_hash2(xi, yi + 1), u_hash2(xi + 1, yi + 1), ux), uy);
}
static inline float u_fbm2(float x, float y, int octaves)  /* 0 .. 1, each octave twice the frequency */
{
    float s = 0, a = .5f, n = 0;
    for (int i = 0; i < octaves; i++, x = x * 2.03f + 17.1f, y = y * 2.03f - 9.7f, a *= .5f)
        s += a * u_noise2(x, y), n += a;
    return s / n;
}
static inline float u_ridge2(float x, float y, int octaves) /* ridged noise, 0 .. 1 (sharp crests) */
{
    float s = 0, a = .5f, n = 0;
    for (int i = 0; i < octaves; i++, x = x * 2.03f + 17.1f, y = y * 2.03f - 9.7f, a *= .5f) {
        float r = 1.f - fabsf(2.f * u_noise2(x, y) - 1.f);
        s += a * r * r, n += a;
    }
    return s / n;
}
static inline float u_noise3(float x, float y, float z)
{
    int zi = (int)floorf(z);
    float fz = z - (float)zi, uz = fz * fz * (3 - 2 * fz);
    return u_mix(u_noise2(x + (float)zi * 31.7f, y + (float)zi * 17.3f),
                 u_noise2(x + (float)(zi + 1) * 31.7f, y + (float)(zi + 1) * 17.3f), uz);
}

/* ---- 4 x 4 matrices (column major, as OpenGL) -------------------------------------------------------------------- */
typedef struct { float m[16]; } m4;
static inline m4 m4_id(void) { m4 r = { { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } }; return r; }
static inline m4 m4_mul(m4 a, m4 b)                        /* a * b: b is applied first */
{
    m4 r;
    for (int c = 0; c < 4; c++)
        for (int w = 0; w < 4; w++)
            r.m[c * 4 + w] = a.m[w] * b.m[c * 4] + a.m[4 + w] * b.m[c * 4 + 1] + a.m[8 + w] * b.m[c * 4 + 2] + a.m[12 + w] * b.m[c * 4 + 3];
    return r;
}
static inline m4 m4_trans(float x, float y, float z) { m4 r = m4_id(); r.m[12] = x, r.m[13] = y, r.m[14] = z; return r; }
static inline m4 m4_scale(float x, float y, float z) { m4 r = m4_id(); r.m[0] = x, r.m[5] = y, r.m[10] = z; return r; }
static inline m4 m4_rot(float deg, float x, float y, float z)
{
    v3 a = vunit(V3(x, y, z));
    float c = cosf(deg * U_PI / 180.f), s = sinf(deg * U_PI / 180.f), k = 1 - c;
    m4 r = { { a.x * a.x * k + c, a.y * a.x * k + a.z * s, a.z * a.x * k - a.y * s, 0,
               a.x * a.y * k - a.z * s, a.y * a.y * k + c, a.z * a.y * k + a.x * s, 0,
               a.x * a.z * k + a.y * s, a.y * a.z * k - a.x * s, a.z * a.z * k + c, 0, 0, 0, 0, 1 } };
    return r;
}
static inline v3 m4_point(m4 a, v3 p)
{
    return V3(a.m[0] * p.x + a.m[4] * p.y + a.m[8] * p.z + a.m[12], a.m[1] * p.x + a.m[5] * p.y + a.m[9] * p.z + a.m[13],
              a.m[2] * p.x + a.m[6] * p.y + a.m[10] * p.z + a.m[14]);
}
/* a normal: exact for a rotation with scale factors (the inverse transpose of a diagonal scale after a rotation is
 * not used here: bake with uniform scales, or accept the small error of a non-uniform one) */
static inline v3 m4_normal(m4 a, v3 n)
{
    return vunit(V3(a.m[0] * n.x + a.m[4] * n.y + a.m[8] * n.z, a.m[1] * n.x + a.m[5] * n.y + a.m[9] * n.z,
                    a.m[2] * n.x + a.m[6] * n.y + a.m[10] * n.z));
}

/* ---- meshes with a color for each vertex ------------------------------------------------------------------------- */
struct cvtx { float p[3], n[3]; uint8_t c[4]; };
struct cmesh { struct cvtx *v; uint16_t *ix; unsigned nv, ni, cv, ci; };

static inline unsigned cm_vertex(struct cmesh *m, v3 p, v3 n, col c)
{
    if (m->nv == m->cv) {
        m->cv = m->cv ? m->cv * 2 : 1024;
        m->v = (struct cvtx *)realloc(m->v, m->cv * sizeof *m->v);
    }
    struct cvtx *q = &m->v[m->nv];
    q->p[0] = p.x, q->p[1] = p.y, q->p[2] = p.z;
    q->n[0] = n.x, q->n[1] = n.y, q->n[2] = n.z;
    q->c[0] = (uint8_t)(u_sat(c.r) * 255.f + .5f), q->c[1] = (uint8_t)(u_sat(c.g) * 255.f + .5f);
    q->c[2] = (uint8_t)(u_sat(c.b) * 255.f + .5f), q->c[3] = (uint8_t)(u_sat(c.a) * 255.f + .5f);
    return m->nv++;
}
static inline void cm_tri(struct cmesh *m, unsigned a, unsigned b, unsigned c)
{
    if (m->ni + 3 > m->ci) {
        m->ci = m->ci ? m->ci * 2 : 3072;
        m->ix = (uint16_t *)realloc(m->ix, m->ci * sizeof *m->ix);
    }
    m->ix[m->ni++] = (uint16_t)a, m->ix[m->ni++] = (uint16_t)b, m->ix[m->ni++] = (uint16_t)c;
}
static inline void cm_quad(struct cmesh *m, unsigned a, unsigned b, unsigned c, unsigned d)
{
    cm_tri(m, a, b, c);
    cm_tri(m, a, c, d);
}
static inline void cm_free(struct cmesh *m)
{
    free(m->v), free(m->ix);
    memset(m, 0, sizeof *m);
}
/* room for n more vertices with 16-bit indices? Start a new mesh (a new buffer) if not. */
static inline int cm_room(const struct cmesh *m, unsigned n) { return m->nv + n <= 65535u; }

/* a grid of (nu + 1) x (nv + 1) vertices from a function of (u, v) in [0, 1] with position, normal and color; the
 * front faces are on the side of the normal */
typedef void (*csurf_fn)(float u, float v, v3 *p, v3 *n, col *c, void *arg);
static inline void cm_surface(struct cmesh *m, int nu, int nv, csurf_fn f, void *arg)
{
    unsigned base = m->nv;
    for (int j = 0; j <= nv; j++)
        for (int i = 0; i <= nu; i++) {
            v3 p, n;
            col c = C3(1, 1, 1);
            f((float)i / (float)nu, (float)j / (float)nv, &p, &n, &c, arg);
            cm_vertex(m, p, n, c);
        }
    for (int j = 0; j < nv; j++)
        for (int i = 0; i < nu; i++) {
            unsigned a = base + (unsigned)(j * (nu + 1) + i), b = a + 1, c = a + (unsigned)(nu + 1), d = c + 1;
            cm_quad(m, a, c, d, b);
        }
}
/* append a mesh without colors (gl_util.h: m_sphere, m_torus, m_cone, m_surface) with a matrix and one color; with
 * `shade` each vertex gets the color times shade(position after the matrix) for painted detail (NULL: one color) */
typedef float (*shade_fn)(v3 p, v3 n, void *arg);
static inline void cm_add(struct cmesh *m, const struct mesh *s, m4 x, col c, shade_fn shade, void *arg)
{
    unsigned base = m->nv;
    for (unsigned i = 0; i < s->nv; i++) {
        v3 p = m4_point(x, V3(s->v[i].p[0], s->v[i].p[1], s->v[i].p[2]));
        v3 n = m4_normal(x, V3(s->v[i].n[0], s->v[i].n[1], s->v[i].n[2]));
        cm_vertex(m, p, n, shade ? c_mul(c, shade(p, n, arg)) : c);
    }
    for (unsigned i = 0; i < s->ni; i++) {
        if (m->ni == m->ci) {
            m->ci = m->ci ? m->ci * 2 : 3072;
            m->ix = (uint16_t *)realloc(m->ix, m->ci * sizeof *m->ix);
        }
        m->ix[m->ni++] = (uint16_t)(base + s->ix[i]);
    }
}
/* append a colored mesh with a matrix; the colors are multiplied by the tint */
static inline void cm_add_c(struct cmesh *m, const struct cmesh *s, m4 x, col tint)
{
    unsigned base = m->nv;
    for (unsigned i = 0; i < s->nv; i++) {
        const struct cvtx *q = &s->v[i];
        col c = C4((float)q->c[0] / 255.f * tint.r, (float)q->c[1] / 255.f * tint.g, (float)q->c[2] / 255.f * tint.b, (float)q->c[3] / 255.f * tint.a);
        cm_vertex(m, m4_point(x, V3(q->p[0], q->p[1], q->p[2])), m4_normal(x, V3(q->n[0], q->n[1], q->n[2])), c);
    }
    for (unsigned i = 0; i < s->ni; i += 3)
        cm_tri(m, base + s->ix[i], base + s->ix[i + 1], base + s->ix[i + 2]);
}
/* a box with flat faces, centered, half sizes hx, hy, hz (24 vertices, 12 triangles) */
static inline void cm_box(struct cmesh *m, m4 x, float hx, float hy, float hz, col c)
{
    static const float f[6][3][3] = {   /* normal, u axis, v axis of each face */
        { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } }, { { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } }, { { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } },
        { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } }, { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } } };
    for (int k = 0; k < 6; k++) {
        v3 n = V3(f[k][0][0], f[k][0][1], f[k][0][2]), a = V3(f[k][1][0], f[k][1][1], f[k][1][2]), b = V3(f[k][2][0], f[k][2][1], f[k][2][2]);
        unsigned i0 = m->nv;
        for (int j = 0; j < 4; j++) {
            float su = (j == 1 || j == 2) ? 1.f : -1.f, sv = j >= 2 ? 1.f : -1.f;
            v3 p = vadd(n, vadd(vmul(a, su), vmul(b, sv)));
            cm_vertex(m, m4_point(x, V3(p.x * hx, p.y * hy, p.z * hz)), m4_normal(x, n), c);
        }
        cm_quad(m, i0, i0 + 1, i0 + 2, i0 + 3);
    }
}

/* the buffers of a colored mesh (struct gbuf of gl_util.h) */
static inline struct gbuf cg_upload(const struct cmesh *m)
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
/* draw with the position, normal and color arrays (enable GL_VERTEX_ARRAY, GL_NORMAL_ARRAY and GL_COLOR_ARRAY before;
 * with GL_LIGHTING the color of a vertex is its material only with GL_COLOR_MATERIAL) */
static inline void cg_draw(const struct gbuf *b)
{
    glBindBuffer(GL_ARRAY_BUFFER, b->vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b->ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct cvtx), (const void *)0);
    glNormalPointer(GL_FLOAT, sizeof(struct cvtx), (const void *)(3 * sizeof(float)));
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct cvtx), (const void *)(6 * sizeof(float)));
    glDrawElements(GL_TRIANGLES, (GLsizei)b->ni, GL_UNSIGNED_SHORT, (const void *)0);
}
/* a part of a colored mesh: `count` indices from the index `first` on (a mesh whose triangles are in groups) */
static inline void cg_draw_part(const struct gbuf *b, unsigned first, unsigned count)
{
    glBindBuffer(GL_ARRAY_BUFFER, b->vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b->ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct cvtx), (const void *)0);
    glNormalPointer(GL_FLOAT, sizeof(struct cvtx), (const void *)(3 * sizeof(float)));
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct cvtx), (const void *)(6 * sizeof(float)));
    glDrawElements(GL_TRIANGLES, (GLsizei)count, GL_UNSIGNED_SHORT, (const void *)(first * sizeof(uint16_t)));
}

/* ---- camera with its axes (for glow discs and sprites) ------------------------------------------------------------ */
struct cam { v3 eye, fwd, right, up; };
static inline struct cam s_camera(v3 eye, v3 at, float fovy, float znear, float zfar, int w, int h)
{
    struct cam c;
    u_camera(eye, at, fovy, znear, zfar, w, h);
    c.eye = eye, c.fwd = vunit(vsub(at, eye)), c.right = vunit(vcross(c.fwd, V3(0, 1, 0))), c.up = vcross(c.right, c.fwd);
    return c;
}

/* the camera with a roll angle around the line of sight (degrees, positive: the horizon turns clockwise) */
static inline struct cam s_camera_roll(v3 eye, v3 at, float roll, float fovy, float znear, float zfar, int w, int h)
{
    struct cam c;
    float t = znear * tanf(fovy * U_PI / 360.f), r = t * (float)w / (float)(h > 0 ? h : 1), cr = cosf(roll * U_PI / 180.f), sr = sinf(roll * U_PI / 180.f);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustumf(-r, r, -t, t, znear, zfar);
    glMatrixMode(GL_MODELVIEW);
    v3 f = vunit(vsub(at, eye)), s0 = vunit(vcross(f, V3(0, 1, 0))), u0 = vcross(s0, f);
    v3 s = vadd(vmul(s0, cr), vmul(u0, sr)), u = vsub(vmul(u0, cr), vmul(s0, sr));
    float m[16] = { s.x, u.x, -f.x, 0, s.y, u.y, -f.y, 0, s.z, u.z, -f.z, 0, -vdot(s, eye), -vdot(u, eye), vdot(f, eye), 1 };
    glLoadMatrixf(m);
    c.eye = eye, c.fwd = f, c.right = s, c.up = u;
    return c;
}
/* is a sphere outside of the view? (a cone around the line of sight; tan_half: the tangent of half the diagonal
 * field of view, 1.2 for 60 degrees at 16:9). For the cull of whole objects in the scene program. */
static inline int s_outside(const struct cam *c, v3 center, float radius, float tan_half, float zfar)
{
    v3 d = vsub(center, c->eye);
    float z = vdot(d, c->fwd), l2 = vdot(d, d) - z * z, lat = l2 > 0 ? sqrtf(l2) : 0;
    return z < -radius || z - radius > zfar || lat - radius * sqrtf(1 + tan_half * tan_half) > (z > 0 ? z : 0) * tan_half;
}

/* ---- sky dome: a sphere around the camera with a color for each direction -------------------------------------------- */
/* Build once; draw first in each frame with s_dome_draw (at the eye, no light, no fog, no depth). The color goes from
 * `ground` (below the horizon) over `horizon` to `zenith`; around the direction of the sun the sky takes the color
 * `glow` (alpha of glow: the strength). */
static inline void cm_skydome(struct cmesh *m, float radius, col zenith, col horizon, col ground, v3 sun, col glow)
{
    enum { NU = 32, NV = 16 };
    unsigned base = m->nv;
    sun = vunit(sun);
    for (int j = 0; j <= NV; j++)
        for (int i = 0; i <= NU; i++) {
            float a = (float)i / NU * 2 * U_PI, e = ((float)j / NV * 1.25f - .25f) * .5f * U_PI;   /* -22 to 90 degrees */
            v3 d = V3(cosf(e) * cosf(a), sinf(e), cosf(e) * sinf(a));
            float up = d.y > 0 ? powf(d.y, .55f) : 0, k = u_sat(vdot(d, sun));
            col c = d.y >= 0 ? c_mix(horizon, zenith, up) : c_mix(horizon, ground, u_sat(-d.y * 5.f));
            c = c_mix(c, glow, glow.a * (powf(k, 6.f) * .65f + powf(k, 60.f) * .35f) * (1.f - .6f * up));
            c.a = 1;
            cm_vertex(m, vmul(d, radius), vmul(d, -1.f), c);
        }
    for (int j = 0; j < NV; j++)
        for (int i = 0; i < NU; i++) {
            unsigned a = base + (unsigned)(j * (NU + 1) + i), b = a + 1, c = a + NU + 1, d = c + 1;
            cm_quad(m, a, b, d, c);          /* seen from inside */
        }
}
static inline void s_dome_draw(const struct gbuf *dome, v3 eye)
{
    glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_DEPTH_TEST), glDisable(GL_BLEND), glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glShadeModel(GL_SMOOTH);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
    glPushMatrix();
    glTranslatef(eye.x, eye.y, eye.z);
    glBindBuffer(GL_ARRAY_BUFFER, dome->vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, dome->ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct cvtx), (const void *)0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct cvtx), (const void *)(6 * sizeof(float)));
    glDrawElements(GL_TRIANGLES, (GLsizei)dome->ni, GL_UNSIGNED_SHORT, (const void *)0);
    glPopMatrix();
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_COLOR_ARRAY);
    glDepthMask(GL_TRUE);
}

/* ---- sky: a gradient over the whole picture behind the scene ------------------------------------------------------ */
/* Draw it first, after glClear of the depth buffer. Three colors from the lower edge to the upper edge; `mid` is the
 * height of the horizon color (0 .. 1 of the picture). It leaves lighting, fog, depth test and blending off. */
static inline void s_sky(col bottom, col horizon, col top, float mid)
{
    float y = mid * 2.f - 1.f;
    const GLfloat p[12] = { -1, -1, 1, -1, -1, y, 1, y, -1, 1, 1, 1 };
    GLubyte c[24];
    const col k[3] = { bottom, horizon, top };
    for (int i = 0; i < 6; i++) {
        col q = k[i / 2];
        c[i * 4] = (GLubyte)(u_sat(q.r) * 255), c[i * 4 + 1] = (GLubyte)(u_sat(q.g) * 255);
        c[i * 4 + 2] = (GLubyte)(u_sat(q.b) * 255), c[i * 4 + 3] = 255;
    }
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_DEPTH_TEST), glDisable(GL_BLEND), glDisable(GL_CULL_FACE);
    glDepthMask(GL_FALSE);
    glShadeModel(GL_SMOOTH);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, p);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 6);
    glDisableClientState(GL_COLOR_ARRAY);
    glDepthMask(GL_TRUE);
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
}

/* ---- glow: a disc that faces the camera, bright in the center and transparent at the rim ----------------------------- */
/* For lamps, the sun, engines, fire. Call between s_glow_begin and s_glow_end (additive blending, no depth write, no
 * light, no fog). A disc is a fan of 14 triangles: keep the count and the size on the screen small (fill rate).
 * The fall-off to the rim is in R, G and B (the rim is black) and the blend function is GL_ONE, GL_ONE: this gives the
 * same picture on each implementation, also on one that does not interpolate the alpha over a triangle. The alpha of
 * `center` is the strength. */
static inline void s_glow_begin(void)
{
    glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST), glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glDepthMask(GL_FALSE);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
}
static inline void s_glow(const struct cam *c, v3 pos, float radius, col center)
{
    enum { N = 14 };
    GLfloat p[(N + 2) * 3];
    GLubyte q[(N + 2) * 4];
    p[0] = pos.x, p[1] = pos.y, p[2] = pos.z;
    q[0] = (GLubyte)(u_sat(center.r * center.a) * 255), q[1] = (GLubyte)(u_sat(center.g * center.a) * 255);
    q[2] = (GLubyte)(u_sat(center.b * center.a) * 255), q[3] = 255;
    for (int i = 0; i <= N; i++) {
        float a = (float)i / (float)N * 2 * U_PI;
        v3 r = vadd(pos, vadd(vmul(c->right, radius * cosf(a)), vmul(c->up, radius * sinf(a))));
        p[(i + 1) * 3] = r.x, p[(i + 1) * 3 + 1] = r.y, p[(i + 1) * 3 + 2] = r.z;
        q[(i + 1) * 4] = 0, q[(i + 1) * 4 + 1] = 0, q[(i + 1) * 4 + 2] = 0, q[(i + 1) * 4 + 3] = 255;
    }
    glVertexPointer(3, GL_FLOAT, 0, p);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, q);
    glDrawArrays(GL_TRIANGLE_FAN, 0, N + 2);
}
static inline void s_glow_end(void)
{
    glDisableClientState(GL_COLOR_ARRAY);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
}

#endif
