/* -----------------------------------------------------------------------------
 * File       : sgpu_xf_hwvec.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Test vectors of the RTL of G_HW_XFORM (rtl/xform) from the
 *              bit-exact model sgpu_xf.c: random objects with the edge
 *              cases (w near 0, w <= 0, near plane, guard band, matrix and
 *              input saturation, 0, 1, 3, 8 lights, CMAT, two sides, face
 *              light, cull modes, strip and fan, invalid indices, order
 *              saturation, a full output list, descriptor errors).
 *
 *              File formats (text, hexadecimal numbers without prefix,
 *              fields separated by one space, "#" lines are comments):
 *                -m light: L <64 descriptor words> en n0 n1 n2 cv = front back
 *                          (sgpu_xf_light + sgpu_xf_premul with the fs of the
 *                          descriptor; n as 4 digits)
 *                -m vpass: V <64 descriptor words> <8 record words> = x y z cf
 *                          cb why ovf_in ovf_mat far (one record through
 *                          sgpu_xf_vpass_obj)
 *                -m job:   J job out out_len nw nx    a job of sgpu_xf_job
 *                          W addr word                (nw lines) input memory
 *                          X addr word                (nx lines) the words that
 *                                                     the job changes
 *                          S <21 words>               the counters (sgpu_xf_seq
 *                                                     cnt_o order)
 *                          Memory: MEM_BASE, MEM_WORDS words (all other
 *                          words are 0 before the job).
 *              Configuration: -w coord_w -l lights -v light_v -f light_f
 *              -t two_side -S vstore_log2 -A valpha (1: vertex alpha in about
 *              half of the objects, 2: not in the bitstream, jobs with the
 *              descriptor error) -Z zfunc (1: a depth function in about half
 *              of the objects, 2: not in the bitstream, descriptor errors)
 *              -T alpha test (1: in about half of the objects, 2: not in the
 *              bitstream, descriptor errors);
 *              -C clip list (1: the clip flag in half of the objects, 2: not in
 *              the bitstream, descriptor errors; with 1 the J line has two
 *              more fields, the clip list address and length, and the second
 *              S word is the number of clip cases, XF_CLIP_UNITS)
 *              -E specular (1: an EXT block in half of the lit objects, 2: not
 *              in the bitstream; with 1 the L lines have the 64 words of the
 *              EXT block after the descriptor, 0 without the flag);
 *              -F full lights (1, with -E 1: an EXT2 block in most objects with
 *              an EXT block; the L lines have its words and the position);
 *              -G fog (1, with -E 1: SGPU_XF_D0_FOG in 40 % of the objects, an
 *              EXT block also without vertex light; 2: not in the bitstream,
 *              descriptor errors);
 *              -Q fog modes GL_EXP and GL_EXP2 (with -G 1: 1 in 60 % of the
 *              fogged objects, some with a small row and k 1 that spreads the
 *              table index; 2: not in the bitstream, descriptor errors; 3: a
 *              sweep: each fogged object has k 1 and the row 256, 0, 0, T:
 *              the index is T + x / 256 (a window of about 770 indices), T
 *              steps by 37 through 0 .. 1099, the mode alternates);
 *              -Y copy descriptors (1: one in front of 35 % of the objects and
 *              sometimes as the last one; 2: not in the bitstream, descriptor
 *              errors);
 *              -K count (-m light): after each L line count lines "V" with more
 *              vertices of the same object: V [p0 p1 p2] n0 n1 n2 cv = front
 *              back (the position only with -F 1). Only tb_sgpu_xf_light_seq
 *              reads the V lines;
 *              -P mask (random objects of all modes): forced features, bit 0
 *              vertex light, 1 EXT, 2 EXT2, 3 at least one light, 4 two sides,
 *              5 no CMAT, 6 each light full, 7 no light full, 8 each light
 *              with specular, 9 all lights on, 10 the lights 0 and 1 not
 *              full (as a scene with two directional lights);
 *              -n count, -s seed.
 * -------------------------------------------------------------------------- */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgpu_xf.h"

#define MEM_BASE  0x10000000u
#define MEM_WORDS (1u << 18)

static uint64_t rs = 0x2545F4914F6CDD1Dull;

static uint64_t rnd64(void)
{
    uint64_t z = (rs += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static uint32_t rnd(uint32_t n) { return n ? (uint32_t)(rnd64() % n) : 0u; }
static double rndf(double a, double b) { return a + (b - a) * (double)(rnd64() >> 11) / 9007199254740992.0; }
static int pct(unsigned p) { return rnd(100) < p; }

static int32_t fx(double v)
{
    double r = floor(v * 65536.0 + 0.5);
    return r > 2147483647.0 ? INT32_MAX : r < -2147483648.0 ? INT32_MIN : (int32_t)r;
}

static void unit_vec(int16_t n[3])
{
    double v[3], l;
    do {
        for (int i = 0; i < 3; i++)
            v[i] = rndf(-1, 1);
        l = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    } while (l < 0.1 || l > 1);
    for (int i = 0; i < 3; i++)
        n[i] = (int16_t)lrint(v[i] / l * 16384.0);
}

static struct sgpu_xf_hw hw = { 32, 8, 1, 1, 0, 0, 0, 11, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static int valpha;    /* -A */
static int atest;     /* -T */
static int clipm;     /* -C */
static int extm;      /* -E */
static int fullm;     /* -F */
static unsigned face_big;   /* -B: percent of the face record objects with a count of 2^28 or more */
static int zfunc;     /* -Z */
static int copym;     /* -Y: copy descriptors (G_XF_COPY) */
static int rastm;     /* -X: raster fields (G_XF_RASTER) */
static int fogm;      /* -G: fog (G_XF_FOG) */
static int fogxm;     /* -Q: fog modes EXP and EXP2 (G_XF_FOG_EXP) */
static int pofsm;     /* -O: the polygon offset field of word 55 (G_POFS of the unit; with -X 1) */
static unsigned fog_sweep;   /* -Q 3: the next table index and mode */
static int kvert;     /* -K: more vertices for each object of -m light (V lines) */
static int forcem;    /* -P: bit mask of forced features, see the file header */
static int resv_hi;   /* -R: also reserved bits in the descriptor words 60, 61 and 63 */
static unsigned W = 320, H = 240;

/* random object descriptor (no addresses) */
static void rand_obj(struct sgpu_xf_desc *d, int allow_err)
{
    memset(d, 0, sizeof *d);
    struct sgpu_xf_obj *o = &d->o;
    unsigned kind = rnd(100);
    if (kind < 70 || kind >= 90) {
        double a = rndf(0, 6.283), b = rndf(0, 6.283), c = rndf(0, 6.283);
        double ca = cos(a), sa = sin(a), cb = cos(b), sb = sin(b), cc = cos(c), sc = sin(c);
        double R[3][3] = { { ca * cb, ca * sb * sc - sa * cc, ca * sb * cc + sa * sc },
                           { sa * cb, sa * sb * sc + ca * cc, sa * sb * cc - ca * sc },
                           { -sb, cb * sc, cb * cc } };
        double tz = kind >= 90 ? rndf(-1.2, 0.3) : rndf(-6, -1.5);   /* w near 0 and w <= 0 for kind >= 90 */
        double T[3] = { rndf(-1, 1), rndf(-1, 1), tz };
        double f = 1.0 / tan(rndf(0.4, 1.2) / 2), n = rndf(0.2, 1), fa = rndf(4, 30), asp = (double)W / H;
        double P[4][4] = { { f / asp, 0, 0, 0 }, { 0, f, 0, 0 },
                           { 0, 0, (fa + n) / (n - fa), 2 * fa * n / (n - fa) }, { 0, 0, -1, 0 } };
        double MV[4][4] = { { R[0][0], R[0][1], R[0][2], T[0] }, { R[1][0], R[1][1], R[1][2], T[1] },
                            { R[2][0], R[2][1], R[2][2], T[2] }, { 0, 0, 0, 1 } };
        double S[4] = { W / 2.0, -(H / 2.0), 1, 1 };
        double sc4 = rndf(0.3, 2.0);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) {
                double s = 0;
                for (int k = 0; k < 4; k++)
                    s += P[i][k] * MV[k][j];
                o->m[i][j] = fx(S[i] * s * (j < 3 ? sc4 : 1));
            }
    } else if (kind < 80) {
        /* orthographic: w = 1 */
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 4; j++)
                o->m[i][j] = fx(rndf(-1, 1) * (i == 0 ? W / 2.0 : i == 1 ? H / 2.0 : 1));
        o->m[3][3] = 65536;
    } else {
        /* extreme values: saturation of the matrix */
        for (int i = 0; i < 4; i++) {
            int big = pct(50), neg = pct(50);
            for (int j = 0; j < 4; j++)
                o->m[i][j] = !big ? (int32_t)rnd64() : neg ? INT32_MIN + (int32_t)rnd(4096)
                                                           : INT32_MAX - (int32_t)rnd(4096);
        }
    }
    o->ox = (int32_t)(8 * W) + (int32_t)rnd(33) - 16;
    o->oy = (int32_t)(8 * H) + (int32_t)rnd(33) - 16;
    o->hx = (int32_t)(W * 32768u);
    o->hy = (int32_t)(H * 32768u);
    if (pct(80)) {
        o->dz0 = 0x7FFFFFFFu, o->dzs = 0x7FFFFFFF, o->dmin = 0, o->dmax = 0xFFFFFFFFu;
    } else {
        o->dz0 = (uint32_t)rnd64(), o->dzs = (int32_t)rnd64();
        o->dmin = (uint32_t)rnd64() >> 1, o->dmax = o->dmin + ((uint32_t)rnd64() >> 1);
    }
    uint32_t fl = 0;
    if (hw.light_v && pct(60))
        fl |= SGPU_XF_O_LIGHT_V;
    if (pct(30))
        fl |= SGPU_XF_O_CMAT;
    if (hw.two_side && pct(30))
        fl |= SGPU_XF_O_TWO_SIDE;
    if (pct(50))
        fl |= SGPU_XF_O_FRONT_CW;
    if (forcem & 1) fl |= SGPU_XF_O_LIGHT_V;
    if ((forcem & 16) && hw.two_side) fl |= SGPU_XF_O_TWO_SIDE;
    if (forcem & 32) fl &= ~(uint32_t)SGPU_XF_O_CMAT;
    unsigned cm = rnd(4);
    if (cm == 1)
        fl |= SGPU_XF_O_CULL_BACK;
    else if (cm == 2)
        fl |= SGPU_XF_O_CULL_FRONT;
    else if (cm == 3 && pct(20))
        fl |= SGPU_XF_O_CULL_BACK | SGPU_XF_O_CULL_FRONT;
    unsigned nl = pct(15) ? 0 : pct(30) ? hw.lights : 1 + rnd(hw.lights);
    if ((forcem & 8) && nl == 0) nl = 1 + rnd(hw.lights);
    if (forcem & 512) nl = hw.lights;
    o->nlights = (uint8_t)nl;
    for (unsigned k = 0; k < SGPU_XF_LIGHTS_MAX; k++) {
        unit_vec(o->light[k].l);
        for (int ch = 0; ch < 3; ch++)
            o->light[k].d[ch] = (uint16_t)(pct(10) ? rnd(65536) : rnd(0x5000));
    }
    for (int ch = 0; ch < 3; ch++) {
        o->amb[ch] = (uint16_t)(pct(10) ? rnd(65536) : rnd(0x2000));
        o->em[ch] = (uint16_t)(pct(70) ? 0 : pct(20) ? rnd(65536) : rnd(0x1000));
    }
    d->alpha = rnd(256);
    o->alpha8 = (uint8_t)d->alpha;
    d->fs_mode = rnd(4);
    d->a_mode = rnd(4);
    d->eflags = rnd(8);
    d->bank = rnd(8);
    d->scr_w = W, d->scr_h = H;
    d->color = (uint32_t)rnd64();
    o->order_mode = rnd(3);
    o->order_base = pct(80) ? 0x1000 + rnd(0x800) : rnd(65536);
    o->order_max = pct(80) ? 0xEFFF : o->order_base + rnd(40);
    if (o->order_max > 0xFFFF)
        o->order_max = 0xFFFF;
    o->key_shift = pct(50) ? 4 : rnd(16);
    d->rec_type = (fl & SGPU_XF_O_LIGHT_V) || pct(70) ? SGPU_XF_REC_PNC32 : SGPU_XF_REC_P16;
    d->prim = rnd(3);
    d->idx_type = rnd(4);
    if (d->idx_type == SGPU_XF_IDX_FACE) {
        d->prim = 0;
        if (hw.light_f && pct(70))
            fl |= SGPU_XF_O_LIGHT_F;
    }
    if ((fl & SGPU_XF_O_TWO_SIDE) && !(fl & (SGPU_XF_O_LIGHT_V | SGPU_XF_O_LIGHT_F)))
        fl &= ~SGPU_XF_O_TWO_SIDE;
    o->flags = fl;
    if (valpha == 1 && pct(50))   /* with P16 or face records: a descriptor error, rarely */
        d->valpha = (d->rec_type == SGPU_XF_REC_PNC32 && d->idx_type != SGPU_XF_IDX_FACE) || (allow_err && pct(10));
    else if (valpha == 2 && allow_err)
        d->valpha = pct(20);
    if ((atest == 1 && pct(50)) || (atest == 2 && allow_err && pct(20)))
        d->atest = 1, d->afunc = rnd(8), d->aref = pct(50) ? d->alpha : rnd(256);
    if (clipm == 1 && pct(50)) {   /* with P16, face records or face light: a descriptor error, rarely */
        d->clip = (d->rec_type == SGPU_XF_REC_PNC32 && d->idx_type != SGPU_XF_IDX_FACE && !(fl & SGPU_XF_O_LIGHT_F)) ||
                  (allow_err && pct(10));
        d->o.clip = d->clip;
    } else if (clipm == 2 && allow_err) {
        d->clip = pct(20);
    }
    if ((extm == 1 && (pct(50) || (forcem & 2)) && ((fl & SGPU_XF_O_LIGHT_V) || (allow_err && pct(10)))) || (extm == 2 && allow_err && pct(20))) {
        d->ext = 1;
        o->shin = pct(10) ? 0 : pct(10) ? 128u * 65536u : rnd(128u * 65536u + 1u);
        for (unsigned k = 0; k < o->nlights && k < SGPU_XF_LIGHTS_MAX; k++)
            if (pct(60) || (forcem & 256)) {
                o->spec_mask |= (uint8_t)(1u << k);
                unit_vec(o->spec[k].h);
                for (int ch = 0; ch < 3; ch++)
                    o->spec[k].s[ch] = (uint16_t)(pct(10) ? rnd(65536) : rnd(0x5000));
            }
    }
    if (fullm == 1 && d->ext && (pct(70) || (forcem & 4)) && (!(fl & SGPU_XF_O_LIGHT_F) || (allow_err && pct(10)))) {
        o->ext2 = 1;
        unit_vec(o->eye);
        for (unsigned k = 0; k < o->nlights && k < SGPU_XF_LIGHTS_MAX; k++) {
            if (((forcem & 1024) && k < 2) || (((pct(30) && !(forcem & 64)) || (forcem & 128)) && !(k + 1 == o->nlights && !o->full_mask && (forcem & 4))))
                continue;
            o->full_mask |= (uint8_t)(1u << k);
            for (int i = 0; i < 3; i++) {
                o->full[k].p[i] = pct(5) ? (int32_t)rnd64() : fx(rndf(-4, 4));
                o->full[k].k[i] = pct(15) ? 0u : pct(5) ? (uint32_t)rnd64() >> 1 : rnd(i == 0 ? 0x20000 : 0x8000);
                o->full[k].amb[i] = (uint16_t)(pct(10) ? rnd(65536) : rnd(0x2000));
            }
            if (pct(50)) {
                o->spot_mask |= (uint8_t)(1u << k);
                unit_vec(o->full[k].s);
                o->full[k].cut = (uint16_t)(pct(10) ? 16384u : pct(10) ? 0u : rnd(16385));
                o->full[k].sexp = pct(20) ? 0u : pct(10) ? 128u * 65536u : rnd(128u * 65536u + 1u);
            }
        }
    }
    if (zfunc == 1 && pct(60))   /* without E_Z: a descriptor error, rarely */
        d->zfunc = (d->eflags & SGPU_XF_E_Z) || (allow_err && pct(10)) ? rnd(8) : 0;
    else if (zfunc == 2 && allow_err && pct(20))
        d->zfunc = rnd(8);
    if ((rastm == 1 && pct(40)) || (rastm == 2 && allow_err && pct(20))) {
        /* SGPU_XF_D0_RASTER: at most 7 lights (8: a descriptor error, rarely) */
        d->raster = 1;
        d->rcont = (uint32_t)rnd64() & SGPU_XF_R_CONT;
        d->rword = (uint32_t)rnd64() & SGPU_XF_R_WORD;
        if (o->nlights > 7 && !(allow_err && pct(10)))
            o->nlights = 7;
        /* -O 1: the offset field in half of these descriptors; -O 2: without the option (a descriptor error, rarely);
         * the reserved bits 31:24 rarely */
        d->rpofs = 0;
        if ((pofsm == 1 && pct(50)) || (pofsm == 2 && allow_err && pct(20)))
            d->rpofs = (uint32_t)rnd64() & SGPU_XF_R_POFS;
    }
    if ((fogm == 1 && (fogxm == 3 || pct(40))) || (fogm == 2 && allow_err && pct(20))) {
        /* SGPU_XF_D0_FOG: PNC32 records, no face light, an EXT block (else a descriptor error, rarely) */
        if ((d->rec_type == SGPU_XF_REC_PNC32 && !(o->flags & SGPU_XF_O_LIGHT_F)) || (allow_err && pct(10))) {
            o->fog = 1;
            if (!(allow_err && pct(5)))
                d->ext = 1;
            if (pct(70)) {   /* GL_LINEAR of a range in front of the camera, the eye z of the rows */
                double st = rndf(-1, 6), en = st + (pct(10) ? rndf(1e-3, 0.1) : rndf(0.2, 12));
                if (sgpu_xf_fog_linear(o, st, en))
                    o->fog_k = 0;
                for (int j = 0; j < 4; j++)
                    o->fog_row[j] = j < 3 ? fx(rndf(-1, 1)) : fx(rndf(-7, 1));
            } else {
                o->fog_k = (uint32_t)rnd64() & 0x1FFFFu, o->fog_dsh = rnd(25), o->fog_sh = rnd(64);
                o->fog_a = pct(50) ? (int32_t)rnd(2048) - 512 : (int32_t)rnd64();
                for (int j = 0; j < 4; j++)
                    o->fog_row[j] = pct(10) ? (int32_t)rnd64() : fx(rndf(-4, 4));
            }
            for (int i = 0; i < 3; i++)
                o->fog_c[i] = (uint8_t)rnd(256);
            if (fogxm == 3) {   /* the sweep of the table: index T + x / 256 of mode 1 + (n & 1) */
                o->fog_mode = 1u + (fog_sweep & 1u);
                o->fog_k = 1, o->fog_sh = 0, o->fog_dsh = 0, o->fog_a = 0;
                o->fog_row[0] = 256, o->fog_row[1] = o->fog_row[2] = 0;
                o->fog_row[3] = (int32_t)((fog_sweep >> 1) * 37u % 1100u) * (fog_sweep & 2u ? -1 : 1);
                fog_sweep++;
            } else if ((fogxm == 1 && pct(60)) || (fogxm == 2 && allow_err && pct(30))) {
                int m2 = (int)rnd(2);
                if (pct(50)) {   /* a density of GL (index up to 1024 at the far end of the rows) */
                    if (sgpu_xf_fog_exp(o, exp(rndf(-4, 2.5)), m2))
                        o->fog_k = 0;
                    for (int j = 0; j < 4; j++)
                        o->fog_row[j] = j < 3 ? fx(rndf(-1, 1)) : fx(rndf(-7, 1));
                } else if (pct(50)) {   /* k 1: the index is the eye z, spread over the table */
                    o->fog_k = 1, o->fog_sh = 0, o->fog_dsh = 0;
                    for (int j = 0; j < 4; j++)
                        o->fog_row[j] = j < 3 ? (int32_t)rnd(551) - 275 : (int32_t)rnd(2201) - 1100;
                }   /* else the raw fields above */
                o->fog_mode = 1u + (unsigned)m2;
                if (allow_err && pct(3))
                    o->fog_mode = 3;   /* reserved */
            }
        }
    }
    if (allow_err && pct(8)) {
        /* a descriptor error */
        switch (rnd(6)) {
        case 0: o->flags |= SGPU_XF_O_FACE_NRM; break;                       /* option not in the bitstream */
        case 1: o->nlights = (uint8_t)(hw.lights + 1 + rnd(15 - hw.lights)); break;
        case 2: d->idx_type = SGPU_XF_IDX_FACE, d->prim = 1 + rnd(2); break;   /* face records not TRIANGLES */
        case 3: o->order_mode = 3; break;                                     /* reserved */
        case 4: d->rec_type = SGPU_XF_REC_P16, o->flags |= SGPU_XF_O_LIGHT_V; break;
        default: d->clip = 1; break;                                          /* no clip list */
        }
        if (o->nlights > 15)
            o->nlights = 15;
    }
}

static int32_t rand_coord(void)
{
    if (pct(3))
        return (int32_t)rnd64();                 /* input saturation with 25 bits */
    if (pct(2))
        return pct(50) ? INT32_MAX : INT32_MIN;  /* matrix saturation */
    return fx(rndf(-1.5, 1.5));
}

static void rand_rec(uint32_t rec[8])
{
    memset(rec, 0, 8 * sizeof rec[0]);
    for (int i = 0; i < 3; i++)
        rec[i] = (uint32_t)rand_coord();
    if (pct(3))
        rec[0] = rec[1] = rec[2] = pct(50) ? (uint32_t)INT32_MAX : (uint32_t)INT32_MIN;
    int16_t n[3];
    unit_vec(n);
    if (pct(5))
        for (int i = 0; i < 3; i++)
            n[i] = (int16_t)rnd64();
    rec[3] = (uint16_t)n[0] | (uint32_t)(uint16_t)n[1] << 16;
    rec[4] = (uint16_t)n[2];
    rec[5] = (uint32_t)rnd64();
}

static void put_desc(FILE *f, const struct sgpu_xf_desc *d)
{
    uint32_t w[64];
    sgpu_xf_desc_pack(d, w);
    for (int i = 0; i < 64; i++)
        fprintf(f, " %08" PRIx32, w[i]);
}

/* ---------------------------------------------------------------- light -- */
static void gen_light(FILE *f, unsigned n)
{
    struct sgpu_xf_cfg cfg = { hw.coord_w, hw.lights };
    for (unsigned i = 0; i < n; i++) {
        struct sgpu_xf_desc d;
        rand_obj(&d, 0);
        if (hw.light_f && pct(30))
            d.o.flags |= SGPU_XF_O_LIGHT_F;
        if (pct(50) && hw.light_v)
            d.o.flags |= SGPU_XF_O_LIGHT_V;
        unsigned en = (d.o.flags & (SGPU_XF_O_LIGHT_V | SGPU_XF_O_LIGHT_F)) ? 1u : 0u;
        int16_t nn[3];
        unit_vec(nn);
        if (pct(10))
            for (int k = 0; k < 3; k++)
                nn[k] = (int16_t)rnd64();
        uint32_t cv = (uint32_t)rnd64();
        struct sgpu_xf_rgba c = { (uint8_t)cv, (uint8_t)(cv >> 8), (uint8_t)(cv >> 16), (uint8_t)(cv >> 24) };
        struct sgpu_xf_rgba fr, bk;
        int32_t pv[3] = { 0, 0, 0 };
        if (fullm == 1)
            for (int k = 0; k < 3; k++)
                pv[k] = pct(3) ? (int32_t)rnd64() : fx(rndf(-3, 3));
        sgpu_xf_light_at(&cfg, &d.o, (d.o.flags & SGPU_XF_O_LIGHT_V) ? pv : NULL, nn, c, &fr, &bk);
        unsigned fs = sgpu_xf_fs(d.fs_mode, d.valpha ? fr.a : d.alpha);
        fprintf(f, "L");
        put_desc(f, &d);
        if (extm == 1) {   /* the EXT block (its words, also without the flag: 0) */
            uint32_t w[64];
            sgpu_xf_ext_pack(&d.o, w);
            for (int i = 0; i < 64; i++)
                fprintf(f, " %08" PRIx32, d.ext ? w[i] : 0u);
        }
        if (fullm == 1) {   /* the EXT2 block (0 without the flag) and the position */
            uint32_t w[SGPU_XF_EXT2_WORDS];
            sgpu_xf_ext2_pack(&d.o, w);
            for (unsigned i2 = 0; i2 < SGPU_XF_EXT2_WORDS; i2++)
                fprintf(f, " %08" PRIx32, d.o.ext2 ? w[i2] : 0u);
            fprintf(f, " %08" PRIx32 " %08" PRIx32 " %08" PRIx32, (uint32_t)pv[0], (uint32_t)pv[1], (uint32_t)pv[2]);
        }
        fprintf(f, " %x %04x %04x %04x %08" PRIx32 " = %06" PRIx32 " %06" PRIx32 "\n", en, (uint16_t)nn[0],
                (uint16_t)nn[1], (uint16_t)nn[2], cv, sgpu_xf_premul(fr, fs), sgpu_xf_premul(bk, fs));
        for (int kv = 0; kv < kvert; kv++) {
            unit_vec(nn);
            if (pct(10))
                for (int k = 0; k < 3; k++)
                    nn[k] = (int16_t)rnd64();
            cv = (uint32_t)rnd64();
            struct sgpu_xf_rgba c2 = { (uint8_t)cv, (uint8_t)(cv >> 8), (uint8_t)(cv >> 16), (uint8_t)(cv >> 24) };
            if (fullm == 1)
                for (int k = 0; k < 3; k++)
                    pv[k] = pct(3) ? (int32_t)rnd64() : fx(rndf(-3, 3));
            sgpu_xf_light_at(&cfg, &d.o, (d.o.flags & SGPU_XF_O_LIGHT_V) ? pv : NULL, nn, c2, &fr, &bk);
            fs = sgpu_xf_fs(d.fs_mode, d.valpha ? fr.a : d.alpha);
            fprintf(f, "V");
            if (fullm == 1)
                fprintf(f, " %08" PRIx32 " %08" PRIx32 " %08" PRIx32, (uint32_t)pv[0], (uint32_t)pv[1], (uint32_t)pv[2]);
            fprintf(f, " %04x %04x %04x %08" PRIx32 " = %06" PRIx32 " %06" PRIx32 "\n", (uint16_t)nn[0],
                    (uint16_t)nn[1], (uint16_t)nn[2], cv, sgpu_xf_premul(fr, fs), sgpu_xf_premul(bk, fs));
        }
    }
}

/* ---------------------------------------------------------------- vpass -- */
static void gen_vpass(FILE *f, unsigned n)
{
    struct sgpu_xf_desc d;
    for (unsigned i = 0; i < n; i++) {
        if (i % 16 == 0)
            rand_obj(&d, 0);
        d.nrec = 1;
        uint32_t rec[8], fo[4], bo[4];
        rand_rec(rec);
        struct sgpu_xf_stat st;
        memset(&st, 0, sizeof st);
        sgpu_xf_vpass_obj(&hw, &d, rec, fo, bo, &st);
        int tb = (d.o.flags & SGPU_XF_O_TWO_SIDE) && (d.o.flags & SGPU_XF_O_LIGHT_V) && d.rec_type == 0;
        if (!tb)
            memcpy(bo, fo, sizeof bo);
        unsigned why = st.bad_w ? 1u : st.bad_near ? 2u : st.bad_guard ? 3u : 0u;
        fprintf(f, "V");
        put_desc(f, &d);
        for (int k = 0; k < 8; k++)
            fprintf(f, " %08" PRIx32, rec[k]);
        fprintf(f, " = %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %06" PRIx32 " %06" PRIx32 " %x %x %x %x\n", fo[0],
                fo[1], fo[2], fo[3] & 0xFFFFFFu, bo[3] & 0xFFFFFFu, why, st.ovf_in, st.ovf_mat, st.far_clamp);
    }
}

/* ------------------------------------------------------------------ job -- */
static uint32_t *mem0, *mem1;
static uint32_t brk;   /* allocation pointer (byte address) */

static uint32_t alloc(uint32_t bytes, uint32_t align)
{
    brk = (brk + align - 1) & ~(align - 1);
    uint32_t a = brk;
    brk += bytes;
    return a;
}

static void wr32(uint32_t a, uint32_t v) { mem0[(a - MEM_BASE) / 4] = v; }
static void wr8(uint32_t a, unsigned v)
{
    uint32_t *p = &mem0[(a - MEM_BASE) / 4];
    unsigned sh = 8 * (a & 3);
    *p = (*p & ~(0xFFu << sh)) | (v & 0xFFu) << sh;
}

static void gen_job(FILE *f, unsigned n)
{
    mem0 = calloc(MEM_WORDS, 4);
    mem1 = calloc(MEM_WORDS, 4);
    uint32_t *work = malloc(sgpu_xf_job_work_words(&hw) * 4);
    for (unsigned j = 0; j < n; j++) {
        memset(mem0, 0, MEM_WORDS * 4);
        brk = MEM_BASE + 64;
        unsigned nobj = 1 + rnd(j % 4 == 3 ? 8 : 4);
        uint32_t cap = 1u << hw.vstore_log2, prev = 0, first = 0;
        uint32_t out = 0, out_len = 0;
        /* output list first (its size is known at the end), then the objects */
        out_len = pct(15) ? rnd(40) : 4096;
        out = alloc(16u * (out_len ? out_len : 1u), 16);
        for (unsigned k = 0; k < nobj + !!copym; k++) {
            struct sgpu_xf_desc d;
            while (copym && pct(35)) {   /* copy descriptors, also some in a row */
                memset(&d, 0, sizeof d);
                d.copy = 1;
                d.nidx = pct(10) ? 0 : pct(80) ? 1 + rnd(40) : 1 + rnd(400);
                d.vaddr = alloc(16u * (d.nidx ? d.nidx : 1u), 64);
                for (uint32_t i = 0; i < 4u * d.nidx; i++)
                    wr32(d.vaddr + 4u * i, (uint32_t)rnd64());
                if (pct(2))
                    d.nidx |= 0x10000000u << rnd(4);   /* descriptor error */
                uint32_t w[64], da = alloc(256, 64);
                sgpu_xf_desc_pack(&d, w);
                if (pct(2))
                    w[0] |= 0x8000u;
                for (int i = 0; i < 64; i++)
                    wr32(da + 4u * i, w[i]);
                if (prev)
                    wr32(prev + 4u * 62, da);
                else
                    first = da;
                prev = da;
            }
            if (k == nobj)
                break;
            rand_obj(&d, 1);
            uint32_t nrec = pct(5) ? 0 : 1 + rnd(pct(10) ? cap : (cap < 48 ? cap : 48));
            if (pct(3))
                nrec = cap + 1;   /* descriptor error: larger than the store */
            d.nrec = nrec;
            d.bias = pct(70) ? 0 : rnd(300);
            if (d.idx_type == SGPU_XF_IDX_U8)
                d.bias = nrec < 256 && pct(30) ? rnd(256 - nrec) : 0;
            d.rebase = pct(95) ? rnd(2000) : 0xFF00u + rnd(255);
            uint32_t rw = d.rec_type == SGPU_XF_REC_PNC32 ? 8u : 4u;
            d.vaddr = alloc(4u * rw * (nrec ? nrec : 1u), 64);
            for (uint32_t i = 0; i < nrec && nrec <= cap; i++) {
                uint32_t rec[8];
                rand_rec(rec);
                for (uint32_t w = 0; w < rw; w++)
                    wr32(d.vaddr + 4u * (rw * i + w), rec[w]);
            }
            uint32_t banks = (d.o.flags & SGPU_XF_O_TWO_SIDE) ? 2u : 1u;
            d.oaddr = alloc(16u * banks * (nrec ? nrec : 1u), 16);
            unsigned nidx = pct(5) ? rnd(3) : rnd(70);
            d.nidx = nidx;
            unsigned isz = d.idx_type == SGPU_XF_IDX_U8 ? 1u : d.idx_type == SGPU_XF_IDX_U16 ? 2u : 16u;
            if (d.idx_type == SGPU_XF_IDX_NONE) {
                d.iaddr = d.bias + (nrec > nidx ? rnd(nrec - nidx + 1) : 0u);
                if (pct(5))
                    d.iaddr = rnd64();
            } else {
                d.iaddr = alloc(isz * nidx + 16u, d.idx_type == SGPU_XF_IDX_FACE ? 16u : 1u);
                if (d.idx_type == SGPU_XF_IDX_U8)
                    d.iaddr += rnd(8);
                else if (d.idx_type == SGPU_XF_IDX_U16)
                    d.iaddr += 2u * rnd(4);
                brk += 16;
                for (unsigned i = 0; i < nidx; i++) {
                    uint32_t ix[3];
                    unsigned cnt = d.idx_type == SGPU_XF_IDX_FACE ? 3u : 1u;
                    for (unsigned c = 0; c < cnt; c++) {
                        ix[c] = d.bias + rnd(nrec ? nrec : 1u);
                        if (pct(1))
                            ix[c] = rnd(65536);   /* invalid index */
                        if (d.idx_type == SGPU_XF_IDX_U8)
                            ix[c] &= 0xFFu;
                        ix[c] &= 0xFFFFu;
                    }
                    if (d.idx_type == SGPU_XF_IDX_U8) {
                        wr8(d.iaddr + i, ix[0]);
                    } else if (d.idx_type == SGPU_XF_IDX_U16) {
                        wr8(d.iaddr + 2u * i, ix[0]);
                        wr8(d.iaddr + 2u * i + 1u, ix[0] >> 8);
                    } else {
                        int16_t nn[3];
                        unit_vec(nn);
                        uint32_t a = d.iaddr + 16u * i;
                        wr32(a, ix[0] | ix[1] << 16);
                        wr32(a + 4, ix[2] | (uint32_t)(uint16_t)nn[2] << 16);
                        wr32(a + 8, (uint16_t)nn[0] | (uint32_t)(uint16_t)nn[1] << 16);
                        wr32(a + 12, (uint32_t)rnd64());
                    }
                }
            }
            uint32_t da = alloc(d.o.ext2 ? 1024 : d.ext ? 512 : 256, 64);
            d.next = 0;
            if (face_big && d.idx_type == SGPU_XF_IDX_FACE && pct(face_big))
                d.nidx |= 0x10000000u << rnd(4);   /* descriptor error: the count is too large */
            uint32_t w[64];
            sgpu_xf_desc_pack(&d, w);
            if (pct(2))
                w[0] |= hw.light_spec ? 0x200u : 0x100u;   /* reserved bit (bit 8 is EXT with light_spec) */
            if (fogxm && pct(1))
                w[0] |= 0x4000u << rnd(2);   /* reserved bits 15:14 */
            if (fogxm && !d.o.fog && pct(1))
                w[0] |= (1u + rnd(2)) << SGPU_XF_D0_FOGM_SH;   /* a fog mode without fog: DERR_COMB */
            if (d.raster && pct(4)) {   /* reserved bits of the raster words */
                unsigned r = rnd(4);
                if (r == 0) w[53] |= 1u << 12;
                else if (r == 1) w[53] |= 1u << (24 + rnd(8));
                else if (r == 2) w[54] |= 1u << (27 + rnd(5));
                else w[55] |= 1u << rnd(32);
            }
            if (resv_hi && pct(3))
                w[63] |= 0x10000u << rnd(16);
            if (resv_hi && pct(2))
                w[60] |= 0x10000u << rnd(16);
            if (resv_hi && pct(2))
                w[61] |= 1u << rnd(4);
            for (int i = 0; i < 64; i++)
                wr32(da + 4u * i, w[i]);
            if (d.ext) {
                sgpu_xf_ext_pack(&d.o, w);
                if (extm == 1 && pct(4))
                    w[rnd(64)] ^= 1u << rnd(32);   /* also reserved words: a descriptor error */
                if (d.o.fog && pct(4)) {   /* reserved bits of the fog words */
                    unsigned r = rnd(3);
                    if (r == 0) w[44] |= 1u << (24 + rnd(8));
                    else if (r == 1) w[45] |= rnd(2) ? 1u << (22 + rnd(2)) : 1u << (30 + rnd(2));
                    else w[45] = (w[45] & ~(31u << 17)) | (25u + rnd(7)) << 17;
                }
                for (int i = 0; i < 64; i++)
                    wr32(da + 256u + 4u * i, w[i]);
            }
            if (d.o.ext2) {
                uint32_t w2[SGPU_XF_EXT2_WORDS];
                sgpu_xf_ext2_pack(&d.o, w2);
                if (fullm == 1 && pct(4))
                    w2[rnd(128)] ^= 1u << rnd(32);
                for (unsigned i = 0; i < SGPU_XF_EXT2_WORDS; i++)
                    wr32(da + 512u + 4u * i, w2[i]);
            }
            if (prev)
                wr32(prev + 4u * 62, da);
            else
                first = da;
            prev = da;
        }
        if (brk > MEM_BASE + MEM_WORDS * 4u) {
            fprintf(stderr, "sgpu_xf_hwvec: memory full\n");
            exit(1);
        }
        uint32_t clipl = 0, clip_len = 0;
        if (clipm == 1) {
            clip_len = pct(70) ? 256u : rnd(4);
            clipl = alloc(clip_len * 16u + 16u, 64);
        }
        memcpy(mem1, mem0, MEM_WORDS * 4);
        struct sgpu_xf_mem m = { (uint8_t *)mem1, MEM_BASE, MEM_WORDS * 4u, 0 };
        struct sgpu_xf_jstat st;
        sgpu_xf_job_clip(&hw, &m, first, out, out_len, clipl, clip_len, work, &st);
        if (m.bad) {
            fprintf(stderr, "sgpu_xf_hwvec: access outside the memory\n");
            exit(1);
        }
        uint32_t nw = 0, nx = 0;
        for (uint32_t i = 0; i < MEM_WORDS; i++) {
            nw += mem0[i] != 0;
            nx += mem0[i] != mem1[i];
        }
        fprintf(f, "J %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32, first, out, out_len,
                nw, nx);
        if (clipm == 1)
            fprintf(f, " %08" PRIx32 " %08" PRIx32, clipl, clip_len);
        fprintf(f, "\n");
        for (uint32_t i = 0; i < MEM_WORDS; i++)
            if (mem0[i])
                fprintf(f, "W %08" PRIx32 " %08" PRIx32 "\n", MEM_BASE + 4u * i, mem0[i]);
        for (uint32_t i = 0; i < MEM_WORDS; i++)
            if (mem0[i] != mem1[i])
                fprintf(f, "X %08" PRIx32 " %08" PRIx32 "\n", MEM_BASE + 4u * i, mem1[i]);
        const struct sgpu_xf_stat *s = &st.s;
        uint32_t c[21] = { st.units, st.clips, 0, s->vertices, s->ovf_in, s->ovf_mat, s->bad_w, s->bad_near, s->bad_guard,
                           s->far_clamp, s->faces, s->culled, s->outside, s->clip, s->order_ovf, st.err, st.idx_bad,
                           st.lost, st.objects, 0, 0 };
        fprintf(f, "S");
        for (int i = 0; i < 21; i++)
            fprintf(f, " %08" PRIx32, c[i]);
        fprintf(f, "\n");
    }
    free(work);
    free(mem0);
    free(mem1);
}

int main(int argc, char **argv)
{
    const char *mode = "job", *out = NULL;
    unsigned n = 100;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-m") && i + 1 < argc)
            mode = argv[++i];
        else if (!strcmp(argv[i], "-n") && i + 1 < argc)
            n = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc)
            rs ^= strtoull(argv[++i], NULL, 0) * 0x9E3779B97F4A7C15ull;
        else if (!strcmp(argv[i], "-A") && i + 1 < argc)
            valpha = (int)strtoul(argv[++i], NULL, 0), hw.valpha = valpha == 1;
        else if (!strcmp(argv[i], "-T") && i + 1 < argc)
            atest = (int)strtoul(argv[++i], NULL, 0), hw.alpha_test = atest == 1;
        else if (!strcmp(argv[i], "-C") && i + 1 < argc)
            clipm = (int)strtoul(argv[++i], NULL, 0), hw.cliplist = hw.clipx = clipm == 1;
        else if (!strcmp(argv[i], "-E") && i + 1 < argc)
            extm = (int)strtoul(argv[++i], NULL, 0), hw.light_spec = extm == 1;
        else if (!strcmp(argv[i], "-F") && i + 1 < argc)   /* with -E 1 */
            fullm = (int)strtoul(argv[++i], NULL, 0), hw.light_full = fullm == 1;
        else if (!strcmp(argv[i], "-G") && i + 1 < argc)   /* with -E 1 */
            fogm = (int)strtoul(argv[++i], NULL, 0), hw.fog = fogm == 1;
        else if (!strcmp(argv[i], "-O") && i + 1 < argc)   /* with -X 1 */
            pofsm = (int)strtoul(argv[++i], NULL, 0), hw.pofs = pofsm == 1;
        else if (!strcmp(argv[i], "-Q") && i + 1 < argc)   /* with -G 1 */
            fogxm = (int)strtoul(argv[++i], NULL, 0), hw.fog_exp = fogxm == 1 || fogxm == 3;
        else if (!strcmp(argv[i], "-X") && i + 1 < argc)
            rastm = (int)strtoul(argv[++i], NULL, 0), hw.raster = rastm == 1;
        else if (!strcmp(argv[i], "-Y") && i + 1 < argc)
            copym = (int)strtoul(argv[++i], NULL, 0), hw.copy = copym == 1;
        else if (!strcmp(argv[i], "-Z") && i + 1 < argc)
            zfunc = (int)strtoul(argv[++i], NULL, 0), hw.zfunc = zfunc == 1;
        else if (!strcmp(argv[i], "-w") && i + 1 < argc)
            hw.coord_w = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-l") && i + 1 < argc)
            hw.lights = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-v") && i + 1 < argc)
            hw.light_v = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-f") && i + 1 < argc)
            hw.light_f = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-t") && i + 1 < argc)
            hw.two_side = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-S") && i + 1 < argc)
            hw.vstore_log2 = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-B") && i + 1 < argc)
            face_big = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-K") && i + 1 < argc)
            kvert = (int)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-P") && i + 1 < argc)
            forcem = (int)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-R"))
            resv_hi = 1;
        else if (argv[i][0] != '-')
            out = argv[i];
        else {
            fprintf(stderr, "usage: sgpu_xf_hwvec [-m light|vpass|job] [-n N] [-s SEED] [-w 25|32] [-l LIGHTS] "
                            "[-v 0|1] [-f 0|1] [-t 0|1] [-S VSTORE_LOG2] [-A 0|1|2] [-T 0|1|2] [-Z 0|1|2] [-C 0|1|2] [-E 0|1|2] [-X 0|1|2] [-O 0|1|2] [-R] [-B PERCENT] [-K COUNT] [-P MASK] OUT.txt\n");
            return 2;
        }
    }
    if (!out) {
        fprintf(stderr, "sgpu_xf_hwvec: no output file\n");
        return 2;
    }
    FILE *f = fopen(out, "w");
    if (!f) {
        perror(out);
        return 1;
    }
    fprintf(f, "# sgpu_xf_hwvec -m %s: coord_w %u lights %u light_v %u light_f %u two_side %u vstore 2^%u\n", mode,
            hw.coord_w, hw.lights, hw.light_v, hw.light_f, hw.two_side, hw.vstore_log2);
    if (!strcmp(mode, "light"))
        gen_light(f, n);
    else if (!strcmp(mode, "vpass"))
        gen_vpass(f, n);
    else
        gen_job(f, n);
    fclose(f);
    return 0;
}
