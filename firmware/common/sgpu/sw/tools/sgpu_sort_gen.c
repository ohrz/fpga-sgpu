/*
 * File       : sgpu_sort_gen.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: Test data and host check of the hardware list sort
 *              (sgpu_list_sort, sgpu_core G_HW_SORT, doc/ARCHITECTURE.md
 *              section 7.7). The model is sgpu_list_sort_ref (sgpu_tri.c).
 *
 *              Usage:
 *                sgpu_sort_gen -c [-s SEED] [-n LISTS]
 *                  host check: random lists (all entry sizes, END, cuts by
 *                  len, y0 out of range, equal keys, orders that do or do not
 *                  decrease): sgpu_list_sort_ref gives the list of
 *                  sgpu_list_build of the kept entries, bit for bit, and the
 *                  counts are correct. Exit code 1 on an error.
 *                sgpu_sort_gen -v [-s SEED] [-n CASES] [-l LINES] OUT.hex
 *                  vectors of the unit test bench tb_sgpu_list_sort: for each
 *                  case 8 header words (0x534F5254, input units, len,
 *                  expected units, expected drops, expected passes, units
 *                  read, 0), the input units, the expected sorted list with
 *                  END. One 32-bit word in hex for each line. The file ends
 *                  with a header word 0.
 *                sgpu_sort_gen -v -x -H ENTRIES [-L LEN] [-m] [-s SEED] [-l LINES]
 *                              [-k VC_LINES] [-C CAPS] OUT.hex
 *                  one large case with indexed entries for tb_sgpu_list_sort
 *                  -gG_INDEX=true (lists above the old list buffer of 262144
 *                  units, N4): about ENTRIES entries, len LEN (default
 *                  0xFFFFFF), random orders (3 passes) or -m in sequence.
 *                sgpu_sort_gen -p IN.bin OUT_BASE
 *                  the sorted list IN.bin with each TRI as a PTRI
 *                  (sgpu_list_pack): OUT_BASE.bin and OUT_BASE.hex with END
 *                  (tb_sgpu_s03 -gG_PACK_TRI=true).
 *                sgpu_sort_gen -u [-m] [-s SEED] [-l LINES] IN.bin OUT_BASE
 *                  an unsorted copy of the sorted list IN.bin (with END):
 *                  a random order of the entries (-m: the order fields do not
 *                  decrease, the case of one pass; else a copy that needs 3
 *                  passes if the list has two entries with different orders);
 *                  entries with the same y0 and order keep their sequence.
 *                  The tool checks that sgpu_list_build and
 *                  sgpu_list_sort_ref of the copy give IN.bin again. Writes
 *                  OUT_BASE.bin and OUT_BASE.hex (with END), and
 *                  OUT_BASE_exp.hex: the result of sgpu_list_sort_ref with
 *                  LINES (default 8192), that is the sorted list of the
 *                  hardware. Prints the units and the passes.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgpu_list.h"
#include "sgpu_tri.h"

int cmp(const void *x, const void *y);

static uint64_t rs = 88172645463325252ull;

static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (uint32_t)(rs >> 11);
}

static unsigned rnd_n(unsigned n) { return n ? rnd() % n : 0; }

/* order modes of a random list */
enum { ORD_MONO, ORD_RAND, ORD_LOW, ORD_FEW, ORD_SAME, ORD_MONO_HI, ORD_MODES };

/* A random list of about ne entries into l (cap units). Returns the units (without a terminator).
 * Entries: RECT, TRAP with random S, Z, G flags, TRI with random Z, G flags, unknown ops (also
 * 0xFF as unit 0), random words; y0 < lines with a probability of 7/8, else any 13-bit value. */
static size_t rand_list(struct sgpu_entry *l, size_t cap, unsigned ne, unsigned lines, int omode)
{
    size_t n = 0;
    unsigned ord = rnd_n(4000);
    for (unsigned k = 0; k < ne; k++) {
        unsigned t = rnd_n(20), op;
        uint32_t fl = (rnd() & 0xFFu) << 16;
        if (t < 6)
            op = SGPU_OP_RECT, fl = rnd_n(4) ? 0 : fl;
        else if (t < 13)
            op = SGPU_OP_TRAP;
        else if (t < 17)
            op = SGPU_OP_TRI;
        else if (t < 18)
            op = 0xFFu;
        else
            op = 4u + rnd_n(0xFBu);   /* 0x04 .. 0xFE */
        unsigned y0 = rnd_n(8) ? rnd_n(lines) : rnd_n(SGPU_COORD_MASK + 1u);
        unsigned o;
        switch (omode) {
        case ORD_MONO:    ord += rnd_n(3); o = ord; break;   /* equal orders too */
        case ORD_MONO_HI: ord += rnd_n(300); o = ord; break;
        case ORD_RAND:    o = rnd() & 0xFFFFu; break;
        case ORD_LOW:     o = rnd_n(256); break;
        case ORD_FEW:     o = rnd_n(4) * 0x0101u; break;
        default:          o = 0x1234u; break;
        }
        struct sgpu_entry u0;
        for (int w = 0; w < 4; w++)
            u0.w[w] = rnd();
        u0.w[0] = op << 24 | fl | (rnd() & 0xE000u) | y0;
        u0.w[1] = (o & 0xFFFFu) << 16 | (rnd() & 0xFFFFu);
        unsigned nu = sgpu_units(&u0);
        if (n + nu > cap)
            break;
        l[n++] = u0;
        for (unsigned j = 1; j < nu; j++) {
            for (int w = 0; w < 4; w++)
                l[n].w[w] = rnd();
            if (rnd_n(8))
                l[n].w[0] = SGPU_OP_CONT << 24 | (l[n].w[0] & 0x00FFFFFFu);
            n++;
        }
    }
    return n;
}

/* the kept entries (sgpu_list_sort_ref rules) of src into f (no END); returns the units */
static size_t kept(struct sgpu_entry *f, const struct sgpu_entry *src, size_t len, unsigned lines)
{
    size_t i = 0, n = 0;
    while (i < len && sgpu_op(&src[i]) != SGPU_OP_END) {
        unsigned u = sgpu_units(&src[i]);
        if (i + u > len)
            break;
        if (sgpu_y0(&src[i]) < lines) {
            memcpy(&f[n], &src[i], u * sizeof(*f));
            n += u;
        }
        i += u;
    }
    return n;
}

/* A random test case: the list in l (cap units), the length in *len. Returns the units in l. */
static size_t rand_case(struct sgpu_entry *l, size_t cap, size_t *len, unsigned lines, unsigned big)
{
    unsigned sz = rnd_n(10), ne;
    if (sz == 0)
        ne = rnd_n(3);
    else if (sz < 6)
        ne = 1 + rnd_n(40);
    else if (sz < 9)
        ne = 40 + rnd_n(300);
    else
        ne = big ? 300 + rnd_n(big) : 1 + rnd_n(40);
    int omode = (int)rnd_n(ORD_MODES);
    if (rnd_n(3) == 0)
        omode = ORD_MONO;
    size_t n = rand_list(l, cap - 8, ne, lines, omode);
    unsigned term = rnd_n(6);
    if (term <= 1) {                      /* END and garbage after it, len larger */
        l[n++] = sgpu_end();
        if (rnd_n(2))
            l[n - 1].w[1] = rnd(), l[n - 1].w[2] = rnd(), l[n - 1].w[3] = rnd();
        unsigned g = rnd_n(6);
        for (unsigned k = 0; k < g; k++, n++)
            for (int w = 0; w < 4; w++)
                l[n].w[w] = rnd();
        *len = n + rnd_n(20);
    } else if (term == 2) {               /* len = the units, no END */
        *len = n;
    } else if (term == 3 && n > 0) {      /* len in the list: maybe in an entry */
        *len = rnd_n((unsigned)n + 1u);
    } else if (term == 4) {               /* END at the start */
        memmove(&l[1], &l[0], n * sizeof(*l));
        l[0] = sgpu_end();
        n++;
        *len = n;
    } else {
        l[n++] = sgpu_end();
        *len = rnd_n(2) ? n : 0x00FFFFFFu;   /* the maximum value of SORT_LEN */
    }
    if (*len > n && rnd_n(2) == 0)
        *len = n;
    return n;
}

static int check(unsigned lists)
{
    size_t cap = 40000;
    struct sgpu_entry *l = malloc(cap * sizeof(*l)), *a = malloc(cap * sizeof(*a)), *b = malloc(cap * sizeof(*b));
    struct sgpu_entry *f = malloc(cap * sizeof(*f));
    if (!l || !a || !b || !f)
        return 1;
    unsigned err = 0, p3 = 0, drops = 0, cuts = 0;
    unsigned long long units = 0;
    for (unsigned c = 0; c < lists; c++) {
        unsigned lines = rnd_n(4) == 0 ? 1 + rnd_n(8192) : (rnd_n(2) ? 24 : 720);
        size_t len, n = rand_case(l, cap, &len, lines, 4000);
        size_t lim = len < n ? len : n;
        struct sgpu_sort_info in;
        size_t ua = sgpu_list_sort_ref(a, cap, l, len, lines, &in);
        size_t nk = kept(f, l, lim, lines);
        size_t ub = sgpu_list_build(b, cap, f, nk);
        /* counts: the kept units, the units read, the drops */
        size_t i = 0, d = 0;
        while (i < lim && sgpu_op(&l[i]) != SGPU_OP_END) {
            unsigned u = sgpu_units(&l[i]);
            if (i + u > lim) {
                d++;
                cuts++;
                break;
            }
            d += sgpu_y0(&l[i]) >= lines;
            i += u;
        }
        /* orders of the kept entries do not decrease: one pass */
        unsigned mono = 1, last = 0;
        for (size_t k = 0; k < nk; k += sgpu_units(&f[k])) {
            if (k > 0 && sgpu_order(&f[k]) < last)
                mono = 0;
            last = sgpu_order(&f[k]);
        }
        if (ua != ub || ua != nk + 1 || memcmp(a, b, ua * sizeof(*a)) || in.units != nk || in.read != i ||
            in.dropped != d || in.passes != (mono ? 1u : 3u)) {
            if (err < 10)
                fprintf(stderr, "list %u: sort_ref %zu units, list_build %zu units, kept %zu, read %u/%zu, "
                        "dropped %u/%zu, passes %u (mono %u)\n", c, ua, ub, nk, in.read, i, in.dropped, d,
                        in.passes, mono);
            err++;
        }
        p3 += in.passes == 3;
        drops += in.dropped;
        units += nk;
    }
    printf("sgpu_sort_gen -c: %u lists, %llu units, %u with 3 passes, %u dropped entries (%u cut by len): "
           "%u errors\n", lists, units, p3, drops, cuts, err);
    free(l);
    free(a);
    free(b);
    free(f);
    return err ? 1 : 0;
}


/* ------------------------------------------------------------ indexed entries (-x) --
 * The list sort with G_HW_INDEX (doc/ARCHITECTURE.md section 7.9): random vertex
 * buffers (8 banks, 8-byte and 16-byte records, banks off, limits), ITRI and IPOLY with valid and invalid
 * references, mesh-like index sequences, bank changes, invalid n and flags, mixed with the direct entries of
 * rand_list. */
#define IX_MAXREC 1200u    /* records of a bank */
#define IX_HUGEREC 65535u  /* records of the huge bank (indices above the cache size) */

struct ixc {
    uint32_t *w;          /* the words of all banks */
    size_t nw;
    unsigned off[SGPU_VB_BANKS], nrec[SGPU_VB_BANKS];
    struct sgpu_vbank vb[SGPU_VB_BANKS];
    unsigned caps;
    unsigned vc_lines;             /* lines of the vertex cache model */
    unsigned cur[SGPU_VB_BANKS];   /* index cursor of each bank (mesh-like sequences) */
};

/* huge: one bank can have up to IX_HUGEREC records */
static void ix_banks(struct ixc *c, unsigned lines, unsigned big, int huge)
{
    c->nw = 0;
    unsigned hk = huge && rnd_n(3) == 0 ? rnd_n(SGPU_VB_BANKS) : SGPU_VB_BANKS;
    for (unsigned k = 0; k < SGPU_VB_BANKS; k++) {
        unsigned on = rnd_n(5) != 0, rec8 = rnd_n(3) == 0;
        unsigned lim = on ? 1u + rnd_n(rnd_n(4) ? 48u : (big ? IX_MAXREC - 8u : 300u)) : 0u;
        if (k == hk)
            lim = 2048u + rnd_n(IX_HUGEREC - 2048u + 1u), rec8 = 1;
        unsigned nrec = (lim + 3u) / 4u * 4u + rnd_n(8);   /* whole lines; records after the limit: invalid */
        c->nw = (c->nw + 15u) & ~(size_t)15u;              /* 64-byte aligned (VB_BASE) */
        c->off[k] = (unsigned)c->nw;
        c->nrec[k] = nrec;
        for (unsigned r = 0; r < nrec; r++) {
            uint32_t x = (uint32_t)(int32_t)(rnd_n(16u * 120u) - 16 * 20), y = (uint32_t)(int32_t)(rnd_n(16u * (lines + 40u)) - 16 * 20);
            if (rnd_n(40) == 0)
                x = rnd();
            if (rnd_n(60) == 0)
                x = 0x80000000u;
            c->w[c->nw++] = x;
            c->w[c->nw++] = y;
            if (!rec8) {
                c->w[c->nw++] = rnd();
                c->w[c->nw++] = rnd();
            }
        }
        c->vb[k].limit = lim;
        c->vb[k].rec8 = (int)rec8;
        c->vb[k].type = on && rnd_n(24) == 0 ? 1u + rnd_n(31) : 0u;   /* a reserved record type: no valid record */
        c->cur[k] = rnd_n(lim + 1u);
    }
    for (unsigned k = 0; k < SGPU_VB_BANKS; k++)
        c->vb[k].rec = c->w + c->off[k];
}

/* an index of bank b: mostly near the cursor (mesh), sometimes random, sometimes invalid */
static unsigned ix_idx(struct ixc *c, unsigned b)
{
    unsigned lim = c->vb[b].limit, t = rnd_n(40);
    if (t == 0)
        return rnd() & 0xFFFFu;                          /* random (mostly invalid) */
    if (t == 1)
        return lim + rnd_n(3);                           /* just after the limit */
    if (t == 2 && lim)
        return lim - 1u;                                 /* the last record */
    if (!lim)
        return rnd_n(4);
    if (t < 8)
        return rnd_n(lim);
    unsigned i = c->cur[b] + rnd_n(5);
    c->cur[b] = (c->cur[b] + rnd_n(3)) % lim;
    return i % lim;
}

static unsigned ix_bank(struct ixc *c, unsigned last)
{
    if (rnd_n(6))
        return last;
    unsigned b = rnd_n(SGPU_VB_BANKS);
    for (int t = 0; t < 4 && !c->vb[b].limit; t++)
        b = rnd_n(SGPU_VB_BANKS);
    return b;
}

/* A random list with indexed entries (about ne entries, at most cap units). */
static size_t ix_list(struct sgpu_entry *l, size_t cap, unsigned ne, unsigned lines, int omode, struct ixc *c)
{
    size_t n = 0;
    unsigned ord = rnd_n(4000), bank = rnd_n(SGPU_VB_BANKS);
    for (unsigned k = 0; k < ne; k++) {
        unsigned t = rnd_n(20);
        unsigned y0 = rnd_n(8) ? rnd_n(lines) : rnd_n(SGPU_COORD_MASK + 1u);
        unsigned o;
        switch (omode) {
        case ORD_MONO:    ord += rnd_n(3); o = ord; break;
        case ORD_MONO_HI: ord += rnd_n(300); o = ord; break;
        case ORD_RAND:    o = rnd() & 0xFFFFu; break;
        case ORD_LOW:     o = rnd_n(256); break;
        case ORD_FEW:     o = rnd_n(4) * 0x0101u; break;
        default:          o = 0x1234u; break;
        }
        o &= 0xFFFFu;
        bank = ix_bank(c, bank);
        if (t < 8) {          /* ITRI */
            uint32_t fl = 0;
            unsigned r = rnd_n(10);
            if (r < 2)
                fl = SGPU_F_Z | SGPU_F_ZW;
            else if (r < 3)
                fl = SGPU_F_Z;
            else if (r < 4)
                fl = SGPU_F_G;
            else if (r < 5)
                fl = SGPU_F_Z | SGPU_F_G | SGPU_F_ZW;
            else if (r < 6)
                fl = (rnd() & 0xFFu) << 16;              /* any flags (copied, S and reserved bits) */
            if (rnd_n(3) == 0)
                fl |= SGPU_F_CULL;
            if (rnd_n(4) == 0)
                fl |= SGPU_F_R;                           /* raster unit */
            if (n + 1 + !!(fl & SGPU_F_R) > cap)
                break;
            l[n++] = sgpu_itri(y0, o, rnd(), fl, bank, ix_idx(c, bank), ix_idx(c, bank), ix_idx(c, bank));
            if (fl & SGPU_F_R) {
                /* random raster fields; word 2 bits 23:0 go into the Z unit (with Z), word 3 and the other bits are not used */
                struct sgpu_entry ru = sgpu_cont(rnd() & 0x00FFFFFFu, rnd(), rnd(), rnd());
                if (rnd_n(2) == 0)
                    ru.w[1] &= ~SGPU_RASTER_SC_EN;
                l[n++] = ru;
            }
        } else if (t < 13) {  /* IPOLY */
            unsigned nv = 4 + rnd_n(5);
            uint32_t fl = 0;
            unsigned r = rnd_n(20);
            if (r < 4)
                fl = SGPU_F_Z;
            else if (r < 7)
                fl = SGPU_F_Z | SGPU_F_ZW;
            else if (r < 8)
                fl = (rnd() & 0xFFu) << 16;              /* other flags: 1 unit */
            if (rnd_n(25) == 0)
                nv = rnd_n(16);                           /* n out of the range: 1 unit */
            uint16_t idx[8];
            for (unsigned i = 0; i < 8; i++)
                idx[i] = (uint16_t)ix_idx(c, bank);
            if (n + 3 > cap)
                break;
            struct sgpu_entry e[3];
            sgpu_ipoly(e, y0, o, rnd(), fl, bank, idx, nv, rnd(), rnd(), rnd());
            if (fl & ~(SGPU_F_Z | SGPU_F_ZW))
                e[2] = sgpu_cont(0, rnd(), rnd(), rnd());
            if (rnd_n(4) == 0)
                e[0].w[1] |= rnd() & 0xE000u;             /* bits 15:13 of word 1 are not n */
            if (rnd_n(4) == 0)
                e[1].w[3] |= rnd() & 0xFFFF0000u;         /* not used */
            if (rnd_n(4) == 0)
                e[1].w[0] |= rnd() & 0x00FF0000u;         /* not used */
            unsigned nu = sgpu_ix_units(e, c->caps);
            /* the units of the CPU (2 or 3) stay in the list also if the hardware takes 1 */
            unsigned nw = (fl & SGPU_F_Z) ? 3u : 2u;
            (void)nu;
            for (unsigned u = 0; u < nw; u++)
                l[n++] = e[u];
        } else {              /* a direct entry (rand_list: also POLY, ITRI and IPOLY with random words) */
            size_t m = rand_list(&l[n], cap - n, 1, lines, omode);
            if (!m)
                break;
            l[n].w[1] = (l[n].w[1] & 0xFFFFu) | o << 16;
            /* rand_list sizes the entry with sgpu_units: make the hardware size (sgpu_ix_units) */
            unsigned hu = sgpu_ix_units(&l[n], c->caps);
            if (hu > m) {
                if (n + hu > cap)
                    break;
                for (unsigned u = (unsigned)m; u < hu; u++)
                    l[n + u] = sgpu_cont(rnd(), rnd(), rnd(), rnd());
                m = hu;
            }
            n += m;
        }
    }
    return n;
}

static size_t ix_case(struct sgpu_entry *l, size_t cap, size_t *len, unsigned lines, unsigned big, int huge,
                      struct ixc *c)
{
    unsigned sz = rnd_n(10), ne;
    if (sz == 0)
        ne = rnd_n(3);
    else if (sz < 6)
        ne = 1 + rnd_n(40);
    else if (sz < 9)
        ne = 40 + rnd_n(300);
    else
        ne = big ? 300 + rnd_n(big) : 1 + rnd_n(40);
    int omode = (int)rnd_n(ORD_MODES);
    if (rnd_n(3) == 0)
        omode = ORD_MONO;
    ix_banks(c, lines, big, huge);
    size_t n = ix_list(l, cap - 8, ne, lines, omode, c);
    unsigned term = rnd_n(6);
    if (term <= 1) {
        l[n++] = sgpu_end();
        *len = n + rnd_n(20);
    } else if (term == 2) {
        *len = n;
    } else if (term == 3 && n > 0) {
        *len = rnd_n((unsigned)n + 1u);
    } else {
        l[n++] = sgpu_end();
        *len = rnd_n(2) ? n : 0x00FFFFFFu;
    }
    return n;
}

/* the direct entry of an indexed entry, built with the list builders (not sgpu_ix_expand) */
static unsigned ix_direct(struct sgpu_entry *out, const struct sgpu_entry *e, const struct ixc *c, unsigned *err)
{
    unsigned op = sgpu_op(e), b = sgpu_ix_bank(e);
    uint32_t f = sgpu_flags(e);
    const struct sgpu_vbank *k = &c->vb[b];
    if (op == SGPU_OP_ITRI || (op == SGPU_OP_IPOLY && (c->caps & SGPU_CAPS_HW_POLY))) {
        unsigned nv = op == SGPU_OP_ITRI ? 3u : sgpu_poly_n(e);
        int ok = op == SGPU_OP_ITRI || sgpu_ix_units(e, c->caps) > 1u;
        int zc = op == SGPU_OP_ITRI && (f & (SGPU_F_Z | SGPU_F_G));
        int32_t v[8][2];
        uint32_t z[8], rgb[8];
        for (unsigned i = 0; ok && i < nv; i++) {
            unsigned ix = sgpu_ix_index(e, i);
            if (ix < k->limit && !k->type && !(zc && k->rec8)) {
                const uint32_t *p = k->rec + ix * (k->rec8 ? 2u : 4u);
                v[i][0] = (int32_t)p[0], v[i][1] = (int32_t)p[1];
                z[i] = k->rec8 ? 0 : p[2];
                rgb[i] = k->rec8 ? 0 : p[3];
            } else {
                v[i][0] = v[i][1] = INT32_MIN;
                z[i] = rgb[i] = 0;
                (*err)++;
            }
        }
        if (op == SGPU_OP_ITRI && (c->caps & SGPU_CAPS_PACK_TRI)) {
            /* the PTRI, written out as in the format of sgpu_list.h (not with sgpu_tri_pack) */
            unsigned long long q[6];
            for (unsigned i = 0; i < 6; i++) {
                int64_t s = v[i / 2][i % 2];
                q[i] = (unsigned long long)(s >= -65536 && s <= 131071 ? s : -131072) & 0x3FFFFull;
            }
            int g = !!(f & SGPU_F_G), r = !!(f & SGPU_F_R), n = 0;
            uint32_t col = g ? (e->w[2] & 0xFF000000u) + (rgb[0] & 0xFFFFFFu) : e->w[2];
            uint32_t c1 = g ? rgb[1] & 0xFFFFFFu : 0;
            memset(out, 0, 4 * sizeof(*out));
            out[n].w[0] = 0x07000000u + f + sgpu_y0(e), out[n].w[1] = sgpu_order(e) * 65536u, out[n].w[2] = col;
            out[n++].w[3] = (uint32_t)(q[0] + (q[1] % 16384u) * 262144u);
            if (r) {
                out[n].w[0] = 0xFF000000u | e[1].w[0], out[n].w[1] = e[1].w[2] % 16777216u, out[n].w[2] = col;
                out[n++].w[3] = e[1].w[1];
            }
            out[n].w[0] = (uint32_t)(0xFF000000u + q[2] + q[1] / 16384u * 262144u);
            out[n].w[1] = (uint32_t)(q[3] + (c1 % 16384u) * 262144u);
            out[n].w[2] = (uint32_t)(q[4] + (c1 / 16384u) * 262144u);
            out[n++].w[3] = (uint32_t)q[5];
            if (f & (SGPU_F_Z | SGPU_F_G))
                out[n].w[0] = 0xFF000000u + (rgb[2] & 0xFFFFFFu), out[n].w[1] = z[0], out[n].w[2] = z[1], out[n++].w[3] = z[2];
            return (unsigned)n;
        }
        if (op == SGPU_OP_ITRI) {
            sgpu_tri(out, sgpu_y0(e), sgpu_order(e), e->w[2], f & ~SGPU_F_R, (const int32_t(*)[2])v);
            if (f & SGPU_F_R) {
                out[0].w[3] = e[1].w[1];
                out[1].w[0] |= e[1].w[0] & 0x00FFFFFFu;
            }
            unsigned n = 3;
            if (f & SGPU_F_Z) {
                out[n++] = sgpu_plane(z[0], z[1], z[2]);
                if (f & SGPU_F_R)
                    out[3].w[0] |= e[1].w[2] & 0x00FFFFFFu;   /* the offset field of the raster unit */
            }
            if (f & SGPU_F_G)
                for (unsigned ch = 0; ch < 3; ch++)
                    out[n++] = sgpu_plane((rgb[0] >> (16 - 8 * ch)) & 255u, (rgb[1] >> (16 - 8 * ch)) & 255u,
                                          (rgb[2] >> (16 - 8 * ch)) & 255u);
            return n;
        }
        if (!ok) {
            struct sgpu_entry u0 = { { SGPU_OP_POLY << 24 | f | sgpu_y0(e), sgpu_order(e) << 16 | sgpu_poly_n(e),
                                       e->w[2], 0 } };
            out[0] = u0;
            return 1;
        }
        if (f)
            return sgpu_poly_z(out, sgpu_y0(e), sgpu_order(e), e->w[2], f, (const int32_t(*)[2])v, nv, e[2].w[1],
                               e[2].w[2], e[2].w[3]);
        return sgpu_poly(out, sgpu_y0(e), sgpu_order(e), e->w[2], (const int32_t(*)[2])v, nv);
    }
    unsigned n = sgpu_ix_units(e, c->caps);
    memcpy(out, e, n * sizeof(*e));
    return n;
}

/* an independent model of the vertex cache over the kept entries in the sequence of the last pass */
static unsigned ix_miss_model(const struct sgpu_entry *src, size_t read, unsigned lines, const struct ixc *c, int mono,
                              unsigned *in)
{
    size_t ne = 0, cap = read + 1;
    size_t *pos = malloc(cap * sizeof(*pos));
    uint64_t *key = malloc(cap * sizeof(*key));
    for (size_t i = 0; i < read; i += sgpu_ix_units(&src[i], c->caps))
        if (sgpu_y0(&src[i]) < lines) {
            key[ne] = (mono ? 0 : (uint64_t)sgpu_order(&src[i]) << 32) | ne;
            pos[ne++] = i;
        }
    qsort(key, ne, sizeof(*key), cmp);   /* stable: the entry number is in the low bits */
    unsigned L = c->vc_lines;
    uint32_t *tag = malloc(L * sizeof(*tag));
    memset(tag, 0xFF, L * sizeof(*tag));
    unsigned miss = 0;
    *in = 0;
    for (size_t j = 0; j < ne; j++) {
        const struct sgpu_entry *e = &src[pos[(uint32_t)key[j]]];
        unsigned op = sgpu_op(e), nv = 0, b = sgpu_ix_bank(e);
        if (op == SGPU_OP_ITRI)
            nv = 3;
        else if (op == SGPU_OP_IPOLY && (c->caps & SGPU_CAPS_HW_POLY))
            nv = sgpu_ix_units(e, c->caps) > 1u ? sgpu_poly_n(e) : 0u;
        else
            continue;
        (*in)++;
        int zc = op == SGPU_OP_ITRI && (sgpu_flags(e) & (SGPU_F_Z | SGPU_F_G));
        for (unsigned i = 0; i < nv; i++) {
            unsigned ix = sgpu_ix_index(e, i);
            if (ix >= c->vb[b].limit || c->vb[b].type || (zc && c->vb[b].rec8))
                continue;
            unsigned slot = (ix / 4u + b * (L / 8u)) % L;
            uint32_t t = b << 16 | ix / 4u;
            miss += tag[slot] != t;
            tag[slot] = t;
        }
    }
    free(pos);
    free(key);
    free(tag);
    return miss;
}

/* cos (s = 0) or sin (s = 1) of a for the test polygons (no libm: the Makefile links without -lm) */
static double cs_(double a, int s)
{
    if (s)
        a -= 1.5707963267948966;
    while (a > 3.141592653589793)
        a -= 6.283185307179586;
    while (a < -3.141592653589793)
        a += 6.283185307179586;
    double t = 1, r = 1, q = a * a;
    for (int k = 1; k < 14; k++) {
        t *= -q / ((2 * k - 1) * (2 * k));
        r += t;
    }
    return r;
}

static int check_ix(unsigned lists)
{
    size_t cap = 40000;
    struct sgpu_entry *l = malloc(cap * sizeof(*l)), *a = malloc(8 * cap * sizeof(*a)), *b = malloc(8 * cap * sizeof(*b));
    struct sgpu_entry *d = malloc(8 * cap * sizeof(*d));
    struct ixc c;
    c.w = malloc(((SGPU_VB_BANKS - 1) * (IX_MAXREC + 24) + IX_HUGEREC + 24) * 4 * sizeof(uint32_t));
    if (!l || !a || !b || !d || !c.w)
        return 1;
    unsigned err = 0, p3 = 0, rt = 0, pk = 0;
    unsigned long long units = 0, xin = 0, xmiss = 0, xerr = 0;
    for (unsigned k = 0; k < lists; k++) {
        unsigned lines = rnd_n(4) == 0 ? 1 + rnd_n(1024) : (rnd_n(2) ? 24 : 720);
        unsigned cr = rnd_n(8);
        c.caps = cr < 5 ? SGPU_CAPS_ALL : cr < 7 ? (SGPU_CAPS_ALL & ~SGPU_CAPS_POLY_Z) : (SGPU_CAPS_ALL & ~(SGPU_CAPS_POLY_Z | SGPU_CAPS_HW_POLY));
        if (rnd_n(2))
            c.caps |= SGPU_CAPS_PACK_TRI;
        static const unsigned vcl[4] = { 8, 16, 64, SGPU_VC_LINES };
        c.vc_lines = vcl[rnd_n(4)];
        size_t len, n = ix_case(l, cap, &len, lines, 3000, 1, &c);
        size_t lim = len < n ? len : n;
        struct sgpu_sort_info ia, ib;
        struct sgpu_ix_info xa;
        size_t ua = sgpu_list_sort_ix_ref(a, 8 * cap, l, len, lines, c.vb, c.caps, c.vc_lines, &ia, &xa);
        /* the direct list: each entry before END or the cut as its direct entry */
        size_t i = 0, nd = 0, cut = 0;
        unsigned derr = 0;
        while (i < lim && sgpu_op(&l[i]) != SGPU_OP_END) {
            unsigned u = sgpu_ix_units(&l[i], c.caps);
            if (i + u > lim) {
                cut = 1;
                break;
            }
            unsigned e0 = derr;
            nd += ix_direct(&d[nd], &l[i], &c, &derr);
            if (sgpu_y0(&l[i]) >= lines)
                derr = e0;   /* dropped: no expansion */
            i += u;
        }
        d[nd++] = sgpu_end();
        size_t ub = sgpu_list_sort_ix_ref(b, 8 * cap, d, nd, lines, c.vb, c.caps, 0, &ib, NULL);
        unsigned in_m, miss = ix_miss_model(l, i, lines, &c, ia.passes == 1, &in_m);
        int bad = !ua || ua != ub || memcmp(a, b, ua * sizeof(*a)) || ia.units != ib.units || ia.read != i ||
                  ia.dropped != ib.dropped + cut || ia.passes != ib.passes || xa.err != derr || xa.miss != miss ||
                  xa.in != in_m;
        if (!bad && (c.caps & ~SGPU_CAPS_PACK_TRI) == SGPU_CAPS_ALL) {   /* the full option set: also sgpu_list_sort_ref of the direct list */
            size_t uc = sgpu_list_sort_ref(b, 8 * cap, d, nd, lines, &ib);
            bad = uc != ua || memcmp(a, b, ua * sizeof(*a));
        }
        if (bad) {
            if (err < 10)
                fprintf(stderr, "ix list %u (caps %x, lines %u): units %zu/%zu, read %u/%zu, dropped %u/%u+%zu, passes %u/%u, "
                        "err %u/%u, miss %u/%u, in %u/%u\n", k, c.caps, lines, ua, ub, ia.read, i, ia.dropped, ib.dropped, cut,
                        ia.passes, ib.passes, xa.err, derr, xa.miss, miss, xa.in, in_m);
            err++;
        }
        pk += !!(c.caps & SGPU_CAPS_PACK_TRI);
        if (!bad && c.caps == (SGPU_CAPS_ALL | SGPU_CAPS_PACK_TRI)) {
            /* the packed form of the list without the option (sgpu_list_pack, units of sgpu_units, thus only with the POLY
             * options) gives the packed form of this list */
            size_t un = sgpu_list_sort_ix_ref(b, 8 * cap, l, len, lines, c.vb, c.caps & ~SGPU_CAPS_PACK_TRI, 0, &ib, NULL);
            size_t ud = sgpu_list_pack(d, b, un);
            size_t ue = sgpu_list_pack(b, a, ua);
            if (ud != ue || memcmp(d, b, ue * sizeof(*b))) {
                fprintf(stderr, "ix list %u: the packed lists differ (%zu, %zu units)\n", k, ud, ue);
                err++;
            }
        }
        p3 += ia.passes == 3;
        units += ia.units;
        xin += xa.in, xmiss += xa.miss, xerr += xa.err;
    }
    /* round trip: TRI and POLY entries -> sgpu_ix_entry -> expansion = the entry */
    for (unsigned k = 0; k < 20000; k++) {
        static uint32_t w[8 * 4];
        int32_t v[8][2];
        struct sgpu_entry e[8], x[3], y[8];
        unsigned nv = rnd_n(2) ? 3u : 4u + rnd_n(5), bank = rnd_n(8);
        uint32_t f = 0;
        uint16_t idx[8];
        struct sgpu_vbank vb[SGPU_VB_BANKS];
        memset(vb, 0, sizeof vb);
        for (unsigned j = 0; j < nv; j++) {
            v[j][0] = (int32_t)rnd(), v[j][1] = (int32_t)rnd();
            w[4 * j] = (uint32_t)v[j][0], w[4 * j + 1] = (uint32_t)v[j][1], w[4 * j + 2] = rnd(), w[4 * j + 3] = rnd() & 0xFFFFFFu;
            idx[j] = (uint16_t)j;
        }
        vb[bank].rec = w, vb[bank].limit = nv;
        unsigned ne;
        if (nv == 3) {
            f = (rnd() & 0x1Fu) << 16 & (SGPU_F_Z | SGPU_F_G | SGPU_F_ZW | SGPU_F_CULL);
            uint32_t z[3] = { w[2], w[6], w[10] }, c3[3] = { w[3], w[7], w[11] };
            ne = sgpu_tri_entry_zg(e, (const int32_t(*)[2])v, rnd() & 0xFFFFu, rnd(), f, z, c3);
        } else {
            f = rnd_n(2) && nv <= 7 ? SGPU_F_Z | (rnd_n(2) ? SGPU_F_ZW : 0) : 0;
            ne = f ? sgpu_poly_z(e, rnd_n(720), rnd() & 0xFFFFu, rnd(), f, (const int32_t(*)[2])v, nv, rnd(), rnd(), rnd())
                   : sgpu_poly(e, rnd_n(720), rnd() & 0xFFFFu, rnd(), (const int32_t(*)[2])v, nv);
        }
        unsigned nx = sgpu_ix_entry(x, e, bank, idx), e0 = 0;
        unsigned ny = nx ? sgpu_ix_expand(y, x, vb, SGPU_CAPS_ALL, &e0) : 0;
        if (!nx || ny != ne || memcmp(y, e, ne * sizeof(*e)) || e0) {
            if (err < 10)
                fprintf(stderr, "round trip %u: n %u, units %u/%u, err %u\n", k, nv, ny, ne, e0);
            err++;
        }
        rt++;
    }
    /* packed triangles: TRI -> sgpu_tri_pack -> sgpu_tri_unpack: the same result of the setup (with SGPU_F_G without the
     * color bits 23:0 of word 2, which are not used), also for vertices at and outside the limits and raster fields */
    unsigned ptv = 0;
    for (unsigned k = 0; k < 200000; k++) {
        int32_t v[3][2];
        uint32_t z[3], c3[3], f = (rnd() & 0xFFu) << 16;
        unsigned m = rnd_n(8);
        for (unsigned i = 0; i < 3; i++) {
            for (unsigned j = 0; j < 2; j++) {
                v[i][j] = m == 0 ? (int32_t)(rnd() ^ rnd() << 12)
                          : m == 1 ? (rnd_n(2) ? SGPU_TRI_VMIN : SGPU_TRI_VMAX) + (int32_t)rnd_n(5) - 2
                                   : (int32_t)rnd_n(m < 5 ? 1400 * 16 : 200 * 16) - 800;
                if (m == 2 && rnd_n(20) == 0)
                    v[i][j] = INT32_MIN;
            }
            z[i] = rnd() << 11 ^ rnd(), c3[i] = rnd() & 0xFFFFFFu;
        }
        struct sgpu_entry e[SGPU_TRI_MAX_UNITS], p[SGPU_PTRI_MAX_UNITS], u[SGPU_TRI_MAX_UNITS];
        struct sgpu_entry h[2][SGPU_TRI_ZG_MAX_UNITS];
        unsigned n = sgpu_tri_entry_zg(e, (const int32_t(*)[2])v, rnd() & 0xFFFFu, rnd() << 11 ^ rnd(), f, z, c3);
        if (rnd_n(3) == 0) {
            e[0].w[3] = rnd() & 0x7FFFFFFu;
            e[1].w[0] |= rnd() & SGPU_RASTER_CONT;
            if (f & SGPU_F_Z)
                e[3].w[0] |= rnd() & 0xFFFFFFu;
        }
        unsigned np = sgpu_tri_pack(p, e), nu = sgpu_tri_unpack(u, p);
        int a0 = sgpu_tri_hw(h[0], e, SGPU_CAPS_ALL, 1280, 720), a1 = sgpu_tri_hw(h[1], u, SGPU_CAPS_ALL, 1280, 720);
        if (f & SGPU_F_G)
            for (unsigned q = 0; q < 2; q++)
                h[q][0].w[2] &= 0xFF000000u;
        if (np != sgpu_units(p) || np > n || nu != n || a0 != a1 || (a0 > 0 && memcmp(h[0], h[1], (size_t)a0 * sizeof(*e)))) {
            if (err < 10)
                fprintf(stderr, "packed triangle %u: units %u/%u/%u, setup %d/%d\n", k, n, np, nu, a0, a1);
            err++;
        }
        ptv += a0 > 0;
    }
    printf("sgpu_sort_gen -c -x: 200000 packed triangles, %u with pixels\n", ptv);
    /* sgpu_ix_convert: the entries of a polygon (setup functions of sgpu_tri.h) -> indexed entries -> expansion
     * = the entries; vertices with equal x and y, vertices in two banks, record 65535 */
    unsigned cv = 0, cvx = 0;
    for (unsigned k = 0; k < 20000; k++) {
        static uint32_t w[SGPU_VB_BANKS][64 * 4];
        int32_t v[12][2];
        uint32_t gi[12], z[12], c3[12];
        struct sgpu_entry e[64], x[64], y[8];
        struct sgpu_vbank vb[SGPU_VB_BANKS];
        unsigned nv = rnd_n(2) ? 3u : 4u + rnd_n(9), b0 = rnd_n(8), mix = rnd_n(4) == 0;
        memset(vb, 0, sizeof vb);
        for (unsigned b = 0; b < SGPU_VB_BANKS; b++)
            vb[b].rec = w[b], vb[b].limit = 64;
        double cx = 64 + rnd_n(900), cy = 32 + rnd_n(600), r = 4 + rnd_n(200), a0 = rnd_n(1000) / 159.0;
        for (unsigned j = 0; j < nv; j++) {   /* a convex polygon (or a triangle), sometimes a repeated vertex */
            double a = a0 + 6.2831853 * j / nv;
            v[j][0] = (int32_t)(16 * (cx + r * cs_(a, 0))) + (int32_t)rnd_n(16);
            v[j][1] = (int32_t)(16 * (cy + r * cs_(a, 1))) + (int32_t)rnd_n(16);
            if (j && rnd_n(16) == 0)
                v[j][0] = v[j - 1][0], v[j][1] = v[j - 1][1];
            unsigned b = mix && rnd_n(3) == 0 ? (b0 + 1) % 8 : b0, ri = rnd_n(64);
            gi[j] = rnd_n(40) == 0 ? (b << 16 | 0xFFFFu) : (b << 16 | ri);
            z[j] = rnd(), c3[j] = rnd() & 0xFFFFFFu;
            for (unsigned m = 0; m < j; m++)   /* a record of an earlier vertex: the same vertex, else none */
                if (gi[m] == gi[j] && (v[m][0] != v[j][0] || v[m][1] != v[j][1] || z[m] != z[j] || c3[m] != c3[j]))
                    gi[j] = b << 16 | 0xFFFFu;
            if ((gi[j] & 0xFFFFu) != 0xFFFFu) {
                uint32_t *q = &w[b][4 * ri];
                q[0] = (uint32_t)v[j][0], q[1] = (uint32_t)v[j][1], q[2] = z[j], q[3] = c3[j];
            }
        }
        int ne;
        if (nv == 3) {
            uint32_t f = (rnd() & 0x1Fu) << 16 & (SGPU_F_Z | SGPU_F_G | SGPU_F_ZW);
            ne = sgpu_tri_visible((const int32_t(*)[2])v, 1280, 720)
                     ? (int)sgpu_tri_entry_zg(e, (const int32_t(*)[2])v, rnd() & 0xFFFFu, rnd(), f, z, c3) : 0;
        } else {
            ne = sgpu_poly_entries(e, (const int32_t(*)[2])v, nv, rnd() & 0xFFFFu, rnd(), 1280, 720);
        }
        if (ne <= 0)
            continue;
        memcpy(x, e, (size_t)ne * sizeof(*e));
        size_t nx = sgpu_ix_convert(x, (size_t)ne, (const int32_t(*)[2])v, gi, nv), ny = 0;
        int bad = nx > (size_t)ne;
        for (size_t i = 0; i < nx && !bad;) {
            unsigned e0 = 0, u = sgpu_ix_units(&x[i], SGPU_CAPS_ALL);
            unsigned q = sgpu_ix_expand(y, &x[i], vb, SGPU_CAPS_ALL, &e0);
            cvx += sgpu_op(&x[i]) == SGPU_OP_ITRI || sgpu_op(&x[i]) == SGPU_OP_IPOLY;
            bad = e0 || ny + q > (size_t)ne || memcmp(y, &e[ny], q * sizeof(*e));
            ny += q, i += u;
        }
        if (bad || ny != (size_t)ne) {
            if (err < 10)
                fprintf(stderr, "convert %u: n %u, units %d -> %zu -> %zu\n", k, nv, ne, nx, ny);
            err++;
        }
        cv++;
    }
    printf("sgpu_sort_gen -c -x: %u lists with G_PACK_TRI\n", pk);
    printf("sgpu_sort_gen -c -x: %u lists, %llu expanded units, %u with 3 passes, %llu indexed entries, %llu line fills, "
           "%llu invalid references, %u round trips, %u converted polygons (%u indexed entries): %u errors\n", lists, units, p3, xin, xmiss, xerr, rt, cv, cvx, err);
    free(l), free(a), free(b), free(d), free(c.w);
    return err ? 1 : 0;
}

static void put(FILE *fo, uint32_t v) { fprintf(fo, "%08x\n", v); }

/* Vectors of tb_sgpu_list_sort -gG_INDEX=true: for each case 16 header words (0x49445853, input units, len,
 * expected units, drops, passes, units read, compact units, IDX_IN, IDX_MISS, IDX_ERR, cache lines, VB words,
 * caps, 0, 0), 8 x 3 bank words (word offset in the VB area, limit, VB_BASE bits 5:0: rec8 | record type << 1),
 * the VB words, the input units, the expected sorted list with END. */
static void put_ix_case(FILE *fo, const struct ixc *c, const struct sgpu_entry *l, size_t n, size_t len,
                        const struct sgpu_entry *a, size_t ua, const struct sgpu_sort_info *in,
                        const struct sgpu_ix_info *xi, unsigned lines, unsigned vcl, unsigned caps)
{
    /* compact units of the kept entries (tmp) */
    unsigned kc = 0;
    for (size_t i = 0; i < in->read; i += sgpu_ix_units(&l[i], caps))
        if (sgpu_y0(&l[i]) < lines)
            kc += sgpu_ix_units(&l[i], caps);
    unsigned hdr[16] = { 0x49445853u, (unsigned)n, (unsigned)len, in->units, in->dropped, in->passes, in->read, kc,
                         xi->in, xi->miss, xi->err, vcl, (unsigned)c->nw, caps, 0, 0 };
    for (int i = 0; i < 16; i++)
        put(fo, hdr[i]);
    for (unsigned b = 0; b < SGPU_VB_BANKS; b++) {
        put(fo, c->off[b]);
        put(fo, c->vb[b].limit);
        put(fo, (uint32_t)c->vb[b].rec8 | c->vb[b].type << 1);
    }
    for (size_t i = 0; i < c->nw; i++)
        put(fo, c->w[i]);
    for (size_t i = 0; i < n; i++)
        for (int w = 0; w < 4; w++)
            put(fo, l[i].w[w]);
    for (size_t i = 0; i < ua; i++)
        for (int w = 0; w < 4; w++)
            put(fo, a[i].w[w]);
}

static int vectors_ix(const char *out, unsigned cases, unsigned lines, unsigned vcl, unsigned caps, unsigned big)
{
    size_t cap = 16384;
    struct sgpu_entry *l = malloc(cap * sizeof(*l)), *a = malloc(8 * cap * sizeof(*a));
    struct ixc c;
    c.w = malloc(((SGPU_VB_BANKS - 1) * (IX_MAXREC + 24) + IX_HUGEREC + 24) * 4 * sizeof(uint32_t));
    FILE *fo = fopen(out, "w");
    if (!l || !a || !c.w || !fo) {
        perror(out);
        return 1;
    }
    c.caps = caps;
    c.vc_lines = vcl;
    unsigned long long units = 0, xin = 0, xmiss = 0, xerr = 0;
    unsigned p3 = 0;
    for (unsigned k = 0; k < cases; k++) {
        size_t len, n = ix_case(l, cap / 2, &len, lines, big, rnd_n(40) == 0, &c);
        struct sgpu_sort_info in;
        struct sgpu_ix_info xi;
        size_t ua = sgpu_list_sort_ix_ref(a, 8 * cap, l, len, lines, c.vb, caps, vcl, &in, &xi);
        if (!ua) {
            fprintf(stderr, "case %u: sgpu_list_sort_ix_ref failed\n", k);
            return 1;
        }
        put_ix_case(fo, &c, l, n, len, a, ua, &in, &xi, lines, vcl, caps);
        units += in.units;
        p3 += in.passes == 3;
        xin += xi.in, xmiss += xi.miss, xerr += xi.err;
    }
    put(fo, 0);
    fclose(fo);
    printf("%s: %u cases, %llu sorted units, %u with 3 passes, %llu indexed entries, %llu line fills, %llu invalid "
           "references, lines %u, cache lines %u, caps 0x%x\n", out, cases, units, p3, xin, xmiss, xerr, lines, vcl,
           caps);
    free(l), free(a), free(c.w);
    return 0;
}

/* -v -x -H NE: one large case of about NE entries (ix_list, banks of up to IX_MAXREC records), END at the end,
 * len = hlen (-L, default 0xFFFFFF), orders random (3 passes) or with -m in sequence (1 pass). For lists above the
 * list buffer of 4 MiB (262144 units): with -gG_BOUND_OUTPUT=true the test bench expects a refusal if the
 * expanded units are more than len (the vector has the expected list anyway). */
static int vectors_ix_huge(const char *out, unsigned ne, size_t hlen, int mono, unsigned lines, unsigned vcl,
                           unsigned caps)
{
    size_t cap = 3u * (size_t)ne + 64u;
    struct sgpu_entry *l = malloc(cap * sizeof(*l)), *a = malloc(8 * cap * sizeof(*a));
    struct ixc c;
    c.w = malloc(((SGPU_VB_BANKS - 1) * (IX_MAXREC + 24) + IX_HUGEREC + 24) * 4 * sizeof(uint32_t));
    FILE *fo = fopen(out, "w");
    if (!l || !a || !c.w || !fo) {
        perror(out);
        return 1;
    }
    c.caps = caps;
    c.vc_lines = vcl;
    ix_banks(&c, lines, 1, 0);
    size_t n = ix_list(l, cap - 8, ne, lines, mono ? ORD_MONO : ORD_RAND, &c);
    l[n++] = sgpu_end();
    struct sgpu_sort_info in;
    struct sgpu_ix_info xi;
    size_t ua = sgpu_list_sort_ix_ref(a, 8 * cap, l, hlen, lines, c.vb, caps, vcl, &in, &xi);
    if (!ua) {
        fprintf(stderr, "huge case: sgpu_list_sort_ix_ref failed\n");
        return 1;
    }
    put_ix_case(fo, &c, l, n, hlen, a, ua, &in, &xi, lines, vcl, caps);
    put(fo, 0);
    fclose(fo);
    unsigned kc = 0;
    for (size_t i = 0; i < in.read; i += sgpu_ix_units(&l[i], caps))
        if (sgpu_y0(&l[i]) < lines)
            kc += sgpu_ix_units(&l[i], caps);
    printf("%s: 1 case, %zu input units, len %zu, %u compact units, %u expanded units%s, %u passes, %u dropped, %u "
           "indexed entries, %u line fills, %u invalid references, lines %u, cache lines %u, caps 0x%x\n", out, n, hlen,
           kc, in.units, in.units > hlen ? " (more than len: refused with G_BOUND_OUTPUT)" : "", in.passes, in.dropped,
           xi.in, xi.miss, xi.err, lines, vcl, caps);
    free(l), free(a), free(c.w);
    return 0;
}

static int vectors(const char *out, unsigned cases, unsigned lines)
{
    size_t cap = 16384;
    struct sgpu_entry *l = malloc(cap * sizeof(*l)), *a = malloc(cap * sizeof(*a));
    FILE *fo = fopen(out, "w");
    if (!l || !a || !fo) {
        perror(out);
        return 1;
    }
    unsigned long long units = 0;
    unsigned p3 = 0, drops = 0;
    for (unsigned c = 0; c < cases; c++) {
        size_t len, n = rand_case(l, cap / 2, &len, lines, 1500);
        struct sgpu_sort_info in;
        size_t ua = sgpu_list_sort_ref(a, cap, l, len, lines, &in);
        if (!ua) {
            fprintf(stderr, "case %u: sgpu_list_sort_ref failed\n", c);
            return 1;
        }
        size_t nin = n;
        put(fo, 0x534F5254u);
        put(fo, (uint32_t)nin);
        put(fo, (uint32_t)len);
        put(fo, in.units);
        put(fo, in.dropped);
        put(fo, in.passes);
        put(fo, in.read);
        put(fo, 0);
        for (size_t i = 0; i < nin; i++)
            for (int w = 0; w < 4; w++)
                put(fo, l[i].w[w]);
        for (size_t i = 0; i < ua; i++)
            for (int w = 0; w < 4; w++)
                put(fo, a[i].w[w]);
        units += in.units;
        p3 += in.passes == 3;
        drops += in.dropped;
    }
    put(fo, 0);
    fclose(fo);
    printf("%s: %u cases, %llu sorted units, %u with 3 passes, %u dropped entries, lines %u\n", out, cases, units, p3,
           drops, lines);
    free(l);
    free(a);
    return 0;
}

static struct sgpu_entry *read_bin(const char *name, size_t *n)
{
    FILE *f = fopen(name, "rb");
    if (!f) {
        perror(name);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    struct sgpu_entry *l = malloc((size_t)sz + sizeof(*l));
    *n = (size_t)sz / sizeof(*l);
    if (!l || fread(l, sizeof(*l), *n, f) != *n) {
        fclose(f);
        free(l);
        return NULL;
    }
    fclose(f);
    return l;
}

static int write_list(const char *base, const struct sgpu_entry *l, size_t n)
{
    char name[1024];
    snprintf(name, sizeof name, "%s.bin", base);
    FILE *f = fopen(name, "wb");
    if (!f || fwrite(l, sizeof(*l), n, f) != n) {
        perror(name);
        return 1;
    }
    fclose(f);
    snprintf(name, sizeof name, "%s.hex", base);
    f = fopen(name, "w");
    if (!f) {
        perror(name);
        return 1;
    }
    for (size_t i = 0; i < n; i++)
        for (int w = 0; w < 4; w++)
            put(f, l[i].w[w]);
    fclose(f);
    return 0;
}

/* -u -x: the indexed copy of a list c (u units with END): TRI and valid POLY entries become ITRI and IPOLY
 * entries (4 of 5) with the vertices in 8 banks (0 .. 3 16-byte records, 4 .. 7 8-byte records, the same
 * vertex values share one record), the bank changes after some entries. An entry stays direct if its
 * expansion is not the entry (for example G words above 255) or if the bank is full. Returns the units of
 * the copy with END in cx; vb and the words w (VB area) get the banks. */
#define CV_HASH (1u << 18)
struct cv_bank {
    uint32_t *key;      /* hash table: record + 1, 0 empty */
    unsigned n;
};

static unsigned cv_rec(struct cv_bank *b, uint32_t *w, unsigned off, int rec8, const uint32_t r[4])
{
    unsigned rw = rec8 ? 2u : 4u;
    uint32_t h = (r[0] * 2654435761u) ^ (r[1] * 40503u) ^ (rec8 ? 0 : r[2] * 97u ^ r[3] * 7919u);
    for (unsigned k = 0;; k++) {
        uint32_t *e = &b->key[(h + k) & (CV_HASH - 1)];
        if (!*e) {
            if (b->n >= 65535u)
                return 0xFFFFFFFFu;
            memcpy(&w[off + b->n * rw], r, rw * sizeof(*r));
            *e = ++b->n;
            return b->n - 1u;
        }
        if (!memcmp(&w[off + (*e - 1u) * rw], r, rw * sizeof(*r)))
            return *e - 1u;
    }
}

static size_t ix_convert(struct sgpu_entry *cx, const struct sgpu_entry *c, size_t u, struct sgpu_vbank *vb,
                         uint32_t *w, unsigned *off, size_t *nw, unsigned caps)
{
    struct cv_bank bk[SGPU_VB_BANKS];
    for (unsigned k = 0; k < SGPU_VB_BANKS; k++) {
        bk[k].key = calloc(CV_HASH, sizeof(uint32_t));
        bk[k].n = 0;
        off[k] = k * 65536u * 4u;   /* word offset of the bank (16 * 65536 bytes each) */
        vb[k].rec = w + off[k];
        vb[k].rec8 = k >= 4;
        vb[k].type = 0;
    }
    size_t i = 0, o = 0;
    unsigned b16 = rnd_n(4), b8 = 4 + rnd_n(4);
    while (i < u && sgpu_op(&c[i]) != SGPU_OP_END) {
        const struct sgpu_entry *e = &c[i];
        unsigned n = sgpu_units(e), op = sgpu_op(e);
        uint32_t f = sgpu_flags(e);
        int tri = op == SGPU_OP_TRI, poly = op == SGPU_OP_POLY && sgpu_poly_units_f(sgpu_poly_n(e), f) > 1;
        if (rnd_n(12) == 0)
            b16 = rnd_n(4);
        if (rnd_n(12) == 0)
            b8 = 4 + rnd_n(4);
        int done = 0;
        if ((tri || poly) && rnd_n(5) != 0) {
            int zg = tri && (f & (SGPU_F_Z | SGPU_F_G));
            unsigned b = zg || rnd_n(4) == 0 ? b16 : b8, nv = tri ? 3u : sgpu_poly_n(e);
            uint16_t idx[8];
            int ok = 1;
            for (unsigned v = 0; v < nv && ok; v++) {
                uint32_t r[4] = { (uint32_t)(tri ? sgpu_tri_v(e, v, 0) : sgpu_poly_v(e, v, 0)),
                                  (uint32_t)(tri ? sgpu_tri_v(e, v, 1) : sgpu_poly_v(e, v, 1)), 0, 0 };
                if (tri && (f & SGPU_F_Z))
                    r[2] = e[sgpu_tri_z_unit(e)].w[1 + v];
                if (tri && (f & SGPU_F_G))
                    for (unsigned g = 0; g < 3; g++)
                        r[3] |= (e[sgpu_tri_g_unit(e) + g].w[1 + v] & 0xFFu) << (16 - 8 * g);
                unsigned ri = cv_rec(&bk[b], w, off[b], b >= 4, r);
                ok = ri != 0xFFFFFFFFu;
                idx[v] = (uint16_t)ri;
            }
            for (unsigned k = 0; k < SGPU_VB_BANKS; k++)
                vb[k].limit = bk[k].n;
            struct sgpu_entry x[3], y[8];
            unsigned nx = ok ? sgpu_ix_entry(x, e, b, idx) : 0, er = 0;
            if (nx && sgpu_ix_expand(y, x, vb, caps, &er) == n && !er && !memcmp(y, e, n * sizeof(*e))) {
                memcpy(&cx[o], x, nx * sizeof(*x));
                o += nx;
                done = 1;
            }
        }
        if (!done) {
            memcpy(&cx[o], e, n * sizeof(*e));
            o += n;
        }
        i += n;
    }
    cx[o++] = sgpu_end();
    *nw = 0;
    for (unsigned k = 0; k < SGPU_VB_BANKS; k++) {
        vb[k].limit = bk[k].n;
        size_t end = off[k] + (size_t)(bk[k].n + 3u) / 4u * 4u * (k >= 4 ? 2u : 4u);
        if (bk[k].n && end > *nw)
            *nw = end;
        free(bk[k].key);
    }
    return o;
}

static int shuffle(const char *in, const char *out, int mono, unsigned lines, int ix)
{
    size_t n;
    struct sgpu_entry *l = read_bin(in, &n);
    if (!l)
        return 1;
    /* the entries of the sorted list (up to END) */
    size_t ne = 0, units = 0;
    size_t *pos = malloc((n + 1) * sizeof(*pos));
    uint64_t *key = malloc((n + 1) * sizeof(*key));
    while (units < n && sgpu_op(&l[units]) != SGPU_OP_END) {
        pos[ne++] = units;
        units += sgpu_units(&l[units]);
    }
    if (units > n) {
        fprintf(stderr, "%s: the last entry is cut\n", in);
        return 1;
    }
    struct sgpu_entry *c = malloc((n + 1) * sizeof(*c)), *s = malloc((n + 1) * sizeof(*s));
    size_t *perm = malloc((ne + 1) * sizeof(*perm));   /* perm[k] = entry at position k of the copy */
    struct sgpu_sort_info info;
    size_t u;
    for (int tries = 0;; tries++) {
    /* sort key of the copy: random, or (order, random); the low bits are the entry index */
    for (size_t i = 0; i < ne; i++) {
        uint64_t r = rnd() & 0xFFFFFu;
        if (mono)
            r |= (uint64_t)sgpu_order(&l[pos[i]]) << 20;
        key[i] = r << 24 | i;
    }
    /* insertion-free: qsort of the keys */
    int cmp(const void *x, const void *y);
    qsort(key, ne, sizeof(*key), cmp);
    /* entries with the same (y0, order) keep their sequence: in each group of equal keys, give the
     * positions of the group (in the copy) to its entries in the original sequence */
    for (size_t k = 0; k < ne; k++)
        perm[k] = (size_t)(key[k] & 0xFFFFFFu);
    for (size_t k = 0; k < ne; k++) {
        size_t e = perm[k];
        uint32_t kk = (uint32_t)sgpu_y0(&l[pos[e]]) << 16 | sgpu_order(&l[pos[e]]);
        /* the entries of the group are adjacent in the sorted list l */
        size_t g0 = e, g1 = e;
        while (g0 > 0 && ((uint32_t)sgpu_y0(&l[pos[g0 - 1]]) << 16 | sgpu_order(&l[pos[g0 - 1]])) == kk)
            g0--;
        while (g1 + 1 < ne && ((uint32_t)sgpu_y0(&l[pos[g1 + 1]]) << 16 | sgpu_order(&l[pos[g1 + 1]])) == kk)
            g1++;
        if (g0 == g1)
            continue;
        /* the positions of the group members in the copy, in increasing sequence */
        size_t m = 0;
        for (size_t j = 0; j < ne; j++)
            if (perm[j] >= g0 && perm[j] <= g1)
                perm[j] = g0 + m++;
    }
    u = 0;
    for (size_t k = 0; k < ne; k++) {
        size_t p = pos[perm[k]], nu = sgpu_units(&l[p]);
        memcpy(&c[u], &l[p], nu * sizeof(*c));
        u += nu;
    }
    c[u++] = sgpu_end();
    sgpu_list_sort_ref(s, n + 1, c, u, SGPU_COORD_MASK + 1u, &info);
    if (mono || info.passes == 3 || tries == 100)
        break;
    }
    /* checks: both sorts give the original list */
    size_t ub = sgpu_list_build(s, n + 1, c, u);
    if (ub != units + 1 || memcmp(s, l, ub * sizeof(*s))) {
        fprintf(stderr, "%s: sgpu_list_build of the copy is not the list\n", in);
        return 1;
    }
    size_t ur = sgpu_list_sort_ref(s, n + 1, c, u, SGPU_COORD_MASK + 1u, &info);
    if (ur != units + 1 || memcmp(s, l, ur * sizeof(*s))) {
        fprintf(stderr, "%s: sgpu_list_sort_ref of the copy is not the list\n", in);
        return 1;
    }
    if (mono && info.passes != 1) {
        fprintf(stderr, "%s: the copy with -m needs %u passes\n", in, info.passes);
        return 1;
    }
    if (ix) {
        /* the indexed copy: the hardware sort of the copy must give the sorted list of the direct copy */
        struct sgpu_entry *cx = malloc((u + 1) * sizeof(*cx)), *sx = malloc((n + 1) * sizeof(*sx));
        uint32_t *w = calloc((size_t)SGPU_VB_BANKS * 65536u * 4u, sizeof(uint32_t));
        struct sgpu_vbank vb[SGPU_VB_BANKS];
        unsigned off[SGPU_VB_BANKS];
        size_t nw;
        size_t ux = ix_convert(cx, c, u, vb, w, off, &nw, SGPU_CAPS_ALL);
        struct sgpu_sort_info hd, hx;
        struct sgpu_ix_info xi;
        size_t ud = sgpu_list_sort_ref(s, n + 1, c, u, lines, &hd);
        size_t uxs = sgpu_list_sort_ix_ref(sx, n + 1, cx, ux, lines, vb, SGPU_CAPS_ALL, 0, &hx, &xi);
        if (!ud || ud != uxs || memcmp(s, sx, ud * sizeof(*s)) || xi.err) {
            fprintf(stderr, "%s: the hardware sort of the indexed copy is not the sorted list\n", in);
            return 1;
        }
        if (write_list(out, cx, ux))
            return 1;
        char name[1024];
        snprintf(name, sizeof name, "%s_vb.hex", out);
        FILE *fv = fopen(name, "w");
        if (!fv) {
            perror(name);
            return 1;
        }
        /* the banks one after the other (64-byte aligned, whole lines) */
        unsigned co[SGPU_VB_BANKS], cw[SGPU_VB_BANKS];
        size_t t = 0;
        for (unsigned k = 0; k < SGPU_VB_BANKS; k++) {
            co[k] = (unsigned)t;
            cw[k] = (vb[k].limit + 3u) / 4u * 4u * (vb[k].rec8 ? 2u : 4u);
            t += (cw[k] + 15u) & ~15u;
        }
        put(fv, xi.in), put(fv, xi.miss), put(fv, xi.err), put(fv, (uint32_t)t);
        for (unsigned k = 0; k < SGPU_VB_BANKS; k++)
            put(fv, co[k]), put(fv, vb[k].limit), put(fv, (uint32_t)vb[k].rec8);
        for (unsigned k = 0; k < SGPU_VB_BANKS; k++)
            for (size_t j = 0; j < ((cw[k] + 15u) & ~15u); j++)
                put(fv, j < cw[k] ? w[off[k] + j] : 0u);
        nw = t;
        fclose(fv);
        printf("%s: indexed copy %s: %zu units (direct %zu), %u indexed entries, %u line fills, VB %zu words\n", in,
               out, ux, u, xi.in, xi.miss, nw);
        /* the expected list below (sgpu_list_sort_ref of the direct copy) is the same (checked above) */
        free(cx), free(sx), free(w);
    } else if (write_list(out, c, u))
        return 1;
    /* the sorted list of the hardware with the lines */
    struct sgpu_sort_info hw;
    size_t uh = sgpu_list_sort_ref(s, n + 1, c, u, lines, &hw);
    char name[1024];
    snprintf(name, sizeof name, "%s_exp.hex", out);
    FILE *fe = fopen(name, "w");
    if (!uh || !fe) {
        perror(name);
        return 1;
    }
    for (size_t i = 0; i < uh; i++)
        for (int w = 0; w < 4; w++)
            put(fe, s[i].w[w]);
    fclose(fe);
    printf("%s: %zu entries, %zu units, unsorted copy %s (%u pass%s), %u lines: %u units, %u dropped\n", in, ne,
           units, out, info.passes, info.passes == 1 ? "" : "es", lines, hw.units, hw.dropped);
    free(l);
    free(c);
    free(s);
    free(pos);
    free(key);
    free(perm);
    return 0;
}

int cmp(const void *x, const void *y)
{
    uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}

/* -v -x -F: one case of the vector file from an indexed list (IN.bin, units with END, for example the dump of
 * sgpu_3d_demo -I, SGPU_IXDUMP) and its vertex buffer (VB.bin: words per record (2 or 4), records, then the
 * records; bank k = the records k * 65536 .. k * 65536 + 65534, as the demo) */
static int vectors_ix_file(const char *lin, const char *vbin, const char *out, unsigned lines, unsigned vcl, unsigned caps,
                           int direct)
{
    size_t n, nb;
    struct sgpu_entry *l = read_bin(lin, &n);
    FILE *fv = fopen(vbin, "rb");
    uint32_t hv[2];
    if (!l || !fv || fread(hv, 4, 2, fv) != 2 || (hv[0] != 2 && hv[0] != 4)) {
        perror(vbin);
        return 1;
    }
    nb = (size_t)hv[0] * hv[1];
    size_t nw = (nb + 15) / 16 * 16 + 16;   /* whole lines of 64 bytes, and one line more */
    uint32_t *w = calloc(nw, 4);
    struct sgpu_entry *a = malloc(16 * (n + 8) * sizeof(*a));
    if (!w || !a || fread(w, 4, nb, fv) != nb) {
        perror(vbin);
        return 1;
    }
    fclose(fv);
    struct sgpu_vbank vb[SGPU_VB_BANKS];
    uint32_t off[SGPU_VB_BANKS];
    for (unsigned k = 0; k < SGPU_VB_BANKS; k++) {
        size_t first = (size_t)k * 65536u, m = hv[1] > first ? hv[1] - first : 0;
        m = m > 65535u ? 65535u : m;
        off[k] = m ? (uint32_t)(first * hv[0]) : 0;
        vb[k].rec = m ? w + off[k] : NULL;
        vb[k].limit = (unsigned)m;
        vb[k].rec8 = hv[0] == 2;
        vb[k].type = 0;
    }
    if (direct) {   /* -d: the list with the expanded entries (the same list without the option, for a comparison) */
        size_t nd = 0;
        for (size_t i = 0; i < n && sgpu_op(&l[i]) != SGPU_OP_END;) {
            unsigned u = sgpu_ix_units(&l[i], caps);
            if (i + u > n)
                break;
            nd += sgpu_ix_expand(&a[nd], &l[i], vb, caps, NULL);
            i += u;
        }
        a[nd++] = sgpu_end();
        free(l);
        l = malloc(nd * sizeof(*l));
        if (!l)
            return 1;
        memcpy(l, a, nd * sizeof(*l));
        n = nd;
    }
    struct sgpu_sort_info in;
    struct sgpu_ix_info xi;
    size_t ua = sgpu_list_sort_ix_ref(a, 16 * (n + 8), l, n, lines, vb, caps, vcl, &in, &xi);
    FILE *fo = fopen(out, "w");
    if (!ua || !fo) {
        fprintf(stderr, "%s: sort failed\n", out);
        return 1;
    }
    unsigned kc = 0;
    for (size_t i = 0; i < in.read; i += sgpu_ix_units(&l[i], caps))
        if (sgpu_y0(&l[i]) < lines)
            kc += sgpu_ix_units(&l[i], caps);
    unsigned hdr[16] = { 0x49445853u, (unsigned)n, (unsigned)n, in.units, in.dropped, in.passes, in.read, kc,
                         xi.in, xi.miss, xi.err, vcl, (unsigned)nw, caps, 0, 0 };
    for (int i = 0; i < 16; i++)
        put(fo, hdr[i]);
    for (unsigned b = 0; b < SGPU_VB_BANKS; b++) {
        put(fo, off[b]);
        put(fo, vb[b].limit);
        put(fo, (uint32_t)vb[b].rec8);
    }
    for (size_t i = 0; i < nw; i++)
        put(fo, w[i]);
    for (size_t i = 0; i < n; i++)
        for (int k = 0; k < 4; k++)
            put(fo, l[i].w[k]);
    for (size_t i = 0; i < ua; i++)
        for (int k = 0; k < 4; k++)
            put(fo, a[i].w[k]);
    put(fo, 0);
    fclose(fo);
    printf("%s: 1 case, %zu source units, %u sorted units, %u passes, %u indexed entries, %u line fills, %u invalid "
           "references, %u records, lines %u, cache lines %u\n", out, n, in.units, in.passes, xi.in, xi.miss, xi.err,
           hv[1], lines, vcl);
    free(l), free(w), free(a);
    return 0;
}

static int pack(const char *in, const char *out)
{
    size_t n, units = 0;
    char name[2][4096];
    struct sgpu_entry *l = read_bin(in, &n);
    if (!l)
        return 1;
    while (units < n && sgpu_op(&l[units]) != SGPU_OP_END)
        units += sgpu_units(&l[units]);
    struct sgpu_entry *d = malloc((n + 1) * sizeof(*d));
    snprintf(name[0], sizeof name[0], "%s.bin", out);
    snprintf(name[1], sizeof name[1], "%s.hex", out);
    FILE *fb = fopen(name[0], "wb"), *fh = fopen(name[1], "w");
    if (!d || !fb || !fh || units > n) {
        fprintf(stderr, "%s: cannot pack the list\n", in);
        return 1;
    }
    size_t u = sgpu_list_pack(d, l, units);
    d[u++] = sgpu_end();
    fwrite(d, sizeof(*d), u, fb);
    for (size_t i = 0; i < u; i++)
        for (int w = 0; w < 4; w++)
            put(fh, d[i].w[w]);
    fclose(fb), fclose(fh);
    printf("%s: %zu units, %s: %zu units\n", in, units, name[0], u - 1);
    free(l), free(d);
    return 0;
}

int main(int argc, char **argv)
{
    int mode = 0, mono = 0, lset = 0, ix = 0, file = 0, direct = 0;
    unsigned seed = 1, n = 0, lines = 24, vcl = SGPU_VC_LINES, caps = SGPU_CAPS_ALL, big = 0, hne = 0;
    size_t hlen = 0x00FFFFFFu;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        char o = argv[i][1];
        if (o == 'c' || o == 'v' || o == 'u' || o == 'p')
            mode = o;
        else if (o == 'm')
            mono = 1;
        else if (o == 'x')
            ix = 1;
        else if (o == 'F')
            file = 1;
        else if (o == 'd')
            direct = 1;
        else if ((o == 'H' || o == 'L') && i + 1 < argc) {
            unsigned long v = strtoul(argv[++i], NULL, 0);
            if (o == 'H')
                hne = (unsigned)v;
            else
                hlen = v & 0x00FFFFFFu;
        } else if ((o == 's' || o == 'n' || o == 'l' || o == 'k' || o == 'C' || o == 'b') && i + 1 < argc) {
            unsigned v = (unsigned)strtoul(argv[++i], NULL, 0);
            if (o == 's')
                seed = v;
            else if (o == 'n')
                n = v;
            else if (o == 'k')
                vcl = v;
            else if (o == 'C')
                caps = v;
            else if (o == 'b')
                big = v;
            else
                lines = v, lset = 1;
        } else {
            mode = 0;
            break;
        }
    }
    rs ^= (uint64_t)seed * 0x9E3779B97F4A7C15ull;
    for (int k = 0; k < 10; k++)
        rnd();
    if (mode == 'c' && i == argc)
        return ix ? check_ix(n ? n : 20000) : check(n ? n : 20000);
    if (mode == 'v' && i + 3 == argc && lines >= 1 && lines <= SGPU_COORD_MASK + 1u && ix && file)
        return vectors_ix_file(argv[i], argv[i + 1], argv[i + 2], lines, vcl, caps, direct);
    if (mode == 'v' && i + 1 == argc && lines >= 1 && lines <= SGPU_COORD_MASK + 1u && ix && hne)
        return vectors_ix_huge(argv[i], hne, hlen, mono, lines, vcl, caps);
    if (mode == 'v' && i + 1 == argc && lines >= 1 && lines <= SGPU_COORD_MASK + 1u && ix)
        return vectors_ix(argv[i], n ? n : 100, lines, vcl, caps, big);
    if (mode == 'v' && i + 1 == argc && lines >= 1 && lines <= SGPU_COORD_MASK + 1u)
        return vectors(argv[i], n ? n : 100, lines);
    if (mode == 'p' && i + 2 == argc)
        return pack(argv[i], argv[i + 1]);
    if (mode == 'u' && i + 2 == argc)
        return shuffle(argv[i], argv[i + 1], mono, lset ? lines : SGPU_COORD_MASK + 1u, ix);
    fprintf(stderr, "usage: %s -c [-s SEED] [-n LISTS]\n"
                    "       %s -v [-s SEED] [-n CASES] [-l LINES] OUT.hex\n"
                    "       %s -v -x [-s SEED] [-n CASES] [-l LINES] [-k VC_LINES] [-C CAPS] [-b BIG] OUT.hex\n"
                    "       %s -v -x -H ENTRIES [-L LEN] [-m] [-s SEED] [-l LINES] [-k VC_LINES] [-C CAPS] OUT.hex\n"
                    "       %s -v -x -F [-d] [-l LINES] [-k VC_LINES] [-C CAPS] IN.bin VB.bin OUT.hex\n"
                    "       %s -p IN.bin OUT_BASE\n"
                    "       %s -u [-m] [-x] [-s SEED] [-l LINES] IN.bin OUT_BASE\n", argv[0], argv[0], argv[0], argv[0],
            argv[0], argv[0], argv[0]);
    return 2;
}
