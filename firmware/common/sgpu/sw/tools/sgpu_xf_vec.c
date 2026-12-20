/* -----------------------------------------------------------------------------
 * File       : sgpu_xf_vec.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Test vectors of the transform and light unit (G_HW_XFORM,
 *              not in RTL yet) from the fixed-point model sgpu_xf.c. A later
 *              unit test bench (rtl/xform, GHDL and NVC) reads the file and
 *              compares each result of the RTL with the expected values.
 *
 *              File format (text, one record on each line, all numbers are
 *              hexadecimal without prefix, 32-bit words as 8 digits unless
 *              noted, fields separated by one space):
 *                # ...                     comment
 *                C coord_w lights          configuration (2 digits each)
 *                O <85 words>              object descriptor: m[0..3][0..3],
 *                                          ox, oy, hx, hy, dz0, dzs, dmin,
 *                                          dmax, flags, amb R G B, em R G B,
 *                                          alpha8, nlights, then for each of
 *                                          the 8 lights l0 l1 l2 d0 d1 d2
 *                                          (sign extended to 32 bits), then
 *                                          order_mode, order_base, order_max,
 *                                          key_shift
 *                V <8 words> fs = <4 words> <4 words> why
 *                                          V-pass: the PNC32 record, the
 *                                          blend source factor fs (2 digits),
 *                                          the expected OUT16 record (front),
 *                                          the expected OUT16 record (back
 *                                          bank) and the reason (1 digit,
 *                                          0 valid, sgpu_xf.h SGPU_XF_BAD_*)
 *                F x0 y0 x1 y1 x2 y2 z0 z1 z2 face = det front cull key order
 *                                          F-pass of the last object: three
 *                                          28.4 vertices, their depths, the
 *                                          face index; expected: the
 *                                          determinant (16 digits, two's
 *                                          complement), front (1 digit),
 *                                          cull (1 digit), depth key, order
 *                N p0x p0y p0z p1x p1y p1z p2x p2y p2z = nx ny nz
 *                                          face normal (G_XF_FACE_NORMAL),
 *                                          n as 4 digits each
 *                S <12 words>              the counters of struct sgpu_xf_stat
 *                                          at the end (the XF_* registers)
 *              Each object is followed by its V, F and N records.
 *
 *              Usage: sgpu_xf_vec [-s SEED] [-n VERTICES] [-w 25|32] OUT.txt
 * -------------------------------------------------------------------------- */
#include <inttypes.h>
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

static int64_t rr(int64_t lo, int64_t hi)
{
    return lo + (int64_t)(rnd64() % (uint64_t)(hi - lo + 1));
}

static void rand_obj(struct sgpu_xf_obj *o, const struct sgpu_xf_cfg *cfg)
{
    memset(o, 0, sizeof *o);
    int64_t big = (int64_t)1 << (24 + rr(0, 3));
    for (int j = 0; j < 4; j++) {
        o->m[0][j] = (int32_t)rr(-big, big);
        o->m[1][j] = (int32_t)rr(-big, big);
        o->m[2][j] = (int32_t)rr(-(1 << 17), 1 << 17);
    }
    unsigned sc = cfg->coord_w >= 32 ? (unsigned)rr(0, 7) : 0;
    for (int j = 0; j < 3; j++)
        o->m[3][j] = (int32_t)rr(-(1 << 12), 1 << 12) >> sc;
    o->m[3][3] = (int32_t)rr(1 << 16, (int64_t)1 << 26);
    o->m[2][3] = (int32_t)rr(-(o->m[3][3] / 2), o->m[3][3] / 2);
    if (rr(0, 15) == 0)   /* a class with overflow: large entries everywhere */
        for (int r = 0; r < 4; r++)
            for (int j = 0; j < 4; j++)
                o->m[r][j] = (int32_t)rnd64();
    o->ox = (int32_t)rr(0, 1920 * 16);
    o->oy = (int32_t)rr(0, 1080 * 16);
    o->hx = 960 << 16;
    o->hy = 540 << 16;
    o->dz0 = 0x7FFF0000u;
    o->dzs = (int32_t)rr(-0x7FFE0000, 0x7FFE0000);
    o->dmin = 65536;
    o->dmax = 0xFFFE0000u;
    o->flags = (uint32_t)rnd64() & (SGPU_XF_O_LIGHT_V | SGPU_XF_O_CMAT | SGPU_XF_O_TWO_SIDE | SGPU_XF_O_FRONT_CW |
                                    SGPU_XF_O_CULL_BACK | SGPU_XF_O_CULL_FRONT);
    for (int c = 0; c < 3; c++) {
        o->amb[c] = (uint16_t)rr(0, 0xFFFF);
        o->em[c] = (uint16_t)rr(0, 0x4000);
    }
    o->alpha8 = (uint8_t)rnd64();
    o->nlights = (uint8_t)rr(0, cfg->lights);
    for (unsigned l = 0; l < SGPU_XF_LIGHTS_MAX; l++)
        for (int c = 0; c < 3; c++) {
            o->light[l].l[c] = (int16_t)rr(-32768, 32767);
            o->light[l].d[c] = (uint16_t)rr(0, 0xFFFF);
        }
    o->order_mode = (unsigned)rr(0, 2);
    o->order_base = (uint32_t)rr(0, 0xEFFF);
    o->order_max = 0xEFFF;
    o->key_shift = (unsigned)rr(0, 4);
}

int main(int argc, char **argv)
{
    unsigned long n = 20000;
    struct sgpu_xf_cfg cfg = sgpu_xf_cfg_default();
    const char *outp = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc)
            n = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc)
            rs = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc)
            cfg.coord_w = (unsigned)strtoul(argv[++i], NULL, 0);
        else if (argv[i][0] != '-')
            outp = argv[i];
        else
            outp = NULL, i = argc;
    }
    if (!outp || (cfg.coord_w != 25 && cfg.coord_w != 32)) {
        fprintf(stderr, "usage: %s [-s SEED] [-n VERTICES] [-w 25|32] OUT.txt\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(outp, "w");
    if (!f) {
        perror(outp);
        return 1;
    }
    fprintf(f, "# sgpu_xf_vec: test vectors of sgpu_xf.c (format in sw/tools/sgpu_xf_vec.c)\n");
    fprintf(f, "C %02x %02x\n", cfg.coord_w, cfg.lights);
    struct sgpu_xf_obj o;
    struct sgpu_xf_stat st = { 0 };
    unsigned long nv = 0, nvalid = 0;
    while (nv < n) {
        rand_obj(&o, &cfg);
        fprintf(f, "O");
        for (int r = 0; r < 4; r++)
            for (int j = 0; j < 4; j++)
                fprintf(f, " %08" PRIx32, (uint32_t)o.m[r][j]);
        fprintf(f, " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32
                   " %08" PRIx32 " %08" PRIx32,
                (uint32_t)o.ox, (uint32_t)o.oy, (uint32_t)o.hx, (uint32_t)o.hy, o.dz0, (uint32_t)o.dzs, o.dmin,
                o.dmax, o.flags);
        for (int c = 0; c < 3; c++)
            fprintf(f, " %08x", o.amb[c]);
        for (int c = 0; c < 3; c++)
            fprintf(f, " %08x", o.em[c]);
        fprintf(f, " %08x %08x", o.alpha8, o.nlights);
        for (unsigned l = 0; l < SGPU_XF_LIGHTS_MAX; l++) {
            for (int c = 0; c < 3; c++)
                fprintf(f, " %08" PRIx32, (uint32_t)(int32_t)o.light[l].l[c]);
            for (int c = 0; c < 3; c++)
                fprintf(f, " %08x", o.light[l].d[c]);
        }
        fprintf(f, " %08x %08" PRIx32 " %08" PRIx32 " %08x\n", o.order_mode, o.order_base, o.order_max, o.key_shift);
        uint32_t outs[64][4];
        unsigned nout = 0;
        unsigned cnt = (unsigned)rr(1, 64);
        for (unsigned k = 0; k < cnt; k++, nv++) {
            uint32_t rec[8] = { 0 }, out[4], back[4];
            int64_t lim = ((int64_t)1 << (cfg.coord_w - 1)) - 1;
            int64_t vr = lim >> (unsigned)rr(0, 8);
            if (rr(0, 31) == 0)
                vr = INT32_MAX;   /* also values outside coord_w 25 */
            for (int j = 0; j < 3; j++)
                rec[j] = (uint32_t)(int32_t)rr(-vr, vr);
            rec[3] = (uint32_t)rnd64();
            rec[4] = (uint32_t)rnd64() & 0xFFFFu;
            rec[5] = (uint32_t)rnd64();
            unsigned fs = (rnd64() & 1) ? 255u : (unsigned)rr(0, 255);
            unsigned why = sgpu_xf_vertex(&cfg, &o, rec, fs, out, back, &st);
            nvalid += !why;
            fprintf(f, "V");
            for (int j = 0; j < 8; j++)
                fprintf(f, " %08" PRIx32, rec[j]);
            fprintf(f, " %02x =", fs);
            for (int j = 0; j < 4; j++)
                fprintf(f, " %08" PRIx32, out[j]);
            for (int j = 0; j < 4; j++)
                fprintf(f, " %08" PRIx32, back[j]);
            fprintf(f, " %u\n", why);
            if (!why)
                memcpy(outs[nout++], out, sizeof out);
        }
        for (unsigned k = 0; k + 2 < nout; k++) {
            int32_t v[3][2];
            uint32_t z[3];
            for (int j = 0; j < 3; j++) {
                v[j][0] = (int32_t)outs[k + j][0];
                v[j][1] = (int32_t)outs[k + j][1];
                z[j] = outs[k + j][2];
            }
            if (rr(0, 7) == 0)   /* degenerate: det 0 */
                v[2][0] = v[1][0], v[2][1] = v[1][1];
            uint32_t face = (uint32_t)rr(0, 0x2000);
            int64_t det = sgpu_xf_det(v[0], v[1], v[2]);
            uint32_t key = sgpu_xf_depth_key(&o, z);
            fprintf(f, "F %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32
                       " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " = %016" PRIx64 " %d %d %08" PRIx32 " %08" PRIx32 "\n",
                    (uint32_t)v[0][0], (uint32_t)v[0][1], (uint32_t)v[1][0], (uint32_t)v[1][1], (uint32_t)v[2][0],
                    (uint32_t)v[2][1], z[0], z[1], z[2], face, (uint64_t)det, sgpu_xf_front(&o, det),
                    sgpu_xf_cull(&o, det), key, sgpu_xf_order(&o, face, key, &st));
        }
        for (unsigned k = 0; k < 4; k++) {
            int32_t p[3][3];
            int64_t r = (int64_t)1 << (unsigned)rr(2, 31);
            for (int a = 0; a < 3; a++)
                for (int j = 0; j < 3; j++)
                    p[a][j] = (int32_t)rr(-r + 1, r - 1);
            int16_t nn[3];
            sgpu_xf_face_normal(p[0], p[1], p[2], nn);
            fprintf(f, "N");
            for (int a = 0; a < 3; a++)
                for (int j = 0; j < 3; j++)
                    fprintf(f, " %08" PRIx32, (uint32_t)p[a][j]);
            fprintf(f, " = %04x %04x %04x\n", (uint16_t)nn[0], (uint16_t)nn[1], (uint16_t)nn[2]);
        }
    }
    fprintf(f, "S %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", st.vertices, st.ovf_in, st.ovf_mat,
            st.bad_w, st.bad_near, st.bad_guard, st.far_clamp, st.faces, st.culled, st.outside, st.clip, st.order_ovf);
    fclose(f);
    printf("sgpu_xf_vec: %lu vertices (%lu valid), coord_w %u, counters: in %u mat %u w %u near %u guard %u far %u "
           "order %u -> %s\n",
           nv, nvalid, cfg.coord_w, st.ovf_in, st.ovf_mat, st.bad_w, st.bad_near, st.bad_guard, st.far_clamp,
           st.order_ovf, outp);
    return 0;
}
