/* -----------------------------------------------------------------------------
 * File       : sgpu_tri.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: Triangle setup of libsgpu (doc/ARCHITECTURE.md
 *              sections 7.4, 7.5 and 13.3) and the list builder. The setup is
 *              normative: the 3D software of Linux and the test lists of the
 *              RTL use it. It divides a triangle into TRAP entries (format v2,
 *              sgpu_list.h). Z and color planes of a triangle (format v3,
 *              sgpu_tri_planes, sgpu_tri_setup_zg).
 *
 *              Fill rule (top-left): a pixel (x, y) is in the triangle if its
 *              center (x + 0.5, y + 0.5) is in the triangle. A center on a
 *              left or top edge is in, a center on a right or bottom edge is
 *              out. Line n is covered by an edge a -> b (ya < yb) if
 *              ya <= n + 0.5 < yb. The span of a line is
 *              [ceil(xl - 0.5), ceil(xr - 0.5)).
 *
 *              Edge values (each edge only from its two vertices, sorted by
 *              y, then x; all in int64, floor or ceil division, 28.4 input):
 *                n0 = ceil_div(ya - 8, 16)       first line of the edge
 *                n1 = ceil_div(yb - 8, 16)       end line (not included)
 *                dx = floor_div((xb - xa) * 65536, yb - ya)
 *                X(n0) = xa * 4096 - 0x8000
 *                        + ceil_div((16 * n0 + 8 - ya) * (xb - xa) * 4096, yb - ya)
 *                X(m) = X(n0) + (m - n0) * dx    for each line m
 *              X(n0) is the exact edge x at the center of line n0 minus 0.5,
 *              rounded up to 16.16. Thus the span limit ceil(X / 65536) is
 *              exact on line n0. The hardware DDA gives X(m) on the lines
 *              after it. dx is rounded down, thus X(m) is less than the exact
 *              value plus 1 / 65536 pixel, and a span limit is never right of
 *              the exact limit. A pixel center exactly on an edge gets the
 *              exact result. On later lines, the rounding of dx (less than
 *              1 / 65536 pixel for each line) can move a span limit one pixel
 *              to the left if a pixel center is very near the edge.
 *              Two triangles that share an edge get the same X(m) for each
 *              line m, thus a shared edge has no gap and no double pixel.
 *              Edges that share their top vertex keep their order on each
 *              line (X(n0) is exact, the rounding of dx is monotonic). Two
 *              long edges that share their bottom vertex and are almost
 *              parallel can change their order on a line near that vertex:
 *              the span of the thin triangle between them is then inverted
 *              and its two neighbors overlap by one pixel (a double pixel,
 *              never a gap). This is a limit of the 16 fraction bits of dx
 *              (doc/ARCHITECTURE.md section 7.4, sw/tools/sgpu_tri_check.c).
 * -------------------------------------------------------------------------- */
#ifndef SGPU_TRI_H
#define SGPU_TRI_H

#include <stddef.h>
#include <stdint.h>

#include "sgpu_list.h"

/* Vertex range of sgpu_tri_setup in 28.4 (pixels * 16): -4096 .. 8191.9375 px */
#define SGPU_TRI_VMIN (-4096 * 16)
#define SGPU_TRI_VMAX (8192 * 16 - 1)

/* Triangle setup. v[i][0] = x, v[i][1] = y of vertex i in 28.4 fixed point
 * (pixels * 16), each in SGPU_TRI_VMIN .. SGPU_TRI_VMAX. The winding is
 * free (no cull). It writes up to two TRAP entries (2 units each) with the
 * order and the color argb (ARGB8888, premultiplied) to out and returns the
 * number of units: 0, 2 or 4. The two entries have different y0; the caller
 * sorts the list (sgpu_list_build).
 * Returns 0 for a degenerate triangle (area 0), a vertex outside the range,
 * or a triangle that covers no pixel center of the screen in y (lines
 * 0 .. height-1) or that is completely left or right of the screen (columns
 * 0 .. width-1). Clip in y: a trapezoid that starts above line 0 starts at
 * line 0 with its edge values for line 0; y1 is at most height. The
 * hardware clips the spans in x. */
int sgpu_tri_setup(struct sgpu_entry out[4], const int32_t v[3][2], unsigned order, uint32_t argb,
                   unsigned width, unsigned height);

/* Edge values of the setup (formulas above). An edge depends only on its two vertices,
 * thus two triangles that share an edge can use the same struct sgpu_edge.
 * x0 is X(n0) modulo 2^32 (the hardware DDA wraps at 32 bits). */
struct sgpu_edge {
    int32_t n0;   /* first line */
    int32_t n1;   /* end line, not included. n1 <= n0: the edge covers no line, x0 = dx = 0 */
    int32_t x0;   /* X(n0), 16.16, edge x at the center of line n0 minus 0.5 pixel */
    int32_t dx;   /* change of X for each line, 16.16 (saturated to int32 if dy < 1 pixel) */
};

/* Edge setup. a and b are 28.4 vertices in SGPU_TRI_VMIN .. SGPU_TRI_VMAX (the function does
 * not check the range). The order of a and b is free: the function sorts them by y, then x,
 * thus edge(a, b) and edge(b, a) are equal. No 64-bit integer division: an estimate of the
 * quotient with one division in the FPU (double), then an exact integer correction. The
 * result is bit-identical to the int64 floor and ceil divisions of the formulas, also if the
 * compiler uses -ffast-math. */
void sgpu_edge_setup(struct sgpu_edge *e, const int32_t a[2], const int32_t b[2]);

/* Triangle setup from 3 edges that the caller made with sgpu_edge_setup: e[i] is the edge
 * from v[i] to v[(i + 1) % 3] (e[0] = v0-v1, e[1] = v1-v2, e[2] = v2-v0). The other
 * arguments and the result are as for sgpu_tri_setup, and the result is bit-identical to
 * sgpu_tri_setup(out, v, ...). Use it for a mesh: each edge is set up once for the two
 * triangles of the edge. */
int sgpu_tri_setup_edges(struct sgpu_entry out[4], const int32_t v[3][2], const struct sgpu_edge *const e[3],
                         unsigned order, uint32_t argb, unsigned width, unsigned height);

/* Triangle setup with one entry (format v3, doc/ARCHITECTURE.md section 7.5). The same as
 * sgpu_tri_setup, but if both trapezoids are on the screen, it writes one TRAP with the flag
 * SGPU_F_S and a switch unit (3 units): the edge on the side of the middle vertex changes at
 * the line of the middle vertex. Returns 0, 2 or 3 (units). The pixels are bit-identical to
 * the two TRAP entries of sgpu_tri_setup. This is the result of the hardware triangle setup
 * for a TRI entry (sgpu_core generic G_HW_SETUP). */
int sgpu_tri_setup_s(struct sgpu_entry out[3], const int32_t v[3][2], unsigned order, uint32_t argb,
                     unsigned width, unsigned height);

/* Screen test before the setup (C5). Returns 0 if sgpu_tri_setup and sgpu_tri_setup_s (thus
 * also the hardware setup of a TRI entry) give no entry for the triangle: a vertex outside
 * SGPU_TRI_VMIN .. SGPU_TRI_VMAX, area 0, no line center of the lines 0 .. height-1 in the
 * y range of the triangle, or the x range completely left or right of the screen (the margin
 * of sgpu_tri_setup). Returns 1 if the setup gives at least one entry. Only comparisons and
 * one cross product: use it to drop a triangle before the edge setup or before a TRI entry
 * is written. The pixels do not change. */
int sgpu_tri_visible(const int32_t v[3][2], unsigned width, unsigned height);

/* Cull rule of SGPU_F_CULL: returns 1 if (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0) >= 0
 * (clockwise or degenerate on the screen, y down). */
int sgpu_tri_cull(const int32_t v[3][2]);

/* TRI entry for the hardware setup (3 units). y0 (the sort key) is the first line of the
 * triangle, clipped to 0 .. 8191. flags: SGPU_F_CULL or 0. Returns 3. */
unsigned sgpu_tri_entry(struct sgpu_entry out[3], const int32_t v[3][2], unsigned order, uint32_t argb,
                        uint32_t flags);

/* sgpu_tri_visible(v, width, height) ? sgpu_tri_entry(out, v, order, argb, 0) : 0 as one inline
 * function: the same tests in the same order and the same entry (the two calls cost
 * about 2 times more on the Cortex-A9). Returns 3 or 0. */
static inline unsigned sgpu_tri_entry_vis(struct sgpu_entry out[3], const int32_t v[3][2], unsigned order,
                                          uint32_t argb, unsigned width, unsigned height)
{
    int32_t x0 = v[0][0], y0 = v[0][1], x1 = v[1][0], y1 = v[1][1], x2 = v[2][0], y2 = v[2][1];
    const uint32_t span = (uint32_t)(SGPU_TRI_VMAX - SGPU_TRI_VMIN), lo = (uint32_t)SGPU_TRI_VMIN;
    if (((uint32_t)x0 - lo > span) | ((uint32_t)y0 - lo > span) | ((uint32_t)x1 - lo > span) |
        ((uint32_t)y1 - lo > span) | ((uint32_t)x2 - lo > span) | ((uint32_t)y2 - lo > span))
        return 0;   /* a value < SGPU_TRI_VMIN or > SGPU_TRI_VMAX */
    int32_t xmin = x0 < x1 ? x0 : x1, xmax = x0 < x1 ? x1 : x0, ymin = y0 < y1 ? y0 : y1, ymax = y0 < y1 ? y1 : y0;
    xmin = x2 < xmin ? x2 : xmin;
    xmax = x2 > xmax ? x2 : xmax;
    ymin = y2 < ymin ? y2 : ymin;
    ymax = y2 > ymax ? y2 : ymax;
    if (xmax <= 8 - 16 || (int64_t)xmin > 16 * (int64_t)width + 8)
        return 0;
    /* the first line whose center is at or below y: ceil((y - 8) / 16) (as sgpu_tri.c) */
    int32_t nt = (int32_t)((uint32_t)(ymin + 7 + 0x100000) >> 4) - 0x10000;
    int32_t nb = (int32_t)((uint32_t)(ymax + 7 + 0x100000) >> 4) - 0x10000;
    if (nb <= nt || nb <= 0 || (int64_t)nt >= (int64_t)height)
        return 0;
    if ((int64_t)(x1 - x0) * (y2 - y0) == (int64_t)(x2 - x0) * (y1 - y0))
        return 0;   /* area 0 */
    nt = nt < 0 ? 0 : nt > (int32_t)SGPU_COORD_MASK ? (int32_t)SGPU_COORD_MASK : nt;
    sgpu_tri(out, (unsigned)nt, order, argb, 0, v);
    return 3;
}

/* ---------------------------------------------------------------- planes --
 * Z and color planes of a triangle for TRAP entries with SGPU_F_Z and SGPU_F_G (format v3,
 * doc/ARCHITECTURE.md section 7.5). The hardware evaluates P(x, y) = p0 + px * x + py * y
 * (uint32) for pixel x of line y. The plane functions define the fixed-point values (exact
 * integer arithmetic, no FPU result is used without an exact correction):
 *   det = (x1 - x0) (y2 - y0) - (x2 - x0) (y1 - y0)                 (28.4 vertices)
 *   a = 16 ((v1 - v0) (y2 - y0) - (v2 - v0) (y1 - y0)) / det       (change for each pixel in x)
 *   b = 16 ((v2 - v0) (x1 - x0) - (v1 - v0) (x2 - x0)) / det       (change for each line)
 *   px = round(a), py = round(b)       (round half up: floor((2 n + det) / (2 det)), det > 0)
 *   p0 = v0 + floor((px (8 - x0) + py (8 - y0) + 8) / 16)   modulo 2^32
 * Thus P(x, y) = v0 + round(px (16 x + 8 - x0) / 16 + py (16 y + 8 - y0) / 16) modulo 2^32: the
 * plane through vertex 0 with the rounded slopes, at the pixel center (x + 0.5, y + 0.5). The
 * value at vertex 0 is exact. The error against the exact interpolation is at most
 * 0.5 (|x + 0.5 - X0| + |y + 0.5 - Y0| + 1) / 65536 (16.16 units), thus less than 0.016 of one
 * integer step on a screen of 1280 x 720 pixels: the integer part (P >> 16) is the integer part
 * of the exact value, or differs by 1 when the exact value is less than 0.016 from an integer.
 * Measured: sgpu_tri_check part f. px and py wrap to 32 bits: the hardware arithmetic is
 * modulo 2^32, thus a large slope (a thin triangle) is no problem if the values inside the
 * triangle are in the range.
 * Values: depth v = z (16.16; the Z test uses z >> 16). Color channel c (0 .. 255,
 * premultiplied): v = c * 65536 + 32768, thus the channel (P >> 16, clamp 0 .. 255) is the
 * exact interpolation rounded to the nearest integer (+-1 at the limits above), and a triangle
 * with the same color at its 3 vertices gets exactly this color. */

/* Plane of val[3] (one value for each vertex, int64, |val| < 2^35). Returns 0 if the triangle
 * is degenerate (det = 0; *p is then the constant val[0]), else 1. */
int sgpu_tri_plane(struct sgpu_plane *p, const int32_t v[3][2], const int64_t val[3]);

/* Z plane and color planes of a triangle: pl[0] from z[3] (16.16 depth of each vertex), pl[1],
 * pl[2], pl[3] from the R, G and B bytes (23:16, 15:8, 7:0) of rgb[3] (premultiplied color of each
 * vertex, bits 31:24 are not used). z or rgb can be NULL (the planes are then not written).
 * Returns 0 if the triangle is degenerate, else 1. */
int sgpu_tri_planes(struct sgpu_plane pl[4], const int32_t v[3][2], const uint32_t z[3], const uint32_t rgb[3]);

/* Polygon offset of the setup (SGPU_CAPS3_POFS, sgpu_list.h): adds the bias of the field (bits 23:0, sgpu_pofs_field)
 * to pz->p0; pz is the Z plane of the vertex depths z[3] (sgpu_tri_planes). Returns the bias. */
int64_t sgpu_tri_pofs(struct sgpu_plane *pz, const uint32_t z[3], uint32_t field);

/* Maximum units of sgpu_tri_setup_zg: 2 TRAP with Z and 3 G units */
#define SGPU_TRI_ZG_MAX_UNITS 14u
/* Internal sgpu_tri_setup_zg option: retain a switch unit even without an
 * edge change, so per-TRAP metadata can use its reserved word 3. */
#define SGPU_F_INTERNAL_SWITCH (1u << 31)

/* Adds the Z and G units to the TRAP entries in[0 .. in_units-1] (the output of sgpu_tri_setup,
 * sgpu_tri_setup_s or sgpu_tri_setup_edges: TRAP with or without the switch unit) and writes
 * them to out (out must not overlap in). flags: SGPU_F_Z (Z unit from pl[0]), SGPU_F_ZW (only
 * with SGPU_F_Z), SGPU_F_G (3 G units from pl[1..3]). Returns the number of units in out
 * (at most in_units * 3 for 2-unit TRAP entries). */
size_t sgpu_trap_add_zg(struct sgpu_entry *out, const struct sgpu_entry *in, size_t in_units, uint32_t flags,
                        const struct sgpu_plane pl[4]);

/* Triangle setup with Z and color planes (format v3). The edges and the spans are the result of
 * sgpu_tri_setup_s (flags with SGPU_F_S) or of sgpu_tri_setup (without SGPU_F_S), with the Z
 * unit (SGPU_F_Z, SGPU_F_ZW) and the 3 G units (SGPU_F_G) of the planes pl (sgpu_tri_planes)
 * added. Returns the number of units (0 .. SGPU_TRI_ZG_MAX_UNITS). */
int sgpu_tri_setup_zg(struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS], const int32_t v[3][2], unsigned order,
                      uint32_t argb, uint32_t flags, const struct sgpu_plane pl[4], unsigned width,
                      unsigned height);

/* ------------------------------------------------- TRI with Z and G (F3) --
 * TRI entry with the vertex values for the hardware plane setup (format v3, sgpu_list.h,
 * doc/ARCHITECTURE.md sections 7.5 and 7.6). */

/* Maximum units of a TRI entry: 3 + Z unit + 3 G units */
#define SGPU_TRI_MAX_UNITS 7u

/* TRI entry with Z and G units. flags: SGPU_F_CULL, SGPU_F_Z (z[3]: 16.16 depth of each vertex, as
 * for sgpu_tri_planes), SGPU_F_ZW (only with SGPU_F_Z), SGPU_F_G (rgb[3]: premultiplied color of each
 * vertex, R, G, B in bits 23:16, 15:8, 7:0, bits 31:24 are not used). y0 as for sgpu_tri_entry. z or rgb
 * can be NULL if the flag is not set. Returns the number of units, 3 + Z + 3 G (at most
 * SGPU_TRI_MAX_UNITS). With flags SGPU_F_CULL or 0, the result is the entry of sgpu_tri_entry. */
unsigned sgpu_tri_entry_zg(struct sgpu_entry out[SGPU_TRI_MAX_UNITS], const int32_t v[3][2], unsigned order,
                           uint32_t argb, uint32_t flags, const uint32_t z[3], const uint32_t rgb[3]);

/* The result of the hardware triangle setup for the TRI entry e (e points to unit 0, all units of the
 * entry follow) in a configuration with the options caps (SGPU_CAPS_*, bits 2:0). Writes the entry to
 * out and returns its number of units: 0 (dropped), 2 or 3 (TRAP of sgpu_tri_setup_s), up to 7 with
 * the Z and G units. The rules:
 *   - without SGPU_CAPS_HW_SETUP, with SGPU_F_Z without SGPU_CAPS_ZBUFFER, or with SGPU_F_G without
 *     SGPU_CAPS_GOURAUD: dropped (the list fetcher counts it in LIST_UNSUP)
 *   - SGPU_F_CULL and sgpu_tri_cull(): dropped
 *   - else sgpu_tri_setup_zg(out, v, order, argb, SGPU_F_S | (flags & (SGPU_F_Z | SGPU_F_ZW | SGPU_F_G)),
 *     pl, width, height) with the planes pl of sgpu_tri_planes(pl, v, z, rgb), z and rgb from the Z and
 *     G units of the entry. */
int sgpu_tri_hw(struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS], const struct sgpu_entry *e, unsigned caps,
                unsigned width, unsigned height);

/* ------------------------------------------------------------ polygons --
 * Polygon setup (doc/ARCHITECTURE.md section 7.8, the RTL is retired). A polygon has n
 * vertices v[i][0] = x, v[i][1] = y in 28.4 (the winding is free). The rules of sgpu_tri_setup apply
 * (top-left, line centers, the edge values of sgpu_edge_setup, the same tests for the range, x and area 0).
 * y-monotone: the two chains from the top vertex (the first vertex with the least (y, x)) to the bottom
 * vertex (the first vertex with the largest (y, x)), forward and backward, have no edge that goes up (y
 * decreases). A band is a range of lines between two vertex lines in which the left and the right edge do not
 * change. */

/* Vertices of sgpu_poly_setup */
#define SGPU_POLY_SETUP_MAXV 64u

/* CPU polygon setup: a y-monotone polygon (3 <= n <= SGPU_POLY_SETUP_MAXV) as one TRAP entry (2 units)
 * for each band on the screen, clipped as sgpu_tri_setup. Returns the units (0 .. 2 (n - 1)), or -1 if
 * the polygon is not y-monotone (out is not written; the caller makes a fan of triangles). Returns 0
 * for a vertex outside the range, area 0 (the sum of the cross products), a polygon that is completely
 * left or right of the screen or that covers no line center of the lines 0 .. height-1. The tests
 * before the y-monotone test: range, x, area 0. The entries are those of the first scene of sgpuGL,
 * bit-identical. */
int sgpu_poly_setup(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                    unsigned width, unsigned height);

/* The tests of sgpu_poly_setup without the setup: returns -1 if sgpu_poly_setup returns -1 (not
 * y-monotone), 0 if it returns 0, else 1 (at least one entry). Only compares and n products. */
int sgpu_poly_check(const int32_t (*v)[2], unsigned n, unsigned width, unsigned height);

/* POLY entry for the hardware polygon setup (SGPU_POLY_MINV <= n <= SGPU_POLY_MAXV). y0 (the sort key)
 * is the first line of the polygon, clipped to 0 .. 8191, as sgpu_tri_entry. Returns the units
 * (sgpu_poly_units(n): 4 to 7). */
unsigned sgpu_poly_entry(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb);

/* sgpu_poly_check(v, n, width, height) > 0 ? sgpu_poly_entry(...) : sgpu_poly_check(...): returns the
 * units (4 to 7), 0 (no pixel: no entry) or -1 (not y-monotone: no entry, use a fan of triangles). */
int sgpu_poly_entry_vis(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                        unsigned width, unsigned height);

/* Maximum units of sgpu_poly_hw: 7 bands, 3 units each (with SGPU_F_Z: 6 bands, 4 units each) */
#define SGPU_POLY_HW_MAX_UNITS (4u * (SGPU_POLY_MAXV - 1u))

/* The result of the hardware polygon setup (sgpu_core G_HW_POLY) for the POLY entry e (e points to unit
 * 0, all units follow) in a configuration with the options caps. Writes the TRAP entries to out and
 * returns their units, 0 (dropped) or -1 (dropped, not y-monotone; counter POLY_NMONO). Rules:
 *   - without SGPU_CAPS_HW_POLY or n outside 4 .. 8: dropped (0)
 *   - flags SGPU_F_Z or SGPU_F_Z | SGPU_F_ZW (n <= 7) with SGPU_CAPS_POLY_Z and SGPU_CAPS_ZBUFFER: the
 *     result of the POLY without flags, and each TRAP gets the flags of the POLY and a copy of its Z unit
 *     (sgpu_trap_add_zg); other flags, or SGPU_F_Z without these options: dropped (0)
 *   - the tests of sgpu_poly_setup: 0 or -1 as sgpu_poly_check
 *   - else the bands b1 .. bk on the screen (k >= 1; band j: lines [sj, ej), left edge Lj, right edge
 *     Rj, the edges of sgpu_edge_setup, clipped as sgpu_poly_setup). y0 = s1 for all entries.
 *     Entry 1: TRAP [s1, e1) with L1 and R1 at line s1. If k >= 2 and only one side changes from b1 to
 *     b2 (another edge of the polygon), entry 1 gets SGPU_F_S: y1 = e2, ym = s2, the side and the new
 *     edge at line s2. Each other band j: TRAP [s1, ej) with SGPU_F_S, xl = 0x7FFF0000, dxl = 0 (no
 *     pixel), xr = Rj at line s1 (32-bit wrap), dxr; switch ym = sj, side 0, x3 = Lj at line sj, dx3.
 * The pixels are those of sgpu_poly_setup (sw/tools/sgpu_poly_vec.c). */
int sgpu_poly_hw(struct sgpu_entry out[SGPU_POLY_HW_MAX_UNITS], const struct sgpu_entry *e, unsigned caps,
                 unsigned width, unsigned height);

/* Z plane of a polygon (Linux side of the POLY entry with SGPU_F_Z, and of TRAP entries with SGPU_F_Z):
 * z[i] is the 16.16 value (depth) at vertex i (28.4), 3 <= n. Newell's method in exact integer arithmetic:
 * the normal N = sum over the edges (i, j = i + 1) of ((yi - yj)(zi + zj), (zi - zj)(xi + xj),
 * (xi - xj)(yi + yj)), px = round(-16 Nx / Nz), py = round(-16 Ny / Nz) (round half up), and the plane goes
 * through the centroid of the vertices at the pixel center: p0 = z0 + floor((16 sum(zi - z0) + px (8 n -
 * sum xi) + py (8 n - sum yi) + 8 n) / (16 n)) (|px|, |py| < 2^34; else through vertex 0 as sgpu_tri_plane).
 * For a planar polygon this is the plane of the vertices (the error is the rounding of the slopes); for a
 * polygon that is not planar (for example a quad of a height field), the plane has the mean slope (for a
 * quad: the slopes of the two diagonals) and the vertices are at equal distances above and below it.
 * Returns 0 for Nz = 0 (area 0: *p is the constant z[0]), else 1. */
int sgpu_poly_plane(struct sgpu_plane *p, const int32_t (*v)[2], const uint32_t *z, unsigned n);

/* POLY entry with a Z plane: flags 0 gives sgpu_poly_entry_vis(); with SGPU_F_Z (and SGPU_F_ZW) a POLY entry
 * with the Z unit pl for 4 <= n <= SGPU_POLY_Z_MAXV (else 0). Returns the units, 0 (no pixel or n out of
 * the range: no entry) or -1 (not y-monotone). Needs CAPS bit 12 (SGPU_CAPS_POLY_Z). */
int sgpu_poly_entry_z_vis(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                          uint32_t flags, const struct sgpu_plane *pl, unsigned width, unsigned height);

/* Entries of a polygon for a hardware with POLY (3 <= n <= SGPU_POLY_SETUP_MAXV): n = 3 a TRI entry
 * (sgpu_tri_entry_vis), n = 4 .. 8 a POLY entry (sgpu_poly_entry_vis), n > 8 a fan of POLY and TRI
 * entries with the common vertex 0 (vertices 0, 1 .. 7, then 0, 7 .. 13, ...), only for a convex
 * polygon (all turns with the same sign or 0, y-monotone). Returns the units (out needs
 * 7 * ceil((n - 2) / 6) units), 0 (no pixel) or -1 (no entry: not y-monotone, or n > 8 and not
 * convex; the caller uses the CPU setup or a fan of triangles). The fan has the shared edges of
 * sgpu_edge_setup, thus no gap; in rare cases a long thin part at a vertex can differ by one pixel
 * from sgpu_poly_setup (the DDA rounding of sgpu_tri.h, the retired RTL). */
int sgpu_poly_entries(struct sgpu_entry *out, const int32_t (*v)[2], unsigned n, unsigned order, uint32_t argb,
                      unsigned width, unsigned height);

/* List builder. src has src_units units: a sequence of entries of 1 or more
 * units (sgpu_units(): RECT 1, TRAP 2 to 7, TRI 3 to 7, POLY 4 to 7) in draw order, for example
 * the output of sgpu_tri_setup and sgpu_rect, one after the other. An END
 * unit in src ends src. An entry that src_units cuts is not copied. The function
 * sorts the entries by (y0, order) into dst (stable: entries with the same
 * y0 and order keep their src order, thus their draw order) and appends one
 * END unit. dst must not overlap src and must have space for dst_units units.
 * Returns the number of units in dst including END, or 0 if dst is too small
 * (dst_units < units of the entries + 1) or if out of memory.
 * Time: O(n). If the orders do not decrease in src (the draw order), one counting sort by y0
 * copies each entry directly to dst. Else a radix sort of 64-bit records (2 passes of 8 bits for
 * the order, 1 counting pass for y0) and a copy in this sequence. The result is bit-identical to
 * the first implementation (sw/tools/sgpu_list_check.c, make check-list). src_units < 2^32. */
size_t sgpu_list_build(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src,
                       size_t src_units);

/* Hardware list sort (sgpu_core G_HW_SORT, CAPS bit 3, doc/ARCHITECTURE.md section 7.7): the
 * bit-exact model of the unit sgpu_list_sort. The source src has at most len units (register
 * SORT_LEN). The source ends at the first entry with op END, or at len units; an entry that len
 * cuts is dropped and ends the source. The number of units of an entry comes from its unit 0 only
 * (sgpu_units, no check of the CONT units). An entry with y0 >= lines (sgpu_core: G_V_ACTIVE) is
 * dropped. dst gets the other entries sorted by (y0, order), stable, and one END unit.
 * If the orders of the kept entries do not decrease (in src order), the unit makes one pass by
 * y0 (info->passes = 1), else three passes: order bits 7:0, order bits 15:8, y0 (LSD radix,
 * info->passes = 3). Both give the order of sgpu_list_build of the kept entries.
 * Returns the units in dst including END, or 0 if dst_units is too small or out of memory. */
struct sgpu_sort_info {
    unsigned units;     /* units of the sorted list without END (register SORT_UNITS) */
    unsigned read;      /* units of the source up to its end (the entries before END or the cut) */
    unsigned dropped;   /* entries with y0 >= lines and an entry that len cuts (SORT_DROP) */
    unsigned passes;    /* 1 or 3 (SORT_CTRL bit 2: 3 passes) */
};

size_t sgpu_list_sort_ref(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src, size_t len,
                          unsigned lines, struct sgpu_sort_info *info);

/* ------------------------------------------------------- indexed entries --
 * ITRI and IPOLY (sgpu_list.h, doc/ARCHITECTURE.md section 7.9): the list sort of
 * a hardware with SGPU_CAPS_HW_INDEX expands them in its last pass. The functions below are the bit-exact
 * model. caps: SGPU_CAPS_HW_POLY (POLY and IPOLY entries), SGPU_CAPS_POLY_Z (POLY and IPOLY with SGPU_F_Z);
 * the other bits have no effect here. */

/* A vertex buffer (bank) of the model: rec points to the 32-bit words of record 0 (4 words for each record, 2
 * with rec8), limit is VB_LIMIT (0 .. 65535 records, 0: no bank; the valid indices are 0 .. limit - 1, thus
 * index 65535 is never valid), type is the record type (VB_BASE bits 5:1, SGPU_VB_TYPE): it must be 0, a bank
 * with another type has no valid record (each reference counts in IDX_ERR). */
struct sgpu_vbank {
    const uint32_t *rec;
    unsigned limit;
    int rec8;
    unsigned type;
};

/* Counters of the expansion (registers IDX_IN, IDX_MISS, IDX_ERR) */
struct sgpu_ix_info {
    unsigned in;     /* ITRI and IPOLY entries that the last pass expanded */
    unsigned miss;   /* line fills of the vertex cache */
    unsigned err;    /* invalid vertex references */
};

/* Lines of the vertex cache of sgpu_core (4 records each, 2048 records) */
#define SGPU_VC_LINES 512u

/* Units of an entry in the list sort (unit 0 only): RECT, TRAP and TRI as sgpu_units; POLY as sgpu_units
 * with SGPU_CAPS_HW_POLY (with SGPU_F_Z only with SGPU_CAPS_POLY_Z), else 1; ITRI 1; IPOLY 2 (3 with SGPU_F_Z,
 * only with SGPU_CAPS_POLY_Z) with SGPU_CAPS_HW_POLY and a valid n and flags, else 1. */
unsigned sgpu_ix_units(const struct sgpu_entry *e, unsigned caps);

/* Units of the entry after the expansion: ITRI 3 + Z + 3 G (with SGPU_CAPS_PACK_TRI those of the PTRI), IPOLY the units of its POLY entry (1 if it has 1
 * unit), else sgpu_ix_units. */
unsigned sgpu_ix_xunits(const struct sgpu_entry *e, unsigned caps);

/* Packed triangles (SGPU_OP_PTRI, sgpu_list.h). sgpu_tri_pack: the PTRI of the TRI e, with a raster unit if a raster or
 * offset field is not 0; returns the units (at most SGPU_PTRI_MAX_UNITS). sgpu_tri_unpack: the TRI that the list
 * fetcher makes of the PTRI e; returns the units. */
#define SGPU_PTRI_MAX_UNITS 4u
#define SGPU_PTRI_BAD (-131072)   /* a coordinate outside SGPU_TRI_VMIN .. SGPU_TRI_VMAX */
unsigned sgpu_tri_pack(struct sgpu_entry out[SGPU_PTRI_MAX_UNITS], const struct sgpu_entry *e);
unsigned sgpu_tri_unpack(struct sgpu_entry out[SGPU_TRI_MAX_UNITS], const struct sgpu_entry *e);

/* Writes the sorted list src (units, without END) with each TRI and PTRI in the packed form of sgpu_tri_pack, to
 * compare lists of both formats. dst has space for units. Returns the units in dst. */
size_t sgpu_list_pack(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units);

/* Copies the sorted list src of the hardware (units, with or without END) to dst with each PFLAT (G_PACK_FLAT) as its PTRI,
 * RGB2 = 0. dst NULL: only the length. Returns the units of dst (at most 3 * units / 2). */
size_t sgpu_list_unflat(struct sgpu_entry *dst, const struct sgpu_entry *src, size_t units);

/* The expansion of entry e (unit 0 and its sgpu_ix_units units) into out (sgpu_ix_xunits units, at most 7).
 * Another entry is copied. *err (can be NULL) gets the invalid vertex references. Returns the units. */
unsigned sgpu_ix_expand(struct sgpu_entry *out, const struct sgpu_entry *e, const struct sgpu_vbank vb[SGPU_VB_BANKS],
                        unsigned caps, unsigned *err);

/* The indexed entry of the TRI or POLY entry e (unit 0 and all units): ITRI (1 unit) or IPOLY (2 or 3 units)
 * with the same flags, y0, order and color, the bank and the indices idx[0 .. n-1] of the vertices. The
 * expansion with records that have the vertex values of e (x, y; for a TRI with SGPU_F_Z z, with SGPU_F_G the
 * color bytes) gives e again, bit for bit. Returns the units, or 0 if e is not a TRI or a valid POLY. */
unsigned sgpu_ix_entry(struct sgpu_entry *out, const struct sgpu_entry *e, unsigned bank, const uint16_t *idx);

/* The indexed entries of the entries e[0 .. units-1] of one polygon (the output of a setup function for the
 * vertices v[0 .. n-1], for example sgpu_tri_entry_vis, sgpu_tri_entry_zg or sgpu_poly_entries), in place.
 * gi[j] is the vertex number of v[j] in the vertex buffer: record gi[j] & 0xFFFF of bank gi[j] >> 16. Each
 * TRI and each valid POLY entry whose vertices are all in v (equal x and y: the vertex after the vertex of the
 * last match, else the first match), in one bank and
 * at a record below 65535 becomes its ITRI or IPOLY entry (sgpu_ix_entry); the other entries stay. The records
 * must have the values of the vertices (x, y; for a TRI with SGPU_F_Z or SGPU_F_G also z and the color), thus
 * the expansion gives the entries again, bit for bit. Returns the units after the change (at most units). */
size_t sgpu_ix_convert(struct sgpu_entry *e, size_t units, const int32_t (*v)[2], const uint32_t *gi, unsigned n);

/* The hardware list sort with indexed entries (G_HW_INDEX): sgpu_list_sort_ref with the units of
 * sgpu_ix_units for the source, len and the order passes, and the expansion of each entry in the last pass
 * (the y0 pass): dst gets the entries of sgpu_ix_expand, sorted, and END; info->units counts the expanded
 * units (SORT_UNITS), info->read the units of the source. ix gets the counters; the vertex cache model has
 * vc_lines lines of 4 records (direct mapped, 0: SGPU_VC_LINES): line i / 4 of bank b is in the slot
 * (i / 4 + b vc_lines / 8) mod vc_lines; the lookups are the valid references of the expanded entries in the
 * sequence of the last pass (ITRI i0, i1, i2; IPOLY i0 .. in-1), a miss fills the line. The cache is empty at
 * the start. Returns the units in dst with END, or 0 if dst_units is too small or out of memory. */
size_t sgpu_list_sort_ix_ref(struct sgpu_entry *dst, size_t dst_units, const struct sgpu_entry *src, size_t len,
                             unsigned lines, const struct sgpu_vbank vb[SGPU_VB_BANKS], unsigned caps,
                             unsigned vc_lines, struct sgpu_sort_info *info, struct sgpu_ix_info *ix);

#endif /* SGPU_TRI_H */
