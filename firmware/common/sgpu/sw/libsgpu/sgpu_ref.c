/* -----------------------------------------------------------------------------
 * File       : sgpu_ref.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Description: Software back end of libsgpu: the reference renderer
 *              (doc/ARCHITECTURE.md sections 17.2 and 20.1). It renders a
 *              display list into an overlay image (ARGB8888 premultiplied,
 *              one word for each pixel, row by row). The hardware must give
 *              the same overlay, bit for bit.
 *
 *              The renderer draws the entries in the draw order of
 *              sgpu_list.h (order, then the list position) with the blend
 *              "over" of the line buffer. The entries do not have to be
 *              sorted by y0 for the renderer.
 *
 *              Format v2 and v3: the renderer walks the list by
 *              units, as the list fetcher does (sgpu_units()). An entry with
 *              a unit after unit 0 that is not SGPU_OP_CONT is dropped, and
 *              the walk continues at that unit. An entry that the unit limit
 *              cuts is dropped, and the list ends. Unknown ops skip 1 unit.
 *              TRAP with SGPU_F_S: on line ym the edge of the side gets x3
 *              and the change dx3. TRI: the result of the hardware triangle
 *              setup sgpu_tri_hw() with the width and height of the render
 *              (the TRAP of sgpu_tri_setup_s(), SGPU_F_CULL with
 *              sgpu_tri_cull(); TRI with SGPU_F_Z or SGPU_F_G: the Z and G
 *              units of the planes of sgpu_tri_planes()).
 *              TRAP with SGPU_F_Z: a Z image of the frame, each value
 *              starts at 0xFFFF (the same as the Z line of the hardware,
 *              because the pixels of a line get the entries in the same
 *              draw order). depth = P >> 16 of the Z plane at the pixel, the
 *              pixel is drawn only if depth < Z, and with SGPU_F_ZW Z becomes
 *              depth. TRAP with SGPU_F_G: the pixel color is (alpha of the
 *              flat color, clamp((int32_t)P >> 16, 0, 255) of the 3 color
 *              planes). sgpu_ref_render_caps() renders as a hardware without
 *              some options (sgpu_core generics, SGPU_CAPS_*): the Z or G
 *              units are then skipped, TRI and TRAP with SGPU_F_S are
 *              dropped, TRI with SGPU_F_Z or SGPU_F_G of an option that is
 *              off are dropped. The TRAP edges use the DDA of
 *              the hardware (sgpu_list.h): 32-bit wrap of xl + k * dxl, then
 *              ceil(L / 65536) in 64 bits. The hardware starts a TRAP on
 *              line y0 only if the list is sorted by y0 (sgpu_list_build).
 * -------------------------------------------------------------------------- */
#include <stdlib.h>
#include <string.h>

#include "sgpu_ref.h"
#include "sgpu_tri.h"

static unsigned div255(unsigned x)
{
    unsigned t = x + 128u;
    return (t + (t >> 8)) >> 8;
}

uint32_t sgpu_ref_over(uint32_t src, uint32_t dst)
{
    unsigned inv = 255u - (src >> 24);
    uint32_t out = 0;
    for (int s = 0; s < 32; s += 8) {
        unsigned v = ((src >> s) & 0xFFu) + div255(((dst >> s) & 0xFFu) * inv);
        if (v > 255u)
            v = 255u;
        out |= (uint32_t)v << s;
    }
    return out;
}

/* G_BLEND_FULL (sgpu_blend_factors.vhd): code 1 + 8 * src + dst of sgpu_list.h */
static unsigned bf_factor(unsigned mode, unsigned s, unsigned d, unsigned sa, unsigned da, int alpha)
{
    switch (mode) {
    case 0: return 0;
    case 1: return 255;
    case 2: return s;
    case 3: return 255 - s;
    case 4: return sa;
    case 5: return 255 - sa;
    case 6: return da;
    case 7: return 255 - da;
    case 8: return d;
    case 9: return 255 - d;
    case 10: return alpha ? 255 : (sa < 255 - da ? sa : 255 - da);
    default: return 0;
    }
}

uint32_t sgpu_ref_blend_code(uint32_t src, uint32_t dst, unsigned code)
{
    static const unsigned src_mode[9] = { 0, 1, 4, 5, 6, 7, 8, 9, 10 };   /* f_blend_src */
    if (code == 0 || code > 72)
        return sgpu_ref_over(src, dst);
    unsigned fs = src_mode[(code - 1) / 8], fd = (code - 1) % 8;
    unsigned sa = src >> 24, da = dst >> 24;
    uint32_t out = 0;
    for (int k = 0; k < 4; k++) {
        unsigned sc = (src >> (8 * k)) & 0xFFu, dc = (dst >> (8 * k)) & 0xFFu;
        unsigned t = sc * bf_factor(fs, sc, dc, sa, da, k == 3) + dc * bf_factor(fd, sc, dc, sa, da, k == 3);
        unsigned v = t >= 255u * 255u ? 255u : div255(t);
        out |= (uint32_t)v << (8 * k);
    }
    return out;
}

static const uint32_t *tex_words;
static unsigned tex_wbits = 8, tex_hbits = 6;

void sgpu_ref_set_texture(const uint32_t *words, unsigned wbits, unsigned hbits)
{
    tex_words = words, tex_wbits = wbits, tex_hbits = hbits;
}

static int tex_a4;

void sgpu_ref_set_texture_a4(int a4)
{
    tex_a4 = a4;
}

static int pattern_on;

void sgpu_ref_set_pattern(int on)
{
    pattern_on = on;
}

/* G_PATTERN: the coverage 0 .. 15 of the pattern of mode word m at (u, v) (rtl/fill/sgpu_pattern_pkg.vhd) */
unsigned sgpu_ref_pattern(unsigned u, unsigned v, unsigned m)
{
    static const unsigned char bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    unsigned k = (m >> 5) & 7u, w = (m >> 8) & 31u, dir = (m >> 3) & 3u, mk = (1u << k) - 1u;
    u &= 0xFFFFu, v &= 0xFFFFu;
    unsigned cu = u & mk, cv = v & mk, cs = (u + v) & mk, cd = (u - v) & mk;
    unsigned b = bayer[(v & 3u) * 4u + (u & 3u)];
    int on = 0;
    switch (m & 7u) {
    case 1: on = ((u >> k) ^ (v >> k)) & 1u; break;
    case 2: on = (dir == 0 ? cu : dir == 1 ? cv : dir == 2 ? cs : cd) < w; break;
    case 3: on = cu < w || cv < w; break;
    case 4: on = dir == 0 ? cs < w : dir == 1 ? cd < w : (cs < w || cd < w); break;
    case 5: on = cu < w && cv < w; break;
    case 6: on = b < w; break;
    default: {
        int g = (int16_t)u >> k;
        g = g < 0 ? 0 : g > 16 ? 16 : g;
        if (m & 8u) {
            unsigned t = g < 15 ? (unsigned)g : 15u;
            return m & (1u << 13) ? 15u - t : t;
        }
        on = b < (unsigned)g;
    }
    }
    if (m & (1u << 13))
        on = !on;
    return on ? 15u : 0u;
}

/* the coverage 0 .. 15 of a texel (one-bit texture: 0 or 15) */
static unsigned texel(uint32_t pu, uint32_t pv)
{
    unsigned u = (pu >> 16) & ((1u << tex_wbits) - 1u), v = (pv >> 16) & ((1u << tex_hbits) - 1u);
    unsigned i = (v << tex_wbits) | u;
    if (tex_a4)
        return (tex_words[i >> 3] >> (4u * (i & 7u))) & 15u;
    return (tex_words[i >> 5] >> (i & 31u)) & 1u ? 15u : 0u;
}

struct item {
    unsigned order;
    size_t pos;
};

static int cmp_item(const void *a, const void *b)
{
    const struct item *x = a, *y = b;
    if (x->order != y->order)
        return x->order < y->order ? -1 : 1;
    return x->pos < y->pos ? -1 : (x->pos > y->pos);
}

/* floor(v / 65536) for negative v too (no right shift of a negative value) */
static int64_t floor_div65536(int64_t v)
{
    return v >= 0 ? v / 65536 : -((-v + 65535) / 65536);
}

static void draw_rect(const struct sgpu_entry *e, unsigned width, unsigned height, uint32_t *ovl)
{
    unsigned x1 = sgpu_x1(e) < width ? sgpu_x1(e) : width;
    unsigned y1 = sgpu_y1(e) < height ? sgpu_y1(e) : height;
    for (unsigned y = sgpu_y0(e); y < y1; y++)
        for (unsigned x = sgpu_x0(e); x < x1; x++)
            ovl[(size_t)y * width + x] = sgpu_ref_over(e->w[3], ovl[(size_t)y * width + x]);
}

/* Z image of the frame (NULL: no TRAP with an active Z unit). Each line starts with 0xFFFF, as the
 * Z line of the hardware: one Z value for each pixel of the frame is the same, because the draw order
 * of the pixels of one line is the same. */
struct zctx {
    uint16_t *z;
    uint8_t *stencil;
    unsigned caps;
};

/* the depth function (SGPU_ZF_*) of a pixel with depth d against the Z value z; always with the option G_ZFUNC
 * (lists for a hardware without it have 0 in the bits) */
static int z_pass(unsigned func, unsigned d, unsigned z)
{
    switch (func) {
    case SGPU_ZF_LEQUAL: return d <= z;
    case SGPU_ZF_EQUAL: return d == z;
    case SGPU_ZF_GREATER: return d > z;
    case SGPU_ZF_GEQUAL: return d >= z;
    case SGPU_ZF_NOTEQUAL: return d != z;
    case SGPU_ZF_ALWAYS: return 1;
    default: return d < z;
    }
}

static uint32_t logic_pixel(unsigned op, uint32_t s, uint32_t d)
{
    switch (op & 15u) {
    case 0: return 0;
    case 1: return s & d;
    case 2: return s & ~d;
    case 3: return s;
    case 4: return ~s & d;
    case 5: return d;
    case 6: return s ^ d;
    case 7: return s | d;
    case 8: return ~(s | d);
    case 9: return ~(s ^ d);
    case 10: return ~d;
    case 11: return s | ~d;
    case 12: return ~s;
    case 13: return ~s | d;
    case 14: return ~(s & d);
    default: return UINT32_MAX;
    }
}

/* n-bit stencil (G_STENCIL_BITS > 1): the state table of the frame, 16 entries of two words (sgpu_list.h) */
static const uint32_t *st_tab;
static unsigned st_bits = 1;

void sgpu_ref_set_stencil_table(const uint32_t *words, unsigned bits)
{
    st_tab = words;
    st_bits = words && bits > 1 ? bits : 1;
}

static int stencil_test(uint8_t old, unsigned control)
{
    if (st_bits > 1) {
        const uint32_t *w = &st_tab[2u * (control & 15u)];
        unsigned m = (1u << st_bits) - 1u, vm = (w[0] >> 8) & m;
        unsigned a = w[0] & m & vm, b = old & vm;
        switch ((w[0] >> 24) & 7u) {
        case 0: return 0;
        case 1: return a < b;
        case 2: return a == b;
        case 3: return a <= b;
        case 4: return a > b;
        case 5: return a != b;
        case 6: return a >= b;
        default: return 1;
        }
    }
    return (control >> (6u + (old & 1u))) & 1u;
}

/* which: 0 stencil fail, 1 depth fail, 2 pass */
static void stencil_op(uint8_t *value, unsigned control, unsigned which)
{
    if (st_bits > 1) {
        const uint32_t *w = &st_tab[2u * (control & 15u)];
        unsigned m = (1u << st_bits) - 1u, wm = (w[0] >> 16) & m, o = *value, r = o;
        uint64_t all = (uint64_t)w[1] << 32 | w[0];
        switch ((unsigned)(all >> (27u + 3u * which)) & 7u) {
        case 1: r = 0; break;
        case 2: r = w[0] & m; break;
        case 3: r = o < m ? o + 1u : o; break;
        case 4: r = o ? o - 1u : 0u; break;
        case 5: r = ~o & m; break;
        default: break;
        }
        *value = (uint8_t)((o & ~wm) | (r & wm));
        return;
    }
    switch ((control >> (4u - 2u * which)) & 3u) {
    case 1: *value = 0; break;
    case 2: *value = (uint8_t)((control >> 8) & 1u); break;
    case 3: *value ^= 1u; break;
    default: break;
    }
}

static void draw_trap_rows(const struct sgpu_entry *e, unsigned width, unsigned first, unsigned end,
                           uint32_t *ovl, const struct zctx *zc)
{
    unsigned top = sgpu_y0(e);
    unsigned y0 = top > first ? top : first;
    unsigned y1 = sgpu_y1(e) < end ? sgpu_y1(e) : end;
    if (y0 >= y1)
        return;
    uint32_t argb = sgpu_trap_color(e);
    uint32_t l = (uint32_t)sgpu_trap_xl(e), r = (uint32_t)sgpu_trap_xr(e);
    uint32_t dl = (uint32_t)sgpu_trap_dxl(e), dr = (uint32_t)sgpu_trap_dxr(e);
    int sw = (sgpu_flags(e) & SGPU_F_S) != 0;
    unsigned scissor_word = sw ? e[2].w[3] & 0x7FFFFFu : 0;
    unsigned clip_x0 = scissor_word & (1u << 22) ? scissor_word & 0x7FFu : 0;
    unsigned clip_x1 = scissor_word & (1u << 22) ? (scissor_word >> 11) & 0x7FFu : width;
    if (clip_x0 > width) clip_x0 = width;
    if (clip_x1 > width) clip_x1 = width;
    unsigned ym = sw ? sgpu_trap_ym(e) : 0;
    l += (y0 - top) * dl;
    r += (y0 - top) * dr;
    if (sw && y0 > ym) {
        uint32_t slope = (uint32_t)sgpu_trap_dx3(e);
        uint32_t x = (uint32_t)sgpu_trap_x3(e) + (y0 - ym) * slope;
        if (sgpu_trap_side(e))
            r = x, dr = slope;
        else
            l = x, dl = slope;
    }
    /* Z and G units: only with the option (caps), else the unit is skipped (flat color, no Z) */
    int zt = (sgpu_flags(e) & SGPU_F_Z) && (zc->caps & SGPU_CAPS_ZBUFFER) && zc->z;
    int zw = zt && (sgpu_flags(e) & SGPU_F_ZW);
    unsigned stencil = (e[1].w[0] >> 14) & 0x3FFu;
    int depth_never = (e[1].w[0] & (1u << 13)) != 0;
    int st = (stencil & (1u << 9)) && zc->stencil;
    unsigned zfunc = (sgpu_flags(e) & SGPU_F_ZFUNC) >> SGPU_F_ZFUNC_SH;
    int g = (sgpu_flags(e) & SGPU_F_G) && (zc->caps & SGPU_CAPS_GOURAUD);
    /* no texture and no pattern set: no G_TEXTURE, no G_PATTERN (bit 12 ignored) */
    int tex = g && (e[1].w[0] & SGPU_TRAP_TEX) && (tex_words || pattern_on);
    unsigned keep = sgpu_trap_preserved(e);
    uint32_t protected_bytes = 0;
    for (unsigned k = 0; k < 4; k++)
        if (keep & (1u << k))
            protected_bytes |= 255u << (8 * k);
    struct sgpu_plane zp = { 0, 0, 0 }, gp[3] = { {0} };
    if (zt)
        zp = sgpu_trap_plane(e, sgpu_trap_z_unit(e));
    if (g)
        for (unsigned k = 0; k < 3; k++)
            gp[k] = sgpu_trap_plane(e, sgpu_trap_g_unit(e) + k);
    /* the hardware adds dxl and dxr once for each line (32-bit wrap) */
    for (unsigned y = y0; y < y1; y++, l += dl, r += dr) {
        if (sw && y == ym) {
            /* edge switch: the edge of the side starts again with x3 and dx3 */
            if (sgpu_trap_side(e)) {
                r = (uint32_t)sgpu_trap_x3(e);
                dr = (uint32_t)sgpu_trap_dx3(e);
            } else {
                l = (uint32_t)sgpu_trap_x3(e);
                dl = (uint32_t)sgpu_trap_dx3(e);
            }
        }
        int64_t xs = floor_div65536((int64_t)(int32_t)l + 0xFFFF);
        int64_t xe = floor_div65536((int64_t)(int32_t)r + 0xFFFF);
        int64_t x0 = xs > (int64_t)clip_x0 ? xs : clip_x0;
        int64_t x1 = xe < (int64_t)clip_x1 ? xe : (int64_t)clip_x1;
        for (int64_t x = x0; x < x1; x++) {
            size_t i = (size_t)(y - first) * width + (size_t)x;
            unsigned t4 = 15u;
            if (tex) {
                uint32_t pu = sgpu_plane_at(&gp[0], (unsigned)x, y), pv = sgpu_plane_at(&gp[1], (unsigned)x, y);
                unsigned mode = (sgpu_plane_at(&gp[2], (unsigned)x, y) >> 16) & 0xFFFFu;
                if (pattern_on && (mode & 7u))
                    t4 = sgpu_ref_pattern(pu >> 16, pv >> 16, mode);
                else if (tex_words)
                    t4 = texel(pu, pv);
            }
            if (!t4)
                continue;
            if (st && !stencil_test(zc->stencil[i], stencil)) {
                stencil_op(&zc->stencil[i], stencil, 0);
                continue;
            }
            uint32_t src = argb;
            int depth_pass = !depth_never;
            if (zt) {
                /* Z test: depth = P >> 16, the pixel passes if depth FUNC Z (LESS: depth < Z) */
                unsigned d = sgpu_plane_depth(sgpu_plane_at(&zp, (unsigned)x, y));
                depth_pass = depth_pass && z_pass(zfunc, d, zc->z[i]);
            }
            if (!depth_pass) {
                if (st)
                    stencil_op(&zc->stencil[i], stencil, 1);
                continue;
            }
            if (st)
                stencil_op(&zc->stencil[i], stencil, 2);
            if (zw) {
                unsigned d = sgpu_plane_depth(sgpu_plane_at(&zp, (unsigned)x, y));
                zc->z[i] = (uint16_t)d;
            }
            if (g && !tex)
                /* color planes: R, G, B for each pixel, alpha of the flat color */
                src = (argb & 0xFF000000u) | sgpu_plane_channel(sgpu_plane_at(&gp[0], (unsigned)x, y)) << 16
                      | sgpu_plane_channel(sgpu_plane_at(&gp[1], (unsigned)x, y)) << 8
                      | sgpu_plane_channel(sgpu_plane_at(&gp[2], (unsigned)x, y));
            if (tex && (tex_a4 || pattern_on) && sgpu_trap_blend_code(e) && !(e[1].w[0] & SGPU_TRAP_LOGIC)) {
                /* G_TEX_A4: source alpha A * t * 17 / 255 for the blend factors */
                uint32_t x2 = (src >> 24) * t4 * 17u + 128u;
                src = (src & 0xFFFFFFu) | ((x2 + (x2 >> 8)) >> 8) << 24;
            }
            uint32_t dst = ovl[i];
            uint32_t result = (e[1].w[0] & SGPU_TRAP_LOGIC) ? logic_pixel(e[1].w[0], src, dst)
                                                           : sgpu_ref_blend_code(src, dst, sgpu_trap_blend_code(e));
            ovl[i] = (result & ~protected_bytes) | (dst & protected_bytes);
        }
    }
}

static void draw_trap(const struct sgpu_entry *e, unsigned width, unsigned height, uint32_t *ovl,
                      const struct zctx *zc)
{
    draw_trap_rows(e, width, 0, height, ovl, zc);
}

/* a TRI entry as it is, a PTRI entry unpacked into t (as the list fetcher) */
static const struct sgpu_entry *tri_of(const struct sgpu_entry *e, struct sgpu_entry t[SGPU_TRI_MAX_UNITS])
{
    if (sgpu_op(e) != SGPU_OP_PTRI)
        return e;
    sgpu_tri_unpack(t, e);
    return t;
}

static int is_tri(const struct sgpu_entry *e) { return sgpu_op(e) == SGPU_OP_TRI || sgpu_op(e) == SGPU_OP_PTRI; }

static void draw_tri(const struct sgpu_entry *e, unsigned width, unsigned height, uint32_t *ovl,
                     const struct zctx *zc)
{
    /* the hardware triangle setup (sgpu_tri_hw): TRAP with S, Z and G units */
    struct sgpu_entry t[SGPU_TRI_ZG_MAX_UNITS], u[SGPU_TRI_MAX_UNITS];
    if (sgpu_tri_hw(t, tri_of(e, u), zc->caps, width, height))
        draw_trap(t, width, height, ovl, zc);
}

static void draw_poly(const struct sgpu_entry *e, unsigned width, unsigned height, uint32_t *ovl,
                      const struct zctx *zc)
{
    /* the hardware polygon setup (sgpu_poly_hw): TRAP entries at the place of the POLY entry */
    struct sgpu_entry t[SGPU_POLY_HW_MAX_UNITS];
    int u = sgpu_poly_hw(t, e, zc->caps, width, height);
    for (int k = 0; k < u; k += (int)sgpu_units(&t[k]))
        draw_trap(&t[k], width, height, ovl, zc);
}

/* The entry at list[i] (the list fetcher): returns the number of units that the walk takes
 * (0: the unit limit cuts the entry, the list ends), *obj = 1 if it is an object. Without
 * SGPU_CAPS_HW_SETUP, TRI entries and TRAP entries with SGPU_F_S are dropped (all units). TRI
 * entries with SGPU_F_Z without SGPU_CAPS_ZBUFFER or with SGPU_F_G without SGPU_CAPS_GOURAUD are
 * dropped. */
static size_t entry_at(const struct sgpu_entry *list, size_t i, size_t max_units, unsigned caps, int *obj)
{
    unsigned op = sgpu_op(&list[i]);
    *obj = 0;
    if (op == SGPU_OP_RECT) {
        *obj = 1;
        return 1;
    }
    if (op == SGPU_OP_POLY && !(caps & SGPU_CAPS_HW_POLY))
        return 1;                      /* POLY without the option: an unknown op */
    if (op == SGPU_OP_POLY && sgpu_flags(&list[i])
        && (caps & (SGPU_CAPS_POLY_Z | SGPU_CAPS_ZBUFFER)) != (SGPU_CAPS_POLY_Z | SGPU_CAPS_ZBUFFER))
        return 1;                      /* POLY with flags without G_POLY_Z: 1 unit, dropped */
    if (op == SGPU_OP_PTRI && !(caps & SGPU_CAPS_PACK_TRI))
        return 1;                      /* PTRI without the option: an unknown op */
    if (op != SGPU_OP_TRAP && !is_tri(&list[i]) && op != SGPU_OP_POLY)
        return 1;                      /* unknown op or stray CONT: skip 1 unit */
    unsigned nu = sgpu_units(&list[i]);
    for (unsigned k = 1; k < nu; k++) {
        if (i + k >= max_units)
            return 0;                  /* cut by the unit limit: dropped, then END */
        if (sgpu_op(&list[i + k]) != SGPU_OP_CONT)
            return k;                  /* bad unit: drop, continue at unit k */
    }
    if (!(caps & SGPU_CAPS_HW_SETUP) && (is_tri(&list[i]) || (sgpu_flags(&list[i]) & SGPU_F_S)))
        return nu;                     /* no hardware setup: dropped */
    if (is_tri(&list[i]) && (((sgpu_flags(&list[i]) & SGPU_F_Z) && !(caps & SGPU_CAPS_ZBUFFER))
                              || ((sgpu_flags(&list[i]) & SGPU_F_G) && !(caps & SGPU_CAPS_GOURAUD))))
        return nu;                     /* TRI with Z or G without the option: dropped */
    if (op == SGPU_OP_POLY && nu == 1)
        return 1;                      /* POLY with a bad n or flags: 1 unit, dropped */
    *obj = 1;
    return nu;
}

int sgpu_ref_render_caps(const struct sgpu_entry *list, size_t max_units, unsigned width, unsigned height,
                         uint32_t *ovl, unsigned caps)
{
    /* walk by units (as the list fetcher): first count the objects */
    size_t i = 0, n = 0, u;
    int obj, zuse = 0, stencil_use = 0;
    while (i < max_units && sgpu_op(&list[i]) != SGPU_OP_END
           && (u = entry_at(list, i, max_units, caps, &obj)) > 0) {
        n += (size_t)obj;
        zuse |= obj && (sgpu_flags(&list[i]) & SGPU_F_Z)
                && (sgpu_op(&list[i]) == SGPU_OP_TRAP || is_tri(&list[i])
                    || sgpu_op(&list[i]) == SGPU_OP_POLY);
        /* bit 23 of word 0 of unit 1 (TRI: raster field, SGPU_CAPS3_RASTER; PTRI: only in its raster unit) */
        stencil_use |= obj && (sgpu_op(&list[i]) == SGPU_OP_TRAP || sgpu_op(&list[i]) == SGPU_OP_TRI
                               || (sgpu_op(&list[i]) == SGPU_OP_PTRI && (sgpu_flags(&list[i]) & SGPU_F_R)))
                       && ((list[i + 1].w[0] >> 14) & (1u << 9));
        i += u;
    }
    size_t units = i;
    memset(ovl, 0, (size_t)width * height * sizeof(*ovl));
    struct item *it = malloc((n ? n : 1) * sizeof(*it));
    struct zctx zc = { NULL, NULL, caps };
    if (stencil_use)
        zc.stencil = calloc((size_t)width * height, sizeof(*zc.stencil));
    if (zuse && (caps & SGPU_CAPS_ZBUFFER)) {
        zc.z = malloc((size_t)width * height * sizeof(*zc.z));
        if (zc.z)
            for (size_t k = 0; k < (size_t)width * height; k++)
                zc.z[k] = 0xFFFFu;
    }
    if (!it || (zuse && (caps & SGPU_CAPS_ZBUFFER) && !zc.z) || (stencil_use && !zc.stencil)) {
        free(it);
        free(zc.z);
        free(zc.stencil);
        return -1;
    }
    n = 0;
    for (i = 0; i < units; i += u) {
        u = entry_at(list, i, max_units, caps, &obj);
        if (obj) {
            it[n].order = sgpu_order(&list[i]);
            it[n++].pos = i;
        }
    }
    qsort(it, n, sizeof(*it), cmp_item);
    for (i = 0; i < n; i++) {
        const struct sgpu_entry *e = &list[it[i].pos];
        if (sgpu_op(e) == SGPU_OP_RECT)
            draw_rect(e, width, height, ovl);
        else if (is_tri(e))
            draw_tri(e, width, height, ovl, &zc);
        else if (sgpu_op(e) == SGPU_OP_POLY)
            draw_poly(e, width, height, ovl, &zc);
        else
            draw_trap(e, width, height, ovl, &zc);
    }
    free(it);
    free(zc.z);
    free(zc.stencil);
    return (int)units;
}

int sgpu_ref_render(const struct sgpu_entry *list, size_t max_units, unsigned width, unsigned height,
                    uint32_t *ovl)
{
    return sgpu_ref_render_caps(list, max_units, width, height, ovl, SGPU_CAPS_ALL);
}

size_t sgpu_ref_scanline_list(const struct sgpu_entry *list, size_t units, unsigned width, unsigned height,
                             unsigned caps, struct sgpu_entry *out, size_t capacity)
{
    if (!width || !height || width > SGPU_COORD_MASK || height > SGPU_COORD_MASK ||
        units > (SIZE_MAX / sizeof(struct sgpu_entry) - 1) / 3)
        return 0;
    caps &= ~(SGPU_CAPS_HW_POLY | SGPU_CAPS_POLY_Z);
    /* Expand TRI and PTRI once (at most 3 TRAP units for each unit: PTRI with 3 units, TRAP with 7), then walk only the objects active on each line. */
    struct sgpu_entry *traps = malloc((units * 3 + 1) * sizeof(*traps));
    struct item *active = malloc((units + 1) * sizeof(*active));
    uint32_t *line = malloc(width * sizeof(*line));
    struct zctx zc = { malloc(width * sizeof(*zc.z)), calloc(width, sizeof(*zc.stencil)), caps };
    size_t result = 0, count = 0;
    if (!traps || !active || !line || !zc.z)
        goto done;
    for (size_t i = 0, n; i < units; i += n) {
        int object;
        if (sgpu_op(&list[i]) == SGPU_OP_END)
            break;
        n = entry_at(list, i, units, caps, &object);
        if (!n)
            goto done;
        if (!object)
            continue;
        if (is_tri(&list[i])) {
            struct sgpu_entry t[SGPU_TRI_MAX_UNITS];
            count += (size_t)sgpu_tri_hw(traps + count, tri_of(&list[i], t), caps, width, height);
        } else {
            memcpy(traps + count, list + i, n * sizeof(*traps));
            count += n;
        }
    }
    size_t next = 0, nactive = 0, emitted = 0;
    for (unsigned y = 0; y < height; y++) {
        size_t keep = 0;
        for (size_t j = 0; j < nactive; j++)
            if (sgpu_y1(traps + active[j].pos) > y)
                active[keep++] = active[j];
        nactive = keep;
        while (next < count && sgpu_y0(traps + next) <= y) {
            const struct sgpu_entry *e = traps + next;
            if (sgpu_y1(e) > y)
                active[nactive++] = (struct item){ sgpu_order(e), next };
            next += sgpu_units(e);
        }
        qsort(active, nactive, sizeof(*active), cmp_item);
        memset(line, 0, width * sizeof(*line));
        memset(zc.z, 0xff, width * sizeof(*zc.z));
        memset(zc.stencil, 0, width * sizeof(*zc.stencil));
        for (size_t j = 0; j < nactive; j++) {
            const struct sgpu_entry *e = traps + active[j].pos;
            if (sgpu_op(e) == SGPU_OP_RECT) {
                unsigned x1 = sgpu_x1(e) < width ? sgpu_x1(e) : width;
                for (unsigned x = sgpu_x0(e); x < x1; x++)
                    line[x] = sgpu_ref_over(e->w[3], line[x]);
            } else {
                draw_trap_rows(e, width, y, y + 1, line, &zc);
            }
        }
        for (unsigned x = 0, end; x < width; x = end) {
            uint32_t color = line[x];
            for (end = x + 1; end < width && line[end] == color; end++)
                ;
            if (color) {
                if (emitted + 1 >= capacity)
                    goto done;
                out[emitted++] = sgpu_rect(x, y, end, y + 1, 0, color);
            }
        }
    }
    if (emitted < capacity) {
        out[emitted] = sgpu_end();
        result = emitted + 1;
    }
done:
    free(zc.z);
    free(zc.stencil);
    free(line);
    free(active);
    free(traps);
    return result;
}

int sgpu_ref_render_ix(const struct sgpu_entry *src, size_t len, const struct sgpu_vbank *vb,
                       unsigned width, unsigned height, uint32_t *ovl, unsigned caps)
{
    size_t cap = 0;
    for (size_t i = 0; i < len && sgpu_op(&src[i]) != SGPU_OP_END; i += sgpu_ix_units(&src[i], caps))
        cap += 7u;   /* an expanded entry has at most 7 units */
    struct sgpu_entry *l = malloc((cap + 1u) * sizeof(*l));
    if (!l)
        return -1;
    size_t u = sgpu_list_sort_ix_ref(l, cap + 1u, src, len, height, vb, caps, 0, NULL, NULL);
    int r = u ? sgpu_ref_render_caps(l, u, width, height, ovl, caps) : -1;
    free(l);
    return r;
}
