/* -----------------------------------------------------------------------------
 * File       : gl_draw.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Draw path of sgpuGL (software path, doc/GL_PROFILE.md
 *              section 4): the derived state of a draw call (the folded
 *              matrix and the light parameters of sgpu_xf), glDrawArrays and
 *              glDrawElements (TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN,
 *              indices UNSIGNED_BYTE and UNSIGNED_SHORT), the V-pass of each
 *              vertex (sgpu_xf), primitive assembly, cull, the CPU clip
 *              (gl_clip.c), the blend map, the order rule, the entries
 *              (TRI, or TRAP from the CPU setup if the bitstream has no
 *              hardware setup) and glClear, glReadPixels and the frame.
 *
 *              Fall backs for a bitstream without an option (CAPS), each
 *              counted in sgpu_frame_stats.fallback:
 *                no G_GOURAUD    flat color of the provoking vertex
 *                no G_ZBUFFER    painter's order: order from the depth key
 *                no G_HW_SETUP   CPU setup (TRAP entries, sgpu_tri_setup_zg)
 *                no TRI Z/G      CPU setup with TRAP Z/G units
 *                no G_HW_SORT    CPU sort (back end)
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gl_clip.h"
#include "gl_internal.h"
#include "gl_backend_hw.h"
#include "gl_prof.h"
#include "sgpu_ref.h"
#include "sgpu_tri.h"

double sgl_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

#ifdef SGPUGL_PROF
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
uint64_t sgl_prof_t[SGL_P_N][SGL_P_DRAWS];
unsigned long sgl_prof_n[SGL_P_N], sgl_prof_frames;
unsigned sgl_prof_ix;
static volatile uint32_t *prof_gt;
static int prof_init;
static double prof_tps = 1e9;
static uint32_t ns_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec);
}
uint32_t sgl_prof_ticks(void)
{
    if (!prof_init) {
        prof_init = 1;
#if defined(__arm__)   /* only the Cortex-A9 has this timer */
        int fd = open("/dev/mem", O_RDONLY | O_SYNC);
        if (fd >= 0) {
            void *m = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0xF8F00000);
            if (m != MAP_FAILED)
                prof_gt = (volatile uint32_t *)((uint8_t *)m + 0x200);
            close(fd);
        }
#endif
        if (prof_gt) {   /* the rate of the timer: 20 ms */
            double s0 = sgl_now();
            uint32_t t0 = prof_gt[0];
            while (sgl_now() - s0 < .02)
                ;
            prof_tps = (double)(uint32_t)(prof_gt[0] - t0) / (sgl_now() - s0);
        }
    }
    return prof_gt ? prof_gt[0] : ns_now();
}
void sgl_prof_report(void)
{
    static const char *const nm[SGL_P_N] = { "frame wall", "draw total", "update", "xf_draw", "sw path", "make_records",
                                             "client_equal", "convert", "shadow copy", "ring copy", "vol direct",
                                             "xf_desc", "xf_split", "mesh_get", "alpha checks", "frame_end", "submit",
                                             "upd F", "upd light", "state+room",
                                             "box", "desc pack", "desc check", "desc idx", "m records", "m classes", "m draw" };
    double f = sgl_prof_frames ? (double)sgl_prof_frames : 1.0;
    double tps = prof_tps;
    fprintf(stderr, "PROF frames %lu, timer %.1f MHz%s\n", sgl_prof_frames, tps / 1e6, prof_gt ? " (global timer)" : "");
    for (int i = 0; i < SGL_P_N; i++) {
        if (!sgl_prof_n[i])
            continue;
        uint64_t tot = 0;
        for (int d = 0; d < SGL_P_DRAWS; d++)
            tot += sgl_prof_t[i][d];
        fprintf(stderr, "PROF %-13s %9.1f us/fr %8.2f n/fr |", nm[i], 1e6 * (double)tot / tps / f, (double)sgl_prof_n[i] / f);
        for (int d = 0; d < SGL_P_DRAWS; d++)
            if (sgl_prof_t[i][d] && (d < 6 || d == SGL_P_DRAWS - 1))
                fprintf(stderr, " %d%s:%.0f", d, d == SGL_P_DRAWS - 1 ? "+" : "", 1e6 * (double)sgl_prof_t[i][d] / tps / f);
        fprintf(stderr, "\n");
    }
}
#endif

static inline int64_t sra64(int64_t v, unsigned n)
{
    return v >= 0 ? (int64_t)((uint64_t)v >> n) : -(int64_t)((~(uint64_t)v >> n)) - 1;
}

/* -------------------------------------------------------- derived state -- */

static void update_all(struct sgl_ctx *c);
static void update_view(struct sgl_ctx *c);
static void update_light(struct sgl_ctx *c);

#ifdef SGPUGL_UPDATE_CHECK
/* test build: the derived state of the partial update equals that of the full one */
static void update_check(struct sgl_ctx *c, unsigned dirty, int line)
{
    static struct sgl_ctx *k;
    if (!k && !(k = malloc(sizeof *k)))
        return;
    memcpy(k, c, sizeof *k);
    update_all(c);
    if (memcmp(&k->xo, &c->xo, sizeof c->xo) || memcmp(k->rect, c->rect, sizeof c->rect) || k->view_clip != c->view_clip ||
        k->light_hw != c->light_hw || k->light_norm != c->light_norm || k->nmat_ok != c->nmat_ok ||
        memcmp(k->nmat, c->nmat, sizeof c->nmat) || memcmp(&k->lfull, &c->lfull, sizeof c->lfull)) {
        fprintf(stderr, "sgpuGL: SGPUGL_UPDATE_CHECK: the partial update differs from the full one (frame %u, dirty %u, line %d)\n",
                c->st.frame, dirty, line);
        const unsigned char *p0 = (const unsigned char *)&k->xo, *p1 = (const unsigned char *)&c->xo;
        for (size_t i = 0; i < sizeof c->xo; i++)
            if (p0[i] != p1[i])
                fprintf(stderr, "  xo byte %zu: partial %02x, full %02x\n", i, p0[i], p1[i]);
        fprintf(stderr, "  light_hw %d %d, nmat_ok %d %d, lfull %d, rect %d, view_clip %d %d\n", k->light_hw, c->light_hw,
                k->nmat_ok, c->nmat_ok, memcmp(&k->lfull, &c->lfull, sizeof c->lfull) != 0,
                memcmp(k->rect, c->rect, sizeof c->rect) != 0, k->view_clip, c->view_clip);
        abort();
    }
}
#endif

/* The derived state except the light vectors after a change of the modelview (light_late): a draw call outside the view
 * does not need them. sgl_light_now makes them. */
static void update_late(struct sgl_ctx *c)
{
    if (!c->dirty)
        return;
#ifdef SGPUGL_UPDATE_CHECK
    const unsigned d0 = c->dirty;
#endif
    if (c->dirty == SGL_D_COLOR) {
        /* only the current color changed, under color material: with the light model of the unit, the light parameters
         * take the colors of the vertices (or the current color) and not the material, except the alpha of the material
         * (sgl_light_setup); without light nothing depends on it */
        if (!(c->en & SGL_E_LIGHTING)) {
            c->dirty = 0;
#ifdef SGPUGL_UPDATE_CHECK
            update_check(c, d0, __LINE__);
#endif
            return;
        }
        if (c->light_hw && (c->en & SGL_E_CMAT)) {
            c->xo.alpha8 = (uint8_t)sgl_to8(c->mat.dif[3]);
            c->dirty = 0;
#ifdef SGPUGL_UPDATE_CHECK
            update_check(c, d0, __LINE__);
#endif
            return;
        }
    }
    if (!(c->dirty & ~(unsigned)(SGL_D_MV | SGL_D_COLOR))) {
        /* the modelview (and the current color under color material): the view part again; the light part of the
         * last full update does not depend on the modelview except the light vectors of the unit (sgl_light_mv), and
         * without light on nothing */
        const int lit = (c->en & SGL_E_LIGHTING) != 0;
        if (!lit || (c->light_hw && (!(c->dirty & SGL_D_COLOR) || (c->en & SGL_E_CMAT)))) {
            /* update_view clears the light flags of xo: those of the last full update stay */
            const uint32_t lf = c->xo.flags & (SGPU_XF_O_LIGHT_V | SGPU_XF_O_CMAT | SGPU_XF_O_TWO_SIDE);
            update_view(c);
            if (lit)
                c->xo.flags |= lf;
            if (lit && (c->dirty & SGL_D_COLOR))
                c->xo.alpha8 = (uint8_t)sgl_to8(c->mat.dif[3]);
            c->light_late = lit;
            c->dirty = 0;
#ifdef SGPUGL_UPDATE_CHECK
            if (!lit)
                update_check(c, d0, __LINE__);
#endif
            return;
        }
    }
    update_all(c);
}

static void sgl_light_now(struct sgl_ctx *c)
{
    if (!c->light_late)
        return;
    c->light_late = 0;
    if (!sgl_light_mv(c))
        update_light(c);
#ifdef SGPUGL_UPDATE_CHECK
    update_check(c, SGL_D_MV, __LINE__);
#endif
}

void sgl_update(struct sgl_ctx *c)
{
    update_late(c);
    sgl_light_now(c);
}

static void update_all(struct sgl_ctx *c)
{
    update_view(c);
    update_light(c);
}

/* the transform and the draw rectangle */
static void update_view(struct sgl_ctx *c)
{
    PROF_T(tf0);
    struct sgpu_xf_obj *o = &c->xo;
    const GLfixed *P = c->proj[c->proj_top], *M = c->mv[c->mv_top];
    double vw = c->vp[2], vh = c->vp[3];
    /* F = viewport scale (x: vw / 2, y: -vh / 2 for y down) x P x MV, then a power of 2 so that the largest entry
     * is in [2^29, 2^30) in 16.16 (x / w, y / w, z / w do not change): the most bits for the 16.16 entries */
    double F[4][4], Pd[16], Md[16], mx = 0;
    for (int i = 0; i < 16; i++)
        Pd[i] = (double)P[i], Md[i] = (double)M[i];
    const double rs[4] = { vw / 2, -vh / 2, 1.0, 1.0 };
    /* a projection of glFrustum with its center in the middle, or of gluPerspective, has 5 entries: the other products
     * are 0 and do not change the sums */
    const double q = 1.0 / (65536.0 * 65536.0);
    if (!(P[1] | P[2] | P[3] | P[4] | P[6] | P[7] | P[8] | P[9] | P[12] | P[13] | P[15])) {
        for (int cc = 0; cc < 4; cc++) {
            const double *m = Md + 4 * cc;
            F[0][cc] = Pd[0] * m[0] * q * rs[0];
            F[1][cc] = Pd[5] * m[1] * q * rs[1];
            F[2][cc] = (Pd[10] * m[2] + Pd[14] * m[3]) * q;
            F[3][cc] = Pd[11] * m[2] * q;
        }
    } else {
        for (int r = 0; r < 4; r++)
            for (int cc = 0; cc < 4; cc++) {
                /* the same sequence of the sums as a loop over k */
                double s = Pd[r] * Md[cc * 4] + Pd[4 + r] * Md[cc * 4 + 1] + Pd[8 + r] * Md[cc * 4 + 2] +
                           Pd[12 + r] * Md[cc * 4 + 3];
                s *= q;
                F[r][cc] = s * rs[r];
            }
    }
    for (int r = 0; r < 4; r++)
        for (int cc = 0; cc < 4; cc++) {
            double a = __builtin_fabs(F[r][cc]);
            mx = a > mx ? a : mx;
        }
    double scale = 65536.0;
    union { double d; uint64_t u; } e = { .d = mx };
    const unsigned ex = (unsigned)(e.u >> 52);
    if (ex > 64 && ex < 1983) {   /* mx = f 2^(ex - 1023), 1 <= f < 2: scale = 2^(29 - (ex - 1023)) */
        e.u = (uint64_t)(1023u + 29u + 1023u - ex) << 52;
        scale = e.d;
    } else if (mx > 0) {
        while (mx * scale >= 1073741824.0)
            scale *= 0.5;
        while (mx * scale * 2 < 1073741824.0)
            scale *= 2;
    }
    for (int r = 0; r < 4; r++)
        for (int cc = 0; cc < 4; cc++) {
            double v = F[r][cc] * scale;
            /* |v| < 2^30: the conversion to int32 truncates as the one to int64, without a library call */
            o->m[r][cc] = v >= 0 ? (int32_t)(v + 0.5) : -(int32_t)(-v + 0.5);
        }
    /* viewport center (28.4, screen y down) and half size */
    o->ox = 16 * c->vp[0] + 8 * c->vp[2];
    o->oy = 16 * (int32_t)c->H - 16 * c->vp[1] - 8 * c->vp[3];
    o->hx = c->vp[2] * 32768;
    o->hy = c->vp[3] * 32768;
    /* depth: D = m + zw (0xFFFE - 2 m) units, zw = (f - n) / 2 zn + (f + n) / 2, margin m = 1 */
    const int64_t m = 1, span = 0xFFFE - 2 * m;
    int64_t n16 = c->dnear, f16 = c->dfar;
    o->dz0 = (uint32_t)((m << 16) + ((n16 + f16) * span) / 2);
    o->dzs = (int32_t)(((f16 - n16) * span) / 2);
    o->dmin = (uint32_t)(m << 16);
    o->dmax = (uint32_t)((0xFFFE - m) << 16);
    o->flags = 0;
    if (c->front_face == GL_CW)
        o->flags |= SGPU_XF_O_FRONT_CW;
    if (c->en & SGL_E_CULL)
        o->flags |= c->cull_face == GL_FRONT ? SGPU_XF_O_CULL_FRONT
                    : c->cull_face == GL_BACK ? SGPU_XF_O_CULL_BACK
                                              : (SGPU_XF_O_CULL_FRONT | SGPU_XF_O_CULL_BACK);
    o->order_max = SGL_ORDER_MAX;
    o->key_shift = 4;
    /* the draw rectangle (screen pixels, y down) */
    int32_t x0 = c->vp[0], x1 = c->vp[0] + c->vp[2];
    int32_t y0 = (int32_t)c->H - (c->vp[1] + c->vp[3]), y1 = (int32_t)c->H - c->vp[1];
    if (c->en & SGL_E_SCISSOR) {
        int32_t sx0 = c->sc[0], sx1 = c->sc[0] + c->sc[2];
        int32_t sy0 = (int32_t)c->H - (c->sc[1] + c->sc[3]), sy1 = (int32_t)c->H - c->sc[1];
        x0 = x0 > sx0 ? x0 : sx0, x1 = x1 < sx1 ? x1 : sx1;
        y0 = y0 > sy0 ? y0 : sy0, y1 = y1 < sy1 ? y1 : sy1;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)c->W) x1 = (int32_t)c->W;
    if (y1 > (int32_t)c->H) y1 = (int32_t)c->H;
    c->rect[0] = x0, c->rect[1] = y0, c->rect[2] = x1, c->rect[3] = y1;
    c->view_clip = x0 > 0 || y0 > 0 || x1 < (int32_t)c->W || y1 < (int32_t)c->H;
    PROF_ADD(SGL_P_UF, tf0);
}

/* the light (after update_view: it adds the light flags of xo) */
static void update_light(struct sgl_ctx *c)
{
    const GLfixed *M = c->mv[c->mv_top];
    PROF_T(tl0);
    /* light */
    c->light_late = 0;
    sgl_light_setup(c);
    c->nmat_ok = 0;
    if ((c->en & SGL_E_LIGHTING) && !c->light_hw) {
        /* normal matrix: inverse transpose of the upper 3 x 3 (double, only + - * /, thus the same on each target) */
        double a[3][3];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                a[i][j] = M[j * 4 + i] / 65536.0;
        double cof[3][3];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                int i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
                cof[i][j] = a[i1][j1] * a[i2][j2] - a[i1][j2] * a[i2][j1];
            }
        double det = a[0][0] * cof[0][0] + a[0][1] * cof[0][1] + a[0][2] * cof[0][2];
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) {
                double v = det != 0 ? cof[i][j] / det * 65536.0 : 0;
                c->nmat[i * 3 + j] = v >= 0 ? (int64_t)(v + 0.5) : -(int64_t)(-v + 0.5);
            }
        c->nmat_ok = 1;
        sgl_light_prepare(c);
    }
    PROF_ADD(SGL_P_ULIGHT, tl0);
    c->dirty = 0;
}

/* ---------------------------------------------------------------- frame -- */

struct sgpu_entry *sgl_alloc(struct sgl_ctx *c, size_t units)
{
    if (c->units + units > c->cap_units) {
        size_t n = c->cap_units ? c->cap_units * 2 : 65536;
        while (n < c->units + units)
            n *= 2;
        if (n > (size_t)(32u << 20) / sizeof(struct sgpu_entry)) {   /* 32 MiB: more than the list buffer */
            c->list_full = 1;
            return NULL;
        }
        struct sgpu_entry *p = realloc(c->list, n * sizeof *p);
        if (!p) {
            c->list_full = 1;
            return NULL;
        }
        c->list = p;
        c->cap_units = n;
    }
    struct sgpu_entry *e = c->list + c->units;
    c->units += units;
    return e;
}

void sgl_frame_begin(struct sgl_ctx *c)
{
    c->units = 0;
    c->order = 1;
    c->front_run = c->front_last = 0;
    c->cleared = 0;
    c->list_full = 0;
    c->frame_tex_set = 0;
    c->nstab = 0;
    unsigned fr = c->st.frame;
    memset(&c->st, 0, sizeof c->st);
    c->st.frame = fr;
    memset(&c->xst, 0, sizeof c->xst);
    sgl_xf_frame_begin(c);
    c->t_frame0 = sgl_now();
}

int sgl_frame_end(struct sgl_ctx *c)
{
    PROF_T(pe0);
    if (c->list_full)
        sgl_error(c, GL_OUT_OF_MEMORY);
    c->st.units = (uint32_t)c->units;
    c->st.xf_ovf = c->xst.ovf_in + c->xst.ovf_mat;
    c->st.caps = c->caps;
    c->st.cpu_ms = 1e3 * (sgl_now() - c->t_frame0);
    struct sgl_frame f = { c->list, c->units, c->st.frame, NULL, 0, c->xf, c->cleared && !c->overlay };
    int refused = c->strict && (c->st.unsupported || c->st.ignored);
    if (refused)
        fprintf(stderr, "sgpuGL: frame %u refused by triangle profile (%u unsupported, %u ignored)\n",
                c->st.frame, c->st.unsupported, c->st.ignored);
    int r = -1;
    if (!refused && c->list_full)
        fprintf(stderr, "sgpuGL: frame %u refused: the list buffer is full (units %zu of %zu)\n", c->st.frame, c->units,
                (size_t)c->cap_units);
    /* A saturated order counter (more than SGL_ORDER_MAX orders in a frame) does not refuse the frame: the orders stay
     * at the maximum, thus triangles of the draw calls after that keep the order of the list (the sort is stable);
     * the counter order_overflow reports it. */
    if (!refused && !c->list_full && c->frame_tex_set && c->be && c->be->texture &&
        (!c->hw_tex_set || c->hw_tex != c->frame_tex || c->hw_tex_gen != c->frame_tex_gen)) {
        const uint32_t *w = sgl_tex_stage(c);
        if (w && !c->be->texture(c->be, w, c->tex_wbits, c->tex_hbits, c->tex_a4))
            c->hw_tex_set = 1, c->hw_tex = c->frame_tex, c->hw_tex_gen = c->frame_tex_gen;
    }
    if (!refused && !c->list_full && c->be && c->be->stencil_table)
        c->be->stencil_table(c->be, c->stab, c->stencil_bits);   /* active from the swap of this list */
    if (!refused && !c->list_full) {
        PROF_T(ps0);
        r = c->be ? c->be->submit(c->be, &f, &c->st) : 0;
        PROF_ADD(SGL_P_SUBMIT, ps0);
        if (!r)
            sgl_xf_submitted(c);
    }
    c->last = c->st;
    c->st.frame++;
    sgl_frame_begin(c);
#ifdef SGPUGL_PROF
    sgl_prof_ix = 0;
    PROF_ADD(SGL_P_END, pe0);
    {
        static uint32_t last;
        uint32_t t = sgl_prof_ticks();
        if (last) {
            sgl_prof_t[SGL_P_FRAME][0] += (uint32_t)(t - last);
            sgl_prof_n[SGL_P_FRAME]++;
        }
        last = t;
        sgl_prof_frames++;
    }
#endif
    return r;
}

/* ---------------------------------------------------------------- blend -- */

/* source factor fs (0 .. 255) and the A of the entry from the blend state and the alpha a (section 4.8) */
static void blend_map(struct sgl_ctx *c, unsigned a, unsigned *fs, unsigned *A)
{
    if (!(c->en & SGL_E_BLEND)) {
        *fs = 255;
        *A = 255;
        return;
    }
    switch (c->blend_src) {
    case GL_ZERO: *fs = 0; break;
    case GL_ONE: *fs = 255; break;
    case GL_SRC_ALPHA: *fs = a; break;
    case GL_ONE_MINUS_SRC_ALPHA: *fs = 255 - a; break;
    default: *fs = 255; c->st.unsupported++; break;
    }
    switch (c->blend_dst) {
    case GL_ZERO: *A = 255; break;
    case GL_ONE: *A = 0; break;
    case GL_ONE_MINUS_SRC_ALPHA: *A = a; break;
    case GL_SRC_ALPHA: *A = 255 - a; break;
    default: *A = 255; c->st.unsupported++; break;
    }
}

/* G_BLEND_FULL (CAPS3 bit 2): the factor code of a pair that the premultiplied operation cannot give, else 0.
 * Without destination alpha (RGB visual) DST_ALPHA is 1 (GL 4.1.8), thus SRC_ALPHA_SATURATE is 0. */
/* force: also a pair of the premultiplied operation (G_TEX_A4 modulates the straight source alpha) */
static unsigned blend_code_for(const struct sgl_ctx *c, int force)
{
    if (!c->blend_hw || !(c->en & SGL_E_BLEND))
        return 0;
    GLenum s = c->blend_src, d = c->blend_dst;
    int legacy_s = s == GL_ZERO || s == GL_ONE || s == GL_SRC_ALPHA || s == GL_ONE_MINUS_SRC_ALPHA;
    int legacy_d = d == GL_ZERO || d == GL_ONE || d == GL_SRC_ALPHA || d == GL_ONE_MINUS_SRC_ALPHA;
    if (legacy_s && legacy_d && !force)
        return 0;
    if (!c->overlay) {
        if (s == GL_DST_ALPHA) s = GL_ONE;
        else if (s == GL_ONE_MINUS_DST_ALPHA || s == GL_SRC_ALPHA_SATURATE) s = GL_ZERO;
        if (d == GL_DST_ALPHA) d = GL_ONE;
        else if (d == GL_ONE_MINUS_DST_ALPHA) d = GL_ZERO;
    }
    unsigned fs, fd;
    switch (s) {
    case GL_ZERO: fs = SGPU_BFS_ZERO; break;
    case GL_ONE: fs = SGPU_BFS_ONE; break;
    case GL_SRC_ALPHA: fs = SGPU_BFS_SRC_ALPHA; break;
    case GL_ONE_MINUS_SRC_ALPHA: fs = SGPU_BFS_ONE_MINUS_SRC_ALPHA; break;
    case GL_DST_ALPHA: fs = SGPU_BFS_DST_ALPHA; break;
    case GL_ONE_MINUS_DST_ALPHA: fs = SGPU_BFS_ONE_MINUS_DST_ALPHA; break;
    case GL_DST_COLOR: fs = SGPU_BFS_DST_COLOR; break;
    case GL_ONE_MINUS_DST_COLOR: fs = SGPU_BFS_ONE_MINUS_DST_COLOR; break;
    default: fs = SGPU_BFS_SRC_ALPHA_SATURATE; break;
    }
    switch (d) {
    case GL_ZERO: fd = SGPU_BFD_ZERO; break;
    case GL_ONE: fd = SGPU_BFD_ONE; break;
    case GL_SRC_COLOR: fd = SGPU_BFD_SRC_COLOR; break;
    case GL_ONE_MINUS_SRC_COLOR: fd = SGPU_BFD_ONE_MINUS_SRC_COLOR; break;
    case GL_SRC_ALPHA: fd = SGPU_BFD_SRC_ALPHA; break;
    case GL_ONE_MINUS_SRC_ALPHA: fd = SGPU_BFD_ONE_MINUS_SRC_ALPHA; break;
    case GL_DST_ALPHA: fd = SGPU_BFD_DST_ALPHA; break;
    default: fd = SGPU_BFD_ONE_MINUS_DST_ALPHA; break;
    }
    return SGPU_BLEND_CODE(fs, fd);
}

static unsigned blend_code(const struct sgl_ctx *c) { return blend_code_for(c, 0); }

static int stencil_test(GLenum fn, unsigned ref, unsigned value)
{
    switch (fn) {
    case GL_NEVER: return 0;
    case GL_LESS: return ref < value;
    case GL_EQUAL: return ref == value;
    case GL_LEQUAL: return ref <= value;
    case GL_GREATER: return ref > value;
    case GL_NOTEQUAL: return ref != value;
    case GL_GEQUAL: return ref >= value;
    default: return 1;
    }
}

static unsigned stencil_op_code(GLenum op, int *unsupported)
{
    if (op == GL_ZERO) return 1;
    if (op == GL_REPLACE) return 2;
    if (op == GL_INVERT) return 3;
    if (op != GL_KEEP) *unsupported = 1;
    return 0;
}

static unsigned sop_code(GLenum op)
{
    switch (op) {
    case GL_ZERO: return SGPU_SOP_ZERO;
    case GL_REPLACE: return SGPU_SOP_REPLACE;
    case GL_INCR: return SGPU_SOP_INCR;
    case GL_DECR: return SGPU_SOP_DECR;
    case GL_INVERT: return SGPU_SOP_INVERT;
    default: return SGPU_SOP_KEEP;
    }
}

/* n-bit stencil: the index of a state in the table of the frame (added if new); -1 if the table is full */
static int stencil_state(struct sgl_ctx *c, GLenum func, unsigned ref, unsigned vmask, unsigned wmask, GLenum sfail,
                         GLenum zfail, GLenum zpass)
{
    unsigned m = (1u << c->stencil_bits) - 1u;
    uint32_t w[2];
    sgpu_stencil_state(w, (unsigned)(func - GL_NEVER), ref & m, vmask & m, wmask & m, sop_code(sfail), sop_code(zfail),
                       sop_code(zpass));
    for (unsigned k = 0; k < c->nstab; k++)
        if (c->stab[2 * k] == w[0] && c->stab[2 * k + 1] == w[1])
            return (int)k;
    if (c->nstab == 16)
        return -1;
    c->stab[2 * c->nstab] = w[0], c->stab[2 * c->nstab + 1] = w[1];
    return (int)c->nstab++;
}

static unsigned stencil_control(struct sgl_ctx *c, int *unsupported)
{
    if (c->stencil_bits > 1) {
        /* GL clamps the reference to 0 .. 2^n - 1 */
        GLint r = c->stencil_ref;
        unsigned m = (1u << c->stencil_bits) - 1u;
        unsigned ref = r < 0 ? 0u : (unsigned)r > m ? m : (unsigned)r;
        int k = stencil_state(c, c->stencil_func, ref, c->stencil_value_mask, c->stencil_write_mask, c->stencil_fail,
                              c->stencil_zfail, c->stencil_zpass);
        if (k < 0) {
            *unsupported = 1;   /* more than 16 stencil states in the frame: state 15 */
            k = 15;
        }
        return 1u << 9 | (unsigned)k;
    }
    unsigned ref = (unsigned)c->stencil_ref & 1u;
    unsigned mask = c->stencil_value_mask & 1u;
    unsigned test = 0;
    for (unsigned old = 0; old < 2; old++) {
        unsigned r = mask ? ref : 0, s = mask ? old : 0;
        if (stencil_test(c->stencil_func, r, s))
            test |= 1u << (6 + old);
    }
    unsigned fail = 0, zfail = 0, pass = 0;
    if (c->stencil_write_mask & 1u) {
        fail = stencil_op_code(c->stencil_fail, unsupported);
        zfail = stencil_op_code(c->stencil_zfail, unsupported);
        pass = stencil_op_code(c->stencil_zpass, unsupported);
    }
    return 1u << 9 | ref << 8 | test | fail << 4 | zfail << 2 | pass;
}

static int alpha_pass(struct sgl_ctx *c, unsigned a)
{
    if (!(c->en & SGL_E_ALPHA_TEST))
        return 1;
    unsigned r = sgl_to8(c->alpha_ref);
    switch (c->alpha_func) {
    case GL_NEVER: return 0;
    case GL_LESS: return a < r;
    case GL_EQUAL: return a == r;
    case GL_LEQUAL: return a <= r;
    case GL_GREATER: return a > r;
    case GL_NOTEQUAL: return a != r;
    case GL_GEQUAL: return a >= r;
    default: return 1;
    }
}

/* ------------------------------------------------------------- emitting -- */

/* draw call context of the emit functions */
struct sgl_dc {
    unsigned mode;          /* 0 triangles, 1 strip, 2 fan */
    uint32_t zflags;        /* SGPU_F_Z, SGPU_F_ZW, SGPU_F_ZFUNC or 0 */
    int smooth;             /* smooth shading with G units */
    int per_prim;           /* one order for each primitive */
    int depth_order;        /* order from the depth key */
    uint32_t order;         /* order of the draw call (per_prim: the order of triangle 0) */
    uint32_t t;             /* number of the triangle in the draw call (per_prim: order + t) */
    int colormask_off;      /* glColorMask all false: C = 0, A = 0 */
    int expanded;           /* point or line: no polygon offset */
    unsigned preserve;      /* protected TRAP bytes, bit 0 = blue */
    unsigned logic;         /* enable + GL opcode in TRAP continuation */
    unsigned stencil;       /* one-bit stencil control */
    int scissor;
    unsigned scissor_x0, scissor_x1;
    unsigned blend_code;    /* G_BLEND_FULL factor code (straight colors) or 0 */
    const struct sgl_tex *tex;   /* D3: the one-bit texture of the draw call or NULL */
    int tex_replace;        /* GL_REPLACE: alpha 255 (and white for LUMINANCE_ALPHA, RGBA) */
    struct sgpu_plane tpl[2];    /* u and v planes of the triangle (set by tri) */
    unsigned pat;           /* D2: pattern mode word or 0 */
};

_Static_assert(SGPU_PATTERN(7, 1, 5, 17, 1) == SGPU_PAT_MODE(SGPU_PAT_GRADIENT, 1, 5, 17, 1) &&
               SGPU_PATTERN_HATCH == SGPU_PAT_HATCH && SGPU_PATTERN_BAYER == SGPU_PAT_BAYER,
               "sgpugl.h and sgpu_list.h pattern modes");

GL_API void GL_APIENTRY sgpuPatternSGPU(GLuint mode)
{
    if (!sgl_cur)
        return;
    if (mode > 0x3FFFu) {
        sgl_error(sgl_cur, GL_INVALID_VALUE);
        return;
    }
    sgl_cur->pat_mode = mode & 7u ? mode : 0u;
}

static unsigned protected_channels(const struct sgl_ctx *c)
{
    return (!c->cmask[2]) | ((!c->cmask[1]) << 1) | ((!c->cmask[0]) << 2) |
           ((c->overlay && !c->cmask[3]) << 3);
}

static uint32_t next_order(struct sgl_ctx *c, const struct sgl_dc *d, const uint32_t z[], unsigned n)
{
    uint32_t o;
    if (d->depth_order) {
        uint32_t zz[3] = { z[0], z[n > 1 ? 1 : 0], z[n > 2 ? 2 : 0] };
        if (n > 3) {   /* mean of all vertices as three values */
            uint64_t s = 0;
            for (unsigned i = 0; i < n; i++)
                s += z[i];
            zz[0] = zz[1] = zz[2] = (uint32_t)(s / n);
        }
        o = 0x1000u + sgpu_xf_depth_key(&c->xo, zz);
    } else if (d->per_prim) {
        o = d->order + d->t;   /* base + face index, as the order mode 1 of G_HW_XFORM */
    } else {
        o = d->order;
    }
    if (o > SGL_ORDER_MAX) {
        o = SGL_ORDER_MAX;
        c->st.order_overflow++;
    }
    return o;
}

/* Screen coordinates are 28.4, depth and units are 16.16. Use the same
 * translation at all vertices to preserve the slope away from saturation. */
static void offset_depth(const struct sgl_ctx *c, const int32_t v[3][2], const uint32_t z[3], uint32_t out[3])
{
    double bias = c->poly_units;
    if (c->poly_factor) {
        double x1 = v[1][0] - v[0][0], x2 = v[2][0] - v[0][0];
        double y1 = v[1][1] - v[0][1], y2 = v[2][1] - v[0][1];
        double z1 = (double)z[1] - z[0], z2 = (double)z[2] - z[0];
        double det = x1 * y2 - x2 * y1;
        if (det != 0)
            bias += c->poly_factor * (16.0 / 65536.0) *
                    fmax(fabs(z1 * y2 - z2 * y1), fabs(x1 * z2 - x2 * z1)) / fabs(det);
    }
    bias = round(bias);
    for (int k = 0; k < 3; k++) {
        double value = z[k] + bias;
        out[k] = value <= 0 ? 0 : value >= UINT32_MAX ? UINT32_MAX : (uint32_t)value;
    }
}

/* The polygon offset field of the setup (SGPU_CAPS3_POFS, sgpu_pofs_field): factor in 4.4, units in Z16 steps
 * (GLfixed / 65536, rounded); 0 if both are 0 */
uint32_t sgl_pofs_field(const struct sgl_ctx *c)
{
    int32_t f = (int32_t)lround(c->poly_factor / 4096.0);
    int32_t u = (int32_t)lround(c->poly_units / 65536.0);
    return f || u ? sgpu_pofs_field(f, u) : 0u;
}

/* The raster fields of a draw call (SGPU_CAPS3_RASTER): the same bits as the CPU TRAPs of emit_tri */
static int dc_raster_any(const struct sgl_dc *d)
{
    return d->preserve || d->logic || d->stencil || d->scissor || d->blend_code;
}

static struct sgpu_raster dc_raster(const struct sgl_dc *d)
{
    struct sgpu_entry t[3];
    memset(t, 0, sizeof t);
    t[0].w[0] = SGPU_OP_TRAP << 24 | SGPU_F_S;
    sgpu_trap_preserve(&t[0], d->preserve);
    t[1].w[0] |= d->logic;
    if (d->blend_code && !d->logic)
        sgpu_trap_blend(&t[0], d->blend_code);
    if (d->stencil)
        sgpu_trap_stencil(&t[0], d->stencil);
    if (d->scissor)
        sgpu_trap_scissor(&t[0], d->scissor_x0, d->scissor_x1);
    return sgpu_trap_raster(t);
}

/* one triangle on the screen (28.4 vertices, depths, colors; flat: col[0] is the flat color) */
static void emit_tri(struct sgl_ctx *c, const struct sgl_dc *d, const int32_t v[3][2], const uint32_t z[3],
                     const struct sgpu_xf_rgba col[3], int flat)
{
    struct sgpu_xf_rgba tcol[3];
    int tx = d->tex || d->pat;   /* a texture or a pattern: G units u, v, mode */
    if (tx) {
        /* the flat color of a covered texel: MODULATE C = Cf, A = Af; REPLACE A = 1 (C = 1 for white textures) */
        const struct sgpu_xf_rgba f = col[flat ? 0 : 2];
        if (!flat && d->smooth && (memcmp(&col[0], &f, sizeof f) || memcmp(&col[1], &f, sizeof f)))
            c->st.fallback++;   /* the hardware texture takes the flat color */
        tcol[0] = f;
        if (d->tex && d->tex_replace) {
            tcol[0].a = 255;
            if (d->tex->white)
                tcol[0].r = tcol[0].g = tcol[0].b = 255;
        }
        tcol[1] = tcol[2] = tcol[0];
        col = tcol;
        flat = 1;
    }
    unsigned fs, A, a = col[flat ? 0 : 2].a;
    if (!alpha_pass(c, a))
        return;
    if (d->logic)
        fs = 255, A = c->overlay ? a : 255;
    else if (d->blend_code)
        fs = 255, A = a;   /* straight color, the unit applies the factors */
    else
        blend_map(c, a, &fs, &A);
    uint32_t rgb[3];
    for (int k = 0; k < 3; k++)
        rgb[k] = d->colormask_off ? 0 : sgpu_xf_premul(col[flat ? 0 : k], fs);
    /* G units only if the premultiplied colors differ (the rule of the F-pass of G_HW_XFORM) */
    int g = !flat && d->smooth && !(rgb[0] == rgb[1] && rgb[0] == rgb[2]);
    if (d->colormask_off)
        A = 0;
    uint32_t argb = (uint32_t)A << 24 | rgb[flat ? 0 : 2];
    uint32_t flags = d->zflags | (g || tx ? SGPU_F_G : 0u);
    uint32_t adjusted[3], pofs = 0;
    const uint32_t *z_raw = z;
    if (!d->expanded && (flags & SGPU_F_Z) && (c->en & SGL_E_POLY_OFFSET)) {
        offset_depth(c, v, z, adjusted);
        z = adjusted;
        if (c->pofs_hw)
            pofs = sgl_pofs_field(c);
    }
    uint32_t order = next_order(c, d, z, 3);
    const int rf = dc_raster_any(d);
    if (!tx && (!rf || c->raster_hw) && (c->caps & SGPU_CAPS_HW_SETUP) &&
        (!(flags & (SGPU_F_Z | SGPU_F_G)) || (c->caps & SGPU_CAPS_TRI_ZG))) {
        if (!sgpu_tri_visible(v, c->W, c->H))
            return;
        const unsigned nu = 3u + !!(flags & SGPU_F_Z) + 3u * !!(flags & SGPU_F_G);
        /* the packed form is shorter for all but flat triangles with raster fields */
        const int pack = c->pack_hw && ((flags & SGPU_F_G) || !(rf || pofs));
        struct sgpu_entry t[SGPU_TRI_MAX_UNITS], *e = pack ? t : sgl_alloc(c, nu);
        if (!e)
            return;
        sgpu_tri_entry_zg(e, v, order, argb, flags, pofs ? z_raw : z, rgb);
        if (pofs) {
            /* SGPU_CAPS3_POFS: the setup adds the offset to the Z plane */
            e[sgpu_tri_z_unit(e)].w[0] |= pofs;
        }
        if (rf) {
            /* SGPU_CAPS3_RASTER: the setup copies the fields into its TRAP */
            struct sgpu_raster r = dc_raster(d);
            sgpu_tri_set_raster(e, &r);
        }
        if (pack) {
            struct sgpu_entry p[SGPU_PTRI_MAX_UNITS];
            const unsigned np = sgpu_tri_pack(p, t);
            e = sgl_alloc(c, np);
            if (!e)
                return;
            memcpy(e, p, np * sizeof *e);
        }
        c->st.entries++;
        return;
    }
    /* CPU setup (textured triangles: the only path) */
    if ((flags & (SGPU_F_Z | SGPU_F_G)) && !tx)
        c->st.fallback++;
    struct sgpu_entry out[SGPU_TRI_ZG_MAX_UNITS];
    struct sgpu_plane pl[4];
    if (flags & (SGPU_F_Z | SGPU_F_G))
        sgpu_tri_planes(pl, v, (flags & SGPU_F_Z) ? z : NULL, (flags & SGPU_F_G) && !tx ? rgb : NULL);
    if (d->pat) {
        /* D2: u, v = window pixel (v from the bottom), unit 2 the mode word */
        pl[1] = (struct sgpu_plane){ 0x8000u, 0x10000u, 0 };
        pl[2] = (struct sgpu_plane){ ((uint32_t)(c->H - 1) << 16) | 0x8000u, 0, (uint32_t)-0x10000 };
        pl[3] = (struct sgpu_plane){ d->pat << 16, 0, 0 };
    } else if (d->tex) {
        /* D3: G units 0 and 1 are u and v, unit 2 is not used (mode word 0) */
        pl[1] = d->tpl[0], pl[2] = d->tpl[1];
        memset(&pl[3], 0, sizeof pl[3]);
    }
    uint32_t sflag = (c->caps & SGPU_CAPS_HW_SETUP) ? SGPU_F_S : 0u;
    int nu = sgpu_tri_setup_zg(out, v, order, argb,
                               sflag | flags | (d->scissor ? SGPU_F_INTERNAL_SWITCH : 0u),
                               pl, c->W, c->H);
    if (nu <= 0)
        return;
    if (d->preserve || d->logic || d->stencil || d->scissor || d->blend_code || tx)
        for (int i = 0; i < nu; i += sgpu_units(&out[i])) {
            if (tx && sgpu_op(&out[i]) == SGPU_OP_TRAP)
                out[i+1].w[0] |= SGPU_TRAP_TEX;
            sgpu_trap_preserve(&out[i], d->preserve);
            out[i+1].w[0] |= d->logic;
            if (d->blend_code && !d->logic)
                sgpu_trap_blend(&out[i], d->blend_code);
            if (d->stencil)
                sgpu_trap_stencil(&out[i], d->stencil);
            if (d->scissor)
                sgpu_trap_scissor(&out[i], d->scissor_x0, d->scissor_x1);
        }
    struct sgpu_entry *e = sgl_alloc(c, (size_t)nu);
    if (!e)
        return;
    memcpy(e, out, (size_t)nu * sizeof *e);
    c->st.entries += 1u + (sflag == 0 && nu > (int)sgpu_units(out));
}

/* Triangulate a clipped convex primitive, retaining its provoking color. */
static void emit_poly(struct sgl_ctx *c, const struct sgl_dc *d, const int32_t (*v)[2], const uint32_t *z,
                      const struct sgpu_xf_rgba *col, unsigned n, int flat, struct sgpu_xf_rgba fcol)
{
    for (unsigned k = 1; k + 1 < n; k++) {
        const int32_t tv[3][2] = { { v[0][0], v[0][1] }, { v[k][0], v[k][1] }, { v[k + 1][0], v[k + 1][1] } };
        const uint32_t tz[3] = { z[0], z[k], z[k + 1] };
        struct sgpu_xf_rgba tc[3] = { flat ? fcol : col[0], col[k], col[k + 1] };
        emit_tri(c, d, tv, tz, tc, flat);
    }
}

/* --------------------------------------------------------------- fetch -- */

static const uint8_t *array_base(struct sgl_ctx *c, const struct sgl_array *a)
{
    if (a->buffer) {
        const struct sgl_buffer *b = &c->buf[a->buffer];
        return b->data ? (const uint8_t *)b->data + (uintptr_t)a->ptr : NULL;
    }
    return (const uint8_t *)a->ptr;
}

static unsigned type_size(GLenum t)
{
    switch (t) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    default: return 4;
    }
}

#ifdef SGPUGL_FLOAT_API
/* round(f 2^16), half away from zero, saturated; in float only (f 2^16 is exact; for |v| < 2^23 v +- 0.5 is exact,
 * for |v| >= 2^23 v is an integer): one VCVT on the Cortex-A9, no double library call */
static GLfixed f2x(float f)
{
    float v = f * 65536.0f;
    if (v >= 2147483520.0f)
        return INT32_MAX;
    if (v <= -2147483648.0f)
        return INT32_MIN;
    if (v >= 8388608.0f || v <= -8388608.0f)
        return (GLfixed)v;
    return (GLfixed)(v >= 0 ? v + 0.5f : v - 0.5f);
}

#if defined(__ARM_NEON) && !defined(SGPU_NO_NEON)
#include <arm_neon.h>
#define SGL_NEON 1
/* f2x for 4 values, the same bits for all inputs. All tests are integer compares on the bits of v: NEON float
 * compares would become scalar VFP compares (denormal values), and each of those stops the pipeline of the A9. */
static inline int32x4_t f2x4(float32x4_t f)
{
    float32x4_t v = vmulq_n_f32(f, 65536.0f);
    uint32x4_t bits = vreinterpretq_u32_f32(v);
    /* round half away from zero: add 0.5 with the sign of v, only for |v| < 2^23 */
    uint32x4_t small = vcltq_u32(vandq_u32(bits, vdupq_n_u32(0x7FFFFFFFu)), vdupq_n_u32(0x4B000000u));
    uint32x4_t half = vorrq_u32(vandq_u32(bits, vdupq_n_u32(0x80000000u)), vdupq_n_u32(0x3F000000u));
    /* VCVT: toward zero, saturated, 0 for a NaN */
    int32x4_t r = vcvtq_s32_f32(vaddq_f32(v, vreinterpretq_f32_u32(vandq_u32(half, small))));
    /* the largest float below 2^31 (and up to +infinity) gives INT32_MAX */
    int32x4_t sb = vreinterpretq_s32_u32(bits);
    uint32x4_t top = vandq_u32(vcgeq_s32(sb, vdupq_n_s32(0x4EFFFFFF)), vcleq_s32(sb, vdupq_n_s32(0x7F800000)));
    return vbslq_s32(top, vdupq_n_s32(INT32_MAX), r);
}
#define REC_AHEAD 256   /* bytes that the loops over vertex arrays load ahead */
/* 4 bytes of any address, in both words */
static inline uint8x8_t vld1_dup_u32_bytes(const uint8_t *p)
{
    uint32_t w;
    memcpy(&w, p, 4);
    return vreinterpret_u8_u32(vdup_n_u32(w));
}
/* a float color (4 values) to the word R, G, B, A of the record (both lanes): the same bits as sgl_to8(f2x(c)) for each
 * channel. First the limits 0 and 1, thus the rounding is + 0.5 for all values; a NaN gives 0 as in f2x. */
static inline uint32x2_t neon_rgba(const uint8_t *col)
{
    float32x4_t f = vld1q_f32((const float *)(const void *)col);
    f = vminq_f32(vmaxq_f32(f, vdupq_n_f32(0)), vdupq_n_f32(1));
    int32x4_t c = vcvtq_s32_f32(vaddq_f32(vmulq_n_f32(f, 65536.0f), vdupq_n_f32(0.5f)));
    /* c * 255 + 0x8000 as (c << 8) - c + 0x8000 */
    c = vaddq_s32(vsubq_s32(vshlq_n_s32(c, 8), c), vdupq_n_s32(0x8000));
    uint16x4_t h = vreinterpret_u16_s16(vshrn_n_s32(c, 16));
    return vreinterpret_u32_u8(vmovn_u16(vcombine_u16(h, h)));
}
#endif
#endif

/* reads n components of element i; kind 0 position (byte, short: integers), 1 normal (Table 2.7 signed), 2 color */
static void fetch(const uint8_t *base, const struct sgl_array *a, unsigned i, int kind, GLfixed *out)
{
    unsigned ts = type_size(a->type), stride = a->stride ? (unsigned)a->stride : ts * (unsigned)a->size;
    const uint8_t *p = base + (size_t)i * stride;
    for (int k = 0; k < a->size; k++) {
        GLfixed v;
        switch (a->type) {
        case GL_BYTE: {
            int8_t b;
            memcpy(&b, p + k, 1);
            v = kind == 1 ? (GLfixed)(((2 * (int64_t)b + 1) * 65536 + (b >= 0 ? 127 : -127)) / 255) : (GLfixed)b * 65536;
            break;
        }
        case GL_UNSIGNED_BYTE: v = (GLfixed)(((uint32_t)p[k] * 65536u + 127u) / 255u); break;
        case GL_SHORT: {
            int16_t s;
            memcpy(&s, p + 2 * k, 2);
            v = kind == 1 ? (GLfixed)(((2 * (int64_t)s + 1) * 65536 + (s >= 0 ? 32767 : -32767)) / 65535)
                          : (GLfixed)((uint32_t)(int32_t)s << 16);
            break;
        }
#ifdef SGPUGL_FLOAT_API
        case GL_FLOAT: {
            float f;
            memcpy(&f, p + 4 * k, 4);
            v = f2x(f);
            break;
        }
#endif
        default: memcpy(&v, p + 4 * k, 4); break;
        }
        out[k] = v;
    }
}

/* ------------------------------------------------------------ the draw -- */

static struct sgl_vtx *vbuf;
static uint32_t *vstamp, stamp_now;
static uint32_t *vlist;   /* vpass_all: the vertices of a draw call of points or lines, each once */
static size_t vcap;

static int vbuf_need(size_t n)
{
    if (n <= vcap)
        return 0;
    size_t m = vcap ? vcap : 1024;
    while (m < n)
        m *= 2;
    struct sgl_vtx *p = realloc(vbuf, m * sizeof *p);
    if (!p)
        return -1;
    vbuf = p;
    uint32_t *s = realloc(vstamp, m * sizeof *s);
    if (!s)
        return -1;
    memset(s + vcap, 0, (m - vcap) * sizeof *s);
    vstamp = s;
    s = realloc(vlist, m * sizeof *s);
    if (!s)
        return -1;
    vlist = s;
    vcap = m;
    return 0;
}

struct sgl_src {
    const uint8_t *vp, *np, *cp, *tp;   /* tp: texture coordinates of unit 0 (D3) or NULL */
};

/* the V-pass of vertex i (array index) into *x: the position. The color follows in vcolor, only if it is used. */
static void vpass(const struct sgl_ctx *c, const struct sgl_src *s, unsigned i, struct sgl_vtx *x, struct sgpu_xf_stat *st)
{
    GLfixed p[4] = { 0, 0, 0, 65536 };
    fetch(s->vp, &c->va, i, 0, p);
    /* the view bits of a valid vertex from the rounded position (as the F-pass of G_HW_XFORM) */
    x->bad = sgpu_xf_cpu_vertex(&c->xcfg, &c->xo, p, &x->h, &x->oc, &x->s, st);
    x->i = i;
    x->lit = 0;
    x->ud_ok = 0;
    x->in_ok = 0;
}

/* vpass for all vertices of a draw call of points or lines before its strokes, on the threads of the driver: the first n indices
 * (ix NULL: from first on), each vertex once. The strokes then find them in vbuf. The counters of each part are added. */
#define VPASS_MIN 64u   /* the smallest part */
struct vpass_all {
    struct sgl_ctx *c;
    const struct sgl_src *s;
    unsigned lo;
    struct sgpu_xf_stat st[SGL_PARTS];
};

static void vpass_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct vpass_all *q = arg;
    struct sgpu_xf_stat st;
    memset(&st, 0, sizeof st);
    for (uint32_t i = i0; i < i1; i++)
        vpass(q->c, q->s, q->lo + vlist[i], &vbuf[vlist[i]], &st);
    q->st[part] = st;
}

static void vpass_all(struct sgl_ctx *c, const struct sgl_src *s, const uint8_t *ix, GLenum type, unsigned first, unsigned n,
                      unsigned lo)
{
    unsigned nv = 0;
    if (n < 2u * VPASS_MIN)
        return;
    for (unsigned k = 0; k < n; k++) {
        const unsigned j = (!ix ? first + k : type == GL_UNSIGNED_BYTE ? ix[k] : ((const uint16_t *)(const void *)ix)[k]) - lo;
        if (vstamp[j] != stamp_now) {
            vstamp[j] = stamp_now;
            vlist[nv++] = j;
        }
    }
    struct vpass_all q;
    q.c = c, q.s = s, q.lo = lo;
    const unsigned parts = sgl_par_run(nv, VPASS_MIN, vpass_part, &q);
    _Static_assert(sizeof(struct sgpu_xf_stat) % sizeof(uint32_t) == 0, "only counters of 32 bits");
    uint32_t *sum = (uint32_t *)(void *)&c->xst;
    for (unsigned p = 0; p < parts; p++)
        for (size_t i = 0; i < sizeof(struct sgpu_xf_stat) / sizeof(uint32_t); i++)
            sum[i] += ((const uint32_t *)(const void *)&q.st[p])[i];
}

/* The fog model of a draw call (c->xo.fog): GL_LINEAR, GL_EXP or GL_EXP2 with an affine modelview (eye w = 1). The
 * fog row is row 2 of the modelview: eye z = row . p. Else the CPU path computes the GL formula in double
 * (vertex_fog). The unit takes EXP and EXP2 only with c->xf_fog_exp (sgl_draw). */
static void fog_setup(struct sgl_ctx *c)
{
    struct sgpu_xf_obj *o = &c->xo;
    const GLfixed *m = c->mv[c->mv_top];
    o->fog = 0;
    if (!(c->en & SGL_E_FOG) || m[3] || m[7] || m[11] || m[15] != 65536)
        return;
    /* the same parameters as the last time: the same fields of o (only this function writes them) */
    if (!c->fog_memo.valid || c->fog_memo.mode != c->fog_mode || c->fog_memo.start != c->fog_start ||
        c->fog_memo.end != c->fog_end || c->fog_memo.density != c->fog_density) {
        c->fog_memo.ret = c->fog_mode == GL_LINEAR ? sgpu_xf_fog_linear(o, c->fog_start / 65536.0, c->fog_end / 65536.0)
                                                   : sgpu_xf_fog_exp(o, c->fog_density / 65536.0, c->fog_mode == GL_EXP2);
        c->fog_memo.valid = 1, c->fog_memo.mode = c->fog_mode;
        c->fog_memo.start = c->fog_start, c->fog_memo.end = c->fog_end, c->fog_memo.density = c->fog_density;
    }
    if (c->fog_memo.ret)
        return;
    for (int j = 0; j < 4; j++)
        o->fog_row[j] = m[4 * j + 2];
    for (int i = 0; i < 3; i++)
        o->fog_c[i] = (uint8_t)sgl_to8(c->fog_color[i]);
    o->fog = 1;
}

/* Apply fog once to each newly lit side, before clipping and premultiplication. */
static void vertex_fog(struct sgl_ctx *c, const struct sgl_src *s, struct sgl_vtx *x, unsigned sides)
{
    GLfixed p[4] = { 0, 0, 0, 65536 };
    fetch(s->vp, &c->va, x->i, 0, p);
    if (c->xo.fog && p[3] == 65536) {
        /* the fixed point model of the transform unit (sgpu_xf_fog_f, fog_setup) */
        unsigned f = sgpu_xf_fog_f(&c->xo, sgpu_xf_fog_e(&c->xcfg, &c->xo, p));
        for (int i = 0; i < 2; i++)
            if (sides & (1u << i))
                x->c[i] = sgpu_xf_fog_mix(&c->xo, x->c[i], f);
        return;
    }
    const GLfixed *m = c->mv[c->mv_top];
    double z = 0, w = 0;
    for (int i = 0; i < 4; i++) {
        z += (double)m[4*i+2] * p[i];
        w += (double)m[4*i+3] * p[i];
    }
    double distance = w ? fabs(z / w) : fabs(z) / 4294967296.0;
    double f;
    if (c->fog_mode == GL_LINEAR) {
        double range = (double)c->fog_end - c->fog_start;
        double delta = c->fog_end - distance * 65536.0;
        f = range ? fmin(1, fmax(0, delta / range)) : (delta > 0);
    } else {
        double t = distance * c->fog_density / 65536.0;
        f = exp(c->fog_mode == GL_EXP2 ? -t * t : -t);
    }
    for (int i = 0; i < 2; i++) {
        if (!(sides & (1u << i)))
            continue;
        struct sgpu_xf_rgba *a = &x->c[i];
        a->r = (uint8_t)(f * a->r + (1 - f) * sgl_to8(c->fog_color[0]) + 0.5);
        a->g = (uint8_t)(f * a->g + (1 - f) * sgl_to8(c->fog_color[1]) + 0.5);
        a->b = (uint8_t)(f * a->b + (1 - f) * sgl_to8(c->fog_color[2]) + 0.5);
    }
}

/* the colors of the sides in the mask (without two-sided light both are the same): computed once for each vertex */
static void vcolor(struct sgl_ctx *c, const struct sgl_src *s, struct sgl_vtx *x, unsigned sides)
{
    sides = c->two_side ? sides & ~x->lit : (x->lit ? 0u : 1u);
    if (!sides)
        return;
    unsigned old_lit = x->lit;
    GLfixed col[4];
    if (s->cp)
        fetch(s->cp, &c->ca, x->i, 2, col);
    else
        memcpy(col, c->cur_color, sizeof col);
    if (!(c->en & SGL_E_LIGHTING)) {
        x->c[0].r = (uint8_t)sgl_to8(col[0]), x->c[0].g = (uint8_t)sgl_to8(col[1]);
        x->c[0].b = (uint8_t)sgl_to8(col[2]), x->c[0].a = (uint8_t)sgl_to8(col[3]);
        x->c[1] = x->c[0];
        x->lit = 3;
        if (c->en & SGL_E_FOG)
            vertex_fog(c, s, x, 3);
        return;
    }
    GLfixed n[3];
    if (s->np)
        fetch(s->np, &c->na, x->i, 1, n);
    else
        memcpy(n, c->cur_normal, sizeof n);
    if (c->light_hw) {
        int16_t n14[3];
        if (c->light_norm)
            sgl_normalize3(n);
        for (int k = 0; k < 3; k++) {
            int64_t q = sra64((int64_t)n[k] + 2, 2);
            n14[k] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
        }
        struct sgpu_xf_rgba cv = { (uint8_t)sgl_to8(col[0]), (uint8_t)sgl_to8(col[1]), (uint8_t)sgl_to8(col[2]),
                                   (uint8_t)sgl_to8(col[3]) };
        GLfixed p[4] = { 0, 0, 0, 65536 };
        if (c->xo.full_mask) {
            fetch(s->vp, &c->va, x->i, 0, p);
            if (p[3] != 65536 && p[3] != 0)
                for (int k = 0; k < 3; k++)
                    p[k] = sgpu_xf_muldiv(p[k], 65536, p[3]);
        }
        sgpu_xf_light_at(&c->xcfg, &c->xo, p, n14, cv, &x->c[0], &x->c[1]);
        x->lit = 3;
    } else {
        GLfixed p[4] = { 0, 0, 0, 65536 };
        fetch(s->vp, &c->va, x->i, 0, p);
        sgl_light_full(c, p, n, col, x->c, sides);
        x->lit |= c->two_side ? sides : 3u;
    }
    if (c->en & SGL_E_FOG)
        vertex_fog(c, s, x, x->lit & ~old_lit);
}

/* G_HW_XFORM (gl_backend_hw.c): the PNC32 record of vertex i, with the position, the normal of the hardware light
 * model and the color as in vpass. Returns the alpha of the colors of the vertex (sgpu_xf_light: the color alpha
 * with CMAT, else alpha8; without light the color alpha). */
unsigned sgl_xf_record(struct sgl_ctx *c, const void *vp, const void *np, const void *cp, unsigned i, uint32_t rec[8])
{
    GLfixed p[4] = { 0, 0, 0, 65536 };
    fetch(vp, &c->va, i, 0, p);
    GLfixed col[4];
    if (cp)
        fetch(cp, &c->ca, i, 2, col);
    else
        memcpy(col, c->cur_color, sizeof col);
    uint32_t r8 = sgl_to8(col[0]), g8 = sgl_to8(col[1]), b8 = sgl_to8(col[2]), a8 = sgl_to8(col[3]);
    for (int k = 0; k < 8; k++)
        rec[k] = 0;
    rec[0] = (uint32_t)p[0], rec[1] = (uint32_t)p[1], rec[2] = (uint32_t)p[2];
    rec[5] = r8 | g8 << 8 | b8 << 16 | a8 << 24;
    if (c->en & SGL_E_LIGHTING) {
        GLfixed n[3];
        if (np)
            fetch(np, &c->na, i, 1, n);
        else
            memcpy(n, c->cur_normal, sizeof n);
        int16_t n14[3];
        if (c->light_norm)
            sgl_normalize3(n);
        for (int k = 0; k < 3; k++) {
            int64_t q = sra64((int64_t)n[k] + 2, 2);
            n14[k] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q);
        }
        rec[3] = (uint16_t)n14[0] | (uint32_t)(uint16_t)n14[1] << 16;
        rec[4] = (uint16_t)n14[2];
        if (!(c->xo.flags & SGPU_XF_O_CMAT))
            a8 = c->xo.alpha8;
    }
    return a8;
}

int sgl_xf_records_fast(struct sgl_ctx *c, const void *vp, const void *np, const void *cp, unsigned lo, unsigned n,
                        uint32_t *rec, int32_t bl[3], int32_t bh[3], unsigned *alpha, int *alpha_ok)
{
#ifdef SGPUGL_FLOAT_API
    int lit = (c->en & SGL_E_LIGHTING) != 0;
    if (c->va.type != GL_FLOAT || (c->va.size != 2 && c->va.size != 3) ||
        (cp && !((c->ca.type == GL_UNSIGNED_BYTE || c->ca.type == GL_FLOAT) && c->ca.size == 4)) ||
        (lit && np && c->na.type != GL_FLOAT))
        return 0;
    int cfloat = cp && c->ca.type == GL_FLOAT;   /* float colors: only the NEON path (unlit) converts them */
    unsigned vs = (unsigned)c->va.size;
    size_t vstep = c->va.stride ? (size_t)c->va.stride : 4u * vs;
    size_t cstep = !cp ? 0 : (c->ca.stride ? (size_t)c->ca.stride : cfloat ? 16u : 4u);
    size_t nstep = !(lit && np) ? 0 : (c->na.stride ? (size_t)c->na.stride : 12u);
    const uint8_t *v = (const uint8_t *)vp + lo * vstep;
    const uint8_t *col = cp ? (const uint8_t *)cp + lo * cstep : NULL;
    const uint8_t *nor = nstep ? (const uint8_t *)np + lo * nstep : NULL;
    /* the current color: the same for all vertices */
    uint32_t current = (uint32_t)sgl_to8(c->cur_color[0]) | (uint32_t)sgl_to8(c->cur_color[1]) << 8 |
                       (uint32_t)sgl_to8(c->cur_color[2]) << 16 | (uint32_t)sgl_to8(c->cur_color[3]) << 24;
    int material_alpha = lit && !(c->xo.flags & SGPU_XF_O_CMAT);
    int32_t l0 = INT32_MAX, l1 = INT32_MAX, l2 = INT32_MAX, h0 = INT32_MIN, h1 = INT32_MIN, h2 = INT32_MIN;
    unsigned a0 = 0;
    int a_ok = 1;
#ifdef SGL_NEON
    if (!lit && !(((uintptr_t)v | vstep | (cfloat ? (uintptr_t)col | cstep : 0u)) & 3u)) {
        /* without light (positions and colors, the usual form of moving geometry): one NEON conversion for each
         * vertex, the box with vector minima and maxima. The arrays are often larger than the cache, thus the loop asks
         * for their next lines, and the color stays in the NEON registers (a move to the ARM registers stalls). */
        int32x4_t lo4 = vdupq_n_s32(INT32_MAX), hi4 = vdupq_n_s32(INT32_MIN);
        const uint32x2_t zero = vdup_n_u32(0);
        uint32x2_t rgba = vdup_n_u32(current), first = rgba, adiff = zero;
        const int far = col && (size_t)(col > v ? col - v : v - col) >= 64u;   /* the colors are in other lines */
        if (col && n)
            first = cfloat ? neon_rgba(col) : vreinterpret_u32_u8(vld1_dup_u32_bytes(col));
        for (uint32_t i = 0; i < n; i++, rec += 8, v += vstep) {
            const float *p = (const float *)(const void *)v;
            __builtin_prefetch(v + REC_AHEAD);
            float32x2_t z = vdup_n_f32(0);
            if (vs == 3)
                z = vld1_lane_f32(p + 2, z, 0);
            int32x4_t xyz = f2x4(vcombine_f32(vld1_f32(p), z));
            if (col) {
                if (far)
                    __builtin_prefetch(col + REC_AHEAD);
                rgba = cfloat ? neon_rgba(col) : vreinterpret_u32_u8(vld1_dup_u32_bytes(col));
                col += cstep;
            }
            adiff = vorr_u32(adiff, veor_u32(rgba, first));
            lo4 = vminq_s32(lo4, xyz), hi4 = vmaxq_s32(hi4, xyz);
            vst1q_u32(rec, vreinterpretq_u32_s32(xyz));                       /* x, y, z, 0 */
            vst1q_u32(rec + 4, vcombine_u32(vext_u32(zero, rgba, 1), zero));   /* 0, color, 0, 0 */
        }
        bl[0] = vgetq_lane_s32(lo4, 0), bl[1] = vgetq_lane_s32(lo4, 1), bl[2] = vgetq_lane_s32(lo4, 2);
        bh[0] = vgetq_lane_s32(hi4, 0), bh[1] = vgetq_lane_s32(hi4, 1), bh[2] = vgetq_lane_s32(hi4, 2);
        *alpha = n ? vget_lane_u32(first, 0) >> 24 : 0;
        *alpha_ok = !(vget_lane_u32(adiff, 0) >> 24);
        return 1;
    }
#endif
    if (cfloat)
        return 0;   /* float colors: the general vertex fetch */
    for (uint32_t i = 0; i < n; i++, rec += 8, v += vstep) {
        float f[4] = { 0, 0, 0, 0 };
        memcpy(f, v, 4u * vs);
#ifdef SGL_NEON
        int32x4_t fx = f2x4(vld1q_f32(f));   /* the same bits as f2x for each value (f[2] is 0 for a 2D position) */
        int32_t x = vgetq_lane_s32(fx, 0), y = vgetq_lane_s32(fx, 1), z = vgetq_lane_s32(fx, 2);
#else
        int32_t x = f2x(f[0]), y = f2x(f[1]), z = vs == 3 ? f2x(f[2]) : 0;
#endif
        /* c / 255 as 16.16 and back to 8 bits gives c again for all 256 values */
        uint32_t rgba = current;
        if (col) {
            rgba = (uint32_t)col[0] | (uint32_t)col[1] << 8 | (uint32_t)col[2] << 16 | (uint32_t)col[3] << 24;
            col += cstep;
        }
        rec[0] = (uint32_t)x, rec[1] = (uint32_t)y, rec[2] = (uint32_t)z;
        rec[3] = rec[4] = 0, rec[5] = rgba, rec[6] = rec[7] = 0;
        unsigned a = rgba >> 24;
        if (lit) {
            GLfixed nv[3];
            if (nor) {
                float g[4] = { 0, 0, 0, 0 };
                memcpy(g, nor, 12);
                nor += nstep;
#ifdef SGL_NEON
                int32x4_t gx = f2x4(vld1q_f32(g));
                nv[0] = vgetq_lane_s32(gx, 0), nv[1] = vgetq_lane_s32(gx, 1), nv[2] = vgetq_lane_s32(gx, 2);
#else
                nv[0] = f2x(g[0]), nv[1] = f2x(g[1]), nv[2] = f2x(g[2]);
#endif
            } else {
                memcpy(nv, c->cur_normal, sizeof nv);
            }
            if (c->light_norm)
                sgl_normalize3(nv);
            int32_t q[3];
            for (int k = 0; k < 3; k++) {
                /* (n + 2) >> 2 with saturation to 16 bits */
                int32_t t = (int32_t)(sra64((int64_t)nv[k] + 2, 2));
                q[k] = t > 32767 ? 32767 : (t < -32768 ? -32768 : t);
            }
            rec[3] = (uint16_t)q[0] | (uint32_t)(uint16_t)q[1] << 16;
            rec[4] = (uint16_t)q[2];
            if (material_alpha)
                a = c->xo.alpha8;
        }
        if (i == 0)
            a0 = a;
        else if (a != a0)
            a_ok = 0;
        l0 = x < l0 ? x : l0, h0 = x > h0 ? x : h0;
        l1 = y < l1 ? y : l1, h1 = y > h1 ? y : h1;
        l2 = z < l2 ? z : l2, h2 = z > h2 ? z : h2;
    }
    bl[0] = l0, bl[1] = l1, bl[2] = l2, bh[0] = h0, bh[1] = h1, bh[2] = h2;
    *alpha = a0;
    *alpha_ok = a_ok;
    return 1;
#else
    (void)c, (void)vp, (void)np, (void)cp, (void)lo, (void)n, (void)rec, (void)bl, (void)bh, (void)alpha;
    (void)alpha_ok;
    return 0;
#endif
}

int sgl_xf_box_fast(struct sgl_ctx *c, const void *vp, const void *cp, unsigned lo, unsigned n, int32_t bl[3],
                    int32_t bh[3], unsigned *alpha, int *alpha_ok)
{
#ifdef SGPUGL_FLOAT_API
    if ((c->en & SGL_E_LIGHTING) || c->va.type != GL_FLOAT || (c->va.size != 2 && c->va.size != 3) ||
        (cp && (c->ca.type != GL_UNSIGNED_BYTE || c->ca.size != 4)))
        return 0;
    const unsigned vs = (unsigned)c->va.size;
    const size_t vstep = c->va.stride ? (size_t)c->va.stride : 4u * vs;
    const size_t cstep = c->ca.stride ? (size_t)c->ca.stride : 4u;
    const uint8_t *v = (const uint8_t *)vp + lo * vstep;
    unsigned a0 = sgl_to8(c->cur_color[3]), diff = 0;
    if (cp && n) {
        const uint8_t *al = (const uint8_t *)cp + lo * cstep + 3u;
        a0 = *al;
        for (uint32_t i = 0; i < n; i++, al += cstep)
            diff |= *al ^ a0;
    }
    *alpha = n ? a0 : 0;
    *alpha_ok = !diff;
    uint32_t i = 0;
#ifdef SGL_NEON
    if (n && !(((uintptr_t)v | vstep) & 3u)) {
        /* f2x is monotonic: the box of the float values, converted. A NaN (f2x: 0) stays in the minimum: then the
         * loop below. */
        float32x4_t fl = vdupq_n_f32(0), fh = fl;
        const uint8_t *q = v;
        for (uint32_t k = 0; k < n; k++, q += vstep) {
            const float *p = (const float *)(const void *)q;
            float32x2_t z = vdup_n_f32(0);
            if (vs == 3)
                z = vld1_lane_f32(p + 2, z, 0);
            float32x4_t f = vcombine_f32(vld1_f32(p), z);
            fl = k ? vminq_f32(fl, f) : f, fh = k ? vmaxq_f32(fh, f) : f;
        }
        uint32x4_t nan = vcgtq_u32(vandq_u32(vreinterpretq_u32_f32(fl), vdupq_n_u32(0x7FFFFFFFu)), vdupq_n_u32(0x7F800000u));
        uint32x2_t any = vorr_u32(vget_low_u32(nan), vget_high_u32(nan));
        if (!(vget_lane_u32(any, 0) | vget_lane_u32(any, 1))) {
            int32_t l4[4], h4[4];
            vst1q_s32(l4, f2x4(fl)), vst1q_s32(h4, f2x4(fh));
            memcpy(bl, l4, 12), memcpy(bh, h4, 12);
            return 1;
        }
    }
#endif
    for (int j = 0; j < 3; j++)
        bl[j] = INT32_MAX, bh[j] = INT32_MIN;
    for (; i < n; i++, v += vstep) {
        float f[4] = { 0, 0, 0, 0 };
        memcpy(f, v, 4u * vs);
        for (int j = 0; j < 3; j++) {
            int32_t x = f2x(f[j]);
            bl[j] = x < bl[j] ? x : bl[j], bh[j] = x > bh[j] ? x : bh[j];
        }
    }
    return 1;
#else
    (void)c, (void)vp, (void)cp, (void)lo, (void)n, (void)bl, (void)bh, (void)alpha, (void)alpha_ok;
    return 0;
#endif
}

int sgl_xf_alpha_pass(struct sgl_ctx *c, unsigned a) { return alpha_pass(c, a); }

/* the width of a stroke of the size or width w (16.16): rounded to whole pixels (half up), 1 .. 64 */
static int stroke_width(GLfixed w)
{
    const int width = (int)(((int64_t)w + 32768) >> 16);
    return width < 1 ? 1 : width > 64 ? 64 : width;
}

/* a point size on POINT_SIZE_MIN .. _MAX (as point_width: below MIN gives MIN, else above MAX gives MAX) */
static double point_clamp(const struct sgl_ctx *c, double v)
{
    const double lo = c->point_min / 65536.0, hi = c->point_max / 65536.0;
    return v < lo ? lo : v > hi ? hi : v;
}

/* ES 1.1 section 3.3: the derived size clamp(size * sqrt(1 / (a + b d + c d^2))) on POINT_SIZE_MIN .. _MAX, then the
 * width of stroke_width. Without attenuation (a, b, c = 1, 0, 0) the clamped point size, once for each draw call. With
 * defaults (MIN 0, MAX 64) it is stroke_width of the point size. */
static int point_width(const struct sgl_ctx *c)
{
    GLfixed s = c->point_size;
    s = s < c->point_min ? c->point_min : s > c->point_max ? c->point_max : s;
    return stroke_width(s);
}

/* the largest width of point_width_att (the clamp gives at most the larger of MIN and MAX) */
static int point_width_max(const struct sgl_ctx *c)
{
    return stroke_width(c->point_min > c->point_max ? c->point_min : c->point_max);
}

/* With attenuation: the width of the point of vertex i. d is the distance from the eye (0, 0, 0, 1) to the vertex in eye
 * coordinates (x, y, z) / w (w = 0 is taken as 1). a + b d + c d^2 <= 0 counts as an infinite size (clamped to MAX).
 * Only + - * / and sqrt in double: the same bits on the host and the A9. */
static int point_width_att(struct sgl_ctx *c, const struct sgl_src *src, unsigned i)
{
    GLfixed p[4] = { 0, 0, 0, 65536 };
    fetch(src->vp, &c->va, i, 0, p);
    double e[4];   /* the eye coordinates in units of 2^-32 */
    for (int row = 0; row < 4; row++) {
        double eye = 0;
        for (int k = 0; k < 4; k++)
            eye += (double)c->mv[c->mv_top][4*k+row] * p[k];
        e[row] = eye;
    }
    const double w = e[3] ? e[3] : 4294967296.0;
    const double dd = (e[0] * e[0] + e[1] * e[1] + e[2] * e[2]) / (w * w), d = sqrt(dd);
    const double den = c->point_att[0] / 65536.0 + c->point_att[1] / 65536.0 * d + c->point_att[2] / 65536.0 * dd;
    double v = HUGE_VAL;
    if (den > 0)
        v = c->point_size / 65536.0 * sqrt(1.0 / den);   /* infinite for a tiny den */
    v = point_clamp(c, v);   /* an infinite size gives MAX */
    if (v >= 64.0)
        return 64;
    const int width = (int)(v + 0.5);
    return width < 1 ? 1 : width;
}

/* A draw call of points or lines whose strokes all end at the first test of stroke() (both ends valid and beyond the
 * same edge of the draw rectangle by more than m): 1 from the box of its vertices lo .. hi in object coordinates, without
 * vpass for each vertex. Each vertex is a convex combination of the 8 corners of the box; its homogeneous position (the
 * floor of each row, sgpu_xf_matrix) is that of the corners within 1 in each component. Each condition of a valid vertex
 * (w > 0, near, far, guard, no saturation, the vertex range) and of the edge (screen x = ox + 16 x / w beyond e:
 * 16 x < (e - ox) w for w > 0) is linear in that position: the corners hold each with a margin larger than the
 * deviation (w >= 2^20, |ox|, |oy| < 2^19: the edges move by less than 1 / 16 pixel; the projection of
 * sgpu_xf_project is within 1 / 16 pixel of the quotient). Then no vertex is bad, none is clamped or saturated (vpass
 * counts nothing in xst for them) and each stroke returns before any change. */
#define STROKE_BOX_MIN 64u   /* the smallest number of vertices for the test */
static int stroke_box_out(struct sgl_ctx *c, const struct sgl_src *s, unsigned lo, unsigned hi, int width)
{
    const struct sgpu_xf_obj *o = &c->xo;
    if (c->va.size == 4 || c->rect[0] >= c->rect[2] || c->rect[1] >= c->rect[3] || o->ox >= (1 << 19) ||
        o->ox <= -(1 << 19) || o->oy >= (1 << 19) || o->oy <= -(1 << 19))
        return 0;
    int32_t bl[3], bh[3];
    unsigned a;
    int a_ok;
    if (!sgl_xf_box_fast(c, s->vp, NULL, lo, hi - lo + 1u, bl, bh, &a, &a_ok)) {
        for (int j = 0; j < 3; j++)
            bl[j] = INT32_MAX, bh[j] = INT32_MIN;
        for (unsigned i = lo; i <= hi; i++) {
            GLfixed p[4] = { 0, 0, 0, 65536 };
            fetch(s->vp, &c->va, i, 0, p);
            for (int j = 0; j < 3; j++)
                bl[j] = p[j] < bl[j] ? p[j] : bl[j], bh[j] = p[j] > bh[j] ? p[j] : bh[j];
        }
    }
    const int64_t m = 8LL * width + 16 + 32;   /* the distance of stroke() and a margin of 2 pixels */
    const int64_t lim = SGPU_XF_HC_MAX - 4;
    unsigned all = 15u;
    for (int k = 0; k < 8 && all; k++) {
        const GLfixed p[4] = { k & 1 ? bh[0] : bl[0], k & 2 ? bh[1] : bl[1], k & 4 ? bh[2] : bl[2], 65536 };
        struct sgpu_xf_stat st;
        memset(&st, 0, sizeof st);
        const struct sgpu_xf_hc h = sgpu_xf_matrix(&c->xcfg, o, p, &st);
        if (st.ovf_in || st.ovf_mat || h.x > lim || h.x < -lim || h.y > lim || h.y < -lim || h.z > lim ||
            h.z < -lim || h.w > lim || h.w < ((int64_t)1 << 20) || h.z + h.w < 4 || h.w - h.z < 4)
            return 0;
        const int64_t g = h.w * 8192;   /* the guard of sgpu_xf_project, w < 2^47 */
        if (g - (h.x < 0 ? -h.x : h.x) < 16384 || g - (h.y < 0 ? -h.y : h.y) < 16384)
            return 0;
        struct sgpu_xf_sv v;
        if (sgpu_xf_project(o, &h, &v, NULL) || v.x < SGPU_XF_VMIN + 64 || v.x > SGPU_XF_VMAX - 64 ||
            v.y < SGPU_XF_VMIN + 64 || v.y > SGPU_XF_VMAX - 64)
            return 0;
        unsigned e = 0;
        e |= v.x + m < 16LL * c->rect[0] ? 1u : 0u;
        e |= v.y + m < 16LL * c->rect[1] ? 2u : 0u;
        e |= v.x - m > 16LL * c->rect[2] ? 4u : 0u;
        e |= v.y - m > 16LL * c->rect[3] ? 8u : 0u;
        all &= e;
    }
    return all != 0;
}

/* the planes of the CPU clip for a triangle with the outcode union ou (and the rectangle if needed) */
static unsigned clip_planes(const struct sgpu_xf_obj *o, const int32_t *rc, uint32_t ou, struct sgl_plane *pl)
{
    unsigned n = 0;
    const int rect = rc != NULL;
    if (ou & (SGPU_XF_OC_NEAR | SGPU_XF_OC_W))
        pl[n++] = (struct sgl_plane){ SGL_PL_NEAR, 1, 0 };
    if (ou & SGPU_XF_OC_FAR)
        pl[n++] = (struct sgl_plane){ SGL_PL_FAR, 1, 0 };
    /* guard band: 32 pixels inside the setup range (as the outcodes of sgpu_xf) */
    const int64_t glo = SGPU_XF_VMIN + 32 * 16, ghi = SGPU_XF_VMAX + 1 - 32 * 16;
    int64_t xlo = glo, xhi = ghi, ylo = glo, yhi = ghi;
    if (rect) {
        xlo = 16 * (int64_t)rc[0], xhi = 16 * (int64_t)rc[2];
        ylo = 16 * (int64_t)rc[1], yhi = 16 * (int64_t)rc[3];
    }
    /* A vertex with w <= 0 has no guard bits (sgpu_xf_outcode), and the vertex that the near plane makes on its edge
     * can be on the far side of any guard plane: all four planes then. Without them sgpu_xf_project refuses that
     * vertex and the triangle is lost (a large triangle that reaches behind the eye, such as a cell of a water
     * surface below the camera). */
    const int all = rect || (ou & SGPU_XF_OC_W);
    if (all || (ou & SGPU_XF_OC_GL))
        pl[n++] = (struct sgl_plane){ SGL_PL_X, 1, xlo - o->ox };
    if (all || (ou & SGPU_XF_OC_GR))
        pl[n++] = (struct sgl_plane){ SGL_PL_X, -1, xhi - o->ox };
    if (all || (ou & SGPU_XF_OC_GT))
        pl[n++] = (struct sgl_plane){ SGL_PL_Y, 1, ylo - o->oy };
    if (all || (ou & SGPU_XF_OC_GB))
        pl[n++] = (struct sgl_plane){ SGL_PL_Y, -1, yhi - o->oy };
    return n;
}

static double user_distance(struct sgl_ctx *c, const struct sgl_src *src, unsigned i)
{
    GLfixed p[4] = { 0, 0, 0, 65536 };
    fetch(src->vp, &c->va, i, 0, p);
    double value = 0;
    for (int row = 0; row < 4; row++) {
        double eye = 0;
        for (int k = 0; k < 4; k++)
            eye += (double)c->mv[c->mv_top][4*k+row] * p[k];
        value += eye * c->clip0[row];
    }
    return value;
}

/* the distance of a vertex of the draw call to the user clip plane, once for each vertex */
static double vdist(struct sgl_ctx *c, const struct sgl_src *src, struct sgl_vtx *x)
{
    if (!x->ud_ok) {
        x->ud = user_distance(c, src, x->i);
        x->ud_ok = 1;
    }
    return x->ud;
}

/* the planes of the center line clip of a stroke (stroke_planes, once for each draw call) */
struct sgl_spl {
    struct sgl_plane pl[6];
    unsigned np;
    int32_t lim[4];     /* the viewport in 28.4 (stroke_inside) */
};

static void stroke_planes(struct sgl_ctx *c, struct sgl_spl *sp)
{
    int32_t vp[] = { c->vp[0], (int32_t)c->H - c->vp[1] - c->vp[3],
                     c->vp[0] + c->vp[2], (int32_t)c->H - c->vp[1] };
    sp->np = clip_planes(&c->xo, vp, SGPU_XF_OC_VIEW, sp->pl);
    for (int i = 0; i < 4; i++)
        sp->lim[i] = 16 * vp[i];
}

/* a vertex inside all planes of the center line clip (then sgl_clip_segment keeps it) */
static int stroke_inside(const struct sgl_spl *sp, struct sgl_vtx *x)
{
    if (x->in_ok)
        return x->in;
    /* near and far in this form; a position inside the viewport by 1/16 pixel or more is inside its planes, because the
     * position is within 0.54 / 16 pixel of the quotient (sgpu_xf_cpu_vertex) */
    if (!x->bad && x->h.z + x->h.w >= 0 && x->h.w - x->h.z >= 0 && x->s.x > sp->lim[0] && x->s.y > sp->lim[1] &&
        x->s.x < sp->lim[2] && x->s.y < sp->lim[3]) {
        x->in_ok = x->in = 1;
        return 1;
    }
    const int64_t h[4] = { x->h.x, x->h.y, x->h.z, x->h.w };
    unsigned k = 0;
    while (k < sp->np && sgl_clip_inside(&sp->pl[k], h))
        k++;
    x->in_ok = 1;
    x->in = k == sp->np;
    return x->in;
}

/* The short path for a stroke whose quad is inside the draw rectangle and has one color: the two triangles of the
 * general path (emit_poly, emit_tri) with the same bits, the state of the draw call once and the color once for each
 * change. */
struct sgl_squick {
    int on;
    int have, pass;             /* the values below belong to col; pass: the alpha test */
    struct sgpu_xf_rgba col;
    uint32_t argb;
    uint32_t w0;                /* word 0 of the TRI without the line */
    uint32_t w3, cont;          /* the raster fields (sgpu_tri_set_raster) */
    int pack;                   /* packed triangles (PTRI), 1 unit less than a TRI without raster fields */
};

static void stroke_quick_init(const struct sgl_ctx *c, const struct sgl_dc *d, struct sgl_squick *q)
{
    memset(q, 0, sizeof *q);
    const int rf = dc_raster_any(d), z = (d->zflags & SGPU_F_Z) != 0;
    q->on = !d->tex && !d->pat && !d->depth_order && (!rf || c->raster_hw) && (c->caps & SGPU_CAPS_HW_SETUP) &&
            (!z || (c->caps & SGPU_CAPS_TRI_ZG)) && c->rect[0] >= 0 && c->rect[1] >= 0 && c->rect[2] <= (int32_t)c->W &&
            c->rect[3] <= (int32_t)c->H && c->H <= SGPU_COORD_MASK && 16 * c->W <= SGPU_TRI_VMAX && 16 * c->H <= SGPU_TRI_VMAX;
    if (!q->on)
        return;
    q->w0 = SGPU_OP_TRI << 24 | (z ? d->zflags & (SGPU_F_Z | SGPU_F_ZW | SGPU_F_ZFUNC) : 0u);
    if (rf) {
        const struct sgpu_raster r = dc_raster(d);
        q->w3 = sgpu_raster_w(&r), q->cont = r.cont & SGPU_RASTER_CONT;
    }
    q->pack = c->pack_hw && !(q->w3 | q->cont);
    if (q->pack)
        q->w0 = (q->w0 & 0xFFFFFFu) | SGPU_OP_PTRI << 24;
}

static void stroke_quick_color(struct sgl_ctx *c, const struct sgl_dc *d, struct sgl_squick *q, struct sgpu_xf_rgba col)
{
    unsigned fs, A;
    q->col = col;
    q->have = 1;
    q->pass = alpha_pass(c, col.a);
    if (!q->pass)
        return;
    const unsigned un = c->st.unsupported;
    if (d->logic)
        fs = 255, A = c->overlay ? col.a : 255;
    else if (d->blend_code)
        fs = 255, A = col.a;
    else
        blend_map(c, col.a, &fs, &A);
    if (c->st.unsupported != un) {   /* counted for each triangle: the general path */
        c->st.unsupported = un;
        q->on = 0;
    }
    q->argb = d->colormask_off ? 0u : (uint32_t)A << 24 | sgpu_xf_premul(col, fs);
}

/* the triangles (0, 1, 2) and (0, 2, 3) of the quad p0 - n, p1 - n, p1 + n, p0 + n, all corners in the rectangle */
static void stroke_quick(struct sgl_ctx *c, const struct sgl_dc *d, const struct sgl_squick *q,
                         const int32_t v[4][2], const uint32_t z[4])
{
    const unsigned nu = 3u - (unsigned)q->pack + ((q->w0 & SGPU_F_Z) != 0);
    uint32_t order = d->per_prim ? d->order + d->t : d->order;
    if (order > SGL_ORDER_MAX) {
        order = SGL_ORDER_MAX;
        c->st.order_overflow += 2;
    }
    for (int t = 0; t < 2; t++) {
        const int32_t *a = v[0], *b = v[1 + t], *e = v[2 + t];
        int32_t lo = a[1] < b[1] ? a[1] : b[1], hi = a[1] < b[1] ? b[1] : a[1];
        lo = e[1] < lo ? e[1] : lo, hi = e[1] > hi ? e[1] : hi;
        /* sgpu_tri_visible: a line center between the top and the bottom (y >= 0, the last center is 16 H - 8) */
        const int32_t y0 = (lo + 7) >> 4, y1 = (hi + 7) >> 4;
        if (y1 <= y0 || (int64_t)(b[0] - a[0]) * (e[1] - a[1]) == (int64_t)(e[0] - a[0]) * (b[1] - a[1]))
            continue;
        struct sgpu_entry *o = sgl_alloc(c, nu);
        if (!o)
            return;
        if (q->pack) {   /* sgpu_tri_pack, the coordinates are 0 .. SGPU_TRI_VMAX */
            const uint32_t ay = (uint32_t)a[1];
            o[0] = (struct sgpu_entry){ { q->w0 | (uint32_t)y0, order << 16, q->argb, (uint32_t)a[0] | ay << 18 } };
            o[1] = sgpu_cont((uint32_t)b[0] | ay >> 14 << 18, (uint32_t)b[1], (uint32_t)e[0], (uint32_t)e[1]);
            if (nu == 3)
                o[2] = sgpu_cont(0, z[0], z[1 + t], z[2 + t]);
            c->st.entries++;
            continue;
        }
        o[0] = (struct sgpu_entry){ { q->w0 | (uint32_t)y0, order << 16, q->argb, q->w3 } };
        o[1] = sgpu_cont(q->cont, (uint32_t)a[0], (uint32_t)a[1], (uint32_t)b[0]);
        o[2] = sgpu_cont(0, (uint32_t)b[1], (uint32_t)e[0], (uint32_t)e[1]);
        if (nu == 4)
            o[3] = sgpu_cont(0, z[0], z[1 + t], z[2 + t]);
        c->st.entries++;
    }
}

/* Clip the center line in homogeneous space. Clip the expanded quad a
 * second time in screen space so wide strokes cannot escape the scissor.
 * The vertices come from the cache of the draw call (vpass, vcolor once for
 * each vertex). A center line inside all planes is not clipped: its ends
 * project to the positions of vpass (the same function and input). */
static void stroke(struct sgl_ctx *c, const struct sgl_dc *d, const struct sgl_src *src,
                   struct sgl_vtx *x0, struct sgl_vtx *x1, int point, int width, const struct sgl_spl *sp,
                   struct sgl_squick *sq)
{
    if (c->rect[0] >= c->rect[2] || c->rect[1] >= c->rect[3])
        return;
    struct sgl_vtx *x[2] = { x0, x1 };
    struct sgl_cvert ends[2];
    struct sgpu_xf_sv p[2];
    if (!x[0]->bad && !x[1]->bad) {
        /* Both ends in front of the eye: the center line after any clip projects into the screen segment between
         * their positions, and each corner of the quad is at most the half width (and 1/2 pixel of the point grid)
         * from an end. Both ends beyond the same edge of the draw rectangle by more than that and 1 pixel: no
         * corner reaches the rectangle, the stroke makes no entry. */
        const int m = 8 * width + 16;
        const int a0 = x[0]->s.x, a1 = x[1]->s.x, b0 = x[0]->s.y, b1 = x[1]->s.y;
        if ((a0 + m < 16 * c->rect[0] && a1 + m < 16 * c->rect[0]) ||
            (b0 + m < 16 * c->rect[1] && b1 + m < 16 * c->rect[1]) ||
            (a0 - m > 16 * c->rect[2] && a1 - m > 16 * c->rect[2]) ||
            (b0 - m > 16 * c->rect[3] && b1 - m > 16 * c->rect[3]))
            return;
    }
    /* the center line is not clipped: its colors after the test of the quad against the draw rectangle */
    const int whole = !(c->en & SGL_E_CLIP0) && !x[0]->bad && !x[1]->bad && stroke_inside(sp, x[0]) &&
                      (point || stroke_inside(sp, x[1]));
    if (whole) {
        p[0] = x[0]->s, p[1] = x[1]->s;
    } else {
        for (int i = 0; i < 2; i++) {
            vcolor(c, src, x[i], 1);
            struct sgpu_xf_rgba a = x[i]->c[0];
            ends[i] = (struct sgl_cvert){ { x[i]->h.x, x[i]->h.y, x[i]->h.z, x[i]->h.w },
                                          { { a.r << 8, a.g << 8, a.b << 8, a.a << 8 } } };
        }
        if (c->en & SGL_E_CLIP0) {
            double dist[] = { vdist(c, src, x[0]), vdist(c, src, x[1]) };
            if (sgl_clip_user(ends, dist, 2) != 2)
                return;
        }
        if (!sgl_clip_segment(ends, sp->pl, sp->np))
            return;
        for (int i = 0; i < 2; i++) {
            const int64_t *h = ends[i].h;
            struct sgpu_xf_hc pos = { h[0], h[1], h[2], h[3] };
            if (sgpu_xf_project(&c->xo, &pos, &p[i], NULL))
                return;
        }
    }
    int r = width * 8, nx = 0, ny = r;
    if (point) {
        for (int i = 0; i < 2; i++) {
            int shift = (width & 1) ? 0 : 8;
            p[i].x = ((p[i].x + shift) & ~15) + 8 - shift + (i ? r : -r);
            p[i].y = ((p[i].y + shift) & ~15) + 8 - shift;
        }
    } else {
        double dx = p[1].x - p[0].x, dy = p[1].y - p[0].y;
        double length = sqrt(dx * dx + dy * dy);   /* the sum is exact: |dx|, |dy| < 2^19 */
        if (!length)
            return;
        const double fx = -dy * r / length, fy = dx * r / length;   /* at most 512: round half away from zero */
        nx = (int)(fx < 0 ? fx - 0.5 : fx + 0.5);
        ny = (int)(fy < 0 ? fy - 0.5 : fy + 0.5);
    }
    const int32_t e[4][2] = { { p[0].x - nx, p[0].y - ny }, { p[1].x - nx, p[1].y - ny },
                              { p[1].x + nx, p[1].y + ny }, { p[0].x + nx, p[0].y + ny } };
    const uint32_t ez[4] = { p[0].z, p[1].z, p[1].z, p[0].z };
    /* The corners against the planes of the draw rectangle: all outside one plane give no entry (no corner is left
     * after sgl_clip_poly), all inside all planes keep the quad. Else sgl_clip_poly. */
    unsigned out = 0, all = 15u;
    for (int k = 0; k < 4; k++) {
        const unsigned o = (e[k][0] < 16 * c->rect[0] ? 1u : 0u) | (e[k][1] < 16 * c->rect[1] ? 2u : 0u) |
                           (e[k][0] > 16 * c->rect[2] ? 4u : 0u) | (e[k][1] > 16 * c->rect[3] ? 8u : 0u);
        out |= o, all &= o;
    }
    if (all)
        return;
    if (whole) {
        vcolor(c, src, x[0], 1);
        vcolor(c, src, x[1], 1);
        const struct sgpu_xf_rgba c0 = x[0]->c[0], c1 = x[1]->c[0];
        if (!out && sq->on && (!d->smooth || !memcmp(&c0, &c1, sizeof c0))) {
            if (!sq->have || memcmp(&sq->col, &c1, sizeof c1))
                stroke_quick_color(c, d, sq, c1);
            if (sq->on) {
                if (sq->pass)
                    stroke_quick(c, d, sq, e, ez);
                return;
            }
        }
        for (int i = 0; i < 2; i++) {
            struct sgpu_xf_rgba a = x[i]->c[0];
            ends[i] = (struct sgl_cvert){ { 0 }, { { a.r << 8, a.g << 8, a.b << 8, a.a << 8 } } };
        }
    }
    struct sgl_cvert q[SGL_CLIP_MAXV];
    struct sgl_plane pl[4];
    for (int k = 0; k < 4; k++) {
        q[k].h[0] = e[k][0];
        q[k].h[1] = e[k][1];
        q[k].h[2] = ez[k];
        q[k].h[3] = 16;
        memcpy(q[k].c, ends[k == 1 || k == 2].c, sizeof q[k].c);
        pl[k] = (struct sgl_plane){ k & 1 ? SGL_PL_Y : SGL_PL_X, k < 2 ? 1 : -1, 16LL * c->rect[k] };
    }
    unsigned n = !out ? 4u : sgl_clip_poly(q, 4, pl, 4);
    int32_t v[SGL_CLIP_MAXV][2];
    uint32_t z[SGL_CLIP_MAXV];
    struct sgpu_xf_rgba col[SGL_CLIP_MAXV];
    for (unsigned k = 0; k < n; k++) {
        v[k][0] = q[k].h[0], v[k][1] = q[k].h[1], z[k] = q[k].h[2];
        const int32_t *a = q[k].c[0];
        col[k] = (struct sgpu_xf_rgba){ (a[0]+128)>>8, (a[1]+128)>>8, (a[2]+128)>>8, (a[3]+128)>>8 };
    }
    if (n >= 3)
        emit_poly(c, d, v, z, col, n, !d->smooth, x[1]->c[0]);
}

/* a vertex outside the draw rectangle (only if the rectangle is smaller than the screen) */
static int out_rect(const struct sgl_ctx *c, const struct sgl_vtx *x)
{
    if (x->bad)
        return 1;
    return x->s.x < 16 * c->rect[0] || x->s.x > 16 * c->rect[2] || x->s.y < 16 * c->rect[1] ||
           x->s.y > 16 * c->rect[3];
}

/* D3: the u and v planes of a textured triangle in texels (16.16) from the projected vertices, screen-affine (exact
 * for equal w). Clipping keeps the planes. Returns 0 if they cannot be built (a vertex does not project). */
static int tex_planes(struct sgl_ctx *c, struct sgl_dc *d, const struct sgl_src *src, struct sgl_vtx *x[3],
                      unsigned badm)
{
    if (badm) {
        c->st.ignored++;
        return 0;
    }
    const GLfixed *m = c->tex[c->tex_top];
    int32_t v[3][2];
    int64_t val[2][3];
    double lo[2] = { 1e30, 1e30 }, hi[2] = { -1e30, -1e30 };
    for (int k = 0; k < 3; k++) {
        GLfixed t[4] = { c->cur_tex[0][0], c->cur_tex[0][1], c->cur_tex[0][2], c->cur_tex[0][3] };
        if (src->tp) {
            t[2] = 0, t[3] = 65536;
            fetch(src->tp, &c->ta[0], x[k]->i, 0, t);
        }
        double st[4];
        for (int r = 0; r < 4; r++)
            st[r] = ((double)m[r] * t[0] + (double)m[4 + r] * t[1] + (double)m[8 + r] * t[2] +
                     (double)m[12 + r] * t[3]) / (65536.0 * 65536.0);
        if (st[3] != 1.0) {
            if (st[3] == 0.0)
                st[3] = 1.0;
            st[0] /= st[3], st[1] /= st[3];
        }
        v[k][0] = x[k]->s.x, v[k][1] = x[k]->s.y;
        for (int j = 0; j < 2; j++) {
            lo[j] = st[j] < lo[j] ? st[j] : lo[j];
            hi[j] = st[j] > hi[j] ? st[j] : hi[j];
            double texels = st[j] * (j ? d->tex->h : d->tex->w) * 65536.0;
            if (texels > 3e10 || texels < -3e10) {
                c->st.ignored++;
                return 0;
            }
            val[j][k] = llround(texels);
        }
    }
    /* REPEAT is exact (the image repeats in the hardware texture); CLAMP_TO_EDGE outside 0 .. 1 is not */
    if ((d->tex->wrap_s != GL_REPEAT && (lo[0] < 0 || hi[0] > 1)) ||
        (d->tex->wrap_t != GL_REPEAT && (lo[1] < 0 || hi[1] > 1)))
        c->st.fallback++;
    if (x[0]->h.w != x[1]->h.w || x[0]->h.w != x[2]->h.w)
        c->st.fallback++;   /* no perspective correction */
    sgpu_tri_plane(&d->tpl[0], v, val[0]);
    sgpu_tri_plane(&d->tpl[1], v, val[1]);
    return 1;
}

static void tri(struct sgl_ctx *c, const struct sgl_dc *d, const struct sgl_src *src, struct sgl_vtx *x[3],
                struct sgl_vtx *xp)
{
    c->st.triangles++;
    uint32_t oc[3] = { x[0]->oc, x[1]->oc, x[2]->oc };
    unsigned badm = (x[0]->bad ? 1u : 0u) | (x[1]->bad ? 2u : 0u) | (x[2]->bad ? 4u : 0u);
    unsigned cls = sgpu_xf_classify(oc, badm, &c->xst);
    if (cls == 1) {
        c->st.outside++;
        return;
    }
    struct sgl_dc dt;
    if (d->tex) {
        dt = *d;
        if (!tex_planes(c, &dt, src, x, badm))
            dt.tex = NULL;   /* untextured */
        d = &dt;
    }
    /* a triangle outside the draw rectangle: all vertices outside one side (pixel test, conservative) */
    int rect = 0;
    if (c->view_clip) {
        rect = out_rect(c, x[0]) || out_rect(c, x[1]) || out_rect(c, x[2]);
    }
    int flat = c->shade == GL_FLAT;
    /* the user clip plane: a triangle with all vertices inside it is drawn as without the plane (as the transform
     * unit draws it, xf_split); all outside make no entry */
    int ucut = 0;
    double dist[3];
    if (c->en & SGL_E_CLIP0) {
        for (int k = 0; k < 3; k++)
            dist[k] = vdist(c, src, x[k]);
        if (dist[0] < 0 && dist[1] < 0 && dist[2] < 0) {
            c->st.clipped++;
            return;
        }
        ucut = dist[0] < 0 || dist[1] < 0 || dist[2] < 0;
    }
    if (cls == 0 && !rect && !ucut && !((oc[0] | oc[1] | oc[2]) & SGPU_XF_OC_FAR)) {
        int32_t v[3][2];
        uint32_t z[3];
        for (int k = 0; k < 3; k++)
            v[k][0] = x[k]->s.x, v[k][1] = x[k]->s.y, z[k] = x[k]->s.z;
        int64_t det = sgpu_xf_det(v[0], v[1], v[2]);
        if (sgpu_xf_cull(&c->xo, det)) {
            c->st.culled++;
            return;
        }
        int side = c->two_side && !sgpu_xf_front(&c->xo, det);
        struct sgpu_xf_rgba col[3];
        if (flat) {
            vcolor(c, src, xp, 1u << side);
            col[0] = col[1] = col[2] = xp->c[side];
        } else {
            for (int k = 0; k < 3; k++) {
                vcolor(c, src, x[k], 1u << side);
                col[k] = x[k]->c[side];
            }
        }
        emit_tri(c, d, v, z, col, flat);
        return;
    }
    /* CPU clip */
    c->st.clipped++;
    struct sgl_cvert cv[SGL_CLIP_MAXV];
    for (int k = 0; k < 3; k++)
        vcolor(c, src, x[k], 3u);
    vcolor(c, src, xp, 3u);
    for (int k = 0; k < 3; k++) {
        cv[k].h[0] = x[k]->h.x, cv[k].h[1] = x[k]->h.y, cv[k].h[2] = x[k]->h.z, cv[k].h[3] = x[k]->h.w;
        for (int s = 0; s < 2; s++) {
            cv[k].c[s][0] = x[k]->c[s].r << 8, cv[k].c[s][1] = x[k]->c[s].g << 8;
            cv[k].c[s][2] = x[k]->c[s].b << 8, cv[k].c[s][3] = x[k]->c[s].a << 8;
        }
    }
    struct sgl_plane pl[12];
    unsigned np = clip_planes(&c->xo, rect ? c->rect : NULL, oc[0] | oc[1] | oc[2] | (badm ? SGPU_XF_OC_NEAR : 0u), pl);
    unsigned n = 3;
    if (ucut)
        n = sgl_clip_user(cv, dist, 3);
    n = sgl_clip_poly(cv, n, pl, np);
    if (n < 3)
        return;
    int32_t v[SGL_CLIP_MAXV][2];
    uint32_t z[SGL_CLIP_MAXV];
    struct sgpu_xf_rgba col[SGL_CLIP_MAXV];
    for (unsigned k = 0; k < n; k++) {
        struct sgpu_xf_hc h = { cv[k].h[0], cv[k].h[1], cv[k].h[2], cv[k].h[3] };
        struct sgpu_xf_sv s;
        if (sgpu_xf_project(&c->xo, &h, &s, NULL)) {
            c->st.clip_drop++;
            return;
        }
        v[k][0] = s.x, v[k][1] = s.y, z[k] = s.z;
    }
    int64_t area = 0;
    for (unsigned k = 1; k + 1 < n; k++)
        area += sgpu_xf_det(v[0], v[k], v[k + 1]);
    if (sgpu_xf_cull(&c->xo, area)) {
        c->st.culled++;
        return;
    }
    int side = c->two_side && !sgpu_xf_front(&c->xo, area);
    for (unsigned k = 0; k < n; k++) {
        int32_t ch[4];
        for (int j = 0; j < 4; j++) {
            int32_t q = (cv[k].c[side][j] + 128) >> 8;
            ch[j] = q < 0 ? 0 : q > 255 ? 255 : q;
        }
        col[k].r = (uint8_t)ch[0], col[k].g = (uint8_t)ch[1], col[k].b = (uint8_t)ch[2], col[k].a = (uint8_t)ch[3];
    }
    emit_poly(c, d, (const int32_t(*)[2])v, z, col, n, flat, xp->c[side]);
}

/* A clip case of the transform unit (SGPU_XF_D2_CLIP): the entries of triangle t, from its descriptor and the PNC32
 * records of its vertices (the order of sgpu_xf_tri_vertices). The same arithmetic as tri() and emit_poly(), with the
 * draw state of the descriptor. Writes at most cap units to out and returns their number (0: none; -1: no room). */
int sgl_clip_case(const struct sgpu_xf_hw *hw, const struct sgpu_xf_desc *d, const uint32_t rec[3][8], unsigned t,
                  struct sgpu_entry *out, size_t cap)
{
    struct sgpu_xf_cfg cfg = { hw->coord_w, hw->lights };
    struct sgpu_xf_obj o = d->o;
    o.clip = 0;
    o.flags &= ~SGPU_XF_O_LIGHT_F;
    const int two = (o.flags & SGPU_XF_O_TWO_SIDE) != 0, smooth = (d->eflags & SGPU_XF_E_G) != 0;
    uint32_t oc[3];
    unsigned badm = 0;
    struct sgl_cvert cv[SGL_CLIP_MAXV];
    struct sgpu_xf_rgba vc[3][2];
    for (int k = 0; k < 3; k++) {
        const uint32_t *r = rec[k];
        int32_t p[4] = { (int32_t)r[0], (int32_t)r[1], (int32_t)r[2], 65536 };
        struct sgpu_xf_hc h;
        struct sgpu_xf_sv s;
        /* the view bits of a valid vertex from its rounded position, as the unit and the software path */
        if (sgpu_xf_cpu_vertex(&cfg, &o, p, &h, &oc[k], &s, NULL))
            badm |= 1u << k;
        int16_t n[3] = { (int16_t)(r[3] & 0xFFFFu), (int16_t)(r[3] >> 16), (int16_t)(r[4] & 0xFFFFu) };
        struct sgpu_xf_rgba c = { (uint8_t)r[5], (uint8_t)(r[5] >> 8), (uint8_t)(r[5] >> 16), (uint8_t)(r[5] >> 24) };
        sgpu_xf_light_at(&cfg, &o, p, n, c, &vc[k][0], &vc[k][1]);
        if (o.fog) {   /* G_XF_FOG: as the V-pass */
            unsigned ff = sgpu_xf_fog_f(&o, sgpu_xf_fog_e(&cfg, &o, p));
            vc[k][0] = sgpu_xf_fog_mix(&o, vc[k][0], ff), vc[k][1] = sgpu_xf_fog_mix(&o, vc[k][1], ff);
        }
        cv[k].h[0] = h.x, cv[k].h[1] = h.y, cv[k].h[2] = h.z, cv[k].h[3] = h.w;
        for (int s2 = 0; s2 < 2; s2++) {
            cv[k].c[s2][0] = vc[k][s2].r << 8, cv[k].c[s2][1] = vc[k][s2].g << 8;
            cv[k].c[s2][2] = vc[k][s2].b << 8, cv[k].c[s2][3] = vc[k][s2].a << 8;
        }
    }
    if (sgpu_xf_classify(oc, badm, NULL) == 1)
        return 0;
    struct sgl_plane pl[12];
    unsigned np = clip_planes(&o, NULL, oc[0] | oc[1] | oc[2] | (badm ? SGPU_XF_OC_NEAR : 0u), pl);
    unsigned n = sgl_clip_poly(cv, 3, pl, np);
    if (n < 3)
        return 0;
    int32_t v[SGL_CLIP_MAXV][2];
    uint32_t z[SGL_CLIP_MAXV];
    struct sgpu_xf_rgba col[SGL_CLIP_MAXV];
    for (unsigned k = 0; k < n; k++) {
        struct sgpu_xf_hc h = { cv[k].h[0], cv[k].h[1], cv[k].h[2], cv[k].h[3] };
        struct sgpu_xf_sv s;
        if (sgpu_xf_project(&o, &h, &s, NULL))
            return 0;
        v[k][0] = s.x, v[k][1] = s.y, z[k] = s.z;
    }
    int64_t area = 0;
    for (unsigned k = 1; k + 1 < n; k++)
        area += sgpu_xf_det(v[0], v[k], v[k + 1]);
    if (sgpu_xf_cull(&o, area))
        return 0;
    const int side = two && !sgpu_xf_front(&o, area);
    for (unsigned k = 0; k < n; k++) {
        int32_t ch[4];
        for (int j = 0; j < 4; j++) {
            int32_t q = (cv[k].c[side][j] + 128) >> 8;
            ch[j] = q < 0 ? 0 : q > 255 ? 255 : q;
        }
        col[k].r = (uint8_t)ch[0], col[k].g = (uint8_t)ch[1], col[k].b = (uint8_t)ch[2], col[k].a = (uint8_t)ch[3];
    }
    const uint32_t zf = (d->eflags & SGPU_XF_E_Z)
                            ? SGPU_F_Z | ((d->eflags & SGPU_XF_E_ZW) ? SGPU_F_ZW : 0u) | (d->zfunc & 7u) << SGPU_F_ZFUNC_SH
                            : 0u;
    uint32_t order = o.order_mode == SGPU_XF_ORDER_INDEX ? o.order_base + t : o.order_base;
    if (order > o.order_max)
        order = o.order_max;
    size_t used = 0;
    for (unsigned k = 1; k + 1 < n; k++) {
        const int32_t tv[3][2] = { { v[0][0], v[0][1] }, { v[k][0], v[k][1] }, { v[k + 1][0], v[k + 1][1] } };
        const uint32_t tz[3] = { z[0], z[k], z[k + 1] };
        struct sgpu_xf_rgba tc[3] = { smooth ? col[0] : vc[2][side], col[k], col[k + 1] };
        unsigned a = tc[smooth ? 2 : 0].a;
        if (!d->valpha)
            a = d->alpha;
        if (d->atest && !sgpu_xf_alpha_test(d->afunc, a, d->aref))
            continue;
        const unsigned fs = sgpu_xf_fs(d->fs_mode, a);
        uint32_t rgb[3];
        for (int q = 0; q < 3; q++)
            rgb[q] = sgpu_xf_premul(tc[smooth ? q : 0], fs);
        const int g = smooth && !(rgb[0] == rgb[1] && rgb[0] == rgb[2]);
        const uint32_t flags = zf | (g ? SGPU_F_G : 0u);
        const uint32_t argb = (uint32_t)sgpu_xf_a(d->a_mode, a) << 24 | rgb[smooth ? 2 : 0];
        if (!sgpu_tri_visible(tv, d->scr_w, d->scr_h))
            continue;
        const size_t nu = 3u + !!(flags & SGPU_F_Z) + 3u * !!(flags & SGPU_F_G);
        if (used + nu > cap)
            return -1;
        sgpu_tri_entry_zg(out + used, tv, order, argb, flags, tz, rgb);
        if (d->raster) {   /* SGPU_XF_D0_RASTER: the fields of the raster unit (sgpu_ix_expand) */
            out[used].w[3] = d->rword;
            out[used + 1].w[0] |= d->rcont & 0x00FFFFFFu;
            if (flags & SGPU_F_Z)
                out[used + 3].w[0] |= d->rpofs & SGPU_XF_R_POFS;
        }
        used += nu;
    }
    return (int)used;
}

static int uses_src_alpha(GLenum f)
{
    return f == GL_SRC_ALPHA || f == GL_ONE_MINUS_SRC_ALPHA || f == GL_SRC_ALPHA_SATURATE;
}

/* D3: the one-bit texture for a draw call with GL_TEXTURE_2D (c->tex_hw). The hardware drops a pixel of texel 0 before
 * stencil, depth and color. GL is the same if the alpha test drops alpha 0, or if alpha 0 leaves the color (blend
 * source factor SRC_ALPHA or ZERO, destination ONE_MINUS_SRC_ALPHA or ONE) and nothing else is written (no depth
 * write, stencil; with a write: textured, counted as fallback). If the alpha test passes alpha 0 and no blend factor
 * depends on the source alpha (blending off, logic op), the RGB result of an alpha texture is the color of the
 * fragment: untextured, exact in the RGB visual. Other cases are drawn textured and counted as ignored. */
static void draw_texture(struct sgl_ctx *c, struct sgl_dc *d, struct sgl_src *s, int blend)
{
    const struct sgl_tex *t = sgl_tex_get(c, c->tex_bound, 0);
    if (!t || !t->w) {
        return;   /* incomplete texture: GL draws without it */
    }
    if (!t->ok || (c->tex_env != GL_MODULATE && c->tex_env != GL_REPLACE)) {
        c->st.ignored++;
        return;
    }
    int drop0 = (c->en & SGL_E_ALPHA_TEST) && !alpha_pass(c, 0);
    int a_dep = blend && !d->logic && (uses_src_alpha(c->blend_src) || uses_src_alpha(c->blend_dst));
    int keep_color = blend && !d->logic && (c->blend_src == GL_SRC_ALPHA || c->blend_src == GL_ZERO) &&
                     (c->blend_dst == GL_ONE_MINUS_SRC_ALPHA || c->blend_dst == GL_ONE);
    if (!drop0 && !a_dep) {
        if (c->overlay || (t->white && c->tex_env == GL_REPLACE))
            c->st.ignored++;   /* alpha channel, or the white color of REPLACE */
        return;
    }
    if (c->frame_tex_set && (c->frame_tex != c->tex_bound || c->frame_tex_gen != t->gen)) {
        c->st.ignored++;   /* one texture for each frame */
        return;
    }
    if (!drop0 && !keep_color)
        c->st.ignored++;   /* alpha 0 changes the color in GL */
    else if (!drop0 && ((d->zflags & SGPU_F_ZW) || d->stencil))
        c->st.fallback++;  /* GL writes depth or stencil for alpha 0, the hardware does not */
    c->frame_tex_set = 1, c->frame_tex = c->tex_bound, c->frame_tex_gen = t->gen;
    if (!t->binary) {
        /* alpha between 0 and 255: G_TEX_A4 modulates the source alpha of the blend factors (4 bits, exact for
         * multiples of 17); without it, or without blending, a threshold of 128 */
        unsigned code = c->tex_a4 && blend && !d->logic && !d->colormask_off ? blend_code_for(c, 1) : 0;
        if (code) {
            d->blend_code = code;
            if (!t->a4exact || ((c->en & SGL_E_ALPHA_TEST) && alpha_pass(c, 0) != alpha_pass(c, 255)))
                c->st.fallback++;
        } else {
            c->st.fallback++;
        }
    }
    d->tex = t;
    d->tex_replace = c->tex_env == GL_REPLACE;
    if (c->ta[0].enabled)
        s->tp = array_base(c, &c->ta[0]);
}

const uint32_t *sgl_tex_stage(struct sgl_ctx *c)
{
    if (!c->frame_tex_set)
        return NULL;
    const struct sgl_tex *t = sgl_tex_get(c, c->frame_tex, 0);
    if (!t || !t->bits)
        return NULL;
    unsigned W = 1u << c->tex_wbits, H = 1u << c->tex_hbits, per = c->tex_a4 ? 8u : 32u;
    size_t n = (size_t)W * H / per;
    if (!c->tex_words) {
        c->tex_words = malloc((size_t)W * H / 8u * sizeof *c->tex_words);
        if (!c->tex_words)
            return NULL;
    }
    /* the image repeated over the hardware texture (power-of-two sizes): GL_REPEAT for each size. bits: the
     * coverage 0 .. 15; the one-bit texture takes t >= 8 (alpha >= 128) */
    for (unsigned y = 0; y < H; y++)
        for (unsigned wx = 0; wx < W / per; wx++) {
            uint32_t w = 0;
            for (unsigned b = 0; b < per; b++) {
                unsigned t4 = t->bits[(size_t)(y % t->h) * t->w + (wx * per + b) % t->w];
                w |= per == 8u ? (uint32_t)t4 << (4u * b) : (uint32_t)(t4 >= 8u) << b;
            }
            c->tex_words[(size_t)y * (W / per) + wx] = w;
        }
    (void)n;
    return c->tex_words;
}

static void draw_body(struct sgl_ctx *c, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices);
void sgl_draw(struct sgl_ctx *c, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices)
{
#ifdef SGPUGL_PROF
    PROF_T(t0);
    draw_body(c, mode, first, count, type, indices);
    PROF_ADD(SGL_P_DRAW, t0);
    if (sgl_prof_ix + 1u < SGL_P_DRAWS)
        sgl_prof_ix++;
#else
    draw_body(c, mode, first, count, type, indices);
#endif
}

static void draw_body(struct sgl_ctx *c, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices)
{
    if (mode > GL_TRIANGLE_FAN) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (count < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (indices || type) {
        if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT) {
            sgl_error(c, GL_INVALID_ENUM);
            return;
        }
    }
    if (!c->va.enabled || count < (mode == GL_POINTS ? 1 : mode < GL_TRIANGLES ? 2 : 3))
        return;
    c->st.draws++;
    {
        PROF_T(pu0);
        update_late(c);
        fog_setup(c);
        PROF_ADD(SGL_P_UPDATE, pu0);
    }
    uint32_t ignored_enables = (c->tex_hw ? 0u : SGL_E_TEX2D) |
                              SGL_E_SAMPLE_A2C | SGL_E_SAMPLE_A1 | SGL_E_SAMPLE_COV;
    if (c->en & ignored_enables)
        c->st.ignored++;
    struct sgl_src s = { array_base(c, &c->va), NULL, NULL, NULL };
    if (!s.vp)
        return;
    if (c->na.enabled)
        s.np = array_base(c, &c->na);
    if (c->ca.enabled)
        s.cp = array_base(c, &c->ca);
    /* the index source */
    const uint8_t *ix = NULL;
    if (type) {
        if (c->element_buffer) {
            const struct sgl_buffer *b = &c->buf[c->element_buffer];
            if (!b->data)
                return;
            ix = (const uint8_t *)b->data + (uintptr_t)indices;
        } else {
            ix = indices;
        }
        if (!ix)
            return;
    }
    unsigned umode = mode == GL_TRIANGLES ? 0u : mode == GL_TRIANGLE_STRIP ? 1u : 2u;
    /* draw call state: depth, shade, order (section 4.6) */
    struct sgl_dc d;
    memset(&d, 0, sizeof d);
    d.mode = umode;
    d.expanded = mode < GL_TRIANGLES;
    if (c->en & SGL_E_COLOR_LOGIC) {
        if (c->logic_hw)
            d.logic = SGPU_TRAP_LOGIC | (c->logic_op - GL_CLEAR);
        else
            c->st.unsupported++;
    }
    if (c->en & SGL_E_STENCIL) {
        if (c->stencil_hw) {
            int unsupported = 0;
            d.stencil = stencil_control(c, &unsupported);
            if (unsupported)
                c->st.unsupported++;
        } else {
            c->st.unsupported++;
        }
    }
    if (c->scissor_hw && c->view_clip && c->W <= 2047 && c->rect[0] >= 0 &&
        c->rect[2] <= 2047 && c->rect[0] < c->rect[2]) {
        d.scissor = 1;
        d.scissor_x0 = (unsigned)c->rect[0];
        d.scissor_x1 = (unsigned)c->rect[2];
    } else if (c->scissor_hw && c->view_clip) {
        c->st.unsupported++;
    }
    unsigned ntri = mode == GL_POINTS || mode == GL_LINE_LOOP ? (unsigned)count :
                    mode == GL_LINES ? (unsigned)count / 2u : mode == GL_LINE_STRIP ? (unsigned)count - 1u :
                    umode == 0 ? (unsigned)count / 3u : (unsigned)count - 2u;
    int ztest = (c->en & SGL_E_DEPTH) != 0;
    int zhw = (c->caps & SGPU_CAPS_ZBUFFER) != 0;
    int each = d.stencil != 0;   /* stencil updates are order-dependent */
    uint32_t zfunc = SGPU_ZF_LESS;
    if (ztest && c->zfunc) {
        switch (c->depth_func) {
        case GL_NEVER:
            if (!d.stencil)
                return;
            d.stencil |= 1u << 10;
            ztest = 0;
            break;
        case GL_LEQUAL: zfunc = SGPU_ZF_LEQUAL; break;
        case GL_EQUAL: zfunc = SGPU_ZF_EQUAL; each = 1; break;
        case GL_GREATER: zfunc = SGPU_ZF_GREATER; break;
        case GL_GEQUAL: zfunc = SGPU_ZF_GEQUAL; break;
        case GL_NOTEQUAL: zfunc = SGPU_ZF_NOTEQUAL; each = 1; break;
        case GL_ALWAYS: zfunc = SGPU_ZF_ALWAYS; each = 1; ztest = c->depth_mask != 0; break;
        default: break;
        }
    } else if (ztest) {
        switch (c->depth_func) {
        case GL_NEVER:
            if (!d.stencil)
                return;
            d.stencil |= 1u << 10;
            ztest = 0;
            break;
        case GL_LESS: break;
        case GL_ALWAYS: ztest = 0; if (c->depth_mask) c->st.unsupported++; break;
        default: c->st.unsupported++; break;   /* LEQUAL, EQUAL, GREATER, ...: as LESS */
        }
    }
    if (ztest && zhw)
        d.zflags = SGPU_F_Z | (c->depth_mask ? SGPU_F_ZW : 0u) | zfunc << SGPU_F_ZFUNC_SH;
    d.smooth = c->shade == GL_SMOOTH;
    if (d.smooth && !(c->caps & SGPU_CAPS_GOURAUD)) {
        d.smooth = 0;
        c->st.fallback++;
        if (c->strict)
            c->st.unsupported++;
    }
    int blend = (c->en & SGL_E_BLEND) != 0;
    if (c->order_hint == SGPU_ORDER_DEPTH || (ztest && !zhw)) {
        d.depth_order = 1;
        if (ztest && !zhw) {
            c->st.fallback++;
            if (c->strict)
                c->st.unsupported++;
        }
    } else if (ztest && c->depth_mask && !blend && !each && !d.logic) {
        d.order = c->order++;
    } else {
        unsigned nt = ntri;
        if ((uint64_t)c->order + nt > (uint64_t)SGL_ORDER_MAX + 1u) {
            /* the orders of the frame are not sufficient for one order for each triangle: the draw call takes one
             * order. Its triangles keep the sequence of the list (top line first) instead of the sequence of the call.
             * Only overlapping blended triangles of this call can differ. Without this rule the order counter
             * saturates and the rest of the frame goes to the CPU path (features L3: 115,200 floor triangles). */
            d.order = c->order <= SGL_ORDER_MAX ? c->order++ : SGL_ORDER_MAX;
            c->st.order_overflow++;
        } else {
            d.per_prim = 1;   /* order + t for triangle t; the draw call takes one order for each triangle */
            d.order = c->order;
            c->order += nt;
        }
    }
    unsigned keep = protected_channels(c);
    d.blend_code = blend_code(c);
    d.colormask_off = keep == (c->overlay ? 15u : 7u);
    if (d.colormask_off)
        d.logic = 0, d.blend_code = 0;   /* existing depth-only path */
    if (c->pat_mode && !c->pat_hw)
        c->st.unsupported++;   /* no G_PATTERN: not masked */
    if (c->pat_mode && c->pat_hw) {
        if (c->en & SGL_E_TEX2D)
            c->st.ignored++;   /* the pattern replaces the texture */
        d.pat = c->pat_mode;
        /* coverage gradient: the unit modulates the source alpha only with a blend code */
        if ((d.pat & 15u) == (SGPU_PAT_GRADIENT | 8u) && blend && !d.logic && !d.colormask_off) {
            if (c->blend_hw && !d.blend_code)
                d.blend_code = blend_code_for(c, 1);
            if (!d.blend_code)
                c->st.fallback++;   /* no factor code: the coverage only masks (t > 0) */
        }
    } else if (c->tex_hw && (c->en & SGL_E_TEX2D))
        draw_texture(c, &d, &s, blend);
    else if (d.logic && !c->overlay)
        keep |= 8u;   /* no alpha channel in the RGB visual */
    if (c->color_mask && !d.colormask_off)
        d.preserve = keep;
    else if (!c->color_mask && keep && !d.colormask_off) {
        c->st.unsupported++;
        d.colormask_off = (keep & 7u) == 7u;
    }
    /* Opaque draw calls with GL_LESS and depth write, one after the other, can change places (xf_front in
     * gl_backend_hw.c). Any other draw call or clear ends the run. */
    if ((d.zflags & (SGPU_F_Z | SGPU_F_ZW)) == (SGPU_F_Z | SGPU_F_ZW) && zfunc == SGPU_ZF_LESS && !blend &&
        !d.per_prim && !d.depth_order && !d.logic && !d.stencil && !d.preserve && !d.colormask_off && !d.tex && !d.pat) {
        if (!c->front_run)
            c->front_run = ++c->front_last;
    } else {
        c->front_run = 0;
    }
    /* vertices */
    unsigned lo = 0, hi = 0;
    struct sgl_range *r = NULL;
    if (ix) {
        uint32_t version = 0;
        if (c->element_buffer) {
            uintptr_t at = (uintptr_t)indices;
            version = c->buf[c->element_buffer].version;
            r = &c->range[(c->element_buffer * 31u + (unsigned)(at >> 1)) & 255u];
        }
        if (r && r->buffer == c->element_buffer && r->version == version && r->offset == (uintptr_t)indices &&
            r->count == (uint32_t)count && r->type == type) {
            lo = r->lo, hi = r->hi;
        } else {
            lo = 0xFFFFFFFFu;
            for (GLsizei k = 0; k < count; k++) {
                unsigned i = type == GL_UNSIGNED_BYTE ? ix[k] : (unsigned)((const uint16_t *)(const void *)ix)[k];
                lo = i < lo ? i : lo;
                hi = i > hi ? i : hi;
            }
            if (r) {
                r->buffer = c->element_buffer, r->version = version, r->offset = (uintptr_t)indices;
                r->count = (uint32_t)count, r->type = type, r->lo = lo, r->hi = hi;
                r->box = 0;
            }
        }
    } else {
        lo = (unsigned)first;
        hi = (unsigned)first + (unsigned)count - 1u;
    }
    /* A draw call of buffer objects whose box is known and outside the view: no light vectors, no records. Only for the
     * plain state, thus without an effect on the counters of the fall backs. */
    int out = 0;
    const int plain = r && c->xf_on && !d.expanded && c->va.buffer && !c->view_clip &&
                      !(c->en & SGL_E_CLIP0) && !d.depth_order && !d.tex && !d.pat && !d.preserve && !d.logic &&
                      !d.stencil && !d.scissor && !d.blend_code && (uint64_t)d.order + ntri < SGL_ORDER_MAX;
    if (plain && r->box) {
        if (r->vbuf == c->va.buffer && r->vversion == c->buf[c->va.buffer].version && r->vsize == c->va.size &&
            r->vtype == c->va.type && r->vstride == c->va.stride && r->vptr == c->va.ptr) {
            out = sgl_xf_outside(c, r->blo, r->bhi);
            if (out && !c->xf_compare) {   /* else: the software path must make no entries too */
                c->st.triangles += ntri;
                return;
            }
        } else {
            r->box = 0;
        }
    }
    sgl_light_now(c);
    if (d.expanded) {
        /* points and lines: each vertex once (vpass, vcolor) in the cache of the draw call, the planes of the center
         * line once */
        if (mode == GL_POINTS ? (c->pa.enabled || (c->en & SGL_E_POINT_SMOOTH)) : (c->en & SGL_E_LINE_SMOOTH))
            c->st.unsupported++;
        if (d.tex) {
            d.tex = NULL;   /* points and lines: no texture */
            c->st.ignored++;
        }
        if (c->xf_on)
            c->st.fallback++;
        if (vbuf_need(hi - lo + 1u)) {
            sgl_error(c, GL_OUT_OF_MEMORY);
            return;
        }
        if (++stamp_now == 0) {
            memset(vstamp, 0, vcap * sizeof *vstamp);
            stamp_now = 1;
        }
        /* the width of the draw call (stroke_width, point_width); with attenuation for each point, at most
         * point_width_max */
        const int point = mode == GL_POINTS, att = point && c->point_att_on;
        const int width = point ? point_width(c) : stroke_width(c->line_width);
#ifndef SGPUGL_NO_STROKE_BOX
        if (hi - lo + 1u >= STROKE_BOX_MIN && stroke_box_out(c, &s, lo, hi, att ? point_width_max(c) : width))
            return;   /* all strokes outside the draw rectangle */
#endif
        struct sgl_spl sp;
        stroke_planes(c, &sp);
        struct sgl_squick sq;
        stroke_quick_init(c, &d, &sq);
        /* the vertices of ntri strokes: 2 for each of GL_LINES, 1 for each of GL_POINTS, else all */
        vpass_all(c, &s, ix, type, (unsigned)first, mode == GL_LINES ? 2u * ntri : mode == GL_POINTS ? ntri : (unsigned)count, lo);
        for (d.t = 0; d.t < ntri; d.t++) {
            struct sgl_vtx *x[2];
            unsigned start = mode == GL_LINES ? 2 * d.t : d.t;
            for (unsigned k = 0; k < 2; k++) {
                unsigned n = start + (mode == GL_POINTS ? 0 : k);
                if (n == (unsigned)count)
                    n = 0;
                unsigned i = !ix ? (unsigned)first + n : type == GL_UNSIGNED_BYTE ? ix[n] :
                             ((const uint16_t *)(const void *)ix)[n];
                unsigned j = i - lo;
                if (vstamp[j] != stamp_now) {
                    vpass(c, &s, i, &vbuf[j], &c->xst);
                    vstamp[j] = stamp_now;
                }
                x[k] = &vbuf[j];
            }
            stroke(c, &d, &s, x[0], x[1], point, att ? point_width_att(c, &s, x[0]->i) : width, &sp, &sq);
        }
        return;
    }
    /* G_HW_XFORM: the draw call to the transform and light unit (gl_backend_hw.c), else (or also, to compare) the
     * software path below */
    int xf_hw = 0;
    size_t nrun = 1;
    if (out) {
        xf_hw = 1;
    } else if (c->xf_on && (((d.preserve || d.logic || d.stencil || d.scissor || d.blend_code) && !c->xf_raster) ||
                     d.tex || d.pat || ((c->en & SGL_E_FOG) &&
                      !(c->xf_fog && c->xo.fog && (c->xo.fog_mode == SGPU_XF_FOG_LINEAR || c->xf_fog_exp))) ||
                     ((c->en & SGL_E_POLY_OFFSET) && (d.zflags & SGPU_F_Z) && (c->poly_factor || c->poly_units) &&
                      !c->xf_pofs))) {
        c->st.fallback++;
    } else if (c->xf_on) {
        struct sgl_xf_call xc = { umode, (unsigned)first, (unsigned)count, type, ix, lo, hi, d.zflags, d.smooth,
                                  d.per_prim, d.depth_order, d.order, d.colormask_off, s.vp, s.np, s.cp,
                                  0, 0, 0, d.logic != 0, d.blend_code && !d.logic, 0, c->front_run };
        if (dc_raster_any(&d)) {
            struct sgpu_raster r = dc_raster(&d);
            xc.raster = 1, xc.rcont = r.cont, xc.rword = sgpu_raster_w(&r);
        }
        if ((c->en & SGL_E_POLY_OFFSET) && (d.zflags & SGPU_F_Z) && c->xf_pofs) {
            /* SGPU_CAPS3_XF_POFS: the unit writes the offset field into the raster unit, the setup applies it */
            xc.rpofs = sgl_pofs_field(c);
            xc.raster |= xc.rpofs != 0;
        }
        PROF_T(px0);
        c->xf->whole_box = 0;
        if (!(plain && r->box))
            c->xf->obox_ok = 0;   /* sgl_xf_outside was not called for this draw call */
        xf_hw = sgl_xf_draw(c, &xc);
        PROF_ADD(SGL_P_XF, px0);
        if (plain && !r->box && c->xf->whole_box) {   /* the box for the next use */
            r->vbuf = c->va.buffer, r->vversion = c->buf[c->va.buffer].version, r->vsize = c->va.size;
            r->vtype = c->va.type, r->vstride = c->va.stride, r->vptr = c->va.ptr;
            memcpy(r->blo, c->xf->whole_lo, sizeof r->blo);
            memcpy(r->bhi, c->xf->whole_hi, sizeof r->bhi);
            r->box = 1;
        }
        if (xf_hw == 1 && !c->xf_compare) {
            c->st.triangles += ntri;
            return;
        }
        if (xf_hw == 2) {
            nrun = c->xf->nrun;
            if (!d.per_prim && c->xf->last_order >= c->order)
                c->order = c->xf->last_order + 1u;
        }
    }
    PROF_T(pw0);
    if (vbuf_need(hi - lo + 1u)) {
        sgl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    if (++stamp_now == 0) {
        memset(vstamp, 0, vcap * sizeof *vstamp);
        stamp_now = 1;
    }
    for (size_t r = 0; r < nrun; r++) {
        unsigned t0 = 0, t1 = ntri;
        int hw = xf_hw == 1;
        if (xf_hw == 2) {
            t0 = c->xf->run[r].t0, t1 = c->xf->run[r].t1, hw = c->xf->run[r].hw;
            if (!d.per_prim)
                d.order = c->xf->run[r].order;
            if (hw && !c->xf_compare) {
                c->st.triangles += t1 - t0;
                continue;
            }
        }
        size_t u0 = c->units;
        for (unsigned t = t0; t < t1; t++) {
            unsigned vn[3], vi[3];
            sgpu_xf_tri_vertices(umode, t, vn);
            unsigned pv = sgpu_xf_provoking(umode, t), pi;
            struct sgl_vtx *x[3];
            for (int k = 0; k < 4; k++) {
                unsigned n = k < 3 ? vn[k] : pv;
                unsigned i = ix ? (type == GL_UNSIGNED_BYTE ? ix[n] : (unsigned)((const uint16_t *)(const void *)ix)[n])
                                : (unsigned)first + n;
                unsigned j = i - lo;
                if (vstamp[j] != stamp_now) {
                    vpass(c, &s, i, &vbuf[j], &c->xst);
                    vstamp[j] = stamp_now;
                }
                if (k < 3)
                    vi[k] = j, x[k] = &vbuf[j];
                else
                    pi = j;
            }
            (void)vi;
            d.t = t;
            tri(c, &d, &s, x, &vbuf[pi]);
        }
        if (hw)
            sgl_xf_mark(c, u0, c->units);   /* compare: the software entries of triangles of the unit */
    }
    PROF_ADD(SGL_P_SWPATH, pw0);
}

/* ---------------------------------------------------------------- clear -- */

static void clear_z(struct sgl_ctx *c, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    if (!c->depth_mask || !(c->caps & SGPU_CAPS_ZBUFFER))
        return;
    if (c->clear_depth == 65536 && c->order == 1 && !c->units)
        return;   /* implicit far clear */
    if (!c->zfunc || c->order > SGL_ORDER_MAX) {
        c->st.unsupported++;
        return;
    }
    struct sgpu_entry *e = sgl_alloc(c, 3);
    if (!e)
        return;
    c->front_run = 0;
    /* A transparent source preserves color. ALWAYS + ZW replaces depth
     * regardless of the current depth function, blend or alpha test. */
    sgpu_trap(e, y0, y1, c->order++, 0, x0 << 16, 0, x1 << 16, 0);
    e->w[0] |= SGPU_F_Z | SGPU_F_ZW | ((uint32_t)SGPU_ZF_ALWAYS << SGPU_F_ZFUNC_SH);
    e[2] = sgpu_plane(65536u + (uint32_t)c->clear_depth * 65532u, 0, 0);
    c->st.entries++;
}

static void clear_stencil(struct sgl_ctx *c, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    unsigned m = (1u << c->stencil_bits) - 1u;
    if (!c->stencil_hw || !(c->stencil_write_mask & m))
        return;
    if (c->order > SGL_ORDER_MAX) {
        c->st.unsupported++;
        return;
    }
    int k = 0;
    if (c->stencil_bits > 1) {
        /* ALWAYS, REPLACE with the clear value under the write mask */
        k = stencil_state(c, GL_ALWAYS, (unsigned)c->clear_stencil & m, m, c->stencil_write_mask, GL_KEEP, GL_KEEP,
                          GL_REPLACE);
        if (k < 0) {
            c->st.unsupported++;
            return;
        }
    }
    c->front_run = 0;
    struct sgpu_entry *e = sgl_alloc(c, 2);
    if (!e)
        return;
    sgpu_trap(e, (unsigned)y0, (unsigned)y1, c->order++, 0,
              x0 << 16, 0, x1 << 16, 0);
    sgpu_trap_preserve(e, 15);
    unsigned control = c->stencil_bits > 1 ? (1u << 9) | (unsigned)k :
                       (1u << 9) | ((unsigned)c->clear_stencil & 1u) << 8 | (3u << 6) | 2u;  /* ALWAYS, REPLACE */
    sgpu_trap_stencil(e, control);
    c->st.entries++;
}

void sgl_clear(struct sgl_ctx *c, GLbitfield mask)
{
    sgl_update(c);
    int full = !c->view_clip || !(c->en & SGL_E_SCISSOR);
    /* the clear rectangle: the scissor box (the viewport has no effect on glClear) */
    int32_t x0 = 0, y0 = 0, x1 = (int32_t)c->W, y1 = (int32_t)c->H;
    if (c->en & SGL_E_SCISSOR) {
        x0 = c->sc[0], x1 = c->sc[0] + c->sc[2];
        y0 = (int32_t)c->H - (c->sc[1] + c->sc[3]), y1 = (int32_t)c->H - c->sc[1];
        x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
        x1 = x1 > (int32_t)c->W ? (int32_t)c->W : x1, y1 = y1 > (int32_t)c->H ? (int32_t)c->H : y1;
        full = x0 == 0 && y0 == 0 && x1 == (int32_t)c->W && y1 == (int32_t)c->H;
        if (x0 >= x1 || y0 >= y1)
            return;
    }
    unsigned keep = protected_channels(c);
    int color = (mask & GL_COLOR_BUFFER_BIT) && keep != (c->overlay ? 15u : 7u);
    if (color && keep) {
        if (c->color_mask)
            full = 0;   /* a partial clear needs the preceding color entries */
        else {
            c->st.unsupported++;
            color = (keep & 7u) != 7u;
            keep = 0;
        }
    }
    if ((mask & GL_DEPTH_BUFFER_BIT) && !(color && full))
        clear_z(c, x0, y0, x1, y1);
    int stencil_clear = (mask & GL_STENCIL_BUFFER_BIT) && c->stencil_hw &&
                        (c->stencil_write_mask & ((1u << c->stencil_bits) - 1u));
    if ((mask & GL_STENCIL_BUFFER_BIT) && !c->stencil_hw)
        c->st.ignored++;
    if (stencil_clear && !(color && full))
        clear_stencil(c, x0, y0, x1, y1);
    if (!color)
        return;
    uint32_t argb;
    if (c->overlay) {
        unsigned a = sgl_to8(c->clear_color[3]);
        struct sgpu_xf_rgba cc = { (uint8_t)sgl_to8(c->clear_color[0]), (uint8_t)sgl_to8(c->clear_color[1]),
                                   (uint8_t)sgl_to8(c->clear_color[2]), (uint8_t)a };
        argb = (uint32_t)a << 24 | sgpu_xf_premul(cc, a);
    } else {
        argb = 0xFF000000u | sgl_to8(c->clear_color[0]) << 16 | sgl_to8(c->clear_color[1]) << 8 |
               sgl_to8(c->clear_color[2]);
    }
    if (full) {
        /* the frame starts again: drop the entries before */
        c->units = 0;
        c->order = 1;
        c->st.entries = 0;
        c->cleared = 1;
        c->nstab = 0;     /* the states of the dropped entries */
        sgl_xf_drop(c);   /* also the job of the transform and light unit */
        /* the color first (order 0): the list is in the sequence of the orders, the list sort then needs one pass */
        struct sgpu_entry *e = argb ? sgl_alloc(c, 1) : NULL;   /* 0: transparent clear of the overlay, nothing to draw */
        if (e) {
            *e = sgpu_rect(0, 0, c->W, c->H, 0, argb);
            c->st.entries++;
        }
        if ((mask & GL_DEPTH_BUFFER_BIT) && c->clear_depth != 65536)   /* 65536: implicit far clear */
            clear_z(c, x0, y0, x1, y1);
        if (stencil_clear)
            clear_stencil(c, x0, y0, x1, y1);
        return;
    }
    c->front_run = 0;
    struct sgpu_entry *e = sgl_alloc(c, keep ? 2 : 1);
    if (e) {
        uint32_t o = c->order <= SGL_ORDER_MAX ? c->order++ : SGL_ORDER_MAX;
        if (c->overlay) {
            /* an opaque clear in a rectangle; a translucent one is blended (deviation) */
        }
        if (keep) {
            sgpu_trap(e, y0, y1, o, argb, x0 << 16, 0, x1 << 16, 0);
            sgpu_trap_preserve(e, keep);
        } else {
            *e = sgpu_rect((unsigned)x0, (unsigned)y0, (unsigned)x1, (unsigned)y1, o, argb);
        }
        c->st.entries++;
    }
}

/* ----------------------------------------------------------- API entry -- */

GL_API void GL_APIENTRY glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if (first < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    sgl_draw(c, mode, first, count, 0, NULL);
}

GL_API void GL_APIENTRY glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT) {
        if (mode > GL_TRIANGLE_FAN)
            sgl_error(c, GL_INVALID_ENUM);
        else
            sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    sgl_draw(c, mode, 0, count, type, indices);
}

/* glReadPixels: renders the entries of the current frame with sgpu_ref (the overlay over black; in the RGB888
 * configuration alpha 255). Only GL_RGBA and GL_UNSIGNED_BYTE. Slow (a full reference render). */
GL_API void GL_APIENTRY glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type,
                                     void *pixels)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if (width < 0 || height < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (format != GL_RGBA || type != GL_UNSIGNED_BYTE) {
        sgl_error(c, GL_INVALID_OPERATION);
        return;
    }
    size_t cap = c->units + 1;
    struct sgpu_entry *l = malloc(cap * sizeof *l);
    uint32_t *ovl = malloc((size_t)c->W * c->H * sizeof *ovl);
    if (!l || !ovl) {
        free(l);
        free(ovl);
        sgl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    size_t n = sgpu_list_build(l, cap, c->list, c->units);
    if (!n) {
        l[0] = sgpu_end();
        n = 1;
    }
    {
        const uint32_t *tw = c->tex_hw ? sgl_tex_stage(c) : NULL;
        sgpu_ref_set_texture(tw, c->tex_wbits, c->tex_hbits);   /* D3: the texture of this frame */
        sgpu_ref_set_texture_a4(c->tex_a4);
        sgpu_ref_set_pattern(c->pat_hw);
        sgpu_ref_set_stencil_table(c->stencil_bits > 1 ? c->stab : NULL, c->stencil_bits);
    }
    sgpu_ref_render_caps(l, n, c->W, c->H, ovl, (c->caps & SGPU_CAPS_ALL) | (c->pack_hw ? SGPU_CAPS_PACK_TRI : 0u));
    uint8_t *out = pixels;
    size_t row = ((size_t)width * 4 + (size_t)c->pack_align - 1) / (size_t)c->pack_align * (size_t)c->pack_align;
    for (GLsizei j = 0; j < height; j++)
        for (GLsizei i = 0; i < width; i++) {
            int32_t sx = x + i, sy = (int32_t)c->H - 1 - (y + j);   /* GL rows from the bottom */
            uint32_t p = 0;
            if (sx >= 0 && sy >= 0 && sx < (int32_t)c->W && sy < (int32_t)c->H)
                p = ovl[(size_t)sy * c->W + (size_t)sx];
            uint8_t *q = out + (size_t)j * row + (size_t)i * 4;
            q[0] = (uint8_t)(p >> 16), q[1] = (uint8_t)(p >> 8), q[2] = (uint8_t)p;
            q[3] = c->overlay ? (uint8_t)(p >> 24) : 255;
        }
    free(l);
    free(ovl);
}
