/* -----------------------------------------------------------------------------
 * File       : sgpu_xf_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Check of the fixed-point transform model sgpu_xf.c against a
 *              reference in double precision (doc/GL_PROFILE.md section 5).
 *
 *              The inputs come from an integer random generator
 *              (splitmix64): the same cases on each target. Parts:
 *                a  random V-pass cases (option -n, default 1000000):
 *                   - position: |sx / 16 - x_ref| <= 1/16 pixel in the
 *                     accuracy domain (W >= 4, or W >= 1 and |x - ox|
 *                     <= 2047 px; x - ox: the distance from the viewport
 *                     center); for each valid result also the error model
 *                     |err| <= 1/32 + 2^-16 (1 + |x - ox|) / W
 *                     + 2^-21 |x - ox| + 2^-20 px
 *                   - validity: the model and the reference agree (W <= 0,
 *                     near, guard band), except the band of 1/16 pixel at
 *                     the guard band limit
 *                   - depth within the error model, color +-1
 *                b  exact matrix: small values (double is exact), the
 *                   model must give floor(sum / 2^16) bit for bit
 *                c  limits: w near 0, z = -w, overflow (saturation and
 *                   counter), the guard band limit, coord_w 25 clamps
 *                d  F-pass: determinant sign rules (front, cull, det 0),
 *                   provoking vertex (Table 2.10), strip order, order
 *                   saturation and counter, face normal against double,
 *                   premultiplication against div255
 *              The tool prints a hash (FNV-1a) of all model results of
 *              part a. The hash must be the same on the host and on the
 *              board. Exit code 0 if all parts pass.
 *
 *              Usage: sgpu_xf_check [-n N] [-w 25|32] [-s SEED] [-v]
 *              Build: sw/build.sh check-xf (with the mutation test).
 * -------------------------------------------------------------------------- */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgpu_xf.h"

static uint64_t rs = 0x9E3779B97F4A7C15ull;

static uint64_t rnd64(void)
{
    uint64_t z = (rs += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* uniform in [lo, hi] */
static int64_t rr(int64_t lo, int64_t hi)
{
    return lo + (int64_t)(rnd64() % (uint64_t)(hi - lo + 1));
}

static uint64_t fnv = 0xcbf29ce484222325ull;
static void hash32(uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        fnv ^= (v >> (8 * i)) & 0xFFu;
        fnv *= 0x100000001b3ull;
    }
}

static int verbose;
static unsigned fails;

#define CHECK(cond, ...)                                                                                             \
    do {                                                                                                             \
        if (!(cond)) {                                                                                               \
            if (fails++ < 20) {                                                                                      \
                printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                          \
                printf(__VA_ARGS__);                                                                                 \
                printf("\n");                                                                                        \
            }                                                                                                        \
        }                                                                                                            \
    } while (0)

/* random object: viewport-like X and Y rows, a W row with a large positive constant, light */
static void rand_obj(struct sgpu_xf_obj *o, const struct sgpu_xf_cfg *cfg)
{
    memset(o, 0, sizeof *o);
    unsigned k = (unsigned)rr(0, 3);
    int64_t big = (int64_t)1 << (24 + k);   /* entries of rows X and Y up to 2^24 .. 2^27 (256 .. 2048) */
    for (int j = 0; j < 4; j++) {
        o->m[0][j] = (int32_t)rr(-big, big);
        o->m[1][j] = (int32_t)rr(-big, big);
        o->m[2][j] = (int32_t)rr(-(1 << 17), 1 << 17);
    }
    /* the scale of the vertices: coord_w 25: up to 256, 32: up to 32768 */
    unsigned sc = cfg->coord_w >= 32 ? (unsigned)rr(0, 7) : 0;
    for (int j = 0; j < 3; j++)
        o->m[3][j] = (int32_t)rr(-(1 << 12), 1 << 12) >> sc;
    o->m[3][3] = (int32_t)rr(1 << 16, (int64_t)1 << 26);   /* w = 1 .. 1024 */
    o->m[2][3] = (int32_t)rr(-(o->m[3][3] / 2), o->m[3][3] / 2);
    o->ox = (int32_t)rr(0, 1920 * 16);
    o->oy = (int32_t)rr(0, 1080 * 16);
    o->hx = 960 << 16;
    o->hy = 540 << 16;
    o->dz0 = (uint32_t)rr(1 << 16, 0x7FFF0000);
    int64_t dmaxs = o->dz0 - 65536 < 0xFFFE0000u - o->dz0 ? o->dz0 - 65536 : 0xFFFE0000u - o->dz0;
    if (dmaxs > 0x7FFFFFFF)
        dmaxs = 0x7FFFFFFF;
    o->dzs = (int32_t)rr(-dmaxs, dmaxs);
    o->dmin = 65536;
    o->dmax = 0xFFFE0000u;
    o->flags = SGPU_XF_O_LIGHT_V;
    if (rnd64() & 1)
        o->flags |= SGPU_XF_O_CMAT;
    if (rnd64() & 1)
        o->flags |= SGPU_XF_O_TWO_SIDE;
    for (int c = 0; c < 3; c++) {
        o->amb[c] = (uint16_t)rr(0, 0x6000);
        o->em[c] = (uint16_t)rr(0, 0x2000);
    }
    o->alpha8 = (uint8_t)rr(0, 255);
    o->nlights = (uint8_t)rr(0, cfg->lights);
    for (unsigned l = 0; l < o->nlights; l++) {
        for (int c = 0; c < 3; c++) {
            o->light[l].l[c] = (int16_t)rr(-16384, 16384);
            o->light[l].d[c] = (uint16_t)rr(0, 0x8000);
        }
    }
}

/* double reference of the light, one channel */
static double ref_light(const struct sgpu_xf_obj *o, const struct sgpu_xf_cfg *cfg, const int16_t n[3], int sgn,
                        unsigned ch, unsigned cv)
{
    double acc = o->amb[ch] / 16384.0;
    unsigned nl = o->nlights < cfg->lights ? o->nlights : cfg->lights;
    for (unsigned k = 0; k < nl; k++) {
        double dot = sgn * ((double)n[0] * o->light[k].l[0] + (double)n[1] * o->light[k].l[1] +
                            (double)n[2] * o->light[k].l[2]) / (16384.0 * 16384.0);
        if (dot < 0)
            dot = 0;
        if (dot > 65535.0 / 16384.0)
            dot = 65535.0 / 16384.0;
        acc += dot * o->light[k].d[ch] / 16384.0;
    }
    if (o->flags & SGPU_XF_O_CMAT)
        acc *= cv / 255.0;
    double v = o->em[ch] / 16384.0 + acc;
    double c = floor(v * 255.0 + 0.5);
    return c > 255 ? 255 : c < 0 ? 0 : c;
}

static int32_t clampw(int32_t v, unsigned w)
{
    if (w >= 32)
        return v;
    int32_t hi = (int32_t)((1u << (w - 1)) - 1u), lo = -hi - 1;
    return v > hi ? hi : v < lo ? lo : v;
}

static double worst_pos, worst_pos_dom, worst_model, worst_depth;
static unsigned long n_valid, n_dom, n_mism, n_light;

static void part_a(const struct sgpu_xf_cfg *cfg, unsigned long n)
{
    struct sgpu_xf_obj o;
    struct sgpu_xf_stat st = { 0 };
    for (unsigned long i = 0; i < n; i++) {
        if (i % 64 == 0)
            rand_obj(&o, cfg);
        unsigned cw = cfg->coord_w;
        int64_t lim = ((int64_t)1 << (cw - 1)) - 1;
        int64_t vr = lim >> (unsigned)rr(0, 8);
        uint32_t rec[8] = { 0 };
        for (int j = 0; j < 3; j++)
            rec[j] = (uint32_t)(int32_t)rr(-vr, vr);
        int16_t nn[3];
        for (int j = 0; j < 3; j++)
            nn[j] = (int16_t)rr(-16384, 16384);
        rec[3] = (uint16_t)nn[0] | (uint32_t)(uint16_t)nn[1] << 16;
        rec[4] = (uint16_t)nn[2];
        rec[5] = (uint32_t)rnd64();
        unsigned fs = (rnd64() & 3) ? 255u : (unsigned)rr(0, 255);
        uint32_t out[4], back[4];
        unsigned why = sgpu_xf_vertex(cfg, &o, rec, fs, out, back, &st);
        for (int j = 0; j < 4; j++) {
            hash32(out[j]);
            hash32(back[j]);
        }
        /* reference */
        double p[4] = { (double)(int32_t)rec[0] / 65536.0, (double)(int32_t)rec[1] / 65536.0,
                        (double)(int32_t)rec[2] / 65536.0, 1.0 }, h[4];
        for (int r = 0; r < 4; r++) {
            h[r] = 0;
            for (int j = 0; j < 4; j++)
                h[r] += (double)o.m[r][j] / 65536.0 * p[j];
        }
        double X = h[0], Y = h[1], Z = h[2], W = h[3];
        int ref_bad = W <= 0 ? 1 : Z < -W ? 2 : 0;
        double xs = 0, ys = 0;
        if (!ref_bad) {
            xs = o.ox / 16.0 + X / W;
            ys = o.oy / 16.0 + Y / W;
            const double lo = SGPU_XF_VMIN / 16.0, hi = SGPU_XF_VMAX / 16.0;
            if (xs < lo || xs > hi || ys < lo || ys > hi || fabs(X / W) > 8192 || fabs(Y / W) > 8192)
                ref_bad = 3;
        }
        if (fabs(X) >= 2147483648.0 || fabs(Y) >= 2147483648.0 || fabs(Z) >= 2147483648.0 || fabs(W) >= 2147483648.0)
            continue;   /* saturated in the model: part c */
        if ((why != 0) != (ref_bad != 0) || (why && why != (unsigned)ref_bad)) {
            /* allowed near the limits: the 1/16 px band of the guard band, |z + w| and w within 2^-15 */
            const double lo = SGPU_XF_VMIN / 16.0, hi = SGPU_XF_VMAX / 16.0, e = 1.0 / 16 + 1e-3;
            int near_lim = fabs(Z + W) < 1.0 / 32768 || fabs(W) < 1.0 / 32768 || fabs(xs - lo) < e ||
                           fabs(xs - hi) < e || fabs(ys - lo) < e || fabs(ys - hi) < e ||
                           fabs(fabs(X / W) - 8192) < 1e-3 || fabs(fabs(Y / W) - 8192) < 1e-3;
            if (!near_lim) {
                n_mism++;
                CHECK(0, "case %lu: model reason %u, reference %d (X %.6f Y %.6f Z %.6f W %.6f)", i, why, ref_bad, X,
                      Y, Z, W);
            }
            continue;
        }
        if (why)
            continue;
        n_valid++;
        double ex = (int32_t)out[0] / 16.0 - xs, ey = (int32_t)out[1] / 16.0 - ys;
        double err = fabs(ex) > fabs(ey) ? fabs(ex) : fabs(ey);
        double dx = fabs(xs - o.ox / 16.0), dy = fabs(ys - o.oy / 16.0), dd = dx > dy ? dx : dy;
        /* rounding to 28.4, the floor of X and W (2^-16), the 24-bit mantissa of W and of 1 / W (2^-23 each) */
        double bound = 1.0 / 32 + (1.0 + dd) / 65536.0 / W + dd / 2097152.0 + 1.0 / 1048576;
        if (err > worst_pos)
            worst_pos = err;
        if (err / bound > worst_model)
            worst_model = err / bound;
        CHECK(err <= bound, "case %lu: position error %.6f px > model bound %.6f (W %.4f)", i, err, bound, W);
        if (W >= 4.0 || (W >= 1.0 && dd <= 2047.0)) {
            n_dom++;
            if (err > worst_pos_dom)
                worst_pos_dom = err;
            CHECK(err <= 1.0 / 16, "case %lu: position error %.6f px > 1/16 (W %.4f, %.1f px)", i, err, W, dd);
        }
        /* depth */
        double zc = Z > W ? W : Z;
        double dref = o.dz0 + o.dzs * (zc / W);
        if (dref < o.dmin)
            dref = o.dmin;
        if (dref > o.dmax)
            dref = o.dmax;
        double derr = fabs((double)out[2] - dref);
        double dbound = 2.0 + fabs((double)o.dzs) * (2.0 / 65536.0 / W + 2.0 / (1 << 23));
        if (derr / dbound > worst_depth)
            worst_depth = derr / dbound;
        CHECK(derr <= dbound, "case %lu: depth error %.1f > %.1f", i, derr, dbound);
        /* color */
        unsigned cv[4] = { rec[5] & 0xFFu, (rec[5] >> 8) & 0xFFu, (rec[5] >> 16) & 0xFFu, rec[5] >> 24 };
        for (unsigned ch = 0; ch < 3; ch++) {
            for (int side = 0; side < 2; side++) {
                int sgn = side && (o.flags & SGPU_XF_O_TWO_SIDE) ? -1 : 1;
                double c = ref_light(&o, cfg, nn, sgn, ch, cv[ch]);
                double cp = fs >= 255 ? c : floor(c * fs / 255.0 + 0.5);
                unsigned got = ((side ? back : out)[3] >> (16 - 8 * ch)) & 0xFFu;
                n_light++;
                CHECK(fabs(got - cp) <= 1.0, "case %lu: channel %u side %d: %u, reference %.0f (fs %u)", i, ch, side,
                      got, cp, fs);
            }
        }
    }
    hash32(st.vertices), hash32(st.ovf_in), hash32(st.ovf_mat), hash32(st.bad_w), hash32(st.bad_near);
    hash32(st.bad_guard), hash32(st.far_clamp);
    printf("a: %lu cases, %lu valid, %lu in the domain; position error max %.5f px (domain %.5f px, "
           "1/16 = 0.0625), error / model bound max %.3f, depth error / bound max %.3f, %lu color channels; "
           "validity mismatches %lu; counters: in %u mat %u w %u near %u guard %u far %u\n",
           n, n_valid, n_dom, worst_pos, worst_pos_dom, worst_model, worst_depth, n_light, n_mism, st.ovf_in,
           st.ovf_mat, st.bad_w, st.bad_near, st.bad_guard, st.far_clamp);
}

/* b: exact matrix with small values */
static void part_b(const struct sgpu_xf_cfg *cfg)
{
    struct sgpu_xf_obj o;
    memset(&o, 0, sizeof o);
    unsigned long n = 200000, bad = 0;
    for (unsigned long i = 0; i < n; i++) {
        int32_t p[4];
        for (int r = 0; r < 4; r++)
            for (int j = 0; j < 4; j++)
                o.m[r][j] = (int32_t)rr(-(1 << 24), 1 << 24);
        for (int j = 0; j < 4; j++)
            p[j] = (int32_t)rr(-(1 << 24), 1 << 24);
        struct sgpu_xf_hc h = sgpu_xf_matrix(cfg, &o, p, NULL);
        int64_t got[4] = { h.x, h.y, h.z, h.w };
        for (int r = 0; r < 4; r++) {
            double s = 0;   /* exact: |m p| < 2^49, sum < 2^51 */
            for (int j = 0; j < 4; j++)
                s += (double)o.m[r][j] * clampw(p[j], cfg->coord_w);
            int64_t e = (int64_t)floor(s / 65536.0);
            if (got[r] != e) {
                bad++;
                CHECK(0, "b: case %lu row %d: %" PRId64 ", exact %" PRId64, i, r, got[r], e);
            }
        }
    }
    printf("b: %lu exact matrix cases, %lu differences\n", n, bad);
}

static struct sgpu_xf_obj simple_obj(void)
{
    struct sgpu_xf_obj o;
    memset(&o, 0, sizeof o);
    /* identity scaled by 100 px in x and y, w = clip w */
    o.m[0][0] = 100 << 16;
    o.m[1][1] = 100 << 16;
    o.m[2][2] = 1 << 16;
    o.m[3][3] = 1 << 16;
    o.ox = 960 * 16, o.oy = 540 * 16;
    o.hx = 960 << 16, o.hy = 540 << 16;
    o.dz0 = 0x7FFF0000u, o.dzs = 0x7FFE0000;
    o.dmin = 65536, o.dmax = 0xFFFE0000u;
    o.order_max = 0xEFFF;
    return o;
}

static uint32_t rnd(uint32_t n) { return n ? (uint32_t)(rnd64() % n) : 0u; }
static double rndf(double a, double b) { return a + (b - a) * (double)(rnd64() >> 11) / 9007199254740992.0; }

/* c: limits */
static void part_c(const struct sgpu_xf_cfg *cfg)
{
    struct sgpu_xf_obj o = simple_obj();
    struct sgpu_xf_stat st = { 0 };
    struct sgpu_xf_sv v;
    struct sgpu_xf_hc h;
    /* w near 0 and w <= 0 */
    h.x = 0, h.y = 0, h.z = 0, h.w = 0;
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == SGPU_XF_BAD_W && v.x == INT32_MIN && v.y == SGPU_XF_BAD_W, "c: w = 0");
    h.w = -1;
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == SGPU_XF_BAD_W, "c: w < 0");
    h.w = 1;   /* 2^-16 */
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == 0 && v.x == 960 * 16 && v.y == 540 * 16, "c: w = 2^-16 at the center");
    h.x = 8192;   /* x / w = 8192 px: in the 2^13 test, but out of the screen range for ox = 960 */
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == SGPU_XF_BAD_GUARD, "c: w = 2^-16, x / w = 8192");
    h.x = -5056;   /* sx = 960 - 5056 = -4096: the lower limit, valid */
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == 0 && v.x == SGPU_XF_VMIN, "c: guard limit -4096 (%d)", v.x);
    h.x = -5057;
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == SGPU_XF_BAD_GUARD, "c: guard limit -4096 - 1 px");
    /* w with all bit lengths: the center stays the center, x = w gives ox + 16 */
    for (unsigned b = 0; b < 47; b++) {
        h.w = (int64_t)1 << b;
        h.x = h.w;
        h.y = -h.w;
        h.z = 0;
        unsigned r = sgpu_xf_project(&o, &h, &v, &st);
        CHECK(r == 0 && v.x == 960 * 16 + 16 && v.y == 540 * 16 - 16, "c: w = 2^%u: %d %d", b, v.x, v.y);
        h.w = ((int64_t)1 << (b + 1)) - 1;   /* all ones: the truncated mantissa */
        h.x = h.w;
        r = sgpu_xf_project(&o, &h, &v, &st);
        CHECK(r == 0 && v.x == 960 * 16 + 16, "c: w = 2^%u - 1: %d", b + 1, v.x);
    }
    /* near plane: z = -w valid, z = -w - 2^-16 invalid */
    h.x = 0, h.y = 0, h.w = 5 << 16, h.z = -h.w;
    /* depth at the near and far planes within 256 / 65536 depth units (the 24-bit reciprocal) */
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == 0 && v.z >= 65536 && v.z - 65536 <= 256, "c: z = -w (depth %08x)", v.z);
    h.z = -h.w - 1;
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == SGPU_XF_BAD_NEAR, "c: z = -w - 2^-16");
    h.z = h.w;   /* far plane: the largest depth */
    uint32_t zfar;
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == 0 && v.z <= 0xFFFD0000u && 0xFFFD0000u - v.z <= 256,
          "c: z = w (depth %08x)", v.z);
    zfar = v.z;
    unsigned fc = st.far_clamp;
    h.z = h.w + 12345;
    CHECK(sgpu_xf_project(&o, &h, &v, &st) == 0 && v.z == zfar && st.far_clamp == fc + 1,
          "c: behind the far plane: clamp and count");
    /* overflow of the matrix: saturation and counter */
    struct sgpu_xf_obj ob = o;
    for (int j = 0; j < 4; j++)
        ob.m[0][j] = INT32_MAX, ob.m[3][j] = INT32_MIN;
    int32_t p[4] = { INT32_MAX, INT32_MAX, INT32_MAX, INT32_MAX };
    struct sgpu_xf_cfg c32 = *cfg;
    c32.coord_w = 32;
    unsigned ov = st.ovf_mat;
    h = sgpu_xf_matrix(&c32, &ob, p, &st);
    CHECK(h.x == SGPU_XF_HC_MAX && h.w == SGPU_XF_HC_MIN && st.ovf_mat == ov + 2, "c: matrix saturation (%u)",
          st.ovf_mat - ov);
    /* coord_w 25: clamp of the input */
    struct sgpu_xf_cfg c25 = *cfg;
    c25.coord_w = 25;
    struct sgpu_xf_obj oi = simple_obj();
    oi.m[0][0] = 1 << 16;
    int32_t q[4] = { 300 << 16, 0, 0, 1 << 16 };
    unsigned oi0 = st.ovf_in;
    h = sgpu_xf_matrix(&c25, &oi, q, &st);
    CHECK(h.x == (1 << 24) - 1 && st.ovf_in == oi0 + 1, "c: coord_w 25 clamp (%" PRId64 ")", h.x);
    q[0] = -(300 << 16);
    h = sgpu_xf_matrix(&c25, &oi, q, &st);
    CHECK(h.x == -(1 << 24) && st.ovf_in == oi0 + 2, "c: coord_w 25 clamp low");
    q[0] = 255 << 16;
    h = sgpu_xf_matrix(&c25, &oi, q, &st);
    CHECK(h.x == 255 << 16 && st.ovf_in == oi0 + 2, "c: coord_w 25 in range");
    /* light limits: white, black, n . L < 0 */
    struct sgpu_xf_obj ol = simple_obj();
    ol.flags = SGPU_XF_O_LIGHT_V | SGPU_XF_O_TWO_SIDE;
    ol.nlights = 1;
    ol.light[0].l[2] = 16384;
    for (int c = 0; c < 3; c++)
        ol.light[0].d[c] = 16384;
    int16_t nz[3] = { 0, 0, 16384 };
    struct sgpu_xf_rgba cv = { 255, 255, 255, 255 }, f, b;
    sgpu_xf_light(cfg, &ol, nz, cv, &f, &b);
    CHECK(f.r == 255 && f.g == 255 && b.r == 0 && b.b == 0, "c: light white front, black back (%u %u)", f.r, b.r);
    ol.amb[1] = 8192;   /* 0.5 */
    sgpu_xf_light(cfg, &ol, nz, cv, &f, &b);
    CHECK(b.g == 128 && b.r == 0, "c: ambient 0.5 gives 128 (%u)", b.g);
    ol.amb[1] = 12288;   /* 0.75: 191.25 */
    sgpu_xf_light(cfg, &ol, nz, cv, &f, &b);
    CHECK(b.g == 191, "c: ambient 0.75 gives 191 (%u)", b.g);
    /* clip codes: each bit is in the exact outcode (one sided), also near the planes, for both signs of w, and for the
     * screen outcode of a valid vertex; the sizes are whole and half pixels */
    unsigned nbits = 0, ncode = 0;
    for (int i = 0; i < 400000; i++) {
        struct sgpu_xf_obj oc2 = simple_obj();
        uint32_t wd = 1 + rnd(4096), ht = 1 + rnd(4096);
        oc2.hx = (int32_t)(wd * 32768u), oc2.hy = (int32_t)(ht * 32768u);
        oc2.ox = (int32_t)(8 * wd), oc2.oy = (int32_t)(8 * ht);
        oc2.clip = 1;
        struct sgpu_xf_hc q;
        q.w = (int64_t)(1 + rnd(1 << 24)) << rnd(8);
        if (rnd(2))
            q.w = -q.w;
        int64_t lx = (int64_t)(wd * 32768u) * (q.w < 0 ? -q.w : q.w) >> 16, ly = (int64_t)(ht * 32768u) * (q.w < 0 ? -q.w : q.w) >> 16;
        int64_t jx = rnd(3) ? (int64_t)rnd(5) - 2 : (int64_t)(rnd64() % (uint64_t)(4 * lx + 4)) - 2 * lx;
        int64_t jy = rnd(3) ? (int64_t)rnd(5) - 2 : (int64_t)(rnd64() % (uint64_t)(4 * ly + 4)) - 2 * ly;
        q.x = rnd(2) ? lx + jx : -lx + jx, q.y = rnd(2) ? ly + jy : -ly + jy;
        q.z = rnd(3) == 0 ? (rnd(2) ? q.w + (int64_t)rnd(5) - 2 : -q.w + (int64_t)rnd(5) - 2) : (int64_t)rnd64() >> 20;
        uint32_t cc = sgpu_xf_clipcode(&oc2, &q), ex = sgpu_xf_outcode(&oc2, &q);
        uint32_t m = (cc & 0x3Fu) | (cc & SGPU_XF_CC_W ? SGPU_XF_OC_W : 0u);
        CHECK((m & ~ex) == 0, "c: clip code %03x is not in the outcode %03x (w %lld x %lld hx %d)", cc, ex, (long long)q.w,
              (long long)q.x, oc2.hx);
        CHECK(!!(cc & SGPU_XF_OC_NEAR) == !!(ex & SGPU_XF_OC_NEAR) && !!(cc & SGPU_XF_OC_FAR) == !!(ex & SGPU_XF_OC_FAR) &&
              !!(cc & SGPU_XF_CC_W) == !!(ex & SGPU_XF_OC_W), "c: clip code near, far, w");
        nbits += __builtin_popcount(ex & 0x3Cu), ncode += __builtin_popcount(cc & 0x3Cu);
        struct sgpu_xf_sv sv;
        oc2.clip = 0;
        if (!sgpu_xf_project(&oc2, &q, &sv, NULL))
            CHECK((sgpu_xf_outcode_sv(&oc2, &sv) & ~ex & 0x3Cu) == 0, "c: screen outcode not in the outcode (%lld %lld)",
                  (long long)q.x, (long long)q.w);
    }
    CHECK(ncode * 10 > nbits * 4, "c: the clip code has %u of %u view bits", ncode, nbits);
    /* a far vertex: clamped, or invalid with the clip flag (the counter is the same); reasons */
    {
        struct sgpu_xf_obj of = simple_obj();
        struct sgpu_xf_hc q = { 0, 0, 65537, 65536 };
        struct sgpu_xf_stat s0 = { 0 };
        struct sgpu_xf_sv sv;
        CHECK(sgpu_xf_project(&of, &q, &sv, &s0) == 0 && s0.far_clamp == 1, "c: far vertex is clamped");
        of.clip = 1;
        CHECK(sgpu_xf_project(&of, &q, &sv, &s0) == SGPU_XF_BAD_FAR && sv.x == INT32_MIN &&
              (sv.y & 15) == SGPU_XF_BAD_FAR && (sv.y >> 8) == SGPU_XF_OC_FAR && s0.far_clamp == 2, "c: far vertex with clip");
        q.z = 65536;
        CHECK(sgpu_xf_project(&of, &q, &sv, &s0) == 0, "c: z = w is valid with clip");
        q.z = 131072, q.w = -65536;
        CHECK(sgpu_xf_project(&of, &q, &sv, &s0) == SGPU_XF_BAD_W, "c: w before far");
    }
    /* the specular power against the exact value */
    {
        double mx = 0;
        for (unsigned e16 = 0; e16 <= 128 * 16; e16 += e16 < 64 ? 1 : 7)
            for (uint32_t q = 0; q <= 65536; q += q < 64 || q > 65000 ? 1 : 11) {
                double ref = e16 == 0 ? 1 : q == 0 ? 0 : pow(q / 65536.0, e16 / 16.0);
                double er = fabs(ref * 16384 - sgpu_xf_pow(q, e16 << 12));
                mx = er > mx ? er : mx;
            }
        CHECK(mx < 11.0, "c: specular power error %.2f / 16384", mx);
        CHECK(sgpu_xf_pow(0, 0) == 16384 && sgpu_xf_pow(0, 65536) == 0 && sgpu_xf_pow(65536, 65536) == 16384 &&
              sgpu_xf_pow(32768, 65536) == 8192, "c: specular power limits");
    }
    /* the specular term: front and back color against the formula */
    {
        double mx = 0;
        for (int i = 0; i < 20000; i++) {
            struct sgpu_xf_obj os = simple_obj();
            os.flags = SGPU_XF_O_LIGHT_V | SGPU_XF_O_TWO_SIDE;
            os.nlights = 1;
            os.spec_mask = 1;
            os.shin = rnd(128 * 65536 + 1);
            double nn[3], ll[3], hh[3], s = 0, sl = 0, sh = 0;
            for (int k = 0; k < 3; k++)
                nn[k] = rndf(-1, 1), ll[k] = rndf(-1, 1), s += nn[k] * nn[k], sl += ll[k] * ll[k];
            s = sqrt(s), sl = sqrt(sl);
            if (s < .1 || sl < .1)
                continue;
            int16_t n3[3];
            for (int k = 0; k < 3; k++) {
                n3[k] = (int16_t)lround(nn[k] / s * 16384), os.light[0].l[k] = (int16_t)lround(ll[k] / sl * 16384);
                hh[k] = ll[k] / sl + (k == 2);
                sh += hh[k] * hh[k];
            }
            sh = sqrt(sh);
            if (sh < .1)
                continue;
            for (int k = 0; k < 3; k++)
                os.spec[0].h[k] = (int16_t)lround(hh[k] / sh * 16384);
            os.spec[0].s[0] = 16384, os.spec[0].s[1] = 8192;
            struct sgpu_xf_rgba cw = { 255, 255, 255, 255 }, fr, bk;
            sgpu_xf_light(cfg, &os, n3, cw, &fr, &bk);
            double ndl = 0, ndh = 0;
            for (int k = 0; k < 3; k++)
                ndl += n3[k] / 16384.0 * os.light[0].l[k] / 16384.0, ndh += n3[k] / 16384.0 * os.spec[0].h[k] / 16384.0;
            for (int sd = 0; sd < 2; sd++) {
                double nl = sd ? -ndl : ndl, nh = sd ? -ndh : ndh;
                double v = nl > 0 && (os.shin == 0 || nh > 0) ? (os.shin == 0 ? 1 : pow(nh > 1 ? 1 : nh, os.shin / 65536.0)) : 0;
                double want = fmin(255, 255 * v), got = sd ? bk.r : fr.r;
                double er = fabs(want - got);
                mx = er > mx ? er : mx;
            }
        }
        CHECK(mx < 2.0, "c: specular term error %.2f of 255", mx);
    }
    /* a positional light: attenuation, spot, ambient, diffuse and specular term against the formula */
    {
        double mx = 0;
        unsigned lit = 0, cone = 0;
        for (int i = 0; i < 30000; i++) {
            struct sgpu_xf_obj os = simple_obj();
            os.flags = SGPU_XF_O_LIGHT_V | SGPU_XF_O_TWO_SIDE;
            os.nlights = 1;
            os.spec_mask = 1;
            os.ext2 = 1, os.full_mask = 1;
            os.shin = rnd(40 * 65536);
            double nn[3], e[3], S[3], s = 0, se = 0, ss = 0, d[3], L[3], dist = 0, H[3], sh = 0;
            int16_t n3[3];
            int32_t p[3];
            for (int k = 0; k < 3; k++)
                nn[k] = rndf(-1, 1), e[k] = rndf(-1, 1), S[k] = rndf(-1, 1), s += nn[k] * nn[k], se += e[k] * e[k], ss += S[k] * S[k];
            s = sqrt(s), se = sqrt(se), ss = sqrt(ss);
            if (s < .1 || se < .1 || ss < .1)
                continue;
            for (int k = 0; k < 3; k++) {
                n3[k] = (int16_t)lround(nn[k] / s * 16384);
                os.eye[k] = (int16_t)lround(e[k] / se * 16384);
                os.full[0].s[k] = (int16_t)lround(S[k] / ss * 16384);
                p[k] = (int32_t)lround(rndf(-20, 20) * 65536);
                os.full[0].p[k] = (int32_t)lround(rndf(-20, 20) * 65536);
                os.full[0].amb[k] = (uint16_t)rnd(6000), os.light[0].d[k] = (uint16_t)rnd(16384), os.spec[0].s[k] = (uint16_t)rnd(8192);
                os.full[0].k[k] = k == 0 ? rnd(131072) + 65536 : rnd(k == 1 ? 13107 : 1311);
                d[k] = (os.full[0].p[k] - (double)p[k]) / 65536;
                dist += d[k] * d[k];
            }
            dist = sqrt(dist);
            if (dist < .5)
                continue;
            const int spot = rnd(2) != 0;
            os.spot_mask = (uint8_t)spot;
            os.full[0].cut = (uint16_t)rnd(16385), os.full[0].sexp = rnd(20 * 65536);
            double ca = 0, nl = 0, nh = 0;
            for (int k = 0; k < 3; k++) {
                L[k] = d[k] / dist;
                ca -= L[k] * os.full[0].s[k] / 16384.0, nl += L[k] * n3[k] / 16384.0;
                H[k] = L[k] + os.eye[k] / 16384.0, sh += H[k] * H[k];
            }
            sh = sqrt(sh);
            if (sh < .1 || fabs(ca - os.full[0].cut / 16384.0) < .002 || fabs(nl) < .002)   /* the edges of the cone, the terminator */
                continue;
            for (int k = 0; k < 3; k++)
                nh += H[k] / sh * n3[k] / 16384.0;
            double f = 1 / (os.full[0].k[0] / 65536.0 + os.full[0].k[1] / 65536.0 * dist + os.full[0].k[2] / 65536.0 * dist * dist);
            if (spot)
                f *= ca < os.full[0].cut / 16384.0 ? 0 : pow(ca, os.full[0].sexp / 65536.0);
            cone += spot && f == 0, lit += f > 0;
            struct sgpu_xf_rgba cw = { 255, 255, 255, 255 }, fr, bk;
            sgpu_xf_light_at(cfg, &os, p, n3, cw, &fr, &bk);
            for (int sd = 0; sd < 2; sd++) {
                double l = sd ? -nl : nl, h = sd ? -nh : nh, sp = l > 0 ? (os.shin == 0 ? 1 : h > 0 ? pow(h, os.shin / 65536.0) : 0) : 0;
                for (int k = 0; k < 3; k++) {
                    double v = os.em[k] / 16384.0 + os.amb[k] / 16384.0 +
                               f * (os.full[0].amb[k] / 16384.0 + (l > 0 ? l : 0) * os.light[0].d[k] / 16384.0 + sp * os.spec[0].s[k] / 16384.0);
                    double want = 255 * (v > 1 ? 1 : v), got = k == 0 ? (sd ? bk.r : fr.r) : k == 1 ? (sd ? bk.g : fr.g) : (sd ? bk.b : fr.b);
                    if (fabs(want - got) > mx)
                        mx = fabs(want - got);
                }
            }
        }
        CHECK(mx < 2.5, "c: positional light error %.2f of 255", mx);
        CHECK(lit > 1000 && cone > 1000, "c: positional light cases %u lit, %u outside the cone", lit, cone);
        printf("c: positional light error max %.2f of 255 (%u lit, %u outside the cone)\n", mx, lit, cone);
    }
    printf("c: limit cases done\n");
}

/* d: F-pass */
static void part_d(void)
{
    struct sgpu_xf_obj o = simple_obj();
    const int32_t a[2] = { 0, 0 }, b[2] = { 160, 0 }, c[2] = { 0, 160 };
    int64_t d = sgpu_xf_det(a, b, c);   /* (0,0) (10,0) (0,10) on the screen, y down: clockwise, GL back */
    CHECK(d > 0, "d: det of a clockwise screen triangle is positive");
    CHECK(!sgpu_xf_front(&o, d) && sgpu_xf_front(&o, -d), "d: CCW front rule");
    CHECK(!sgpu_xf_front(&o, 0), "d: det 0 is back (CCW)");
    o.flags = SGPU_XF_O_FRONT_CW;
    CHECK(sgpu_xf_front(&o, d) && !sgpu_xf_front(&o, -d) && !sgpu_xf_front(&o, 0), "d: CW front rule");
    o.flags = SGPU_XF_O_CULL_BACK;
    CHECK(sgpu_xf_cull(&o, d) && !sgpu_xf_cull(&o, -d) && sgpu_xf_cull(&o, 0), "d: cull back");
    o.flags = SGPU_XF_O_CULL_FRONT;
    CHECK(!sgpu_xf_cull(&o, d) && sgpu_xf_cull(&o, -d), "d: cull front");
    o.flags = SGPU_XF_O_CULL_FRONT | SGPU_XF_O_CULL_BACK;
    CHECK(sgpu_xf_cull(&o, d) && sgpu_xf_cull(&o, -d), "d: cull front and back");
    /* Table 2.10 (1-based: independent 3i, strip i + 2, fan i + 2) */
    for (unsigned i = 0; i < 10; i++) {
        CHECK(sgpu_xf_provoking(0, i) + 1 == 3 * (i + 1), "d: provoking independent %u", i);
        CHECK(sgpu_xf_provoking(1, i) + 1 == (i + 1) + 2, "d: provoking strip %u", i);
        CHECK(sgpu_xf_provoking(2, i) + 1 == (i + 1) + 2, "d: provoking fan %u", i);
        unsigned v[3];
        sgpu_xf_tri_vertices(1, i, v);
        CHECK(v[2] == i + 2 && ((i & 1) ? (v[0] == i + 1 && v[1] == i) : (v[0] == i && v[1] == i + 1)),
              "d: strip vertices %u", i);
        sgpu_xf_tri_vertices(2, i, v);
        CHECK(v[0] == 0 && v[1] == i + 1 && v[2] == i + 2, "d: fan vertices %u", i);
    }
    /* strip: all triangles of a planar strip have the same orientation */
    {
        const int32_t sv[6][2] = { { 0, 0 }, { 0, 160 }, { 160, 0 }, { 160, 160 }, { 320, 0 }, { 320, 160 } };
        for (unsigned i = 0; i < 4; i++) {
            unsigned v[3];
            sgpu_xf_tri_vertices(1, i, v);
            CHECK(sgpu_xf_det(sv[v[0]], sv[v[1]], sv[v[2]]) < 0, "d: strip orientation %u", i);
        }
    }
    /* alpha test: all functions at the reference and one step away (a < ref, a == ref, a > ref) */
    for (unsigned fn = 0; fn < 8; fn++) {
        const unsigned r = 128;
        const int want[8][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 },
                                 { 1, 1, 1 } };
        for (int k = 0; k < 3; k++)
            CHECK(sgpu_xf_alpha_test(fn, r - 1u + (unsigned)k, r) == want[fn][k], "d: alpha test %u at %d", fn, k - 1);
        CHECK(sgpu_xf_alpha_test(fn, 0, 0) == (fn == 2 || fn == 3 || fn == 6 || fn == 7), "d: alpha test %u, 0 and 0", fn);
        CHECK(sgpu_xf_alpha_test(fn, 255, 255) == (fn == 2 || fn == 3 || fn == 6 || fn == 7), "d: alpha test %u, 255", fn);
    }
    {   /* the descriptor word 63 */
        struct sgpu_xf_desc da, db;
        memset(&da, 0, sizeof da);
        struct sgpu_xf_hw h1 = { 32, 8, 1, 0, 0, 0, 0, 11, 3, 3, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0 }, h0 = h1;
        h0.alpha_test = 0;
        uint32_t w[SGPU_XF_DESC_WORDS];
        da.atest = 1, da.afunc = 5, da.aref = 77, da.bias = 1234;
        sgpu_xf_desc_pack(&da, w);
        CHECK(w[63] == (0x80000000u | 5u << 28 | 77u << 20 | 1234u), "d: word 63 (%08x)", w[63]);
        CHECK(!(sgpu_xf_desc_unpack(w, &h1, &db) & (SGPU_XF_DERR_RSV | SGPU_XF_DERR_OPT)) && db.atest && db.afunc == 5 &&
              db.aref == 77 && db.bias == 1234, "d: word 63 unpack");
        CHECK(sgpu_xf_desc_unpack(w, &h0, &db) & SGPU_XF_DERR_OPT, "d: alpha test without the option");
        w[63] |= 0x10000u;
        CHECK(sgpu_xf_desc_unpack(w, &h1, &db) & SGPU_XF_DERR_RSV, "d: reserved bit of word 63");
        w[63] = 0x00100000u;   /* a reference without the enable */
        CHECK(sgpu_xf_desc_unpack(w, &h1, &db) & SGPU_XF_DERR_RSV, "d: reference without the enable");
        uint32_t c2 = sgpu_xf_caps2(&h1);
        struct sgpu_xf_hw h2;
        memset(&h2, 0, sizeof h2);
        sgpu_xf_hw_from_caps2(c2, &h2);
        CHECK((c2 >> 29 & 1u) && h2.alpha_test, "d: CAPS2 bit 29");
    }
    /* order */
    struct sgpu_xf_stat st = { 0 };
    o = simple_obj();
    o.order_base = 100;
    o.order_mode = SGPU_XF_ORDER_CONST;
    CHECK(sgpu_xf_order(&o, 7, 9, &st) == 100, "d: order const");
    o.order_mode = SGPU_XF_ORDER_INDEX;
    CHECK(sgpu_xf_order(&o, 7, 9, &st) == 107, "d: order index");
    o.order_mode = SGPU_XF_ORDER_DEPTH;
    CHECK(sgpu_xf_order(&o, 7, 9, &st) == 109, "d: order depth");
    o.order_mode = SGPU_XF_ORDER_INDEX;
    CHECK(sgpu_xf_order(&o, 0xEFFF, 0, &st) == 0xEFFF && st.order_ovf == 1, "d: order saturation and counter");
    uint32_t z3[3] = { 0xFFFE0000u, 0xFFFE0000u, 0xFFFE0000u }, z0[3] = { 0x10000, 0x10000, 0x10000 };
    o.key_shift = 2;
    CHECK(sgpu_xf_depth_key(&o, z3) < sgpu_xf_depth_key(&o, z0), "d: far gives a smaller key");
    /* face normal against double */
    double worst = 0;
    for (int i = 0; i < 100000; i++) {
        int32_t p[3][3];
        int64_t r = (int64_t)1 << (unsigned)rr(4, 31);
        for (int k = 0; k < 3; k++)
            for (int j = 0; j < 3; j++)
                p[k][j] = (int32_t)rr(-r + 1, r - 1);
        int16_t n[3];
        sgpu_xf_face_normal(p[0], p[1], p[2], n);
        double e1[3], e2[3], cr[3], l = 0;
        for (int j = 0; j < 3; j++)
            e1[j] = (double)p[1][j] - p[0][j], e2[j] = (double)p[2][j] - p[0][j];
        cr[0] = e1[1] * e2[2] - e1[2] * e2[1];
        cr[1] = e1[2] * e2[0] - e1[0] * e2[2];
        cr[2] = e1[0] * e2[1] - e1[1] * e2[0];
        for (int j = 0; j < 3; j++)
            l += cr[j] * cr[j];
        l = sqrt(l);
        double el = sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]) * sqrt(e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2]);
        if (l < 1e-3 * el || l == 0)
            continue;   /* nearly degenerate: the shift to 30 bits loses the direction */
        for (int j = 0; j < 3; j++) {
            double e = fabs(n[j] - cr[j] / l * 16384.0);
            if (e > worst)
                worst = e;
        }
    }
    CHECK(worst <= 2.0, "d: face normal error %.3f LSB (Q1.14)", worst);
    /* premultiplication */
    unsigned pe = 0;
    for (unsigned cc = 0; cc < 256; cc++)
        for (unsigned fs = 0; fs < 256; fs++) {
            struct sgpu_xf_rgba col = { (uint8_t)cc, 0, 0, 0 };
            unsigned got = sgpu_xf_premul(col, fs) >> 16;
            if (got != (cc * fs + 127) / 255)
                pe++;
        }
    CHECK(pe == 0, "d: premultiplication differs from round(c fs / 255) in %u cases", pe);
    printf("d: F-pass rules done, face normal error max %.3f LSB\n", worst);
}

/* e: fog (G_XF_FOG): the mix, the factor against GL_LINEAR, the eye z against a matrix row, the descriptor */
static void part_e(const struct sgpu_xf_cfg *cfg)
{
    struct sgpu_xf_obj o = simple_obj();
    unsigned me = 0;
    for (unsigned n = 0; n < 200000; n++) {
        struct sgpu_xf_rgba c = { (uint8_t)rnd(256), (uint8_t)rnd(256), (uint8_t)rnd(256), (uint8_t)rnd(256) };
        for (int i = 0; i < 3; i++)
            o.fog_c[i] = (uint8_t)rnd(256);
        unsigned f = rnd(257);
        struct sgpu_xf_rgba g = sgpu_xf_fog_mix(&o, c, f);
        const uint8_t cin[3] = { c.r, c.g, c.b }, cout[3] = { g.r, g.g, g.b };
        for (int i = 0; i < 3; i++)
            me += cout[i] != (f * cin[i] + (256u - f) * o.fog_c[i] + 128u) / 256u;
        me += g.a != c.a;
    }
    CHECK(me == 0, "e: fog mix differs from (f c + (256 - f) fc + 128) / 256 in %u channels", me);
    double worst = 0;
    unsigned bad = 0, skip = 0;
    for (unsigned n = 0; n < 200000; n++) {
        double start = rnd(4) ? rndf(-50, 500) : rndf(-1, 1), r = rnd(3) ? rndf(0.01, 2000) : rndf(1e-4, 0.01);
        if (rnd(10) == 0)
            r = rndf(1e4, 1e6);
        double end = start + r;
        if (sgpu_xf_fog_linear(&o, start, end)) {
            skip++;
            continue;
        }
        double dist = rnd(2) ? rndf(start - r, end + r) : rndf(0, 60000);
        if (dist < 0)
            dist = -dist;
        if (dist > 1e5)
            dist = rndf(0, 1e5);
        int64_t e = (int64_t)floor(dist * 65536.0) * (rnd(2) ? 1 : -1);
        unsigned f = sgpu_xf_fog_f(&o, e);
        double ex = 256.0 * (end - dist) / r, t = 256.0 * dist / r;
        ex = ex < 0 ? 0 : ex > 256 ? 256 : ex;
        double err = fabs((double)f - ex), tol = 1.5 + t / 65536.0 + (double)(1u << o.fog_dsh) / 256.0 / r + 1e-9;
        if (err / tol > worst)
            worst = err / tol;
        bad += err > tol;
    }
    CHECK(bad == 0 && skip < 1000, "e: fog factor outside the bound in %u cases (%u ranges skipped)", bad, skip);
    CHECK(sgpu_xf_fog_linear(&o, 5, 5) && sgpu_xf_fog_linear(&o, 6, 5), "e: an empty fog range is not modelled");
    unsigned re = 0;
    for (unsigned n = 0; n < 100000; n++) {
        for (int j = 0; j < 4; j++)
            o.fog_row[j] = o.m[2][j] = (int32_t)(rnd64() >> (32 + rnd(16)));
        int32_t p[4] = { (int32_t)(rnd64() >> (32 + rnd(12))), (int32_t)(rnd64() >> (32 + rnd(12))),
                         (int32_t)(rnd64() >> (32 + rnd(12))), 65536 };
        struct sgpu_xf_hc h = sgpu_xf_matrix(cfg, &o, p, NULL);
        re += sgpu_xf_fog_e(cfg, &o, p) != h.z;
    }
    CHECK(re == 0, "e: the eye z differs from a matrix row in %u cases", re);
    {   /* GL_EXP and GL_EXP2 (G_XF_FOG_EXP): the factor against the GL formula, densities 1e-4 .. 100 */
        double we[2] = { 0, 0 };
        unsigned eb = 0, es = 0;
        for (unsigned n = 0; n < 200000; n++) {
            int m2 = (int)rnd(2);
            double dens = exp(rndf(log(1e-4), log(100.0)));
            if (sgpu_xf_fog_exp(&o, dens, m2)) {
                es++;
                continue;
            }
            double zmax = (m2 ? 4.0 : 8.0) / dens, dist = rnd(8) ? rndf(0, 1.2 * zmax) : rndf(0, 1e5);
            if (rnd(50) == 0)
                dist = 0;
            int64_t e = (int64_t)floor(dist * 65536.0) * (rnd(2) ? 1 : -1);
            unsigned f = sgpu_xf_fog_f(&o, e);
            double x = dens * dist, ex = 256.0 * (m2 ? exp(-x * x) : exp(-x));
            /* table: half an interval of the slope and the rounding; the 17-bit k; the eye z in 16.16 (one step
             * of e is density / 65536 in x, the slope is at most 256) */
            double err = fabs((double)f - ex), tol = (m2 ? 1.0 : 1.5) + 2e-4 * 256.0 * x + 256.0 * dens / 65536.0;
            if (err > we[m2])
                we[m2] = err;
            eb += err > tol;
        }
        CHECK(eb == 0 && es == 0, "e: GL_EXP/EXP2 fog factor outside the bound in %u cases (%u densities skipped; "
              "largest error EXP %.2f, EXP2 %.2f)", eb, es, we[0], we[1]);
        /* each table index of both modes: d = i, k = 1, sh = 0 */
        unsigned te = 0;
        for (unsigned m = SGPU_XF_FOG_EXP; m <= SGPU_XF_FOG_EXP2; m++)
            for (unsigned i = 0; i < 1100; i++) {
                o.fog_mode = m, o.fog_k = 1, o.fog_sh = 0, o.fog_dsh = 0;
                unsigned f = sgpu_xf_fog_f(&o, (int64_t)i * (i & 1 ? -1 : 1));
                double x = (i < 1023 ? i : 1023) + 0.5, g = m == SGPU_XF_FOG_EXP ? exp(-x * 8.0 / 1024.0)
                                                                                  : exp(-(x * 4.0 / 1024.0) * (x * 4.0 / 1024.0));
                te += f != (unsigned)floor(256.0 * g + 0.5);
            }
        CHECK(te == 0, "e: %u fog table entries differ from round(256 exp(-x)) and round(256 exp(-x^2))", te);
        CHECK(!sgpu_xf_fog_exp(&o, 0, 1) && o.fog_mode == SGPU_XF_FOG_LINEAR && sgpu_xf_fog_f(&o, 123456789) == 256,
              "e: fog density 0 is not f = 256");
        CHECK(sgpu_xf_fog_exp(&o, -1, 0) && sgpu_xf_fog_exp(&o, 1e7, 1), "e: an invalid fog density is modelled");
    }
    {   /* the descriptor */
        struct sgpu_xf_hw h1 = { 32, 8, 1, 0, 0, 0, 0, 11, 3, 3, 1, 0, 1, 0, 1, 0, 0, 1, 1, 0, 0 }, h0 = h1;
        h0.fog = 0;
        struct sgpu_xf_desc da, db;
        memset(&da, 0, sizeof da);
        da.ext = 1, da.o.fog = 1, da.rec_type = SGPU_XF_REC_PNC32;
        for (int j = 0; j < 4; j++)
            da.o.fog_row[j] = -12345 * (j + 1);
        da.o.fog_c[0] = 1, da.o.fog_c[1] = 2, da.o.fog_c[2] = 3;
        da.o.fog_k = 0x1ABCD, da.o.fog_dsh = 19, da.o.fog_sh = 45, da.o.fog_a = -77;
        uint32_t w[SGPU_XF_DESC_WORDS], x[SGPU_XF_DESC_WORDS];
        sgpu_xf_desc_pack(&da, w);
        sgpu_xf_ext_pack(&da.o, x);
        unsigned e1 = sgpu_xf_desc_unpack(w, &h1, &db);
        e1 |= sgpu_xf_ext_unpack(x, &db.o);
        CHECK(!e1 && db.o.fog && db.o.fog_row[3] == -49380 && db.o.fog_c[2] == 3 && db.o.fog_k == 0x1ABCD &&
                  db.o.fog_dsh == 19 && db.o.fog_sh == 45 && db.o.fog_a == -77 && (w[0] & SGPU_XF_D0_FOG) &&
                  x[45] == (0x1ABCDu | 19u << 17 | 45u << 24),
              "e: fog descriptor round trip (error %x)", e1);
        CHECK(sgpu_xf_desc_unpack(w, &h0, &db) & SGPU_XF_DERR_OPT, "e: fog without the option");
        {   /* the fog mode (word 0 bits 13:12) */
            struct sgpu_xf_desc dm = da;
            struct sgpu_xf_hw h2 = h1;
            dm.o.fog_mode = SGPU_XF_FOG_EXP2;
            uint32_t wm[SGPU_XF_DESC_WORDS];
            sgpu_xf_desc_pack(&dm, wm);
            CHECK(!sgpu_xf_desc_unpack(wm, &h1, &db) && db.o.fog_mode == SGPU_XF_FOG_EXP2 &&
                      (wm[0] & SGPU_XF_D0_FOGM) == 2u << SGPU_XF_D0_FOGM_SH, "e: fog mode round trip");
            h2.fog_exp = 0;
            CHECK(sgpu_xf_desc_unpack(wm, &h2, &db) & SGPU_XF_DERR_OPT, "e: GL_EXP2 fog without G_XF_FOG_EXP");
            wm[0] |= SGPU_XF_D0_FOGM;
            CHECK(sgpu_xf_desc_unpack(wm, &h1, &db) & SGPU_XF_DERR_RSV, "e: fog mode 3 is not reserved");
            wm[0] = (wm[0] & ~(SGPU_XF_D0_FOGM | SGPU_XF_D0_FOG)) | 1u << SGPU_XF_D0_FOGM_SH;
            CHECK(sgpu_xf_desc_unpack(wm, &h1, &db) & SGPU_XF_DERR_COMB, "e: a fog mode without fog");
        }
        uint32_t v[SGPU_XF_DESC_WORDS];
        memcpy(v, w, sizeof v);
        v[0] &= ~SGPU_XF_D0_EXT;
        CHECK(sgpu_xf_desc_unpack(v, &h1, &db) & SGPU_XF_DERR_COMB, "e: fog without the EXT block");
        memcpy(v, w, sizeof v);
        v[0] = (v[0] & ~(3u << SGPU_XF_D0_REC_SH)) | SGPU_XF_REC_P16 << SGPU_XF_D0_REC_SH;
        CHECK(sgpu_xf_desc_unpack(v, &h1, &db) & SGPU_XF_DERR_COMB, "e: fog with P16 records");
        sgpu_xf_desc_unpack(w, &h1, &db);
        memcpy(v, x, sizeof v);
        v[44] |= 1u << 24;
        CHECK(sgpu_xf_ext_unpack(v, &db.o) & SGPU_XF_DERR_RSV, "e: reserved bits of EXT word 44");
        memcpy(v, x, sizeof v);
        v[45] |= 1u << 22;
        CHECK(sgpu_xf_ext_unpack(v, &db.o) & SGPU_XF_DERR_RSV, "e: reserved bits of EXT word 45");
        memcpy(v, x, sizeof v);
        v[45] = (v[45] & ~(31u << 17)) | 25u << 17;
        CHECK(sgpu_xf_ext_unpack(v, &db.o) & SGPU_XF_DERR_RSV, "e: fog_dsh 25");
        memcpy(v, w, sizeof v);
        v[0] &= ~SGPU_XF_D0_FOG;
        da.o.fog = 0;
        sgpu_xf_desc_unpack(v, &h1, &db);
        CHECK(sgpu_xf_ext_unpack(x, &db.o) & SGPU_XF_DERR_RSV, "e: fog words without SGPU_XF_D0_FOG");
    }
    printf("e: fog: mix exact, factor error / bound max %.3f, eye z = matrix row\n", worst);
}

int main(int argc, char **argv)
{
    unsigned long n = 1000000;
    struct sgpu_xf_cfg cfg = sgpu_xf_cfg_default();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc)
            n = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc)
            cfg.coord_w = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc)
            rs = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-v"))
            verbose = 1;
        else {
            fprintf(stderr, "usage: %s [-n N] [-w 25|32] [-s SEED] [-v]\n", argv[0]);
            return 2;
        }
    }
    if (cfg.coord_w != 25 && cfg.coord_w != 32) {
        fprintf(stderr, "-w must be 25 or 32\n");
        return 2;
    }
    printf("sgpu_xf_check: coord_w %u, lights %u, %lu random cases\n", cfg.coord_w, cfg.lights, n);
    part_a(&cfg, n);
    part_b(&cfg);
    part_c(&cfg);
    part_d();
    part_e(&cfg);
    printf("hash %016" PRIx64 "\n", fnv);
    printf("%s (%u failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
