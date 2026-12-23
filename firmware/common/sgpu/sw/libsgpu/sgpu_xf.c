/* -----------------------------------------------------------------------------
 * File       : sgpu_xf.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Fixed-point model of the transform and light unit
 *              (G_HW_XFORM). The definitions are in
 *              sgpu_xf.h. Only int32 and int64 arithmetic: right shifts of
 *              negative values are arithmetic (floor) on all targets of the
 *              project (gcc, clang); the code uses the helper sra64() to
 *              make this explicit. Products that can be wider than 63 bits
 *              use the 128-bit helpers below (two 64-bit halves).
 *
 *              SGPU_XF_MUTATION (build define, 1 .. 8): an error on
 *              purpose, for the mutation test of sw/tools/sgpu_xf_check.c
 *              (sw/build.sh check-xf). 0 or not defined: the model.
 * -------------------------------------------------------------------------- */
#include <math.h>
#include <string.h>

#include "sgpu_xf.h"
#include "sgpu_xf_fogtab.h"

#ifndef SGPU_XF_MUTATION
#define SGPU_XF_MUTATION 0
#endif

/* --------------------------------------------------------------- helpers -- */

/* floor(v / 2^n) for n < 64 */
static inline int64_t sra64(int64_t v, unsigned n)
{
    return v >= 0 ? (int64_t)((uint64_t)v >> n) : -(int64_t)((~(uint64_t)v >> n)) - 1;
}

/* v * 2^n (n < 64) without undefined behavior; the caller checks the range */
static inline int64_t sla64(int64_t v, unsigned n)
{
    return (int64_t)((uint64_t)v << n);
}

static inline int64_t sat64(int64_t v, int64_t lo, int64_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* bit length of v > 0 */
static unsigned bitlen64(uint64_t v)
{
    return v ? 64u - (unsigned)__builtin_clzll(v) : 0u;
}

/* unsigned 128-bit value */
struct u128 {
    uint64_t hi, lo;
};

static struct u128 mulu64(uint64_t a, uint64_t b)
{
    uint64_t a0 = a & 0xFFFFFFFFu, a1 = a >> 32, b0 = b & 0xFFFFFFFFu, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (p01 & 0xFFFFFFFFu) + (p10 & 0xFFFFFFFFu);
    struct u128 r;
    r.lo = (mid << 32) | (p00 & 0xFFFFFFFFu);
    r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    return r;
}

static int cmpu128(struct u128 a, struct u128 b)
{
    if (a.hi != b.hi)
        return a.hi < b.hi ? -1 : 1;
    if (a.lo != b.lo)
        return a.lo < b.lo ? -1 : 1;
    return 0;
}

static uint64_t absu64(int64_t v) { return v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v; }

/* sign of a * b - c * d (exact) */
static int cmp_prod(int64_t a, int64_t b, int64_t c, int64_t d)
{
    int s1 = (a == 0 || b == 0) ? 0 : ((a < 0) != (b < 0) ? -1 : 1);
    int s2 = (c == 0 || d == 0) ? 0 : ((c < 0) != (d < 0) ? -1 : 1);
    if (s1 != s2)
        return s1 > s2 ? 1 : -1;
    if (s1 == 0)
        return 0;
    uint64_t ua = absu64(a), ub = absu64(b), uc = absu64(c), ud = absu64(d);
    if (bitlen64(ua) + bitlen64(ub) <= 64 && bitlen64(uc) + bitlen64(ud) <= 64) {
        /* fast path: both products fit in 64 bits (the same result) */
        uint64_t p = ua * ub, q = uc * ud;
        int m = p == q ? 0 : p > q ? 1 : -1;
        return s1 > 0 ? m : -m;
    }
    int m = cmpu128(mulu64(absu64(a), absu64(b)), mulu64(absu64(c), absu64(d)));
    return s1 > 0 ? m : -m;
}

/* uint64 <-> double with 32-bit conversions only (the A9 would call the library for 64-bit conversions) */
static inline double u64d(uint64_t v)
{
    return (double)(uint32_t)(v >> 32) * 4294967296.0 + (double)(uint32_t)v;
}

static inline uint64_t du64(double e)   /* 0 <= e < 2^64, truncated */
{
    uint32_t hi = (uint32_t)(e * (1.0 / 4294967296.0));
    double rest = e - (double)hi * 4294967296.0;
    return ((uint64_t)hi << 32) | (uint32_t)rest;
}

/* floor(n / d) of a 128-bit n by a 64-bit d (d > 0), saturated to UINT64_MAX; r gets the remainder */
static uint64_t divu128(struct u128 n, uint64_t d, uint64_t *r)
{
    if (n.hi >= d) {
        *r = 0;
        return UINT64_MAX;
    }
    if (d < (uint64_t)1 << 60) {
        /* The estimate of the double division: for a quotient below 2^48 its error is below 2 (four roundings of 2^-53, the
         * floor), thus the remainder is below 3 d < 2^62 and its low 64 bits are exact. A larger quotient takes the loop. */
        const double e = (u64d(n.hi) * 18446744073709551616.0 + u64d(n.lo)) / u64d(d);
        if (e < 281474976710656.0) {
            uint64_t q = du64(e);
            int64_t rem = (int64_t)(n.lo - q * d);
            while (rem < 0)
                q--, rem += (int64_t)d;
            while (rem >= (int64_t)d)
                q++, rem -= (int64_t)d;
            *r = (uint64_t)rem;
            return q;
        }
    }
    uint64_t q = 0, rem = n.hi;
    for (int i = 63; i >= 0; i--) {
        uint64_t top = rem >> 63;
        rem = (rem << 1) | ((n.lo >> i) & 1u);
        if (top || rem >= d) {
            rem -= d;
            q |= (uint64_t)1 << i;
        }
    }
    *r = rem;
    return q;
}

/* floor(p / d) and the remainder for p, d < 2^63, exactly. The A9 has no integer divide: the software 64-bit division
 * takes hundreds of cycles, the double division an estimate in about 30; a second step with the remainder corrects
 * the rounding of the conversions and makes it exact. */
uint64_t sgpu_xf_udiv64(uint64_t p, uint64_t d, uint64_t *r)
{
    uint64_t q = du64(u64d(p) / u64d(d));
    int64_t rem = (int64_t)(p - q * d), sd = (int64_t)d;
    if (rem < 0 || rem >= sd) {
        /* |rem| < 2^12: the error of the estimate is q 2^-52 at most */
        int32_t dq = (int32_t)((double)(int32_t)rem / u64d(d));
        q += (uint64_t)(int64_t)dq;
        rem -= (int64_t)dq * sd;
    }
    while (rem < 0) {
        q--;
        rem += sd;
    }
    while (rem >= sd) {
        q++;
        rem -= sd;
    }
    *r = (uint64_t)rem;
    return q;
}

int64_t sgpu_xf_muldiv(int64_t a, int64_t b, int64_t c)
{
    if (c == 0)
        return 0;
    int neg = ((a < 0) != (b < 0)) != (c < 0);
    if (a == 0 || b == 0)
        return 0;
    uint64_t cu = absu64(c), r, q, ua = absu64(a), ub = absu64(b);
    if (bitlen64(ua) + bitlen64(ub) <= 64) {
        /* fast path: the product fits in 64 bits (the same result) */
        uint64_t p = ua * ub;
        if (p < ((uint64_t)1 << 63) && cu < ((uint64_t)1 << 63)) {
            q = sgpu_xf_udiv64(p, cu, &r);
        } else {
            q = p / cu;
            r = p - q * cu;
        }
    } else {
        q = divu128(mulu64(ua, ub), cu, &r);
    }
    if (r >= cu - r && q != UINT64_MAX)
        q++;   /* round half away from zero */
    if (q > (uint64_t)INT64_MAX)
        return neg ? INT64_MIN : INT64_MAX;
    return neg ? -(int64_t)q : (int64_t)q;
}

uint32_t sgpu_xf_isqrt64(uint64_t v)
{
    /* the estimate from the hardware double square root (the error is one at most), corrected to the exact floor */
    uint64_t e = du64(__builtin_sqrt(u64d(v)));
    if (e > 0xFFFFFFFFu)
        e = 0xFFFFFFFFu;
    while (e * e > v)
        e--;
    while (e < 0xFFFFFFFFu && (e + 1) * (e + 1) <= v)
        e++;
    return (uint32_t)e;
}

/* the reference (bit by bit), for the tests */
uint32_t sgpu_xf_isqrt64_ref(uint64_t v)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v)
        bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

/* ---------------------------------------------------------------- V-pass -- */

struct sgpu_xf_cfg sgpu_xf_cfg_default(void)
{
    struct sgpu_xf_cfg c = { SGPU_XF_COORD_W, SGPU_XF_LIGHTS };
    return c;
}

static int32_t clamp_in(int32_t v, unsigned w, struct sgpu_xf_stat *st)
{
    if (w >= 32)
        return v;
    int32_t hi = (int32_t)(((uint32_t)1 << (w - 1)) - 1u), lo = -hi - 1;
    if (v > hi || v < lo) {
        if (st)
            st->ovf_in++;
        return v > hi ? hi : lo;
    }
    return v;
}

/* one matrix row: the exact floor of the 66-bit sum / 2^16 (high parts and low 16 bits apart) */
static int64_t row_sum(const int32_t m[4], const int32_t q[4])
{
    int64_t hi = 0, lo = 0;
    for (int j = 0; j < 4; j++) {
        int64_t pr = (int64_t)m[j] * q[j];
        hi += sra64(pr, 16);
        lo += pr & 0xFFFF;
    }
    return hi + (lo >> 16);
}

int64_t sgpu_xf_fog_e(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[4])
{
    int32_t q[4];
    for (int j = 0; j < 4; j++)
        q[j] = clamp_in(p[j], cfg->coord_w, NULL);
    return sat64(row_sum(o->fog_row, q), SGPU_XF_HC_MIN, SGPU_XF_HC_MAX);
}

unsigned sgpu_xf_fog_f(const struct sgpu_xf_obj *o, int64_t e)
{
    uint64_t a = e < 0 ? (uint64_t)-e : (uint64_t)e;
    uint64_t d = a >> o->fog_dsh > 0xFFFFFFu ? 0xFFFFFFu : a >> o->fog_dsh;
    uint64_t t = (d * (o->fog_k & 0x1FFFFu)) >> (o->fog_sh & 63u);
#if SGPU_XF_MUTATION == 14
    t = (d * (o->fog_k & 0x1FFFFu)) >> ((o->fog_sh & 63u) + 1u);   /* mutation: half the slope */
#endif
    if (o->fog_mode == SGPU_XF_FOG_EXP || o->fog_mode == SGPU_XF_FOG_EXP2) {
        uint64_t i = t > SGPU_XF_FOG_TAB_N - 1u ? SGPU_XF_FOG_TAB_N - 1u : t;
#if SGPU_XF_MUTATION == 17
        i = t & (SGPU_XF_FOG_TAB_N - 1u);   /* mutation: the index wraps */
#endif
        unsigned sh = o->fog_mode == SGPU_XF_FOG_EXP2 ? 9u : 0u;
#if SGPU_XF_MUTATION == 16
        sh = 0u;   /* mutation: EXP2 reads the EXP column */
#endif
        return (sgpu_xf_fog_tab[i] >> sh) & 0x1FFu;
    }
    int64_t f = (int64_t)o->fog_a - (int64_t)t;
    return f < 0 ? 0u : f > 256 ? 256u : (unsigned)f;
}

struct sgpu_xf_rgba sgpu_xf_fog_mix(const struct sgpu_xf_obj *o, struct sgpu_xf_rgba c, unsigned f)
{
    uint8_t *ch[3] = { &c.r, &c.g, &c.b };
    for (int i = 0; i < 3; i++) {
        int32_t v = 256 * o->fog_c[i] + (int32_t)f * ((int32_t)*ch[i] - o->fog_c[i]) + 128;
#if SGPU_XF_MUTATION == 15
        v -= 128;   /* mutation: no rounding */
#endif
        *ch[i] = (uint8_t)(v >> 8);
    }
    return c;
}

int sgpu_xf_fog_linear(struct sgpu_xf_obj *o, double start, double end)
{
    double r = end - start;
    if (!(r > 0) || !(end < 2147483647.0 / 256.0 * r) || !(end > -2147483647.0 / 256.0 * r) || !(end < 2.0e9))
        return -1;
    unsigned dsh = 0;   /* the distance end must not saturate */
    while (dsh < 24 && end * 65536.0 >= 16777215.0 * (double)(1u << dsh))
        dsh++;
    double k = (double)(1u << dsh) / 256.0 / r;   /* fog_k / 2^fog_sh, the largest fog_k < 2^17 */
    int sh = 0;
    while (sh < 63 && k * 2.0 < 131072.0)
        k *= 2.0, sh++;
    if (k >= 131072.0 || k < 1.0)
        return -1;
    o->fog_k = (uint32_t)(k + 0.5) > 0x1FFFFu ? 0x1FFFFu : (uint32_t)(k + 0.5);
    o->fog_sh = (unsigned)sh;
    o->fog_dsh = dsh;
    o->fog_a = (int32_t)floor(256.0 * end / r + 0.5);
    o->fog_mode = SGPU_XF_FOG_LINEAR;
    return 0;
}

int sgpu_xf_fog_exp(struct sgpu_xf_obj *o, double density, int exp2)
{
    if (density == 0.0) {   /* f = 1: GL_LINEAR with a constant 256 */
        o->fog_mode = SGPU_XF_FOG_LINEAR;
        o->fog_k = 0, o->fog_sh = 0, o->fog_dsh = 0, o->fog_a = 256;
        return 0;
    }
    if (!(density > 0) || !(density < 1.0e6))
        return -1;
    double s = exp2 ? 256.0 : 128.0, zmax = (exp2 ? 4.0 : 8.0) / density;   /* index 1024 at zmax */
    unsigned dsh = 0;   /* the distance zmax must not saturate */
    while (dsh < 24 && zmax * 65536.0 >= 16777215.0 * (double)(1u << dsh))
        dsh++;
    double k = ldexp(density * s, (int)dsh - 16);   /* fog_k / 2^fog_sh, the largest fog_k < 2^17 */
    int sh = 0;
    while (sh < 63 && k * 2.0 < 131072.0)
        k *= 2.0, sh++;
    if (k >= 131072.0 || k < 1.0)
        return -1;
    o->fog_k = (uint32_t)(k + 0.5) > 0x1FFFFu ? 0x1FFFFu : (uint32_t)(k + 0.5);
    o->fog_sh = (unsigned)sh;
    o->fog_dsh = dsh;
    o->fog_a = 0;
    o->fog_mode = exp2 ? SGPU_XF_FOG_EXP2 : SGPU_XF_FOG_EXP;
    return 0;
}

struct sgpu_xf_hc sgpu_xf_matrix(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[4],
                                 struct sgpu_xf_stat *st)
{
    int32_t q[4];
    int64_t r[4];
    for (int j = 0; j < 4; j++)
        q[j] = clamp_in(p[j], cfg->coord_w, st);
    for (int i = 0; i < 4; i++) {
        /* exact floor of the 66-bit sum / 2^16: high parts and low 16 bits apart */
        int64_t hi = 0, lo = 0;
        for (int j = 0; j < 4; j++) {
            int64_t pr = (int64_t)o->m[i][j] * q[j];
            hi += sra64(pr, 16);
            lo += pr & 0xFFFF;
        }
#if SGPU_XF_MUTATION == 1
        int64_t v = hi;   /* mutation: no carry of the low parts */
#else
        int64_t v = hi + (lo >> 16);
#endif
#if SGPU_XF_MUTATION != 2
        if (v > SGPU_XF_HC_MAX || v < SGPU_XF_HC_MIN) {
            if (st)
                st->ovf_mat++;
            v = sat64(v, SGPU_XF_HC_MIN, SGPU_XF_HC_MAX);
        }
#endif
        r[i] = v;
    }
    struct sgpu_xf_hc h = { r[0], r[1], r[2], r[3] };
    return h;
}

/* guard band of the outcodes: 32 pixels inside the vertex range of the setup, thus a vertex that the CPU clip
 * puts on such a plane is always valid for sgpu_xf_project */
#define OC_GUARD_LO ((int64_t)SGPU_XF_VMIN + 32 * 16)
#define OC_GUARD_HI ((int64_t)SGPU_XF_VMAX + 1 - 32 * 16)

uint32_t sgpu_xf_outcode(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h)
{
    uint32_t c = 0;
    if (h->w <= 0)
        c |= SGPU_XF_OC_W;
    if (h->z < -h->w)
        c |= SGPU_XF_OC_NEAR;
    if (h->z > h->w)
        c |= SGPU_XF_OC_FAR;
    /* view volume: x < -hx w is x * 2^16 < -hx * w (hx in 16.16) */
    if (cmp_prod(h->x, 65536, -(int64_t)o->hx, h->w) < 0)
        c |= SGPU_XF_OC_LEFT;
    if (cmp_prod(h->x, 65536, (int64_t)o->hx, h->w) > 0)
        c |= SGPU_XF_OC_RIGHT;
    if (cmp_prod(h->y, 65536, -(int64_t)o->hy, h->w) < 0)
        c |= SGPU_XF_OC_TOP;
    if (cmp_prod(h->y, 65536, (int64_t)o->hy, h->w) > 0)
        c |= SGPU_XF_OC_BOT;
    /* guard band: screen x = ox + 16 x / w (28.4) < lo is 16 x < (lo - ox) w (for w > 0) */
    if (h->w > 0) {
        if (cmp_prod(h->x, 16, OC_GUARD_LO - o->ox, h->w) < 0)
            c |= SGPU_XF_OC_GL;
        if (cmp_prod(h->x, 16, OC_GUARD_HI - o->ox, h->w) > 0)
            c |= SGPU_XF_OC_GR;
        if (cmp_prod(h->y, 16, OC_GUARD_LO - o->oy, h->w) < 0)
            c |= SGPU_XF_OC_GT;
        if (cmp_prod(h->y, 16, OC_GUARD_HI - o->oy, h->w) > 0)
            c |= SGPU_XF_OC_GB;
    }
    return c;
}

/* smallest s with 2^s >= l (l in 16.16 pixels), and the largest s with 2^s <= l (-1 if l < 1 pixel) */
static int sh_up(uint32_t l)
{
    int s = 0;
    while (((uint64_t)65536 << s) < l)
        s++;
    return s;
}

static int sh_dn(uint32_t l)
{
    int s = -1;
    while (s < 31 && ((uint64_t)65536 << (s + 1)) <= l)
        s++;
    return s;
}

uint32_t sgpu_xf_clipcode(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h)
{
    uint32_t c = 0;
    if (h->w <= 0)
        c |= SGPU_XF_CC_W;
    if (h->z < -h->w)
        c |= SGPU_XF_OC_NEAR;
    if (h->z > h->w)
        c |= SGPU_XF_OC_FAR;
    for (int ax = 0; ax < 2; ax++) {
        uint32_t l = (uint32_t)(ax ? o->hy : o->hx);
        int s = h->w > 0 ? sh_up(l) : sh_dn(l);
#if SGPU_XF_MUTATION == 9
        s = sh_up(l);   /* mutation: the bound rounded up for W <= 0 too */
#endif
        if (s < 0)
            continue;
        /* |w| <= 2^47 and s <= 15 (hx, hy < 2^15 pixels): W 2^s fits into 63 bits */
        int64_t b = h->w * ((int64_t)1 << s), v = ax ? h->y : h->x;
        if (v < -b)
            c |= ax ? SGPU_XF_OC_TOP : SGPU_XF_OC_LEFT;
        if (v > b)
            c |= ax ? SGPU_XF_OC_BOT : SGPU_XF_OC_RIGHT;
    }
    return c;
}

static unsigned bad(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h, struct sgpu_xf_sv *v, unsigned why,
                    struct sgpu_xf_stat *st)
{
    v->x = INT32_MIN;
    v->y = (int32_t)why;
    v->z = 0;
    if (o->clip)
        v->y |= (int32_t)(sgpu_xf_clipcode(o, h) << 8);
    if (st) {
        if (why == SGPU_XF_BAD_W)
            st->bad_w++;
        else if (why == SGPU_XF_BAD_NEAR)
            st->bad_near++;
        else if (why == SGPU_XF_BAD_FAR)
            st->far_clamp++;
        else
            st->bad_guard++;
    }
    return why;
}

unsigned sgpu_xf_project(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h, struct sgpu_xf_sv *v,
                         struct sgpu_xf_stat *st)
{
    int64_t W = h->w, X = h->x, Y = h->y, Z = h->z;
    if (W <= 0)
        return bad(o, h, v, SGPU_XF_BAD_W, st);
#if SGPU_XF_MUTATION == 3
    if (Z < -W - 1)   /* mutation: near test one LSB too weak */
#else
    if (Z < -W)
#endif
        return bad(o, h, v, SGPU_XF_BAD_NEAR, st);
#if SGPU_XF_MUTATION != 10   /* mutation: the depth of a far vertex is clamped with the clip list too */
    if (o->clip && Z > W)
        return bad(o, h, v, SGPU_XF_BAD_FAR, st);
#endif
    int64_t g = sla64(W, 13);   /* W < 2^47, thus g < 2^60 */
    if (X > g || X < -g || Y > g || Y < -g)
        return bad(o, h, v, SGPU_XF_BAD_GUARD, st);
    if (Z > W) {
        Z = W;
        if (st)
            st->far_clamp++;
    }
    /* reciprocal: 24-bit mantissa of W, one exact division */
    int s = (int)bitlen64((uint64_t)W) - 24;
    int64_t m, Xs, Ys, Zs;
    if (s >= 0) {
        m = sra64(W, (unsigned)s);
        Xs = sra64(X, (unsigned)s);
        Ys = sra64(Y, (unsigned)s);
        Zs = sra64(Z, (unsigned)s);
    } else {
        m = sla64(W, (unsigned)-s);
        Xs = sla64(X, (unsigned)-s);
        Ys = sla64(Y, (unsigned)-s);
        Zs = sla64(Z, (unsigned)-s);
    }
    /* 2^23 < r <= 2^24 (2^47 / m, exact: the double estimate is off by one at most, the remainder corrects it) */
    int64_t r = (int32_t)((double)((uint64_t)1 << 47) / (double)(int32_t)m);   /* 32 bits: no library call on ARM */
    {
        int64_t rem = ((int64_t)1 << 47) - r * m;
        if (rem < 0)
            r--;
        else if (rem >= m)
            r++;
    }
#if SGPU_XF_MUTATION == 4
    int64_t sx = o->ox + sra64(Xs * r, 43);   /* mutation: floor instead of round */
#else
    int64_t sx = o->ox + sra64(Xs * r + ((int64_t)1 << 42), 43);
#endif
    int64_t sy = o->oy + sra64(Ys * r + ((int64_t)1 << 42), 43);
    if (sx < SGPU_XF_VMIN || sx > SGPU_XF_VMAX || sy < SGPU_XF_VMIN || sy > SGPU_XF_VMAX)
        return bad(o, h, v, SGPU_XF_BAD_GUARD, st);
    int64_t zn = sra64(Zs * r + ((int64_t)1 << 16), 17);
    zn = sat64(zn, -((int64_t)1 << 30), (int64_t)1 << 30);
    int64_t d = (int64_t)o->dz0 + sra64((int64_t)o->dzs * zn + ((int64_t)1 << 29), 30);
    d = sat64(d, (int64_t)o->dmin, (int64_t)o->dmax);
    v->x = (int32_t)sx;
    v->y = (int32_t)sy;
    v->z = (uint32_t)d;
    return 0;
}

/* log2(1 + i / 64) in Q24 and 2^(i / 16) in Q22 (round to nearest) */
static const int32_t log2_tab[65] = {
    0, 375270, 744810, 1108793, 1467383, 1820738, 2169009, 2512340,
    2850868, 3184728, 3514044, 3838941, 4159533, 4475935, 4788255, 5096595,
    5401057, 5701737, 5998727, 6292118, 6581994, 6868440, 7151536, 7431359,
    7707984, 7981483, 8251926, 8519380, 8783912, 9045584, 9304457, 9560591,
    9814042, 10064867, 10313120, 10558852, 10802114, 11042956, 11281425, 11517568,
    11751428, 11983051, 12212479, 12439752, 12664911, 12887994, 13109041, 13328087,
    13545168, 13760320, 13973576, 14184969, 14394532, 14602297, 14808293, 15012551,
    15215099, 15415967, 15615181, 15812769, 16008758, 16203172, 16396036, 16587377,
    16777216
};
static const uint32_t exp2_tab[17] = {
    4194304, 4380002, 4573921, 4776426, 4987896, 5208729, 5439339, 5680159,
    5931642, 6194258, 6468501, 6754886, 7053950, 7366255, 7692387, 8032959,
    8388608
};

uint32_t sgpu_xf_pow(uint32_t q, uint32_t e)
{
    if (e == 0)
        return 16384u;
    if (q == 0)
        return 0u;
    if (q >= 65536u)
        return 16384u;
    unsigned k = 0;
    uint32_t x = q;
    while (!(x & 0x8000u))
        x <<= 1, k++;   /* q = x 2^-k, 2^15 <= x < 2^16 */
    uint32_t m = x - 0x8000u, i = m >> 9, f = m & 0x1FFu;   /* 15 bits: 6 index, 9 fraction */
    int64_t l = log2_tab[i] + (((int64_t)(log2_tab[i + 1] - log2_tab[i]) * f + 256) >> 9);
    int64_t lg = ((int64_t)(k + 1u) << 24) - l;                          /* -log2(q / 65536) in Q24, > 0 */
    uint64_t t = ((uint64_t)lg * e + ((uint64_t)1 << 19)) >> 20;         /* e lg in Q20 */
    if ((t >> 20) >= 16u)
        return 0u;
    unsigned ip = (unsigned)(t >> 20);
    uint32_t r = (uint32_t)(t & 0xFFFFFu);
    if (r == 0)
        return (16384u + ((1u << ip) >> 1)) >> ip;
    /* 2^-(ip + r) = 2^-(ip + 1) 2^(1 - r): 1 - r in Q20 */
    uint32_t g = 0x100000u - r, j = g >> 16, d = g & 0xFFFFu;
    uint32_t y = exp2_tab[j] + (uint32_t)(((uint64_t)(exp2_tab[j + 1] - exp2_tab[j]) * d + 32768u) >> 16);   /* Q22 */
    unsigned sh = 9u + ip;   /* Q22 -> Q14, and 2^-(ip + 1) */
    return (y + (1u << (sh - 1u))) >> sh;
}

/* one channel of the light (step 7) */
static uint8_t light_ch(const struct sgpu_xf_obj *o, unsigned ch, const uint32_t dk[SGPU_XF_LIGHTS_MAX], unsigned nl,
                        unsigned cv, const uint32_t sk[SGPU_XF_LIGHTS_MAX], const uint32_t ak[SGPU_XF_LIGHTS_MAX])
{
    int64_t acc = (int64_t)o->amb[ch] << 14;
    for (unsigned k = 0; k < nl; k++)
        acc += (int64_t)dk[k] * o->light[k].d[ch] + (int64_t)ak[k] * o->full[k].amb[ch];
    if (o->flags & SGPU_XF_O_CMAT)
        acc = sra64(acc * (int64_t)cv * 257 + ((int64_t)1 << 15), 16);
    for (unsigned k = 0; k < nl; k++)
        acc += (int64_t)sk[k] * o->spec[k].s[ch];   /* not scaled by the color of the vertex */
    int64_t v = ((int64_t)o->em[ch] << 14) + acc;
#if SGPU_XF_MUTATION == 5
    int64_t c = sra64(v * 256 + ((int64_t)1 << 27), 28);   /* mutation: 256 instead of 255 */
#else
    int64_t c = sra64(v * 255 + ((int64_t)1 << 27), 28);
#endif
    return (uint8_t)(c > 255 ? 255 : c < 0 ? 0 : c);
}

/* round(131072 / sqrt(1 + j / 16)) */
static const uint32_t rsqrt_tab[49] = {
    131072, 127159, 123576, 120280, 117234, 114409, 111779, 109322, 107020, 104858,
    102821, 100899, 99081, 97358, 95721, 94165, 92682, 91267, 89915, 88621,
    87381, 86192, 85051, 83953, 82897, 81880, 80899, 79953, 79039, 78156,
    77302, 76475, 75674, 74898, 74146, 73415, 72706, 72016, 71347, 70695,
    70061, 69444, 68842, 68256, 67685, 67128, 66585, 66054, 65536
};

void sgpu_xf_norm_fast(const int64_t v[3], int32_t u[3], uint64_t *len)
{
    uint64_t a[3], mx = 0, m[3], s = 0;
    for (int i = 0; i < 3; i++) {
        a[i] = v[i] < 0 ? 0u - (uint64_t)v[i] : (uint64_t)v[i];
        mx = a[i] > mx ? a[i] : mx;
    }
    int e = mx ? (int)bitlen64(mx) - 16 : -15;
    for (int i = 0; i < 3; i++) {
        m[i] = e >= 0 ? a[i] >> e : a[i] << -e;
        s += m[i] * m[i];
    }
    unsigned h = s >= (uint64_t)1 << 32;
    uint32_t t = (uint32_t)(s >> (2u * h));
    uint32_t j = t >> 26 > 16u ? (t >> 26) - 16u : 0u, f = t >> 16 & 1023u;
    uint32_t r = rsqrt_tab[j] - (((rsqrt_tab[j] - rsqrt_tab[j + 1]) * f + 512u) >> 10);
    for (int i = 0; i < 3; i++) {
        int32_t q = (int32_t)((m[i] * r + ((uint64_t)1 << (15u + h))) >> (16u + h));
        u[i] = v[i] < 0 ? -q : q;
    }
    unsigned k = (unsigned)(32 + (int)h - e);
    uint64_t l = (s * r + ((uint64_t)1 << (k - 1u))) >> k;   /* 32 + h - e >= 2: e <= 30 */
    *len = !mx ? 0u : l > ((uint64_t)1 << 47) - 1u ? ((uint64_t)1 << 47) - 1u : l;
}

/* round(a b / 2^16), a < 2^31, b < 2^53, saturated at 2^42 */
static uint64_t mul16sat(uint32_t a, uint64_t b)
{
    const uint64_t hi = b >> 26, lo = b & 0x3FFFFFFu;
    uint64_t ph = (uint64_t)a * hi;   /* hi < 2^27 */
    if (ph >= (uint64_t)1 << 32)
        return (uint64_t)1 << 42;
    uint64_t r = (ph << 10) + (((uint64_t)a * lo + 0x8000u) >> 16);
    return r > (uint64_t)1 << 42 ? (uint64_t)1 << 42 : r;
}

/* the factor att spot (Q24, <= 2^24) of positional light k at the position p; u: the unit vector to the light, Q16 */
static uint32_t light_factor(const struct sgpu_xf_obj *o, unsigned k, const int32_t p[3], int32_t u[3])
{
    int64_t d[3];
    for (int i = 0; i < 3; i++)
        d[i] = (int64_t)o->full[k].p[i] - p[i];
    uint64_t len;
    sgpu_xf_norm_fast(d, u, &len);
    const uint64_t lh = len >> 16, ll = len & 0xFFFFu;   /* len < 2^33 */
    uint64_t sq = (lh * lh << 16) + 2u * lh * ll + ((ll * ll + 0x8000u) >> 16);   /* round(len^2 / 2^16) */
    uint64_t den = o->full[k].k[0] + mul16sat(o->full[k].k[1], len) + mul16sat(o->full[k].k[2], sq);
    if (den > (uint64_t)1 << 41)   /* att = 0 */
        den = ((uint64_t)1 << 41) + 1u;
    uint64_t att = !den ? (uint64_t)1 << 24 : (((uint64_t)1 << 40) + den / 2u) / den;
    if (att > (uint64_t)1 << 24)
        att = (uint64_t)1 << 24;
    uint32_t spot = 16384u;
    if (o->spot_mask >> k & 1u) {
        int64_t ca = -((int64_t)u[0] * o->full[k].s[0] + (int64_t)u[1] * o->full[k].s[1] + (int64_t)u[2] * o->full[k].s[2]);
#if SGPU_XF_MUTATION == 12
        ca = -ca;   /* mutation: the sign of the spot angle */
#endif
        spot = ca < (int64_t)o->full[k].cut << 16 ? 0u
             : sgpu_xf_pow((uint32_t)(ca >> 14 > 65536 ? 65536 : ca >> 14), o->full[k].sexp);
    }
    return (uint32_t)((att * spot + 8192u) >> 14);
}

void sgpu_xf_light(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int16_t n[3],
                   struct sgpu_xf_rgba cv, struct sgpu_xf_rgba *front, struct sgpu_xf_rgba *back)
{
    sgpu_xf_light_at(cfg, o, NULL, n, cv, front, back);
}

void sgpu_xf_light_at(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[3], const int16_t n[3],
                      struct sgpu_xf_rgba cv, struct sgpu_xf_rgba *front, struct sgpu_xf_rgba *back)
{
    if (!(o->flags & (SGPU_XF_O_LIGHT_V | SGPU_XF_O_LIGHT_F))) {
        *front = cv;
        if (back)
            *back = cv;
        return;
    }
    unsigned nl = o->nlights;
    if (nl > cfg->lights)
        nl = cfg->lights;
    if (nl > SGPU_XF_LIGHTS_MAX)
        nl = SGPU_XF_LIGHTS_MAX;
    uint32_t df[SGPU_XF_LIGHTS_MAX], db[SGPU_XF_LIGHTS_MAX];
    uint32_t sf[SGPU_XF_LIGHTS_MAX] = { 0 }, sb[SGPU_XF_LIGHTS_MAX] = { 0 }, ak[SGPU_XF_LIGHTS_MAX] = { 0 };
    for (unsigned k = 0; k < nl; k++) {
        if (p && (o->full_mask >> k & 1u)) {   /* a positional light */
            int32_t u[3];
            const uint64_t f = light_factor(o, k, p, u);
            df[k] = db[k] = 0;
            if (!f)
                continue;
            int64_t dot = (int64_t)n[0] * u[0] + (int64_t)n[1] * u[1] + (int64_t)n[2] * u[2];   /* Q30 */
            int64_t x = (dot < 0 ? -dot : dot) >> 16;
            uint32_t y = (uint32_t)(((uint64_t)(x > 65535 ? 65535 : x) * f + (1u << 23)) >> 24);
            *(dot > 0 ? &df[k] : &db[k]) = y;
#if SGPU_XF_MUTATION == 13
            ak[k] = 16384u;   /* mutation: the ambient term without the factor */
#else
            ak[k] = (uint32_t)((f + 512u) >> 10);
#endif
            if ((o->spec_mask >> k & 1u) && dot) {
                int64_t hv[3];
                int32_t h[3];
                uint64_t len;
                for (int i = 0; i < 3; i++)
                    hv[i] = (int64_t)u[i] + (int64_t)o->eye[i] * 4;
                sgpu_xf_norm_fast(hv, h, &len);
                int64_t nh = (int64_t)n[0] * h[0] + (int64_t)n[1] * h[1] + (int64_t)n[2] * h[2];
                nh = dot > 0 ? nh : -nh;
                nh = nh > 0 ? nh >> 14 : 0;
                uint32_t sp = sgpu_xf_pow((uint32_t)(nh > 65536 ? 65536 : nh), o->shin);
                *(dot > 0 ? &sf[k] : &sb[k]) = (uint32_t)((sp * f + (1u << 23)) >> 24);
            }
            continue;
        }
        int64_t dot = (int64_t)n[0] * o->light[k].l[0] + (int64_t)n[1] * o->light[k].l[1] +
                      (int64_t)n[2] * o->light[k].l[2];
        int64_t f = dot > 0 ? dot >> 14 : 0, b = dot < 0 ? (-dot) >> 14 : 0;
#if SGPU_XF_MUTATION == 6
        f = dot >> 14;   /* mutation: no max(0, n . L) */
        if (f < 0)
            f = 0x10000 + f;
#endif
        df[k] = (uint32_t)(f > 0xFFFF ? 0xFFFF : f);
        db[k] = (uint32_t)(b > 0xFFFF ? 0xFFFF : b);
        if ((o->spec_mask >> k & 1u) && dot) {
            int64_t nh = (int64_t)n[0] * o->spec[k].h[0] + (int64_t)n[1] * o->spec[k].h[1] +
                         (int64_t)n[2] * o->spec[k].h[2];   /* Q28 */
#if SGPU_XF_MUTATION == 11
            int64_t s1 = nh;   /* mutation: the same sign for both sides */
#else
            int64_t s1 = dot > 0 ? nh : -nh;
#endif
            /* the side that the light reaches: the front (dot > 0) or the back color */
            s1 = s1 > 0 ? s1 >> 12 : 0;
            uint32_t sp = sgpu_xf_pow((uint32_t)(s1 > 65536 ? 65536 : s1), o->shin);
            if (dot > 0)
                sf[k] = sp;
            else
                sb[k] = sp;
        }
    }
    unsigned cm = (o->flags & SGPU_XF_O_CMAT) != 0;
    uint8_t a = cm ? cv.a : o->alpha8;
    front->r = light_ch(o, 0, df, nl, cv.r, sf, ak);
    front->g = light_ch(o, 1, df, nl, cv.g, sf, ak);
    front->b = light_ch(o, 2, df, nl, cv.b, sf, ak);
    front->a = a;
    if (back) {
        if (o->flags & SGPU_XF_O_TWO_SIDE) {
            back->r = light_ch(o, 0, db, nl, cv.r, sb, ak);
            back->g = light_ch(o, 1, db, nl, cv.g, sb, ak);
            back->b = light_ch(o, 2, db, nl, cv.b, sb, ak);
            back->a = a;
        } else {
            *back = *front;
        }
    }
}

/* div255 of sgpu_list.h: (t + (t >> 8)) >> 8, t = x + 128 */
static unsigned div255(unsigned x)
{
    unsigned t = x + 128u;
    return (t + (t >> 8)) >> 8;
}

uint32_t sgpu_xf_premul(struct sgpu_xf_rgba c, unsigned fs)
{
    if (fs >= 255)
        return (uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b;
    return (uint32_t)div255(c.r * fs) << 16 | (uint32_t)div255(c.g * fs) << 8 | div255(c.b * fs);
}

/* sgpu_xf_vertex: fs is the mode SGPU_XF_FS_* for the alpha of the vertex (sgpu_xf_vpass_obj with valpha) */
#define VALPHA_FS 0x100u

static void out_rec(uint32_t out[4], const struct sgpu_xf_sv *v, uint32_t c)
{
    out[0] = (uint32_t)v->x;
    out[1] = (uint32_t)v->y;
    out[2] = v->z;
    out[3] = v->x == INT32_MIN ? 0u : c;
}

unsigned sgpu_xf_vertex(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const uint32_t rec[8],
                        unsigned fs, uint32_t out[4], uint32_t back[4], struct sgpu_xf_stat *st)
{
    int32_t p[4] = { (int32_t)rec[0], (int32_t)rec[1], (int32_t)rec[2], 65536 };
    if (st)
        st->vertices++;
    struct sgpu_xf_hc h = sgpu_xf_matrix(cfg, o, p, st);
    struct sgpu_xf_sv v;
    unsigned why = sgpu_xf_project(o, &h, &v, st);
    int16_t n[3] = { (int16_t)(rec[3] & 0xFFFFu), (int16_t)(rec[3] >> 16), (int16_t)(rec[4] & 0xFFFFu) };
    struct sgpu_xf_rgba cv = { (uint8_t)rec[5], (uint8_t)(rec[5] >> 8), (uint8_t)(rec[5] >> 16),
                               (uint8_t)(rec[5] >> 24) };
    struct sgpu_xf_rgba f, b;
    struct sgpu_xf_obj ov = *o;
    uint32_t va = 0;
    ov.flags &= ~SGPU_XF_O_LIGHT_F;   /* the V-pass lights only with SGPU_XF_O_LIGHT_V */
    sgpu_xf_light_at(cfg, &ov, p, n, cv, &f, &b);
    if (o->fog) {   /* G_XF_FOG: both sides, before the premultiplication */
        unsigned ff = sgpu_xf_fog_f(o, sgpu_xf_fog_e(cfg, o, p));
        f = sgpu_xf_fog_mix(o, f, ff);
        b = sgpu_xf_fog_mix(o, b, ff);
    }
    if (fs & VALPHA_FS) {
        /* the alpha of the vertex (the color alpha; with LIGHT_V and without CMAT that of the object), also for a
         * vertex that is not valid: the same for both sides */
        va = (uint32_t)f.a << 24;
        fs = sgpu_xf_fs(fs & 3u, f.a);
    }
    out_rec(out, &v, sgpu_xf_premul(f, fs));
    out[3] |= va;
    if (back) {
        out_rec(back, &v, sgpu_xf_premul(b, fs));
        back[3] |= va;
    }
    return why;
}

unsigned sgpu_xf_vertex_p16(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const uint32_t rec[4],
                            uint32_t out[4], struct sgpu_xf_stat *st)
{
    int32_t p[4] = { (int32_t)rec[0], (int32_t)rec[1], (int32_t)rec[2], 65536 };
    if (st)
        st->vertices++;
    struct sgpu_xf_hc h = sgpu_xf_matrix(cfg, o, p, st);
    struct sgpu_xf_sv v;
    unsigned why = sgpu_xf_project(o, &h, &v, st);
    out_rec(out, &v, 0);
    return why;
}

/* ---------------------------------------------------------------- F-pass -- */

int64_t sgpu_xf_det(const int32_t v0[2], const int32_t v1[2], const int32_t v2[2])
{
    return ((int64_t)v1[0] - v0[0]) * ((int64_t)v2[1] - v0[1]) - ((int64_t)v2[0] - v0[0]) * ((int64_t)v1[1] - v0[1]);
}

int sgpu_xf_front(const struct sgpu_xf_obj *o, int64_t det)
{
    /* window area a (y up) has the sign of -det (y down); front: a > 0 for CCW, -a > 0 for CW */
#if SGPU_XF_MUTATION == 7
    return (o->flags & SGPU_XF_O_FRONT_CW) ? det >= 0 : det <= 0;   /* mutation: det 0 is a front face */
#else
    return (o->flags & SGPU_XF_O_FRONT_CW) ? det > 0 : det < 0;
#endif
}

int sgpu_xf_cull(const struct sgpu_xf_obj *o, int64_t det)
{
    int f = sgpu_xf_front(o, det);
    return f ? (o->flags & SGPU_XF_O_CULL_FRONT) != 0 : (o->flags & SGPU_XF_O_CULL_BACK) != 0;
}

unsigned sgpu_xf_provoking(unsigned mode, unsigned i)
{
    return mode == 0 ? 3u * i + 2u : i + 2u;
}

void sgpu_xf_tri_vertices(unsigned mode, unsigned i, unsigned v[3])
{
    if (mode == 0) {
        v[0] = 3u * i, v[1] = 3u * i + 1u, v[2] = 3u * i + 2u;
    } else if (mode == 1) {
        if (i & 1u)
            v[0] = i + 1u, v[1] = i, v[2] = i + 2u;
        else
            v[0] = i, v[1] = i + 1u, v[2] = i + 2u;
    } else {
        v[0] = 0, v[1] = i + 1u, v[2] = i + 2u;
    }
}

uint32_t sgpu_xf_depth_key(const struct sgpu_xf_obj *o, const uint32_t z[3])
{
    uint32_t s = (z[0] >> 16) + (z[1] >> 16) + (z[2] >> 16);
    return (3u * 0xFFFFu - s) >> o->key_shift;
}

uint32_t sgpu_xf_order(const struct sgpu_xf_obj *o, uint32_t face, uint32_t key, struct sgpu_xf_stat *st)
{
    uint64_t v = o->order_base;
    if (o->order_mode == SGPU_XF_ORDER_INDEX)
        v += face;
    else if (o->order_mode == SGPU_XF_ORDER_DEPTH)
        v += key;
#if SGPU_XF_MUTATION != 8
    if (v > o->order_max) {
        if (st)
            st->order_ovf++;
        v = o->order_max;
    }
#endif
    return (uint32_t)v & 0xFFFFu;
}

void sgpu_xf_face_normal(const int32_t p0[3], const int32_t p1[3], const int32_t p2[3], int16_t n[3])
{
    int64_t a[3], b[3], c[3];
    uint64_t mx = 0;
    for (int i = 0; i < 3; i++) {
        a[i] = (int64_t)p1[i] - p0[i];
        b[i] = (int64_t)p2[i] - p0[i];
        mx |= absu64(a[i]) | absu64(b[i]);
    }
    unsigned sh = bitlen64(mx) > 30 ? bitlen64(mx) - 30 : 0;
    for (int i = 0; i < 3; i++) {
        a[i] = sra64(a[i], sh);
        b[i] = sra64(b[i], sh);
    }
    c[0] = a[1] * b[2] - a[2] * b[1];
    c[1] = a[2] * b[0] - a[0] * b[2];
    c[2] = a[0] * b[1] - a[1] * b[0];
    /* the cross product to a bit length of 30 (right or left shift): the relative error of isqrt stays below
     * 2^-29 */
    mx = absu64(c[0]) | absu64(c[1]) | absu64(c[2]);
    unsigned bl = bitlen64(mx);
    uint64_t l2 = 0;
    for (int i = 0; i < 3; i++) {
        c[i] = bl > 30 ? sra64(c[i], bl - 30) : sla64(c[i], 30 - bl);
        l2 += (uint64_t)(c[i] * c[i]);
    }
    uint32_t s = sgpu_xf_isqrt64(l2);
    for (int i = 0; i < 3; i++) {
        if (!s) {
            n[i] = 0;
            continue;
        }
        int64_t num = sla64(c[i], 14), q;
        /* round half away from zero */
        q = num >= 0 ? (num + (int64_t)(s / 2u)) / (int64_t)s : -((-num + (int64_t)(s / 2u)) / (int64_t)s);
        n[i] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
    }
}

unsigned sgpu_xf_classify(const uint32_t oc[3], unsigned badm, struct sgpu_xf_stat *st)
{
    if (st)
        st->faces++;
    if (oc[0] & oc[1] & oc[2] & (SGPU_XF_OC_VIEW | SGPU_XF_OC_GUARD | SGPU_XF_OC_W)) {
        if (st)
            st->outside++;
        return 1;
    }
    if (badm & 7u) {
        if (st)
            st->clip++;
        return 2;
    }
    return 0;
}

/* ------------------------------------------------------ screen helpers -- */

uint32_t sgpu_xf_outcode_sv(const struct sgpu_xf_obj *o, const struct sgpu_xf_sv *v)
{
    int64_t ex = (int64_t)(o->hx >> 12), ey = (int64_t)(o->hy >> 12);
    uint32_t c = 0;
    if ((int64_t)v->x < (int64_t)o->ox - ex)
        c |= SGPU_XF_OC_LEFT;
    if ((int64_t)v->x > (int64_t)o->ox + ex)
        c |= SGPU_XF_OC_RIGHT;
    if ((int64_t)v->y < (int64_t)o->oy - ey)
        c |= SGPU_XF_OC_TOP;
    if ((int64_t)v->y > (int64_t)o->oy + ey)
        c |= SGPU_XF_OC_BOT;
    return c;
}

unsigned sgpu_xf_cpu_vertex(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[4],
                            struct sgpu_xf_hc *h, uint32_t *oc, struct sgpu_xf_sv *v, struct sgpu_xf_stat *st)
{
    /* The matrix: without a clamp of the input and with each |m| < 2^30 (|q| <= 2^31), the sum of the 4 products fits
     * into 64 bits (|sum| <= 2^63 - 2^33) and its floor / 2^16 is the one of the high and low parts of the model, and
     * |h| <= 2^47 - 2^17: no saturation. Else (a clamp counts in st): the model. */
    int fast = 1;
    if (cfg->coord_w < 32) {
        const int32_t hi = (int32_t)(((uint32_t)1 << (cfg->coord_w - 1)) - 1u), lo = -hi - 1;
        for (int j = 0; j < 4; j++)
            fast &= p[j] <= hi && p[j] >= lo;
    }
    uint32_t big = 0;   /* bit 31: an element outside -2^30 .. 2^30 - 1 */
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            big |= (uint32_t)o->m[i][j] + (1u << 30);
    fast &= big < (1u << 31);
    int64_t r[4];
    for (int i = 0; i < 4 && fast; i++) {
        int64_t s = 0;
        for (int j = 0; j < 4; j++)
            s += (int64_t)o->m[i][j] * p[j];
        r[i] = sra64(s, 16);
    }
    if (fast)
        h->x = r[0], h->y = r[1], h->z = r[2], h->w = r[3];
    else
        *h = sgpu_xf_matrix(cfg, o, p, st);
    unsigned bad = sgpu_xf_project(o, h, v, st);
    if (bad) {
        *oc = sgpu_xf_outcode(o, h);
        return bad;
    }
    /* A valid vertex: w > 0, z >= -w, |x|, |y| <= 2^13 w. Its screen position is within 0.54 of the quotient
     * ox + 16 x / w (|16 x / w| <= 2^17; the 24-bit mantissa of w and the reciprocal: 2^-22 relative, the shift of x
     * 2^-19, the rounding 1/2): a guard bit of the model (16 x < (lo - ox) w) follows from it, except on the bound
     * itself. */
    const int64_t sx = v->x, sy = v->y;
    if (sx == OC_GUARD_LO || sx == OC_GUARD_HI || sy == OC_GUARD_LO || sy == OC_GUARD_HI) {
        *oc = (sgpu_xf_outcode(o, h) & ~(uint32_t)(SGPU_XF_OC_LEFT | SGPU_XF_OC_RIGHT | SGPU_XF_OC_TOP | SGPU_XF_OC_BOT)) |
              sgpu_xf_outcode_sv(o, v);
        return 0;
    }
    *oc = (h->z > h->w ? SGPU_XF_OC_FAR : 0u) | (sx < OC_GUARD_LO ? SGPU_XF_OC_GL : 0u) |
          (sx > OC_GUARD_HI ? SGPU_XF_OC_GR : 0u) | (sy < OC_GUARD_LO ? SGPU_XF_OC_GT : 0u) |
          (sy > OC_GUARD_HI ? SGPU_XF_OC_GB : 0u) | sgpu_xf_outcode_sv(o, v);
    return 0;
}

/* first line with a center at or below y (28.4), as line_of of sgpu_tri.c */
static int32_t xf_line_of(int32_t y)
{
    return (int32_t)((uint32_t)(y + 7 + 0x100000) >> 4) - 0x10000;
}

int sgpu_xf_visible(const int32_t v[3][2], unsigned width, unsigned height, unsigned *y0)
{
    int32_t xmin = INT32_MAX, xmax = INT32_MIN, ymin = INT32_MAX, ymax = INT32_MIN;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 2; j++)
            if (v[i][j] < SGPU_XF_VMIN || v[i][j] > SGPU_XF_VMAX)
                return 0;
        xmin = v[i][0] < xmin ? v[i][0] : xmin;
        xmax = v[i][0] > xmax ? v[i][0] : xmax;
        ymin = v[i][1] < ymin ? v[i][1] : ymin;
        ymax = v[i][1] > ymax ? v[i][1] : ymax;
    }
    int32_t ly = xf_line_of(ymin);
    if (y0)
        *y0 = ly < 0 ? 0u : ly > 0x1FFF ? 0x1FFFu : (unsigned)ly;
    if (xmax <= 8 - 16 || (int64_t)xmin > 16 * (int64_t)width + 8)
        return 0;
    int32_t nt = ly, nb = xf_line_of(ymax);
    if (nb <= nt || nb <= 0 || (int64_t)nt >= (int64_t)height)
        return 0;
    return sgpu_xf_det(v[0], v[1], v[2]) != 0;
}

/* ----------------------------------------------------------- job model -- */

uint32_t sgpu_xf_caps2(const struct sgpu_xf_hw *hw)
{
    return (hw->coord_w & 0xFFu) | (hw->lights & 0xFu) << 8 | (hw->light_v ? 1u : 0u) << 12 |
           (hw->light_f ? 1u : 0u) << 13 | (hw->cliplist ? 1u : 0u) << 15 | (hw->two_side ? 1u : 0u) << 16 |
           (hw->face_normal ? 1u : 0u) << 17 | (hw->muls >= 12 ? 2u : hw->muls >= 3 ? 1u : 0u) << 18 |
           (hw->lmuls >= 3 ? 1u : 0u) << 20 | (hw->valpha ? 1u : 0u) << 21 | (hw->zfunc ? 1u : 0u) << 22 |
           (hw->vstore_log2 & 0xFu) << 24 | (hw->alpha_test ? 1u : 0u) << 29 |
           (hw->light_spec ? 1u : 0u) << 14 | (hw->clipx ? 1u : 0u) << 23 |
           (hw->light_full ? 1u : 0u) << 28;
}

void sgpu_xf_hw_from_caps2(uint32_t c, struct sgpu_xf_hw *hw)
{
    hw->coord_w = c & 0xFFu;
    hw->lights = (c >> 8) & 0xFu;
    hw->light_v = (c >> 12) & 1u;
    hw->light_f = (c >> 13) & 1u;
    hw->cliplist = (c >> 15) & 1u;
    hw->two_side = (c >> 16) & 1u;
    hw->face_normal = (c >> 17) & 1u;
    hw->muls = ((c >> 18) & 3u) == 2u ? 12u : ((c >> 18) & 3u) ? 3u : 1u;
    hw->lmuls = ((c >> 20) & 1u) ? 3u : 1u;
    hw->valpha = (c >> 21) & 1u;
    hw->zfunc = (c >> 22) & 1u;
    hw->vstore_log2 = (c >> 24) & 0xFu;
    hw->alpha_test = (c >> 29) & 1u;
    hw->light_spec = (c >> 14) & 1u;
    hw->clipx = (c >> 23) & 1u;
    hw->light_full = (c >> 28) & 1u;
    hw->raster = hw->fog = hw->fog_exp = hw->pofs = hw->copy = 0;   /* CAPS3 (_XF_RASTER ... _XF_POFS, _XF_COPY): the caller */
}

void sgpu_xf_desc_pack(const struct sgpu_xf_desc *d, uint32_t w[SGPU_XF_DESC_WORDS])
{
    sgpu_xf_desc_pack_o(&d->o, d, w);
}

void sgpu_xf_desc_pack_o(const struct sgpu_xf_obj *o, const struct sgpu_xf_desc *d, uint32_t w[SGPU_XF_DESC_WORDS])
{
    for (unsigned i = 0; i < SGPU_XF_DESC_WORDS; i++)
        w[i] = 0;
    w[0] = (o->flags & 0xFFFFu) | (o->order_mode & 3u) << SGPU_XF_D0_OMODE_SH | (d->ext ? SGPU_XF_D0_EXT : 0u) |
           (o->ext2 ? SGPU_XF_D0_EXT2 : 0u) | (d->copy ? SGPU_XF_D0_COPY : 0u) | (d->rec_type & 3u) << SGPU_XF_D0_REC_SH |
           (d->prim & 3u) << SGPU_XF_D0_PRIM_SH | (d->idx_type & 3u) << SGPU_XF_D0_IDX_SH |
           (o->nlights & 0xFu) << SGPU_XF_D0_NL_SH | (o->key_shift & 0xFu) << SGPU_XF_D0_KEY_SH;
    w[1] = (o->order_base & 0xFFFFu) | (o->order_max & 0xFFFFu) << 16;
    w[2] = (d->alpha & 0xFFu) | (d->fs_mode & 3u) << SGPU_XF_D2_FS_SH | (d->a_mode & 3u) << SGPU_XF_D2_A_SH |
           (d->eflags & 7u) << SGPU_XF_D2_EF_SH | (d->bank & 7u) << SGPU_XF_D2_BANK_SH |
           (d->clip ? SGPU_XF_D2_CLIP : 0u) | (d->valpha ? SGPU_XF_D2_VALPHA : 0u) |
           (d->zfunc & 7u) << SGPU_XF_D2_ZFUNC_SH;
    w[3] = (d->scr_w & 0xFFFFu) | (d->scr_h & 0xFFFFu) << 16;
    for (int r = 0; r < 4; r++)
        for (int j = 0; j < 4; j++)
            w[4 + 4 * r + j] = (uint32_t)o->m[r][j];
    w[20] = (uint32_t)o->ox, w[21] = (uint32_t)o->oy, w[22] = (uint32_t)o->hx, w[23] = (uint32_t)o->hy;
    w[24] = o->dz0, w[25] = (uint32_t)o->dzs, w[26] = o->dmin, w[27] = o->dmax;
    w[28] = (uint32_t)o->amb[0] | (uint32_t)o->amb[1] << 16;
    w[29] = (uint32_t)o->amb[2] | (uint32_t)o->em[0] << 16;
    w[30] = (uint32_t)o->em[1] | (uint32_t)o->em[2] << 16;
    w[31] = d->color;
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++) {
        const struct sgpu_xf_light *l = &o->light[k];
        w[32 + 3 * k] = (uint16_t)l->l[0] | (uint32_t)(uint16_t)l->l[1] << 16;
        w[33 + 3 * k] = (uint16_t)l->l[2] | (uint32_t)l->d[0] << 16;
        w[34 + 3 * k] = (uint32_t)l->d[1] | (uint32_t)l->d[2] << 16;
    }
    if (o->fog)
        w[0] |= SGPU_XF_D0_FOG | (o->fog_mode & 3u) << SGPU_XF_D0_FOGM_SH;
    if (d->raster) {
        w[0] |= SGPU_XF_D0_RASTER;
        w[53] = d->rcont & SGPU_XF_R_CONT, w[54] = d->rword & SGPU_XF_R_WORD, w[55] = d->rpofs & SGPU_XF_R_POFS;
    }
    w[56] = d->vaddr, w[57] = d->nrec, w[58] = d->iaddr, w[59] = d->nidx;
    w[60] = d->rebase & 0xFFFFu, w[61] = d->oaddr, w[62] = d->next;
    w[63] = (d->bias & 0xFFFFu) | (d->atest ? SGPU_XF_D63_AT_EN | (d->afunc & 7u) << SGPU_XF_D63_AF_SH |
                                              (d->aref & 0xFFu) << SGPU_XF_D63_AREF_SH : 0u);
}

unsigned sgpu_xf_desc_unpack(const uint32_t w[SGPU_XF_DESC_WORDS], const struct sgpu_xf_hw *hw,
                             struct sgpu_xf_desc *d)
{
    struct sgpu_xf_obj *o = &d->o;
    unsigned e = 0;
    o->flags = w[0] & SGPU_XF_D0_FLAGS;
    o->order_mode = (w[0] >> SGPU_XF_D0_OMODE_SH) & 3u;
    d->ext = (w[0] & SGPU_XF_D0_EXT) != 0;
    o->ext2 = (w[0] & SGPU_XF_D0_EXT2) != 0;
    o->full_mask = o->spot_mask = 0;
    memset(o->full, 0, sizeof o->full);
    memset(o->eye, 0, sizeof o->eye);
    o->spec_mask = 0, o->shin = 0;
    memset(o->spec, 0, sizeof o->spec);
    o->fog = (w[0] & SGPU_XF_D0_FOG) != 0;
    o->fog_mode = (w[0] & SGPU_XF_D0_FOGM) >> SGPU_XF_D0_FOGM_SH;
    memset(o->fog_row, 0, sizeof o->fog_row);
    memset(o->fog_c, 0, sizeof o->fog_c);
    o->fog_k = 0, o->fog_dsh = 0, o->fog_sh = 0, o->fog_a = 0;
    d->rec_type = (w[0] >> SGPU_XF_D0_REC_SH) & 3u;
    d->prim = (w[0] >> SGPU_XF_D0_PRIM_SH) & 3u;
    d->idx_type = (w[0] >> SGPU_XF_D0_IDX_SH) & 3u;
    o->nlights = (uint8_t)((w[0] >> SGPU_XF_D0_NL_SH) & 0xFu);
    o->key_shift = (w[0] >> SGPU_XF_D0_KEY_SH) & 0xFu;
    o->order_base = w[1] & 0xFFFFu;
    o->order_max = w[1] >> 16;
    d->alpha = w[2] & 0xFFu;
    o->alpha8 = (uint8_t)d->alpha;
    d->fs_mode = (w[2] >> SGPU_XF_D2_FS_SH) & 3u;
    d->a_mode = (w[2] >> SGPU_XF_D2_A_SH) & 3u;
    d->eflags = (w[2] >> SGPU_XF_D2_EF_SH) & 7u;
    d->bank = (w[2] >> SGPU_XF_D2_BANK_SH) & 7u;
    d->clip = (w[2] & SGPU_XF_D2_CLIP) != 0;
    o->clip = d->clip;
    d->valpha = (w[2] & SGPU_XF_D2_VALPHA) != 0;
    d->zfunc = (w[2] >> SGPU_XF_D2_ZFUNC_SH) & 7u;
    d->scr_w = w[3] & 0xFFFFu;
    d->scr_h = w[3] >> 16;
    for (int r = 0; r < 4; r++)
        for (int j = 0; j < 4; j++)
            o->m[r][j] = (int32_t)w[4 + 4 * r + j];
    o->ox = (int32_t)w[20], o->oy = (int32_t)w[21], o->hx = (int32_t)w[22], o->hy = (int32_t)w[23];
    o->dz0 = w[24], o->dzs = (int32_t)w[25], o->dmin = w[26], o->dmax = w[27];
    o->amb[0] = (uint16_t)w[28], o->amb[1] = (uint16_t)(w[28] >> 16), o->amb[2] = (uint16_t)w[29];
    o->em[0] = (uint16_t)(w[29] >> 16), o->em[1] = (uint16_t)w[30], o->em[2] = (uint16_t)(w[30] >> 16);
    d->color = w[31];
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++) {
        struct sgpu_xf_light *l = &o->light[k];
        l->l[0] = (int16_t)(w[32 + 3 * k] & 0xFFFFu);
        l->l[1] = (int16_t)(w[32 + 3 * k] >> 16);
        l->l[2] = (int16_t)(w[33 + 3 * k] & 0xFFFFu);
        l->d[0] = (uint16_t)(w[33 + 3 * k] >> 16);
        l->d[1] = (uint16_t)w[34 + 3 * k];
        l->d[2] = (uint16_t)(w[34 + 3 * k] >> 16);
    }
    d->vaddr = w[56], d->nrec = w[57], d->iaddr = w[58], d->nidx = w[59];
    d->rebase = w[60] & 0xFFFFu, d->oaddr = w[61], d->next = w[62] & ~0x3Fu, d->bias = w[63] & 0xFFFFu;
    d->atest = (w[63] & SGPU_XF_D63_AT_EN) != 0;
    d->afunc = (w[63] >> SGPU_XF_D63_AF_SH) & 7u;
    d->aref = (w[63] >> SGPU_XF_D63_AREF_SH) & 0xFFu;
    d->raster = (w[0] & SGPU_XF_D0_RASTER) != 0;
    d->rcont = d->rword = d->rpofs = 0;
    d->copy = (w[0] & SGPU_XF_D0_COPY) != 0;
    if (d->raster) {
        d->rcont = w[53], d->rword = w[54], d->rpofs = w[55];
        memset(&o->light[7], 0, sizeof o->light[7]);
        if ((w[53] & ~SGPU_XF_R_CONT) || (w[54] & ~SGPU_XF_R_WORD) || (w[55] & ~SGPU_XF_R_POFS))
            e |= SGPU_XF_DERR_RSV;
        if ((w[55] & SGPU_XF_R_POFS) && !hw->pofs)
            e |= SGPU_XF_DERR_OPT;
    }
    /* reserved fields */
    if ((w[0] & SGPU_XF_D0_RSV) || o->fog_mode == 3u || o->order_mode == 3u || d->rec_type > 1u || d->prim == 3u ||
        (w[2] & SGPU_XF_D2_RSV) || (w[56] & 0x3Fu) || (w[60] >> 16) || (w[61] & 0xFu) || (w[62] & 0x3Fu) ||
        (w[63] & SGPU_XF_D63_RSV) || (!d->atest && (w[63] >> 20)))
        e |= SGPU_XF_DERR_RSV;
    /* options */
    if (((o->flags & SGPU_XF_O_LIGHT_V) && !hw->light_v) || ((o->flags & SGPU_XF_O_LIGHT_F) && !hw->light_f) ||
        ((o->flags & SGPU_XF_O_TWO_SIDE) && !hw->two_side) || ((o->flags & SGPU_XF_O_FACE_NRM) && !hw->face_normal) ||
        (d->clip && !(hw->cliplist && hw->clipx)) || (d->valpha && !hw->valpha) || (d->zfunc && !hw->zfunc) ||
        (d->atest && !hw->alpha_test) || (d->ext && !hw->light_spec) || (o->ext2 && !hw->light_full) || o->nlights > hw->lights ||
        (d->raster && !hw->raster) || (o->fog && !hw->fog) || (o->fog_mode != 0u && !hw->fog_exp) ||
        (d->copy && !hw->copy))
        e |= SGPU_XF_DERR_OPT;
    /* combinations */
    if ((d->rec_type == SGPU_XF_REC_P16 && (o->flags & SGPU_XF_O_LIGHT_V)) ||
        ((o->flags & SGPU_XF_O_LIGHT_F) && d->idx_type != SGPU_XF_IDX_FACE && !(o->flags & SGPU_XF_O_FACE_NRM)) ||
        (d->idx_type == SGPU_XF_IDX_FACE && d->prim != 0u) ||
        (d->valpha && (d->rec_type != SGPU_XF_REC_PNC32 || d->idx_type == SGPU_XF_IDX_FACE)) ||
        (d->zfunc && !(d->eflags & SGPU_XF_E_Z)) || (d->ext && !(o->flags & SGPU_XF_O_LIGHT_V) && !o->fog) ||
        (o->fog && (!d->ext || d->rec_type != SGPU_XF_REC_PNC32 || (o->flags & SGPU_XF_O_LIGHT_F))) ||
        (o->ext2 && (!d->ext || (o->flags & SGPU_XF_O_LIGHT_F))) ||
        (d->clip && (d->rec_type != SGPU_XF_REC_PNC32 || d->idx_type == SGPU_XF_IDX_FACE ||
                     (o->flags & SGPU_XF_O_LIGHT_F))) ||
        ((o->flags & SGPU_XF_O_TWO_SIDE) && !(o->flags & (SGPU_XF_O_LIGHT_V | SGPU_XF_O_LIGHT_F))) ||
        (d->raster && o->nlights > 7u) || (o->fog_mode != 0u && !o->fog))
        e |= SGPU_XF_DERR_COMB;
    /* face records and copied units: the hardware counts 2 beats for each one in 32 bits (limit 2^28) */
    if (d->nrec > ((uint32_t)1 << hw->vstore_log2) ||
        ((d->idx_type == SGPU_XF_IDX_FACE || d->copy) && (d->nidx >> 28) != 0u))
        e |= SGPU_XF_DERR_SIZE;
    if ((d->idx_type == SGPU_XF_IDX_U16 && (d->iaddr & 1u)) || (d->idx_type == SGPU_XF_IDX_FACE && (d->iaddr & 0xFu)))
        e |= SGPU_XF_DERR_ALIGN;
    return e;
}

unsigned sgpu_xf_fs(unsigned fs_mode, unsigned alpha)
{
    return fs_mode == SGPU_XF_FS_ZERO ? 0u : fs_mode == SGPU_XF_FS_ONE ? 255u
         : fs_mode == SGPU_XF_FS_A ? (alpha & 0xFFu) : 255u - (alpha & 0xFFu);
}

unsigned sgpu_xf_a(unsigned a_mode, unsigned alpha)
{
    return a_mode == SGPU_XF_A_255 ? 255u : a_mode == SGPU_XF_A_0 ? 0u
         : a_mode == SGPU_XF_A_A ? (alpha & 0xFFu) : 255u - (alpha & 0xFFu);
}

static int two_banks(const struct sgpu_xf_desc *d)
{
    return (d->o.flags & SGPU_XF_O_TWO_SIDE) && (d->o.flags & SGPU_XF_O_LIGHT_V) && d->rec_type == SGPU_XF_REC_PNC32;
}

void sgpu_xf_vpass_obj(const struct sgpu_xf_hw *hw, const struct sgpu_xf_desc *d, const uint32_t *rec,
                       uint32_t *out, uint32_t *back, struct sgpu_xf_stat *st)
{
    struct sgpu_xf_cfg cfg = { hw->coord_w, hw->lights };
    unsigned fs = d->valpha ? VALPHA_FS | (d->fs_mode & 3u) : sgpu_xf_fs(d->fs_mode, d->alpha);
    int tb = two_banks(d);
    for (uint32_t i = 0; i < d->nrec; i++) {
        if (d->rec_type == SGPU_XF_REC_PNC32) {
            sgpu_xf_vertex(&cfg, &d->o, rec + 8 * i, fs, out + 4 * i, tb && back ? back + 4 * i : NULL, st);
        } else {
            sgpu_xf_vertex_p16(&cfg, &d->o, rec + 4 * i, out + 4 * i, st);
            if (out[4 * i] != (uint32_t)INT32_MIN) {
                struct sgpu_xf_rgba c = { (uint8_t)d->color, (uint8_t)(d->color >> 8), (uint8_t)(d->color >> 16),
                                          (uint8_t)(d->color >> 24) };
                out[4 * i + 3] = sgpu_xf_premul(c, fs);
            }
        }
    }
}

void sgpu_xf_ext_pack(const struct sgpu_xf_obj *o, uint32_t w[SGPU_XF_DESC_WORDS])
{
    for (unsigned i = 0; i < SGPU_XF_DESC_WORDS; i++)
        w[i] = 0;
    w[0] = o->spec_mask;
    w[1] = o->shin;
    if (o->ext2) {
        w[32] = (uint16_t)o->eye[0] | (uint32_t)(uint16_t)o->eye[1] << 16;
        w[33] = (uint16_t)o->eye[2];
    }
    if (o->fog) {
        for (int j = 0; j < 4; j++)
            w[40 + j] = (uint32_t)o->fog_row[j];
        w[44] = (uint32_t)o->fog_c[0] | (uint32_t)o->fog_c[1] << 8 | (uint32_t)o->fog_c[2] << 16;
        w[45] = (o->fog_k & 0x1FFFFu) | (o->fog_dsh & 31u) << 17 | (o->fog_sh & 63u) << 24;
        w[46] = (uint32_t)o->fog_a;
    }
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++)
        if (o->spec_mask >> k & 1u) {
            w[8 + 3 * k] = (uint16_t)o->spec[k].h[0] | (uint32_t)(uint16_t)o->spec[k].h[1] << 16;
            w[9 + 3 * k] = (uint16_t)o->spec[k].h[2] | (uint32_t)o->spec[k].s[0] << 16;
            w[10 + 3 * k] = (uint32_t)o->spec[k].s[1] | (uint32_t)o->spec[k].s[2] << 16;
        }
}

unsigned sgpu_xf_ext_unpack(const uint32_t w[SGPU_XF_DESC_WORDS], struct sgpu_xf_obj *o)
{
    o->spec_mask = (uint8_t)w[0];
    o->shin = w[1];
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++) {
        o->spec[k].h[0] = (int16_t)(w[8 + 3 * k] & 0xFFFFu);
        o->spec[k].h[1] = (int16_t)(w[8 + 3 * k] >> 16);
        o->spec[k].h[2] = (int16_t)(w[9 + 3 * k] & 0xFFFFu);
        o->spec[k].s[0] = (uint16_t)(w[9 + 3 * k] >> 16);
        o->spec[k].s[1] = (uint16_t)w[10 + 3 * k];
        o->spec[k].s[2] = (uint16_t)(w[10 + 3 * k] >> 16);
    }
    unsigned e = (w[0] >> 8) || w[1] > 128u * 65536u ? SGPU_XF_DERR_RSV : 0u;
    for (unsigned i = 2; i < 8; i++)
        e |= w[i] ? SGPU_XF_DERR_RSV : 0u;
    for (unsigned i = o->ext2 ? 34u : 32u; i < SGPU_XF_DESC_WORDS; i++)
        if (!o->fog || i < 40u || i > 46u)
            e |= w[i] ? SGPU_XF_DERR_RSV : 0u;
    if (o->fog) {
        for (int j = 0; j < 4; j++)
            o->fog_row[j] = (int32_t)w[40 + j];
        o->fog_c[0] = (uint8_t)w[44], o->fog_c[1] = (uint8_t)(w[44] >> 8), o->fog_c[2] = (uint8_t)(w[44] >> 16);
        o->fog_k = w[45] & 0x1FFFFu, o->fog_dsh = (w[45] >> 17) & 31u, o->fog_sh = (w[45] >> 24) & 63u;
        o->fog_a = (int32_t)w[46];
        e |= (w[44] >> 24) || (w[45] & 0xC0C00000u) || o->fog_dsh > 24u ? SGPU_XF_DERR_RSV : 0u;
    }
    if (o->ext2) {
        o->eye[0] = (int16_t)(w[32] & 0xFFFFu), o->eye[1] = (int16_t)(w[32] >> 16), o->eye[2] = (int16_t)(w[33] & 0xFFFFu);
        e |= w[33] >> 16 ? SGPU_XF_DERR_RSV : 0u;
    }
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++)
        if (k >= o->nlights && ((o->spec_mask >> k & 1u) || w[8 + 3 * k] || w[9 + 3 * k] || w[10 + 3 * k]))
            e |= SGPU_XF_DERR_RSV;
    return e;
}

void sgpu_xf_ext2_pack(const struct sgpu_xf_obj *o, uint32_t w[SGPU_XF_EXT2_WORDS])
{
    for (unsigned i = 0; i < SGPU_XF_EXT2_WORDS; i++)
        w[i] = 0;
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++, w += 16)
        if (o->full_mask >> k & 1u) {
            for (int i = 0; i < 3; i++)
                w[i] = (uint32_t)o->full[k].p[i], w[3 + i] = o->full[k].k[i];
            if (o->spot_mask >> k & 1u) {
                w[6] = (uint16_t)o->full[k].s[0] | (uint32_t)(uint16_t)o->full[k].s[1] << 16;
                w[7] = (uint16_t)o->full[k].s[2] | (uint32_t)o->full[k].cut << 16;
                w[8] = o->full[k].sexp;
            }
            w[9] = 1u | (o->spot_mask >> k & 1u) << 1;
            w[10] = (uint32_t)o->full[k].amb[0] | (uint32_t)o->full[k].amb[1] << 16;
            w[11] = o->full[k].amb[2];
        }
}

unsigned sgpu_xf_ext2_unpack(const uint32_t w[SGPU_XF_EXT2_WORDS], struct sgpu_xf_obj *o)
{
    unsigned e = 0;
    o->full_mask = o->spot_mask = 0;
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++, w += 16) {
        const int pos = w[9] & 1u, spot = w[9] >> 1 & 1u;
        uint32_t any = 0;
        for (int i = 0; i < 16; i++)
            any |= w[i];
        e |= (w[9] >> 2) || (w[11] >> 16) || w[12] || w[13] || w[14] || w[15] || (any && (!pos || k >= o->nlights)) ||
                     (!spot && (w[6] || w[7] || w[8])) || w[7] >> 31 || w[8] > 128u * 65536u || (w[3] | w[4] | w[5]) >> 31
                 ? SGPU_XF_DERR_RSV : 0u;
        o->full_mask |= (uint8_t)((unsigned)pos << k);
        o->spot_mask |= (uint8_t)((unsigned)spot << k);
        for (int i = 0; i < 3; i++)
            o->full[k].p[i] = (int32_t)w[i], o->full[k].k[i] = w[3 + i];
        o->full[k].s[0] = (int16_t)(w[6] & 0xFFFFu), o->full[k].s[1] = (int16_t)(w[6] >> 16);
        o->full[k].s[2] = (int16_t)(w[7] & 0xFFFFu), o->full[k].cut = (uint16_t)(w[7] >> 16), o->full[k].sexp = w[8];
        o->full[k].amb[0] = (uint16_t)w[10], o->full[k].amb[1] = (uint16_t)(w[10] >> 16);
        o->full[k].amb[2] = (uint16_t)w[11];
    }
    return e;
}

int sgpu_xf_alpha_test(unsigned func, unsigned a, unsigned ref)
{
    switch (func & 7u) {
    case SGPU_XF_AF_NEVER: return 0;
    case SGPU_XF_AF_LESS: return a < ref;
    case SGPU_XF_AF_EQUAL: return a == ref;
    case SGPU_XF_AF_LEQUAL: return a <= ref;
    case SGPU_XF_AF_GREATER: return a > ref;
    case SGPU_XF_AF_NOTEQUAL: return a != ref;
    case SGPU_XF_AF_GEQUAL: return a >= ref;
    default: return 1;
    }
}

int sgpu_xf_face(const struct sgpu_xf_hw *hw, const struct sgpu_xf_desc *d, const uint32_t *front,
                 const uint32_t *back, const uint32_t r[3], const uint32_t *face, unsigned t, uint32_t it[4],
                 struct sgpu_xf_stat *st)
{
    const struct sgpu_xf_obj *o = &d->o;
    const uint32_t *f[3];
    int32_t v[3][2];
    uint32_t z[3];
    for (int k = 0; k < 3; k++) {
        f[k] = front + 4 * r[k];
        if (f[k][0] == (uint32_t)INT32_MIN) {
            if (d->clip) {   /* the AND of the clip codes: outside, or a clip case for the CPU */
                uint32_t an = 0x7Fu;
                for (int j = 0; j < 3; j++) {
                    const uint32_t *g = front + 4 * r[j];
                    struct sgpu_xf_sv s = { (int32_t)g[0], (int32_t)g[1], g[2] };
                    an &= g[0] == (uint32_t)INT32_MIN ? g[1] >> 8 & 0x7Fu : sgpu_xf_outcode_sv(o, &s);
                }
                if (an) {
                    if (st)
                        st->outside++;
                    return 0;
                }
            }
            if (st)
                st->clip++;
            return d->clip ? 2 : 0;
        }
        v[k][0] = (int32_t)f[k][0], v[k][1] = (int32_t)f[k][1], z[k] = f[k][2];
    }
    uint32_t oc = 0x3Fu;
    for (int k = 0; k < 3; k++) {
        struct sgpu_xf_sv s = { v[k][0], v[k][1], z[k] };
        oc &= sgpu_xf_outcode_sv(o, &s);
    }
    if (oc) {
        if (st)
            st->outside++;
        return 0;
    }
    int64_t det = sgpu_xf_det(v[0], v[1], v[2]);
    if (sgpu_xf_cull(o, det)) {
        if (st)
            st->culled++;
        return 0;
    }
    unsigned va = d->valpha ? f[2][3] >> 24 : d->alpha;   /* that of the vertex r[2] */
    if (d->atest && !sgpu_xf_alpha_test(d->afunc, va, d->aref))
        return 0;
    int side = (o->flags & SGPU_XF_O_TWO_SIDE) && !sgpu_xf_front(o, det);
    unsigned fs = sgpu_xf_fs(d->fs_mode, d->alpha);
    uint32_t c[3];
    int g = 0;
    if (face) {
        struct sgpu_xf_cfg cfg = { hw->coord_w, hw->lights };
        int16_t n[3] = { (int16_t)(face[2] & 0xFFFFu), (int16_t)(face[2] >> 16), (int16_t)(face[1] >> 16) };
        struct sgpu_xf_rgba cv = { (uint8_t)face[3], (uint8_t)(face[3] >> 8), (uint8_t)(face[3] >> 16),
                                   (uint8_t)(face[3] >> 24) };
        struct sgpu_xf_rgba fc, bc;
        struct sgpu_xf_obj of = *o;
        of.flags &= ~SGPU_XF_O_LIGHT_V;   /* the F-pass lights only with SGPU_XF_O_LIGHT_F */
        sgpu_xf_light(&cfg, &of, n, cv, &fc, &bc);
        c[0] = c[1] = c[2] = sgpu_xf_premul(side ? bc : fc, fs);
    } else {
        const uint32_t *src = side && back ? back : front;
        for (int k = 0; k < 3; k++)
            c[k] = src[4 * r[k] + 3] & 0xFFFFFFu;
        g = (d->eflags & SGPU_XF_E_G) && !(c[0] == c[1] && c[0] == c[2]);
    }
    uint32_t key = sgpu_xf_depth_key(o, z);
    uint32_t order = sgpu_xf_order(o, t, key, st);
    unsigned y0;
    if (!sgpu_xf_visible((const int32_t(*)[2])v, d->scr_w, d->scr_h, &y0)) {
        if (st)
            st->outside++;
        return 0;
    }
    uint32_t fl = 0;
    if (d->eflags & SGPU_XF_E_Z)   /* SGPU_F_Z, SGPU_F_ZW, SGPU_F_ZFUNC */
        fl |= 0x20000u | ((d->eflags & SGPU_XF_E_ZW) ? 0x80000u : 0u) | (d->zfunc & 7u) << 21;
    if (g)
        fl |= 0x40000u;                                                  /* SGPU_F_G */
    uint32_t ofs = d->rebase + (side && back ? d->nrec : 0u), ix[3];
    for (int k = 0; k < 3; k++)
        ix[k] = (ofs + r[k]) & 0xFFFFu;
    /* the ITRI unit of sgpu_list.h (SGPU_OP_ITRI 0x05) */
    it[0] = 0x05u << 24 | fl | (d->bank & 7u) << 13 | (y0 & 0x1FFFu);
    it[1] = (order & 0xFFFFu) << 16 | ix[0];
    it[2] = sgpu_xf_a(d->a_mode, va) << 24 | c[2];
    it[3] = ix[2] << 16 | ix[1];
    return 1;
}

static uint32_t mrd32(struct sgpu_xf_mem *m, uint32_t a)
{
    uint32_t o = a - m->base;
    if (a < m->base || o > m->size - 4u || m->size < 4u) {
        m->bad++;
        return 0;
    }
    const uint8_t *p = m->p + o;
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static unsigned mrd8(struct sgpu_xf_mem *m, uint32_t a)
{
    uint32_t o = a - m->base;
    if (a < m->base || o >= m->size) {
        m->bad++;
        return 0;
    }
    return m->p[o];
}

static void mwr32(struct sgpu_xf_mem *m, uint32_t a, uint32_t v)
{
    uint32_t o = a - m->base;
    if (a < m->base || o > m->size - 4u || m->size < 4u) {
        m->bad++;
        return;
    }
    uint8_t *p = m->p + o;
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

size_t sgpu_xf_job_work_words(const struct sgpu_xf_hw *hw)
{
    return ((size_t)1 << hw->vstore_log2) * 16u;
}

uint32_t sgpu_xf_job(const struct sgpu_xf_hw *hw, struct sgpu_xf_mem *m, uint32_t job, uint32_t out,
                     uint32_t out_len, uint32_t *work, struct sgpu_xf_jstat *st)
{
    return sgpu_xf_job_clip(hw, m, job, out, out_len, 0, 0, work, st);
}

uint32_t sgpu_xf_job_clip(const struct sgpu_xf_hw *hw, struct sgpu_xf_mem *m, uint32_t job, uint32_t out,
                          uint32_t out_len, uint32_t clipl, uint32_t clip_len, uint32_t *work,
                          struct sgpu_xf_jstat *st)
{
    memset(st, 0, sizeof *st);
    uint32_t cap = (uint32_t)1 << hw->vstore_log2;
    uint32_t *rec = work, *fo = work + 8u * cap, *bo = work + 12u * cap;
    uint32_t addr = job & ~0x3Fu;
    for (unsigned n = 0; addr && n < 65536u; n++) {
        uint32_t w[SGPU_XF_DESC_WORDS];
        for (unsigned i = 0; i < SGPU_XF_DESC_WORDS; i++)
            w[i] = mrd32(m, addr + 4u * i);
        st->objects++;
        struct sgpu_xf_desc d;
        unsigned derr = sgpu_xf_desc_unpack(w, hw, &d);
        if (!derr && d.copy) {
            for (uint32_t i = 0; i < d.nidx; i++) {
                if ((uint64_t)st->units + 2u > out_len) {
                    st->lost++;
                    continue;
                }
                for (unsigned j = 0; j < 4; j++)
                    mwr32(m, out + 16u * st->units + 4u * j, mrd32(m, d.vaddr + 16u * i + 4u * j));
                st->units++;
            }
            addr = d.next;
            continue;
        }
        if (!derr && d.ext) {
            for (unsigned i = 0; i < SGPU_XF_DESC_WORDS; i++)
                w[i] = mrd32(m, addr + 4u * (SGPU_XF_DESC_WORDS + i));
            derr = sgpu_xf_ext_unpack(w, &d.o);
            if (!derr && d.o.ext2) {
                uint32_t w2[SGPU_XF_EXT2_WORDS];
                for (unsigned i = 0; i < SGPU_XF_EXT2_WORDS; i++)
                    w2[i] = mrd32(m, addr + 512u + 4u * i);
                derr = sgpu_xf_ext2_unpack(w2, &d.o);
            }
        }
        if (derr) {
            st->err++;
            addr = d.next;
            continue;
        }
        /* V-pass */
        unsigned rw = d.rec_type == SGPU_XF_REC_PNC32 ? 8u : 4u;
        for (uint32_t i = 0; i < d.nrec * rw; i++)
            rec[i] = mrd32(m, d.vaddr + 4u * i);
        int tb = two_banks(&d);
        sgpu_xf_vpass_obj(hw, &d, rec, fo, tb ? bo : NULL, &st->s);
        for (uint32_t i = 0; i < d.nrec; i++)
            for (unsigned j = 0; j < 4; j++) {
                mwr32(m, d.oaddr + 16u * i + 4u * j, fo[4 * i + j]);
                if (tb)
                    mwr32(m, d.oaddr + 16u * (d.nrec + i) + 4u * j, bo[4 * i + j]);
            }
        /* F-pass */
        uint32_t nt = d.idx_type == SGPU_XF_IDX_FACE ? d.nidx : d.prim == 0 ? d.nidx / 3u
                    : d.nidx >= 3u ? d.nidx - 2u : 0u;
        for (uint32_t t = 0; t < nt; t++) {
            st->s.faces++;
            uint32_t ix[3], r[3], face[4], *fp = NULL;
            if (d.idx_type == SGPU_XF_IDX_FACE) {
                for (unsigned j = 0; j < 4; j++)
                    face[j] = mrd32(m, d.iaddr + 16u * t + 4u * j);
                ix[0] = face[0] & 0xFFFFu, ix[1] = face[0] >> 16, ix[2] = face[1] & 0xFFFFu;
                fp = face;
            } else {
                unsigned vn[3];
                sgpu_xf_tri_vertices(d.prim, t, vn);
                for (int k = 0; k < 3; k++) {
                    if (d.idx_type == SGPU_XF_IDX_NONE)
                        ix[k] = d.iaddr + vn[k];
                    else if (d.idx_type == SGPU_XF_IDX_U8)
                        ix[k] = mrd8(m, d.iaddr + vn[k]);
                    else
                        ix[k] = mrd8(m, d.iaddr + 2u * vn[k]) | mrd8(m, d.iaddr + 2u * vn[k] + 1u) << 8;
                }
            }
            int ok = 1;
            uint32_t rmax = 0;
            for (int k = 0; k < 3; k++) {
                r[k] = ix[k] - d.bias;
                ok &= r[k] < d.nrec;
                rmax = r[k] > rmax ? r[k] : rmax;
            }
            if (ok && (uint64_t)d.rebase + rmax + (tb ? d.nrec : 0u) > 0xFFFEu)
                ok = 0;
            if (!ok) {
                st->idx_bad++;
                continue;
            }
            uint32_t it[4];
            int fr = sgpu_xf_face(hw, &d, fo, tb ? bo : NULL, r, fp, t, it, &st->s);
            if (fr == 2) {   /* a clip case */
                if (st->clips < clip_len) {
                    const uint32_t cr[4] = { st->units, addr, t, 0 };
                    for (unsigned j = 0; j < 4; j++)
                        mwr32(m, clipl + 16u * st->clips + 4u * j, cr[j]);
                }
                st->clips++;
            }
            if (fr != 1)
                continue;
            if ((uint64_t)st->units + 2u + !!d.raster > out_len) {
                st->lost++;
                continue;
            }
            if (d.raster)
                it[0] |= 0x10000u;   /* SGPU_F_R */
            for (unsigned j = 0; j < 4; j++)
                mwr32(m, out + 16u * st->units + 4u * j, it[j]);
            st->units++;
            if (d.raster) {
                const uint32_t ru[4] = { 0xFF000000u | (d.rcont & 0x00FFFFFFu), d.rword, d.rpofs & SGPU_XF_R_POFS, 0 };
                for (unsigned j = 0; j < 4; j++)
                    mwr32(m, out + 16u * st->units + 4u * j, ru[j]);
                st->units++;
            }
        }
        addr = d.next;
    }
    if (st->units < out_len)
        for (unsigned j = 0; j < 4; j++)
            mwr32(m, out + 16u * st->units + 4u * j, 0u);
    return st->units;
}
