/* -----------------------------------------------------------------------------
 * File       : sgpu_tri_vec.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: Test vectors of the hardware triangle setup sgpu_tri_setup
 *              (rtl/geometry/sgpu_tri_setup.vhd, option
 *              G_HW_SETUP, doc/ARCHITECTURE.md sections 7.5 and 7.6).
 *
 *              The tool makes a stream of lists. Each list has random
 *              entries and ends with an END entry: TRI entries
 *              (sgpu_tri_entry, sgpu_tri_entry_zg) of many classes, mixed
 *              with entries that the setup passes through (RECT, TRAP with
 *              random flags and their units, unknown ops). The expected
 *              output is the normative C setup of libsgpu: a TRI becomes the
 *              entry of sgpu_tri_hw() (the TRAP of sgpu_tri_setup_s(); with
 *              Z and G: sgpu_tri_setup_zg() with the planes of
 *              sgpu_tri_planes()) or nothing (CULL flag and sgpu_tri_cull(),
 *              flag Z or G without the option); each other entry is
 *              unchanged.
 *
 *              The tool also has a bit-accurate model of the hardware data
 *              path (hw_tri: 18-bit vertices, a radix-4 divider with sign
 *              and magnitude, c from the remainder, 32-bit wrap; hw_planes:
 *              the numerators of the planes, the divider groups with the
 *              shifted denominator and a variable number of steps, the
 *              quotients modulo 2^36, p0). Each TRI of the stream goes
 *              through the model and the C setup, and the tool stops at the
 *              first difference. Option -m N checks N more random triangles
 *              without files (all options, random Z and G units).
 *
 *              Usage: sgpu_tri_vec [options] OUT_BASE
 *                -s SEED   random seed (default 1)
 *                -n NTRI   TRI entries in the stream (default 20000)
 *                -w W -h H video size (default 1280 x 720)
 *                -u UNITS  entry width in units (G_UNITS, default 3). Pass
 *                          entries have at most UNITS units.
 *                -c CAPS   options of the setup: bit 1 G_ZBUFFER,
 *                          bit 2 G_GOURAUD (G_HW_SETUP is always on). With
 *                          -c, each entry has all its units (list form, 1
 *                          to 7 units) and the test bench puts the units
 *                          into the slots of the configuration
 *                          (tb_sgpu_tri_setup G_SLOTS); -u is not used.
 *                          TRI entries get Z and G units of many classes.
 *                -z        the setup has depth functions (G_ZFUNC, with
 *                          -c or -m): most TRI entries get a random depth
 *                          function in bits 23:21, and the expected TRAP of
 *                          a TRI with Z keeps them (test bench G_ZFUNC).
 *                          Without -z the setup has no G_ZFUNC: the bits
 *                          have no function and the TRAP has 0 there.
 *                -l LEN    mean entries for each list (default 200)
 *                -m N      model check of N more triangles, then exit
 *              Output (one 32-bit word for each line, 4 lines for each unit,
 *              the format of the list .hex files):
 *                OUT_BASE_in.hex   input stream (lists, each with END)
 *                OUT_BASE_exp.hex  expected output stream (with END)
 *                OUT_BASE_cnt.txt  one line for each list: TRI entries,
 *                                  dropped TRI, y0 mismatches
 *              The tool prints the clocks of the D stage for the visible
 *              TRI entries with Z or G: max(17, mz, mc) + 1, mz and mc are
 *              the steps of the plane dividers (the rate of these TRI).
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sgpu_tri.h"

static uint64_t rs = 0x9E3779B97F4A7C15ull;

static uint64_t rnd64(void)
{
    /* splitmix64 */
    uint64_t z = (rs += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static uint32_t rnd(void) { return (uint32_t)(rnd64() >> 32); }

/* uniform in [a, b] */
static int32_t rr(int64_t a, int64_t b) { return (int32_t)(a + (int64_t)(rnd64() % (uint64_t)(b - a + 1))); }

static int chance(unsigned pct) { return rnd() % 1000u < pct; }   /* pct in 1/1000 */

static unsigned W = 1280, H = 720, UNITS = 3;
static unsigned CAPS = SGPU_CAPS_HW_SETUP;   /* options of the setup (-c) */
static int SLOTS;                            /* -c: entries in list form, the test bench maps the slots */
static int ZFUNC;                            /* -z: the setup has G_ZFUNC (bits 23:21 of a TRI with Z) */
static int POFS;                             /* -p: the setup has G_POLY_OFFSET (field of the Z unit word 0) */
static unsigned long n_pofs, n_pofs_clamp;   /* -p: visible TRI with an offset field, with a clamped bias */

/* ---------------------------------------------------------------------------
 * Bit-accurate model of the hardware (rtl/geometry/sgpu_tri_setup.vhd)
 * ------------------------------------------------------------------------- */

static int in_range(int32_t v)
{
    uint32_t u = (uint32_t)v;
    return (u >> 17) == 0u || (u >> 16) == 0xFFFFu;
}

/* low 18 bits, sign extended */
static int32_t s18(int32_t v) { return (int32_t)((uint32_t)v << 14) >> 14; }

/* Radix-4 restoring division of a << 16 by d (no division operator, as rtl/lib/sgpu_div_r4.vhd):
 * 17 steps, an 18-bit remainder register, t = 4 rem + 2 bits (20 bits) */
static void div4(uint32_t a, uint32_t d, uint64_t *q, uint32_t *r)
{
    uint64_t dd = (uint64_t)a << 16, qq = 0;
    uint32_t rem = 0;
    for (int i = 0; i < 17; i++) {
        uint32_t t = rem * 4u + (uint32_t)((dd >> 32) & 3u);
        dd = (dd << 2) & 0x3FFFFFFFFull;
        unsigned dig = 0;
        if (t >= 3u * d) dig = 3;
        else if (t >= 2u * d) dig = 2;
        else if (t >= d) dig = 1;
        rem = (t - dig * d) & 0x3FFFFu;
        qq = (qq << 2 | dig) & 0x3FFFFFFFFull;
    }
    *q = qq;
    *r = rem;
}

struct hw_edge {
    int32_t x0, dx;
};

static void hw_edge_calc(struct hw_edge *e, int32_t xa, int32_t ya, int32_t xb, int32_t yb)
{
    uint32_t dy = (uint32_t)(yb - ya) & 0x3FFFFu;     /* >= 0 after the sort */
    int32_t ddx = xb - xa;                            /* 19-bit signed */
    uint32_t adx = (uint32_t)(ddx < 0 ? -ddx : ddx) & 0x3FFFFu;
    int neg = ddx < 0;
    uint32_t k = (uint32_t)(8 - ya) & 15u;
    uint32_t base = (uint32_t)xa * 4096u - 0x8000u;
    uint64_t qu;
    uint32_t ru;
    div4(adx, dy, &qu, &ru);
    /* Q: 36-bit two's complement, R: 18 bits */
    uint64_t q36 = neg ? (0ull - (qu + (ru != 0))) & 0xFFFFFFFFFull : qu;
    uint32_t r = (neg && ru) ? dy - ru : ru;
    int64_t qs = (int64_t)(q36 << 28) >> 28;
    e->dx = qs > INT32_MAX ? INT32_MAX : qs < INT32_MIN ? INT32_MIN : (int32_t)qs;
    uint64_t kq = (k * q36) & 0xFFFFFFFFFull;
    uint32_t q32 = (uint32_t)(kq >> 4), f = (uint32_t)(kq & 15u);
    uint32_t kr = k * r, g = (16u - f) * dy;
    uint32_t inc = (f != 0 || kr != 0) + (kr > g);
    e->x0 = (int32_t)(base + q32 + inc);
}

/* ---------------------------------------------------------------------------
 * Planes: model of the plane path of sgpu_tri_setup.vhd
 *   F  numerators: dv1 = v1 - v0, dv2 = v2 - v0 (33 bits signed; colors: the
 *      byte difference), the products with the unsorted vertex differences
 *      (19 bits), X = dv1 dy2 - dv2 dy1, Y = dv2 dx1 - dv1 dx2, with the
 *      operands swapped for A < 0 (A the determinant, 53 bits),
 *      N = X * 2^sh + (|A| >> 1) (sh 4 for Z, 20 for a color, 58 bits),
 *      M = N >= 0 ? N : ~N (floor(N / d) = ~floor(~N / d) for N < 0).
 *      Group Z (2 numerators, 56 bits) and group C (6 numerators, 48 bits):
 *      m = max(0, ceil((bitlen(OR of the M of the group) - bitlen(|A|) + 1)
 *      / 2)) quotient digits, D1 = |A| << 2 (m - 1), D3 = 3 D1.
 *   D  radix-4 restoring division with m steps: the denominator registers
 *      D1, D3 of the group shift right by 2 bits after each step, the
 *      remainder starts with M, the quotient register keeps the low 36 bits.
 *   P  q = neg ? ~Q : Q (36 bits), t = q_x (8 - x0) + q_y (8 - y0) + 8
 *      modulo 2^36, p0 = v0 + t[35:4], px = q_x[31:0], py = q_y[31:0].
 * ------------------------------------------------------------------------- */

#define M36 0xFFFFFFFFFull

static unsigned bitlen(uint64_t v)
{
    unsigned n = 0;
    while (v) {
        n++;
        v >>= 1;
    }
    return n;
}

static int64_t sxt(uint64_t v, unsigned bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }

static void model_fail(const char *what)
{
    fprintf(stderr, "model: %s out of the hardware width\n", what);
    exit(1);
}

/* the steps of the last plane setup, statistics of the D clocks */
static unsigned last_mz, last_mc;
static unsigned long hist_d[64], n_zg_vis;

/* one divider group: num[n] (M values, wbits bits), ad = |A|; returns m, writes q (36 bits) */
static unsigned hw_div_group(uint64_t q[], const uint64_t num[], unsigned n, unsigned wbits, uint64_t ad)
{
    uint64_t orv = 0;
    for (unsigned i = 0; i < n; i++) {
        if (num[i] >> wbits)
            model_fail("divider numerator");
        orv |= num[i];
    }
    int diff = (int)bitlen(orv) - (int)bitlen(ad) + 1;
    unsigned m = diff <= 0 ? 0u : (unsigned)(diff + 1) / 2u;
    if (m > wbits / 2)
        model_fail("steps");
    uint64_t d1 = m ? ad << (2 * (m - 1)) : 0, d3 = 3 * d1;
    if (d1 >> wbits || d3 >> (wbits + 2))
        model_fail("divider denominator");
    uint64_t r[8], qq[8];
    for (unsigned i = 0; i < n; i++) {
        r[i] = num[i];
        qq[i] = 0;
    }
    for (unsigned st = 0; st < m; st++) {
        for (unsigned i = 0; i < n; i++) {
            /* t_j = R - j D (the largest j with t_j >= 0) */
            unsigned dig = r[i] >= d3 ? 3u : r[i] >= 2 * d1 ? 2u : r[i] >= d1 ? 1u : 0u;
            r[i] -= dig == 3 ? d3 : dig * d1;
            qq[i] = ((qq[i] << 2) | dig) & M36;
        }
        d1 >>= 2;
        d3 >>= 2;
    }
    for (unsigned i = 0; i < n; i++) {
        if (r[i] >= ad)
            model_fail("remainder (the result is not floor)");
        q[i] = qq[i];
    }
    return m;
}

/* Planes of a TRI: X[i], Y[i] the 18-bit vertices in list order, A the determinant. zv: z of the
 * vertices (has_z), cv[k][i]: byte of channel k at vertex i (has_g). Writes pl[0] (Z) and pl[1..3]
 * (R, G, B). */
static void hw_planes(struct sgpu_plane pl[4], const int32_t X[3], const int32_t Y[3], int64_t A, int has_z,
                      const uint32_t zv[3], int has_g, const uint32_t cv[3][3])
{
    int64_t dx1 = X[1] - X[0], dy1 = Y[1] - Y[0], dx2 = X[2] - X[0], dy2 = Y[2] - Y[0];
    int neg_a = A < 0;
    uint64_t ad = (uint64_t)(neg_a ? -A : A);
    if (ad >> 37)
        model_fail("|A|");
    uint64_t h = ad >> 1;
    uint64_t mnum[8];
    int nneg[8];
    uint32_t v0[4];
    for (unsigned k = 0; k < 4; k++) {
        int64_t dv1, dv2;
        unsigned sh;
        if (k == 0) {
            dv1 = (int64_t)zv[1] - zv[0];
            dv2 = (int64_t)zv[2] - zv[0];
            v0[0] = zv[0];
            sh = 4;
        } else {
            dv1 = (int64_t)cv[k - 1][1] - cv[k - 1][0];
            dv2 = (int64_t)cv[k - 1][2] - cv[k - 1][0];
            v0[k] = cv[k - 1][0] << 16 | 0x8000u;
            sh = 20;
        }
        if (sxt((uint64_t)dv1, 33) != dv1 || sxt((uint64_t)dv2, 33) != dv2)
            model_fail("dv");
        int64_t p1 = dv1 * dy2, p2 = dv2 * dy1, p3 = dv2 * dx1, p4 = dv1 * dx2;
        if (sxt((uint64_t)p1, 52) != p1 || sxt((uint64_t)p2, 52) != p2 || sxt((uint64_t)p3, 52) != p3
            || sxt((uint64_t)p4, 52) != p4)
            model_fail("products");
        int64_t xs = neg_a ? p2 - p1 : p1 - p2, ys = neg_a ? p4 - p3 : p3 - p4;
        if (sxt((uint64_t)xs, 53) != xs || sxt((uint64_t)ys, 53) != ys)
            model_fail("X, Y");
        int64_t n[2] = { (int64_t)((uint64_t)xs << sh) + (int64_t)h, (int64_t)((uint64_t)ys << sh) + (int64_t)h };
        for (unsigned j = 0; j < 2; j++) {
            if (sxt((uint64_t)n[j], 58) != n[j])
                model_fail("N");
            nneg[2 * k + j] = n[j] < 0;
            mnum[2 * k + j] = (uint64_t)(n[j] < 0 ? ~n[j] : n[j]);
        }
    }
    uint64_t q[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    last_mz = has_z ? hw_div_group(q, mnum, 2, 56, ad) : 0;
    last_mc = has_g ? hw_div_group(q + 2, mnum + 2, 6, 48, ad) : 0;
    for (unsigned k = 0; k < 4; k++) {
        uint64_t qx = (nneg[2 * k] ? ~q[2 * k] : q[2 * k]) & M36;
        uint64_t qy = (nneg[2 * k + 1] ? ~q[2 * k + 1] : q[2 * k + 1]) & M36;
        uint64_t a = (uint64_t)(int64_t)(8 - X[0]), b = (uint64_t)(int64_t)(8 - Y[0]);
        uint64_t t = (qx * a + qy * b + 8) & M36;
        pl[k].p0 = v0[k] + (uint32_t)(t >> 4);
        pl[k].px = (uint32_t)qx;
        pl[k].py = (uint32_t)qy;
    }
}

/* Returns the units of the output (0, 2, 3, up to 7 with Z and G); *y0err = 1 if the output y0 is not
 * the TRI y0 */
static int hw_tri(struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS], const struct sgpu_entry *e, int *y0err)
{
    uint32_t fl = sgpu_flags(e);
    int32_t x[3], y[3], X[3], Y[3];
    int inr = 1;
    *y0err = 0;
    for (unsigned i = 0; i < 3; i++) {
        x[i] = sgpu_tri_v(e, i, 0);
        y[i] = sgpu_tri_v(e, i, 1);
        inr &= in_range(x[i]) && in_range(y[i]);
        X[i] = s18(x[i]);
        Y[i] = s18(y[i]);
    }
    int has_z = (fl & SGPU_F_Z) != 0, has_g = (fl & SGPU_F_G) != 0;
    if ((has_z && !(CAPS & SGPU_CAPS_ZBUFFER)) || (has_g && !(CAPS & SGPU_CAPS_GOURAUD)))
        return 0;
    if (!inr)
        return 0;
    int lo = 1, hi = 1;
    for (unsigned i = 0; i < 3; i++) {
        lo &= X[i] <= -8;
        hi &= X[i] > 16 * (int32_t)W + 8;
    }
    if (lo || hi)
        return 0;
    /* sort by (y, x) from the three compares */
    int64_t key[3];
    for (unsigned i = 0; i < 3; i++)
        key[i] = (int64_t)Y[i] * 262144 + (X[i] + 131072);
    int a = key[1] < key[0], b = key[2] < key[1], c = key[2] < key[0];
    int it = 0, im = 1, ib = 2, odd = 0;
    if (!a && !b && !c) { it = 0; im = 1; ib = 2; odd = 0; }
    else if (!a && b && !c) { it = 0; im = 2; ib = 1; odd = 1; }
    else if (a && !b && !c) { it = 1; im = 0; ib = 2; odd = 1; }
    else if (a && !b && c) { it = 1; im = 2; ib = 0; odd = 0; }
    else if (!a && b && c) { it = 2; im = 0; ib = 1; odd = 0; }
    else if (a && b && c) { it = 2; im = 1; ib = 0; odd = 1; }
    int64_t A = (int64_t)(X[1] - X[0]) * (Y[2] - Y[0]) - (int64_t)(X[2] - X[0]) * (Y[1] - Y[0]);
    if (A == 0)
        return 0;
    if ((fl & SGPU_F_CULL) && A >= 0)
        return 0;
    int m_left = odd ? A > 0 : A < 0;
    int32_t tx = X[it], ty = Y[it], mx = X[im], my = Y[im], bx = X[ib], by = Y[ib];
    int32_t nt = (ty + 7) >> 4, nm = (my + 7) >> 4, nb = (by + 7) >> 4;
    if (nb <= nt || nb <= 0 || nt >= (int32_t)H)
        return 0;
    struct hw_edge ed[3];
    hw_edge_calc(&ed[0], tx, ty, bx, by);
    hw_edge_calc(&ed[1], tx, ty, mx, my);
    hw_edge_calc(&ed[2], mx, my, bx, by);
    int32_t h = (int32_t)H, n0[3] = { nt, nt, nm };
    int merge = nm > nt && nb > nm && nm > 0 && nm < h;
    int upper = nm > nt && (nt > 0 ? nt : 0) < (nm < h ? nm : h);
    int lower = nb > nm && (nm > 0 ? nm : 0) < (nb < h ? nb : h);
    int32_t y0, y1;
    int l, r;
    if (merge || upper) {
        y0 = nt > 0 ? nt : 0;
        y1 = merge ? (nb < h ? nb : h) : (nm < h ? nm : h);
        l = m_left ? 1 : 0;
        r = m_left ? 0 : 1;
    } else if (lower) {
        y0 = nm > 0 ? nm : 0;
        y1 = nb < h ? nb : h;
        l = m_left ? 2 : 0;
        r = m_left ? 0 : 2;
    } else {
        fprintf(stderr, "model: no part (not expected)\n");
        return 0;
    }
    uint32_t offl = (uint32_t)(n0[l] < 0 ? -n0[l] : 0), offr = (uint32_t)(n0[r] < 0 ? -n0[r] : 0);
    int32_t L = (int32_t)((uint32_t)ed[l].x0 + offl * (uint32_t)ed[l].dx);
    int32_t R = (int32_t)((uint32_t)ed[r].x0 + offr * (uint32_t)ed[r].dx);
    struct sgpu_entry t[3];
    sgpu_trap(t, (unsigned)y0, (unsigned)y1, sgpu_order(e), e[0].w[2], L, ed[l].dx, R, ed[r].dx);
    *y0err = (unsigned)y0 != sgpu_y0(e);
    int n = 2;
    if (merge) {
        t[0].w[0] |= SGPU_F_S;
        t[2] = sgpu_trap_switch((unsigned)nm, m_left ? 0u : 1u, ed[2].x0, ed[2].dx);
        n = 3;
    }
    /* raster fields (SGPU_CAPS3_RASTER): word 3 of unit 0 (22:0 scissor with enable 22, 26:23 protected
     * bytes) and word 0 of unit 1 (23:0 without the texture bit 12) of the TRI */
    uint32_t rw = e[0].w[3];
    t[1].w[0] |= e[1].w[0] & 0x00FFEFFFu;
    t[0].w[0] |= ((rw >> 23) & 7u) << 13;
    t[0].w[1] |= ((rw >> 26) & 1u) << 13;
    if (rw & (1u << 22)) {
        if (!merge) {
            t[0].w[0] |= SGPU_F_S;
            t[2] = sgpu_trap_switch(0x1FFFu, 0, 0, 0);
            n = 3;
        }
        t[2].w[3] = rw & 0x7FFFFFu;
    }
    if (!has_z && !has_g) {
        memcpy(out, t, (size_t)n * sizeof(*t));
        return n;
    }
    /* planes from the vertex values of the Z and G units */
    uint32_t zv[3] = { 0, 0, 0 }, cv[3][3];
    memset(cv, 0, sizeof cv);
    for (unsigned i = 0; i < 3; i++) {
        if (has_z)
            zv[i] = e[sgpu_tri_z_unit(e)].w[1 + i];
        if (has_g)
            for (unsigned k = 0; k < 3; k++)
                cv[k][i] = e[sgpu_tri_g_unit(e) + k].w[1 + i] & 0xFFu;
    }
    struct sgpu_plane pl[4];
    hw_planes(pl, X, Y, A, has_z, zv, has_g, cv);
    /* -p: polygon offset as in the setup (G_POLY_OFFSET): m = the larger magnitude of px, py, saturated to 24 bits,
     * the product with the signed 4.4 factor, the arithmetic shift, units * 65536, then the clamp to the vertices */
    uint32_t pf = e[sgpu_tri_z_unit(e)].w[0] & 0xFFFFFFu;
    if (POFS && has_z && pf) {
        int64_t px = (int32_t)pl[0].px, py = (int32_t)pl[0].py;
        int64_t m = px < 0 ? -px : px;
        if ((py < 0 ? -py : py) > m)
            m = py < 0 ? -py : py;
        if (m > 16777215)
            m = 16777215;
        int64_t prod = (int64_t)(int8_t)(pf & 0xFFu) * m;     /* 8 x 25 bits */
        int64_t bias = (prod >> 4) + (int64_t)(int16_t)(pf >> 8) * 65536;
        int64_t lo = -(int64_t)zv[0], hi = 4294967295LL - (int64_t)zv[0];
        for (unsigned i = 1; i < 3; i++) {
            lo = -(int64_t)zv[i] > lo ? -(int64_t)zv[i] : lo;
            hi = 4294967295LL - (int64_t)zv[i] < hi ? 4294967295LL - (int64_t)zv[i] : hi;
        }
        n_pofs++;
        if (bias < lo || bias > hi)
            n_pofs_clamp++;
        bias = bias < lo ? lo : bias > hi ? hi : bias;
        pl[0].p0 = (uint32_t)((uint64_t)pl[0].p0 + (uint64_t)bias);
    }
    unsigned dl = 17;
    dl = last_mz > dl ? last_mz : dl;
    dl = last_mc > dl ? last_mc : dl;
    hist_d[dl + 1]++;
    n_zg_vis++;
    return (int)sgpu_trap_add_zg(out, t, (size_t)n, fl & (SGPU_F_Z | SGPU_F_ZW | SGPU_F_G | (ZFUNC ? SGPU_F_ZFUNC : 0u)),
                                 pl);
}

/* The normative result (libsgpu): units of the output, 0 if dropped. sgpu_tri_hw() models the setup
 * with depth functions (G_ZFUNC, CAPS2 bit 22: it copies bits 23:21 of a TRI with Z to the TRAP).
 * Without -z the setup under test has no G_ZFUNC (tb_sgpu_tri_setup G_ZFUNC false): there the bits
 * have no function, the hardware ignores them (0 in the TRAP), thus sgpu_tri_hw() gets the TRI
 * without the bits, as hw_tri(). e has SGPU_TRI_MAX_UNITS units. */
static int ref_tri(struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS], const struct sgpu_entry *e)
{
    struct sgpu_entry c[SGPU_TRI_MAX_UNITS];
    memcpy(c, e, sizeof c);
    if (!ZFUNC)
        c[0].w[0] &= ~SGPU_F_ZFUNC;
    if (!POFS && (sgpu_flags(c) & SGPU_F_Z))
        c[sgpu_tri_z_unit(c)].w[0] &= 0xFF000000u;   /* without G_POLY_OFFSET the setup ignores the field */
    return sgpu_tri_hw(out, c, CAPS, W, H);
}

/* ---------------------------------------------------------------------------
 * Random triangles
 * ------------------------------------------------------------------------- */

#define VMIN SGPU_TRI_VMIN
#define VMAX SGPU_TRI_VMAX

static int32_t clampv(int64_t v) { return (int32_t)(v < VMIN ? VMIN : v > VMAX ? VMAX : v); }

static int32_t bad_value(void)
{
    switch (rnd() % 8u) {
    case 0: return VMIN - 1;
    case 1: return VMAX + 1;
    case 2: return INT32_MIN;
    case 3: return INT32_MAX;
    case 4: return rr(VMAX + 1, INT32_MAX);
    case 5: return rr(INT32_MIN, VMIN - 1);
    case 6: return (int32_t)(rnd() | 0x00020000u);   /* bit 17 set: out of range if positive */
    default: return (int32_t)rnd();
    }
}

static const char *const cls_name[] = { "small", "medium", "large", "full range", "outside range", "degenerate",
                                        "flat", "tiny dy", "screen border", "line phase", "garbage", "thin",
                                        "det +-1" };
#define NCLS 13
static unsigned long cls_cnt[NCLS], cls_vis[NCLS];

/* random vertex near the screen (28.4), with a margin in pixels */
static void near(int32_t p[2], int margin)
{
    p[0] = rr(-16 * margin, 16 * ((int64_t)W + margin));
    p[1] = rr(-16 * margin, 16 * ((int64_t)H + margin));
}

/* a * s + b * t = gcd(a, b) (extended Euclid) */
static int64_t egcd(int64_t a, int64_t b, int64_t *s, int64_t *t)
{
    if (b == 0) {
        *s = a < 0 ? -1 : 1;
        *t = 0;
        return a < 0 ? -a : a;
    }
    int64_t s1, t1, g = egcd(b, a % b, &s1, &t1);
    *s = t1;
    *t = s1 - (a / b) * t1;
    return g;
}

static unsigned gen_tri(int32_t v[3][2])
{
    unsigned cls = rnd() % NCLS;
    int32_t s;
    switch (cls) {
    case 0:   /* small: up to 4 px */
    case 1:   /* medium: up to 200 px */
        near(v[0], 60);
        s = cls == 0 ? 64 : 3200;
        for (int i = 1; i < 3; i++) {
            v[i][0] = clampv((int64_t)v[0][0] + rr(-s, s));
            v[i][1] = clampv((int64_t)v[0][1] + rr(-s, s));
        }
        break;
    case 2:   /* large: around the screen */
        for (int i = 0; i < 3; i++) {
            v[i][0] = rr(-8 * (int64_t)W, 24 * (int64_t)W);
            v[i][1] = rr(-8 * (int64_t)H, 24 * (int64_t)H);
        }
        break;
    case 3:   /* full vertex range, also the limits */
        for (int i = 0; i < 3; i++)
            for (int c = 0; c < 2; c++)
                v[i][c] = chance(100) ? (chance(500) ? VMIN : VMAX) : rr(VMIN, VMAX);
        break;
    case 4:   /* one or more coordinates outside the range */
        for (int i = 0; i < 3; i++)
            near(v[i], 200);
        v[rnd() % 3u][rnd() % 2u] = bad_value();
        if (chance(300))
            v[rnd() % 3u][rnd() % 2u] = bad_value();
        break;
    case 5:   /* degenerate: collinear or equal vertices */
        near(v[0], 100);
        {
            int32_t dx = rr(-2000, 2000), dy = rr(-2000, 2000);
            int32_t t1 = rr(-3, 3), t2 = rr(-3, 3);
            switch (rnd() % 4u) {
            case 0: t1 = 0; break;              /* v1 = v0 */
            case 1: t1 = t2; break;             /* v1 = v2 */
            case 2: dx = dy = 0; break;         /* all equal */
            default: break;
            }
            v[1][0] = clampv((int64_t)v[0][0] + (int64_t)t1 * dx);
            v[1][1] = clampv((int64_t)v[0][1] + (int64_t)t1 * dy);
            v[2][0] = clampv((int64_t)v[0][0] + (int64_t)t2 * dx);
            v[2][1] = clampv((int64_t)v[0][1] + (int64_t)t2 * dy);
        }
        break;
    case 6:   /* flat top or flat bottom, also on a line center */
        for (int i = 0; i < 3; i++)
            near(v[i], 100);
        if (chance(300))
            v[0][1] = (v[0][1] & ~15) + 8;
        v[1][1] = v[0][1];
        if (chance(100))
            v[1][0] = v[0][0] + rr(-1, 1);
        break;
    case 7:   /* dy of 1/16 px up to 2 px with a large dx (saturation of dx) */
        near(v[0], 100);
        v[1][1] = clampv((int64_t)v[0][1] + rr(0, 32));
        v[1][0] = chance(500) ? rr(VMIN, VMAX) : clampv((int64_t)v[0][0] + rr(-200000, 200000));
        v[2][1] = clampv((int64_t)v[0][1] + rr(-32, 48));
        v[2][0] = chance(300) ? rr(VMIN, VMAX) : clampv((int64_t)v[0][0] + rr(-3000, 3000));
        break;
    case 8:   /* at the border of the screen: x near -8 and 16 W + 8, y near 0 and 16 H */
        for (int i = 0; i < 3; i++)
            near(v[i], 30);
        switch (rnd() % 4u) {
        case 0:
            for (int i = 0; i < 3; i++)
                v[i][0] = rr(-40, -6);
            break;
        case 1:
            for (int i = 0; i < 3; i++)
                v[i][0] = rr(16 * (int64_t)W + 6, 16 * (int64_t)W + 40);
            break;
        case 2:
            for (int i = 0; i < 3; i++)
                v[i][1] = rr(-40, 24);
            break;
        default:
            for (int i = 0; i < 3; i++)
                v[i][1] = rr(16 * (int64_t)H - 24, 16 * (int64_t)H + 40);
            break;
        }
        break;
    case 9:   /* y at all phases near a line center (y = 16 n + 8 +- 1) */
        for (int i = 0; i < 3; i++) {
            near(v[i], 100);
            v[i][1] = (v[i][1] & ~15) + rr(7, 9);
        }
        break;
    case 10:  /* random 32-bit words */
        for (int i = 0; i < 3; i++)
            for (int c = 0; c < 2; c++)
                v[i][c] = chance(500) ? (int32_t)rnd() : rr(-300000, 300000);
        break;
    case 11:  /* thin: two long edges, almost parallel */
        near(v[0], 2000);
        near(v[1], 2000);
        v[2][0] = clampv((int64_t)v[1][0] + rr(-24, 24));
        v[2][1] = clampv((int64_t)v[1][1] + rr(-24, 24));
        break;
    default:  /* determinant +-1 with long edges: the largest plane slopes and quotients */
    {
        int64_t p, q, a, b, g;
        int32_t lim = chance(300) ? 196607 : chance(500) ? 60000 : 3000;
        do {
            p = rr(-lim, lim);
            q = rr(-lim, lim);
            g = egcd(p, q, &a, &b);
        } while (g != 1);
        /* p b' - q a' = 1 with (a', b') = (-b, a): det of (p, q), (a', b') */
        int64_t r = -b, t = a, k = rr(-3, 3);
        r += k * p;
        t += k * q;
        near(v[0], 100);
        if (chance(300))
            v[0][0] = rr(VMIN, VMAX), v[0][1] = rr(VMIN, VMAX);
        int sw = (int)(rnd() & 1u);
        v[1 + sw][0] = clampv((int64_t)v[0][0] + p);
        v[1 + sw][1] = clampv((int64_t)v[0][1] + q);
        v[2 - sw][0] = clampv((int64_t)v[0][0] + r);
        v[2 - sw][1] = clampv((int64_t)v[0][1] + t);
        break;
    }
    }
    return cls;
}

/* Z values of the 3 vertices (16.16 depth, uint32) */
static void gen_z(uint32_t z[3])
{
    uint32_t base = rnd();
    switch (rnd() % 7u) {
    case 0:   /* random */
        for (int i = 0; i < 3; i++)
            z[i] = rnd();
        break;
    case 1:   /* the limits 0 and 0xFFFFFFFF */
        for (int i = 0; i < 3; i++)
            z[i] = chance(500) ? 0u : 0xFFFFFFFFu;
        break;
    case 2:   /* the same value (px = py = 0) */
        z[0] = z[1] = z[2] = chance(200) ? (chance(500) ? 0u : 0xFFFFFFFFu) : base;
        break;
    case 3:   /* small differences */
        for (int i = 0; i < 3; i++)
            z[i] = base + (uint32_t)rr(-4096, 4096);
        break;
    case 4:   /* a depth of 256 .. 65256 (as sgpu_3d_demo -z) */
        for (int i = 0; i < 3; i++)
            z[i] = (uint32_t)rr(256 * 65536ll, 65256 * 65536ll);
        break;
    case 5:   /* near each other in the depth range */
        for (int i = 0; i < 3; i++)
            z[i] = base + (uint32_t)rr(-(1 << 26), 1 << 26);
        break;
    default:  /* one vertex at a limit */
        for (int i = 0; i < 3; i++)
            z[i] = rnd();
        z[rnd() % 3u] = chance(500) ? 0u : 0xFFFFFFFFu;
        break;
    }
}

/* colors of the 3 vertices (R, G, B in bits 23:0) */
static void gen_rgb(uint32_t c[3])
{
    switch (rnd() % 5u) {
    case 0:
    case 1:   /* random */
        for (int i = 0; i < 3; i++)
            c[i] = rnd() & 0xFFFFFFu;
        break;
    case 2:   /* the same color */
        c[0] = c[1] = c[2] = rnd() & 0xFFFFFFu;
        break;
    case 3:   /* 0 and 255 for each channel */
        for (int i = 0; i < 3; i++) {
            c[i] = 0;
            for (int k = 0; k < 3; k++)
                c[i] |= (chance(500) ? 0xFFu : 0u) << (8 * k);
        }
        break;
    default:  /* small differences */
    {
        uint32_t b = rnd();
        for (int i = 0; i < 3; i++) {
            c[i] = 0;
            for (int k = 0; k < 3; k++) {
                int v = (int)((b >> (8 * k)) & 0xFFu) + rr(-3, 3);
                c[i] |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << (8 * k);
            }
        }
        break;
    }
    }
}

/* a TRI entry of a random triangle with random Z and G units (flags zg: SGPU_F_Z, SGPU_F_G or both;
 * 0: no Z or G); returns the units */
static unsigned gen_tri_entry(struct sgpu_entry *e, const int32_t v[3][2], uint32_t zg)
{
    uint32_t z[3], c[3];
    uint32_t fl = (chance(300) ? SGPU_F_CULL : 0) | zg;
    if (zg & SGPU_F_Z) {
        gen_z(z);
        if (chance(500))
            fl |= SGPU_F_ZW;
    }
    if (zg & SGPU_F_G)
        gen_rgb(c);
    unsigned n = sgpu_tri_entry_zg(e, v, rnd(), rnd(), fl, z, c);
    if ((zg & SGPU_F_G) && chance(100))
        for (unsigned k = 0; k < 3; k++)
            for (unsigned i = 0; i < 3; i++)
                e[sgpu_tri_g_unit(e) + k].w[1 + i] |= rnd() & 0xFFFFFF00u;   /* bits that the setup ignores */
    if (ZFUNC && chance(800))
        e[0].w[0] |= rnd() & SGPU_F_ZFUNC;   /* -z: a depth function (TRI without Z: no function, 0 in the TRAP) */
    if ((zg & SGPU_F_Z) && (POFS ? chance(600) : chance(100))) {
        /* the polygon offset field: small units and factors (decals), else any value (clamps); without -p the
         * setup ignores it */
        uint32_t f = chance(500) ? sgpu_pofs_field((int32_t)(rnd() % 65u) - 32, (int32_t)(rnd() % 33u) - 16)
                                 : rnd() & 0xFFFFFFu;
        e[sgpu_tri_z_unit(e)].w[0] |= f;
    }
    return n;
}

/* ---------------------------------------------------------------------------
 * Stream
 * ------------------------------------------------------------------------- */

static FILE *fin, *fexp;
static unsigned long n_in_units, n_exp_units;

static void put(FILE *f, const struct sgpu_entry *e, unsigned n, unsigned long *cnt)
{
    for (unsigned u = 0; u < n; u++)
        for (unsigned k = 0; k < SGPU_ENTRY_WORDS; k++)
            fprintf(f, "%08" PRIX32 "\n", e[u].w[k]);
    *cnt += n;
}

static struct sgpu_entry cont_rnd(void)
{
    return sgpu_cont(rnd(), rnd(), rnd(), rnd());
}

/* an entry that the setup passes through: units in e, returns the number of units */
static unsigned gen_pass(struct sgpu_entry *e)
{
    unsigned n;
    switch (rnd() % 4u) {
    case 0:   /* RECT */
        e[0] = sgpu_rect(rnd(), rnd(), rnd(), rnd(), rnd(), rnd());
        if (chance(300))
            e[0].w[0] |= rnd() & 0x00FFE000u;   /* bits that the setup does not use */
        return 1;
    case 1:   /* unknown op, 1 unit */
    {
        uint32_t op;
        do
            op = rnd() & 0xFFu;
        while (op == SGPU_OP_END || op == SGPU_OP_RECT || op == SGPU_OP_TRAP || op == SGPU_OP_TRI
                 || op == SGPU_OP_POLY || op == SGPU_OP_PTRI);   /* POLY: a defined op with G_HW_POLY; PTRI: the list
                                                                  * fetcher unpacks it */
        e[0].w[0] = op << 24 | (rnd() & 0x00FFFFFFu);
        if (op != SGPU_OP_CONT)
            e[0].w[0] &= 0xFF00FFFFu;   /* flags only for TRAP and TRI */
        e[0].w[1] = rnd();
        e[0].w[2] = rnd();
        e[0].w[3] = rnd();
        return 1;
    }
    default:  /* TRAP with random flags (S, Z, G, ZW, other bits), at most UNITS units (list form: 7) */
        do {
            uint32_t fl = rnd() & 0x00FF0000u;
            if (chance(400))
                fl &= SGPU_F_S;
            e[0].w[0] = SGPU_OP_TRAP << 24 | fl | (rnd() & 0x1FFFu);
            n = sgpu_units(&e[0]);
        } while (n > (SLOTS ? 7u : UNITS));
        e[0].w[1] = rnd();
        e[0].w[2] = rnd();
        e[0].w[3] = rnd();
        for (unsigned u = 1; u < n; u++)
            e[u] = cont_rnd();
        return n;
    }
}

/* Z and G flags of a TRI in the stream */
static uint32_t gen_zg(void)
{
    if (!SLOTS) {
        /* configuration without the plane options: the setup drops a TRI with Z or G */
        return chance(30) ? (chance(500) ? SGPU_F_Z : SGPU_F_G) : 0;
    }
    if (chance(250))
        return 0;
    uint32_t zg = 0;
    /* mostly the flags of the options, sometimes a flag without its option (dropped) */
    if ((CAPS & SGPU_CAPS_ZBUFFER) ? chance(700) : chance(20))
        zg |= SGPU_F_Z;
    if ((CAPS & SGPU_CAPS_GOURAUD) ? chance(700) : chance(20))
        zg |= SGPU_F_G;
    return zg;
}

static void print_rate(void)
{
    if (!n_zg_vis)
        return;
    unsigned long sum = 0, acc = 0;
    unsigned mx = 0, p50 = 0, p99 = 0;
    for (unsigned d = 0; d < 64; d++) {
        sum += hist_d[d] * d;
        if (hist_d[d])
            mx = d;
    }
    for (unsigned d = 0; d < 64; d++) {
        acc += hist_d[d];
        if (!p50 && 2 * acc >= n_zg_vis)
            p50 = d;
        if (!p99 && 100 * acc >= 99 * n_zg_vis)
            p99 = d;
    }
    printf("  D stage of %lu visible TRI with Z or G: mean %.2f clocks, median %u, 99 %% %u, max %u "
           "(18 = the rate of a TRI without Z and G)\n",
           n_zg_vis, (double)sum / (double)n_zg_vis, p50, p99, mx);
}

int main(int argc, char **argv)
{
    unsigned long ntri = 20000, mcheck = 0, len = 200;
    uint64_t seed = 1;
    int opt;
    while ((opt = getopt(argc, argv, "s:n:w:h:u:c:l:m:zp")) != -1) {
        switch (opt) {
        case 's': seed = strtoull(optarg, NULL, 0); break;
        case 'n': ntri = strtoul(optarg, NULL, 0); break;
        case 'w': W = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'h': H = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'u': UNITS = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'c':
            CAPS = SGPU_CAPS_HW_SETUP | ((unsigned)strtoul(optarg, NULL, 0) & (SGPU_CAPS_ZBUFFER | SGPU_CAPS_GOURAUD));
            SLOTS = 1;
            break;
        case 'l': len = strtoul(optarg, NULL, 0); break;
        case 'm': mcheck = strtoul(optarg, NULL, 0); break;
        case 'z': ZFUNC = 1; break;
        case 'p': POFS = 1; break;
        default:
            fprintf(stderr,
                    "usage: %s [-s SEED] [-n NTRI] [-w W] [-h H] [-u UNITS] [-c CAPS] [-z] [-p] [-l LEN] [-m N] [OUT_BASE]\n",
                    argv[0]);
            return 2;
        }
    }
    if (UNITS < 3 || UNITS > 7 || W < 1 || W > 8191 || H < 1 || H > 8191 || len < 1) {
        fprintf(stderr, "bad option: UNITS 3..7, W and H 1..8191, LEN >= 1\n");
        return 2;
    }
    if (ZFUNC && !SLOTS && !mcheck) {
        fprintf(stderr, "bad option: -z needs -c (list form) or -m\n");
        return 2;
    }
    rs = seed * 0xD1B54A32D192ED03ull + 1;
    if (mcheck) {
        /* model check only: all options, random Z and G units */
        unsigned long vis = 0, vzg = 0, vzf = 0;
        CAPS = SGPU_CAPS_ALL;
        SLOTS = 1;
        for (unsigned long i = 0; i < mcheck; i++) {
            int32_t v[3][2];
            struct sgpu_entry e[SGPU_TRI_MAX_UNITS], a[SGPU_TRI_ZG_MAX_UNITS], b[SGPU_TRI_ZG_MAX_UNITS];
            gen_tri(v);
            gen_tri_entry(e, (const int32_t(*)[2])v, gen_zg());
            memset(a, 0, sizeof a);
            memset(b, 0, sizeof b);
            int y0e, na = ref_tri(a, e), nb = hw_tri(b, e, &y0e);
            if (na != nb || memcmp(a, b, sizeof a) || y0e) {
                fprintf(stderr, "model differs at triangle %lu: (%d,%d) (%d,%d) (%d,%d) flags %06x units %d/%d "
                        "y0err %d\n", i, v[0][0], v[0][1], v[1][0], v[1][1], v[2][0], v[2][1],
                        (unsigned)sgpu_flags(e), na, nb, y0e);
                return 1;
            }
            vis += na != 0;
            vzg += na && (sgpu_flags(a) & (SGPU_F_Z | SGPU_F_G));
            vzf += na && (sgpu_flags(a) & SGPU_F_ZFUNC);
        }
        printf("model check: %lu triangles, %lu visible (%lu with Z or G units), 0 differences\n", mcheck, vis, vzg);
        if (ZFUNC)
            printf("  -z: %lu visible with a depth function other than LESS\n", vzf);
        if (POFS)
            printf("  -p: %lu visible with an offset field, %lu with a clamped bias\n", n_pofs, n_pofs_clamp);
        print_rate();
        return 0;
    }
    if (optind != argc - 1) {
        fprintf(stderr, "missing OUT_BASE\n");
        return 2;
    }
    const char *base = argv[optind];
    char path[1024];
    snprintf(path, sizeof path, "%s_in.hex", base);
    fin = fopen(path, "w");
    snprintf(path, sizeof path, "%s_exp.hex", base);
    fexp = fopen(path, "w");
    snprintf(path, sizeof path, "%s_cnt.txt", base);
    FILE *fcnt = fopen(path, "w");
    if (!fin || !fexp || !fcnt) {
        perror(base);
        return 1;
    }
    unsigned long done = 0, lists = 0, npass = 0, ndrop = 0, ny0 = 0, nmerge = 0, nzg = 0, nzf[8] = { 0 };
    while (done < ntri) {
        /* list length: mostly around len, some empty and some with a single entry */
        unsigned long n = chance(30) ? 0 : chance(30) ? 1 : 1 + rnd() % (2 * len);
        unsigned long l_tri = 0, l_drop = 0, l_y0 = 0;
        for (unsigned long i = 0; i < n && done < ntri; i++) {
            struct sgpu_entry e[7], o[SGPU_TRI_ZG_MAX_UNITS];
            memset(e, 0, sizeof e);
            if (chance(200)) {
                unsigned u = gen_pass(e);
                put(fin, e, u, &n_in_units);
                put(fexp, e, u, &n_exp_units);
                npass++;
                continue;
            }
            int32_t v[3][2];
            unsigned cls = gen_tri(v);
            uint32_t zg = gen_zg();
            unsigned nu;
            if (SLOTS) {
                nu = gen_tri_entry(e, (const int32_t(*)[2])v, zg);
            } else {
                sgpu_tri_entry(e, (const int32_t(*)[2])v, rnd(), rnd(), chance(300) ? SGPU_F_CULL : 0);
                nu = 3;
                if (zg) {
                    /* Z or G without the option: the hardware drops the TRI (units cut to UNITS) */
                    e[0].w[0] |= zg;
                    nu = sgpu_units(e) <= UNITS ? sgpu_units(e) : UNITS;
                    for (unsigned u = 3; u < nu; u++)
                        e[u] = cont_rnd();
                }
            }
            if (chance(100))
                e[0].w[0] |= rnd() & (SGPU_F_S | SGPU_F_ZW | 0x00E00000u);   /* flags without a function (23:21: without -z) */
            if (chance(100)) {
                /* fields that the setup does not use */
                e[0].w[1] |= rnd() & 0xFFFFu;
                e[0].w[3] = rnd();
                e[1].w[0] |= rnd() & 0x00FFFFFFu;
                e[2].w[0] |= rnd() & 0x00FFFFFFu;
            }
            if (chance(100)) {
                /* raster fields (SGPU_CAPS3_RASTER): scissor with and without enable */
                struct sgpu_raster ra = { rnd(), rnd() | (chance(500) ? SGPU_RASTER_SC_EN : 0u), rnd() & 15u };
                sgpu_tri_set_raster(e, &ra);
            }
            if (chance(10))
                e[0].w[0] = (e[0].w[0] & ~SGPU_COORD_MASK) | (rnd() & SGPU_COORD_MASK);   /* wrong y0 */
            memset(o, 0, sizeof o);
            int y0e, nr = ref_tri(o, e);
            struct sgpu_entry m[SGPU_TRI_ZG_MAX_UNITS];
            memset(m, 0, sizeof m);
            int nm = hw_tri(m, e, &y0e);
            if (nr != nm || memcmp(o, m, sizeof o)) {
                fprintf(stderr, "model differs at TRI %lu (class %s)\n", done, cls_name[cls]);
                return 1;
            }
            put(fin, e, nu, &n_in_units);
            cls_cnt[cls]++;
            l_tri++;
            done++;
            if (nr) {
                put(fexp, o, (unsigned)nr, &n_exp_units);
                cls_vis[cls]++;
                l_y0 += (unsigned)y0e;
                nmerge += (sgpu_flags(o) & SGPU_F_S) != 0;
                nzg += (sgpu_flags(o) & (SGPU_F_Z | SGPU_F_G)) != 0;
                if (sgpu_flags(o) & SGPU_F_Z)
                    nzf[(sgpu_flags(o) & SGPU_F_ZFUNC) >> SGPU_F_ZFUNC_SH]++;
            } else {
                l_drop++;
            }
        }
        struct sgpu_entry end = sgpu_end();
        if (chance(200))
            end.w[0] |= rnd() & 0x00FFFFFFu, end.w[1] = rnd(), end.w[3] = rnd();   /* END with other bits */
        put(fin, &end, 1, &n_in_units);
        put(fexp, &end, 1, &n_exp_units);
        fprintf(fcnt, "%lu %lu %lu\n", l_tri, l_drop, l_y0);
        lists++;
        ndrop += l_drop;
        ny0 += l_y0;
    }
    fclose(fin);
    fclose(fexp);
    fclose(fcnt);
    printf("%s: %lu lists, %lu TRI (%lu dropped, %lu with switch unit, %lu with Z or G, %lu y0 mismatches), "
           "%lu pass entries, %lu input units, %lu output units\n",
           base, lists, done, ndrop, nmerge, nzg, ny0, npass, n_in_units, n_exp_units);
    if (POFS)
        printf("  -p: %lu visible with an offset field, %lu with a clamped bias\n", n_pofs, n_pofs_clamp);
    if (ZFUNC)
        printf("  -z: TRAP of TRI with Z by depth function 0..7: %lu %lu %lu %lu %lu %lu %lu %lu\n", nzf[0], nzf[1],
               nzf[2], nzf[3], nzf[4], nzf[5], nzf[6], nzf[7]);
    for (unsigned c = 0; c < NCLS; c++)
        printf("  class %-14s %8lu TRI, %8lu visible\n", cls_name[c], cls_cnt[c], cls_vis[c]);
    print_rate();
    return 0;
}
