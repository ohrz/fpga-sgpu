/* -----------------------------------------------------------------------------
 * File       : sgpu_list_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: Host check of the list builder and of the screen test of
 *              libsgpu (optimizations C2 and C5).
 *              a) sgpu_list_build against the first implementation (radix
 *                 sort of the key y0 << 16 | order, kept here as the
 *                 reference): random source lists with entries of 1 to 7
 *                 units (RECT, TRAP with flags, TRI, unknown ops, a CONT
 *                 unit at the start of an entry), END units, a cut last
 *                 entry, orders in sequence, random, with many equal keys,
 *                 and dst_units that is too small, exact or larger. The
 *                 return value and the units in dst must be equal, and the
 *                 function must not write after the END unit.
 *              b) sgpu_tri_visible against sgpu_tri_setup and
 *                 sgpu_tri_setup_s: random triangles on, near and off the
 *                 screen, with vertices out of range and with area 0. The
 *                 test must return 0 exactly when the setup gives 0 units.
 *              c) Speed of a and the reference on large random lists.
 *
 *              Usage: sgpu_list_check [-s SEED] [-n LISTS] [-t TRIANGLES]
 *              Exit code 0 if all checks pass.
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 199309L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sgpu_tri.h"

/* The first sgpu_list_build (reference): LSD radix sort, 3 passes of 11, 11 and 7 bits. */
static size_t list_build_ref(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src,
                             size_t src_units)
{
    size_t n = 0, units = 0, i = 0;
    while (i < src_units && sgpu_op(&src[i]) != SGPU_OP_END) {
        unsigned u = sgpu_units(&src[i]);
        if (i + u > src_units)
            break;
        n++;
        units += u;
        i += u;
    }
    if (dst_units < units + 1)
        return 0;
    uint32_t *buf = malloc((4 * n + 1) * sizeof(*buf));
    if (!buf)
        return 0;
    uint32_t *key = buf, *pos = buf + n, *key2 = buf + 2 * n, *pos2 = buf + 3 * n;
    n = 0;
    for (i = 0; i < units; i += sgpu_units(&src[i])) {
        key[n] = (uint32_t)sgpu_y0(&src[i]) << 16 | sgpu_order(&src[i]);
        pos[n++] = (uint32_t)i;
    }
    static const unsigned sh[3] = { 0, 11, 22 };
    uint32_t cnt[3][2048];
    memset(cnt, 0, sizeof cnt);
    for (i = 0; i < n; i++) {
        uint32_t k = key[i];
        cnt[0][k & 2047u]++;
        cnt[1][(k >> 11) & 2047u]++;
        cnt[2][(k >> 22) & 2047u]++;
    }
    for (unsigned p = 0; n > 0 && p < 3; p++) {
        uint32_t *c = cnt[p], sum = 0;
        if (c[(key[0] >> sh[p]) & 2047u] == n)
            continue;
        for (unsigned d = 0; d < 2048; d++) {
            uint32_t t = c[d];
            c[d] = sum;
            sum += t;
        }
        for (i = 0; i < n; i++) {
            uint32_t k = c[(key[i] >> sh[p]) & 2047u]++;
            key2[k] = key[i];
            pos2[k] = pos[i];
        }
        uint32_t *t = key; key = key2; key2 = t;
        t = pos; pos = pos2; pos2 = t;
    }
    size_t o = 0;
    for (i = 0; i < n; i++) {
        const struct sgpu_entry *e = &src[pos[i]];
        for (unsigned u = 0, nu = sgpu_units(e); u < nu; u++)
            dst[o++] = e[u];
    }
    dst[o++] = sgpu_end();
    free(buf);
    return o;
}

static uint64_t rs = 0x9E3779B97F4A7C15ULL;
static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (uint32_t)(rs >> 16);
}
static uint32_t rnd_n(uint32_t n) { return n ? rnd() % n : 0; }

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}

/* A random source list of about units units. mode: order and y0 distribution. */
static size_t make_list(struct sgpu_entry *src, size_t cap, size_t units, unsigned mode)
{
    unsigned ymax = mode & 1 ? 8192 : 1 + rnd_n(800);
    unsigned omax = mode & 2 ? 65536 : 1 + rnd_n(mode & 4 ? 4 : 3000);
    int seq = (mode >> 3) & 3;   /* 0: random orders, 1: orders in sequence, 2: in sequence with
                                  * a few steps back, 3: runs (objects) of random orders */
    unsigned order = rnd_n(100), run = 0;
    size_t n = 0;
    while (n < units && n + 7 < cap) {
        unsigned y0 = rnd_n(ymax), op, flags = 0;
        unsigned r = rnd_n(100);
        if (r < 30)
            op = SGPU_OP_TRAP, flags = rnd() & (SGPU_F_S | SGPU_F_Z | SGPU_F_G | SGPU_F_ZW);
        else if (r < 60)
            op = SGPU_OP_TRI, flags = rnd() & (SGPU_F_CULL | SGPU_F_Z | SGPU_F_G);
        else if (r < 85)
            op = SGPU_OP_RECT;
        else if (r < 92)
            op = 4 + rnd_n(250);   /* unknown op, 1 unit */
        else if (r < 96)
            op = SGPU_OP_CONT;     /* a CONT unit at the start of an entry: 1 unit */
        else
            op = SGPU_OP_TRAP;
        if (seq == 0)
            order = rnd_n(omax);
        else if (seq == 1)
            order += rnd_n(3);
        else if (seq == 2)
            order = rnd_n(50) ? order + rnd_n(3) : order - rnd_n(order + 1);
        else {
            if (run == 0) {
                run = 1 + rnd_n(200);
                order = rnd_n(omax);
            }
            run--;
            order = rnd_n(4) ? rnd_n(omax) : order;
        }
        unsigned nu = sgpu_units_of(op, flags);
        src[n].w[0] = op << 24 | flags | (rnd() & 0x0000E000u) | (y0 & SGPU_COORD_MASK);
        src[n].w[1] = (uint32_t)(order & 0xFFFFu) << 16 | (rnd() & 0xFFFFu);
        src[n].w[2] = rnd();
        src[n].w[3] = rnd();
        for (unsigned k = 1; k < nu; k++)
            src[n + k] = sgpu_cont(rnd(), rnd(), rnd(), rnd());
        /* sometimes a unit after unit 0 is not CONT (the builder copies it as it is) */
        if (nu > 1 && rnd_n(50) == 0)
            src[n + 1 + rnd_n(nu - 1)].w[0] = rnd();
        n += nu;
    }
    /* an END unit at a random entry start (or none) */
    if (rnd_n(4) == 0 && n > 0) {
        size_t i = 0, stop = rnd_n((uint32_t)n);
        while (i + sgpu_units(&src[i]) <= stop)
            i += sgpu_units(&src[i]);
        src[i] = sgpu_end();
        src[i].w[1] = rnd();
    }
    return n;
}

static int part_a(unsigned lists)
{
    size_t cap = 70000;
    struct sgpu_entry *src = malloc(cap * sizeof(*src)), *d0 = malloc((cap + 16) * sizeof(*d0)),
                      *d1 = malloc((cap + 16) * sizeof(*d1));
    if (!src || !d0 || !d1)
        return 1;
    unsigned bad = 0, zero = 0;
    for (unsigned l = 0; l < lists; l++) {
        size_t want = rnd_n(8) == 0 ? rnd_n(12) : rnd_n(4) == 0 ? rnd_n(60000) : rnd_n(2000);
        size_t n = make_list(src, cap, want, rnd());
        /* src_units: all, or cut inside the list (perhaps inside an entry) */
        size_t su = rnd_n(4) == 0 && n > 0 ? rnd_n((uint32_t)n + 1) : n;
        size_t du;
        switch (rnd_n(4)) {
        case 0: du = su + 1; break;
        case 1: du = rnd_n((uint32_t)su + 3); break;   /* often too small */
        default: du = su + 1 + rnd_n(16); break;
        }
        memset(d0, 0xA5, (du + 16) * sizeof(*d0));
        memset(d1, 0xA5, (du + 16) * sizeof(*d1));
        size_t r0 = list_build_ref(d0, du, src, su), r1 = sgpu_list_build(d1, du, src, su);
        zero += r0 == 0;
        if (r0 != r1 || memcmp(d0, d1, (du + 16) * sizeof(*d0))) {
            if (bad < 10)
                fprintf(stderr, "a: list %u: %zu units, dst_units %zu: ref %zu, new %zu\n", l, su, du, r0, r1);
            bad++;
        }
    }
    printf("a) sgpu_list_build: %u lists, %u with result 0 (dst too small), %u differences\n", lists, zero, bad);
    free(src);
    free(d0);
    free(d1);
    return bad != 0;
}

static int32_t rcoord(unsigned lim16)
{
    switch (rnd_n(8)) {
    case 0: return (int32_t)rnd_n(2 * (SGPU_TRI_VMAX - SGPU_TRI_VMIN)) + 2 * SGPU_TRI_VMIN;   /* also out of range */
    case 1: return (int32_t)rnd_n(SGPU_TRI_VMAX - SGPU_TRI_VMIN + 1) + SGPU_TRI_VMIN;
    case 2: return (int32_t)rnd_n(64) - 32;                         /* near 0 */
    case 3: return (int32_t)lim16 + (int32_t)rnd_n(64) - 32;        /* near the screen limit */
    default: return (int32_t)rnd_n(lim16 + 1600) - 800;            /* on and near the screen */
    }
}

static int part_b(unsigned tris)
{
    unsigned bad = 0, vis = 0;
    for (unsigned t = 0; t < tris; t++) {
        unsigned W = rnd_n(3) ? 1280 : 1 + rnd_n(100), H = rnd_n(3) ? 720 : 1 + rnd_n(100);
        int32_t v[3][2];
        for (int i = 0; i < 3; i++) {
            v[i][0] = rcoord(16 * W);
            v[i][1] = rcoord(16 * H);
        }
        if (rnd_n(20) == 0) {   /* area 0 */
            v[2][0] = v[0][0] + 2 * (v[1][0] - v[0][0]);
            v[2][1] = v[0][1] + 2 * (v[1][1] - v[0][1]);
        }
        if (rnd_n(20) == 0)     /* two equal vertices */
            v[2][0] = v[1][0], v[2][1] = v[1][1];
        struct sgpu_entry o[4];
        int a = sgpu_tri_setup(o, (const int32_t(*)[2])v, 1, 0xFF000000u, W, H);
        int b = sgpu_tri_setup_s(o, (const int32_t(*)[2])v, 1, 0xFF000000u, W, H);
        int c = sgpu_tri_visible((const int32_t(*)[2])v, W, H);
        vis += c;
        if ((a != 0) != c || (b != 0) != c) {
            if (bad < 10)
                fprintf(stderr, "b: (%d %d) (%d %d) (%d %d) %ux%u: setup %d, setup_s %d, visible %d\n", v[0][0],
                        v[0][1], v[1][0], v[1][1], v[2][0], v[2][1], W, H, a, b, c);
            bad++;
        }
    }
    printf("b) sgpu_tri_visible: %u triangles, %u visible, %u differences\n", tris, vis, bad);
    return bad != 0;
}

static void part_c(void)
{
    size_t cap = 60000;
    struct sgpu_entry *src = malloc(cap * sizeof(*src)), *dst = malloc((cap + 1) * sizeof(*dst));
    if (!src || !dst)
        return;
    static const struct { unsigned mode; const char *name; } m[] = {
        { 0x08, "orders in sequence" }, { 0x18, "runs of random orders" }, { 0x00, "random orders" } };
    for (unsigned k = 0; k < 3; k++) {
        size_t n = make_list(src, cap, cap - 8, m[k].mode & ~1u);
        for (size_t i = 0; i < n; i += sgpu_units(&src[i]))
            if (sgpu_op(&src[i]) == SGPU_OP_END)
                src[i].w[0] = SGPU_OP_RECT << 24 | (src[i].w[0] & SGPU_COORD_MASK);
        double t[2] = { 0, 0 };
        for (unsigned r = 0; r < 20; r++)
            for (unsigned f = 0; f < 2; f++) {
                double t0 = now_s();
                if (f)
                    sgpu_list_build(dst, cap + 1, src, n);
                else
                    list_build_ref(dst, cap + 1, src, n);
                t[f] += now_s() - t0;
            }
        printf("c) %zu units, %s: reference %.3f ms, sgpu_list_build %.3f ms\n", n, m[k].name, 1e3 * t[0] / 20,
               1e3 * t[1] / 20);
    }
    free(src);
    free(dst);
}

int main(int argc, char **argv)
{
    unsigned seed = 1, lists = 20000, tris = 2000000;
    int c;
    while ((c = getopt(argc, argv, "s:n:t:")) != -1) {
        switch (c) {
        case 's': seed = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'n': lists = (unsigned)strtoul(optarg, NULL, 0); break;
        case 't': tris = (unsigned)strtoul(optarg, NULL, 0); break;
        default:
            fprintf(stderr, "usage: %s [-s SEED] [-n LISTS] [-t TRIANGLES]\n", argv[0]);
            return 2;
        }
    }
    rs ^= (uint64_t)seed * 0xD1B54A32D192ED03ULL;
    int fail = part_a(lists);
    fail |= part_b(tris);
    part_c();
    printf("%s\n", fail ? "FAIL" : "PASS");
    return fail;
}
