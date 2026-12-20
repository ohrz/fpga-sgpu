/* -----------------------------------------------------------------------------
 * File       : gl_clip.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: CPU clip of sgpuGL (clip stage 1, doc/GL_PROFILE.md section
 *              4.7): Sutherland-Hodgman in the homogeneous coordinates of
 *              sgpu_xf (the folded matrix: x and y have the viewport scale).
 *              Planes: near (z >= -w), far (z <= w), the guard band of the
 *              setup (32 pixels inside -4096 .. 8191) and the draw rectangle
 *              (viewport and scissor, if smaller than the screen). A plane
 *              has the form s (16 c - k w) >= 0 for c = x or y (k: the limit
 *              minus the viewport center, 28.4), thus the plane values are
 *              exact 128-bit integers.
 *
 *              Water tight: a new vertex depends only on the two vertices of
 *              the edge, and it is always computed from the inside vertex
 *              to the outside vertex, with a scale that depends only on
 *              these two vertices. Two triangles that share an edge thus get
 *              the same new vertex, bit for bit, and the same rounded 28.4
 *              screen position (sgpu_xf_project). The setup of sgpu_tri.h
 *              then gives the shared edge without a gap and without a
 *              double pixel.
 * -------------------------------------------------------------------------- */
#include <math.h>
#include <string.h>

#include "gl_clip.h"

/* signed 128-bit value */
struct i128 {
    int64_t hi;
    uint64_t lo;
};

static struct i128 mul64(int64_t a, int64_t b)
{
    int neg = (a < 0) != (b < 0);
    uint64_t ua = a < 0 ? (uint64_t)0 - (uint64_t)a : (uint64_t)a, ub = b < 0 ? (uint64_t)0 - (uint64_t)b : (uint64_t)b;
    uint64_t a0 = ua & 0xFFFFFFFFu, a1 = ua >> 32, b0 = ub & 0xFFFFFFFFu, b1 = ub >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFu) + (p10 & 0xFFFFFFFFu);
    uint64_t lo = (mid << 32) | (p00 & 0xFFFFFFFFu);
    uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    struct i128 r;
    if (neg) {
        lo = ~lo + 1u;
        hi = ~hi + (lo == 0);
    }
    r.hi = (int64_t)hi;
    r.lo = lo;
    return r;
}

static struct i128 from64(int64_t v)
{
    struct i128 r = { v < 0 ? -1 : 0, (uint64_t)v };
    return r;
}

static struct i128 sub128(struct i128 a, struct i128 b)
{
    struct i128 r;
    r.lo = a.lo - b.lo;
    r.hi = (int64_t)((uint64_t)a.hi - (uint64_t)b.hi - (a.lo < b.lo));
    return r;
}

static int sign128(struct i128 a)
{
    return a.hi < 0 ? -1 : (a.hi == 0 && a.lo == 0) ? 0 : 1;
}

/* floor(a / 2^n), n < 64 */
static struct i128 sra128(struct i128 a, unsigned n)
{
    if (!n)
        return a;
    struct i128 r;
    r.lo = (a.lo >> n) | ((uint64_t)a.hi << (64 - n));
    r.hi = a.hi >= 0 ? (int64_t)((uint64_t)a.hi >> n) : -(int64_t)((~(uint64_t)a.hi) >> n) - 1;
    return r;
}

/* the value fits in int64 */
static int fits64(struct i128 a)
{
    return (a.hi == 0 && a.lo <= (uint64_t)INT64_MAX) || (a.hi == -1 && a.lo > (uint64_t)INT64_MAX);
}

/* plane value of a vertex */
static struct i128 plane_value(const struct sgl_plane *p, const int64_t h[4])
{
    if (p->kind == SGL_PL_NEAR)
        return from64(h[2] + h[3]);
    if (p->kind == SGL_PL_FAR)
        return from64(h[3] - h[2]);
    int64_t cc = p->kind == SGL_PL_X ? h[0] : h[1];
    struct i128 v = sub128(from64(cc * 16), mul64(p->k, h[3]));
    return p->s > 0 ? v : sub128(from64(0), v);
}

/* new vertex on the edge from the inside vertex a to the outside vertex b */
static void cut_at(struct sgl_cvert *r, const struct sgl_cvert *a, const struct sgl_cvert *b,
                   struct i128 da, struct i128 db)
{
    struct i128 den = sub128(da, db);   /* > 0 */
    /* the same scale for both: shift until den fits in 62 bits (da <= den) */
    unsigned sh = 0;
    while (!fits64(sra128(den, sh)) || (sra128(den, sh).lo >> 62) != 0)
        sh++;
    int64_t n = (int64_t)sra128(da, sh).lo, d = (int64_t)sra128(den, sh).lo;
    if (d <= 0) {
        *r = *a;
        return;
    }
    for (int i = 0; i < 4; i++)
        r->h[i] = a->h[i] + sgpu_xf_muldiv(b->h[i] - a->h[i], n, d);
    for (int s = 0; s < 2; s++)
        for (int i = 0; i < 4; i++)
            r->c[s][i] = a->c[s][i] + (int32_t)sgpu_xf_muldiv(b->c[s][i] - a->c[s][i], n, d);
}

static void cut(struct sgl_cvert *r, const struct sgl_cvert *a, const struct sgl_cvert *b, const struct sgl_plane *p)
{
    cut_at(r, a, b, plane_value(p, a->h), plane_value(p, b->h));
}

/* The user plane is applied first, so only original vertices need an
 * eye-space distance. Preserve the direction of a clipped line. */
unsigned sgl_clip_user(struct sgl_cvert *v, const double *distance, unsigned n)
{
    if (n != 2 && n != 3)
        return 0;
    struct sgl_cvert tmp[4];
    unsigned m = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = (i + 1) % n;
        if (distance[i] >= 0)
            tmp[m++] = v[i];
        if (n == 2 && i == 1)
            break;
        if ((distance[i] >= 0) != (distance[j] >= 0)) {
            unsigned a = distance[i] >= 0 ? i : j, b = a == i ? j : i;
            double scale = 0x1p52 / fmax(distance[a], -distance[b]);
            cut_at(&tmp[m++], &v[a], &v[b], from64(llround(distance[a] * scale)),
                   from64(llround(distance[b] * scale)));
        }
    }
    memcpy(v, tmp, m * sizeof *v);
    return m;
}

int sgl_clip_segment(struct sgl_cvert v[2], const struct sgl_plane *pl, unsigned np)
{
    for (unsigned k = 0; k < np; k++) {
        int a = sgl_clip_inside(&pl[k], v[0].h);
        int b = sgl_clip_inside(&pl[k], v[1].h);
        if (!a && !b)
            return 0;
        if (a != b) {
            struct sgl_cvert hit;
            cut(&hit, &v[!a], &v[a], &pl[k]);
            v[a] = hit;
        }
    }
    return 1;
}

unsigned sgl_clip_poly(struct sgl_cvert *v, unsigned n, const struct sgl_plane *pl, unsigned np)
{
    struct sgl_cvert tmp[SGL_CLIP_MAXV];
    for (unsigned k = 0; k < np && n >= 3; k++) {
        unsigned m = 0;
        int in_prev = sgl_clip_inside(&pl[k], v[n - 1].h);
        for (unsigned i = 0; i < n; i++) {
            const struct sgl_cvert *prev = &v[(i + n - 1) % n], *cur = &v[i];
            int in_cur = sgl_clip_inside(&pl[k], cur->h);
            if (in_cur != in_prev && m < SGL_CLIP_MAXV) {
                if (in_prev)
                    cut(&tmp[m++], prev, cur, &pl[k]);
                else
                    cut(&tmp[m++], cur, prev, &pl[k]);
            }
            if (in_cur && m < SGL_CLIP_MAXV)
                tmp[m++] = *cur;
            in_prev = in_cur;
        }
        memcpy(v, tmp, m * sizeof *v);
        n = m;
    }
    return n;
}

int sgl_clip_inside(const struct sgl_plane *p, const int64_t h[4])
{
    if (p->kind == SGL_PL_X || p->kind == SGL_PL_Y) {
        /* plane_value in 64 bits when it fits: |16 c| <= 2^60, |k w| <= 2^62 */
        const int64_t cc = p->kind == SGL_PL_X ? h[0] : h[1], w = h[3], L = (int64_t)1 << 42;
        if (p->k <= (1 << 20) && p->k >= -(1 << 20) && w <= L && w >= -L && cc <= ((int64_t)1 << 56) &&
            cc >= -((int64_t)1 << 56)) {
            const int64_t v = cc * 16 - p->k * w;
            return p->s > 0 ? v >= 0 : v <= 0;
        }
    }
    return sign128(plane_value(p, h)) >= 0;
}
