/* -----------------------------------------------------------------------------
 * File       : gl_light.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Light of sgpuGL (OpenGL ES 1.1 section 2.12).
 *
 *              Two paths, both in integer arithmetic (the same result on
 *              each target):
 *                1. Hardware model (sgl_light_setup): if all enabled lights
 *                   are directional without spot, the specular term only
 *                   with G_XF_LIGHT_SPEC, and the upper 3 x 3 of the modelview is a
 *                   rotation times a uniform scale, the driver folds the
 *                   state into the parameters of sgpu_xf_light (object
 *                   space light vectors L_k = A^T L_eye / s^p, ambient sum,
 *                   diffuse products, emission; doc/GL_PROFILE.md section
 *                   5.4). The draw path then lights each vertex with
 *                   sgpu_xf_light, as the later hardware.
 *                2. Full model (sgl_light_full): all terms of equation 2.2
 *                   to 2.5 in eye space (ambient, diffuse, specular with
 *                   the exponent, positional lights with attenuation, spot
 *                   lights, two-sided light), 16.16 values in int64, an
 *                   integer square root, log2 and exp2 in fixed point for
 *                   the exponents.
 * -------------------------------------------------------------------------- */
#include <string.h>

#include "gl_internal.h"

static inline int64_t sra64(int64_t v, unsigned n)
{
    return v >= 0 ? (int64_t)((uint64_t)v >> n) : -(int64_t)((~(uint64_t)v >> n)) - 1;
}

/* round(a b / 2^16) for 16.16 values in int64 (|a b| < 2^62) */
static inline int64_t m16(int64_t a, int64_t b)
{
    return sra64(a * b + 0x8000, 16);
}

static inline int64_t clamp64(int64_t v, int64_t lo, int64_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* 16.16 color to U2.14 (0 .. 0xFFFF); sets *bad for a value out of [0, 4) */
static uint16_t to_u214(int64_t v, int *bad)
{
    int64_t q = sra64(v + 2, 2);
    if (q < 0 || q > 0xFFFF)
        *bad = 1;
    return (uint16_t)clamp64(q, 0, 0xFFFF);
}

/* floor(sqrt(v)) for v < 2^62, exactly (the double estimate is off by one at most) */
static inline uint32_t isqrt62(uint64_t v)
{
    double d = (double)(uint32_t)(v >> 32) * 4294967296.0 + (double)(uint32_t)v;
    uint32_t e = (uint32_t)__builtin_sqrt(d);
    while ((uint64_t)e * e > v)
        e--;
    while ((uint64_t)(e + 1u) * (e + 1u) <= v)
        e++;
    return e;
}

/* the scale of norm3 and of the distance: w = v >> sh with |w| <= 2^30, returns the length of w (floor) */
static inline uint32_t scaled_len(const int64_t v[3], int32_t w[3], int *shift)
{
    int64_t m = 0;
    for (int i = 0; i < 3; i++) {
        int64_t a = v[i] < 0 ? -v[i] : v[i];
        if (a > m)
            m = a;
    }
    *shift = 0;
    if (!m)
        return 0;
    /* scale to about 2^30 for the square root */
    int sh = 0;
    while ((m >> sh) > ((int64_t)1 << 30))
        sh++;
    *shift = sh;
    for (int i = 0; i < 3; i++)
        w[i] = (int32_t)sra64(v[i], (unsigned)sh);
    return isqrt62((uint64_t)((int64_t)w[0] * w[0] + (int64_t)w[1] * w[1] + (int64_t)w[2] * w[2]));
}

/* v[i] = round(w[i] 2^16 / l), half away from zero (the same as sgpu_xf_muldiv(w[i], 65536, l)); |w[i]| <= 2^30, l is the
 * length of w, thus the quotient is 65536 and a few LSB at most. One reciprocal for the three components: the estimate
 * is off by one at most, the remainder corrects it. */
static inline void unit3(int64_t v[3], const int32_t w[3], uint32_t l)
{
    double rec = 65536.0 / (double)l;
    for (int i = 0; i < 3; i++) {
        uint32_t a = w[i] < 0 ? 0u - (uint32_t)w[i] : (uint32_t)w[i];
        uint32_t q = (uint32_t)((double)a * rec);
        int64_t r = ((int64_t)a << 16) - (int64_t)((uint64_t)q * l);
        while (r < 0)
            q--, r += l;
        while (r >= (int64_t)l)
            q++, r -= l;
        if (r >= (int64_t)l - r)
            q++;
        v[i] = w[i] < 0 ? -(int64_t)q : (int64_t)q;
    }
}

/* normalize a 3-vector of 16.16 values in int64 (|v| < 2^46) */
static void norm3(int64_t v[3])
{
    int sh;
    int32_t w[3];
    uint32_t l = scaled_len(v, w, &sh);
    if (l)
        unit3(v, w, l);
}

/* round(2^32 / d) for d > 0, half up (sgpu_xf_muldiv(65536, 65536, d)) */
static inline int64_t recip32(int64_t d)
{
    if (d < 4 || d > INT32_MAX)
        return sgpu_xf_muldiv(65536, 65536, d);
    uint32_t dd = (uint32_t)d, q = (uint32_t)(4294967296.0 / (double)dd);
    int64_t r = ((int64_t)1 << 32) - (int64_t)((uint64_t)q * dd);
    while (r < 0)
        q--, r += dd;
    while (r >= (int64_t)dd)
        q++, r -= dd;
    return (int64_t)q + (r >= (int64_t)dd - r);
}

static int64_t dot3(const int64_t a[3], const int64_t b[3])
{
    return m16(a[0], b[0]) + m16(a[1], b[1]) + m16(a[2], b[2]);
}

/* round(a / d), half away from zero, for 0 < d < 2^52 (sgpu_xf_muldiv(a, 1, d)) with rec = 1 / d of the caller: the
 * estimate with a multiply and an exact correction with the remainder (the A9 has no integer divide, and each
 * sgpu_xf_muldiv takes its own double division); |a| >= 2^52 goes to sgpu_xf_muldiv */
static inline int64_t rdiv(int64_t a, int64_t d, double rec)
{
    uint64_t ua = a < 0 ? 0u - (uint64_t)a : (uint64_t)a;
    if (ua >= ((uint64_t)1 << 52))
        return sgpu_xf_muldiv(a, 1, d);
    /* uint64 <-> double with 32-bit conversions (64-bit ones are library calls on the A9) */
    double e = ((double)(uint32_t)(ua >> 32) * 4294967296.0 + (double)(uint32_t)ua) * rec;
    uint32_t hi = (uint32_t)(e * (1.0 / 4294967296.0));
    uint64_t q = ((uint64_t)hi << 32) | (uint32_t)(e - (double)hi * 4294967296.0);
    int64_t r = (int64_t)(ua - q * (uint64_t)d);
    while (r < 0)
        q--, r += d;
    while (r >= d)
        q++, r -= d;
    if (r >= d - r)
        q++;
    return a < 0 ? -(int64_t)q : (int64_t)q;
}

/* a / 3, truncated toward zero (the same as the C division), with three 32-bit divisions by the constant: the 64-bit
 * division is a library call on the A9 */
static inline int64_t div3s(int64_t a)
{
    uint64_t u = a < 0 ? 0u - (uint64_t)a : (uint64_t)a;
    uint32_t hi = (uint32_t)(u >> 32), lo = (uint32_t)u;
    uint32_t q1 = hi / 3u, mid = ((hi % 3u) << 16) | (lo >> 16);
    uint32_t q2 = mid / 3u, low = ((mid % 3u) << 16) | (lo & 0xFFFFu);
    uint64_t q = ((uint64_t)q1 << 32) + ((uint64_t)q2 << 16) + low / 3u;
    return a < 0 ? -(int64_t)q : (int64_t)q;
}

/* ------------------------------------------------------- hardware model -- */

/* The object space light vectors L_k = A^T L_eye / s^p of all enabled lights into c->ldir (kept while their
 * inputs are equal). 0: the upper 3 x 3 of the modelview is no similarity, or a vector is out of range. */
static int light_dirs(struct sgl_ctx *c, const GLfixed *mv, unsigned p)
{
    unsigned mask = 0;
    GLfixed diff = 0;   /* 0: the same matrix and positions as before */
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            diff |= c->ldir.m[3 * i + j] ^ mv[i * 4 + j];
            c->ldir.m[3 * i + j] = mv[i * 4 + j];
        }
    for (unsigned k = 0; k < SGL_LIGHTS; k++)
        if (c->en & (SGL_E_LIGHT0 << k)) {
            mask |= 1u << k;
            for (int i = 0; i < 3; i++) {
                diff |= c->ldir.pos[k][i] ^ c->light[k].pos[i];
                c->ldir.pos[k][i] = c->light[k].pos[i];
            }
        }
    if (c->ldir.valid && c->ldir.mask == mask && c->ldir.p == p && !diff)
        return c->ldir.ok;
    c->ldir.valid = 1;
    c->ldir.ok = 0;
    c->ldir.mask = mask;
    c->ldir.p = p;
    /* a similarity? */
    int64_t g[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = i; j < 3; j++)   /* symmetric */
            g[i][j] = g[j][i] = (int64_t)mv[i * 4] * mv[j * 4] + (int64_t)mv[i * 4 + 1] * mv[j * 4 + 1] +
                                (int64_t)mv[i * 4 + 2] * mv[j * 4 + 2];   /* Q32, columns i and j */
    int64_t s2 = div3s(g[0][0] + g[1][1] + g[2][2]), tol = s2 >> 10;
    if (s2 <= 0)
        return 0;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            int64_t e = i == j ? g[i][j] - s2 : g[i][j];
            if (e > tol || e < -tol)
                return 0;
        }
    int64_t S = sgpu_xf_isqrt64((uint64_t)s2);   /* s in 16.16 */
    /* the divisor of all vectors: 4 s (p = 1), s^2 (p = 2, with the factor 2^14); its reciprocal once */
    const int64_t dv = p == 1 ? 4 * S : S * S;
    const int fast = dv > 0 && dv < ((int64_t)1 << 52);
    const double rec = fast ? 1.0 / ((double)(uint32_t)((uint64_t)dv >> 32) * 4294967296.0 + (double)(uint32_t)dv) : 0;
    for (unsigned k = 0; k < SGL_LIGHTS; k++) {
        if (!(mask & (1u << k)))
            continue;
        /* direction in eye space (unit), then object space */
        int64_t *le = c->ldir.le[k], *he = c->ldir.he[k];
        if (!c->ldir.le_ok[k] || memcmp(c->ldir.le_pos[k], c->light[k].pos, sizeof c->ldir.le_pos[k])) {
            for (int i = 0; i < 3; i++)
                le[i] = c->light[k].pos[i];
            norm3(le);
            /* The eye-space half vector uses the same key as the direction.
             * Only the object-space transform changes between instances. */
            he[0] = le[0], he[1] = le[1], he[2] = le[2] + 65536;
            norm3(he);
            memcpy(c->ldir.le_pos[k], c->light[k].pos, sizeof c->ldir.le_pos[k]);
            c->ldir.le_ok[k] = 1;
        }
        for (int q = 0; q < (c->light_spec_hw ? 2 : 1); q++) {
            /* unit vectors (|e| <= 2^17): the products are 32 x 32 bits */
            const int32_t e[3] = { (int32_t)(q ? he : le)[0], (int32_t)(q ? he : le)[1], (int32_t)(q ? he : le)[2] };
            for (int i = 0; i < 3; i++) {
                int64_t v;
                if (fast && p == 1) {
                    /* the sum is exact in double (below 2^50); the quotient is below 2^17 if it is in range: the
                     * rounding is exact if the quotient is not next to a half */
                    const double td = (double)mv[i * 4] * (double)e[0] + (double)mv[i * 4 + 1] * (double)e[1] +
                                      (double)mv[i * 4 + 2] * (double)e[2];
                    const double y = __builtin_fabs(td) * rec + 0.5;
                    if (y < 131072.0) {
                        const int32_t n = (int32_t)y;
                        const double f = y - (double)n;
                        if (f > 1e-6 && f < 1.0 - 1e-6) {
                            v = td < 0 ? -n : n;
                            if (v > 32767 || v < -32768)
                                return 0;
                            (q ? c->ldir.h : c->ldir.l)[k][i] = (int16_t)v;
                            continue;
                        }
                    }
                }
                int64_t t = (int64_t)mv[i * 4] * e[0] + (int64_t)mv[i * 4 + 1] * e[1] + (int64_t)mv[i * 4 + 2] * e[2];
                if (!fast)
                    v = p == 1 ? sgpu_xf_muldiv(t, 1, 4 * S) : sgpu_xf_muldiv(t, 1 << 14, S * S);
                else if (p == 1)
                    v = rdiv(t, dv, rec);
                else if (t < ((int64_t)1 << 38) && t > -((int64_t)1 << 38))
                    v = rdiv(t * 16384, dv, rec);
                else
                    v = sgpu_xf_muldiv(t, 1 << 14, S * S);
                if (v > 32767 || v < -32768)
                    return 0;
                (q ? c->ldir.h : c->ldir.l)[k][i] = (int16_t)v;
            }
        }
    }
    c->ldir.ok = 1;
    return 1;
}

/* A positional light k of the unit (G_XF_LIGHT_FULL) as light nl of o: position, attenuation and spot in object
 * coordinates. The modelview is a similarity with the scale s (light_dirs). 0: not possible. */
static int light_full_hw(struct sgl_ctx *c, struct sgpu_xf_obj *o, unsigned k, unsigned nl, int cm, int *bad)
{
    const GLfixed *mv = c->mv[c->mv_top];
    const struct sgl_light *l = &c->light[k];
    if (mv[3] || mv[7] || mv[11] || mv[15] != 65536 || l->k1 < 0 || l->k2 < 0)
        return 0;
    if (l->k0 < 65536)   /* the attenuation factor of the unit is at most 1 */
        return 0;
    double a[3][3], s2 = 0, e[3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            a[i][j] = mv[j * 4 + i] / 65536.0;
            s2 += a[i][j] * a[i][j];
        }
    s2 /= 3;
    const double s = sgpu_xf_isqrt64((uint64_t)(s2 * 4294967296.0)) / 65536.0;
    if (!(c->en & (SGL_E_NORMALIZE | SGL_E_RESCALE)) && (s2 > 1.001 || s2 < 0.999))
        return 0;
    if (s <= 0)
        return 0;
    for (int i = 0; i < 3; i++)
        e[i] = (l->pos[3] == 65536 ? l->pos[i] / 65536.0 : (double)l->pos[i] / l->pos[3]) - mv[12 + i] / 65536.0;
    for (int i = 0; i < 3; i++) {
        double v = (a[0][i] * e[0] + a[1][i] * e[1] + a[2][i] * e[2]) / s2 * 65536.0;
        if (v > 1073741824.0 || v < -1073741824.0)
            return 0;
        o->full[nl].p[i] = v >= 0 ? (int32_t)(v + 0.5) : -(int32_t)(0.5 - v);
        double w = a[2][i] / s * 16384.0;   /* the axis to the viewer */
        o->eye[i] = (int16_t)(w >= 0 ? (int32_t)(w + 0.5) : -(int32_t)(0.5 - w));
    }
    const double kd[3] = { l->k0, l->k1 * s, l->k2 * s2 };
    for (int i = 0; i < 3; i++) {
        if (kd[i] >= 2147483647.0)
            return 0;
        o->full[nl].k[i] = (uint32_t)(kd[i] + 0.5);
    }
    if (l->scut != 180 * 65536) {
        int64_t sd[3] = { l->sdir[0], l->sdir[1], l->sdir[2] };
        norm3(sd);
        for (int i = 0; i < 3; i++) {
            double w = (a[0][i] * (double)sd[0] + a[1][i] * (double)sd[1] + a[2][i] * (double)sd[2]) / s / 4.0;
            o->full[nl].s[i] = (int16_t)(w >= 0 ? (int32_t)(w + 0.5) : -(int32_t)(0.5 - w));
        }
        int32_t s30, c30;
        sgl_sincos(l->scut, &s30, &c30);
        int64_t cut = sra64((int64_t)c30 + 0x8000, 16);
        o->full[nl].cut = (uint16_t)clamp64(cut, 0, 16384);
        if (l->sexp < 0 || l->sexp > 128 * 65536)
            return 0;
        o->full[nl].sexp = (uint32_t)l->sexp;
        o->spot_mask |= (uint8_t)(1u << nl);
    }
    for (int ch = 0; ch < 3; ch++)
        o->full[nl].amb[ch] = to_u214(cm ? l->amb[ch] : m16(c->mat.amb[ch], l->amb[ch]), bad);
    o->full_mask |= (uint8_t)(1u << nl);
    return 1;
}

/* After a change of the modelview only (SGL_D_MV): of the fields of sgl_light_setup only the light vectors of
 * directional lights (light_dirs) depend on it. 0: the caller does the full setup (a positional light, no similarity,
 * a vector out of range). */
int sgl_light_mv(struct sgl_ctx *c)
{
    struct sgpu_xf_obj *o = &c->xo;
    if (!c->light_hw || o->full_mask)
        return 0;
    const int p = (c->en & (SGL_E_NORMALIZE | SGL_E_RESCALE)) ? 1 : 2;
    if (!light_dirs(c, c->mv[c->mv_top], (unsigned)p))
        return 0;
    unsigned nl = 0;
    for (unsigned k = 0; k < SGL_LIGHTS; k++) {
        if (!(c->en & (SGL_E_LIGHT0 << k)))
            continue;
        for (int i = 0; i < 3; i++)
            o->light[nl].l[i] = c->ldir.l[k][i];
        if (o->spec_mask & (1u << nl))
            memcpy(o->spec[nl].h, c->ldir.h[k], sizeof o->spec[nl].h);
        nl++;
    }
    return 1;   /* the light flags of xo: the caller keeps them from the last full update */
}

int sgl_light_setup(struct sgl_ctx *c)
{
    struct sgpu_xf_obj *o = &c->xo;
    o->flags &= ~(SGPU_XF_O_LIGHT_V | SGPU_XF_O_CMAT | SGPU_XF_O_TWO_SIDE);
    o->nlights = 0;
    o->spec_mask = 0;
    o->full_mask = o->spot_mask = 0;
    c->light_hw = 0;
    c->light_norm = 0;
    if (!(c->en & SGL_E_LIGHTING))
        return 0;
    const GLfixed *mv = c->mv[c->mv_top];
    int p = (c->en & (SGL_E_NORMALIZE | SGL_E_RESCALE)) ? 1 : 2;
    if (!light_dirs(c, mv, (unsigned)p))
        return 0;
    int bad = 0;
    int cm = (c->en & SGL_E_CMAT) != 0;
    int64_t asum[3];
    for (int ch = 0; ch < 3; ch++)
        asum[ch] = c->lm_amb[ch];
    unsigned nl = 0;
    for (unsigned k = 0; k < SGL_LIGHTS; k++) {
        if (!(c->en & (SGL_E_LIGHT0 << k)))
            continue;
        const struct sgl_light *l = &c->light[k];
        const int pos = l->pos[3] != 0;
        if ((pos && !c->light_full_hw) || (!pos && l->scut != 180 * 65536))
            return 0;
        int spec = 0;
        for (int ch = 0; ch < 3; ch++)
            spec |= c->mat.spec[ch] != 0 && l->spec[ch] != 0;
        if (spec && !c->light_spec_hw)
            return 0;
        for (int ch = 0; ch < 3 && !pos; ch++)
            asum[ch] += l->amb[ch];
        struct sgpu_xf_light *xl = &o->light[nl];
        memset(&o->full[nl], 0, sizeof o->full[nl]);
        if (pos && !light_full_hw(c, o, k, nl, cm, &bad))
            return 0;
        memcpy(xl->l, c->ldir.l[k], sizeof xl->l);
        if (pos)
            memset(xl->l, 0, sizeof xl->l);
        if (spec) {
            o->spec_mask |= (uint8_t)(1u << nl);
            memcpy(o->spec[nl].h, c->ldir.h[k], sizeof o->spec[nl].h);
            if (pos)
                memset(o->spec[nl].h, 0, sizeof o->spec[nl].h);
            for (int ch = 0; ch < 3; ch++)
                o->spec[nl].s[ch] = to_u214(m16(c->mat.spec[ch], l->spec[ch]), &bad);
        }
        for (int ch = 0; ch < 3; ch++)
            xl->d[ch] = to_u214(cm ? l->dif[ch] : m16(c->mat.dif[ch], l->dif[ch]), &bad);
        nl++;
    }
    for (int ch = 0; ch < 3; ch++) {
        o->amb[ch] = to_u214(cm ? asum[ch] : m16(c->mat.amb[ch], asum[ch]), &bad);
        o->em[ch] = to_u214(c->mat.em[ch], &bad);
    }
    if (bad || (o->spec_mask && (c->mat.shin < 0 || c->mat.shin > 128 * 65536)))
        return 0;
    o->shin = o->spec_mask ? (uint32_t)c->mat.shin : 0u;
    o->nlights = (uint8_t)nl;
    o->alpha8 = (uint8_t)sgl_to8(c->mat.dif[3]);
    o->flags |= SGPU_XF_O_LIGHT_V | (cm ? SGPU_XF_O_CMAT : 0u) | (c->two_side ? SGPU_XF_O_TWO_SIDE : 0u);
    c->light_hw = 1;
    c->light_norm = (c->en & SGL_E_NORMALIZE) != 0;
    return 1;
}

/* ---------------------------------------------------------- full model -- */

/* log2(x) for 0 < x <= 2^16 (16.16, x <= 1.0): returns a 16.16 value <= 0 */
static int64_t log2_16(int64_t x)
{
    int k = 0;
    while (x < 65536) {
        x <<= 1;
        k++;
    }
    uint32_t y = (uint32_t)x << 14;   /* Q2.30 in [1, 2) */
    uint32_t r = 0;
    for (int i = 15; i >= 0; i--) {
        y = (uint32_t)(((uint64_t)y * y) >> 30);
        if (y >= 0x80000000u) {
            y >>= 1;
            r |= 1u << i;
        }
    }
    return (int64_t)r - ((int64_t)k << 16);
}

static const int32_t exp2_tab[16] = { 1518500250, 1276901417, 1170923762, 1121280436, 1097253708, 1085434106,
                                      1079572136, 1076653033, 1075196443, 1074468888, 1074105294, 1073923544,
                                      1073832680, 1073787251, 1073764537, 1073753181 };

/* 2^t for t <= 0 (16.16): returns 16.16 */
static int64_t exp2_16(int64_t t)
{
    if (t < -(31 << 16))
        return 0;
    int64_t ip = sra64(t, 16), f = t - (ip << 16);   /* t = ip + f, 0 <= f < 1 */
    uint32_t y = 1u << 30, fb = (uint32_t)f;
    for (int i = 0; i < 16; i++)
        if (fb & (0x8000u >> i))
            y = (uint32_t)(((uint64_t)y * (uint32_t)exp2_tab[i] + (1u << 29)) >> 30);
    /* 2^f in Q2.30 times 2^ip (ip <= 0) to 16.16 */
    int sh = 14 + (int)(-ip);
    return sh >= 63 ? 0 : (int64_t)(((uint64_t)y + ((uint64_t)1 << (sh - 1))) >> sh);
}

/* x^e: x in [0, 1] (16.16), e >= 0 (16.16); 0^0 = 1 */
static int64_t pow16(int64_t x, int64_t e)
{
    if (e == 0)
        return 65536;
    if (x <= 0)
        return 0;
    if (x >= 65536)
        return 65536;
    return exp2_16(sra64(e * log2_16(x), 16));
}

/* what does not depend on the vertex, for the light state of the draw call (called by sgl_update) */
void sgl_light_prepare(struct sgl_ctx *c)
{
    int cm = (c->en & SGL_E_CMAT) != 0;
    c->lfull.n = 0;
    for (unsigned k = 0; k < SGL_LIGHTS; k++) {
        if (!(c->en & (SGL_E_LIGHT0 << k)))
            continue;
        const struct sgl_light *l = &c->light[k];
        __typeof__(c->lcache[0]) *lc = &c->lcache[k];
        if (!lc->valid || memcmp(lc->pos, l->pos, sizeof lc->pos) || memcmp(lc->sdir, l->sdir, sizeof lc->sdir) ||
            lc->scut != l->scut) {
            memcpy(lc->pos, l->pos, sizeof lc->pos);
            memcpy(lc->sdir, l->sdir, sizeof lc->sdir);
            lc->scut = l->scut;
            lc->valid = 1;
            if (l->pos[3] == 0) {
                lc->L[0] = l->pos[0], lc->L[1] = l->pos[1], lc->L[2] = l->pos[2];
                norm3(lc->L);
                lc->H[0] = lc->L[0], lc->H[1] = lc->L[1], lc->H[2] = lc->L[2] + 65536;
                norm3(lc->H);
            } else {
                for (int i = 0; i < 3; i++)
                    lc->L[i] = l->pos[3] != 65536 ? sgpu_xf_muldiv(l->pos[i], 65536, l->pos[3]) : l->pos[i];
            }
            if (l->scut != 180 * 65536) {
                lc->sd[0] = l->sdir[0], lc->sd[1] = l->sdir[1], lc->sd[2] = l->sdir[2];
                norm3(lc->sd);
                int32_t s30, c30;
                sgl_sincos(l->scut, &s30, &c30);
                lc->cut = sra64(c30 + (1 << 13), 14);
            }
        }
        unsigned j = c->lfull.n++;
        c->lfull.k[j] = (uint8_t)k;
        int spec = 0;
        for (int ch = 0; ch < 3; ch++) {
            c->lfull.sp[j][ch] = m16(c->mat.spec[ch], l->spec[ch]);
            spec |= c->lfull.sp[j][ch] != 0;
            if (!cm) {
                c->lfull.am[j][ch] = m16(c->mat.amb[ch], l->amb[ch]);
                c->lfull.df[j][ch] = m16(c->mat.dif[ch], l->dif[ch]);
            }
        }
        c->lfull.spec[j] = (uint8_t)spec;   /* a zero specular product: no term, whatever the exponent gives */
    }
}

/* sides: bit 0 the front, bit 1 the back color (two-sided light; without it the front color is the color of both
 * sides). The distance, the direction, the attenuation, the spot factor and the half vector of a light are the same
 * for both sides. */
void sgl_light_full(struct sgl_ctx *c, const GLfixed pos[4], const GLfixed nrm[3], const GLfixed col[4],
                    struct sgpu_xf_rgba out[2], unsigned sides)
{
    const GLfixed *mv = c->mv[c->mv_top];
    int cm = (c->en & SGL_E_CMAT) != 0;
    const GLfixed *acm = cm ? col : c->mat.amb, *dcm = cm ? col : c->mat.dif;
    if (!c->two_side)
        sides = 1;
    /* eye position */
    GLfixed ve4[4];
    sgl_xform4(mv, pos, ve4);
    int64_t V[3] = { ve4[0], ve4[1], ve4[2] };
    if (ve4[3] != 65536 && ve4[3] != 0)
        for (int i = 0; i < 3; i++)
            V[i] = sgpu_xf_muldiv(V[i], 65536, ve4[3]);
    /* eye normal: the inverse transpose of the upper 3 x 3 */
    int64_t n[3] = { 0, 0, 0 };
    for (int r = 0; r < 3; r++)
        n[r] = m16(c->nmat[r * 3], nrm[0]) + m16(c->nmat[r * 3 + 1], nrm[1]) + m16(c->nmat[r * 3 + 2], nrm[2]);
    if (c->en & (SGL_E_NORMALIZE | SGL_E_RESCALE))
        norm3(n);
    int64_t ns[2][3] = { { n[0], n[1], n[2] }, { -n[0], -n[1], -n[2] } };
    int64_t acc[2][3];
    for (int ch = 0; ch < 3; ch++)
        acc[0][ch] = acc[1][ch] = (int64_t)c->mat.em[ch] + m16(acm[ch], c->lm_amb[ch]);
    for (unsigned j = 0; j < c->lfull.n; j++) {
        unsigned k = c->lfull.k[j];
        const struct sgl_light *l = &c->light[k];
        const __typeof__(c->lcache[0]) *lc = &c->lcache[k];
        int64_t L[3], att = 65536;
        if (l->pos[3] == 0) {
            L[0] = lc->L[0], L[1] = lc->L[1], L[2] = lc->L[2];
        } else {
            int64_t d[3] = { lc->L[0] - V[0], lc->L[1] - V[1], lc->L[2] - V[2] };
            /* distance (16.16) and unit direction: one length */
            int sh;
            int32_t w[3];
            uint32_t len = scaled_len(d, w, &sh);
            int64_t dist = (int64_t)len << sh;
            L[0] = d[0], L[1] = d[1], L[2] = d[2];
            if (len)
                unit3(L, w, len);
            int64_t den = (int64_t)l->k0 + m16(l->k1, dist) + m16(l->k2, m16(dist, dist));
            att = den > 0 ? recip32(den) : ((int64_t)1 << 24);
            if (att > ((int64_t)1 << 24))
                att = (int64_t)1 << 24;
        }
        int64_t spot = 65536;
        if (l->scut != 180 * 65536) {
            int64_t nl3[3] = { -L[0], -L[1], -L[2] };
            int64_t ca = dot3(nl3, lc->sd);
            spot = ca < lc->cut ? 0 : pow16(ca, l->sexp);
        }
        int64_t f = m16(att, spot);
        if (f == 0)
            continue;   /* outside the cone: the light adds nothing */
        int64_t h[3];
        int have_h = 0;
        for (int side = 0; side < 2; side++) {
            if (!(sides & (1u << side)))
                continue;
            int64_t ndot = dot3(ns[side], L);
            if (ndot < 0)
                ndot = 0;
            int64_t spec = 0;
            if (ndot && c->lfull.spec[j]) {
                if (!have_h) {
                    have_h = 1;
                    if (l->pos[3] == 0) {
                        h[0] = lc->H[0], h[1] = lc->H[1], h[2] = lc->H[2];
                    } else {
                        h[0] = L[0], h[1] = L[1], h[2] = L[2] + 65536;
                        norm3(h);
                    }
                }
                int64_t nh = dot3(ns[side], h);
                spec = nh > 0 ? pow16(nh, c->mat.shin) : (c->mat.shin == 0 ? 65536 : 0);
            }
            for (int ch = 0; ch < 3; ch++) {
                int64_t t = (cm ? m16(acm[ch], l->amb[ch]) : c->lfull.am[j][ch]) +
                            m16(ndot, cm ? m16(dcm[ch], l->dif[ch]) : c->lfull.df[j][ch]);
                if (spec)
                    t += m16(spec, c->lfull.sp[j][ch]);
                acc[side][ch] += f == 65536 ? t : m16(f, t);
            }
        }
    }
    for (int side = 0; side < 2; side++) {
        if (!(sides & (1u << side)))
            continue;
        struct sgpu_xf_rgba *o = &out[side];
        o->r = (uint8_t)sgl_to8((GLfixed)clamp64(acc[side][0], 0, 65536));
        o->g = (uint8_t)sgl_to8((GLfixed)clamp64(acc[side][1], 0, 65536));
        o->b = (uint8_t)sgl_to8((GLfixed)clamp64(acc[side][2], 0, 65536));
        o->a = (uint8_t)sgl_to8(dcm[3]);
    }
    if (!c->two_side)
        out[1] = out[0];
}
