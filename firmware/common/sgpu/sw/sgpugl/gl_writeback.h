/*
 * File       : gl_writeback.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-12-22
 *
 * Description: complete pictures at overload (sgpu_core G_WRITE_BACK, CAPS3 bit 30, ARCHITECTURE.md section 23): the
 *              choice between the direct mode and the write-back mode. Only gl_backend_sw.c includes this file.
 *
 *              In the direct mode each line must be complete at its time on the display. A line that is late has wrong
 *              pixels. In the write-back mode the hardware draws the frame at its own rate into one of three pictures,
 *              and the frame buffer reader of the display shows complete pictures only. The frame rate is then the rate
 *              of the hardware, and a frame comes one to two display frames later.
 *
 *              SGPU_WRITEBACK=0: never, 1 (default): at overload, 2: always (tests).
 *              The mode needs: the CAPS3 bit, 24 MiB of the list window that no list, job or vertex record uses, a frame
 *              buffer of the display with 32 bits for each pixel, without gaps, in the size of the picture, and frames
 *              that cover the display with an opaque glClear. If a condition is missing: the direct mode, one line in
 *              the log.
 */
#ifndef GL_WRITEBACK_H
#define GL_WRITEBACK_H

#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sgpu_list.h"

#define WB_ALIGN   ((uint64_t)32u << 20)   /* the hardware takes the address bits 31:25 */
#define WB_PICTURE ((uint64_t)8u << 20)    /* picture k = 1 .. 3 at base + k * WB_PICTURE */
#define WB_CORE_HZ 150e6                   /* core clock of the design with the option (Zybo Z7-20) */

/* the choice, without hardware access (sw/tools tests can call it) */
struct wb_policy {
    int on;
    unsigned frames;        /* the first frames of a program do not count: their data goes to the memory for the first time */
    unsigned score;         /* direct mode: frames with late lines (2 each, minus 1 for each frame without) */
    unsigned calm, need;    /* write-back: seconds without a late line in the model, seconds that a change back needs */
    double t_off;           /* time of the last change back */
};

/* a frame of the program: late = lines that were late since the last call. Returns 1: change to write-back */
static inline int wb_policy_frame(struct wb_policy *w, uint32_t late, double t)
{
    if (w->on)
        return 0;
    if (w->frames < 10u) {
        w->frames++;
        return 0;
    }
    if (late)
        w->score += 2u;
    else if (w->score)
        w->score--;
    if (w->score < 6u)
        return 0;
    /* soon after a change back: that change was wrong, the next one needs more time */
    if (w->t_off > 0. && t - w->t_off < 3.)
        w->need = w->need < 64u ? 2u * w->need : 64u;
    else
        w->need = 2u;
    w->on = 1, w->score = 0, w->calm = 0;
    return 1;
}

/* The strips of a picture: the active list of the hardware has a limit for each line, the objects above it are lost. With
 * n = 2 to 15 vertical strips the hardware draws the list n times, and each time only the objects of the strip need an
 * entry. This takes longer, thus only for frames that lose objects. */
struct wb_strips {
    unsigned n;             /* 1: no strips */
    unsigned w;             /* pixels of a line. A strip has a multiple of 32 pixels */
    unsigned wait;          /* frames until the counters show the last change */
    unsigned calm, need;    /* seconds in which fewer strips are enough, seconds that the change needs */
    double t_down;
};

/* the next possible number of strips above (d = 1) or below (d = -1) n, n if there is none */
static inline unsigned wb_strips_next(const struct wb_strips *s, int d)
{
    for (unsigned n = s->n + (unsigned)d; n >= 1u && n <= 15u; n += (unsigned)d)
        if (n == 1u || s->w % (32u * n) == 0u)
            return n;
    return s->n;
}

/* a frame in write-back: drops = objects that a line lost since the last call. Returns 1: n changed */
static inline int wb_strips_frame(struct wb_strips *s, uint32_t drops, double t)
{
    if (s->wait) {
        s->wait--;
        return 0;
    }
    const unsigned n = wb_strips_next(s, 1);
    if (!drops || n == s->n)
        return 0;
    if (s->t_down > 0. && t - s->t_down < 3.)
        s->need = s->need < 64u ? 2u * s->need : 64u;
    else
        s->need = 2u;
    s->n = n, s->wait = 4u, s->calm = 0;
    return 1;
}

/* a second in write-back: the largest number of active objects in a line, and the limit */
static inline int wb_strips_second(struct wb_strips *s, uint32_t active, uint32_t limit, double t)
{
    const unsigned n = wb_strips_next(s, -1);
    if (n == s->n)
        return 0;
    /* fewer strips: a strip has up to s->n / n of the objects */
    s->calm = active && active * s->n < (limit - limit / 16u) * n ? s->calm + 1u : 0u;
    if (s->calm < (s->need ? s->need : 2u))
        return 0;
    s->n = n, s->wait = 4u, s->calm = 0, s->t_down = t;
    return 1;
}

/* WB_BASE bits 9:0 */
static inline uint32_t wb_strip_bits(const struct wb_strips *s)
{
    return s->n < 2u ? 0u : s->n << 6 | s->w / (32u * s->n);
}

/* a second of write-back: the lines that would be late in the direct mode (WB_LINE). Returns 1: change to the direct mode */
static inline int wb_policy_second(struct wb_policy *w, uint32_t late, double t)
{
    if (!w->on)
        return 0;
    w->calm = late ? 0u : w->calm + 1u;
    if (w->calm < w->need)
        return 0;
    w->on = 0, w->score = 0, w->t_off = t;
    return 1;
}

/* place of the pictures: 24 MiB at the end of the last 32 MiB block that fits between used and size. 0: no room */
static inline uint64_t wb_place(uint64_t mem, uint64_t size, uint64_t used)
{
    uint64_t base = (mem + size) / WB_ALIGN;
    if (!base)
        return 0;
    base = (base - 1u) * WB_ALIGN;
    return base + WB_PICTURE >= mem + used && base + WB_ALIGN <= mem + size ? base : 0;
}

/* the frame buffer that the display controller shows (DRM, without libdrm): 1 if it is a picture of w x h pixels with 32
 * bits and no gaps between the lines */
static inline int wb_display_ok(unsigned w, unsigned h)
{
    struct { uint64_t fb, crtc, conn, enc; uint32_t n_fb, n_crtc, n_conn, n_enc, dim[4]; } res;
    struct { uint64_t conn; uint32_t n_conn, crtc, fb, x, y, gamma, valid; uint8_t mode[68]; } crtc;
    struct { uint32_t fb, w, h, pitch, bpp, depth, handle; } fb;
    uint32_t id[8];
    int ok = 0;
    for (int card = 0; card < 4 && !ok; card++) {
        char dev[32];
        snprintf(dev, sizeof dev, "/dev/dri/card%d", card);
        int fd = open(dev, O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        memset(&res, 0, sizeof res);
        if (!ioctl(fd, _IOWR('d', 0xA0, res), &res) && res.n_crtc && res.n_crtc <= 8u) {
            const uint32_t n = res.n_crtc;
            memset(&res, 0, sizeof res);
            res.crtc = (uintptr_t)id, res.n_crtc = n;
            if (ioctl(fd, _IOWR('d', 0xA0, res), &res))
                res.n_crtc = 0;
            for (uint32_t i = 0; i < res.n_crtc && i < n; i++) {
                memset(&crtc, 0, sizeof crtc);
                crtc.crtc = id[i];
                if (ioctl(fd, _IOWR('d', 0xA1, crtc), &crtc) || !crtc.fb || !crtc.valid)
                    continue;
                memset(&fb, 0, sizeof fb);
                fb.fb = crtc.fb;
                if (!ioctl(fd, _IOWR('d', 0xAD, fb), &fb) && fb.w == w && fb.h == h && fb.bpp == 32u && fb.pitch == 4u * w &&
                    !crtc.x && !crtc.y)
                    ok = 1;
            }
        }
        close(fd);
    }
    return ok;
}

#define WB_R_CTRL   0x008
#define WB_R_STATUS 0x00C   /* bit 1: a list waits for its swap */

/* a job, a sort or a list swap is open */
static inline int wb_busy(volatile uint32_t *regs)
{
    return (regs[WB_R_STATUS / 4] & 2u) || (regs[SGPU_R_SORT_CTRL / 4] & (SGPU_SORT_BUSY | SGPU_SORT_PENDING)) ||
           (regs[SGPU_R_XF_CTRL / 4] & SGPU_XF_CTRL_BUSY);
}

/* A program that ends without sw_term (SIGKILL, a crash) must not leave the write-back mode on: the display controller
 * would show the last picture for ever. A second process waits for the end of this one. If CTRL still shows a list then,
 * it writes run (the direct mode, the list stays on), waits until no job, sort or list swap is open, and writes ctrl. The
 * wait is necessary: without a list on the screen an open swap never ends, and the next program could not start. The
 * mapping of this process keeps the lock of the UIO device, thus no other program starts before the end of this wait. The
 * process is no child of the program (no SIGCHLD, no zombie). */
static inline void wb_guard(volatile uint32_t *regs, uint32_t list, uint32_t run, uint32_t ctrl)
{
    int p[2];
    if (pipe(p))
        return;
    pid_t a = fork();
    if (a == 0) {
        if (fork())
            _exit(0);
        setsid();
        for (int s = 1; s < 32; s++)
            signal(s, SIG_IGN);
        prctl(PR_SET_NAME, "sgpu-guard");
        const long n = sysconf(_SC_OPEN_MAX);
        for (int fd = 0; fd < (n > 0 && n < 4096 ? n : 4096); fd++)
            if (fd != p[0])
                close(fd);
        char c;
        while (read(p[0], &c, 1) > 0)
            ;
        if (regs[WB_R_CTRL / 4] & list) {
            regs[WB_R_CTRL / 4] = run;
            for (int i = 0; i < 3000; i++) {
                usleep(1000);
                if (!wb_busy(regs))
                    break;
            }
            regs[WB_R_CTRL / 4] = ctrl;
        }
        _exit(0);
    }
    close(p[0]);
    if (a < 0) {
        close(p[1]);
        return;
    }
    fcntl(p[1], F_SETFD, FD_CLOEXEC);   /* stays open to the end of the program */
    waitpid(a, NULL, 0);
}

#endif
