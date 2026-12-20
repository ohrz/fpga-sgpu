/* -----------------------------------------------------------------------------
 * File       : sgpu_tri_check.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-28
 * Description: Host check of the triangle setup (doc/ARCHITECTURE.md section
 *              7.4). Parts:
 *
 *              a) Coverage: random triangles of different classes. Each one
 *                 goes through sgpu_tri_setup and the reference renderer
 *                 (the hardware DDA). An exact rasterizer (edge functions in
 *                 int64 at the pixel centers, top-left rule) gives the ideal
 *                 coverage. The tool counts the pixels that differ.
 *              b) Watertight: meshes that cover the full screen and more
 *                 (grids, strips, fans with long edges, random point
 *                 triangulations). All triangles have the color 0x80808080
 *                 (alpha 50 %). Each pixel must have the value of one blend
 *                 (0x80808080): 0 is a gap, another value is a double pixel.
 *                 The exact rasterizer also checks that the mesh is valid.
 *              c) Format: sgpu_list_build (sort by y0 and order, stable,
 *                 END, CONT) and the unit walk and TRAP semantics of the
 *                 reference renderer (cut TRAP, TRAP without CONT, stray
 *                 CONT, unknown op, ceil, 32-bit wrap, clip at the height).
 *              d) Bit identity: sgpu_edge_setup, sgpu_tri_setup and
 *                 sgpu_tri_setup_edges against a copy of the first
 *                 implementation (int64 floor and ceil divisions). Random
 *                 edges in the full range, small dy (1/16 px) with large dx,
 *                 all 16 phases of ya with dy 0 .. 400, exact divisions and
 *                 +-1, the saturation of dx, edge(a, b) = edge(b, a), and
 *                 random triangles (classes of part a, full range, tiny,
 *                 vertices at and outside the range limits). 0 differences
 *                 are necessary.
 *              e) Format v3: for random triangles (classes of part
 *                 a), a list of 2 TRAP entries (sgpu_tri_setup), a list of
 *                 TRAP entries with the switch unit (sgpu_tri_setup_s) and
 *                 a list of TRI entries (sgpu_tri_entry, the hardware setup
 *                 in the reference renderer) give the same overlay (alpha
 *                 50 %, overlaps). SGPU_F_CULL, the unit walk of 3-unit
 *                 entries (cut, bad unit 2) and sgpu_list_build with v3
 *                 entries. 0 differences are necessary.
 *              f) Planes: sgpu_tri_plane for random triangles (classes
 *                 of part a) and random vertex values (32 bits): at random
 *                 pixels of the screen, the plane value P(x, y) (uint32 wrap,
 *                 sgpu_plane_at) against the exact interpolation (int128):
 *                 the error must be at most 0.5 (|x + 0.5 - X0| +
 *                 |y + 0.5 - Y0| + 1) (16.16 units, sgpu_tri.h). A triangle
 *                 with the same color at its 3 vertices gets this color.
 *
 *              The meshes are "normal" (grids, strips, fans with edges of
 *              about the screen size) or "stress" (fans with edges of
 *              3800 px, random point triangulations: these have edges of up
 *              to 12000 px to the vertices of the large start triangle). With the 16 fraction bits of dx, a stress mesh
 *              can have a few double pixels (sgpu_tri.h): the tool reports
 *              them and checks that each one comes from an inverted span.
 *
 *              Usage: sgpu_tri_check [-n SCALE] [-s SEED] [-v] [-d]
 *                                    [-e]
 *                -n SCALE  number of random triangles in percent (default 100)
 *                -s SEED   random seed (default 1)
 *                -v        print each mesh
 *                -d        only part d (for example on the board, with the
 *                          compiler options of the demo for sgpu_tri.c; on
 *                          the Cortex-A9, compile this file with -O1, -O3
 *                          takes more than 10 minutes)
 *                -e        only part e
 *                -f        only part f
 *              Exit status 1 if a mesh has a gap, if a normal mesh has a
 *              double pixel, if a double pixel is not the result of an
 *              inverted span, if a check of part c fails, or if part d
 *              or part e finds a difference, or if part f finds an error
 *              out of the limit.
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sgpu_ref.h"
#include "sgpu_tri.h"

/* ---------------------------------------------------------------- random -- */
static uint64_t rs = 1;
static uint64_t rnd64(void)
{
    rs ^= rs >> 12;
    rs ^= rs << 25;
    rs ^= rs >> 27;
    return rs * 0x2545F4914F6CDD1DULL;
}
/* integer in [lo, hi] */
static int64_t rint_in(int64_t lo, int64_t hi)
{
    return lo + (int64_t)(rnd64() % (uint64_t)(hi - lo + 1));
}
static double rnd_u(void) { return (double)(rnd64() >> 11) / 9007199254740992.0; }

static int32_t clampv(int64_t v)
{
    return (int32_t)(v < SGPU_TRI_VMIN ? SGPU_TRI_VMIN : v > SGPU_TRI_VMAX ? SGPU_TRI_VMAX : v);
}

/* ------------------------------------------------------- exact rasterizer -- */
static int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
static int64_t ceil_div(int64_t a, int64_t b) { return -floor_div(-a, b); }

/* Adds 1 to cnt[p] for each pixel p whose center is in the triangle (top-left rule). Independent of
 * sgpu_tri.c: edge functions E(p) = (bx - ax)(py - ay) - (by - ay)(px - ax) at p = (16x + 8, 16y + 8). */
static void exact_raster(const int32_t v[3][2], int W, int H, uint8_t *cnt)
{
    int64_t p[3][2];
    for (int i = 0; i < 3; i++) {
        p[i][0] = v[i][0];
        p[i][1] = v[i][1];
    }
    int64_t area = (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[1][1] - p[0][1]) * (p[2][0] - p[0][0]);
    if (area == 0)
        return;
    if (area < 0) {   /* make E > 0 inside (in y-down coordinates: left edges go up) */
        int64_t t0 = p[1][0], t1 = p[1][1];
        p[1][0] = p[2][0];
        p[1][1] = p[2][1];
        p[2][0] = t0;
        p[2][1] = t1;
    }
    int64_t ex[3], ey[3], bias[3], ax[3], ay[3];
    int64_t minx = p[0][0], maxx = p[0][0], miny = p[0][1], maxy = p[0][1];
    for (int i = 0; i < 3; i++) {
        const int64_t *a = p[i], *b = p[(i + 1) % 3];
        ax[i] = a[0];
        ay[i] = a[1];
        ex[i] = b[0] - a[0];
        ey[i] = b[1] - a[1];
        int top_left = ey[i] < 0 || (ey[i] == 0 && ex[i] > 0);
        bias[i] = top_left ? 0 : -1;
        minx = a[0] < minx ? a[0] : minx;
        maxx = a[0] > maxx ? a[0] : maxx;
        miny = a[1] < miny ? a[1] : miny;
        maxy = a[1] > maxy ? a[1] : maxy;
    }
    int64_t x0 = ceil_div(minx - 8, 16), x1 = floor_div(maxx - 8, 16);
    int64_t y0 = ceil_div(miny - 8, 16), y1 = floor_div(maxy - 8, 16);
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > W - 1 ? W - 1 : x1;
    y1 = y1 > H - 1 ? H - 1 : y1;
    for (int64_t y = y0; y <= y1; y++) {
        int64_t py = 16 * y + 8, px = 16 * x0 + 8, e[3];
        for (int i = 0; i < 3; i++)
            e[i] = ex[i] * (py - ay[i]) - ey[i] * (px - ax[i]) + bias[i];
        for (int64_t x = x0; x <= x1; x++) {
            if (e[0] >= 0 && e[1] >= 0 && e[2] >= 0)
                cnt[y * W + x]++;
            for (int i = 0; i < 3; i++)
                e[i] -= 16 * ey[i];
        }
    }
}

/* distance in pixels of the center of pixel (x, y) to the nearest edge line */
static double edge_dist(const int32_t v[3][2], int x, int y)
{
    double best = 1e30, px = 16.0 * x + 8, py = 16.0 * y + 8;
    for (int i = 0; i < 3; i++) {
        const int32_t *a = v[i], *b = v[(i + 1) % 3];
        double ex = b[0] - a[0], ey = b[1] - a[1], len = sqrt(ex * ex + ey * ey);
        if (len == 0)
            continue;
        double d = fabs(ex * (py - a[1]) - ey * (px - a[0])) / len / 16.0;
        best = d < best ? d : best;
    }
    return best;
}

/* -------------------------------------------------------------- part a -- */
enum { C_SMALL, C_MEDIUM, C_THIN, C_HORIZ, C_VERT, C_OUTSIDE, C_LARGE, C_GRID, C_NCLASS };
static const char *const class_name[C_NCLASS] = {
    "small (1-8 px)", "medium", "thin (width < 1 px)", "near horizontal", "near vertical",
    "partly outside", "large (full range)", "on the pixel grid"
};
static const int class_w[C_NCLASS] = { 64, 256, 256, 256, 256, 256, 1280, 128 };
static const int class_h[C_NCLASS] = { 64, 192, 192, 192, 192, 192, 720, 96 };
static const int class_n[C_NCLASS] = { 40000, 20000, 20000, 20000, 20000, 20000, 1000, 20000 };

static void random_tri(int c, int W, int H, int32_t v[3][2])
{
    int64_t w16 = 16 * (int64_t)W, h16 = 16 * (int64_t)H;
    switch (c) {
    case C_SMALL: {
        int64_t cx = rint_in(0, w16), cy = rint_in(0, h16), s = rint_in(16, 128);
        for (int i = 0; i < 3; i++) {
            v[i][0] = (int32_t)(cx + rint_in(0, s));
            v[i][1] = (int32_t)(cy + rint_in(0, s));
        }
        break;
    }
    case C_MEDIUM:
        for (int i = 0; i < 3; i++) {
            v[i][0] = (int32_t)rint_in(-160, w16 + 160);
            v[i][1] = (int32_t)rint_in(-160, h16 + 160);
        }
        break;
    case C_THIN: {   /* the third vertex is near the line of the first two */
        for (int i = 0; i < 2; i++) {
            v[i][0] = (int32_t)rint_in(0, w16);
            v[i][1] = (int32_t)rint_in(0, h16);
        }
        double t = rnd_u(), dx = v[1][0] - v[0][0], dy = v[1][1] - v[0][1], len = sqrt(dx * dx + dy * dy) + 1;
        double off = (rnd_u() * 2 - 1) * 16.0;   /* up to 1 px */
        v[2][0] = (int32_t)lround(v[0][0] + t * dx - dy / len * off);
        v[2][1] = (int32_t)lround(v[0][1] + t * dy + dx / len * off);
        break;
    }
    case C_HORIZ: {
        int64_t y = rint_in(0, h16), dy = rint_in(1, 48);
        for (int i = 0; i < 3; i++) {
            v[i][0] = (int32_t)rint_in(-320, w16 + 320);
            v[i][1] = (int32_t)(y + rint_in(0, dy));
        }
        break;
    }
    case C_VERT: {
        int64_t x = rint_in(0, w16), dx = rint_in(1, 48);
        for (int i = 0; i < 3; i++) {
            v[i][0] = (int32_t)(x + rint_in(0, dx));
            v[i][1] = (int32_t)rint_in(-320, h16 + 320);
        }
        break;
    }
    case C_OUTSIDE:
        for (int i = 0; i < 3; i++) {
            v[i][0] = (int32_t)rint_in(-w16, 2 * w16);
            v[i][1] = (int32_t)rint_in(-h16, 2 * h16);
        }
        break;
    case C_LARGE:
        for (int i = 0; i < 3; i++) {
            v[i][0] = (int32_t)rint_in(SGPU_TRI_VMIN, SGPU_TRI_VMAX);
            v[i][1] = (int32_t)rint_in(SGPU_TRI_VMIN, SGPU_TRI_VMAX);
        }
        break;
    default:   /* C_GRID: integer pixel positions or pixel centers, many ties */
        for (int i = 0; i < 3; i++) {
            int64_t o = (rnd64() & 1) ? 8 : 0;
            v[i][0] = (int32_t)(16 * rint_in(-8, W + 8) + o);
            v[i][1] = (int32_t)(16 * rint_in(-8, H + 8) + o);
        }
        break;
    }
}

static int part_a(int scale)
{
    struct sgpu_entry list[5];
    printf("a) coverage of sgpu_tri_setup + sgpu_ref_render against the exact rasterizer\n");
    printf("   %-22s %9s %12s %9s %10s %9s %9s\n", "class", "triangles", "pixels", "diff px", "rate", "tri diff",
           "max dist");
    long long tp = 0, td = 0, tt = 0;
    for (int c = 0; c < C_NCLASS; c++) {
        int W = class_w[c], H = class_h[c];
        long n = (long)class_n[c] * scale / 100;
        uint32_t *ovl = malloc((size_t)W * H * 4);
        uint8_t *cnt = malloc((size_t)W * H);
        long long pix = 0, diff = 0, tdiff = 0;
        double dmax = 0;
        for (long k = 0; k < n; k++) {
            int32_t v[3][2];
            random_tri(c, W, H, v);
            int u = sgpu_tri_setup(list, (const int32_t(*)[2])v, 0, 0xFFFFFFFFu, (unsigned)W, (unsigned)H);
            list[u] = sgpu_end();
            sgpu_ref_render(list, (size_t)u + 1, (unsigned)W, (unsigned)H, ovl);
            memset(cnt, 0, (size_t)W * H);
            exact_raster((const int32_t(*)[2])v, W, H, cnt);
            int any = 0;
            for (int p = 0; p < W * H; p++) {
                pix += cnt[p];
                if ((ovl[p] != 0) != (cnt[p] != 0)) {
                    diff++;
                    any = 1;
                    double d = edge_dist((const int32_t(*)[2])v, p % W, p / W);
                    dmax = d > dmax ? d : dmax;
                }
            }
            tdiff += any;
        }
        printf("   %-22s %9ld %12lld %9lld %10.2e %9lld %9.2e\n", class_name[c], n, pix, diff,
               pix ? (double)diff / (double)pix : 0.0, tdiff, dmax);
        tp += pix;
        td += diff;
        tt += n;
        free(ovl);
        free(cnt);
    }
    printf("   %-22s %9lld %12lld %9lld %10.2e\n", "all", tt, tp, td, tp ? (double)td / (double)tp : 0.0);
    printf("   (max dist: largest distance in pixels of a differing pixel center to the nearest edge line)\n");
    return 0;
}

/* -------------------------------------------------------------- part b -- */
struct mesh {
    int32_t (*v)[2];
    int (*t)[3];
    int nv, nt, cv, ct;
};

static int mesh_vertex(struct mesh *m, int64_t x, int64_t y)
{
    if (m->nv == m->cv) {
        m->cv = m->cv ? 2 * m->cv : 1024;
        m->v = realloc(m->v, (size_t)m->cv * sizeof(*m->v));
    }
    m->v[m->nv][0] = clampv(x);
    m->v[m->nv][1] = clampv(y);
    return m->nv++;
}

static void mesh_tri(struct mesh *m, int a, int b, int c)
{
    if (m->nt == m->ct) {
        m->ct = m->ct ? 2 * m->ct : 1024;
        m->t = realloc(m->t, (size_t)m->ct * sizeof(*m->t));
    }
    m->t[m->nt][0] = a;
    m->t[m->nt][1] = b;
    m->t[m->nt][2] = c;
    m->nt++;
}

/* Grid of cols x rows cells over [-mx, W + mx] x [-my, H + my], jitter (fraction of a cell, < 0.25 keeps the
 * cells convex) and a random diagonal. snap: 0 subpixel, 1 integer pixels, 2 pixel centers. */
static void mesh_grid(struct mesh *m, int W, int H, int cols, int rows, double jit, int snap)
{
    double x0 = -0.5 * W / cols - 3, y0 = -0.5 * H / rows - 3;
    double cw = (W - 2 * x0) / cols, ch = (H - 2 * y0) / rows;
    int base = m->nv;
    for (int r = 0; r <= rows; r++)
        for (int c = 0; c <= cols; c++) {
            double x = x0 + c * cw, y = y0 + r * ch;
            if (c > 0 && c < cols)
                x += (rnd_u() * 2 - 1) * jit * cw;
            if (r > 0 && r < rows)
                y += (rnd_u() * 2 - 1) * jit * ch;
            int64_t X = llround(x * 16), Y = llround(y * 16);
            if (snap) {
                X = 16 * llround(x) + (snap == 2 ? 8 : 0);
                Y = 16 * llround(y) + (snap == 2 ? 8 : 0);
            }
            mesh_vertex(m, X, Y);
        }
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            int a = base + r * (cols + 1) + c, b = a + 1, d = a + cols + 1, e = d + 1;
            if (rnd64() & 1) {
                mesh_tri(m, a, b, e);
                mesh_tri(m, a, e, d);
            } else {
                mesh_tri(m, a, b, d);
                mesh_tri(m, b, e, d);
            }
        }
}

/* Strip of long thin triangles: n vertices on a line above the screen and n below (vertical strip), or on a
 * line left and right of the screen (horizontal strip). Adjacent long edges share a vertex at one end. */
static void mesh_strip(struct mesh *m, int W, int H, int n, int horizontal, double ext)
{
    int base = m->nv;
    for (int i = 0; i < n; i++) {
        double f = (double)i / (n - 1);
        if (!horizontal) {
            double x = -8 + f * (W + 16);
            mesh_vertex(m, llround((x + (rnd_u() - 0.5) * 0.4) * 16), llround(-ext * 16));
            mesh_vertex(m, llround((x + (rnd_u() - 0.5) * 0.4) * 16), llround((H + ext) * 16));
        } else {
            double y = -8 + f * (H + 16);
            mesh_vertex(m, llround(-ext * 16), llround((y + (rnd_u() - 0.5) * 0.4) * 16));
            mesh_vertex(m, llround((W + ext) * 16), llround((y + (rnd_u() - 0.5) * 0.4) * 16));
        }
    }
    for (int i = 0; i + 1 < n; i++) {
        int a = base + 2 * i, b = a + 1, c = a + 2, d = a + 3;
        mesh_tri(m, a, b, c);
        mesh_tri(m, c, b, d);
    }
}

/* Fan: center (cx, cy) and n vertices on a circle of radius r (pixels) */
static void mesh_fan(struct mesh *m, double cx, double cy, double r, int n, int snap)
{
    int c = mesh_vertex(m, llround(cx * 16), llround(cy * 16));
    int base = m->nv;
    double ph = rnd_u() * 6.283185307179586;
    for (int i = 0; i < n; i++) {
        double a = ph + 6.283185307179586 * i / n;
        double x = cx + r * cos(a), y = cy + r * sin(a);
        mesh_vertex(m, snap ? 16 * llround(x) : llround(x * 16), snap ? 16 * llround(y) : llround(y * 16));
    }
    for (int i = 0; i < n; i++)
        mesh_tri(m, c, base + i, base + (i + 1) % n);
}

static int64_t orient(const int32_t *a, const int32_t *b, const int32_t *c)
{
    return ((int64_t)b[0] - a[0]) * ((int64_t)c[1] - a[1]) - ((int64_t)b[1] - a[1]) * ((int64_t)c[0] - a[0]);
}

/* Random point triangulation: a large triangle around the screen, then n random points (28.4) in the
 * screen (clustered if cluster != 0), each one splits the triangle that contains it into three. No edge
 * flips, thus many thin triangles. */
static void mesh_insert(struct mesh *m, int W, int H, int n, int cluster)
{
    int a = mesh_vertex(m, SGPU_TRI_VMIN, SGPU_TRI_VMIN);
    int b = mesh_vertex(m, SGPU_TRI_VMAX, SGPU_TRI_VMIN);
    int c = mesh_vertex(m, SGPU_TRI_VMIN, SGPU_TRI_VMAX);
    int t0 = m->nt;
    mesh_tri(m, a, b, c);
    double ccx = W * (0.3 + 0.4 * rnd_u()), ccy = H * (0.3 + 0.4 * rnd_u());
    for (int k = 0; k < n; k++) {
        int64_t x, y;
        if (cluster) {
            double r = (W + H) * 0.15 * rnd_u() * rnd_u(), ang = rnd_u() * 6.283185307179586;
            x = llround((ccx + r * cos(ang)) * 16);
            y = llround((ccy + r * sin(ang)) * 16);
        } else {
            x = rint_in(-160, 16 * (int64_t)W + 160);
            y = rint_in(-160, 16 * (int64_t)H + 160);
        }
        int32_t p[2] = { (int32_t)x, (int32_t)y };
        for (int t = t0; t < m->nt; t++) {
            int *tr = m->t[t];
            int64_t o0 = orient(m->v[tr[0]], m->v[tr[1]], p), o1 = orient(m->v[tr[1]], m->v[tr[2]], p);
            int64_t o2 = orient(m->v[tr[2]], m->v[tr[0]], p), s = orient(m->v[tr[0]], m->v[tr[1]], m->v[tr[2]]);
            if (s < 0) {
                o0 = -o0;
                o1 = -o1;
                o2 = -o2;
            }
            if (o0 < 0 || o1 < 0 || o2 < 0)
                continue;
            if (o0 > 0 && o1 > 0 && o2 > 0) {   /* strictly inside, else skip the point */
                int pv = mesh_vertex(m, x, y), v0 = tr[0], v1 = tr[1], v2 = tr[2];
                m->t[t][2] = pv;                /* (v0, v1, p) */
                mesh_tri(m, v1, v2, pv);
                mesh_tri(m, v2, v0, pv);
            }
            break;
        }
    }
}

struct wt_result {
    long long gaps, doubles, invalid, diff, inverted;
    int units, maxactive;
};

/* draw the mesh with alpha 50 % and check each pixel */
static struct wt_result check_mesh(const struct mesh *m, int W, int H)
{
    struct wt_result r = { 0, 0, 0, 0, 0, 0, 0 };
    struct sgpu_entry *src = malloc(((size_t)m->nt * 4 + 1) * sizeof(*src));
    struct sgpu_entry *list = malloc(((size_t)m->nt * 4 + 1) * sizeof(*list));
    uint32_t *ovl = malloc((size_t)W * H * 4);
    uint8_t *cnt = calloc((size_t)W * H, 1);
    int *act = calloc((size_t)H + 1, sizeof(int));
    size_t n = 0;
    for (int t = 0; t < m->nt; t++) {
        int32_t v[3][2];
        for (int i = 0; i < 3; i++) {
            v[i][0] = m->v[m->t[t][i]][0];
            v[i][1] = m->v[m->t[t][i]][1];
        }
        n += (size_t)sgpu_tri_setup(&src[n], (const int32_t(*)[2])v, (unsigned)t & 0xFFFFu, 0x80808080u,
                                    (unsigned)W, (unsigned)H);
        exact_raster((const int32_t(*)[2])v, W, H, cnt);
    }
    for (size_t i = 0; i < n; i += 2) {
        uint32_t l = (uint32_t)sgpu_trap_xl(&src[i]), rr = (uint32_t)sgpu_trap_xr(&src[i]);
        for (unsigned y = sgpu_y0(&src[i]); y < sgpu_y1(&src[i]); y++) {
            act[y]++;
            /* inverted span: ceil(L) > ceil(R), the neighbors of the trapezoid then overlap */
            int64_t cl = floor_div((int64_t)(int32_t)l + 0xFFFF, 65536), cr = floor_div((int64_t)(int32_t)rr + 0xFFFF, 65536);
            cl = cl < 0 ? 0 : cl > W ? W : cl;
            cr = cr < 0 ? 0 : cr > W ? W : cr;
            if (cl > cr)
                r.inverted += cl - cr;
            l += (uint32_t)sgpu_trap_dxl(&src[i]);
            rr += (uint32_t)sgpu_trap_dxr(&src[i]);
        }
    }
    for (int y = 0; y < H; y++)
        r.maxactive = act[y] > r.maxactive ? act[y] : r.maxactive;
    size_t units = sgpu_list_build(list, (size_t)m->nt * 4 + 1, src, n);
    r.units = (int)units;
    sgpu_ref_render(list, units, (unsigned)W, (unsigned)H, ovl);
    for (int p = 0; p < W * H; p++) {
        if (cnt[p] != 1)
            r.invalid++;
        if (ovl[p] == 0)
            r.gaps++;
        else if (ovl[p] != 0x80808080u)
            r.doubles++;
        if ((ovl[p] != 0) != (cnt[p] != 0) || (ovl[p] != 0x80808080u && cnt[p] == 1))
            r.diff++;
    }
    free(src);
    free(list);
    free(ovl);
    free(cnt);
    free(act);
    return r;
}

/* [0] normal meshes, [1] stress meshes (long, almost parallel edges at a shared bottom vertex) */
static long long wt_meshes[2], wt_tris[2], wt_gaps[2], wt_doubles[2], wt_inverted[2], wt_invalid, wt_unexplained;
static int verbose;

static void run_mesh(const char *name, struct mesh *m, int W, int H, int stress)
{
    struct wt_result r = check_mesh(m, W, H);
    wt_meshes[stress]++;
    wt_tris[stress] += m->nt;
    wt_gaps[stress] += r.gaps;
    wt_doubles[stress] += r.doubles;
    wt_inverted[stress] += r.inverted;
    wt_invalid += r.invalid;
    if (r.doubles > r.inverted)
        wt_unexplained += r.doubles - r.inverted;
    if (verbose || r.gaps || r.doubles || r.invalid)
        printf("   %-34s %4dx%-4d %6d tri %7d units  active max %4d  gaps %lld  doubles %lld  inverted %lld%s%s\n",
               name, W, H, m->nt, r.units, r.maxactive, r.gaps, r.doubles, r.inverted, stress ? "  (stress)" : "",
               r.invalid ? "  MESH INVALID" : "");
    m->nv = m->nt = 0;
}

static int part_b(int scale)
{
    struct mesh m = { 0 };
    static const int sizes[][2] = { { 64, 24 }, { 320, 240 }, { 1280, 720 } };
    char name[80];
    int rep = scale >= 100 ? scale / 100 : 1;
    printf("b) watertight: meshes over the full screen, alpha 50 %%, each pixel must be blended once\n");
    for (int k = 0; k < rep; k++)
        for (int s = 0; s < 3; s++) {
            int W = sizes[s][0], H = sizes[s][1];
            static const int grids[][2] = { { 4, 3 }, { 16, 9 }, { 48, 30 }, { 120, 70 } };
            for (int g = 0; g < 4; g++)
                for (int snap = 0; snap < 3; snap++) {
                    int cols = grids[g][0], rows = grids[g][1];
                    if (W < 300 && cols > 16)
                        continue;
                    snprintf(name, sizeof name, "grid %dx%d snap %d", cols, rows, snap);
                    mesh_grid(&m, W, H, cols, rows, snap ? 0.2 : 0.24, snap);
                    run_mesh(name, &m, W, H, 0);
                }
            static const int strips[] = { 3, 17, 200, 700 };
            for (int i = 0; i < 4; i++)
                for (int hz = 0; hz < 2; hz++) {
                    int n = strips[i];
                    if (n > (hz ? H : W) / 2 + 2)
                        continue;
                    snprintf(name, sizeof name, "strip %s %d", hz ? "horizontal" : "vertical", n);
                    mesh_strip(&m, W, H, n, hz, s == 2 ? 2000 : 10);
                    run_mesh(name, &m, W, H, 0);
                }
            /* fans: normal = edges of about the screen size (the polygon just covers the screen),
             * stress = edges of about 4000 px */
            static const int fans[] = { 5, 24, 360, 2000 };
            for (int st = 0; st < 2; st++)
                for (int i = st ? 1 : 0; i < (st ? 4 : 2); i++)
                    for (int pos = 0; pos < 3; pos++) {
                        /* center in the screen, near the bottom (long edges from far above), or random */
                        double cx = W * (pos == 2 ? rnd_u() : 0.5);
                        double cy = pos == 0 ? H * 0.5 : pos == 1 ? H - 0.3 : H * rnd_u();
                        double far = hypot(cx > W - cx ? cx : W - cx, cy > H - cy ? cy : H - cy);
                        double r = 1.1 * far / cos(3.14159265358979 / fans[i]) + 2;
                        if (st)
                            r = 3800;   /* the vertices stay in the range of sgpu_tri_setup */
                        for (int snap = 0; snap < 2; snap++) {
                            snprintf(name, sizeof name, "fan %d r %.0f pos %d%s", fans[i], r, pos, snap ? " snap" : "");
                            mesh_fan(&m, cx, cy, r, fans[i], snap);
                            run_mesh(name, &m, W, H, st);
                        }
                    }
            static const int pts[] = { 50, 500, 3000 };
            for (int i = 0; i < 3; i++)
                for (int cl = 0; cl < 2; cl++) {
                    snprintf(name, sizeof name, "random points %d%s", pts[i], cl ? " clustered" : "");
                    mesh_insert(&m, W, H, pts[i], cl);
                    run_mesh(name, &m, W, H, 1);   /* edges of up to 12000 px to the large triangle */
                }
        }
    for (int k = 0; k < 2; k++)
        printf("   %-6s meshes %4lld, %7lld triangles: gaps %lld, doubles %lld (inverted span pixels %lld)\n",
               k ? "stress" : "normal", wt_meshes[k], wt_tris[k], wt_gaps[k], wt_doubles[k], wt_inverted[k]);
    printf("   invalid mesh pixels (exact rasterizer) %lld, doubles not explained by an inverted span %lld\n",
           wt_invalid, wt_unexplained);
    printf("   (stress: fans with edges of 3800 px, random point triangulations with edges of up to 12000 px.\n"
           "   A double pixel there comes from the 16 fraction bits of dx, sgpu_tri.h.)\n");
    free(m.v);
    free(m.t);
    /* fail: a gap, an invalid mesh, a double pixel in a normal mesh, or a double pixel that is not
     * the result of an inverted span (DDA rounding) */
    return wt_gaps[0] || wt_gaps[1] || wt_doubles[0] || wt_invalid || wt_unexplained ? 1 : 0;
}

/* -------------------------------------------------------------- part c -- */
static int c_checks, c_errors;

static void expect(int ok, const char *what)
{
    c_checks++;
    if (!ok && ++c_errors <= 20)
        printf("   ERROR: %s\n", what);
}

/* sgpu_list_build: sort by (y0, order), stable, units, END, TRAP + CONT, cut TRAP, END in src, dst size */
static void check_build(void)
{
    enum { N = 3000 };
    static struct sgpu_entry src[2 * N + 2], dst[2 * N + 2];
    for (int rep = 0; rep < 200; rep++) {
        int n = rep < 3 ? rep : (int)rint_in(1, N);
        size_t u = 0;
        for (int i = 0; i < n; i++) {
            /* rep 100 and later: the full range of y0 and order (all radix passes, many keys);
             * rep 180 .. 189: one order, rep 190 and later: one y0 (a pass is skipped) */
            unsigned y0 = rep >= 190 ? 77u : (unsigned)rint_in(0, rep < 100 ? 40 : 8191);
            unsigned order = rep >= 180 && rep < 190 ? 5u : (unsigned)rint_in(0, rep < 100 ? 7 : rep < 150 ? 65535 : 3);
            if (rnd64() & 1) {
                src[u++] = sgpu_rect((unsigned)rint_in(0, 100), y0, 120, y0 + 3, order, (uint32_t)i);
            } else {
                sgpu_trap(&src[u], y0, y0 + 5, order, (uint32_t)i, (int32_t)rnd64(), (int32_t)rnd64(),
                          (int32_t)rnd64(), (int32_t)rnd64());
                u += 2;
            }
        }
        size_t r = sgpu_list_build(dst, u + 1, src, u);
        expect(r == u + 1, "list build: number of units");
        expect(sgpu_op(&dst[r - 1]) == SGPU_OP_END, "list build: END at the end");
        if (r >= 1 && u >= 1)
            expect(sgpu_list_build(dst, u, src, u) == 0, "list build: dst too small gives 0");
        uint32_t pk = 0;
        long ptag = -1;
        int seen = 0;
        for (size_t i = 0; i + 1 < r; i += sgpu_units(&dst[i])) {
            unsigned op = sgpu_op(&dst[i]);
            uint32_t key = (uint32_t)sgpu_y0(&dst[i]) << 16 | sgpu_order(&dst[i]);
            long tag = op == SGPU_OP_RECT ? (long)dst[i].w[3] : (long)dst[i].w[2];
            expect(op == SGPU_OP_RECT || op == SGPU_OP_TRAP, "list build: op");
            if (op == SGPU_OP_TRAP)
                expect(i + 2 < r && sgpu_op(&dst[i + 1]) == SGPU_OP_CONT, "list build: TRAP unit 1 is CONT");
            expect(i == 0 || key >= pk, "list build: sorted by (y0, order)");
            expect(i == 0 || key != pk || tag > ptag, "list build: stable for the same (y0, order)");
            pk = key;
            ptag = tag;
            seen++;
        }
        expect(seen == n, "list build: number of entries");
    }
    /* a TRAP that src_units cuts is not copied, END in src ends src */
    src[0] = sgpu_rect(0, 1, 2, 3, 0, 1);
    sgpu_trap(&src[1], 0, 2, 0, 2, 0, 0, 0, 0);
    expect(sgpu_list_build(dst, 8, src, 2) == 2, "list build: cut TRAP is not copied");
    src[1] = sgpu_end();
    src[2] = sgpu_rect(0, 0, 2, 3, 0, 1);
    expect(sgpu_list_build(dst, 8, src, 3) == 2, "list build: END in src ends src");
}

static int same_render(const struct sgpu_entry *a, size_t na, const struct sgpu_entry *b, size_t nb, int ra, int rb)
{
    enum { W = 32, H = 8 };
    static uint32_t oa[W * H], ob[W * H];
    int xa = sgpu_ref_render(a, na, W, H, oa), xb = sgpu_ref_render(b, nb, W, H, ob);
    return xa == ra && xb == rb && !memcmp(oa, ob, sizeof oa);
}

/* reference renderer: unit walk of the list fetcher and the TRAP semantics */
static void check_render(void)
{
    enum { W = 32, H = 8 };
    static uint32_t o[W * H];
    struct sgpu_entry a[8], b[8];
    struct sgpu_entry ra = sgpu_rect(1, 1, 20, 5, 0, 0xFF0000FFu), rc = sgpu_rect(5, 2, 9, 7, 1, 0x80008000u);
    /* TRAP cut by the unit limit: dropped, the list ends */
    a[0] = ra;
    sgpu_trap(&a[1], 0, 8, 2, 0xFFFFFFFFu, 0, 0, 10 << 16, 0);
    a[3] = rc;
    b[0] = ra;
    b[1] = sgpu_end();
    expect(same_render(a, 2, b, 2, 1, 1), "render: TRAP cut by the unit limit");
    /* TRAP whose unit 1 is not CONT: unit 0 dropped, the next unit is an entry */
    a[0] = ra;
    /* a[1] is still unit 0 of the TRAP, a[2] (its unit 1) becomes a RECT */
    a[2] = rc;
    a[3] = sgpu_end();
    b[0] = ra;
    b[1] = rc;
    b[2] = sgpu_end();
    expect(same_render(a, 4, b, 3, 3, 2), "render: TRAP without CONT, next unit drawn");
    /* TRAP followed by END */
    a[2] = sgpu_end();
    b[1] = sgpu_end();
    expect(same_render(a, 4, b, 2, 2, 1), "render: TRAP followed by END");
    /* stray CONT and unknown op: skip 1 unit each */
    a[0].w[0] = SGPU_OP_CONT << 24;
    a[0].w[1] = a[0].w[2] = a[0].w[3] = 0x12345678u;
    a[1] = sgpu_rect(0, 0, 32, 8, 3, 0xFFFFFFFFu);
    a[1].w[0] = 0x37u << 24;
    a[2] = rc;
    a[3] = sgpu_end();
    b[0] = rc;
    b[1] = sgpu_end();
    expect(same_render(a, 4, b, 2, 3, 1), "render: stray CONT and unknown op");
    /* ceil(L / 65536): xl = -1 -> 0, xl = 1 -> 1, xr = 0x30001 -> 4 */
    sgpu_trap(&a[0], 0, 1, 0, 0xFFFFFFFFu, -1, 0, 0x20000, 0);
    sgpu_trap(&a[2], 1, 2, 0, 0xFFFFFFFFu, 1, 0, 0x30000, 0);
    sgpu_trap(&a[4], 2, 3, 0, 0xFFFFFFFFu, 0, 0, 0x30001, 0);
    a[6] = sgpu_end();
    sgpu_ref_render(a, 7, W, H, o);
    expect(o[0] && o[1] && !o[2], "render: line 0 span [0, 2)");
    expect(!o[W] && o[W + 1] && o[W + 2] && !o[W + 3], "render: line 1 span [1, 3)");
    expect(o[2 * W] && o[2 * W + 3] && !o[2 * W + 4], "render: line 2 span [0, 4)");
    /* 32-bit wrap of the DDA: line 0 starts at 32767 px (empty), line 1 wraps to -32767 px -> [0, 10) */
    sgpu_trap(&a[0], 4, 6, 0, 0xFFFFFFFFu, 0x7FFF0000, 0x00020000, 10 << 16, 0);
    a[2] = sgpu_end();
    sgpu_ref_render(a, 3, W, H, o);
    int ok = 1;
    for (int x = 0; x < W; x++)
        ok &= !o[4 * W + x] && (o[5 * W + x] != 0) == (x < 10);
    expect(ok, "render: 32-bit wrap of xl + k * dxl");
    /* y1 > height and y0 >= height */
    sgpu_trap(&a[0], 6, 100, 0, 0xFFFFFFFFu, 0, 0, 1 << 16, 0);
    sgpu_trap(&a[2], 9, 12, 0, 0xFFFFFFFFu, 0, 0, 1 << 16, 0);
    a[4] = sgpu_end();
    sgpu_ref_render(a, 5, W, H, o);
    expect(o[6 * W] && o[7 * W] && !o[6 * W + 1], "render: y1 clipped to the height");
}

static int part_c(void)
{
    check_build();
    check_render();
    printf("c) list builder and reference renderer (format v2 cases): %d checks, %d errors\n", c_checks, c_errors);
    return c_errors ? 1 : 0;
}

/* -------------------------------------------------------------- part d -- */
/* Reference: the first implementation of the setup (int64 floor and ceil divisions), a
 * verbatim copy of sgpu_tri.c before the change to the FPU estimate. */
struct ref_edge {
    int64_t n0;   /* first line */
    int64_t x0;   /* X(n0), 16.16, minus 0.5 pixel */
    int32_t dx;   /* change for each line, 16.16 */
};

/* edge a -> b with (ya, xa) < (yb, xb) and ya < yb, 28.4 */
static void ref_edge_setup(struct ref_edge *e, const int32_t *a, const int32_t *b)
{
    int64_t xa = a[0], ya = a[1], ddx = (int64_t)b[0] - a[0], dy = (int64_t)b[1] - a[1];
    e->n0 = ceil_div(ya - 8, 16);
    e->x0 = xa * 4096 - 0x8000 + ceil_div((16 * e->n0 + 8 - ya) * ddx * 4096, dy);
    int64_t d = floor_div(ddx * 65536, dy);
    /* |d| > 2^31 only if dy < 16: the edge covers at most one line, d is not used */
    if (d > INT32_MAX)
        d = INT32_MAX;
    if (d < INT32_MIN)
        d = INT32_MIN;
    e->dx = (int32_t)d;
}

/* X(m) with the 32-bit wrap of the hardware DDA */
static int32_t ref_edge_at(const struct ref_edge *e, int64_t m)
{
    return (int32_t)(uint32_t)(uint64_t)(e->x0 + (m - e->n0) * e->dx);
}

static unsigned ref_emit(struct sgpu_entry *out, int64_t ya, int64_t yb, const struct ref_edge *l,
                         const struct ref_edge *r, unsigned order, uint32_t argb, unsigned height)
{
    int64_t y0 = ya > 0 ? ya : 0, y1 = yb < (int64_t)height ? yb : (int64_t)height;
    if (y0 >= y1)
        return 0;
    sgpu_trap(out, (unsigned)y0, (unsigned)y1, order, argb, ref_edge_at(l, y0), l->dx, ref_edge_at(r, y0), r->dx);
    return 2;
}

static int ref_vless(const int32_t *a, const int32_t *b)
{
    return a[1] < b[1] || (a[1] == b[1] && a[0] < b[0]);
}

static int ref_tri_setup(struct sgpu_entry out[4], const int32_t v[3][2], unsigned order, uint32_t argb,
                         unsigned width, unsigned height)
{
    int32_t xmin = INT32_MAX, xmax = INT32_MIN;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 2; j++)
            if (v[i][j] < SGPU_TRI_VMIN || v[i][j] > SGPU_TRI_VMAX)
                return 0;
        xmin = v[i][0] < xmin ? v[i][0] : xmin;
        xmax = v[i][0] > xmax ? v[i][0] : xmax;
    }
    if (xmax <= 8 - 16 || (int64_t)xmin > 16 * (int64_t)width + 8)
        return 0;
    const int32_t *t = v[0], *m = v[1], *b = v[2], *s;
    if (ref_vless(m, t)) { s = t; t = m; m = s; }
    if (ref_vless(b, m)) { s = m; m = b; b = s; }
    if (ref_vless(m, t)) { s = t; t = m; m = s; }
    int64_t cross = ((int64_t)b[0] - t[0]) * ((int64_t)m[1] - t[1]) - ((int64_t)m[0] - t[0]) * ((int64_t)b[1] - t[1]);
    if (cross == 0)
        return 0;
    int m_left = cross > 0;
    int64_t nt = ceil_div((int64_t)t[1] - 8, 16), nm = ceil_div((int64_t)m[1] - 8, 16);
    int64_t nb = ceil_div((int64_t)b[1] - 8, 16);
    if (nb <= nt || nb <= 0 || nt >= (int64_t)height)
        return 0;
    struct ref_edge etb, etm, emb;
    ref_edge_setup(&etb, t, b);
    unsigned n = 0;
    if (nm > nt) {
        ref_edge_setup(&etm, t, m);
        n += ref_emit(out + n, nt, nm, m_left ? &etm : &etb, m_left ? &etb : &etm, order, argb, height);
    }
    if (nb > nm) {
        ref_edge_setup(&emb, m, b);
        n += ref_emit(out + n, nm, nb, m_left ? &emb : &etb, m_left ? &etb : &emb, order, argb, height);
    }
    return (int)n;
}

static long long d_edges, d_tris, d_errors;

/* new edge (both vertex orders) against the reference edge; a and b in range */
static void check_edge(int32_t ax, int32_t ay, int32_t bx, int32_t by)
{
    int32_t a[2] = { ax, ay }, b[2] = { bx, by };
    const int32_t *p = a, *q = b;
    if (ref_vless(q, p)) {
        p = b;
        q = a;
    }
    struct sgpu_edge e1, e2;
    sgpu_edge_setup(&e1, a, b);
    sgpu_edge_setup(&e2, b, a);
    int64_t n0 = ceil_div((int64_t)p[1] - 8, 16), n1 = ceil_div((int64_t)q[1] - 8, 16);
    int ok = !memcmp(&e1, &e2, sizeof e1) && e1.n0 == n0 && e1.n1 == n1;
    if (ok && n1 > n0) {
        struct ref_edge r;
        ref_edge_setup(&r, p, q);
        ok = e1.dx == r.dx && e1.x0 == (int32_t)(uint32_t)(uint64_t)r.x0;
    } else if (ok) {
        ok = e1.x0 == 0 && e1.dx == 0;
    }
    d_edges++;
    if (!ok && ++d_errors <= 20)
        printf("   ERROR: edge (%d, %d) - (%d, %d)\n", ax, ay, bx, by);
}

/* sgpu_tri_setup and sgpu_tri_setup_edges against the reference */
static void check_tri(const int32_t v[3][2], unsigned W, unsigned H)
{
    struct sgpu_entry o0[4], o1[4], o2[4];
    memset(o0, 0, sizeof o0);
    memset(o1, 0, sizeof o1);
    memset(o2, 0, sizeof o2);
    unsigned order = (unsigned)(rnd64() & 0xFFFF);
    uint32_t argb = (uint32_t)rnd64();
    int u0 = ref_tri_setup(o0, v, order, argb, W, H);
    int u1 = sgpu_tri_setup(o1, v, order, argb, W, H);
    int in = 1;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 2; j++)
            in &= v[i][j] >= SGPU_TRI_VMIN && v[i][j] <= SGPU_TRI_VMAX;
    int u2 = u0;
    if (in) {   /* sgpu_edge_setup needs vertices in range */
        struct sgpu_edge e[3];
        const struct sgpu_edge *pe[3] = { &e[0], &e[1], &e[2] };
        for (int i = 0; i < 3; i++)   /* the vertex order of an edge is free */
            if (rnd64() & 1)
                sgpu_edge_setup(&e[i], v[i], v[(i + 1) % 3]);
            else
                sgpu_edge_setup(&e[i], v[(i + 1) % 3], v[i]);
        u2 = sgpu_tri_setup_edges(o2, v, pe, order, argb, W, H);
    } else {
        memcpy(o2, o0, sizeof o2);
    }
    d_tris++;
    if ((u0 != u1 || u0 != u2 || memcmp(o0, o1, sizeof o0) || memcmp(o0, o2, sizeof o0)) && ++d_errors <= 20)
        printf("   ERROR: triangle (%d, %d) (%d, %d) (%d, %d) %ux%u: units %d %d %d\n", v[0][0], v[0][1], v[1][0],
               v[1][1], v[2][0], v[2][1], W, H, u0, u1, u2);
}

static int32_t rv(void) { return (int32_t)rint_in(SGPU_TRI_VMIN, SGPU_TRI_VMAX); }

static int part_d(int scale)
{
    long n = 8000000L * scale / 100;
    const int32_t lo = SGPU_TRI_VMIN, hi = SGPU_TRI_VMAX;
    /* 1. edges: full range */
    for (long k = 0; k < n; k++)
        check_edge(rv(), rv(), rv(), rv());
    /* 2. small dy (1/16 .. 4 px) with any dx (huge slopes), all 16 phases of ya */
    for (long k = 0; k < n; k++) {
        int32_t ay = (int32_t)rint_in(lo, hi - 64), by = ay + (int32_t)rint_in(0, 64);
        check_edge(rv(), ay, rv(), by);
    }
    /* 3. exhaustive: all 16 phases of ya (also ya < 0), dy 1 .. 400, some dx */
    static const int32_t dxs[] = { 0, 1, -1, 7, -7, 15, -16, 4095, -4096, 65535, -65536, 131071, -131072,
                                   SGPU_TRI_VMAX - SGPU_TRI_VMIN, -(SGPU_TRI_VMAX - SGPU_TRI_VMIN) };
    for (int32_t ya = -40; ya < -24; ya++)
        for (int32_t dy = 0; dy <= 400; dy++)
            for (unsigned i = 0; i < sizeof dxs / sizeof dxs[0]; i++) {
                int32_t base = dxs[i] < 0 ? hi : lo;
                for (int32_t yo = 0; yo <= 2048; yo += 2048) {   /* ya < 0 and ya > 0 */
                    check_edge(base, ya + yo, base + dxs[i], ya + yo + dy);
                    check_edge(base + 3, ya + yo, base + 3 + dxs[i] / 3, ya + yo + dy);
                }
            }
    /* 4. exact divisions: dy divides ddx * 65536 or k * ddx * 4096; and ddx +- 1 */
    for (long k = 0; k < n / 4; k++) {
        int32_t dy = (int32_t)rint_in(1, hi - lo), g = dy;
        while (!(g & 1) && g > 1)
            g >>= 1;   /* odd part of dy: ddx * 65536 is a multiple of dy if g divides ddx */
        if (rnd64() & 1)
            g = dy;    /* also k * ddx * 4096 is a multiple of dy */
        int32_t m = (hi - lo) / g;
        if (m < 1)
            continue;
        int32_t ddx = g * (int32_t)rint_in(-m, m), ay = (int32_t)rint_in(lo, hi - dy);
        int32_t ax = ddx >= 0 ? (int32_t)rint_in(lo, hi - ddx) : (int32_t)rint_in(lo - ddx, hi);
        for (int32_t e = -1; e <= 1; e++) {
            int32_t bx = ax + ddx + e;
            if (bx >= lo && bx <= hi)
                check_edge(ax, ay, bx, ay + dy);
        }
    }
    /* 5. saturation of dx: ddx * 65536 / dy near +-2^31 */
    for (int32_t dy = 1; dy <= 7; dy++)
        for (int32_t e = -3; e <= 3; e++)
            for (int32_t ya = -20; ya < 20; ya++) {
                int32_t ddx = 32768 * dy + e;
                if (ddx > hi - lo)
                    continue;
                check_edge(lo, ya, lo + ddx, ya + dy);
                check_edge(hi, ya, hi - ddx, ya + dy);
                check_edge(lo + 1, ya, lo + 1 + ddx, ya + dy);
            }
    /* triangles: classes of part a in other sizes, full range, near the range limit, rotations */
    static const unsigned ws[] = { 64, 256, 1280, 1920, 8191 }, hs[] = { 24, 192, 720, 1080, 8191 };
    for (long k = 0; k < n; k++) {
        int32_t v[3][2];
        int c = (int)(k % (C_NCLASS + 3));
        unsigned si = (unsigned)(rnd64() % 5), W = ws[si], H = hs[si];
        if (c < C_NCLASS) {
            random_tri(c, (int)W, (int)H, v);
        } else if (c == C_NCLASS) {
            for (int i = 0; i < 3; i++) {
                v[i][0] = rv();
                v[i][1] = rv();
            }
        } else if (c == C_NCLASS + 1) {   /* tiny triangles, dy and dx of a few 1/16 px */
            int32_t x = rv() / 2, y = rv() / 2;
            for (int i = 0; i < 3; i++) {
                v[i][0] = x + (int32_t)rint_in(-40, 40);
                v[i][1] = y + (int32_t)rint_in(-40, 40);
            }
        } else {   /* vertices at and outside the range limits */
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 2; j++) {
                    int64_t r = rnd64() % 4;
                    v[i][j] = r == 0 ? lo - (int32_t)rint_in(0, 2) : r == 1 ? hi + (int32_t)rint_in(0, 2) : rv();
                }
        }
        check_tri((const int32_t(*)[2])v, W, H);
    }
    printf("d) bit identity of sgpu_edge_setup, sgpu_tri_setup, sgpu_tri_setup_edges against the int64 "
           "reference: %lld edges, %lld triangles, %lld differences\n", d_edges, d_tris, d_errors);
    return d_errors ? 1 : 0;
}

/* -------------------------------------------------------------- part e -- */
static long long e_tris, e_lists, e_s, e_errors;

static void e_expect(int ok, const char *what)
{
    if (!ok) {
        if (e_errors < 10)
            printf("   part e error: %s\n", what);
        e_errors++;
    }
}

/* the 3 lists of nt triangles: sgpu_tri_setup, sgpu_tri_setup_s, TRI; same overlay? */
static void e_check(const int32_t (*v)[3][2], int nt, unsigned W, unsigned H, int cull)
{
    struct sgpu_entry *la = malloc((size_t)(4 * nt + 1) * sizeof(*la)), *lb = malloc((size_t)(3 * nt + 1) * sizeof(*lb));
    struct sgpu_entry *lc = malloc((size_t)(3 * nt + 1) * sizeof(*lc));
    uint32_t *oa = malloc((size_t)W * H * 4), *ob = malloc((size_t)W * H * 4), *oc = malloc((size_t)W * H * 4);
    size_t na = 0, nb = 0, nc = 0;
    for (int k = 0; k < nt; k++) {
        uint32_t argb = 0x80000000u | (uint32_t)(0x10 + 7 * k) << 16 | (uint32_t)(0x80 - 3 * k) << 8 | (uint32_t)k;
        unsigned order = (unsigned)k;
        nc += sgpu_tri_entry(&lc[nc], v[k], order, argb, cull ? SGPU_F_CULL : 0);
        if (cull && sgpu_tri_cull(v[k]))
            continue;
        struct sgpu_entry t[4];
        int n2 = sgpu_tri_setup(t, v[k], order, argb, W, H), n3 = sgpu_tri_setup_s(&lb[nb], v[k], order, argb, W, H);
        memcpy(&la[na], t, (size_t)n2 * sizeof(*t));
        na += (size_t)n2;
        nb += (size_t)n3;
        e_expect(n3 == (n2 == 4 ? 3 : n2), "sgpu_tri_setup_s: units");
        if (n2 == 2)
            e_expect(!memcmp(t, &lb[nb - 2], 2 * sizeof(*t)), "sgpu_tri_setup_s: one TRAP as sgpu_tri_setup");
        e_s += n3 == 3;
    }
    la[na++] = sgpu_end();
    lb[nb++] = sgpu_end();
    lc[nc++] = sgpu_end();
    int ra = sgpu_ref_render(la, na, W, H, oa), rb = sgpu_ref_render(lb, nb, W, H, ob);
    int rc = sgpu_ref_render(lc, nc, W, H, oc);
    e_expect(ra == (int)na - 1 && rb == (int)nb - 1 && rc == (int)nc - 1, "render: units");
    e_expect(!memcmp(oa, ob, (size_t)W * H * 4), "overlay: TRAP+S list differs from the 2-TRAP list");
    e_expect(!memcmp(oa, oc, (size_t)W * H * 4), "overlay: TRI list differs from the 2-TRAP list");
    /* sorted lists (sgpu_list_build) give the same overlay */
    struct sgpu_entry *sb = malloc((size_t)(nb + 1) * sizeof(*sb)), *sc = malloc((size_t)(nc + 1) * sizeof(*sc));
    size_t mb = sgpu_list_build(sb, nb + 1, lb, nb), mc = sgpu_list_build(sc, nc + 1, lc, nc);
    e_expect(mb == nb && mc == nc, "list build: v3 units");
    sgpu_ref_render(sb, mb, W, H, ob);
    sgpu_ref_render(sc, mc, W, H, oc);
    e_expect(!memcmp(oa, ob, (size_t)W * H * 4) && !memcmp(oa, oc, (size_t)W * H * 4), "overlay: sorted v3 lists");
    for (size_t i = 0; i + 1 < mc; i += sgpu_units(&sc[i]))
        e_expect(i == 0 || sgpu_y0(&sc[i]) >= sgpu_y0(&sc[i - 3]), "list build: TRI sorted by y0");
    e_tris += nt;
    e_lists++;
    free(sb); free(sc);
    free(la); free(lb); free(lc);
    free(oa); free(ob); free(oc);
}

static int part_e(int scale)
{
    enum { NT = 24 };
    int32_t v[NT][3][2];
    for (int c = 0; c < C_NCLASS; c++) {
        int W = class_w[c], H = class_h[c];
        long n = (long)class_n[c] * scale / 100 / NT / 4 + 1;
        for (long k = 0; k < n; k++) {
            for (int i = 0; i < NT; i++)
                random_tri(c, W, H, v[i]);
            e_check((const int32_t (*)[3][2])v, NT, (unsigned)W, (unsigned)H, (int)(k & 1));
        }
    }
    /* format cases with 3-unit entries */
    enum { W = 32, H = 8 };
    static uint32_t oa[W * H], ob[W * H];
    const int32_t t0[3][2] = { { 16, 8 }, { 400, 40 }, { 40, 120 } };       /* both parts on the screen */
    struct sgpu_entry a[8], b[8];
    int n3 = sgpu_tri_setup_s(a, t0, 1, 0xFFFFFFFFu, W, H);
    e_expect(n3 == 3 && (sgpu_flags(a) & SGPU_F_S) && sgpu_units(a) == 3, "setup_s: TRAP with switch unit");
    /* TRAP+S cut by the unit limit after unit 1: dropped, the list ends */
    a[3] = sgpu_rect(0, 0, 4, 4, 0, 0xFF00FF00u);
    b[0] = sgpu_end();
    e_expect(sgpu_ref_render(a, 2, W, H, oa) == 0 && sgpu_ref_render(b, 1, W, H, ob) == 0 && !memcmp(oa, ob, sizeof oa),
             "render: TRAP+S cut by the unit limit");
    /* TRAP+S with a bad unit 2: dropped, unit 2 is read as an entry */
    a[2] = sgpu_rect(0, 0, 4, 4, 0, 0xFF00FF00u);
    a[3] = sgpu_end();
    b[0] = a[2];
    b[1] = sgpu_end();
    e_expect(sgpu_ref_render(a, 4, W, H, oa) == 3 && sgpu_ref_render(b, 2, W, H, ob) == 1 && !memcmp(oa, ob, sizeof oa),
             "render: TRAP+S with a bad unit 2");
    /* TRI with a bad unit 2, TRI with Z (drawn only with the Z-buffer option), culled TRI */
    sgpu_tri_entry(a, t0, 1, 0xFFFFFFFFu, 0);
    a[2] = sgpu_rect(0, 0, 4, 4, 0, 0xFF00FF00u);
    a[3] = sgpu_end();
    e_expect(sgpu_ref_render(a, 4, W, H, oa) == 3 && !memcmp(oa, ob, sizeof oa), "render: TRI with a bad unit 2");
    sgpu_tri_entry(a, t0, 1, 0xFFFFFFFFu, 0);
    a[0].w[0] |= SGPU_F_Z;
    a[3] = sgpu_plane(0, 0, 0);
    a[4] = sgpu_end();
    sgpu_ref_render(a, 5, W, H, oa);
    e_expect(sgpu_units(a) == 4 && oa[W + 2] == 0xFFFFFFFFu, "render: TRI with SGPU_F_Z is drawn");
    sgpu_ref_render_caps(a, 5, W, H, oa, SGPU_CAPS_HW_SETUP | SGPU_CAPS_GOURAUD);
    e_expect(!oa[W + 2], "render: TRI with SGPU_F_Z without SGPU_CAPS_ZBUFFER is dropped");
    sgpu_tri_entry(a, t0, 1, 0xFFFFFFFFu, SGPU_F_CULL);
    a[3] = sgpu_end();
    sgpu_ref_render(a, 4, W, H, oa);
    int cw = sgpu_tri_cull(t0);
    e_expect((oa[W + 2] == 0) == (cw != 0), "render: SGPU_F_CULL");
    printf("e) format v3: %lld triangles in %lld lists (%lld with the switch unit): 2 TRAP = TRAP+S = TRI, "
           "%lld differences\n", e_tris, e_lists, e_s, e_errors);
    return e_errors ? 1 : 0;
}

/* ------------------------------------------------------- part f: planes -- */
typedef __int128 i128;

static int part_f(int scale)
{
    long long tris = 0, samples = 0, bad = 0, degen = 0;
    double worst = 0;   /* largest error / limit */
    for (int c = 0; c < C_NCLASS; c++) {
        int W = class_w[c], H = class_h[c];
        long n = (long)class_n[c] * scale / 100 / 2 + 1;
        for (long k = 0; k < n; k++) {
            int32_t v[3][2];
            random_tri(c, W, H, v);
            int64_t val[3];
            for (int i = 0; i < 3; i++)
                val[i] = (k & 1) ? (int64_t)(rnd64() & 0xFFFFFFFFu)
                                 : (int64_t)rint_in(0, 255) * 65536 + 32768;   /* Z or color */
            struct sgpu_plane p;
            if (!sgpu_tri_plane(&p, (const int32_t(*)[2])v, val)) {
                degen++;
                continue;
            }
            tris++;
            int64_t dx1 = (int64_t)v[1][0] - v[0][0], dy1 = (int64_t)v[1][1] - v[0][1];
            int64_t dx2 = (int64_t)v[2][0] - v[0][0], dy2 = (int64_t)v[2][1] - v[0][1];
            i128 det = (i128)dx1 * dy2 - (i128)dx2 * dy1;
            i128 dv1 = val[1] - val[0], dv2 = val[2] - val[0];
            i128 A = dv1 * dy2 - dv2 * dy1, B = dv2 * dx1 - dv1 * dx2;
            if (det < 0) {
                det = -det;
                A = -A;
                B = -B;
            }
            i128 mod = (i128)det << 32;
            for (int j = 0; j < 32; j++) {
                unsigned x = (unsigned)rint_in(0, W - 1), y = (unsigned)rint_in(0, H - 1);
                int64_t X = 16 * (int64_t)x + 8 - v[0][0], Y = 16 * (int64_t)y + 8 - v[0][1];
                uint32_t rel = sgpu_plane_at(&p, x, y) - (uint32_t)val[0];
                /* error * det = rel * det - (A X + B Y), modulo 2^32 * det, into (-mod/2, mod/2] */
                i128 e = ((i128)rel * det - (A * X + B * Y)) % mod;
                if (e < 0)
                    e += mod;
                if (e > mod / 2)
                    e -= mod;
                if (e < 0)
                    e = -e;
                /* limit: |e| / det <= 0.5 (|X| + |Y| + 16) / 16 */
                i128 lim = (i128)((X < 0 ? -X : X) + (Y < 0 ? -Y : Y) + 16) * det;
                double r = (double)(32 * e) / (double)lim;
                worst = r > worst ? r : worst;
                bad += 32 * e > lim;
                samples++;
            }
        }
    }
    /* the same color at the 3 vertices: px = py = 0, the channel is the color */
    long long same = 0, same_bad = 0;
    for (int k = 0; k < 20000 * scale / 100 + 1; k++) {
        int32_t v[3][2];
        random_tri(k % C_NCLASS, 256, 192, v);
        uint32_t rgb = (uint32_t)rnd64() & 0xFFFFFFu, cv[3] = { rgb, rgb, rgb };
        struct sgpu_plane pl[4];
        sgpu_tri_planes(pl, (const int32_t(*)[2])v, NULL, cv);
        for (int i = 0; i < 3; i++) {
            unsigned ch = sgpu_plane_channel(sgpu_plane_at(&pl[1 + i], (unsigned)k % 256, (unsigned)k % 192));
            same_bad += ch != ((rgb >> (16 - 8 * i)) & 0xFFu);
            same++;
        }
    }
    printf("f) planes: %lld triangles (%lld degenerate), %lld pixels: largest error %.3f of the limit, %lld "
           "out of the limit; same color: %lld channels, %lld errors\n", tris, degen, samples, worst, bad, same,
           same_bad);
    return bad || same_bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    int scale = 100, c;
    unsigned long seed = 1;
    int only_d = 0, only_e = 0, only_f = 0;
    while ((c = getopt(argc, argv, "n:s:vdef")) != -1) {
        switch (c) {
        case 'n': scale = atoi(optarg); break;
        case 's': seed = strtoul(optarg, NULL, 0); break;
        case 'v': verbose = 1; break;
        case 'd': only_d = 1; break;
        case 'e': only_e = 1; break;
        case 'f': only_f = 1; break;
        default:
            fprintf(stderr, "usage: %s [-n SCALE] [-s SEED] [-v] [-d] [-e] [-f]\n", argv[0]);
            return 2;
        }
    }
    rs = 0x9E3779B97F4A7C15ULL ^ (seed * 0x100000001B3ULL);
    if (!rs)
        rs = 1;
    if (only_d || only_e || only_f) {
        int err = only_d ? part_d(scale) : only_e ? part_e(scale) : part_f(scale);
        printf(err ? "FAIL\n" : "PASS\n");
        return err;
    }
    part_a(scale);
    int err = part_b(scale);
    err |= part_c();
    err |= part_d(scale);
    err |= part_e(scale);
    err |= part_f(scale);
    if (err)
        printf("FAIL\n");
    else if (wt_doubles[1])
        printf("PASS (known limit of format v2: %lld double pixels in stress meshes, sgpu_tri.h)\n", wt_doubles[1]);
    else
        printf("PASS\n");
    return err;
}
