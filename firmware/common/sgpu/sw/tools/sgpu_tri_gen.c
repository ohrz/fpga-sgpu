/* -----------------------------------------------------------------------------
 * File       : sgpu_tri_gen.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: List generator of the triangle tests (S07,
 *              doc/ARCHITECTURE.md section 21). It uses the normative
 *              triangle setup (sw/libsgpu/sgpu_tri.c) and the list builder,
 *              thus the hardware test uses the same TRAP entries as Linux.
 *              Output as sgpu_list_gen.py: OUT_BASE.bin (binary list, for the
 *              reference renderer and the board) and OUT_BASE.hex (one 32-bit
 *              word for each line, for the test bench memory).
 *
 *              Usage: sgpu_tri_gen NAME WIDTH HEIGHT SEED OUT_BASE [FORMAT]
 *                FORMAT v2   (default) 1 or 2 TRAP entries for each triangle
 *                             (sgpu_tri_setup)
 *                       s    format v3: one TRAP with the switch unit if both
 *                             parts are on the screen (sgpu_tri_setup_s)
 *                       tri  format v3: one TRI entry for each triangle
 *                             (sgpu_tri_entry, for the hardware setup)
 *                The overlay of the reference renderer is the same for the
 *                three formats.
 *                NAME  s07         fixed cases: small, large, thin, flat top
 *                                  and bottom, vertical edges, adjacent
 *                                  triangles and a fan (alpha 50 %), partly
 *                                  outside, outside, degenerate, edges with
 *                                  a large dx, rectangles mixed in
 *                      mesh:C:R    grid mesh of C x R cells (2 C R
 *                                  triangles, jitter, random diagonal), alpha
 *                                  50 %, partly outside the screen, with an
 *                                  opaque rectangle below and a translucent
 *                                  rectangle on top
 *                options (format v3, TRAP with Z and G units, sgpu_tri_setup_zg;
 *                FORMAT v2 or s selects the TRAP form; FORMAT tri: TRI
 *                entries with the Z and G units of the vertices,
 *                sgpu_tri_entry_zg; the hand-made TRAP entries stay
 *                TRAP entries):
 *                      z07         Z test cases: crossing opaque triangles
 *                                  (Z write), a triangle behind, translucent
 *                                  triangles with the Z test and no Z write,
 *                                  an opaque triangle without Z write, depth
 *                                  0 and 0xFFFF, partly outside the screen,
 *                                  hand-made planes with 32-bit wrap,
 *                                  rectangles (no Z) below and on top, in a
 *                                  random order field (no painter's order)
 *                      g07         Gouraud cases: color gradients (opaque and
 *                                  translucent), a quad of 2 triangles,
 *                                  hand-made planes out of 0 .. 255 (clamp)
 *                                  and with 32-bit wrap
 *                      zg07        the z07 cases with color gradients
 *                      zmesh:C:R   two opaque grid meshes (Z write) with
 *                                  depth gradients that cross in the middle
 *                                  of the screen, random order, and a
 *                                  translucent mesh with the Z test and no
 *                                  Z write on top
 *                      zgmesh:C:R  zmesh with color gradients
 *
 *              The tool prints the number of units and the maximum number of
 *              objects on one line. It fails if this number is more than
 *              500 (the line walker holds 512 active objects, sgpu_core G_MAX_ACTIVE).
 * -------------------------------------------------------------------------- */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgpu_tri.h"

#define MAX_UNITS  65536
#define ACTIVE_MAX 500

static struct sgpu_entry src[MAX_UNITS];
static size_t nsrc;
static unsigned ntri, nrect;
static double sx = 1, sy = 1;   /* design units (64 x 24) to pixels */

static uint32_t rs = 1;
static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 17;
    rs ^= rs << 5;
    return rs;
}

static uint32_t pm(unsigned a, unsigned r, unsigned g, unsigned b)
{
    return a << 24 | (r * a / 255) << 16 | (g * a / 255) << 8 | (b * a / 255);
}

static unsigned W, H;
static int fmt;   /* 0 v2, 1 s, 2 tri */
static int zg_g;  /* option cases: 1 adds the G units (color gradients) */

/* the entries of one triangle in the selected format */
static void emit_tri(const int32_t v[3][2], unsigned order, uint32_t argb)
{
    if (nsrc + 4 > MAX_UNITS) {
        fprintf(stderr, "too many units\n");
        exit(1);
    }
    if (fmt == 0)
        nsrc += (size_t)sgpu_tri_setup(&src[nsrc], v, order, argb, W, H);
    else if (fmt == 1)
        nsrc += (size_t)sgpu_tri_setup_s(&src[nsrc], v, order, argb, W, H);
    else
        nsrc += sgpu_tri_entry(&src[nsrc], v, order, argb, 0);
}

/* triangle in pixels (no scale) */
static void tri_px(double ax, double ay, double bx, double by, double cx, double cy, unsigned order, uint32_t argb)
{
    int32_t v[3][2] = { { (int32_t)lround(ax * 16), (int32_t)lround(ay * 16) },
                        { (int32_t)lround(bx * 16), (int32_t)lround(by * 16) },
                        { (int32_t)lround(cx * 16), (int32_t)lround(cy * 16) } };
    emit_tri((const int32_t(*)[2])v, order, argb);
    ntri++;
}

/* triangle in design units */
static void tri(double ax, double ay, double bx, double by, double cx, double cy, unsigned order, uint32_t argb)
{
    tri_px(ax * sx, ay * sy, bx * sx, by * sy, cx * sx, cy * sy, order, argb);
}

static void rect_px(int x0, int y0, int x1, int y1, unsigned order, uint32_t argb)
{
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    src[nsrc++] = sgpu_rect((unsigned)x0, (unsigned)y0, (unsigned)x1, (unsigned)y1, order, argb);
    nrect++;
}

static void rect(double x0, double y0, double x1, double y1, unsigned order, uint32_t argb)
{
    rect_px((int)(x0 * sx), (int)(y0 * sy), (int)(x1 * sx), (int)(y1 * sy), order, argb);
}

static void case_s07(void)
{
    double px = 1.0 / sx, py = 1.0 / sy;   /* one pixel in design units */
    /* large triangle and rectangles with the same order */
    tri(2, 1, 40, 3.3, 12.2, 22.7, 1, 0xFF2040C0u);
    rect(8, 6, 20, 14, 2, pm(128, 255, 0, 0));
    tri(14.3, 8.1, 26.6, 9.4, 18.1, 17.8, 2, pm(160, 0, 255, 0));   /* same order as the rectangle, later */
    /* small triangles: about 1.5 px and 0.4 px at subpixel offsets */
    for (int i = 0; i < 6; i++) {
        double x = (44 + 3 * i) * sx + i / 6.0, y = 1 * sy + i / 7.0;
        tri_px(x, y, x + 1.5, y + 0.3, x + 0.4, y + 1.6, 10, pm(255, 255, 255, 64 * (i % 4)));
        x += 0.5 * sx;
        y = 4.5 * sy + i / 5.0;
        tri_px(x, y, x + 0.4, y + 0.1, x + 0.2, y + 0.4, 10, 0xFFFFFF00u);
    }
    /* thin triangle: 0.35 px wide, long */
    {
        double ax = 30 * sx, ay = 1 * sy, bx = 62 * sx, by = 20 * sy;
        double dx = bx - ax, dy = by - ay, l = sqrt(dx * dx + dy * dy);
        tri_px(ax, ay, bx, by, ax + 0.5 * dx - dy / l * 0.35, ay + 0.5 * dy + dx / l * 0.35, 11, 0xFFFFFF00u);
    }
    /* flat top on a pixel center line, flat bottom on a pixel boundary */
    tri_px(42 * sx, 8 * sy + 0.5, 54 * sx, 8 * sy + 0.5, 48 * sx + 0.3, 13 * sy, 12, pm(200, 255, 128, 0));
    tri_px(42 * sx, 19 * sy, 54 * sx, 19 * sy, 48 * sx + 0.7, 14 * sy + 0.2, 12, pm(200, 0, 128, 255));
    /* vertical edges: left edge on pixel centers (x + 0.5), right edge on a pixel boundary */
    tri_px(56 * sx + 0.5, 9 * sy, 56 * sx + 0.5, 18 * sy + 0.5, 61 * sx + 0.25, 14 * sy, 13, 0xFF00C0C0u);
    tri_px(63 * sx, 1 * sy, 63 * sx, 7 * sy, 59 * sx + 0.3, 4 * sy + 0.1, 13, 0xFFC000C0u);
    /* adjacent triangles: quad split along the diagonal, alpha 50 % (a double pixel shows) */
    tri(22, 15, 34.2, 13.1, 35.9, 22.3, 14, pm(128, 255, 255, 255));
    tri(22, 15, 35.9, 22.3, 24.1, 23.4, 14, pm(128, 255, 255, 255));
    /* fan of 7 triangles, alpha 50 %, center on a vertex of the quad */
    {
        double cx = 8.3, cy = 18.2;
        for (int i = 0; i < 7; i++) {
            double a0 = 6.283185307179586 * i / 7 + 0.2, a1 = 6.283185307179586 * (i + 1) / 7 + 0.2;
            tri(cx, cy, cx + 6 * cos(a0), cy + 5 * sin(a0), cx + 6 * cos(a1), cy + 5 * sin(a1), 15,
                pm(128, 128 + 16 * i, 255 - 30 * i, 64));
        }
    }
    /* partly outside: left, right, top (pre-step to line 0), bottom */
    tri(-6, 2, 4, 4.3, -2, 10.6, 16, pm(220, 255, 0, 128));
    tri(58, 15, 71, 17, 62, 23.5, 16, pm(220, 128, 255, 0));
    tri(20.3, -5, 31, -2.5, 25.2, 3.7, 16, pm(220, 0, 128, 255));
    tri(30, 20.4, 38.6, 30, 26, 28, 16, pm(220, 255, 255, 0));
    /* outside: left of the screen (entry, but empty spans), far left (dropped), above (dropped) */
    tri_px(-8, 5 * sy, 0.45, 6 * sy, -3, 12 * sy, 17, 0xFFFF0000u);
    tri(-20, 5, -12, 6, -16, 12, 17, 0xFFFF0000u);
    tri(10, -9, 20, -8, 15, -2 * py, 17, 0xFFFF0000u);
    /* degenerate (collinear): no entry */
    tri(10, 10, 20, 12, 30, 14, 17, 0xFFFF0000u);
    /* edges with a large dx: almost horizontal, and one triangle of less than one line (dx clamp) */
    tri_px(2 * sx, 11.3 * sy, 62 * sx, 11.9 * sy, 30 * sx, 11.9 * sy + 1.3, 18, pm(255, 64, 255, 64));
    tri_px(5 * sx, 3.6 * sy, 60 * sx, 3.6 * sy + 0.1, 33 * sx, 3.6 * sy + 0.7, 18, pm(255, 255, 64, 255));
    /* 45 degree edges and vertices on pixel centers (exact dx, ties on the edges) */
    tri_px(4 * sx + 0.5, 12 * sy + 0.5, 4 * sx + 6.5, 12 * sy + 6.5, 4 * sx - 5.5, 12 * sy + 6.5, 19, 0xFF808080u);
    /* down to the last line */
    tri(50, 20, 63.9, 24 + 3 * py, 48, 24, 20, pm(255, 32, 200, 200));
    /* rectangle on top of triangles, rectangle on the last line */
    rect(36, 10, 46, 20, 30, pm(96, 0, 255, 255));
    rect_px(0, (int)H - 1, (int)(8 * sx), (int)H, 31, 0xC0C0C0C0u);
    (void)px;
}

/* --------------------------------------------------------------- option cases -- */
/* Triangle in pixels with Z and G units: depth z[i] (16.16), premultiplied vertex colors c[i], flags
 * SGPU_F_Z, SGPU_F_ZW, SGPU_F_G. The alpha of argb (the TRAP color) is the alpha of the pixels. */
static void tri_zg_px(const double p[3][2], const uint32_t z[3], const uint32_t c[3], unsigned order, uint32_t argb,
                      uint32_t flags)
{
    int32_t v[3][2];
    struct sgpu_plane pl[4];
    for (int i = 0; i < 3; i++) {
        v[i][0] = (int32_t)lround(p[i][0] * 16);
        v[i][1] = (int32_t)lround(p[i][1] * 16);
    }
    if (nsrc + SGPU_TRI_ZG_MAX_UNITS > MAX_UNITS) {
        fprintf(stderr, "too many units\n");
        exit(1);
    }
    if (fmt == 2) {
        /* TRI with the vertex values: the hardware computes the planes */
        nsrc += sgpu_tri_entry_zg(&src[nsrc], (const int32_t(*)[2])v, order, argb, flags, z, c);
        ntri++;
        return;
    }
    if (!sgpu_tri_planes(pl, (const int32_t(*)[2])v, z, c))
        flags &= ~(SGPU_F_Z | SGPU_F_ZW | SGPU_F_G);   /* degenerate: the setup drops it */
    nsrc += (size_t)sgpu_tri_setup_zg(&src[nsrc], (const int32_t(*)[2])v, order, argb,
                                      flags | (fmt == 1 ? SGPU_F_S : 0), pl, W, H);
    ntri++;
}

/* The same in design units, depth d[i] in 0 .. 65535.99. Without zg_g, the G units are not used. */
static void tri_zg(double ax, double ay, double bx, double by, double cx, double cy, double da, double db, double dc,
                   uint32_t ca, uint32_t cb, uint32_t cc, unsigned order, uint32_t argb, uint32_t flags)
{
    const double p[3][2] = { { ax * sx, ay * sy }, { bx * sx, by * sy }, { cx * sx, cy * sy } };
    const uint32_t z[3] = { (uint32_t)lround(da * 65536), (uint32_t)lround(db * 65536), (uint32_t)lround(dc * 65536) };
    const uint32_t c[3] = { ca, cb, cc };
    if (!zg_g)
        flags &= ~SGPU_F_G;
    tri_zg_px(p, z, c, order, argb, flags);
}

/* Hand-made TRAP (vertical edges) with the planes pz (Z unit) and pg (G units), design units */
static void trap_planes(double xl, double xr, double y0, double y1, unsigned order, uint32_t argb, uint32_t flags,
                        const struct sgpu_plane *pz, const struct sgpu_plane pg[3])
{
    struct sgpu_entry t[2];
    struct sgpu_plane pl[4] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
    sgpu_trap(t, (unsigned)(y0 * sy), (unsigned)(y1 * sy), order, argb, (int32_t)lround((xl * sx - 0.5) * 65536), 0,
              (int32_t)lround((xr * sx - 0.5) * 65536), 0);
    if (pz)
        pl[0] = *pz;
    if (pg)
        for (int k = 0; k < 3; k++)
            pl[1 + k] = pg[k];
    nsrc += sgpu_trap_add_zg(&src[nsrc], t, 2, flags, pl);
    ntri++;
}

static void case_z07(void)
{
    const uint32_t zf = SGPU_F_Z | SGPU_F_ZW, g = zg_g ? SGPU_F_G : 0;
    /* below: opaque rectangle without Z (order 0) */
    rect(0, 0, 64, 3, 0, 0xFF101010u);
    /* two opaque triangles that cross: the depth of one goes up from left to right, of the other down */
    tri_zg(1, 2, 40, 4, 10, 22, 1000, 30000, 2000, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 40, 0xFFC02020u, zf | g);
    tri_zg(4, 18, 38, 1, 42, 21, 26000, 4000, 9000, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu, 7, 0xFF2020C0u, zf | g);
    /* behind both and drawn after them: no pixel in the overlap */
    tri_zg(8, 6, 30, 7, 20, 16, 40000, 40000, 40000, 0xFF808080u, 0xFF808080u, 0xFF808080u, 50, 0xFF20C020u, zf | g);
    /* opaque, Z test, no Z write, in front: a later triangle behind it still draws */
    tri_zg(28, 10, 46, 12, 36, 20, 500, 500, 600, 0xFFFFFFFFu, 0xFF404040u, 0xFFFFFFFFu, 3, 0xFFE0E0E0u, SGPU_F_Z | g);
    tri_zg(30, 13, 50, 14, 40, 23, 20000, 21000, 22000, 0xFF00FF80u, 0xFF0080FFu, 0xFFFF8000u, 60, 0xFF808000u, zf | g);
    /* translucent with the Z test and no Z write (alpha 50 % and 38 %), after the opaque triangles */
    tri_zg(12, 3, 34, 9, 18, 20, 3000, 25000, 15000, pm(128, 255, 255, 0), pm(128, 0, 255, 255), pm(128, 255, 0, 255),
           100, pm(128, 255, 255, 255), SGPU_F_Z | g);
    tri_zg(14, 5, 36, 10, 20, 21, 2500, 24000, 14000, pm(96, 255, 0, 0), pm(96, 0, 255, 0), pm(96, 0, 0, 255), 101,
           pm(96, 255, 255, 255), SGPU_F_Z | g);
    /* translucent with Z write, then a translucent triangle that is partly behind it */
    tri_zg(46, 2, 62, 3, 54, 10, 1000, 1000, 1000, pm(160, 255, 128, 0), pm(160, 255, 128, 0), pm(160, 0, 128, 255), 102,
           pm(160, 255, 128, 0), zf | g);
    tri_zg(48, 4, 63, 6, 52, 12, 1200, 900, 1100, pm(160, 0, 255, 128), pm(160, 0, 255, 128), pm(160, 128, 0, 255),
           103, pm(160, 0, 255, 128), SGPU_F_Z | g);
    /* depth 0 (passes against all) and 0xFFFF (never passes on an empty line) */
    tri_zg(44, 14, 52, 15, 46, 20, 0, 0, 0, 0xFF0000FFu, 0xFF0000FFu, 0xFF00FFFFu, 104, 0xFF0000FFu, zf | g);
    tri_zg(54, 14, 63, 15, 58, 22, 65535.99, 65535.99, 65535.99, 0xFFFF0000u, 0xFFFF0000u, 0xFFFF0000u, 105,
           0xFFFF0000u, zf | g);
    /* small triangles at subpixel offsets with a steep depth */
    for (int i = 0; i < 6; i++) {
        double x = 44 + 3 * i + i / 7.0, y = 0.5 + i / 9.0;
        tri_zg(x, y, x + 2.5, y + 0.4, x + 0.6, y + 2.2, 100.0 * i, 60000, 30000, 0xFFFFFFFFu, 0xFF000000u,
               0xFF808080u, 110, 0xFFFFFFFFu, zf | g);
    }
    /* partly outside the screen: left (the plane at the clipped span start), right, top, bottom */
    tri_zg(-6, 2, 5, 4.3, -2, 11, 100, 60000, 30000, 0xFFFF8080u, 0xFF80FF80u, 0xFF8080FFu, 120, 0xFF808080u, zf | g);
    tri_zg(57, 15, 71, 17, 61, 23.5, 3000, 3000, 50000, 0xFF20FF20u, 0xFFFF20FFu, 0xFF2020FFu, 121, 0xFF808080u,
           zf | g);
    tri_zg(20.3, -5, 31, -2.5, 25.2, 3.7, 7000, 100, 9000, 0xFF0000FFu, 0xFFFFFFFFu, 0xFF00FF00u, 122, 0xFF808080u,
           zf | g);
    tri_zg(30, 20.4, 38.6, 30, 26, 28, 9000, 9000, 1, 0xFFFFFFFFu, 0xFFFF0000u, 0xFF0000FFu, 123, 0xFF808080u, zf | g);
    /* hand-made planes: 32-bit wrap of P (p0 + px x is far outside the range), steep py */
    {
        const struct sgpu_plane z = { 0xF0000000u, 0x7FFF1234u, 0x00C00000u };
        const struct sgpu_plane z2 = { 0x12345678u, 0x9ABCDEF1u, 0x0FEDCBA9u };
        const struct sgpu_plane gp[3] = { { 0x00800000u, 0x80000001u, 0x00100000u },
                                          { 0xFFF00000u, 0x00030000u, 0x40000000u },
                                          { 0x01000000u, 0xFFFF0000u, 0x00000000u } };
        trap_planes(2, 26, 19, 24, 130, 0xFFFFFFFFu, zf | g, &z, gp);
        trap_planes(36, 64, 21, 24, 131, pm(200, 255, 255, 255), SGPU_F_Z | g, &z2, gp);
    }
    /* on top: translucent rectangle without Z */
    rect(22, 11, 30, 17, 200, pm(96, 0, 0, 0));
}

static void case_g07(void)
{
    /* opaque gradient, large */
    tri_zg(1, 1, 40, 3, 12, 23, 0, 0, 0, 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 1, 0xFF808080u, SGPU_F_G);
    /* quad of 2 triangles with a shared edge, translucent (premultiplied vertex colors) */
    tri_zg(30, 2, 50, 4, 46, 16, 0, 0, 0, pm(160, 255, 255, 255), pm(160, 255, 0, 0), pm(160, 0, 0, 255), 2,
           pm(160, 255, 255, 255), SGPU_F_G);
    tri_zg(30, 2, 46, 16, 28, 14, 0, 0, 0, pm(160, 255, 255, 255), pm(160, 0, 0, 255), pm(160, 0, 255, 0), 2,
           pm(160, 255, 255, 255), SGPU_F_G);
    /* the same color at the 3 vertices: exactly the flat color */
    tri_zg(52, 2, 63, 5, 56, 14, 0, 0, 0, 0xFF3366CCu, 0xFF3366CCu, 0xFF3366CCu, 3, 0xFF3366CCu, SGPU_F_G);
    /* thin and small triangles with a steep gradient */
    tri_zg(20, 15, 62, 21, 20.4, 15.5, 0, 0, 0, 0xFF000000u, 0xFFFFFFFFu, 0xFFFF00FFu, 4, 0xFF808080u, SGPU_F_G);
    for (int i = 0; i < 6; i++) {
        double x = 40 + 3 * i + i / 6.0, y = 18 + i / 5.0;
        tri_zg(x, y, x + 1.6, y + 0.3, x + 0.4, y + 1.7, 0, 0, 0, 0xFFFFFFFFu, 0xFF000000u, 0xFFFF0000u, 5,
               0xFFFFFFFFu, SGPU_F_G);
    }
    /* partly outside: the plane at the clipped span start */
    tri_zg(-8, 10, 6, 12, -1, 23, 0, 0, 0, 0xFFFFFF00u, 0xFF00FFFFu, 0xFFFF00FFu, 6, 0xFF808080u, SGPU_F_G);
    /* hand-made planes: values below 0 and above 255 (clamp), 32-bit wrap */
    {
        const struct sgpu_plane gp[3] = { { 0xFF000000u, 0x00080000u, 0x00200000u },
                                          { 0x01200000u, 0xFFF80000u, 0x00000000u },
                                          { 0x7FFFFFFFu, 0x00000001u, 0x80000000u } };
        const struct sgpu_plane hp[3] = { { 0x00008000u, 0x00100000u, 0x00000000u },
                                          { 0x00FF8000u, 0xFFF00000u, 0x00000000u },
                                          { 0x00800000u, 0x00000000u, 0x00000000u } };
        trap_planes(8, 40, 16, 20, 7, 0xFFFFFFFFu, SGPU_F_G, NULL, gp);
        trap_planes(1, 63, 21, 24, 8, pm(128, 255, 255, 255), SGPU_F_G, NULL, hp);
    }
    /* rectangle on top, without G */
    rect(10, 4, 20, 8, 9, pm(100, 255, 255, 255));
}

/* Two opaque grid meshes (Z write) with depth gradients that cross in the middle of the screen, in a
 * random order field, and a translucent mesh with the Z test and no Z write on top */
static void case_zmesh(int cols, int rows)
{
    double cw = (double)W / (cols - 1), ch = (double)H / (rows - 1);
    double (*v)[2] = malloc((size_t)(cols + 1) * (rows + 1) * sizeof(*v));
    uint32_t *col = malloc((size_t)(cols + 1) * (rows + 1) * sizeof(*col));
    if (!v || !col)
        exit(1);
    for (int m = 0; m < 3; m++) {
        unsigned al = m == 2 ? 112 : 255;
        for (int r = 0; r <= rows; r++)
            for (int c = 0; c <= cols; c++) {
                double jx = (c > 0 && c < cols) ? ((rnd() % 2001) / 1000.0 - 1) * 0.22 * cw : 0;
                double jy = (r > 0 && r < rows) ? ((rnd() % 2001) / 1000.0 - 1) * 0.22 * ch : 0;
                v[r * (cols + 1) + c][0] = -0.5 * cw + c * cw + jx;
                v[r * (cols + 1) + c][1] = -0.5 * ch + r * ch + jy;
                col[r * (cols + 1) + c] = pm(al, rnd() & 255, rnd() & 255, rnd() & 255);
            }
        for (int r = 0; r < rows; r++)
            for (int c = 0; c < cols; c++) {
                int a = r * (cols + 1) + c, b = a + 1, d = a + cols + 1, e = d + 1;
                int t[2][3] = { { a, b, e }, { a, e, d } };
                if (rnd() & 1) {
                    t[0][2] = d;
                    t[1][0] = b;
                }
                for (int k = 0; k < 2; k++) {
                    double p[3][2];
                    uint32_t z[3], cc[3];
                    for (int i = 0; i < 3; i++) {
                        p[i][0] = v[t[k][i]][0];
                        p[i][1] = v[t[k][i]][1];
                        /* mesh 0 is near on the left, mesh 1 near on the right, mesh 2 in front */
                        double u = p[i][0] / W;
                        double d0 = m == 0 ? 2000 + 50000 * u : m == 1 ? 52000 - 50000 * u : 1500 + 20000 * u;
                        z[i] = (uint32_t)lround((d0 + 300 * sin(0.05 * p[i][1])) * 65536);
                        cc[i] = col[t[k][i]];
                    }
                    uint32_t f = SGPU_F_Z | (m < 2 ? SGPU_F_ZW : 0) | (zg_g ? SGPU_F_G : 0);
                    unsigned order = m < 2 ? 1 + (rnd() % 30000) : 40000 + (unsigned)(r * cols + c);
                    tri_zg_px((const double(*)[2])p, z, cc, order, pm(al, 128, 128, 128), f);
                }
            }
    }
    rect_px((int)W / 2, (int)H / 3, (int)W / 2 + (int)W / 5, (int)H / 3 + (int)H / 4, 0xFFFF, pm(96, 255, 255, 255));
    free(v);
    free(col);
}

static void case_mesh(int cols, int rows)
{
    /* grid over [-cell/2, W + cell/2] x [-cell/2, H + cell/2] */
    double cw = (double)W / (cols - 1), ch = (double)H / (rows - 1);
    double x0 = -0.5 * cw, y0 = -0.5 * ch;
    int32_t (*v)[2] = malloc((size_t)(cols + 1) * (rows + 1) * sizeof(*v));
    for (int r = 0; r <= rows; r++)
        for (int c = 0; c <= cols; c++) {
            double jx = (c > 0 && c < cols) ? ((rnd() % 2001) / 1000.0 - 1) * 0.22 * cw : 0;
            double jy = (r > 0 && r < rows) ? ((rnd() % 2001) / 1000.0 - 1) * 0.22 * ch : 0;
            v[r * (cols + 1) + c][0] = (int32_t)lround((x0 + c * cw + jx) * 16);
            v[r * (cols + 1) + c][1] = (int32_t)lround((y0 + r * ch + jy) * 16);
        }
    rect_px((int)W / 8, (int)H / 6, (int)W / 3, (int)H / 2, 0, 0xFF000000u);
    unsigned order = 1;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            int a = r * (cols + 1) + c, b = a + 1, d = a + cols + 1, e = d + 1;
            int t[2][3];
            if (rnd() & 1) {
                int t0[2][3] = { { a, b, e }, { a, e, d } };
                memcpy(t, t0, sizeof t);
            } else {
                int t0[2][3] = { { a, b, d }, { b, e, d } };
                memcpy(t, t0, sizeof t);
            }
            for (int k = 0; k < 2; k++) {
                const int32_t vv[3][2] = { { v[t[k][0]][0], v[t[k][0]][1] }, { v[t[k][1]][0], v[t[k][1]][1] },
                                           { v[t[k][2]][0], v[t[k][2]][1] } };
                emit_tri(vv, order++ & 0xFFFFu, pm(128, rnd() & 255, rnd() & 255, rnd() & 255));
                ntri++;
            }
        }
    rect_px((int)W / 2, (int)H / 3, (int)W / 2 + (int)W / 5, (int)H / 3 + (int)H / 4, 0xFFFF, pm(96, 255, 255, 255));
    free(v);
}

int main(int argc, char **argv)
{
    if (argc != 6 && argc != 7) {
        fprintf(stderr, "usage: %s NAME WIDTH HEIGHT SEED OUT_BASE [v2|s|tri]\n", argv[0]);
        return 2;
    }
    if (argc == 7) {
        fmt = !strcmp(argv[6], "v2") ? 0 : !strcmp(argv[6], "s") ? 1 : !strcmp(argv[6], "tri") ? 2 : -1;
        if (fmt < 0) {
            fprintf(stderr, "unknown format: %s\n", argv[6]);
            return 2;
        }
    }
    const char *name = argv[1], *base = argv[5];
    W = (unsigned)strtoul(argv[2], NULL, 0);
    H = (unsigned)strtoul(argv[3], NULL, 0);
    rs = (uint32_t)strtoul(argv[4], NULL, 0) * 2654435761u + 1;
    sx = W / 64.0;
    sy = H / 24.0;
    int cols, rows;
    if (!strcmp(name, "s07")) {
        case_s07();
    } else if (sscanf(name, "mesh:%d:%d", &cols, &rows) == 2 && cols > 1 && rows > 1) {
        case_mesh(cols, rows);
    } else if (!strcmp(name, "z07") || !strcmp(name, "zg07")) {
        zg_g = name[1] == 'g';
        case_z07();
    } else if (!strcmp(name, "g07")) {
        zg_g = 1;
        case_g07();
    } else if ((sscanf(name, "zmesh:%d:%d", &cols, &rows) == 2 || sscanf(name, "zgmesh:%d:%d", &cols, &rows) == 2)
               && cols > 1 && rows > 1) {
        zg_g = name[1] == 'g';
        case_zmesh(cols, rows);
    } else {
        fprintf(stderr, "unknown list: %s\n", name);
        return 2;
    }
    static struct sgpu_entry list[MAX_UNITS + 1];
    size_t units = sgpu_list_build(list, MAX_UNITS + 1, src, nsrc);
    if (!units) {
        fprintf(stderr, "list build failed\n");
        return 1;
    }
    /* the list must be sorted by (y0, order), each multi-unit entry with CONT units, END at the end */
    uint32_t pk = 0;
    for (size_t i = 0; i + 1 < units; i += sgpu_units(&list[i])) {
        uint32_t key = (uint32_t)sgpu_y0(&list[i]) << 16 | sgpu_order(&list[i]);
        int bad = key < pk;
        for (unsigned k = 1; k < sgpu_units(&list[i]); k++)
            bad |= sgpu_op(&list[i + k]) != SGPU_OP_CONT;
        if (bad) {
            fprintf(stderr, "bad list at unit %zu\n", i);
            return 1;
        }
        pk = key;
    }
    if (sgpu_op(&list[units - 1]) != SGPU_OP_END || units != nsrc + 1) {
        fprintf(stderr, "bad list end\n");
        return 1;
    }
    /* objects for each line (the active list of the line walker). A TRI is active on the lines of
     * its TRAP (sgpu_tri_setup_s, the result of the hardware setup). */
    unsigned amax = 0, aline = 0, traps = 0, *ya = calloc(units, sizeof(*ya)), *yb = calloc(units, sizeof(*yb));
    for (size_t i = 0; i + 1 < units; i += sgpu_units(&list[i])) {
        ya[i] = sgpu_y0(&list[i]);
        yb[i] = sgpu_y1(&list[i]);
        if (sgpu_op(&list[i]) == SGPU_OP_TRI) {
            int32_t v[3][2];
            struct sgpu_entry t[3];
            for (unsigned k = 0; k < 3; k++)
                for (unsigned c = 0; c < 2; c++)
                    v[k][c] = sgpu_tri_v(&list[i], k, c);
            yb[i] = 0;
            if (sgpu_tri_setup_s(t, v, 0, 0, W, H)) {
                ya[i] = sgpu_y0(t);
                yb[i] = sgpu_y1(t);
            }
        }
    }
    for (unsigned y = 0; y < H; y++) {
        unsigned a = 0;
        for (size_t i = 0; i + 1 < units; i += sgpu_units(&list[i]))
            if (ya[i] <= y && y < yb[i])
                a++;
        if (a > amax) {
            amax = a;
            aline = y;
        }
    }
    for (size_t i = 0; i + 1 < units; i += sgpu_units(&list[i]))
        traps += sgpu_op(&list[i]) == SGPU_OP_TRAP || sgpu_op(&list[i]) == SGPU_OP_TRI;
    free(ya);
    free(yb);
    char path[1024];
    snprintf(path, sizeof path, "%s.bin", base);
    FILE *fb = fopen(path, "wb");
    snprintf(path, sizeof path, "%s.hex", base);
    FILE *fh = fopen(path, "w");
    if (!fb || !fh) {
        perror(base);
        return 1;
    }
    for (size_t i = 0; i < units; i++)
        for (unsigned k = 0; k < SGPU_ENTRY_WORDS; k++) {
            uint32_t w = list[i].w[k];
            unsigned char b[4] = { (unsigned char)w, (unsigned char)(w >> 8), (unsigned char)(w >> 16),
                                   (unsigned char)(w >> 24) };
            fwrite(b, 1, 4, fb);
            fprintf(fh, "%08X\n", w);
        }
    fclose(fb);
    fclose(fh);
    printf("%s: %u triangles, %u trapezoids or TRI, %u rectangles, %zu units, active max %u (line %u)\n", base, ntri,
           traps, nrect, units, amax, aline);
    if (amax > ACTIVE_MAX) {
        fprintf(stderr, "%s: %u active objects on line %u, more than %u\n", base, amax, aline, ACTIVE_MAX);
        return 1;
    }
    return 0;
}
