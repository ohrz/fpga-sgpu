/* -----------------------------------------------------------------------------
 * File       : sgpu_tri.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: Triangle setup (top-left rule, 28.4 vertices, TRAP entries of
 *              the list format v2) and the list builder of libsgpu. The rules
 *              and the formulas are in sgpu_tri.h.
 *
 *              Speed: the Cortex-A9 has no integer divide
 *              instruction, an int64 division is a libgcc call
 *              (__aeabi_ldivmod, some hundred cycles). sgpu_edge_setup uses
 *              one double division in the FPU as an estimate of dx and makes
 *              it exact with a 64-bit multiply and a correction loop. X(n0)
 *              comes from dx and the remainder with integer operations only.
 *              Only a dy of less than 0.5 pixel with a large dx uses the
 *              int64 division (saturation of dx). The result is
 *              bit-identical to the int64 formulas: sgpu_tri_check part d
 *              compares it with the first implementation.
 *              List builder (C2): counting sort by y0, software
 *              prefetch in each loop (see the comment of sgpu_list_build).
 *              Screen test sgpu_tri_visible (C5).
 *              Polygon setup: sgpu_poly_setup (CPU, one TRAP
 *              for each band), the POLY entry and sgpu_poly_hw (the result of
 *              the hardware polygon setup: retired RTL,
 *              doc/ARCHITECTURE.md section 7.8).
 *              Edge setup: for dy < SGPU_RECIP_N the estimate
 *              of dx is a multiplication with 1 / dy from a table (VDIV.F64
 *              has a latency of about 30 cycles on the Cortex-A9, VMUL.F64
 *              about 6). The correction makes the result exact, thus it is
 *              the same as before (sgpu_tri_check part d, random test).
 * -------------------------------------------------------------------------- */
#include <stdlib.h>
#include <string.h>

#include "sgpu_tri.h"

/* 1 / d for 0 < d < SGPU_RECIP_N (double), set before main: an estimate of a quotient for
 * sgpu_edge_setup. The estimate has a relative error of less than 2^-51, the correction in
 * fix_floor makes the result exact. 8 KiB: the edges of most polygons have a small dy. */
#define SGPU_RECIP_N 1024
static double recip_tab[SGPU_RECIP_N];

__attribute__((constructor)) static void recip_init(void)
{
    for (int d = 1; d < SGPU_RECIP_N; d++)
        recip_tab[d] = 1.0 / d;
}

/* floor(a / b) for b > 0, also for a < 0 (slow path only: libgcc 64-bit division on ARMv7-A) */
static int64_t floor_div(int64_t a, int64_t b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

/* ceil((y - 8) / 16): the first line whose center 16 n + 8 is at or below y (28.4).
 * Only shifts, also for y < 0 (y >= -0x100007). */
static int32_t line_of(int32_t y)
{
    return (int32_t)((uint32_t)(y + 7 + 0x100000) >> 4) - 0x10000;
}

/* floor(num / den) for den > 0, from an estimate q of the quotient. The 64-bit product
 * q * den and the loops make the result exact, also if q has an error of some units.
 * *rem = num - result * den (0 <= *rem < den). The caller makes sure that the result
 * and q +- the error are in the int32 range. */
static int32_t fix_floor(int64_t num, int32_t den, int32_t q, int64_t *rem)
{
    int64_t r = num - (int64_t)q * den;
    while (r < 0) {
        q--;
        r += den;
    }
    while (r >= den) {
        q++;
        r -= den;
    }
    *rem = r;
    return q;
}

void sgpu_edge_setup(struct sgpu_edge *e, const int32_t a[2], const int32_t b[2])
{
    if (b[1] < a[1] || (b[1] == a[1] && b[0] < a[0])) {
        const int32_t *t = a;
        a = b;
        b = t;
    }
    int32_t xa = a[0], ya = a[1], ddx = b[0] - a[0], dy = b[1] - a[1];
    int32_t n0 = line_of(ya), n1 = line_of(b[1]);
    e->n0 = n0;
    e->n1 = n1;
    if (n1 <= n0) {               /* no line center in [ya, yb): the edge is not used */
        e->x0 = 0;
        e->dx = 0;
        return;
    }
    /* Here 1 <= dy < 2^18 and |ddx| < 2^18. k = 16 * n0 + 8 - ya, 0 <= k < dy (line n0 is on
     * the edge). */
    int32_t k = 16 * n0 + 8 - ya, c;
    int64_t num = (int64_t)ddx * 65536;
    uint32_t adx = ddx < 0 ? -(uint32_t)ddx : (uint32_t)ddx;
    if (dy >= 8 || adx < (uint32_t)dy * 32767u) {
        /* |N / dy| < 32767 * 65536 (N = ddx * 65536): dx is in the int32 range.
         * Estimate in the FPU (N is exact in double; 1 / dy from recip_tab or a division), then the
         * exact integer correction. */
        int64_t rem;
        double est = dy < SGPU_RECIP_N ? (double)ddx * 65536.0 * recip_tab[dy] : (double)ddx * 65536.0 / (double)dy;
        int32_t dx = fix_floor(num, dy, (int32_t)est, &rem);
        e->dx = dx;
        /* ceil(k * ddx * 4096 / dy) from dx and the remainder R = N - dx * dy, no second division:
         * k * ddx * 4096 = (k * dx * dy + k * R) / 16. With k * dx = 16 * q + f (0 <= f < 16):
         * c = q + ceil(M / (16 * dy)), M = f * dy + k * R, 0 <= M < 32 * dy. */
        uint64_t kdx = (uint64_t)((int64_t)k * dx) + ((uint64_t)1 << 40);   /* kdx >= 0 */
        int32_t q = (int32_t)((int64_t)(kdx >> 4) - ((int64_t)1 << 36));
        int32_t m = (int32_t)(kdx & 15u) * dy + k * (int32_t)rem;
        c = q + (m > 0) + (m > 16 * dy);
    } else {
        /* |dx| near or above 2^31, only if dy < 8 (the edge covers one line, dx is not used):
         * int64 divisions as in the formulas, dx saturated to int32 */
        int64_t d = floor_div(num, dy);
        e->dx = d > INT32_MAX ? INT32_MAX : d < INT32_MIN ? INT32_MIN : (int32_t)d;
        c = (int32_t)-floor_div(-(int64_t)k * ddx * 4096, dy);
    }
    e->x0 = (int32_t)((uint32_t)xa * 4096u - 0x8000u + (uint32_t)c);
}

/* X(m) with the 32-bit wrap of the hardware DDA (m >= n0) */
static int32_t edge_at(const struct sgpu_edge *e, int32_t m)
{
    return (int32_t)((uint32_t)e->x0 + (uint32_t)(m - e->n0) * (uint32_t)e->dx);
}

static unsigned emit(struct sgpu_entry *out, int32_t ya, int32_t yb, const struct sgpu_edge *l,
                     const struct sgpu_edge *r, unsigned order, uint32_t argb, unsigned height)
{
    int32_t y0 = ya > 0 ? ya : 0, y1 = (int64_t)yb < (int64_t)height ? yb : (int32_t)height;
    if (y0 >= y1)
        return 0;
    sgpu_trap(out, (unsigned)y0, (unsigned)y1, order, argb, edge_at(l, y0), l->dx, edge_at(r, y0), r->dx);
    return 2;
}

static int vless(const int32_t *a, const int32_t *b)
{
    return a[1] < b[1] || (a[1] == b[1] && a[0] < b[0]);
}

/* Common part of sgpu_tri_setup, sgpu_tri_setup_edges and sgpu_tri_setup_s. e is NULL (the
 * function makes the edges) or the 3 edges, e[i] from v[i] to v[(i + 1) % 3]. merge = 1: if
 * both trapezoids are on the screen, one TRAP with a switch unit (3 units) replaces them. */
static int tri_setup(struct sgpu_entry *out, const int32_t v[3][2], const struct sgpu_edge *const *e,
                     unsigned order, uint32_t argb, unsigned width, unsigned height, int merge)
{
    int32_t xmin = INT32_MAX, xmax = INT32_MIN;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 2; j++)
            if (v[i][j] < SGPU_TRI_VMIN || v[i][j] > SGPU_TRI_VMAX)
                return 0;
        xmin = v[i][0] < xmin ? v[i][0] : xmin;
        xmax = v[i][0] > xmax ? v[i][0] : xmax;
    }
    /* Pixel x is in only if xl <= 16x + 8 < xr: none for xmax <= 8 or xmin > 16 * width - 8.
     * The DDA error is less than 0.2 pixel (at most 12289 lines * 1 / 65536), thus a margin of
     * 1 pixel keeps the result of the hardware (a mesh stays watertight at the screen edge). */
    if (xmax <= 8 - 16 || (int64_t)xmin > 16 * (int64_t)width + 8)
        return 0;
    /* sort by y, then x: it, im, ib are the indices of the top, middle and bottom vertex */
    int it = 0, im = 1, ib = 2, s;
    if (vless(v[im], v[it])) { s = it; it = im; im = s; }
    if (vless(v[ib], v[im])) { s = im; im = ib; ib = s; }
    if (vless(v[im], v[it])) { s = it; it = im; im = s; }
    const int32_t *t = v[it], *m = v[im], *b = v[ib];
    int64_t cross = ((int64_t)b[0] - t[0]) * ((int64_t)m[1] - t[1]) - ((int64_t)m[0] - t[0]) * ((int64_t)b[1] - t[1]);
    if (cross == 0)
        return 0;
    int m_left = cross > 0;
    int32_t nt = line_of(t[1]), nm = line_of(m[1]), nb = line_of(b[1]);
    if (nb <= nt || nb <= 0 || (int64_t)nt >= (int64_t)height)
        return 0;
    /* the edge opposite vertex p is e[(p + 1) % 3] */
    struct sgpu_edge le[3];
    const struct sgpu_edge *etb, *etm, *emb;
    if (e) {
        etb = e[(im + 1) % 3];
        etm = e[(ib + 1) % 3];
        emb = e[(it + 1) % 3];
    } else {
        sgpu_edge_setup(&le[0], t, b);
        etb = &le[0];
        etm = &le[1];
        emb = &le[2];
    }
    if (merge && nm > nt && nb > nm && nm > 0 && (int64_t)nm < (int64_t)height) {
        /* Upper part [max(nt, 0), nm) and lower part [nm, min(nb, height)) are both on the
         * screen. The long edge etb continues (the DDA gives the same X(m) as a new start),
         * the edge on the side of the middle vertex changes from etm to emb at line nm. */
        if (!e) {
            sgpu_edge_setup(&le[1], t, m);
            sgpu_edge_setup(&le[2], m, b);
        }
        const struct sgpu_edge *l = m_left ? etm : etb, *r = m_left ? etb : etm;
        int32_t y0 = nt > 0 ? nt : 0, y1 = (int64_t)nb < (int64_t)height ? nb : (int32_t)height;
        sgpu_trap(out, (unsigned)y0, (unsigned)y1, order, argb, edge_at(l, y0), l->dx, edge_at(r, y0), r->dx);
        out[0].w[0] |= SGPU_F_S;
        out[2] = sgpu_trap_switch((unsigned)nm, m_left ? 0u : 1u, edge_at(emb, nm), emb->dx);
        return 3;
    }
    unsigned n = 0;
    if (nm > nt) {
        if (!e)
            sgpu_edge_setup(&le[1], t, m);
        n += emit(out + n, nt, nm, m_left ? etm : etb, m_left ? etb : etm, order, argb, height);
    }
    if (nb > nm) {
        if (!e)
            sgpu_edge_setup(&le[2], m, b);
        n += emit(out + n, nm, nb, m_left ? emb : etb, m_left ? etb : emb, order, argb, height);
    }
    return (int)n;
}

int sgpu_tri_setup(struct sgpu_entry out[4], const int32_t v[3][2], unsigned order, uint32_t argb,
                   unsigned width, unsigned height)
{
    return tri_setup(out, v, NULL, order, argb, width, height, 0);
}

int sgpu_tri_setup_s(struct sgpu_entry out[3], const int32_t v[3][2], unsigned order, uint32_t argb,
                     unsigned width, unsigned height)
{
    return tri_setup(out, v, NULL, order, argb, width, height, 1);
}

int sgpu_tri_visible(const int32_t v[3][2], unsigned width, unsigned height)
{
    /* the same tests as the start of tri_setup, without the sort of the vertices */
    int32_t xmin = INT32_MAX, xmax = INT32_MIN, ymin = INT32_MAX, ymax = INT32_MIN;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 2; j++)
            if (v[i][j] < SGPU_TRI_VMIN || v[i][j] > SGPU_TRI_VMAX)
                return 0;
        xmin = v[i][0] < xmin ? v[i][0] : xmin;
        xmax = v[i][0] > xmax ? v[i][0] : xmax;
        ymin = v[i][1] < ymin ? v[i][1] : ymin;
        ymax = v[i][1] > ymax ? v[i][1] : ymax;
    }
    if (xmax <= 8 - 16 || (int64_t)xmin > 16 * (int64_t)width + 8)
        return 0;
    int32_t nt = line_of(ymin), nb = line_of(ymax);
    if (nb <= nt || nb <= 0 || (int64_t)nt >= (int64_t)height)
        return 0;
    int64_t cross = ((int64_t)v[1][0] - v[0][0]) * ((int64_t)v[2][1] - v[0][1])
                    - ((int64_t)v[2][0] - v[0][0]) * ((int64_t)v[1][1] - v[0][1]);
    return cross != 0;
}

int sgpu_tri_cull(const int32_t v[3][2])
{
    int64_t a = ((int64_t)v[1][0] - v[0][0]) * ((int64_t)v[2][1] - v[0][1])
                - ((int64_t)v[2][0] - v[0][0]) * ((int64_t)v[1][1] - v[0][1]);
    return a >= 0;
}

unsigned sgpu_tri_entry(struct sgpu_entry out[3], const int32_t v[3][2], unsigned order, uint32_t argb,
                        uint32_t flags)
{
    int32_t ymin = v[0][1];
    for (int i = 1; i < 3; i++)
        ymin = v[i][1] < ymin ? v[i][1] : ymin;
    int32_t y0 = ymin < SGPU_TRI_VMIN ? 0 : line_of(ymin);
    y0 = y0 < 0 ? 0 : y0 > (int32_t)SGPU_COORD_MASK ? (int32_t)SGPU_COORD_MASK : y0;
    sgpu_tri(out, (unsigned)y0, order, argb, flags & SGPU_F_CULL, v);
    return 3;
}

int sgpu_tri_setup_edges(struct sgpu_entry out[4], const int32_t v[3][2], const struct sgpu_edge *const e[3],
                         unsigned order, uint32_t argb, unsigned width, unsigned height)
{
    return tri_setup(out, v, e, order, argb, width, height, 0);
}

/* ------------------------------------------------------------ polygons -- */
/* the tests before the y-monotone test (range, x, area 0) of a polygon: returns 0 (no entry) or 1, and
 * the top and the bottom vertex and the sign of the area */
static int poly_pre(const int32_t (*v)[2], unsigned n, unsigned width, int *top, int *bot, int64_t *area)
{
    int32_t xmin = INT32_MAX, xmax = INT32_MIN;
    int it = 0, ib = 0;
    int64_t a = 0;
    for (unsigned i = 0; i < n; i++) {
        for (int j = 0; j < 2; j++)
            if (v[i][j] < SGPU_TRI_VMIN || v[i][j] > SGPU_TRI_VMAX)
                return 0;
        xmin = v[i][0] < xmin ? v[i][0] : xmin;
        xmax = v[i][0] > xmax ? v[i][0] : xmax;
        it = vless(v[i], v[it]) ? (int)i : it;
        ib = vless(v[ib], v[i]) ? (int)i : ib;
        unsigned k = i + 1 < n ? i + 1 : 0;
        a += (int64_t)v[i][0] * v[k][1] - (int64_t)v[k][0] * v[i][1];
    }
    if (xmax <= 8 - 16 || (int64_t)xmin > 16 * (int64_t)width + 8 || a == 0)
        return 0;
    *top = it;
    *bot = ib;
    *area = a;
    return 1;
}

int sgpu_poly_setup(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                    unsigned width, unsigned height)
{
    if (n < 3 || n > SGPU_POLY_SETUP_MAXV)
        return 0;
    int it, ib;
    int64_t area;
    if (!poly_pre(v, n, width, &it, &ib, &area))
        return 0;
    /* the chains from the top to the bottom vertex: forward (it, it + 1, ...) and backward */
    struct sgpu_edge ch[2][SGPU_POLY_SETUP_MAXV];
    int nc[2] = { 0, 0 };
    for (int d = 0; d < 2; d++) {
        int i = it;
        while (i != ib) {
            int k = d ? (i ? i - 1 : (int)n - 1) : (i + 1 < (int)n ? i + 1 : 0);
            if (v[k][1] < v[i][1])
                return -1;   /* not y-monotone */
            struct sgpu_edge *e = &ch[d][nc[d]];
            sgpu_edge_setup(e, v[i], v[k]);
            if (e->n1 > e->n0)
                nc[d]++;
            i = k;
        }
    }
    if (!nc[0] || !nc[1])
        return 0;
    /* y down: area > 0 means the forward chain is on the right */
    const struct sgpu_edge *L = ch[area > 0], *R = ch[area <= 0];
    int nl = nc[area > 0], nr = nc[area <= 0], i = 0, j = 0;
    if (L[0].n0 != R[0].n0 || L[nl - 1].n1 != R[nr - 1].n1)
        return -1;   /* not possible: both chains go from the top to the bottom vertex */
    int32_t y = L[0].n0;
    unsigned u = 0;
    while (i < nl && j < nr) {
        int32_t ye = L[i].n1 < R[j].n1 ? L[i].n1 : R[j].n1;
        u += emit(out + u, y, ye, &L[i], &R[j], order, argb, height);
        y = ye;
        if (L[i].n1 == ye)
            i++;
        if (R[j].n1 == ye)
            j++;
        if ((int64_t)y >= (int64_t)height)
            break;
    }
    return (int)u;
}

int sgpu_poly_check(const int32_t (*v)[2], unsigned n, unsigned width, unsigned height)
{
    if (n < 3 || n > SGPU_POLY_SETUP_MAXV)
        return 0;
    int it, ib;
    int64_t area;
    if (!poly_pre(v, n, width, &it, &ib, &area))
        return 0;
    /* forward chain it .. ib: no edge up; backward chain: no edge up */
    for (int i = it; i != ib; i = i + 1 < (int)n ? i + 1 : 0)
        if (v[i + 1 < (int)n ? i + 1 : 0][1] < v[i][1])
            return -1;
    for (int i = it; i != ib; i = i ? i - 1 : (int)n - 1)
        if (v[i ? i - 1 : (int)n - 1][1] < v[i][1])
            return -1;
    int32_t nt = line_of(v[it][1]), nb = line_of(v[ib][1]);
    return nb > nt && nb > 0 && (int64_t)nt < (int64_t)height;
}

unsigned sgpu_poly_entry(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb)
{
    int32_t ymin = v[0][1];
    for (unsigned i = 1; i < n; i++)
        ymin = v[i][1] < ymin ? v[i][1] : ymin;
    int32_t y0 = ymin < SGPU_TRI_VMIN ? 0 : line_of(ymin);
    y0 = y0 < 0 ? 0 : y0 > (int32_t)SGPU_COORD_MASK ? (int32_t)SGPU_COORD_MASK : y0;
    return sgpu_poly(out, (unsigned)y0, order, argb, v, n);
}

int sgpu_poly_entry_vis(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                        unsigned width, unsigned height)
{
    if (n < SGPU_POLY_MINV || n > SGPU_POLY_MAXV)
        return 0;
    int c = sgpu_poly_check(v, n, width, height);
    return c > 0 ? (int)sgpu_poly_entry(out, v, n, order, argb) : c;
}

int sgpu_poly_hw(struct sgpu_entry out[SGPU_POLY_HW_MAX_UNITS], const struct sgpu_entry *e, unsigned caps,
                 unsigned width, unsigned height)
{
    /* the steps of rtl/geometry/sgpu_poly_engine.vhd: all n edges of the polygon (edge i from vertex i to
     * vertex i + 1), the chains by the edge index, one band in each step */
    unsigned n = sgpu_poly_n(e);
    uint32_t f = sgpu_flags(e);
    if (!(caps & SGPU_CAPS_HW_POLY) || n < SGPU_POLY_MINV || n > SGPU_POLY_MAXV)
        return 0;
    if (f) {
        /* POLY with Z (G_POLY_Z): TRAP entries with the Z unit of the POLY; else dropped */
        if (!(caps & SGPU_CAPS_POLY_Z) || !(caps & SGPU_CAPS_ZBUFFER) || sgpu_poly_units_f(n, f) == 1u)
            return 0;
        struct sgpu_entry t[SGPU_POLY_HW_MAX_UNITS];
        struct sgpu_entry e0[SGPU_POLY_MAXV];
        unsigned nu = sgpu_poly_units(n);
        for (unsigned k = 0; k < nu; k++)
            e0[k] = e[k];
        e0[0].w[0] &= ~SGPU_F_MASK;
        int r = sgpu_poly_hw(t, e0, caps, width, height);
        if (r <= 0)
            return r;
        struct sgpu_plane pl[4] = { sgpu_trap_plane(e, nu) };
        return (int)sgpu_trap_add_zg(out, t, (size_t)r, f, pl);
    }
    int32_t v[SGPU_POLY_MAXV][2];
    for (unsigned i = 0; i < n; i++)
        for (unsigned c = 0; c < 2; c++)
            v[i][c] = sgpu_poly_v(e, i, c);
    int it, ib;
    int64_t area;
    if (!poly_pre((const int32_t(*)[2])v, n, width, &it, &ib, &area))
        return 0;
    struct sgpu_edge ed[SGPU_POLY_MAXV];
    for (unsigned i = 0; i < n; i++) {
        unsigned k = i + 1 < n ? i + 1 : 0;
        /* edge i is in the forward chain if it <= i < ib (cyclic), else in the backward chain */
        int fwd = it < ib ? ((int)i >= it && (int)i < ib) : ((int)i >= it || (int)i < ib);
        if (fwd ? v[k][1] < v[i][1] : v[k][1] > v[i][1])
            return -1;
        sgpu_edge_setup(&ed[i], v[i], v[k]);
    }
    int32_t nt = line_of(v[it][1]), nb = line_of(v[ib][1]);
    if (nb <= nt || nb <= 0 || (int64_t)nt >= (int64_t)height)
        return 0;
    /* the left chain goes backward if area > 0 (y down), the right chain forward */
    int dl = area > 0 ? -1 : 1, dr = -dl;
    int pl = dl < 0 ? (it ? it - 1 : (int)n - 1) : it, pr = dr < 0 ? (it ? it - 1 : (int)n - 1) : it;
    struct { int32_t s, e; int l, r; } b[SGPU_POLY_MAXV];
    unsigned nbd = 0;
    int32_t y = nt;
    while (y < nb && (int64_t)y < (int64_t)height) {
        if (ed[pl].n1 <= ed[pl].n0) {
            pl = (pl + dl + (int)n) % (int)n;
            continue;
        }
        if (ed[pr].n1 <= ed[pr].n0) {
            pr = (pr + dr + (int)n) % (int)n;
            continue;
        }
        int32_t ye = ed[pl].n1 < ed[pr].n1 ? ed[pl].n1 : ed[pr].n1;
        int32_t s = y > 0 ? y : 0, t = (int64_t)ye < (int64_t)height ? ye : (int32_t)height;
        if (s < t) {
            b[nbd].s = s;
            b[nbd].e = t;
            b[nbd].l = pl;
            b[nbd].r = pr;
            nbd++;
        }
        if (ed[pl].n1 == ye)
            pl = (pl + dl + (int)n) % (int)n;
        if (ed[pr].n1 == ye)
            pr = (pr + dr + (int)n) % (int)n;
        y = ye;
    }
    if (!nbd)
        return 0;   /* not possible after the tests above */
    unsigned order = sgpu_order(e), u = 0, j = 1;
    uint32_t argb = e[0].w[2];
    int32_t y0 = b[0].s;
    sgpu_trap(out, (unsigned)y0, (unsigned)b[0].e, order, argb, edge_at(&ed[b[0].l], y0), ed[b[0].l].dx,
              edge_at(&ed[b[0].r], y0), ed[b[0].r].dx);
    u = 2;
    if (nbd >= 2 && ((b[1].l != b[0].l) != (b[1].r != b[0].r))) {
        /* one side changes: the first two bands in one TRAP with the switch unit */
        int side = b[1].r != b[0].r, ne = side ? b[1].r : b[1].l;
        out[0].w[0] |= SGPU_F_S;
        out[0].w[1] = (out[0].w[1] & 0xFFFF0000u) | ((unsigned)b[1].e & SGPU_COORD_MASK);
        out[2] = sgpu_trap_switch((unsigned)b[1].s, (unsigned)side, edge_at(&ed[ne], b[1].s), ed[ne].dx);
        u = 3;
        j = 2;
    }
    for (; j < nbd; j++) {
        /* a later band: no pixel before its first line (xl right of each screen), then the left edge */
        sgpu_trap(out + u, (unsigned)y0, (unsigned)b[j].e, order, argb, 0x7FFF0000, 0, edge_at(&ed[b[j].r], y0),
                  ed[b[j].r].dx);
        out[u].w[0] |= SGPU_F_S;
        out[u + 2] = sgpu_trap_switch((unsigned)b[j].s, 0, edge_at(&ed[b[j].l], b[j].s), ed[b[j].l].dx);
        u += 3;
    }
    return (int)u;
}

/* a TRI entry of a visible triangle (sgpu_tri_entry_vis of the 1080p software) */
static unsigned tri_entry_vis(struct sgpu_entry *out, const int32_t (*v)[2], unsigned order, uint32_t argb,
                              unsigned width, unsigned height)
{
    return sgpu_tri_visible(v, width, height) ? sgpu_tri_entry(out, v, order, argb, 0) : 0;
}

int sgpu_poly_entries(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                      unsigned width, unsigned height)
{
    if (n < 3 || n > SGPU_POLY_SETUP_MAXV)
        return 0;
    if (n == 3)
        return (int)tri_entry_vis(out, v, order, argb, width, height);
    if (n <= SGPU_POLY_MAXV)
        return sgpu_poly_entry_vis(out, v, n, order, argb, width, height);
    int c = sgpu_poly_check(v, n, width, height);
    if (c <= 0)
        return c;
    /* convex: no turn against the others and no reversal (the vertices without repeated vertices; a
     * y-monotone polygon with this property is convex) */
    unsigned q[SGPU_POLY_SETUP_MAXV], m = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned k = i + 1 < n ? i + 1 : 0;
        if (v[i][0] != v[k][0] || v[i][1] != v[k][1])
            q[m++] = i;
    }
    int sg = 0;
    for (unsigned i = 0; i < m; i++) {
        const int32_t *a = v[q[i]], *b = v[q[(i + 1) % m]], *d = v[q[(i + 2) % m]];
        int64_t ex = (int64_t)b[0] - a[0], ey = (int64_t)b[1] - a[1], fx = (int64_t)d[0] - b[0], fy = (int64_t)d[1] - b[1];
        int64_t t = ex * fy - ey * fx;
        int s = (t > 0) - (t < 0);
        if ((s && sg && s != sg) || (!s && ex * fx + ey * fy < 0))
            return -1;
        sg = s ? s : sg;
    }
    int u = 0;
    for (unsigned a = 1; a + 1 < n; a += SGPU_POLY_MAXV - 2) {
        unsigned bl = a + SGPU_POLY_MAXV - 2 < n - 1 ? a + SGPU_POLY_MAXV - 2 : n - 1, m = bl - a + 2;
        int32_t p[SGPU_POLY_MAXV][2];
        p[0][0] = v[0][0];
        p[0][1] = v[0][1];
        for (unsigned k = 0; k + 1 < m; k++) {
            p[k + 1][0] = v[a + k][0];
            p[k + 1][1] = v[a + k][1];
        }
        int r;
        if (m == 3) {
            r = (int)tri_entry_vis(out + u, (const int32_t(*)[2])p, order, argb, width, height);
        } else {
            r = sgpu_poly_entry_vis(out + u, (const int32_t(*)[2])p, m, order, argb, width, height);
            if (r < 0) {   /* not possible for a convex polygon: the triangles of the part */
                r = 0;
                for (unsigned k = 1; k + 1 < m; k++) {
                    int32_t t[3][2] = { { p[0][0], p[0][1] }, { p[k][0], p[k][1] }, { p[k + 1][0], p[k + 1][1] } };
                    r += (int)tri_entry_vis(out + u + r, (const int32_t(*)[2])t, order, argb, width, height);
                }
            }
        }
        u += r;
    }
    return u;
}

/* floor(num / den) for den > 0, |num| < 2^61: an estimate in the FPU (one division), then an exact
 * integer correction (q * den is near num, thus no overflow). No libgcc 64-bit division. */
static int64_t floor_div64(int64_t num, int64_t den)
{
    int64_t q = (int64_t)((double)num / (double)den);
    int64_t r = num - q * den;
    while (r < 0) {
        q--;
        r += den;
    }
    while (r >= den) {
        q++;
        r -= den;
    }
    return q;
}

int sgpu_tri_plane(struct sgpu_plane *p, const int32_t v[3][2], const int64_t val[3])
{
    int64_t dx1 = (int64_t)v[1][0] - v[0][0], dy1 = (int64_t)v[1][1] - v[0][1];
    int64_t dx2 = (int64_t)v[2][0] - v[0][0], dy2 = (int64_t)v[2][1] - v[0][1];
    int64_t det = dx1 * dy2 - dx2 * dy1;
    int64_t dv1 = val[1] - val[0], dv2 = val[2] - val[0];
    p->p0 = (uint32_t)val[0];
    p->px = p->py = 0;
    if (det == 0)
        return 0;
    int64_t na = 16 * (dv1 * dy2 - dv2 * dy1), nb = 16 * (dv2 * dx1 - dv1 * dx2);
    if (det < 0) {
        det = -det;
        na = -na;
        nb = -nb;
    }
    /* round half up: floor((2 n + det) / (2 det)) */
    int64_t px = floor_div64(2 * na + det, 2 * det), py = floor_div64(2 * nb + det, 2 * det);
    /* p0 = v0 + floor((px (8 - x0) + py (8 - y0) + 8) / 16) modulo 2^32: uint64 wrap, then a
     * logical shift (2^64 is a multiple of 16, thus the low 32 bits are exact) */
    uint64_t t = (uint64_t)px * (uint64_t)(int64_t)(8 - (int64_t)v[0][0])
                 + (uint64_t)py * (uint64_t)(int64_t)(8 - (int64_t)v[0][1]) + 8u;
    p->p0 = (uint32_t)((uint64_t)val[0] + (t >> 4));
    p->px = (uint32_t)(uint64_t)px;
    p->py = (uint32_t)(uint64_t)py;
    return 1;
}

int sgpu_poly_plane(struct sgpu_plane *p, const int32_t (*v)[2], const uint32_t *z, unsigned n)
{
    /* Newell: N = sum over the edges (i, j = i + 1) of ((yi - yj)(zi + zj), (zi - zj)(xi + xj),
     * (xi - xj)(yi + yj)), z relative to z0; the plane z = zc - (Nx (x - xc) + Ny (y - yc)) / Nz */
    int64_t nx = 0, ny = 0, nz = 0, sx = 0, sy = 0, sz = 0;
    p->p0 = n ? z[0] : 0;
    p->px = p->py = 0;
    if (n < 3)
        return 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = i + 1 < n ? i + 1 : 0;
        int64_t zi = (int64_t)z[i] - z[0], zj = (int64_t)z[j] - z[0];
        nx += ((int64_t)v[i][1] - v[j][1]) * (zi + zj);
        ny += (zi - zj) * ((int64_t)v[i][0] + v[j][0]);
        nz += ((int64_t)v[i][0] - v[j][0]) * ((int64_t)v[i][1] + v[j][1]);
        sx += v[i][0];
        sy += v[i][1];
        sz += zi;
    }
    if (nz == 0)
        return 0;
    int64_t na = -16 * nx, nb = -16 * ny;
    if (nz < 0) {
        nz = -nz;
        na = -na;
        nb = -nb;
    }
    /* round half up: floor((2 n + d) / (2 d)) */
    int64_t px = floor_div64(2 * na + nz, 2 * nz), py = floor_div64(2 * nb + nz, 2 * nz);
    const int64_t lim = (int64_t)1 << 34;
    if (px > -lim && px < lim && py > -lim && py < lim) {
        /* through the centroid: p0 = z0 + floor((16 sz + px (8 n - sx) + py (8 n - sy) + 8 n) / (16 n)) */
        int64_t m = 8 * (int64_t)n;
        p->p0 = (uint32_t)((int64_t)z[0] + floor_div64(16 * sz + px * (m - sx) + py * (m - sy) + m, 16 * (int64_t)n));
    } else {
        /* a very large slope (a thin polygon): through vertex 0 (as sgpu_tri_plane, modulo 2^32) */
        uint64_t t = (uint64_t)px * (uint64_t)(int64_t)(8 - (int64_t)v[0][0])
                     + (uint64_t)py * (uint64_t)(int64_t)(8 - (int64_t)v[0][1]) + 8u;
        p->p0 = (uint32_t)((uint64_t)z[0] + (t >> 4));
    }
    p->px = (uint32_t)(uint64_t)px;
    p->py = (uint32_t)(uint64_t)py;
    return 1;
}

int sgpu_poly_entry_z_vis(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                          uint32_t flags, const struct sgpu_plane *pl, unsigned width, unsigned height)
{
    flags &= SGPU_F_Z | SGPU_F_ZW;
    if (!(flags & SGPU_F_Z))
        return sgpu_poly_entry_vis(out, v, n, order, argb, width, height);
    if (n < SGPU_POLY_MINV || n > SGPU_POLY_Z_MAXV)
        return 0;
    int c = sgpu_poly_check(v, n, width, height);
    if (c <= 0)
        return c;
    unsigned u = sgpu_poly_entry(out, v, n, order, argb);
    out[0].w[0] |= flags;
    out[u] = sgpu_plane(pl->p0, pl->px, pl->py);
    return (int)u + 1;
}

int sgpu_tri_planes(struct sgpu_plane pl[4], const int32_t v[3][2], const uint32_t z[3], const uint32_t rgb[3])
{
    int ok = 1;
    if (z) {
        int64_t val[3] = { z[0], z[1], z[2] };
        ok &= sgpu_tri_plane(&pl[0], v, val);
    }
    if (rgb)
        for (unsigned k = 0; k < 3; k++) {
            unsigned sh = 16 - 8 * k;
            int64_t val[3];
            for (unsigned i = 0; i < 3; i++)
                val[i] = (int64_t)((rgb[i] >> sh) & 0xFFu) * 65536 + 32768;
            ok &= sgpu_tri_plane(&pl[1 + k], v, val);
        }
    return ok;
}

int64_t sgpu_tri_pofs(struct sgpu_plane *pz, const uint32_t z[3], uint32_t field)
{
    int32_t f = (int8_t)(field & 0xFFu);
    int32_t u = (int16_t)((field >> 8) & 0xFFFFu);
    uint32_t ax = (int32_t)pz->px < 0 ? 0u - pz->px : pz->px;
    uint32_t ay = (int32_t)pz->py < 0 ? 0u - pz->py : pz->py;
    uint32_t m = ax > ay ? ax : ay;
    if (m > 0xFFFFFFu)
        m = 0xFFFFFFu;
    int64_t fm = (int64_t)f * m;
    int64_t b = (fm >= 0 ? fm >> 4 : -((-fm + 15) >> 4)) + (int64_t)u * 65536;   /* floor(F m / 16) */
    uint32_t zmin = z[0], zmax = z[0];
    for (unsigned i = 1; i < 3; i++) {
        zmin = z[i] < zmin ? z[i] : zmin;
        zmax = z[i] > zmax ? z[i] : zmax;
    }
    if (b < -(int64_t)zmin)
        b = -(int64_t)zmin;
    if (b > (int64_t)(0xFFFFFFFFu - zmax))
        b = (int64_t)(0xFFFFFFFFu - zmax);
    pz->p0 = (uint32_t)((int64_t)pz->p0 + b);
    return b;
}

size_t sgpu_trap_add_zg(struct sgpu_entry *out, const struct sgpu_entry *in, size_t in_units, uint32_t flags,
                        const struct sgpu_plane pl[4])
{
    uint32_t f = flags & (SGPU_F_S | SGPU_F_Z | SGPU_F_G | SGPU_F_ZW | SGPU_F_ZFUNC);
    int force_switch = (flags & SGPU_F_INTERNAL_SWITCH) != 0;
    if (!(f & SGPU_F_Z))
        f &= ~(SGPU_F_ZW | SGPU_F_ZFUNC);
    size_t n = 0;
    for (size_t i = 0; i < in_units;) {
        unsigned nu = sgpu_units(&in[i]);
        if (sgpu_op(&in[i]) != SGPU_OP_TRAP) {
            for (unsigned k = 0; k < nu && i + k < in_units; k++)
                out[n++] = in[i + k];
            i += nu;
            continue;
        }
        /* unit 0, unit 1 and the switch unit, then the new units (order of sgpu_list.h) */
        unsigned input_s = !!(sgpu_flags(&in[i]) & SGPU_F_S);
        unsigned keep = 2u + input_s;
        for (unsigned k = 0; k < keep; k++)
            out[n + k] = in[i + k];
        uint32_t trap_flags = f & (SGPU_F_Z | SGPU_F_G | SGPU_F_ZW | SGPU_F_ZFUNC);
        if (input_s || (force_switch && (f & SGPU_F_S)))
            trap_flags |= SGPU_F_S;
        out[n].w[0] = (out[n].w[0] & ~(SGPU_F_S | SGPU_F_Z | SGPU_F_G | SGPU_F_ZW | SGPU_F_ZFUNC))
                      | trap_flags;
        n += keep;
        if ((f & SGPU_F_S) && force_switch && !input_s) {
            out[n - keep].w[0] |= SGPU_F_S;
            out[n++] = sgpu_trap_switch(SGPU_COORD_MASK, 0, 0, 0);
        }
        if (f & SGPU_F_Z)
            out[n++] = sgpu_plane(pl[0].p0, pl[0].px, pl[0].py);
        if (f & SGPU_F_G)
            for (unsigned k = 1; k < 4; k++)
                out[n++] = sgpu_plane(pl[k].p0, pl[k].px, pl[k].py);
        i += nu;
    }
    return n;
}

int sgpu_tri_setup_zg(struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS], const int32_t v[3][2], unsigned order,
                      uint32_t argb, uint32_t flags, const struct sgpu_plane pl[4], unsigned width,
                      unsigned height)
{
    struct sgpu_entry t[4];
    int n = (flags & SGPU_F_S) ? sgpu_tri_setup_s(t, v, order, argb, width, height)
                               : sgpu_tri_setup(t, v, order, argb, width, height);
    return (int)sgpu_trap_add_zg(out, t, (size_t)n, flags, pl);
}

unsigned sgpu_tri_entry_zg(struct sgpu_entry out[SGPU_TRI_MAX_UNITS], const int32_t v[3][2], unsigned order,
                           uint32_t argb, uint32_t flags, const uint32_t z[3], const uint32_t rgb[3])
{
    uint32_t f = flags & (SGPU_F_CULL | SGPU_F_Z | SGPU_F_ZW | SGPU_F_G | SGPU_F_ZFUNC);
    if (!(f & SGPU_F_Z))
        f &= ~(SGPU_F_ZW | SGPU_F_ZFUNC);
    unsigned n = sgpu_tri_entry(out, v, order, argb, 0);
    out[0].w[0] |= f;
    if (f & SGPU_F_Z)
        out[n++] = sgpu_cont(0, z[0], z[1], z[2]);
    if (f & SGPU_F_G)
        for (unsigned k = 0; k < 3; k++) {
            unsigned sh = 16 - 8 * k;
            out[n++] = sgpu_cont(0, (rgb[0] >> sh) & 0xFFu, (rgb[1] >> sh) & 0xFFu, (rgb[2] >> sh) & 0xFFu);
        }
    return n;
}

int sgpu_tri_hw(struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS], const struct sgpu_entry *e, unsigned caps,
                unsigned width, unsigned height)
{
    uint32_t f = sgpu_flags(e);
    if (!(caps & SGPU_CAPS_HW_SETUP) || ((f & SGPU_F_Z) && !(caps & SGPU_CAPS_ZBUFFER))
        || ((f & SGPU_F_G) && !(caps & SGPU_CAPS_GOURAUD)))
        return 0;
    int32_t v[3][2];
    for (unsigned i = 0; i < 3; i++)
        for (unsigned c = 0; c < 2; c++)
            v[i][c] = sgpu_tri_v(e, i, c);
    if ((f & SGPU_F_CULL) && sgpu_tri_cull(v))
        return 0;
    struct sgpu_plane pl[4] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
    uint32_t z[3], rgb[3] = { 0, 0, 0 };
    if (f & SGPU_F_Z)
        for (unsigned i = 0; i < 3; i++)
            z[i] = e[sgpu_tri_z_unit(e)].w[1 + i];
    if (f & SGPU_F_G)
        for (unsigned k = 0; k < 3; k++)
            for (unsigned i = 0; i < 3; i++)
                rgb[i] |= (e[sgpu_tri_g_unit(e) + k].w[1 + i] & 0xFFu) << (16 - 8 * k);
    sgpu_tri_planes(pl, v, (f & SGPU_F_Z) ? z : NULL, (f & SGPU_F_G) ? rgb : NULL);
    /* polygon offset (SGPU_CAPS3_POFS): the field of the Z unit, 0 without the option */
    if ((f & SGPU_F_Z) && (e[sgpu_tri_z_unit(e)].w[0] & 0xFFFFFFu))
        sgpu_tri_pofs(&pl[0], z, e[sgpu_tri_z_unit(e)].w[0] & 0xFFFFFFu);
    /* raster fields (SGPU_CAPS3_RASTER): into the TRAP; a scissor field needs the switch unit */
    struct sgpu_raster r = sgpu_tri_raster(e);
    uint32_t sf = SGPU_F_S | (r.scissor ? SGPU_F_INTERNAL_SWITCH : 0u);
    int n = sgpu_tri_setup_zg(out, v, sgpu_order(e), e[0].w[2], sf | (f & (SGPU_F_Z | SGPU_F_ZW | SGPU_F_G | SGPU_F_ZFUNC)),
                              pl, width, height);
    if (sgpu_raster_any(&r))
        for (int i = 0; i < n; i += (int)sgpu_units(&out[i]))
            if (sgpu_op(&out[i]) == SGPU_OP_TRAP)
                sgpu_trap_set_raster(&out[i], &r);
    return n;
}

/* ------------------------------------------------------------------ list builder --
 * Cortex-A9 (C2): the hardware does not prefetch for these loops, thus each cache
 * miss costs the full DRAM latency. Each loop that reads a large array in sequence prefetches
 * about 200 bytes ahead. The first implementation (a radix sort of the key y0 << 16 | order with
 * 3 passes of 2048 buckets and 2 arrays) had a cache miss for almost each write of a pass. */
#define LB_PF_UNITS   12u   /* prefetch distance in src (units) */
#define LB_PF_ENTRIES 6u    /* prefetch distance of the gather copy (entries) */

static inline void copy_units(struct sgpu_entry *d, const struct sgpu_entry *s, unsigned u)
{
    do
        *d++ = *s++;
    while (--u);
}

/* Record of an entry: bits 63:61 units, 60:48 y0, 47:32 order, 31:0 unit position in src */
static inline uint64_t lb_record(const struct sgpu_entry *e, unsigned u, size_t pos)
{
    uint32_t h = (uint32_t)u << 29 | (e->w[0] & SGPU_COORD_MASK) << 16 | e->w[1] >> 16;
    return (uint64_t)h << 32 | (uint32_t)pos;
}

size_t sgpu_list_build(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src,
                       size_t src_units)
{
    /* Pass 1: the entries, the units of each y0 and a check of the orders. If the orders do not
     * decrease in src (the usual case: the scene gives the entries in the draw order), the
     * entries of each y0 are in the order of the key. */
    uint32_t cnt[SGPU_COORD_MASK + 2];
    memset(cnt, 0, sizeof cnt);
    size_t n = 0, i = 0;
    unsigned ymax = 0, prev = 0;
    int sorted = 1;
    while (i < src_units) {
        const struct sgpu_entry *e = &src[i];
        if (i + LB_PF_UNITS < src_units)
            __builtin_prefetch(e + LB_PF_UNITS);
        unsigned u = sgpu_units(e);
        if (sgpu_op(e) == SGPU_OP_END || i + u > src_units)
            break;
        unsigned y = sgpu_y0(e), o = sgpu_order(e);
        cnt[y + 1] += u;
        ymax = y > ymax ? y : ymax;
        sorted &= o >= prev;
        prev = o;
        n++;
        i += u;
    }
    size_t units = i;
    if (dst_units < units + 1)
        return 0;
    if (sorted) {
        /* Counting sort by y0 (stable): each entry goes directly to its place in dst */
        for (unsigned y = 0; y <= ymax; y++)
            cnt[y + 1] += cnt[y];
        for (i = 0; i < units;) {
            const struct sgpu_entry *e = &src[i];
            unsigned u = sgpu_units(e), y = sgpu_y0(e);
            if (i + LB_PF_UNITS < units)
                __builtin_prefetch(e + LB_PF_UNITS);
            copy_units(&dst[cnt[y]], e, u);
            cnt[y] += u;
            i += u;
        }
        dst[units] = sgpu_end();
        return units + 1;
    }
    /* Orders not in sequence (for example the 3D demo: the entries in the order of the objects,
     * the order is the rank after the depth sort). Records of 64 bits, LSD radix sort: 2 passes
     * of 8 bits for the order (a pass is skipped if all entries have the same digit), then a
     * counting sort by y0 (stable), then the copy of the entries in this sequence. */
    size_t cap = n + LB_PF_ENTRIES + 1;
    uint64_t *buf = malloc(2 * cap * sizeof(*buf));
    if (!buf)
        return 0;
    uint64_t *r = buf, *r2 = buf + cap;
    uint32_t c8[2][256];
    memset(c8, 0, sizeof c8);
    memset(cnt, 0, (ymax + 2) * sizeof(*cnt));
    i = 0;
    for (size_t k = 0; k < n; k++) {
        const struct sgpu_entry *e = &src[i];
        if (i + LB_PF_UNITS < units)
            __builtin_prefetch(e + LB_PF_UNITS);
        unsigned u = sgpu_units(e), o = sgpu_order(e);
        cnt[sgpu_y0(e) + 1]++;
        c8[0][o & 255u]++;
        c8[1][o >> 8]++;
        r[k] = lb_record(e, u, i);
        i += u;
    }
    for (unsigned p = 0; p < 2; p++) {
        unsigned sh = 32 + 8 * p;
        uint32_t *c = c8[p], sum = 0;
        if (c[(r[0] >> sh) & 255u] == n)
            continue;   /* all entries have the same digit */
        for (unsigned d = 0; d < 256; d++) {
            uint32_t t = c[d];
            c[d] = sum;
            sum += t;
        }
        for (size_t k = 0; k < n; k++) {
            if (k + 16 < n)
                __builtin_prefetch(&r[k + 16]);
            uint64_t v = r[k];
            r2[c[(v >> sh) & 255u]++] = v;
        }
        uint64_t *t = r;
        r = r2;
        r2 = t;
    }
    for (unsigned y = 0; y <= ymax; y++)
        cnt[y + 1] += cnt[y];
    for (size_t k = 0; k < n; k++) {
        if (k + 16 < n)
            __builtin_prefetch(&r[k + 16]);
        uint64_t v = r[k];
        r2[cnt[(v >> 48) & SGPU_COORD_MASK]++] = v;
    }
    /* gather copy: dst in sequence, src prefetched LB_PF_ENTRIES entries ahead (the records
     * after the last entry repeat the last entry) */
    for (size_t k = n; k < n + LB_PF_ENTRIES; k++)
        r2[k] = r2[n - 1];
    size_t o = 0;
    for (size_t k = 0; k < n; k++) {
        const struct sgpu_entry *f = &src[(uint32_t)r2[k + LB_PF_ENTRIES]];
        __builtin_prefetch(f);
        __builtin_prefetch(f + 2);
        uint64_t v = r2[k];
        unsigned u = (unsigned)(v >> 61);
        copy_units(&dst[o], &src[(uint32_t)v], u);
        o += u;
    }
    dst[o++] = sgpu_end();
    free(buf);
    return o;
}

/* Model of sgpu_list_sort: the histogram pass, the prefix sums and the scatter passes of the
 * hardware, in units (doc/ARCHITECTURE.md section 7.7). */
static void sort_scatter(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units, uint32_t *cnt,
                         unsigned digit_of(const struct sgpu_entry *e), unsigned lines, int drop)
{
    for (size_t i = 0; i < units;) {
        const struct sgpu_entry *e = &src[i];
        unsigned n = sgpu_units(e);
        if (!drop || sgpu_y0(e) < lines) {
            uint32_t o = cnt[digit_of(e)];
            cnt[digit_of(e)] = o + n;
            memcpy(&dst[o], e, n * sizeof(*e));
        }
        i += n;
    }
}

static unsigned sort_digit_y(const struct sgpu_entry *e)  { return sgpu_y0(e); }
static unsigned sort_digit_ol(const struct sgpu_entry *e) { return sgpu_order(e) & 0xFFu; }
static unsigned sort_digit_oh(const struct sgpu_entry *e) { return sgpu_order(e) >> 8; }

static void sort_prefix(uint32_t *cnt, unsigned bins)
{
    uint32_t s = 0;
    for (unsigned d = 0; d < bins; d++) {
        uint32_t t = cnt[d];
        cnt[d] = s;
        s += t;
    }
}

size_t sgpu_list_sort_ref(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src, size_t len,
                          unsigned lines, struct sgpu_sort_info *info)
{
    struct sgpu_sort_info in = { 0, 0, 0, 1 };
    if (lines > SGPU_COORD_MASK + 1u)
        lines = SGPU_COORD_MASK + 1u;
    uint32_t *cy = calloc((size_t)lines + 512u, sizeof(*cy));
    if (!cy)
        return 0;
    uint32_t *col = cy + lines, *coh = col + 256;
    /* histogram pass: the end of the source, the drops, the counts and the order check */
    size_t i = 0;
    int mono = 1, first = 1;
    unsigned last = 0;
    while (i < len && sgpu_op(&src[i]) != SGPU_OP_END) {
        const struct sgpu_entry *e = &src[i];
        unsigned n = sgpu_units(e);
        if (i + n > len) {
            in.dropped++;                       /* cut by len */
            break;
        }
        if (sgpu_y0(e) >= lines) {
            in.dropped++;
        } else {
            cy[sgpu_y0(e)] += n;
            col[sgpu_order(e) & 0xFFu] += n;
            coh[sgpu_order(e) >> 8] += n;
            in.units += n;
            if (!first && sgpu_order(e) < last)
                mono = 0;
            last = sgpu_order(e);
            first = 0;
        }
        i += n;
    }
    in.read = (unsigned)i;
    in.passes = mono ? 1u : 3u;
    if (dst_units < (size_t)in.units + 1u) {
        free(cy);
        return 0;
    }
    sort_prefix(cy, lines);
    sort_prefix(col, 256);
    sort_prefix(coh, 256);
    if (mono) {
        sort_scatter(dst, src, in.read, cy, sort_digit_y, lines, 1);
    } else {
        struct sgpu_entry *tmp = malloc(((size_t)in.units + 1u) * sizeof(*tmp));
        if (!tmp) {
            free(cy);
            return 0;
        }
        sort_scatter(dst, src, in.read, col, sort_digit_ol, lines, 1);   /* SRC -> DST */
        sort_scatter(tmp, dst, in.units, coh, sort_digit_oh, lines, 0);  /* DST -> TMP */
        sort_scatter(dst, tmp, in.units, cy, sort_digit_y, lines, 0);    /* TMP -> DST */
        free(tmp);
    }
    dst[in.units] = sgpu_end();
    free(cy);
    if (info)
        *info = in;
    return (size_t)in.units + 1u;
}

/* ------------------------------------------------------- indexed entries --
 * Model of the expander of sgpu_list_sort (G_HW_INDEX, doc/ARCHITECTURE.md section 7.9. The IPOLY part models
 * the retired RTL). */

/* the units of a POLY in the list sort (unit_count of sgpu_list_pkg with G_POLY, G_POLY_Z) */
static unsigned sort_poly_units(unsigned n, uint32_t f, unsigned caps)
{
    if (!(caps & SGPU_CAPS_HW_POLY))
        return 1u;
    if (f && !(caps & SGPU_CAPS_POLY_Z))
        return 1u;
    return sgpu_poly_units_f(n, f);
}

/* IPOLY with a valid n and valid flags: its POLY has more than 1 unit */
static int ipoly_ok(const struct sgpu_entry *e, unsigned caps)
{
    return sort_poly_units(sgpu_poly_n(e), sgpu_flags(e), caps) > 1u;
}

unsigned sgpu_ix_units(const struct sgpu_entry *e, unsigned caps)
{
    switch (sgpu_op(e)) {
    case SGPU_OP_POLY:  return sort_poly_units(sgpu_poly_n(e), sgpu_flags(e), caps);
    case SGPU_OP_ITRI:  return 1u + !!(sgpu_flags(e) & SGPU_F_R);
    case SGPU_OP_IPOLY:
        if (!(caps & SGPU_CAPS_HW_POLY) || !ipoly_ok(e, caps))
            return 1u;
        return sgpu_flags(e) ? 3u : 2u;
    default:            return sgpu_units(e);
    }
}

unsigned sgpu_ix_xunits(const struct sgpu_entry *e, unsigned caps)
{
    if (sgpu_op(e) == SGPU_OP_ITRI)
        return caps & SGPU_CAPS_PACK_TRI ? sgpu_units_of(SGPU_OP_PTRI, sgpu_flags(e))
                                         : sgpu_units_of(SGPU_OP_TRI, sgpu_flags(e) & ~SGPU_F_R);
    if (sgpu_op(e) == SGPU_OP_IPOLY && (caps & SGPU_CAPS_HW_POLY))
        return sort_poly_units(sgpu_poly_n(e), sgpu_flags(e), caps);
    return sgpu_ix_units(e, caps);
}

/* ---------------------------------------------------------------- packed triangles -- */
static uint32_t pk_coord(uint32_t v)
{
    int32_t s = (int32_t)v;
    return (uint32_t)(s < SGPU_TRI_VMIN || s > SGPU_TRI_VMAX ? SGPU_PTRI_BAD : s) & 0x3FFFFu;
}

static uint32_t pk_sext(uint32_t v) { return (v & 0x1FFFFu) - (v & 0x20000u); }

/* PTRI from the vertices r[i] = x, y, z, color, with the flags f and the raster unit ru (or NULL): word 0 bits 23:0 to
 * unit 1 of the TRI, word 1 to word 3 of unit 0 of the TRI, word 2 bits 23:0 to the Z unit (as the unit of an ITRI) */
static unsigned ptri_build(struct sgpu_entry *out, unsigned y0, unsigned order, uint32_t argb, uint32_t f,
                           const uint32_t r[3][4], const uint32_t *ru)
{
    uint32_t v[3][2], rgb1 = f & SGPU_F_G ? r[1][3] & 0xFFFFFFu : 0;
    for (unsigned i = 0; i < 3; i++)
        v[i][0] = pk_coord(r[i][0]), v[i][1] = pk_coord(r[i][1]);
    if (f & SGPU_F_G)
        argb = (argb & 0xFF000000u) | (r[0][3] & 0xFFFFFFu);
    unsigned n = 1;
    out[0].w[0] = SGPU_OP_PTRI << 24 | (f & SGPU_F_MASK & ~SGPU_F_R) | (ru ? SGPU_F_R : 0u) | y0;
    out[0].w[1] = (uint32_t)order << 16;
    out[0].w[2] = argb;
    out[0].w[3] = v[0][0] | v[0][1] << 18;
    if (ru)
        out[n++] = sgpu_cont(ru[0], ru[2] & 0xFFFFFFu, argb, ru[1]);
    out[n++] = sgpu_cont(v[1][0] | v[0][1] >> 14 << 18, v[1][1] | rgb1 << 18, v[2][0] | rgb1 >> 14 << 18, v[2][1]);
    if (f & (SGPU_F_Z | SGPU_F_G))
        out[n++] = sgpu_cont(r[2][3], r[0][2], r[1][2], r[2][2]);
    return n;
}

unsigned sgpu_tri_pack(struct sgpu_entry out[SGPU_PTRI_MAX_UNITS], const struct sgpu_entry *e)
{
    uint32_t f = sgpu_flags(e) & ~SGPU_F_R, r[3][4] = { { 0 } };
    for (unsigned i = 0; i < 3; i++) {
        r[i][0] = (uint32_t)sgpu_tri_v(e, i, 0), r[i][1] = (uint32_t)sgpu_tri_v(e, i, 1);
        if (f & SGPU_F_Z)
            r[i][2] = e[sgpu_tri_z_unit(e)].w[1 + i];
        if (f & SGPU_F_G)
            for (unsigned k = 0; k < 3; k++)
                r[i][3] |= (e[sgpu_tri_g_unit(e) + k].w[1 + i] & 0xFFu) << (16 - 8 * k);
    }
    uint32_t ru[3] = { e[1].w[0] & 0xFFFFFFu, e[0].w[3], f & SGPU_F_Z ? e[sgpu_tri_z_unit(e)].w[0] & 0xFFFFFFu : 0 };
    return ptri_build(out, sgpu_y0(e), sgpu_order(e), e[0].w[2], f, (const uint32_t(*)[4])r,
                      ru[0] | ru[1] | ru[2] ? ru : NULL);
}

unsigned sgpu_tri_unpack(struct sgpu_entry out[SGPU_TRI_MAX_UNITS], const struct sgpu_entry *e)
{
    uint32_t f = sgpu_flags(e) & ~SGPU_F_R, rc = 0, rw = 0, ro = 0;
    const struct sgpu_entry *v = &e[1];
    if (sgpu_flags(e) & SGPU_F_R)
        rc = e[1].w[0] & 0xFFFFFFu, ro = e[1].w[1] & 0xFFFFFFu, rw = e[1].w[3], v = &e[2];
    uint32_t c[3] = { e[0].w[2], v->w[1] >> 18 | (v->w[2] >> 18 & 0x3FFu) << 14, 0 };
    out[0].w[0] = SGPU_OP_TRI << 24 | f | sgpu_y0(e);
    out[0].w[1] = (uint32_t)sgpu_order(e) << 16;
    out[0].w[2] = e[0].w[2];
    out[0].w[3] = rw;
    out[1] = sgpu_cont(rc, pk_sext(e[0].w[3]), pk_sext(e[0].w[3] >> 18 | (v->w[0] >> 18 & 15u) << 14), pk_sext(v->w[0]));
    out[2] = sgpu_cont(0, pk_sext(v->w[1]), pk_sext(v->w[2]), pk_sext(v->w[3]));
    unsigned n = 3;
    if (f & (SGPU_F_Z | SGPU_F_G))
        c[2] = v[1].w[0];
    if (f & SGPU_F_Z)
        out[n++] = sgpu_cont(ro, v[1].w[1], v[1].w[2], v[1].w[3]);
    if (f & SGPU_F_G)
        for (unsigned k = 0; k < 3; k++)
            out[n++] = sgpu_cont(0, c[0] >> (16 - 8 * k) & 0xFFu, c[1] >> (16 - 8 * k) & 0xFFu, c[2] >> (16 - 8 * k) & 0xFFu);
    return n;
}

size_t sgpu_list_pack(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units)
{
    size_t o = 0;
    for (size_t i = 0; i < units;) {
        const struct sgpu_entry *e = &src[i];
        unsigned n = sgpu_units(e), op = sgpu_op(e);
        struct sgpu_entry t[SGPU_TRI_MAX_UNITS];
        if (i + n > units) {
            n = (unsigned)(units - i);   /* a cut entry: copied */
            op = SGPU_OP_CONT;
        }
        if (op == SGPU_OP_PTRI)
            sgpu_tri_unpack(t, e), e = t;
        if (op == SGPU_OP_PTRI || op == SGPU_OP_TRI) {
            o += sgpu_tri_pack(&dst[o], e);
        } else {
            memcpy(&dst[o], e, n * sizeof(*e));
            o += n;
        }
        i += n;
    }
    return o;
}

/* the coordinate (18 bits) with the low 10 bits lo in a - 512 .. a + 511 */
static uint32_t flat_restore(int32_t a, uint32_t lo)
{
    uint32_t d = (lo - (uint32_t)a) & 1023u;
    return (uint32_t)(a + (int32_t)(d & 511u) - (int32_t)(d & 512u)) & 0x3FFFFu;
}

size_t sgpu_list_unflat(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units)
{
    size_t o = 0;
    for (size_t i = 0; i < units;) {
        const struct sgpu_entry *e = &src[i];
        uint32_t f = sgpu_flags(e);
        int flat = sgpu_op(e) == SGPU_OP_PFLAT && (f & SGPU_F_Z) && !(f & SGPU_F_G);
        unsigned r = !!(f & SGPU_F_R), n = flat ? 2u + r : sgpu_units(e);
        if (i + n > units)
            n = (unsigned)(units - i), flat = 0;   /* a cut entry: copied */
        if (!flat) {
            if (dst)
                memcpy(&dst[o], e, n * sizeof(*e));
            o += n;
        } else {
            if (dst) {
                const uint32_t *l = e[n - 1].w, w3 = e[0].w[3];
                int32_t x = (int16_t)e[0].w[1], y = (int16_t)w3;
                struct sgpu_entry *d = &dst[o];
                d[0] = e[0];
                d[0].w[0] = (e[0].w[0] & 0xFFFFFFu) | SGPU_OP_PTRI << 24;
                d[0].w[1] = e[0].w[1] & 0xFFFF0000u;
                d[0].w[3] = ((uint32_t)x & 0x3FFFFu) | (uint32_t)y << 18;
                if (r)
                    d[1] = e[1];
                d[1 + r] = sgpu_cont(flat_restore(x, w3 >> 16) | ((uint32_t)y >> 14 & 15u) << 18,
                                     flat_restore(y, w3 >> 26 | l[0] << 6), flat_restore(x, l[0] >> 4),
                                     flat_restore(y, l[0] >> 14));
                d[2 + r] = sgpu_cont(0, l[1], l[2], l[3]);
            }
            o += n + 1u;
        }
        i += n;
    }
    return o;
}

/* record idx of bank b: x, y, z, c; returns 0 for an invalid reference (the vertex INT32_MIN, INT32_MIN, 0, 0) */
static int ix_rec(const struct sgpu_vbank *vb, unsigned b, unsigned idx, int zc, uint32_t r[4])
{
    const struct sgpu_vbank *k = &vb[b & 7u];
    r[0] = r[1] = 0x80000000u;
    r[2] = r[3] = 0;
    if (idx >= k->limit || k->type || !k->rec || (zc && k->rec8))
        return 0;
    const uint32_t *p = k->rec + (size_t)idx * (k->rec8 ? 2u : 4u);
    r[0] = p[0];
    r[1] = p[1];
    if (!k->rec8)
        r[2] = p[2], r[3] = p[3];
    return 1;
}

unsigned sgpu_ix_expand(struct sgpu_entry *out, const struct sgpu_entry *e, const struct sgpu_vbank vb[SGPU_VB_BANKS],
                        unsigned caps, unsigned *err)
{
    unsigned op = sgpu_op(e), b = sgpu_ix_bank(e), bad = 0;
    uint32_t f = sgpu_flags(e);
    if (op == SGPU_OP_ITRI) {
        uint32_t r[3][4];
        int zc = (f & (SGPU_F_Z | SGPU_F_G)) != 0;
        for (unsigned i = 0; i < 3; i++)
            bad += !ix_rec(vb, b, sgpu_ix_index(e, i), zc, r[i]);
        if (caps & SGPU_CAPS_PACK_TRI) {
            if (err)
                *err += bad;
            return ptri_build(out, sgpu_y0(e), sgpu_order(e), e->w[2], f, (const uint32_t(*)[4])r,
                              f & SGPU_F_R ? e[1].w : NULL);
        }
        uint32_t f0 = f;
        f &= ~SGPU_F_R;
        out[0].w[0] = SGPU_OP_TRI << 24 | f | sgpu_y0(e);
        out[0].w[1] = (uint32_t)sgpu_order(e) << 16;
        out[0].w[2] = e->w[2];
        out[0].w[3] = 0;
        out[1] = sgpu_cont(0, r[0][0], r[0][1], r[1][0]);
        out[2] = sgpu_cont(0, r[1][1], r[2][0], r[2][1]);
        unsigned n = 3;
        if (f & SGPU_F_Z)
            out[n++] = sgpu_cont(0, r[0][2], r[1][2], r[2][2]);
        if (f & SGPU_F_G)
            for (unsigned k = 0; k < 3; k++) {
                unsigned sh = 16 - 8 * k;
                out[n++] = sgpu_cont(0, (r[0][3] >> sh) & 0xFFu, (r[1][3] >> sh) & 0xFFu, (r[2][3] >> sh) & 0xFFu);
            }
        if (f0 & SGPU_F_R) {
            /* the raster unit: words 0 (bits 23:0) and 1 as they are (the setup takes only its fields); word 2
             * bits 23:0 into word 0 of the Z unit (the polygon offset field, SGPU_CAPS3_POFS) */
            out[0].w[3] = e[1].w[1];
            out[1].w[0] |= e[1].w[0] & 0x00FFFFFFu;
            if (f & SGPU_F_Z)
                out[3].w[0] |= e[1].w[2] & 0x00FFFFFFu;
        }
        if (err)
            *err += bad;
        return n;
    }
    if (op == SGPU_OP_IPOLY && (caps & SGPU_CAPS_HW_POLY)) {
        unsigned nv = sgpu_poly_n(e);
        out[0].w[0] = SGPU_OP_POLY << 24 | f | sgpu_y0(e);
        out[0].w[1] = (uint32_t)sgpu_order(e) << 16 | nv;
        out[0].w[2] = e->w[2];
        out[0].w[3] = 0;
        if (!ipoly_ok(e, caps))
            return 1u;
        int32_t v[SGPU_POLY_MAXV][2];
        for (unsigned i = 0; i < nv; i++) {
            uint32_t r[4];
            bad += !ix_rec(vb, b, sgpu_ix_index(e, i), 0, r);
            v[i][0] = (int32_t)r[0];
            v[i][1] = (int32_t)r[1];
        }
        unsigned n = f ? sgpu_poly_z(out, sgpu_y0(e), sgpu_order(e), e->w[2], f, (const int32_t(*)[2])v, nv,
                                     e[2].w[1], e[2].w[2], e[2].w[3])
                       : sgpu_poly(out, sgpu_y0(e), sgpu_order(e), e->w[2], (const int32_t(*)[2])v, nv);
        if (err)
            *err += bad;
        return n;
    }
    unsigned n = sgpu_ix_units(e, caps);
    memcpy(out, e, n * sizeof(*e));
    return n;
}

unsigned sgpu_ix_entry(struct sgpu_entry *out, const struct sgpu_entry *e, unsigned bank, const uint16_t *idx)
{
    if (sgpu_op(e) == SGPU_OP_TRI) {
        out[0] = sgpu_itri(sgpu_y0(e), sgpu_order(e), e->w[2], sgpu_flags(e), bank, idx[0], idx[1], idx[2]);
        return 1u;
    }
    unsigned n = sgpu_poly_n(e);
    uint32_t f = sgpu_flags(e);
    if (sgpu_op(e) != SGPU_OP_POLY || sgpu_poly_units_f(n, f) < 2u)
        return 0;
    unsigned zu = sgpu_poly_units(n);   /* the Z unit (SGPU_F_Z) */
    return sgpu_ipoly(out, sgpu_y0(e), sgpu_order(e), e->w[2], f, bank, idx, n, f ? e[zu].w[1] : 0,
                      f ? e[zu].w[2] : 0, f ? e[zu].w[3] : 0);
}

size_t sgpu_ix_convert(struct sgpu_entry *e, size_t units, const int32_t (*v)[2], const uint32_t *gi, unsigned n)
{
    size_t o = 0;
    for (size_t i = 0; i < units;) {
        unsigned u = sgpu_units(&e[i]), op = sgpu_op(&e[i]), nv = 0, k = 0;
        if (u < 1u || i + u > units)
            u = (unsigned)(units - i);
        if (op == SGPU_OP_TRI && u >= 3u)
            nv = 3;
        else if (op == SGPU_OP_POLY && u >= 2u && sgpu_poly_units_f(sgpu_poly_n(&e[i]), sgpu_flags(&e[i])) == u)
            nv = sgpu_poly_n(&e[i]);
        struct sgpu_entry t[3];
        if (nv >= 3u && nv <= 8u) {
            uint16_t idx[8];
            unsigned bank = 8, j = 0, m = n - 1u;
            for (; j < nv; j++) {
                int32_t x = op == SGPU_OP_TRI ? sgpu_tri_v(&e[i], j, 0) : sgpu_poly_v(&e[i], j, 0);
                int32_t y = op == SGPU_OP_TRI ? sgpu_tri_v(&e[i], j, 1) : sgpu_poly_v(&e[i], j, 1);
                /* the vertex after the last match (the setup functions keep the sequence of v), else the
                 * first match */
                unsigned mn = m + 1u < n ? m + 1u : 0;
                if (v[mn][0] == x && v[mn][1] == y) {
                    m = mn;
                } else {
                    m = 0;
                    while (m < n && (v[m][0] != x || v[m][1] != y))
                        m++;
                }
                if (m == n || (gi[m] & 0xFFFFu) == 0xFFFFu || (bank != 8u && gi[m] >> 16 != bank) || gi[m] >> 16 > 7u)
                    break;
                bank = gi[m] >> 16;
                idx[j] = (uint16_t)(gi[m] & 0xFFFFu);
            }
            if (j == nv)
                k = sgpu_ix_entry(t, &e[i], bank, idx);
        }
        if (k) {
            for (unsigned q = 0; q < k; q++)
                e[o + q] = t[q];
            o += k;
        } else {
            if (o != i)
                memmove(&e[o], &e[i], u * sizeof(*e));
            o += u;
        }
        i += u;
    }
    return o;
}

/* the vertex cache of the expander (direct mapped, lines of 4 records) */
struct ix_cache {
    unsigned lines;
    uint32_t *tag;   /* bank << 16 | line of the bank, or UINT32_MAX (empty) */
};

static void ix_lookups(struct ix_cache *c, const struct sgpu_entry *e, const struct sgpu_vbank *vb, unsigned caps,
                       struct sgpu_ix_info *ix)
{
    unsigned op = sgpu_op(e), n;
    if (op == SGPU_OP_ITRI)
        n = 3;
    else if (op == SGPU_OP_IPOLY && (caps & SGPU_CAPS_HW_POLY))
        n = ipoly_ok(e, caps) ? sgpu_poly_n(e) : 0;
    else
        return;
    ix->in++;
    unsigned b = sgpu_ix_bank(e);
    int zc = op == SGPU_OP_ITRI && (sgpu_flags(e) & (SGPU_F_Z | SGPU_F_G));
    for (unsigned i = 0; i < n; i++) {
        unsigned idx = sgpu_ix_index(e, i);
        if (idx >= vb[b].limit || vb[b].type || !vb[b].rec || (zc && vb[b].rec8))
            continue;   /* invalid: no lookup (sgpu_ix_expand counts it) */
        uint32_t line = idx / 4u, slot = (line + b * (c->lines / 8u)) % c->lines, t = (uint32_t)b << 16 | line;
        if (c->tag[slot] != t) {
            c->tag[slot] = t;
            ix->miss++;
        }
    }
}

/* the last scatter pass: expand each entry into its place (cnt in expanded units) */
static void sort_scatter_ix(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units, uint32_t *cnt,
                            unsigned lines, int drop, const struct sgpu_vbank *vb, unsigned caps, struct ix_cache *c,
                            struct sgpu_ix_info *ix)
{
    for (size_t i = 0; i < units;) {
        const struct sgpu_entry *e = &src[i];
        unsigned n = sgpu_ix_units(e, caps);
        if (!drop || sgpu_y0(e) < lines) {
            uint32_t o = cnt[sgpu_y0(e)];
            ix_lookups(c, e, vb, caps, ix);
            cnt[sgpu_y0(e)] = o + sgpu_ix_expand(&dst[o], e, vb, caps, &ix->err);
        }
        i += n;
    }
}

/* an order pass with the units of sgpu_ix_units */
static void sort_scatter_cu(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units, uint32_t *cnt,
                            unsigned digit_of(const struct sgpu_entry *e), unsigned lines, int drop, unsigned caps)
{
    for (size_t i = 0; i < units;) {
        const struct sgpu_entry *e = &src[i];
        unsigned n = sgpu_ix_units(e, caps);
        if (!drop || sgpu_y0(e) < lines) {
            uint32_t o = cnt[digit_of(e)];
            cnt[digit_of(e)] = o + n;
            memcpy(&dst[o], e, n * sizeof(*e));
        }
        i += n;
    }
}

size_t sgpu_list_sort_ix_ref(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src, size_t len,
                             unsigned lines, const struct sgpu_vbank vb[SGPU_VB_BANKS], unsigned caps,
                             unsigned vc_lines, struct sgpu_sort_info *info, struct sgpu_ix_info *ix)
{
    struct sgpu_sort_info in = { 0, 0, 0, 1 };
    struct sgpu_ix_info xi = { 0, 0, 0 };
    if (lines > SGPU_COORD_MASK + 1u)
        lines = SGPU_COORD_MASK + 1u;
    struct ix_cache c;
    c.lines = vc_lines ? vc_lines : SGPU_VC_LINES;
    uint32_t *cy = calloc((size_t)lines + 512u, sizeof(*cy));
    c.tag = malloc(c.lines * sizeof(*c.tag));
    if (!cy || !c.tag) {
        free(cy);
        free(c.tag);
        return 0;
    }
    memset(c.tag, 0xFF, c.lines * sizeof(*c.tag));
    uint32_t *col = cy + lines, *coh = col + 256;
    size_t i = 0, units = 0;   /* units: compact (the order passes), in.units: expanded */
    int mono = 1, first = 1;
    unsigned last = 0;
    while (i < len && sgpu_op(&src[i]) != SGPU_OP_END) {
        const struct sgpu_entry *e = &src[i];
        unsigned n = sgpu_ix_units(e, caps), nx = sgpu_ix_xunits(e, caps);
        if (i + n > len) {
            in.dropped++;
            break;
        }
        if (sgpu_y0(e) >= lines) {
            in.dropped++;
        } else {
            cy[sgpu_y0(e)] += nx;
            col[sgpu_order(e) & 0xFFu] += n;
            coh[sgpu_order(e) >> 8] += n;
            in.units += nx;
            units += n;
            if (!first && sgpu_order(e) < last)
                mono = 0;
            last = sgpu_order(e);
            first = 0;
        }
        i += n;
    }
    in.read = (unsigned)i;
    in.passes = mono ? 1u : 3u;
    if (dst_units < (size_t)in.units + 1u || dst_units < units + 1u) {
        free(cy);
        free(c.tag);
        return 0;
    }
    sort_prefix(cy, lines);
    sort_prefix(col, 256);
    sort_prefix(coh, 256);
    if (mono) {
        sort_scatter_ix(dst, src, in.read, cy, lines, 1, vb, caps, &c, &xi);
    } else {
        struct sgpu_entry *tmp = malloc((units + 1u) * sizeof(*tmp));
        if (!tmp) {
            free(cy);
            free(c.tag);
            return 0;
        }
        sort_scatter_cu(dst, src, in.read, col, sort_digit_ol, lines, 1, caps);   /* SRC -> DST */
        sort_scatter_cu(tmp, dst, units, coh, sort_digit_oh, lines, 0, caps);    /* DST -> TMP */
        sort_scatter_ix(dst, tmp, units, cy, lines, 0, vb, caps, &c, &xi);        /* TMP -> DST, expanded */
        free(tmp);
    }
    dst[in.units] = sgpu_end();
    free(cy);
    free(c.tag);
    if (info)
        *info = in;
    if (ix)
        *ix = xi;
    return (size_t)in.units + 1u;
}
