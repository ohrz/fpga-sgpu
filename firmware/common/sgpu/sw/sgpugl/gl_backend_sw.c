/* -----------------------------------------------------------------------------
 * File       : gl_backend_sw.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Back end "sw" of sgpuGL: the SGPU through UIO (Zybo, KR260).
 *              The UIO device "sgpu" has map 1 (the list
 *              memory), the registers through map 0, the list writes
 *              through /dev/mem (write-combined) if both mappings show the
 *              same memory, two list buffers, and a third buffer (U) for
 *              the hardware list sort (CAPS bit 3), each of 16 MiB
 *              (1048575 units and END) if map 1 has 68 MiB or more (32 MiB each with 116 MiB), else
 *              4 MiB (262143 units, the window of 32 MiB);
 *              SGPU_LIST_MIB sets the size (list_buf_bytes). A frame: the
 *              list into the free buffer (CPU sort with sgpu_list_build, or
 *              the unsorted list into U and the hardware sort into the free
 *              buffer), DSB, commit, wait for the swap interrupt (200 ms
 *              time out for each 4 MiB of the list buffer). The fill counters are cleared each second
 *              (CTRL.clear); sgpu_frame_stats gets the values of the last
 *              second, eglTerminate prints the totals (stderr).
 *
 *              CRC check (SGPU_CRC_FRAME=n): after the swap of frame n the
 *              back end keeps the list on the screen for at least 3 video
 *              frames, reads CRC_OUT and compares it with the CRC of the
 *              reference render of the same list (sgpu_ref_render_caps). An
 *              opaque glClear of the frame makes the CRC independent of the
 *              video input. SGPU_HWSORT=0 disables the hardware sort.
 *
 *              Transform and light unit (CAPS bit 7, G_HW_XFORM,
 *              gl_backend_hw.c): the back end reports CAPS2 if the
 *              bitstream has the unit, the hardware sort, the indexed
 *              entries and map 1 has room for the job region (8 MiB after
 *              the three list buffers). With room for two job regions (and
 *              for the vertex records after them) the frames use them in
 *              turn: the CPU writes the job of a frame while the unit and
 *              the sort still work on the frame before (SGPU_XF_JOBS=1:
 *              one region). A frame with a job: the CPU part of
 *              the list into U (without END), the job into the job region,
 *              the bank registers of bank 7, SORT_*, XF_JOB, XF_OUT (after
 *              the CPU part), XF_OUT_LEN, then XF_CTRL = start | chain: the
 *              unit writes the ITRI units and END after the CPU part and
 *              starts the list sort. SGPU_XF_COMPARE=1: also the software
 *              path (gl_draw.c); after the sort the back end reads the
 *              sorted list and compares it with the sorted software list
 *              (sgl_xf_compare), totals at eglTerminate. The CRC check
 *              with a job: the reference of the software list in compare
 *              mode, else of the sorted list that the hardware read back.
 *              Not in the build with SGPUGL_NO_HW (sgl_backend_sw returns
 *              NULL).
 * -------------------------------------------------------------------------- */
#define _DEFAULT_SOURCE
#include "gl_writeback.h"
#include "gl_backend.h"

#ifdef SGPUGL_NO_HW

struct sgl_backend *sgl_backend_sw(void) { return NULL; }

#else

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include "gl_backend_hw.h"
#include "sgpugl.h"
#include "sgpu_ref.h"
#include "sgpu_tri.h"

#define R_ID          0x000
#define R_VERSION     0x004
#define R_CTRL        0x008
#define R_STATUS      0x00C
#define R_VIDEO_SIZE  0x010
#define R_H_TOTAL     0x014
#define R_FRAME_CLOCKS 0x018
#define R_FRAME_COUNT 0x01C
#define R_CRC_OUT     0x024
#define R_LINE_MISS   0x028
#define R_FILL_ABORT  0x02C
#define R_FILL_MAX    0x030
#define R_LIST_NEXT   0x040
#define R_LIST_ACTIVE 0x044
#define R_LIST_MAX    0x048
#define R_COMMIT      0x04C
#define R_IRQ_STATUS  0x050
#define R_IRQ_ENABLE  0x054
#define R_SWAP_COUNT  0x058
#define R_WALK_DROP   0x064
#define R_WALK_AMAX   0x068
#define LATE_LIMIT    1024u   /* SGPU_R_WALK_LIMIT: 46 % of the clocks of a line in 1080p60 (doc/ARCHITECTURE.md 16.4) */
#define R_CAPS        0x078
#define R_LIST_UNSUP  0x07C
#define R_TRI_DROP    0x088
#define R_HUD_CTRL    0x280
#define R_HUD_ORIGIN  0x284
#define R_HUD_INDEX   0x288
#define R_HUD_DATA    0x28C

#define CTRL_OVERLAY  0x1u
#define CTRL_CLEAR    0x100u
#define CTRL_LIST     0x1000u

#define XF_BYTES      SGL_XF_JOB_BYTES   /* the job region of the transform and light unit (after buffer U) */
#define REC_KEEP      (12u << 20)        /* the vertex records after the job region that the buffer size keeps */

struct sw_priv {
    /* write-back (gl_writeback.h) */
    struct {
        int allowed;                /* the bitstream has the option, and all conditions are met */
        int always;                 /* SGPU_WRITEBACK=2 */
        struct wb_policy pol;       /* pol.on: the mode is on */
        uint64_t base;              /* 32 MiB block of the pictures */
        struct wb_strips strips;
        uint32_t aborts, drops;     /* FILL_ABORT and WALK_DROP at the last frame */
        unsigned strips_max;
        uint32_t line;              /* WB_LINE */
        uint32_t aborts_c, drops_c; /* growth of the counters before CTRL.clear, not yet in wb_frame */
        double t_on, t_total;
        unsigned changes, pictures, flips;
    } wb;
    uint32_t stab[32];              /* n-bit stencil: the table of the next list (written in sw_submit) */
    int stab_set;
    uint32_t stab_hw[32];           /* the table last written to the registers (stab_hw_ok) */
    int stab_hw_ok;
    unsigned stab_bits;             /* bits of a stencil value (0, 1: no table) */
    uint32_t *tex;                  /* only with SGPU_CRC_FRAME: the texture for the reference render */
    unsigned tex_wb, tex_hb;
    int tex_a4;
    struct sgl_backend *be;
    int fd;
    volatile uint32_t *regs;
    uint8_t *mem, *lmem;
    unsigned long m1_addr, m1_size;
    int hw_sort;
    int sort_live;                  /* the last list went through a sort that this program started: its SORT_REFUSED
                                     * counts (the flag stays until the next sort, also from a program before) */
    int hud_enabled;
    unsigned buf;
    size_t buf_bytes, buf_units;    /* a list buffer (S0, S1, U, with port U0 and U1): list_buf_bytes */
    int port;                       /* G_XF_PORT: the job of a frame runs while the sort of the frame before runs (release) */
    uint32_t port_bad;              /* the sticky bits of SORT_CTRL before the clear of each second */
    unsigned nbuf;                  /* list buffers: 3, with port 4 */
    unsigned ub;                    /* with port: the input list of the next frame, U0 or U1 */
    double t_wait;                  /* time out of the swap and of a job: 0.2 s for each 4 MiB of the list buffer (the
                                     * job and the sort of a long list take longer) */
    uint32_t caps, draw_caps, ctrl0;
    unsigned W, H;
    struct sgpu_entry *tmp;   /* CPU sort */
    /* counters */
    double t_sec;
    double wb_t;                    /* time and FRAME_COUNT of the last second (wb_second) */
    uint32_t wb_n;
    uint32_t miss_s, miss0, sw0, fr0;
    struct sgpu_frame_stats sec;   /* hardware values of the last second */
    unsigned long long abort_t, drop_t, unsup_t, tri_drop_t, sort_drop_t;
    uint32_t amax_t, fmax_t;
    unsigned long long late_t;
    unsigned frames, timeouts, refused;
    unsigned cut_frames;       /* frames without some of their draw calls: the list buffer was full */
    unsigned long long cut_draws;
    double t0;
    long crc_frame;
    size_t lmem_len;                /* bytes of the /dev/mem mapping */
    /* transform and light unit */
    int xf;                         /* the job region is there (CAPS2 reported) */
    unsigned njob;                  /* job regions: 1 or 2, with port 3 */
    unsigned job;                   /* the region for the job of the next frame */
    int xf_run;                     /* the last frame had a job */
    int xf_compare;
    unsigned long long xf_jobs, xf_units, xf_clks, xf_vclks, xf_fclks, xf_lost, xf_err, xf_idx_bad;
    unsigned long long xf_clips, xf_clip_lost;   /* clip cases, frames with lost ones */
    struct {                        /* the started job, if it has clip objects */
        int armed;                  /* the hold is not settled yet */
        struct sgpu_xf_hw hw;
        uint32_t len, addr, job, out, out_len, dst, u;
        size_t cpu;
    } clip;
    unsigned long long xf_prof[4];   /* G_XF_PROFILE: input wait, compute, output wait, overlap */
    uint32_t xf_clks_max;
    unsigned xf_equal, xf_differ, xf_ties, xf_timeouts;
    /* overlap: the frame that was started and not yet waited for */
    struct {
        int valid, job;
        int sorted;                 /* the list goes through the hardware sort (with or without a job) */
        unsigned tris;              /* the triangles of the job (the share of survivors) */
        size_t cpu, copied, worst;  /* the CPU part of its list, its units in copy descriptors, the worst case of the job */
        uint32_t before, addr;
    } pend;
    struct {                        /* with port: the job before, its sort can still run when the job ends (sort_units) */
        int valid;
        size_t cpu, worst;
    } last;
    /* early start (SGPU_EARLY, default on): a frame whose sort has committed its list and whose swap is still to
     * come (release) */
    int early;
    struct {
        int valid;
        uint32_t before, addr;
    } swap;
};

static struct sw_priv *sig_priv;

static inline uint32_t rd(const struct sw_priv *p, unsigned a) { return p->regs[a / 4]; }
static inline void wr(struct sw_priv *p, unsigned a, uint32_t v) { p->regs[a / 4] = v; }

static void wb_second(struct sw_priv *p, uint32_t late, uint32_t active);

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

static int read_ul(const char *path, unsigned long *v)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int ok = fscanf(f, "%lx", v) == 1;
    fclose(f);
    return ok ? 0 : -1;
}

/* Find the UIO device with the name "sgpu" or "sgpu@...". */
static int find_uio(char *dev, size_t n, unsigned long *map1_addr, unsigned long *map1_size)
{
    DIR *d = opendir("/sys/class/uio");
    struct dirent *e;
    if (!d)
        return -1;
    while ((e = readdir(d))) {
        char p[300], name[64] = "";
        if (strncmp(e->d_name, "uio", 3))
            continue;
        snprintf(p, sizeof p, "/sys/class/uio/%.200s/name", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f)
            continue;
        if (!fgets(name, sizeof name, f))
            name[0] = 0;
        fclose(f);
        if (strncmp(name, "sgpu", 4))
            continue;
        snprintf(p, sizeof p, "/sys/class/uio/%.200s/maps/map1/addr", e->d_name);
        if (read_ul(p, map1_addr))
            continue;
        snprintf(p, sizeof p, "/sys/class/uio/%.200s/maps/map1/size", e->d_name);
        if (read_ul(p, map1_size))
            continue;
        snprintf(dev, n, "/dev/%.200s", e->d_name);
        closedir(d);
        return 0;
    }
    closedir(d);
    return -1;
}

static int hardware_busy(const struct sw_priv *p)
{
    uint32_t sort = rd(p, SGPU_R_SORT_CTRL);
    uint32_t xf = rd(p, SGPU_R_XF_CTRL);
    return (rd(p, R_STATUS) & 2u) || (sort & (SGPU_SORT_BUSY | SGPU_SORT_PENDING)) || (xf & SGPU_XF_CTRL_BUSY);
}

/* CTRL of a running program; the write-back mode is a bit of it */
static void wr_ctrl(struct sw_priv *p, uint32_t extra)
{
    wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST | (p->wb.pol.on ? SGPU_CTRL_WRITE_BACK : 0u) | extra);
}

static void restore(struct sw_priv *p)
{
    if (p->wb.allowed)   /* in each case: the display controller gets its own frame buffer back */
        wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST);
    wr(p, R_IRQ_ENABLE, 0);
    /* A timed-out job may still submit. Keep its walker alive until a
     * later opener can confirm that no buffer is pending. */
    if (!hardware_busy(p))
        wr(p, R_CTRL, p->ctrl0 & ~CTRL_LIST);
}

static void on_signal(int s)
{
    if (sig_priv)
        restore(sig_priv);
    signal(s, SIG_DFL);
    raise(s);
}

/* the growth of a counter that CTRL.clear sets to 0 */
static uint32_t wb_delta(uint32_t now, uint32_t *last)
{
    uint32_t d = now >= *last ? now - *last : now;
    *last = now;
    return d;
}

static void wb_base(struct sw_priv *p)
{
    wr(p, SGPU_R_WB_BASE, (uint32_t)p->wb.base | wb_strip_bits(&p->wb.strips));
    if (p->wb.strips.n > p->wb.strips_max)
        p->wb.strips_max = p->wb.strips.n;
    if (getenv("SGPU_VERBOSE"))
        fprintf(stderr, "sgpuGL sw: %.3f s: %u strips\n", now_s() - p->t0, p->wb.strips.n);
}

static void wb_switch(struct sw_priv *p, int on, const char *why)
{
    double t = now_s();
    p->wb.pol.on = on;
    if (on) {
        p->wb.t_on = t;
        p->wb.strips.wait = 4u;
        p->wb.changes++;
        p->wb.flips = SGPU_WB_FLIPS(rd(p, SGPU_R_WB_STAT));
    } else {
        p->wb.t_total += t - p->wb.t_on;
    }
    p->wb.aborts = rd(p, R_FILL_ABORT);
    wr_ctrl(p, 0);
    if (getenv("SGPU_VERBOSE"))
        fprintf(stderr, "sgpuGL sw: %.3f s: %s (%s)\n", t - p->t0, on ? "write-back" : "direct mode", why);
}

/* before the list of a frame: the mode of the next frames */
static void wb_frame(struct sw_priv *p, int opaque)
{
    double t = now_s();
    uint32_t drops = p->wb.drops_c + wb_delta(rd(p, R_WALK_DROP), &p->wb.drops);
    uint32_t aborts = p->wb.aborts_c + wb_delta(rd(p, R_FILL_ABORT), &p->wb.aborts);
    p->wb.drops_c = p->wb.aborts_c = 0;
    if (p->wb.pol.on) {
        uint32_t s = rd(p, SGPU_R_WB_STAT);
        p->wb.pictures += (SGPU_WB_FLIPS(s) - p->wb.flips) & 63u;
        p->wb.flips = SGPU_WB_FLIPS(s);
        if (!opaque) {
            wb_switch(p, 0, "the frame does not cover the screen");
        } else if (t - p->wb.t_on > 1. && !(s & SGPU_WB_SCAN)) {
            wb_switch(p, 0, "no display controller");
            p->wb.allowed = 0;
            fprintf(stderr, "sgpuGL sw: the display controller does not take the pictures: direct mode\n");
        } else if (wb_strips_frame(&p->wb.strips, drops, t)) {
            wb_base(p);
        }
        return;
    }
    if (!opaque) {
        p->wb.pol.score = 0;
        return;
    }
    uint32_t late = aborts + drops;
    if (p->wb.always || wb_policy_frame(&p->wb.pol, late, t))
        wb_switch(p, 1, p->wb.always ? "SGPU_WRITEBACK=2" : "late lines");
}

/* late: WB_LINE before CTRL.clear */
static void wb_second(struct sw_priv *p, uint32_t late, uint32_t active)
{
    p->wb.aborts_c += wb_delta(p->sec.fill_abort, &p->wb.aborts);
    p->wb.drops_c += wb_delta(p->sec.walk_drop, &p->wb.drops);
    p->wb.aborts = p->wb.drops = 0;   /* CTRL.clear */
    uint32_t h = rd(p, R_H_TOTAL), f = rd(p, R_FRAME_CLOCKS), n = rd(p, R_FRAME_COUNT);
    double t = now_s(), dt = t - p->wb_t;
    uint32_t dn = n - p->wb_n;
    p->wb_t = t, p->wb_n = n;
    if (!h || !f || !dn || dt < .5)
        return;
    /* the clocks between two lines, 3 % less as a margin */
    double line_clocks = .97 * WB_CORE_HZ * dt / dn * h / f;
    const int known = p->wb.line != 0;
    p->wb.line = line_clocks < 8191. ? (uint32_t)line_clocks : 8191u;
    wr(p, SGPU_R_WB_LINE, p->wb.line);
    if (!known || !p->wb.pol.on || t - p->wb.t_on < 1.)
        return;
    if (wb_strips_second(&p->wb.strips, active, p->caps >> 16, t))
        wb_base(p);
    if (p->wb.strips.n > 1u)
        return;                     /* more objects than the direct mode can have */
    /* lost objects count too: the direct mode loses them in the same way */
    if (!p->wb.always && wb_policy_second(&p->wb.pol, late | p->sec.walk_drop, t))
        wb_switch(p, 0, "no late lines");
}

/* the conditions of the mode except those of a frame; used: bytes of the list window that have another user */
static void wb_init(struct sw_priv *p, size_t used)
{
    const char *e = getenv("SGPU_WRITEBACK");
    const char *why = NULL;
    if (!(rd(p, SGPU_R_CAPS3) & SGPU_CAPS3_WRITE_BACK)) {
        /* a bitstream without the option: no access to its registers */
        if (e && e[0] > '0')
            fprintf(stderr, "sgpuGL sw: write-back off: the bitstream does not have it (G_WRITE_BACK)\n");
        return;
    }
    p->wb.base = wb_place(p->m1_addr, p->m1_size, used);
    if (e && e[0] == '0')
        why = "SGPU_WRITEBACK=0";
    else if (!p->wb.base)
        why = "no room for the pictures in the list window";
    else if ((uint64_t)p->W * p->H * 4u > WB_PICTURE || p->W % 32u)
        why = "video mode not supported";
    else if (!wb_display_ok(p->W, p->H))
        why = "the frame buffer of the display does not have 32 bits for each pixel in the size of the mode";
    if (why) {
        fprintf(stderr, "sgpuGL sw: write-back off: %s\n", why);
        return;
    }
    p->wb.allowed = 1;
    p->wb.always = e && e[0] == '2';
    p->wb.pol.need = 2;
    p->wb.strips.n = 1, p->wb.strips.w = p->W;
    wb_base(p);
    wb_guard(p->regs, CTRL_LIST, CTRL_OVERLAY | CTRL_LIST, p->ctrl0 & ~(CTRL_LIST | SGPU_CTRL_WRITE_BACK));
    fprintf(stderr, "sgpuGL sw: write-back %s, pictures at 0x%08llx\n", p->wb.always ? "on" : "at overload",
            (unsigned long long)(p->wb.base + WB_PICTURE));
}

/* test: waits until the picture of the active list is on the display (no other list waits for its swap) */
static void wb_settle(struct sw_priv *p)
{
    double t0 = now_s(), t1 = t0;
    uint32_t s, last = rd(p, SGPU_R_WB_STAT);
    while (now_s() - t0 < 2. && now_s() - t1 < .3) {
        usleep(2000);
        s = rd(p, SGPU_R_WB_STAT);
        if (((s ^ last) & ~SGPU_WB_BUSY) || (s & (SGPU_WB_READY | SGPU_WB_BUSY)))
            t1 = now_s();
        last = s;
    }
}

static void add_second(struct sw_priv *p)
{
    struct sgpu_frame_stats *s = &p->sec;
    uint32_t miss = rd(p, R_LINE_MISS);
    s->line_miss = miss - p->miss_s;
    p->miss_s = miss;
    s->fill_abort = rd(p, R_FILL_ABORT);
    s->fill_max_clocks = rd(p, R_FILL_MAX);
    s->walk_drop = rd(p, R_WALK_DROP);
    s->walk_active_max = rd(p, R_WALK_AMAX);
    s->list_unsup = rd(p, R_LIST_UNSUP);
    s->tri_drop = rd(p, R_TRI_DROP);
    s->sort_drop = p->hw_sort ? rd(p, SGPU_R_SORT_DROP) : 0;
    p->abort_t += s->fill_abort, p->drop_t += s->walk_drop, p->unsup_t += s->list_unsup;
    p->tri_drop_t += s->tri_drop, p->sort_drop_t += s->sort_drop;
    p->amax_t = s->walk_active_max > p->amax_t ? s->walk_active_max : p->amax_t;
    p->fmax_t = s->fill_max_clocks > p->fmax_t ? s->fill_max_clocks : p->fmax_t;
    if (p->port)
        p->port_bad |= rd(p, SGPU_R_SORT_CTRL) & (SGPU_SORT_REF_ANY | SGPU_SORT_LOST);   /* the clear takes them away */
    const uint32_t late = p->wb.allowed ? rd(p, SGPU_R_WB_LINE) >> 16 : 0;
    p->late_t += late;
    wr_ctrl(p, CTRL_CLEAR);
    if (p->wb.allowed)
        wb_second(p, late, s->walk_active_max);
}

static int wait_idle(struct sw_priv *p)
{
    double deadline = now_s() + p->t_wait;
    do {
        if (!hardware_busy(p))
            return 0;
        usleep(1000);
    } while (now_s() < deadline);
    return -1;
}

/* The size of a list buffer (S0, S1 and U, in this order at the start of map 1). SGPU_LIST_MIB (a power of 2, 1 to
 * 128) sets it; else the largest of 32, 16, 8 and 4 MiB for which map 1 has the three buffers, the job region and
 * REC_KEEP bytes of vertex records. The window of 32 MiB (the device tree before N4) thus keeps 4 MiB (262144
 * units, as before), the window of 80 MiB (the device tree of N4) 16 MiB (1048576 units), and 116 MiB or more (now: 160 MiB) 32 MiB. The
 * sort takes up to 2^24 - 1 units (SORT_LEN 23:0) in each bitstream with G_HW_SORT, and the list fetcher has no
 * limit (LIST_MAX 0): the buffer size needs no CAPS bit. */
/* With port (four buffers and three job regions): 24 MiB, a window without room for them has no port mode. */
#define PORT_BUF  ((size_t)24u << 20)
#define PORT_WIN  (4u * PORT_BUF + 3u * XF_BYTES + REC_KEEP)
static size_t list_buf_bytes(unsigned long m1_size, int port)
{
    const char *e = getenv("SGPU_LIST_MIB");
    if (e && *e) {
        unsigned long v = strtoul(e, NULL, 0);
        if (v >= 1 && v <= 128 && !(v & (v - 1)))
            return (size_t)v << 20;
        fprintf(stderr, "sgpuGL: SGPU_LIST_MIB=%s ignored (a power of 2, 1 to 128)\n", e);
    }
    if (port && m1_size >= PORT_WIN)
        return PORT_BUF;
    size_t b = 32u << 20;
    while (b > (4u << 20) && m1_size < 3u * b + XF_BYTES + REC_KEEP)
        b /= 2u;
    return b;
}

static int inactive_buffer(const struct sw_priv *p)
{
    return rd(p, R_LIST_ACTIVE) == (uint32_t)p->m1_addr;
}

static int wait_swap(struct sw_priv *p, uint32_t before, uint32_t addr);

static int sw_init(struct sgl_backend *b, unsigned *w, unsigned *h, uint32_t *caps)
{
    struct sw_priv *p = calloc(1, sizeof *p);
    char dev[280];
    if (!p)
        return -1;
    p->fd = -1;
    p->be = b;
    b->xf_survive = SGL_XF_SURVIVE_PRIOR;
    if (find_uio(dev, sizeof dev, &p->m1_addr, &p->m1_size)) {
        fprintf(stderr, "sgpuGL: no UIO device \"sgpu\" with map 1\n");
        goto fail;
    }
    p->fd = open(dev, O_RDWR | O_SYNC);
    if (p->fd < 0) {
        perror(dev);
        goto fail;
    }
    if (flock(p->fd, LOCK_EX | LOCK_NB)) {
        perror("sgpuGL: UIO already in use");
        goto fail;
    }
    long pg = sysconf(_SC_PAGESIZE);
    p->regs = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_SHARED, p->fd, 0);
    p->mem = mmap(NULL, p->m1_size, PROT_READ | PROT_WRITE, MAP_SHARED, p->fd, 1 * pg);
    if (p->regs == MAP_FAILED || p->mem == MAP_FAILED) {
        perror("sgpuGL: mmap");
        goto fail;
    }
    if (rd(p, R_ID) != 0x53475055) {
        fprintf(stderr, "sgpuGL: ID %08x is not SGPU\n", rd(p, R_ID));
        goto fail;
    }
    uint32_t version = rd(p, R_VERSION);
    if (version != 0x00050000u && version != 0x00060000u) {
        fprintf(stderr, "sgpuGL: unsupported SGPU register ABI %08x\n", version);
        goto fail;
    }
    p->caps = rd(p, R_CAPS) & ~(SGPU_CAPS_HW_POLY | SGPU_CAPS_POLY_Z);
    uint32_t implemented_caps = p->caps;
    const char *mask = getenv("SGPU_CAPS");
    if (mask && *mask)
        p->caps &= (uint32_t)strtoul(mask, NULL, 0) | 0xFFFF0F00u;
    if (!(p->caps & SGPU_CAPS_HW_SETUP))
        p->caps &= ~(SGPU_CAPS_TRI_ZG | SGPU_CAPS_HW_INDEX | SGPU_CAPS_HW_XFORM);
    if (!(p->caps & SGPU_CAPS_HW_INDEX))
        p->caps &= ~SGPU_CAPS_HW_XFORM;
    uint32_t caps2 = implemented_caps & (SGPU_CAPS_HW_XFORM | SGPU_CAPS_ZBUFFER) ? rd(p, SGPU_R_CAPS2) : 0;
    {
        /* SGPU_XF_PORT=0: a job waits for the sort of the frame before, as without G_XF_PORT; also with a list size of
         * SGPU_LIST_MIB, one job region (SGPU_XF_JOBS=1) and without the early start */
        const char *pe = getenv("SGPU_XF_PORT"), *lm = getenv("SGPU_LIST_MIB"), *jb = getenv("SGPU_XF_JOBS");
        const char *ea = getenv("SGPU_EARLY"), *xf = getenv("SGPU_XF"), *so = getenv("SGPU_HWSORT");
        p->port = (implemented_caps & SGPU_CAPS_HW_XFORM) && (p->caps & SGPU_CAPS_HW_XFORM) && (p->caps & SGPU_CAPS_HW_SORT) &&
                  (rd(p, SGPU_R_CAPS3) & SGPU_CAPS3_XF_PORT) && !(pe && pe[0] == '0') && !(lm && *lm) && !(jb && jb[0] == '1') &&
                  !(ea && ea[0] == '0') && !(xf && xf[0] == '0') && !(so && so[0] == '0') && p->m1_size >= PORT_WIN;
    }
    p->buf_bytes = list_buf_bytes(p->m1_size, p->port);
    p->nbuf = p->port ? 4u : 3u;
    p->buf_units = p->buf_bytes / sizeof(struct sgpu_entry);
    b->list_units = p->buf_units;
    p->t_wait = p->buf_bytes > (4u << 20) ? .2 * (double)(p->buf_bytes / (4u << 20)) : .2;
    const char *hs = getenv("SGPU_HWSORT");
    p->hw_sort = (p->caps & SGPU_CAPS_HW_SORT) && !(hs && hs[0] == '0') && p->m1_size >= 3u * p->buf_bytes;
    if (!p->hw_sort)
        p->caps &= ~(SGPU_CAPS_HW_SORT | SGPU_CAPS_HW_INDEX | SGPU_CAPS_HW_XFORM);
    if (p->m1_size < (p->hw_sort ? 3u : 2u) * p->buf_bytes ||
        (p->m1_addr & 63u) || p->m1_addr > UINT32_MAX || p->m1_size > UINT32_MAX ||
        (uint64_t)p->m1_addr + p->m1_size > (UINT64_C(1) << 32)) {
        fprintf(stderr, "sgpuGL: invalid 32-bit list DMA window at %#lx (%lu bytes)\n", p->m1_addr, p->m1_size);
        goto fail;
    }
    /* list writes through /dev/mem (write-combined, about 5 times faster than the UIO mapping) if both
     * mappings show the same memory. */
    p->lmem = p->mem;
    {
        int fdm = open("/dev/mem", O_RDWR | O_SYNC);
        const char *xe = getenv("SGPU_XF");
        p->xf = caps2 && p->hw_sort && (p->caps & (SGPU_CAPS_ZBUFFER | SGPU_CAPS_GOURAUD)) ==
                              (SGPU_CAPS_ZBUFFER | SGPU_CAPS_GOURAUD) &&
                (p->caps & (SGPU_CAPS_HW_XFORM | SGPU_CAPS_HW_INDEX)) ==
                                  (SGPU_CAPS_HW_XFORM | SGPU_CAPS_HW_INDEX) &&
                !(xe && xe[0] == '0') && p->m1_size >= p->nbuf * p->buf_bytes + XF_BYTES;
        /* The second job region takes memory from the vertex records: only with room for REC_KEEP bytes after it.
         * SGPU_XF_JOBS=1: one region (test). */
        const char *je = getenv("SGPU_XF_JOBS");
        p->port &= p->xf;
        p->njob = p->port ? 3u : p->xf && !(je && je[0] == '1') &&
                  p->m1_size >= 3u * p->buf_bytes + 2u * XF_BYTES + REC_KEEP ? 2u : 1u;
        /* Probe an unused word past the list and job regions, never a word
         * that the old active list or an in-flight job could still read. */
        size_t probe = p->nbuf * p->buf_bytes + p->njob * XF_BYTES;
        size_t check_len = p->m1_size >= probe + sizeof(uint32_t) ? p->m1_size : probe + sizeof(uint32_t);
        p->lmem_len = check_len;
        uint8_t *m = fdm < 0 || p->m1_size < check_len ? MAP_FAILED :
            mmap(NULL, check_len, PROT_READ | PROT_WRITE, MAP_SHARED, fdm, (off_t)p->m1_addr);
        if (fdm >= 0)
            close(fdm);
        if (m != MAP_FAILED) {
            volatile uint32_t *pw = (volatile uint32_t *)(m + probe), *pu = (volatile uint32_t *)(p->mem + probe);
            uint32_t old = *pu, v = old ^ 0xC1A50000u, ok;
            *pw = v;
            __sync_synchronize();
            ok = *pu == v;
            *pw = old;
            __sync_synchronize();
            ok &= *pu == old;
            if (ok)
                p->lmem = m;
            else
                munmap(m, check_len);
        }
    }
    if (!p->xf)
        p->caps &= ~SGPU_CAPS_HW_XFORM;
    p->draw_caps = p->caps | SGPU_CAPS_ZBUFFER | SGPU_CAPS_GOURAUD;
    uint32_t vs = rd(p, R_VIDEO_SIZE);
    p->W = vs & 0x1FFF;
    p->H = (vs >> 16) & 0x1FFF;
    if (!p->W || !p->H) {
        fprintf(stderr, "sgpuGL: no active video timing\n");
        goto fail;
    }
    p->tmp = malloc(p->buf_bytes);
    if (!p->tmp)
        goto fail;
    p->ctrl0 = rd(p, R_CTRL) & ~SGPU_CTRL_WRITE_BACK;
    /* a program before this one can leave an open list swap with the list mode off: the swap then never ends */
    if (!(p->ctrl0 & CTRL_LIST) && (rd(p, R_STATUS) & 2u))
        wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST);
    if (wait_idle(p)) {
        fprintf(stderr, "sgpuGL: the hardware does not become idle\n");
        wr(p, R_CTRL, p->ctrl0);
        goto fail;
    }
    const char *cf = getenv("SGPU_CRC_FRAME");
    p->crc_frame = cf ? strtol(cf, NULL, 0) : -1;
    wr(p, R_LIST_MAX, 0);
    wr(p, R_IRQ_STATUS, 3);
    wr(p, R_IRQ_ENABLE, 2);   /* swap */
    wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST | CTRL_CLEAR);
    p->buf = inactive_buffer(p);
    /* an empty list first: the list of the program before (its last list is still active) is not shown, and its
     * load is not in the counters of the first second */
    {
        struct sgpu_entry *e = (struct sgpu_entry *)(void *)(p->lmem + p->buf * p->buf_bytes);
        e[0] = sgpu_end();
        __sync_synchronize();
#if defined(__arm__) || defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        uint32_t addr = (uint32_t)(p->m1_addr + p->buf * p->buf_bytes);
        uint32_t before = rd(p, R_SWAP_COUNT);
        wr(p, R_LIST_NEXT, addr);
        wr(p, R_COMMIT, 1);
        if (wait_swap(p, before, addr)) {
            restore(p);
            goto fail;
        }
        wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST | CTRL_CLEAR);
    }
    p->miss0 = p->miss_s = rd(p, R_LINE_MISS);
    p->sw0 = rd(p, R_SWAP_COUNT);
    p->fr0 = rd(p, R_FRAME_COUNT);
    p->t0 = p->t_sec = now_s();
    sig_priv = p;
    {
        struct sigaction sa;
        int sigs[2] = { SIGINT, SIGTERM };
        for (int i = 0; i < 2; i++)
            if (sigaction(sigs[i], NULL, &sa) == 0 && sa.sa_handler == SIG_DFL)
                signal(sigs[i], on_signal);
    }
    fprintf(stderr, "sgpuGL sw: %s, %ux%u, CAPS %08x, lists at 0x%08lx through %s, %s sort, list buffers of %zu MiB "
                    "(%zu units)\n", dev, p->W, p->H, p->caps, p->m1_addr,
            p->lmem != p->mem ? "/dev/mem (write-combined)" : "UIO map 1", p->hw_sort ? "hardware" : "CPU",
            p->buf_bytes >> 20, p->buf_units - 1u);
    b->priv = p;
    b->caps2 = p->xf ? caps2 : 0u;
    b->zfunc = (caps2 & SGPU_CAPS2_ZFUNC) && (p->caps & SGPU_CAPS_ZBUFFER);
    b->raster_caps2 = b->zfunc ? caps2 : 0;
    b->raster_caps3 = rd(p, SGPU_R_CAPS3);
    if (b->raster_caps3 & (SGPU_CAPS3_LATE_LIMIT | SGPU_CAPS3_LINE_SKIP)) {
        /* the active objects of a line while the line walker is late (SGPU_WALK_LIMIT=0: no limit); the jump to the
         * next line when the active list is full (SGPU_LINE_SKIP=0: off) or when a late line waits for the list
         * (SGPU_LATE_SKIP=0: off). A bit without its option reads 0. */
        const char *ll = getenv("SGPU_WALK_LIMIT"), *sk = getenv("SGPU_LINE_SKIP"), *ls = getenv("SGPU_LATE_SKIP");
        wr(p, SGPU_R_WALK_LIMIT, (ll ? (uint32_t)strtoul(ll, NULL, 0) & 0xFFFFu : LATE_LIMIT) |
                                     (sk && sk[0] == '0' ? 0u : SGPU_WALK_LINE_SKIP) |
                                     (ls && ls[0] == '0' ? 0u : SGPU_WALK_LATE_SKIP));
    }
    {
        const char *ov = getenv("SGPU_ASYNC");
        b->overlap = !(ov && ov[0] == '0');
        const char *ea = getenv("SGPU_EARLY");
        p->early = !(ea && ea[0] == '0');
    }
    {
        /* the rest of the list window after the job regions: vertex records that stay (SGPU_XF_CACHE=0: none) */
        size_t used = p->nbuf * p->buf_bytes + p->njob * XF_BYTES;
        wb_init(p, p->xf ? used + REC_KEEP : used);
        const char *rc = getenv("SGPU_XF_CACHE");
        if (p->xf && p->m1_size >= used + (1u << 20) && !(rc && rc[0] == '0')) {
            b->rec_mem = p->lmem + used;
            b->rec_bus = (uint32_t)(p->m1_addr + used);
            b->rec_size = (p->wb.allowed ? (size_t)(p->wb.base + WB_PICTURE - p->m1_addr) : p->m1_size) - used;
            const char *rb = getenv("SGPU_XF_CACHE_BYTES");   /* test: a small ring (wrap and reuse) */
            if (rb && strtoul(rb, NULL, 0) < b->rec_size)
                b->rec_size = strtoul(rb, NULL, 0);
        }
    }
    {
        const char *xc = getenv("SGPU_XF_COMPARE");
        p->xf_compare = xc && xc[0] == '1';
    }
    if (p->xf)
        fprintf(stderr, "sgpuGL sw: transform and light unit, CAPS2 %08x, %u job region%s at 0x%08lx%s%s\n", b->caps2,
                p->njob, p->njob > 1u ? "s" : "", p->m1_addr + p->nbuf * p->buf_bytes, p->port ? ", own port: a job runs beside a sort" : "",
                p->xf_compare ? ", compare with the software path" : "");
    if (p->draw_caps != p->caps)
        fprintf(stderr, "sgpuGL: missing Z or Gouraud will be rasterized into scanline runs on the CPU\n");
    *w = p->W, *h = p->H, *caps = p->draw_caps;
    return 0;
fail:
    if (p->lmem && p->lmem != p->mem)
        munmap(p->lmem, p->lmem_len);
    if (p->mem && p->mem != MAP_FAILED)
        munmap(p->mem, p->m1_size);
    if (p->regs && p->regs != MAP_FAILED)
        munmap((void *)p->regs, 0x10000);
    if (p->fd >= 0)
        close(p->fd);
    free(p->tmp);
    free(p);
    return -1;
}

/* The sort of this frame has ended and refused the list (longer than SORT_LEN): nothing was committed, no swap comes.
 * SORT_REFUSED stays until the next sort starts, thus it counts only if the unit and the sort are idle (twice: the
 * chain from the unit to the sort needs some clocks). */
static int sort_refused(const struct sw_priv *p)
{
    for (int i = 0; i < 2; i++) {
        if (rd(p, SGPU_R_XF_CTRL) & SGPU_XF_CTRL_BUSY)
            return 0;
        if ((rd(p, SGPU_R_SORT_CTRL) & (SGPU_SORT_BUSY | SGPU_SORT_PENDING | SGPU_SORT_REFUSED)) != SGPU_SORT_REFUSED)
            return 0;
        if (!i)
            usleep(300);
    }
    return 1;
}

/* ---------------------------------------------------- the clip cases of a job (G_XF_CLIPLIST) -- */

/* The job is held (XF_CTRL bit 2): the CPU clips the cases of the clip list, puts their entries into the output list at
 * their places and starts the list sort. Without room in the list, or with an error, their triangles are lost. */
static void clip_service(struct sw_priv *p)
{
    const uint32_t clips = rd(p, SGPU_R_XF_CLIP_UNITS), units = rd(p, SGPU_R_XF_UNITS);
    struct sgpu_entry *list = (struct sgpu_entry *)(void *)(p->lmem + (p->clip.u - (uint32_t)p->m1_addr)) + p->clip.cpu;
    const size_t cap = p->buf_units - 1u - p->clip.cpu;
    struct sgpu_xf_mem m = { p->lmem, (uint32_t)p->m1_addr, (uint32_t)p->m1_size, 0 };
    size_t nu = (size_t)-1;
    uint32_t *rec = NULL;
    __sync_synchronize();
    p->xf_clips += clips;
    if (clips <= p->clip.len) {
        if ((rec = malloc((size_t)clips * 16u + 16u))) {
            memcpy(rec, p->lmem + (p->clip.addr - (uint32_t)p->m1_addr), (size_t)clips * 16u);
            nu = sgl_xf_clip_insert(&p->clip.hw, &m, 1, rec, clips, list, units, cap);
        }
    } else {
        /* more cases than the clip list has (the driver makes it as long as the job has clip triangles) */
        const size_t from = 2u * p->buf_bytes;
        nu = sgl_xf_clip_again(&p->clip.hw, p->lmem + from, (uint32_t)(p->m1_addr + from), p->m1_size - from, p->clip.job,
                               p->clip.out, p->clip.out_len, clips, units, list, cap);
    }
    free(rec);
    if (nu == (size_t)-1) {
        if (!p->xf_clip_lost++)
            fprintf(stderr, "sgpuGL: the clip cases of a frame (%u) are lost\n", clips);
        nu = units;
    }
    list[nu] = sgpu_end();
    __sync_synchronize();
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    uint32_t u = p->clip.u;
    sgpu_sort_start(p->regs, u, p->clip.dst, u, (uint32_t)(p->buf_units - 1));
}

/* a job with clip objects: 1: look again (the job runs, or the sort of the held job was started), 0: not armed any more */
static int clip_wait(struct sw_priv *p)
{
    uint32_t s = rd(p, SGPU_R_XF_CTRL);
    if (s & SGPU_XF_CTRL_BUSY) {
        usleep(200);
        return 1;
    }
    p->clip.armed = 0;
    if (!(s & SGPU_XF_CTRL_HOLD))
        return 0;
    clip_service(p);
    return 1;
}

/* 0: swapped; WAIT_REFUSED: the sort refused the list; -1: time out */
#define WAIT_REFUSED (-2)
static int wait_swap(struct sw_priv *p, uint32_t before, uint32_t addr)
{
    uint32_t one = 1, cnt;
    double deadline = now_s() + p->t_wait;
    do {
        /* The IRQ can be stale or missing. A bank belongs to scanout only
         * after the hardware confirms both the swap and the address. */
        if (rd(p, R_SWAP_COUNT) != before && rd(p, R_LIST_ACTIVE) == addr) {
            wr(p, R_IRQ_STATUS, 2);
            return 0;
        }
        if (p->clip.armed && clip_wait(p)) {
            if (!p->clip.armed)   /* the clip took its time */
                deadline = now_s() + p->t_wait;
            continue;
        }
        if (p->hw_sort && p->sort_live && sort_refused(p))
            return WAIT_REFUSED;
        if (write(p->fd, &one, sizeof one) != sizeof one)
            break;
        fd_set fs;
        FD_ZERO(&fs);
        FD_SET(p->fd, &fs);
        struct timeval tv = { 0, 10000 };
        if (select(p->fd + 1, &fs, NULL, NULL, &tv) > 0) {
            if (read(p->fd, &cnt, sizeof cnt) != sizeof cnt)
                break;
            wr(p, R_IRQ_STATUS, 2);
        }
    } while (now_s() < deadline);
    p->timeouts++;
    return -1;
}

/* a copy (malloc) of n units of the sorted list of the hardware in the format of sgpu_list.h, *n is then its length */
static struct sgpu_entry *hw_list(struct sw_priv *p, const void *src, size_t *n)
{
    memcpy(p->tmp, src, *n * sizeof *p->tmp);   /* src is uncached */
    size_t m = sgpu_list_unflat(NULL, p->tmp, *n);
    struct sgpu_entry *l = malloc((m + 1) * sizeof *l);
    if (l)
        *n = sgpu_list_unflat(l, p->tmp, *n);
    return l;
}

/* the CRC check of one frame: the list stays on the screen, CRC_OUT against the reference render */
/* pixels of the displayed picture in the memory that are not equal to the reference */
static unsigned wb_wrong(struct sw_priv *p, unsigned idx, const uint32_t *ref)
{
    const volatile uint32_t *m =
        (const volatile uint32_t *)(const void *)(p->lmem + (size_t)(p->wb.base - p->m1_addr) + idx * (size_t)WB_PICTURE);
    unsigned n = 0;
    for (size_t i = 0; i < (size_t)p->W * p->H; i++)
        n += ((m[i] ^ ref[i]) & 0xFFFFFFu) != 0u;
    return n;
}

static int wb_wait(struct sw_priv *p, uint32_t bit)
{
    double t = now_s();
    while (!(rd(p, SGPU_R_WB_STAT) & bit))
        if (now_s() - t > .5)
            return 0;
        else
            usleep(500);
    return 1;
}

/* The static list of crc_check in both modes. The first picture after the change to write-back has the lines of the direct
 * mode as the display gets them, the second one is a picture of the write-back mode. */
static void wb_check(struct sw_priv *p, unsigned frame, const uint32_t *ref)
{
    unsigned wrong[2] = { 0, 0 };
    int ok;
    wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST);
    ok = wb_wait(p, SGPU_WB_DIRECT);
    usleep(100000);
    wr(p, R_CTRL, CTRL_OVERLAY | CTRL_LIST | SGPU_CTRL_WRITE_BACK);
    ok = ok && wb_wait(p, SGPU_WB_SCAN);
    unsigned direct = (rd(p, SGPU_R_WB_STAT) >> 4) & 3u;
    wb_settle(p);
    uint32_t s = rd(p, SGPU_R_WB_STAT);
    unsigned idx = (s >> 4) & 3u;
    if (ok && idx != direct) {
        wrong[0] = wb_wrong(p, idx, ref);
        wrong[1] = wb_wrong(p, direct, ref);
        fprintf(stderr, "sgpuGL CRC frame %u: wrong pixels: write-back %u (%.2f %%, %u strips), direct %u (%.2f %%), "
                "WB_STAT %04x\n", frame, wrong[0], 100. * wrong[0] / ((double)p->W * p->H), p->wb.strips.n,
                wrong[1], 100. * wrong[1] / ((double)p->W * p->H), s);
    } else {
        fprintf(stderr, "sgpuGL CRC frame %u: no picture in the memory, WB_STAT %04x\n", frame, s);
    }
    wr_ctrl(p, 0);
    if (!p->wb.pol.on) {
        wb_wait(p, SGPU_WB_DIRECT);
        usleep(50000);
    }
}

static void crc_check(struct sw_priv *p, const struct sgl_frame *f, struct sgpu_frame_stats *st)
{
    if (p->wb.pol.on)
        wb_settle(p);
    uint32_t fr = rd(p, R_FRAME_COUNT), miss = rd(p, R_LINE_MISS), ab = rd(p, R_FILL_ABORT);
    double t = now_s();
    while ((uint32_t)(rd(p, R_FRAME_COUNT) - fr) < 3u && now_s() - t < 1.0)
        usleep(2000);
    uint32_t crc = rd(p, R_CRC_OUT);
    uint32_t dmiss = rd(p, R_LINE_MISS) - miss, dab = rd(p, R_FILL_ABORT) - ab;
    size_t n;
    struct sgpu_entry *hl = NULL;
    const struct sgpu_entry *list = p->tmp;
    if (p->xf_run && !p->xf_compare) {
        /* the list of the frame is only the CPU part: the reference of the sorted list of the hardware */
        n = rd(p, SGPU_R_SORT_UNITS) + 1u;
        if (n > p->buf_units)
            n = p->buf_units;
        list = hl = hw_list(p, p->lmem + (p->buf ^ 1u) * p->buf_bytes, &n);
        if (!hl)
            return;
        /* the hash of the list: equal with and without SGPU_XF_PORT=0, also for a frame that the fill unit cannot show */
        uint64_t h = UINT64_C(1469598103934665603);
        const uint32_t *w = (const uint32_t *)(const void *)list;
        for (size_t i = 0; i < 4u * n; i++)
            h = (h ^ w[i]) * UINT64_C(1099511628211);
        fprintf(stderr, "sgpuGL CRC frame %u: reference of the sorted list of the hardware (SGPU_XF_COMPARE=1: of the "
                        "software path), %zu units, hash %016llx, port mode %d\n", f->frame, n, (unsigned long long)h, p->port);
    } else {
        n = sgpu_list_build(p->tmp, p->buf_units, f->list, f->units);
    }
    uint32_t *ovl = malloc((size_t)p->W * p->H * sizeof *ovl);
    uint32_t ref = 0;
    uint32_t caps = p->draw_caps & SGPU_CAPS_ALL;
    if (p->be->raster_caps3 & SGPU_CAPS3_PACK_TRI)
        caps |= SGPU_CAPS_PACK_TRI;   /* the sorted list of the hardware has packed triangles */
    /* the state outside the list: without the table the reference draws nothing where the stencil value is tested */
    sgpu_ref_set_stencil_table(p->stab_hw_ok ? p->stab_hw : NULL, p->stab_bits);
    sgpu_ref_set_pattern(!!(p->be->raster_caps3 & SGPU_CAPS3_PATTERN));
    sgpu_ref_set_texture(p->tex, p->tex_wb, p->tex_hb);
    sgpu_ref_set_texture_a4(p->tex_a4);
    if (n && ovl && sgpu_ref_render_caps(list, n, p->W, p->H, ovl, caps) >= 0)
        ref = sgl_crc_rgb(ovl, p->W, p->H);
    if (ovl && p->wb.allowed && f->opaque)
        wb_check(p, f->frame, ovl);
    free(ovl);
    free(hl);
    st->crc_out = crc;
    fprintf(stderr, "sgpuGL CRC frame %u: CRC_OUT %08x, reference %08x: %s (LINE_MISS +%u, FILL_ABORT +%u in %u frames)\n",
            f->frame, crc, ref, crc == ref ? "PASS" : "FAIL", dmiss, dab, (unsigned)(rd(p, R_FRAME_COUNT) - fr));
}

/* after the swap of a frame with a job: the counters of the unit, compare mode */
/* the length of a sorted list for the estimate of the next frames: units of the hardware, cpu of them in front of the unit */
static void sort_units(struct sw_priv *p, uint32_t units, size_t cpu, size_t worst)
{
    if (worst && units > cpu)
        sgl_xf_fill_update(p->be, (float)(units - cpu) / (float)worst);
}

/* running: with port, the sort of the frame can still run (SORT_UNITS is then that of the frame before) */
static void xf_frame_done(struct sw_priv *p, const struct sgl_frame *f, struct sgpu_entry *dst, unsigned tris,
                          size_t cpu, size_t copied, size_t worst, int running)
{
    double tw = now_s();
    while (((rd(p, SGPU_R_SORT_CTRL) & (SGPU_SORT_BUSY | SGPU_SORT_PENDING) & (running ? SGPU_SORT_PENDING : ~0u)) ||
            (rd(p, SGPU_R_XF_CTRL) & SGPU_XF_CTRL_BUSY)) && now_s() - tw < p->t_wait)
        ;
    if (now_s() - tw >= p->t_wait)
        p->xf_timeouts++;
    uint32_t clks = rd(p, SGPU_R_XF_CLKS);
    p->xf_jobs++;
    uint32_t survivors = rd(p, SGPU_R_XF_UNITS);
    survivors -= survivors < copied ? survivors : (uint32_t)copied;   /* the units of the copy descriptors */
    p->xf_units += survivors;
    if (tris)
        sgl_xf_survive_update(p->be, (float)survivors / (float)tris);
    /* SORT_UNITS: expanded, also of a list that was refused; with G_XF_PORT of the last sort that ended. Busy before and
     * after the read: the sort of this frame runs, the value is that of the frame before */
    const int busy0 = running && (rd(p, SGPU_R_SORT_CTRL) & SGPU_SORT_BUSY);
    uint32_t units = rd(p, SGPU_R_SORT_UNITS);
    const int busy1 = running && (rd(p, SGPU_R_SORT_CTRL) & SGPU_SORT_BUSY);
    if (!busy0)
        sort_units(p, units, cpu, worst);
    else if (busy1 && p->last.valid)
        sort_units(p, units, p->last.cpu, p->last.worst);
    p->last.valid = 1, p->last.cpu = cpu, p->last.worst = worst;
    p->xf_clks += clks;
    p->xf_clks_max = clks > p->xf_clks_max ? clks : p->xf_clks_max;
    p->xf_vclks += rd(p, SGPU_R_XF_VCLKS);
    p->xf_fclks += rd(p, SGPU_R_XF_FCLKS);
    if (p->caps & SGPU_CAPS_XF_PROFILE) {
        p->xf_prof[0] += rd(p, SGPU_R_XF_V_INWAIT), p->xf_prof[1] += rd(p, SGPU_R_XF_V_CALC);
        p->xf_prof[2] += rd(p, SGPU_R_XF_V_OUTWAIT), p->xf_prof[3] += rd(p, SGPU_R_XF_V_OVERLAP);
    }
    p->xf_lost += rd(p, SGPU_R_XF_LOST);
    p->xf_err += rd(p, SGPU_R_XF_ERR);
    p->xf_idx_bad += rd(p, SGPU_R_XF_IDX_BAD);
    if (!p->xf_compare || !f)
        return;
    size_t n = rd(p, SGPU_R_SORT_UNITS) + 1u;
    if (n > p->buf_units)
        n = p->buf_units;
    struct sgpu_entry *hl = hw_list(p, dst, &n);
    int tie = f->xf && f->xf->tie;
    if (hl && sgl_xf_compare(f, hl, n, p->H, tie ? "sw (tie)" : "sw") == 0)
        p->xf_equal++;
    else if (tie)
        p->xf_ties++;
    else
        p->xf_differ++;
    free(hl);
}

/* the sort refused the list of a frame: the image before stays, the next frames use the measured length */
static void frame_refused(struct sw_priv *p)
{
    if (!p->refused++)
        fprintf(stderr, "sgpuGL: the sorted list of a frame has %u units, the buffer holds %u: the frame is not shown, "
                        "the next ones are cut\n", rd(p, SGPU_R_SORT_UNITS), (unsigned)(p->buf_units - 1u));
}

/* waits for the swap of the started frame, then the counters of its job. -1: no swap (then no more writes into
 * rec_mem, the job can still read it) */
static int complete(struct sgl_backend *b)
{
    struct sw_priv *p = b->priv;
    if (p->swap.valid && !p->pend.valid) {
        /* a released frame, no frame after it: its swap */
        p->swap.valid = 0;
        if (wait_swap(p, p->swap.before, p->swap.addr) == -1) {
            b->rec_size = 0;
            return -1;
        }
        return 0;
    }
    p->swap.valid = 0;   /* the swap of a released frame comes before the swap of the started frame */
    if (!p->pend.valid)
        return 0;
    p->pend.valid = 0;
    int w = wait_swap(p, p->pend.before, p->pend.addr);
    if (w == -1) {
        b->rec_size = 0;
        return -1;
    }
    if (w == WAIT_REFUSED)
        frame_refused(p);
    if (p->pend.job) {
        unsigned long long to = p->xf_timeouts;
        xf_frame_done(p, NULL, NULL, p->pend.tris, p->pend.cpu, p->pend.copied, p->pend.worst, 0);
        if (p->xf_timeouts != to)
            b->rec_size = 0;
    }
    if (w == 0)
        p->frames++;
    return 0;
}

static int sw_finish(struct sgl_backend *b) { return b->priv ? complete(b) : 0; }

/* Early start: the started frame went through the hardware sort, and its sort has committed the list (or refused
 * it). Its buffers (U, the job region with the vertex records of the expander) are free then, only its swap is
 * still to come: the next frame can write them and start its job before that swap. The sort of the next frame
 * waits for the swap in the hardware (hold_i of sgpu_list_sort, which also checks its destination at that time).
 * The transform unit and the sort share one AXI master, so a job never runs beside a sort.
 * With port (G_XF_PORT) each has its own one: the job of the next frame can start when the job of this frame has ended
 * and its sort has STARTED (it has taken the SORT and bank registers then, and the swap of the frame before it has come).
 * The next frame has another input list (U0, U1) and another job region; its destination is the list that the swap of
 * this frame takes off the screen, and its sort waits for that swap. A sort of the CPU (a frame without a job) does not
 * wait for the unit, so the job of this frame must have ended in each case.
 * A job with clip objects: the CPU serves its clip cases here (clip_wait) and starts its sort.
 * Not before a stencil table (written after the swap of the frame before). 1: released (the swap stays in p->swap),
 * 0: not released, -1: time out. */
static int release(struct sgl_backend *b)
{
    struct sw_priv *p = b->priv;
    if (!p->early || !p->pend.valid || !p->pend.sorted || p->stab_set)
        return 0;
    double deadline = now_s() + p->t_wait;
    /* the unit first: its chain makes the start of the sort pending in the clock after its busy */
    const uint32_t wait = p->port ? SGPU_SORT_PENDING : SGPU_SORT_BUSY | SGPU_SORT_PENDING;
    while (p->clip.armed || (rd(p, SGPU_R_XF_CTRL) & SGPU_XF_CTRL_BUSY) || (rd(p, SGPU_R_SORT_CTRL) & wait)) {
        if (p->clip.armed && !(rd(p, SGPU_R_XF_CTRL) & SGPU_XF_CTRL_BUSY)) {
            if (clip_wait(p))   /* the clip took its time */
                deadline = now_s() + p->t_wait;
            continue;
        }
        if (now_s() >= deadline) {
            p->pend.valid = 0;
            p->timeouts++;
            b->rec_size = 0;   /* the job can still read rec_mem: no more writes into it */
            return -1;
        }
        usleep(200);
    }
    /* the sort of this frame has started, thus the swap of the released frame before it has come */
    p->swap.valid = 0;
    p->pend.valid = 0;
    int refused = (rd(p, SGPU_R_SORT_CTRL) & SGPU_SORT_REFUSED) != 0;
    if (p->port && !refused &&
        ((rd(p, SGPU_R_SORT_CTRL) | p->port_bad) & (SGPU_SORT_REF_ANY | SGPU_SORT_LOST))) {
        /* the sort of a frame before was refused while the one of this frame waited: no swap came for it, and the
         * destinations are not in turn any more. Without the port mode from now on: complete, then the free buffer */
        refused = 1;
    }
    if (p->port && refused) {
        p->port = 0;
        fprintf(stderr, "sgpuGL sw: a sort was refused: a job waits for the sort before it from now on\n");
        wait_idle(p);
    }
    if (p->pend.job) {
        unsigned long long to = p->xf_timeouts;
        xf_frame_done(p, NULL, NULL, p->pend.tris, p->pend.cpu, p->pend.copied, p->pend.worst, p->port);
        if (p->xf_timeouts != to)
            b->rec_size = 0;
    }
    if (refused) {
        frame_refused(p);
        return 0;   /* no swap comes: the next frame takes the inactive buffer as before */
    }
    p->frames++;
    p->swap.valid = 1;
    p->swap.before = p->pend.before;
    p->swap.addr = p->pend.addr;
    return 1;
}

static int sw_submit(struct sgl_backend *b, const struct sgl_frame *f, struct sgpu_frame_stats *st)
{
    struct sw_priv *p = b->priv;
    if (f->xf && f->xf->dropped)
        p->cut_frames++, p->cut_draws += f->xf->dropped;
    /* With two job regions the region of this frame is free: the hardware reads that of the frame before. The job goes
     * into it now, the unit and the sort can still work. */
    const size_t job_off = p->nbuf * p->buf_bytes + p->job * XF_BYTES;
    const size_t u_off = (2u + p->ub) * p->buf_bytes;   /* the input list of this frame (with port: U0 and U1 in turn) */
    uint32_t job_addr = 0, bank_addr = 0;
    int placed = p->njob > 1u && sgl_xf_has_job(f->xf);
    double t_place = now_s();
    const uint32_t list_addr = (uint32_t)(p->m1_addr + u_off);
    if (placed && sgl_xf_place(f->xf, f, list_addr, p->buf_units - 1u, p->lmem + job_off, (uint32_t)(p->m1_addr + job_off),
                               XF_BYTES, &job_addr, &bank_addr)) {
        st->sort_drop++;
        return -1;
    }
    t_place = now_s() - t_place;
    /* the frame before must be on the screen: its buffers (job, unit list, the list buffer of two frames ago) are
     * free then. A failure of it is the failure of this call. */
    const int rel = release(b);
    if (rel < 0 || (!rel && complete(b)))
        return -1;
    if (p->stab_set) {
        /* after the swap of the frame before (its list keeps its table), before the commit of this list */
        wr(p, SGPU_R_STENCIL_IDX, 0);
        for (unsigned k = 0; k < 16; k++) {
            wr(p, SGPU_R_STENCIL_LO, p->stab[2 * k]);
            wr(p, SGPU_R_STENCIL_HI, p->stab[2 * k + 1]);
        }
        memcpy(p->stab_hw, p->stab, sizeof p->stab_hw);
        p->stab_hw_ok = 1;
        p->stab_set = 0;
    }
    if (p->wb.allowed)
        wb_frame(p, f->opaque);
    static int verbose = -1;
    if (verbose < 0)
        verbose = getenv("SGPU_VERBOSE") != NULL;
    if (verbose && f->xf)
        sgl_xf_report(f, "sw");   /* the draw calls of the unit and the reasons of the fall backs */
    double a = now_s();
    if (p->swap.valid)
        p->buf = p->swap.addr == (uint32_t)p->m1_addr;   /* the buffer that the swap takes off the screen */
    else if (wait_idle(p))
        return -1;
    else
        p->buf = inactive_buffer(p);
    struct sgpu_entry *dst = (struct sgpu_entry *)(void *)(p->lmem + p->buf * p->buf_bytes);
    uint32_t dst_addr = (uint32_t)(p->m1_addr + p->buf * p->buf_bytes);
    struct sgl_frame cut;
    /* the input list holds the CPU part and, behind it, one ITRI unit for each triangle of the unit that survives */
    size_t room = p->buf_units - 1u;
    if (p->xf && sgl_xf_has_job(f->xf)) {
        size_t itri = b->xf_fill > 0.f ? (size_t)((float)f->xf->xworst * b->xf_fill) + 16u
                                       : (size_t)((float)f->xf->tris * (b->xf_survive * 1.25f + .02f)) + 16u;
        room = itri < room ? room - itri : 0;
    }
    if (f->units - (f->xf ? f->xf->excl_units : 0u) > room && !(f->xf && f->xf->nexcl)) {
        /* the list of the CPU part is longer than the room: cut it after the last whole entry that fits and show
         * the frame (incomplete) instead of refusing it; it counts in SORT_DROP */
        size_t keep = 0;
        while (keep < f->units && keep + sgpu_units(&f->list[keep]) <= room)
            keep += sgpu_units(&f->list[keep]);
        fprintf(stderr, "sgpuGL: frame %u: the list of the CPU part has %zu units, the room is %zu: cut after %zu units\n",
                f->frame, f->units, room, keep);
        st->sort_drop++;
        cut = *f;
        cut.units = keep;
        f = &cut;
        if (placed && f->xf->nseg)
            placed = 0;   /* the copy descriptors are of the whole list: the job again */
    }
    int job = p->xf && sgl_xf_has_job(f->xf);
    if (job && !sgl_xf_fits(f, p->buf_units)) {
        /* the worst case: every triangle of the unit survives and expands to 3 to 7 units */
        fprintf(stderr, "sgpuGL: frame %u refused: CPU part %zu units + worst case of the transform unit %zu units "
                        "does not fit the list buffer (%u units)\n", f->frame, f->units, f->xf->xunits,
                (unsigned)p->buf_units);
        st->sort_drop++;
        return -1;
    }
    size_t cpu = 0, copied = 0;   /* the CPU part in front of the output of the unit, in copy descriptors */
    uint32_t software_flags = (p->caps & SGPU_CAPS_ZBUFFER ? 0u : SGPU_F_Z) |
                              (p->caps & SGPU_CAPS_GOURAUD ? 0u : SGPU_F_G);
    int rasterize = 0;
    if (software_flags) {
        for (size_t i = 0; i < f->units; i += sgpu_units(&f->list[i])) {
            unsigned op = sgpu_op(&f->list[i]);
            if ((op == SGPU_OP_TRI || op == SGPU_OP_TRAP) && (sgpu_flags(&f->list[i]) & software_flags)) {
                rasterize = 1;
                break;
            }
        }
    }
    if (p->swap.valid && (rasterize || !p->hw_sort)) {
        /* the list goes into dst without the sort: after the swap of the released frame */
        if (complete(b))
            return -1;
    }
    if (rasterize) {
        size_t n = sgpu_list_build(p->tmp, p->buf_units, f->list, f->units);
        if (!n || !sgpu_ref_scanline_list(p->tmp, n, p->W, p->H, p->draw_caps, dst, p->buf_units)) {
            fprintf(stderr, "sgpuGL: software scanline list does not fit\n");
            return -1;
        }
        st->fallback++;
    } else if (p->hw_sort) {
        struct sgpu_entry *u = (struct sgpu_entry *)(void *)(p->lmem + u_off);
        if (job) {
            if (!placed && sgl_xf_place(f->xf, f, list_addr, p->buf_units - 1u, p->lmem + job_off,
                                        (uint32_t)(p->m1_addr + job_off), XF_BYTES, &job_addr, &bank_addr)) {
                st->sort_drop++;
                return -1;
            }
            cpu = sgl_xf_cpu_part(f, u);
            copied = f->xf->copied;
        } else {
            memcpy(u, f->list, f->units * sizeof *u);
            u[f->units] = sgpu_end();
        }
    } else {
        size_t n = sgpu_list_build(p->tmp, p->buf_units, f->list, f->units);
        if (!n) {
            p->tmp[0] = sgpu_end();
            n = 1;
        }
        memcpy(dst, p->tmp, n * sizeof *dst);
    }
    __sync_synchronize();
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
    uint32_t before = rd(p, R_SWAP_COUNT);
    if (job) {
        uint32_t u = list_addr;
        sgl_xf_regs(p->regs, job_addr, bank_addr, f->xf, u, cpu, dst_addr, (uint32_t)(p->buf_units - 1));
        p->clip.armed = f->xf->clip_tris != 0;
        if (p->clip.armed) {
            p->clip.hw = f->xf->hw;
            p->clip.len = (uint32_t)f->xf->clip_tris;
            p->clip.addr = (uint32_t)(p->m1_addr + job_off + sgl_xf_clip_off(f->xf));
            p->clip.job = job_addr;
            p->clip.out = u + 16u * (uint32_t)cpu;
            p->clip.out_len = (uint32_t)(p->buf_units - 1) - (uint32_t)cpu;
            p->clip.cpu = cpu;
            p->clip.dst = dst_addr;
            p->clip.u = u;
        }
        wr(p, SGPU_R_XF_CTRL, SGPU_XF_CTRL_START | SGPU_XF_CTRL_CHAIN | (p->clip.armed ? SGPU_XF_CTRL_HOLD : 0u));
        p->sort_live = 1;
        p->job = (p->job + 1u) % p->njob;   /* the hardware reads this region now */
    } else if (p->hw_sort && !rasterize) {
        uint32_t u = list_addr;
        sgpu_sort_start(p->regs, u, dst_addr, u, (uint32_t)(p->buf_units - 1));
        p->sort_live = 1;
    } else {
        p->sort_live = 0;
        wr(p, R_LIST_NEXT, dst_addr);
        wr(p, R_COMMIT, 1);
    }
    if (p->port && p->sort_live)
        p->ub ^= 1u;   /* the sort of this frame reads and writes its input list */
    st->cpu_ms += 1e3 * (now_s() - a + t_place);
    p->xf_run = job;
    /* the compare of the transform unit and the CRC check need the lists of this frame: no overlap for them */
    int crc_now = p->crc_frame >= 0 && f->frame == (unsigned long)p->crc_frame;
    if (b->overlap && b->swap_interval > 0 && !(job && p->xf_compare) && !crc_now) {
        p->pend.valid = 1;
        p->pend.job = job;
        p->pend.sorted = job || (p->hw_sort && !rasterize);
        p->pend.tris = job ? f->xf->tris : 0;
        p->pend.cpu = cpu + copied;
        p->pend.copied = copied;
        p->pend.worst = job ? f->xf->xworst : 0;
        p->pend.before = before;
        p->pend.addr = dst_addr;
    } else {
        p->swap.valid = 0;   /* the swap of a released frame comes before this one */
        int w = wait_swap(p, before, dst_addr);
        if (w == -1) {
            b->rec_size = 0;   /* the job can still read rec_mem: no more writes into it */
            return -1;
        }
        if (w == WAIT_REFUSED)
            frame_refused(p);
        if (job) {
            unsigned long long to = p->xf_timeouts;
            xf_frame_done(p, w ? NULL : f, dst, f->xf ? f->xf->tris : 0, cpu + copied, copied, f->xf ? f->xf->xworst : 0, 0);
            if (p->xf_timeouts != to)
                b->rec_size = 0;
        }
        if (w == 0)
            p->frames++;
    }
    p->buf ^= 1;   /* before crc_check: it reads the list buffer of the frame that is on the screen */
    if (crc_now)
        crc_check(p, f, st);
    double t = now_s();
    if (t - p->t_sec >= 1.0) {
        add_second(p);
        p->t_sec = t;
    }
    /* the hardware values of the last full second */
    const struct sgpu_frame_stats *s = &p->sec;
    st->line_miss = s->line_miss, st->fill_abort = s->fill_abort, st->fill_max_clocks = s->fill_max_clocks;
    st->walk_drop = s->walk_drop, st->walk_active_max = s->walk_active_max, st->list_unsup = s->list_unsup;
    st->tri_drop = s->tri_drop, st->sort_drop = s->sort_drop;
    st->max_active = p->caps >> 16;
    if (!st->crc_out)
        st->crc_out = rd(p, R_CRC_OUT);
    return 0;
}

static void sw_term(struct sgl_backend *b)
{
    struct sw_priv *p = b->priv;
    if (!p)
        return;
    complete(b);
    if (getenv("SGPU_VERBOSE")) {
        /* CRC_OUT of the last frame, two video frames after its swap (test: equal with and without overlap) */
        if (p->wb.pol.on)
            wb_settle(p);
        uint32_t fr = rd(p, R_FRAME_COUNT);
        double t = now_s();
        while ((uint32_t)(rd(p, R_FRAME_COUNT) - fr) < 3u && now_s() - t < 0.3)
            usleep(2000);
        fprintf(stderr, "sgpuGL sw: CRC_OUT of the last frame %08x (overlap %s, early start %s)\n", rd(p, R_CRC_OUT),
                b->overlap ? "on" : "off", p->early ? "on" : "off");
    }
    if (p->hud_enabled) {
        double deadline = now_s() + .2;
        while ((rd(p, R_HUD_CTRL) & 1u) && now_s() < deadline)
            usleep(1000);
        if (!(rd(p, R_HUD_CTRL) & 1u))
            wr(p, R_HUD_CTRL, 2u);
    }
    if (p->xf)
        fprintf(stderr, "sgpuGL sw transform and light: %llu jobs, %llu ITRI units, clocks %.0f per job (max %u, V-pass "
                        "%.0f, F-pass %.0f), lost %llu, descriptor errors %llu, invalid indices %llu, time outs %u; "
                        "clip cases %llu (%llu frames lost); compare: %u equal, %u differ, %u tie frames%s\n",
                p->xf_jobs, p->xf_units, p->xf_jobs ? (double)p->xf_clks / (double)p->xf_jobs : 0.0, p->xf_clks_max,
                p->xf_jobs ? (double)p->xf_vclks / (double)p->xf_jobs : 0.0,
                p->xf_jobs ? (double)p->xf_fclks / (double)p->xf_jobs : 0.0, p->xf_lost, p->xf_err, p->xf_idx_bad,
                p->xf_timeouts, p->xf_clips, p->xf_clip_lost, p->xf_equal, p->xf_differ, p->xf_ties,
                p->xf_compare ? (p->xf_differ ? " (FAIL)" : " (PASS)") : " (off)");
    if (p->xf && (p->caps & SGPU_CAPS_XF_PROFILE) && p->xf_jobs)
        fprintf(stderr, "sgpuGL sw V-pass profile per job: clocks %.0f, input wait %.0f, compute %.0f, output wait "
                        "%.0f, overlap %.0f\n", (double)p->xf_vclks / (double)p->xf_jobs,
                (double)p->xf_prof[0] / (double)p->xf_jobs, (double)p->xf_prof[1] / (double)p->xf_jobs,
                (double)p->xf_prof[2] / (double)p->xf_jobs, (double)p->xf_prof[3] / (double)p->xf_jobs);
    /* the last part of a second */
    add_second(p);
    double dt = now_s() - p->t0;
    fprintf(stderr,
            "sgpuGL sw total: %.1f s, frames %u (%.1f fps), swaps %u, video frames %u, timeouts %u, LINE_MISS +%u, "
            "FILL_ABORT %llu, DROP %llu, ACTIVE_MAX %u (max %u), FILL_MAX %u clk, LIST_UNSUP %llu, TRI_DROP %llu, "
            "SORT_DROP %llu, refused lists %u, list full: %u frames without %llu draw calls\n",
            dt, p->frames, dt > 0 ? p->frames / dt : 0.0, rd(p, R_SWAP_COUNT) - p->sw0, rd(p, R_FRAME_COUNT) - p->fr0,
            p->timeouts, rd(p, R_LINE_MISS) - p->miss0, p->abort_t, p->drop_t, p->amax_t, p->caps >> 16, p->fmax_t,
            p->unsup_t, p->tri_drop_t, p->sort_drop_t, p->refused, p->cut_frames, p->cut_draws);
    if (p->wb.allowed && getenv("SGPU_VERBOSE"))
        fprintf(stderr, "sgpuGL sw: %llu lines late in the model of the direct mode (%u clocks per line)\n", p->late_t, p->wb.line);
    if (p->wb.changes) {
        if (p->wb.pol.on)
            p->wb.t_total += now_s() - p->wb.t_on;
        fprintf(stderr, "sgpuGL sw write-back: %.1f s, %u times on, up to %u strips, %u pictures (%.1f fps), WB_STAT %04x%s\n", p->wb.t_total,
                p->wb.changes, p->wb.strips_max, p->wb.pictures, p->wb.t_total > 0 ? p->wb.pictures / p->wb.t_total : 0.0,
                rd(p, SGPU_R_WB_STAT), rd(p, SGPU_R_WB_STAT) & SGPU_WB_ERROR ? " (write error)" : "");
    }
    restore(p);
    sig_priv = NULL;
    if (p->lmem != p->mem)
        munmap(p->lmem, p->lmem_len);
    munmap(p->mem, p->m1_size);
    munmap((void *)p->regs, 0x10000);
    close(p->fd);
    sgpu_ref_set_texture(NULL, 8, 6);
    free(p->tex);
    free(p->tmp);
    free(p);
    b->priv = NULL;
}

static int sw_hud(struct sgl_backend *b, unsigned x, unsigned y, const uint32_t *mask)
{
    struct sw_priv *p = b->priv;
    if (rd(p, R_HUD_CTRL) & 1u)
        return 1;
    if (mask) {
        wr(p, R_HUD_ORIGIN, y << 16 | x);
        wr(p, R_HUD_INDEX, 0);
        for (unsigned i = 0; i < SGPU_HUD_WORDS; i++)
            wr(p, R_HUD_DATA, mask[i]);
    }
    __sync_synchronize();
    wr(p, R_HUD_CTRL, mask ? 3u : 2u);
    p->hud_enabled = mask != NULL;
    return 0;
}

/* G_TEXTURE (D3): the one-bit texture through TEX_ADDR / TEX_DATA. The texture is not double buffered: a frame on the
 * screen can show a part of the new texture during the upload. */
static int sw_texture(struct sgl_backend *b, const uint32_t *words, unsigned wbits, unsigned hbits, int a4)
{
    struct sw_priv *p = b->priv;
    unsigned n = 1u << (wbits + hbits - (a4 ? 3u : 5u));
    wr(p, SGPU_R_TEX_ADDR, 0);
    for (unsigned k = 0; k < n; k++)
        wr(p, SGPU_R_TEX_DATA, words[k]);
    __sync_synchronize();
    if (p->crc_frame >= 0 && (p->tex || (p->tex = malloc((1u << 15) * sizeof *p->tex))) && n <= 1u << 15) {
        memcpy(p->tex, words, n * sizeof *words);
        p->tex_wb = wbits, p->tex_hb = hbits, p->tex_a4 = a4;
    }
    return 0;
}

/* n-bit stencil: the state table of the next submitted list. The hardware takes the registers at the next swap,
 * thus sw_submit writes them after the swap of the frame before (overlap: that frame may still wait for it). */
static int sw_stencil_table(struct sgl_backend *b, const uint32_t words[32], unsigned bits)
{
    struct sw_priv *p = b->priv;
    p->stab_bits = bits;
    if (bits <= 1)
        return 0;   /* one-bit stencil: no table */
    /* the registers keep the table: the same table again needs no write (and no wait for the swap before it) */
    if (p->stab_hw_ok && !memcmp(p->stab_hw, words, sizeof p->stab_hw)) {
        p->stab_set = 0;   /* a table of a frame that was refused before its write must not be written now */
        return 0;
    }
    memcpy(p->stab, words, sizeof p->stab);
    p->stab_set = 1;
    return 0;
}

static struct sgl_backend be_sw = { "sw", sw_init, sw_submit, sw_term, 1, NULL, 0, sw_hud, NULL, 0, 0, 0, sw_finish, 0.f, 0.f, 0, 0, 0, 0,
                                    sw_texture, sw_stencil_table };

struct sgl_backend *sgl_backend_sw(void) { return &be_sw; }

#endif /* SGPUGL_NO_HW */
