/* -----------------------------------------------------------------------------
 * File       : gl_backend_hw.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: sgpuGL with the transform and light unit (G_HW_XFORM,
 *              doc/GL_PROFILE.md section 5, doc/ARCHITECTURE.md section
 *              7.10).
 *
 *              Selection: the unit is used if the back end reports it
 *              (CAPS bit 7 and CAPS2, with the hardware sort and the
 *              indexed entries) and SGPU_XF is not 0. For each draw call
 *              sgl_xf_draw decides: the unit gets the draw call only if
 *              its result is the same list as the software path (after the
 *              sort and the expansion, bit for bit). Else the software
 *              path makes the entries (a fall back, counted in the frame
 *              counter "fallback" and in the reasons SGL_XF_FB_*):
 *                VIEW         viewport or scissor smaller than the screen
 *                DEPTH_ORDER  order from the depth key (SGPU_ORDER_DEPTH,
 *                             depth test without Z-buffer)
 *                ORDER        an order of the call saturates at 0xEFFF
 *                             (then the rest of the frame)
 *                LIGHT        light outside the model of the unit (CPU
 *                             light model, more lights than CAPS2, two
 *                             sides without the option)
 *                SETUP        Z or G without CAPS_TRI_ZG
 *                ARRAY        positions with w (size 4)
 *                SIZE         more vertices than the vertex store, the
 *                             bank is full, indices above 65535
 *                RANGE        a coordinate outside G_XF_COORD_W
 *                ALPHA        the alpha of the vertices is not constant
 *                CLIP         the box of the vertices is not completely
 *                             in front of the near plane, behind the far
 *                             plane and in the guard band (then a
 *                             triangle could need the CPU clip)
 *                MEM          no memory for the job
 *              The box test: the 8 corners of the bounding box of the
 *              positions are transformed; the conditions are linear in the
 *              homogeneous coordinates, thus a margin at the corners holds
 *              for all vertices in the box. A box that is completely outside
 *              one plane of the view volume drops the draw call.
 *
 *              Compare (SGPU_XF_COMPARE=1, always with the back end
 *              hwsim): the software path also runs for the draw calls of
 *              the unit; its units are not sent (sgl_xf_cpu_part), and the
 *              back end compares the sorted list of the hardware (or of the
 *              job model) with the sorted software list.
 *
 *              Back end hwsim (SGPU_BACKEND=hwsim, host): the memory image
 *              of the SGPU in the host memory, the job model sgpu_xf_job,
 *              the sort with expansion sgpu_list_sort_ix_ref and the
 *              compare for each frame. SGPU_CAPS (default 0x040018ff) and
 *              SGPU_CAPS2 (default: 32 bits, 8 lights, vertex and face
 *              light, two sides, vertex store 2048) give the modelled
 *              bitstream, SGPU_REF_SIZE the screen (default 1280x720).
 *              SGPU_XF_DUMP (file name, printf pattern with %d) and
 *              SGPU_XF_DUMP_FRAMES (first,count; default 0,1) write the
 *              job of frames for tb_sgpu_xf_sys (format: see
 *              hwsim_dump).
 *
 *              Two CPU cores (SGPU_THREADS=n; default 2, or 1 with a single
 *              online CPU; 1: no thread): large loops of a draw call (vertex
 *              records, compare of client arrays, leaf boxes, copies, the
 *              vertices of points and lines in gl_draw.c) are cut into
 *              parts; the calling thread and the worker take them.
 *              The draw call returns when all parts are done, and no result
 *              depends on the cut. SGPU_THREADS_MIN=n (test): the smallest
 *              part of each loop. No threads in the WebAssembly build.
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#ifndef __wasm__
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>
#define PAR_THREADS 1
#endif

#include "gl_backend_hw.h"
#include "gl_internal.h"
#include "gl_prof.h"
#include "sgpu_ref.h"
#include "sgpu_tri.h"

/* --------------------------------------------------------- worker threads -- */
/* par_run cuts a loop 0 .. n - 1 into parts and runs f for each one, on the calling thread and the workers. Each thread
 * takes the next free part: a worker that wakes up late (or has no core) costs no time, the caller does its parts. A
 * part must not depend on another one. Records go to even starts: two threads do not write into the same 64 bytes. */
#define PAR_MAX   8u    /* threads */
#define PAR_PARTS 16u   /* parts of a loop */
typedef void (*par_fn)(void *a, unsigned part, uint32_t i0, uint32_t i1);

static struct {
    unsigned threads;             /* 0: not read yet */
    uint32_t min;                 /* SGPU_THREADS_MIN, or 0 */
    unsigned long jobs, alone;    /* statistics: loops cut, loops too short */
#ifdef PAR_THREADS
    unsigned nth;                 /* started workers */
    pthread_t th[PAR_MAX];
    pthread_mutex_t mu;           /* only to sleep */
    pthread_cond_t go, done;
    /* the loop */
    par_fn f;
    void *a;
    uint32_t n;
    unsigned parts;
    atomic_uint state;            /* number of the loop << 8 | open << 7 | workers in it */
    atomic_uint next;             /* the next free part */
    atomic_uint sleepers, waiting, stop;
    atomic_ulong taken;           /* statistics: parts done by workers */
#endif
} par = {
#ifdef PAR_THREADS
    .mu = PTHREAD_MUTEX_INITIALIZER, .go = PTHREAD_COND_INITIALIZER, .done = PTHREAD_COND_INITIALIZER,
#endif
};

static void par_init(void)
{
    const char *e = getenv("SGPU_THREADS");
    long n = 1, cpus = 1;
#ifdef PAR_THREADS
    cpus = sysconf(_SC_NPROCESSORS_ONLN);
    n = e && *e ? strtol(e, NULL, 0) : 2;
    if (!(e && *e) && n > cpus)
        n = cpus;
#endif
    par.threads = n < 1 ? 1u : n > (long)PAR_MAX ? PAR_MAX : (unsigned)n;
    e = getenv("SGPU_THREADS_MIN");
    par.min = e && *e ? (uint32_t)strtoul(e, NULL, 0) : 0u;
    (void)cpus;
}

#ifdef PAR_THREADS
#define PAR_OPEN 0x80u
#define PAR_BUSY 0x7Fu
#define PAR_SPIN_IDLE 3000u    /* a worker looks so often for the next loop before it sleeps (A9: about 50 us) */
#define PAR_SPIN_DONE 12000u   /* the caller for the end of the last part of a worker */

static inline void par_relax(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("pause");
#endif
}

static void par_parts(par_fn f, void *a, uint32_t n, unsigned parts, unsigned long *count)
{
    unsigned i;
    while ((i = atomic_fetch_add_explicit(&par.next, 1u, memory_order_relaxed)) < parts) {
        uint32_t i0 = (uint32_t)((uint64_t)n * i / parts) & ~1u;
        uint32_t i1 = i + 1u < parts ? (uint32_t)((uint64_t)n * (i + 1u) / parts) & ~1u : n;
        f(a, i, i0, i1);
        ++*count;
    }
}

static void *par_worker(void *arg)
{
    unsigned seen = *(unsigned *)arg;   /* the loops before the start */
    free(arg);
    for (;;) {
        unsigned s = atomic_load(&par.state);
        if (atomic_load(&par.stop))
            return NULL;
        if (s >> 8 == seen) {
            int again = 0;
            for (unsigned i = 0; i < PAR_SPIN_IDLE && !again; i++) {
                par_relax();
                again = atomic_load_explicit(&par.state, memory_order_relaxed) >> 8 != seen ||
                        atomic_load_explicit(&par.stop, memory_order_relaxed);
            }
            if (!again) {
                pthread_mutex_lock(&par.mu);
                atomic_fetch_add(&par.sleepers, 1u);
                while (atomic_load(&par.state) >> 8 == seen && !atomic_load(&par.stop))
                    pthread_cond_wait(&par.go, &par.mu);
                atomic_fetch_sub(&par.sleepers, 1u);
                pthread_mutex_unlock(&par.mu);
            }
            continue;
        }
        if (!(s & PAR_OPEN)) {   /* the caller did all parts */
            seen = s >> 8;
            continue;
        }
        if (!atomic_compare_exchange_weak(&par.state, &s, s + 1u))
            continue;
        seen = s >> 8;
        unsigned long cnt = 0;
        par_parts(par.f, par.a, par.n, par.parts, &cnt);
        atomic_fetch_add_explicit(&par.taken, cnt, memory_order_relaxed);
#if defined(__arm__) || defined(__aarch64__)
        /* write-combined memory: the DSB before the start of the job empties only the buffer of the caller's core */
        __asm__ volatile("dsb sy" ::: "memory");
#endif
        unsigned left = (atomic_fetch_sub(&par.state, 1u) - 1u) & PAR_BUSY;
        if (!left && atomic_load(&par.waiting)) {
            pthread_mutex_lock(&par.mu);
            pthread_cond_signal(&par.done);
            pthread_mutex_unlock(&par.mu);
        }
    }
}

static void par_start(void)
{
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);   /* the signals of the application stay with its threads */
    atomic_store(&par.stop, 0u);
    while (par.nth + 1u < par.threads) {
        unsigned *seen = malloc(sizeof *seen);
        if (!seen)
            break;
        *seen = atomic_load(&par.state) >> 8;
        if (pthread_create(&par.th[par.nth], NULL, par_worker, seen)) {
            free(seen);
            break;
        }
        par.nth++;
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (!par.nth)
        par.threads = 1;   /* no thread: the loops are not cut */
}
#endif

/* at the end of the context: no worker stays */
static void par_stop(void)
{
#ifdef PAR_THREADS
    if (par.nth) {
        atomic_store(&par.stop, 1u);
        pthread_mutex_lock(&par.mu);
        pthread_cond_broadcast(&par.go);
        pthread_mutex_unlock(&par.mu);
        for (unsigned i = 0; i < par.nth; i++)
            pthread_join(par.th[i], NULL);
        if (getenv("SGPU_VERBOSE"))
            fprintf(stderr, "sgpuGL: %u threads: %lu loops cut (%lu parts done by the workers), %lu loops too short\n",
                    par.nth + 1u, par.jobs, atomic_load(&par.taken), par.alone);
        par.nth = 0;
    }
#endif
}

/* f for the parts of 0 .. n - 1, each at least min long (a single part: the whole loop, on this thread). Returns the
 * number of parts. */
static unsigned par_run(uint32_t n, uint32_t min, par_fn f, void *a)
{
    if (!par.threads)
        par_init();
#ifdef PAR_THREADS
    if (par.threads > 1) {
        if (par.min)
            min = par.min;
        min = min < 2u ? 2u : min;   /* else the even starts make empty parts */
        unsigned parts = n / min < 4u * par.threads ? n / min : 4u * par.threads;
        parts = parts > PAR_PARTS ? PAR_PARTS : parts;
        if (parts > 1 && !par.nth)
            par_start();
        if (parts > 1 && par.nth) {
            unsigned long own = 0;
            par.f = f, par.a = a, par.n = n, par.parts = parts;
            atomic_store(&par.next, 0u);
            atomic_store(&par.state, ((atomic_load(&par.state) >> 8) + 1u) << 8 | PAR_OPEN);
            if (atomic_load(&par.sleepers)) {
                pthread_mutex_lock(&par.mu);
                pthread_cond_broadcast(&par.go);
                pthread_mutex_unlock(&par.mu);
            }
            par_parts(f, a, n, parts, &own);
            atomic_fetch_and(&par.state, ~PAR_OPEN);   /* no worker can enter the loop now */
            par.jobs++;
            for (unsigned i = 0; i < PAR_SPIN_DONE; i++) {
                if (!(atomic_load_explicit(&par.state, memory_order_acquire) & PAR_BUSY))
                    return parts;
                par_relax();
            }
            pthread_mutex_lock(&par.mu);
            atomic_store(&par.waiting, 1u);
            while (atomic_load(&par.state) & PAR_BUSY)
                pthread_cond_wait(&par.done, &par.mu);
            atomic_store(&par.waiting, 0u);
            pthread_mutex_unlock(&par.mu);
            return parts;
        }
        par.alone++;
    }
#endif
    (void)min;
    f(a, 0, 0, n);
    return 1;
}

_Static_assert(PAR_PARTS == SGL_PARTS, "the parts of a loop");
unsigned sgl_par_run(uint32_t n, uint32_t min, par_fn f, void *a) { return par_run(n, min, f, a); }

#ifdef PAR_THREADS
typedef atomic_int par_flag;
#else
typedef int par_flag;
#endif

/* memcmp(a, b, n) == 0 */
struct par_mem {
    uint8_t *d;
    const uint8_t *a, *b;
    size_t n;
    par_flag differ;
};

#define PAR_BLOCK 1024u   /* bytes of an element of the loops over memory */
#define PAR_BYTES 4u      /* blocks of the smallest part */

#if defined(__ARM_NEON) && !defined(SGPU_NO_NEON)
#include <arm_neon.h>
/* memcmp(a, b, n) == 0 with NEON: 64 bytes a step, a test each 1 KiB (the memcmp of the C library compares words) */
static int mem_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    size_t i = 0;
    while (i + 64u <= n) {
        size_t e = i + 1024u <= n ? i + 1024u : n & ~(size_t)63u;
        uint32x4_t acc = vdupq_n_u32(0);
        for (; i < e; i += 64u) {
            __builtin_prefetch(a + i + 320), __builtin_prefetch(b + i + 320);
            uint8x16_t x0 = veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i));
            uint8x16_t x1 = veorq_u8(vld1q_u8(a + i + 16), vld1q_u8(b + i + 16));
            uint8x16_t x2 = veorq_u8(vld1q_u8(a + i + 32), vld1q_u8(b + i + 32));
            uint8x16_t x3 = veorq_u8(vld1q_u8(a + i + 48), vld1q_u8(b + i + 48));
            acc = vorrq_u32(acc, vreinterpretq_u32_u8(vorrq_u8(vorrq_u8(x0, x1), vorrq_u8(x2, x3))));
        }
        uint32x2_t t = vorr_u32(vget_low_u32(acc), vget_high_u32(acc));
        if (vget_lane_u32(t, 0) | vget_lane_u32(t, 1))
            return 0;
    }
    return !memcmp(a + i, b + i, n - i);
}
#else
static int mem_equal(const uint8_t *a, const uint8_t *b, size_t n) { return !memcmp(a, b, n); }
#endif

static void equal_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct par_mem *m = arg;
    size_t o = (size_t)i0 * PAR_BLOCK, e = (size_t)i1 * PAR_BLOCK;
    (void)part;
    e = e < m->n ? e : m->n;
    if (!m->differ && !mem_equal(m->a + o, m->b + o, e - o))
        m->differ = 1;
}

static int par_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    /* arrays that change usually differ at the start: the first part alone */
    size_t first = n < 4096u ? n : 4096u;
    if (!mem_equal(a, b, first))
        return 0;
    if (n == first)
        return 1;
    struct par_mem m = { NULL, a + first, b + first, n - first, 0 };
    par_run((uint32_t)((m.n + PAR_BLOCK - 1u) / PAR_BLOCK), PAR_BYTES, equal_part, &m);
    return !m.differ;
}

static void copy_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct par_mem *m = arg;
    size_t o = (size_t)i0 * PAR_BLOCK, e = (size_t)i1 * PAR_BLOCK;
    (void)part;
    e = e < m->n ? e : m->n;
    memcpy(m->d + o, m->a + o, e - o);
}

static void par_copy(uint8_t *d, const uint8_t *s, size_t n)
{
    struct par_mem m = { d, s, NULL, n, 0 };
    if (n)
        par_run((uint32_t)((n + PAR_BLOCK - 1u) / PAR_BLOCK), PAR_BYTES, copy_part, &m);
}

/* Hashes of the source bytes of client arrays: one 64 bit hash for each block of SRC_BLOCK bytes, instead of a copy
 * of the bytes (a use reads the arrays once instead of the arrays and the copy): an exact compare is replaced by a
 * check with a probability of a miss. Each word goes into two 32 bit lanes with different steps (s ^ x) * odd,
 * s ^ s >> r; each step is a bijection of the state for a fixed word and of the word for a fixed state, thus a change
 * of a single word always changes both lanes. Changes of several words of a lane can cancel in one lane (e.g. bit 31,
 * then bits 31 and 16 one step later), but not in both at once except by chance (about 2^-64); the 16 lanes are
 * folded to 64 bits at the end. */
#define SRC_BLOCK 4096u

static inline uint64_t mix64(uint64_t h)
{
    h ^= h >> 33;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33;
    h *= 0xC4CEB9FE1A85EC53ull;
    h ^= h >> 33;
    return h;
}

static uint64_t blk_fold(const uint32_t l[16], const uint8_t *t, size_t nt, size_t n)
{
    uint64_t h = 0x243F6A8885A308D3ull ^ (uint64_t)n;
    for (int i = 0; i < 16; i++)
        h = mix64(h ^ l[i] ^ (uint64_t)i << 40);
    for (size_t i = 0; i < nt; i++)   /* the last bytes (n % 32) */
        h = (h ^ t[i]) * 0x100000001B3ull;
    return mix64(h);
}

#if defined(__ARM_NEON) && !defined(SGPU_NO_NEON)
static uint64_t blk_hash(const uint8_t *p, size_t n)
{
    const uint32x4_t k1 = vdupq_n_u32(0x9E3779B1u), k2 = vdupq_n_u32(0x85EBCA77u);
    uint32x4_t a = { 1u, 2u, 3u, 4u }, b = { 5u, 6u, 7u, 8u }, c = { 9u, 10u, 11u, 12u }, d = { 13u, 14u, 15u, 16u };
    size_t i = 0;
    for (; i + 32u <= n; i += 32u) {
        __builtin_prefetch(p + i + 256);
        uint32x4_t x0 = vreinterpretq_u32_u8(vld1q_u8(p + i)), x1 = vreinterpretq_u32_u8(vld1q_u8(p + i + 16u));
        a = vmulq_u32(veorq_u32(a, x0), k1);
        b = vmulq_u32(veorq_u32(b, x0), k2);
        c = vmulq_u32(veorq_u32(c, x1), k1);
        d = vmulq_u32(veorq_u32(d, x1), k2);
        a = veorq_u32(a, vshrq_n_u32(a, 15));
        b = veorq_u32(b, vshrq_n_u32(b, 13));
        c = veorq_u32(c, vshrq_n_u32(c, 15));
        d = veorq_u32(d, vshrq_n_u32(d, 13));
    }
    uint32_t l[16];
    vst1q_u32(l, a);
    vst1q_u32(l + 4, b);
    vst1q_u32(l + 8, c);
    vst1q_u32(l + 12, d);
    return blk_fold(l, p + i, n - i, n);
}
#else
static uint64_t blk_hash(const uint8_t *p, size_t n)
{
    /* as the NEON version: lanes 0..3 and 4..7 take the words 0..3, lanes 8..11 and 12..15 the words 4..7 */
    uint32_t l[16];
    for (int j = 0; j < 16; j++)
        l[j] = (uint32_t)j + 1u;
    size_t i = 0;
    for (; i + 32u <= n; i += 32u)
        for (int j = 0; j < 16; j++) {
            uint32_t x;
            memcpy(&x, p + i + 4u * (unsigned)(j % 4 + (j >= 8 ? 4 : 0)), 4);
            int two = (j / 4) & 1;
            l[j] = (l[j] ^ x) * (two ? 0x85EBCA77u : 0x9E3779B1u);
            l[j] ^= l[j] >> (two ? 13 : 15);
        }
    return blk_fold(l, p + i, n - i, n);
}
#endif

/* the blocks of up to three byte ranges (len 0: none), numbered in order */
struct src_hash {
    const uint8_t *start[3];
    size_t len[3];
    uint64_t *h;
    size_t b0;                 /* the first block of the loop */
    par_flag differ;
};

static size_t src_nblk(const size_t len[3])
{
    size_t n = 0;
    for (int j = 0; j < 3; j++)
        n += (len[j] + SRC_BLOCK - 1u) / SRC_BLOCK;
    return n;
}

static uint64_t src_blk(const struct src_hash *s, size_t b)
{
    for (int j = 0; j < 3; j++) {
        size_t nb = (s->len[j] + SRC_BLOCK - 1u) / SRC_BLOCK;
        if (b < nb) {
            size_t o = b * SRC_BLOCK, e = o + SRC_BLOCK < s->len[j] ? o + SRC_BLOCK : s->len[j];
            return blk_hash(s->start[j] + o, e - o);
        }
        b -= nb;
    }
    return 0;
}

static void src_make_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct src_hash *s = arg;
    (void)part;
    for (uint32_t b = i0; b < i1; b++)
        s->h[b] = src_blk(s, b);
}

static void src_check_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct src_hash *s = arg;
    (void)part;
    for (size_t b = s->b0 + i0; b < s->b0 + i1 && !s->differ; b++)
        if (src_blk(s, b) != s->h[b])
            s->differ = 1;
}

/* the hashes of the ranges (src_nblk entries) */
static void src_hash_make(uint64_t *h, const uint8_t *const start[3], const size_t len[3])
{
    struct src_hash s = { { start[0], start[1], start[2] }, { len[0], len[1], len[2] }, h, 0, 0 };
    size_t n = src_nblk(len);
    if (n)
        par_run((uint32_t)n, 2u, src_make_part, &s);
}

/* the ranges still have the hashes h */
static int src_hash_equal(const uint64_t *h, const uint8_t *const start[3], const size_t len[3])
{
    struct src_hash s = { { start[0], start[1], start[2] }, { len[0], len[1], len[2] }, (uint64_t *)(uintptr_t)h, 1, 0 };
    size_t n = src_nblk(len);
    /* arrays that change usually differ at the start: the first block alone */
    if (!n)
        return 1;
    if (src_blk(&s, 0) != h[0])
        return 0;
    if (n > 1)
        par_run((uint32_t)(n - 1u), 2u, src_check_part, &s);
    return !s.differ;
}

/* ------------------------------------------------------------ the frame -- */

void sgl_xf_init(struct sgl_ctx *c, uint32_t caps2)
{
    const char *e = getenv("SGPU_XF");
    int want = !(e && e[0] == '0');
    par_init();
    c->caps2 = caps2;
    uint32_t need = SGPU_CAPS_HW_XFORM | SGPU_CAPS_HW_INDEX | SGPU_CAPS_HW_SORT | SGPU_CAPS_HW_SETUP;
    struct sgpu_xf_hw hw;
    sgpu_xf_hw_from_caps2(caps2, &hw);
    c->xf_on = want && caps2 && (c->caps & need) == need && (hw.coord_w == 25 || hw.coord_w == 32) &&
               hw.lights >= 1 && hw.lights <= SGPU_XF_LIGHTS_MAX && hw.vstore_log2 >= 4 && hw.vstore_log2 <= 16;
    c->light_spec_hw = c->xf_on && hw.light_spec;
    c->light_full_hw = c->light_spec_hw && hw.light_full;
    if (!c->xf_on)
        return;
    if (!c->xf) {
        c->xf = calloc(1, sizeof *c->xf);
        if (!c->xf) {
            c->xf_on = 0;
            return;
        }
    }
    c->xf->hw = hw;
    const char *cmp = getenv("SGPU_XF_COMPARE");
    c->xf_compare = (cmp && cmp[0] == '1') || (c->be && !strcmp(c->be->name, "hwsim"));
    /* SGPU_FRONT=0: the sequence of the program; 2: front to back order also with the compare (then only the pictures
     * can be compared, the software list keeps the orders of the program) */
    const char *fr = getenv("SGPU_FRONT");
    c->xf->front = fr && fr[0] == '0' ? 0 : fr && fr[0] == '2' ? 1 : !c->xf_compare;
    /* SGPU_BANDS: depth bands of a draw call that the near plane cuts (split_bands), for each factor of 2 of the
     * distance: 0 off, 1, 2, 4, 8. The default is 2 with the jump of the list fetcher (SGPU_CAPS3_LINE_SKIP), else 0:
     * without the jump the bands cost time and only few lines become complete. */
    const char *bn = getenv("SGPU_BANDS");
    const unsigned nb = bn ? (unsigned)strtoul(bn, NULL, 0) : c->be && (c->be->raster_caps3 & SGPU_CAPS3_LINE_SKIP) ? 2u : 0u;
    c->xf->bands = !c->xf->front || !nb ? 0u : nb >= 8u ? 4u : nb >= 4u ? 3u : nb >= 2u ? 2u : 1u;
    if (getenv("SGPU_VERBOSE"))
        fprintf(stderr, "sgpuGL: transform and light unit, CAPS2 %08x (%u bits, %u lights, vertex light %u, face "
                        "light %u, two sides %u, store %u)%s\n",
                caps2, hw.coord_w, hw.lights, hw.light_v, hw.light_f, hw.two_side, 1u << hw.vstore_log2,
                c->xf_compare ? ", compare with the software path" : "");
}

/* data ends at o again: the indices after it are gone */
static void data_rewind(struct sgl_xf_frame *x, size_t o)
{
    x->nbytes = o;
    if (x->idx_end <= o)
        return;
    for (unsigned i = 0; i < SGL_XF_IDX_N; i++)
        if (x->idx[i].off < SGL_XF_JOB_BYTES && x->idx[i].off + x->idx[i].n > o)
            x->idx[i].ix = NULL;
    x->idx_end = o;
}

void sgl_xf_drop(struct sgl_ctx *c)
{
    struct sgl_xf_frame *x = c->xf;
    if (!x)
        return;
    x->ndesc = 0;
    x->nseq = 0;
    x->clip_tris = 0;
    x->hidden = 0;
    data_rewind(x, 0);
    x->bank = 0;
    x->nb = 0;
    memset(x->b0, 0, sizeof x->b0), memset(x->b1, 0, sizeof x->b1);
    x->order_sat = 0;
    x->hw_dz = 0;
    x->tie = 0;
    x->nexcl = 0;
    x->excl_units = 0;
    x->xunits = 0;
    x->xworst = 0;
    x->dropped = 0;
    x->vpos = 0;   /* the half of this frame: no frame in flight uses it */
}

static void vol_adapt(struct sgl_xf_frame *x, const struct sgl_backend *be);

void sgl_xf_submitted(struct sgl_ctx *c)
{
    struct sgl_xf_frame *x = c->xf;
    if (x) {
        x->pinned = c->be && c->be->overlap ? x->serial : x->serial + 1u;
        x->vhalf ^= 1u;   /* the hardware reads the half of the submitted frame */
        x->vpos = 0;
        if (c->be)
            vol_adapt(x, c->be);
    }
}

void sgl_xf_frame_begin(struct sgl_ctx *c)
{
    struct sgl_xf_frame *x = c->xf;
    if (!x)
        return;
    sgl_xf_drop(c);
    x->serial++;
    x->soft = c->be && c->be->xf_survive > 0.f;
    x->draws = 0;
    x->tris = 0;
    memset(x->fb, 0, sizeof x->fb);
}

void sgl_xf_mark(struct sgl_ctx *c, size_t u0, size_t u1)
{
    struct sgl_xf_frame *x = c->xf;
    if (!x || u1 <= u0)
        return;
    if (x->nexcl == x->cap_excl) {
        size_t n = x->cap_excl ? 2 * x->cap_excl : 256;
        void *p = realloc(x->excl, n * sizeof *x->excl);
        if (!p)
            return;
        x->excl = p;
        x->cap_excl = n;
    }
    x->excl[x->nexcl][0] = u0;
    x->excl[x->nexcl][1] = u1;
    x->nexcl++;
    x->excl_units += u1 - u0;
}

/* offset of n new bytes in data (aligned), or (size_t)-1 */
static size_t data_alloc(struct sgl_xf_frame *x, size_t n, size_t align)
{
    size_t o = (x->nbytes + align - 1) & ~(align - 1);
    if (o + n > x->cap_data) {
        size_t m = x->cap_data ? x->cap_data : (size_t)1 << 16;
        while (m < o + n)
            m *= 2;
        if (m > (size_t)6 << 20)
            return (size_t)-1;
        uint8_t *p = realloc(x->data, m);
        if (!p)
            return (size_t)-1;
        x->data = p;
        x->cap_data = m;
    }
    memset(x->data + x->nbytes, 0, o - x->nbytes);   /* the alignment gap; the caller writes all n bytes */
    x->nbytes = o + n;
    return o;
}

static size_t idx_stay(struct sgl_ctx *c, const void *ix, size_t n, uint32_t version);

/* The offset of the n bytes ix of indices in data, or (size_t)-1. version: of the buffer object that has them; they are
 * copied once for each frame. 0: other memory, copied for each draw call. */
static size_t idx_data(struct sgl_ctx *c, const void *ix, size_t n, uint32_t version)
{
    struct sgl_xf_frame *x = c->xf;
    struct sgl_xf_idx *e = &x->idx[((uint32_t)((uintptr_t)ix >> 1) * 0x9E3779B1u ^ version * 0x85EBCA6Bu) >> 16 &
                                   (SGL_XF_IDX_N - 1u)];
    if (version && e->ix == ix && e->n == n && e->version == version && e->serial == x->serial)
        return e->off;
    size_t o = version ? idx_stay(c, ix, n, version) : (size_t)-1;
    if (o != (size_t)-1) {
        e->ix = ix, e->n = n, e->off = o, e->serial = x->serial, e->version = version;
        return o;
    }
    o = data_alloc(x, n, 8);
    if (o == (size_t)-1)
        return o;
    memcpy(x->data + o, ix, n);
    if (version) {
        e->ix = ix, e->n = n, e->off = o, e->serial = x->serial, e->version = version;
        x->idx_end = o + n;
    }
    return o;
}

/* n slots (1, or 2 with an EXT block). At most 4 MiB (16,384 slots): a frame with 4,001 fogged draw calls needs
 * 8,002 slots; the job region (SGL_XF_JOB_BYTES) is checked for each draw call (sgl_xf_bytes). */
static uint32_t *desc_alloc(struct sgl_xf_frame *x, size_t slots)
{
    if (x->ndesc + slots > x->cap_desc) {
        size_t n = x->cap_desc ? 2 * x->cap_desc : 64;
        if (n * SGPU_XF_DESC_WORDS * 4 > (size_t)4 << 20)
            return NULL;
        uint32_t *p = realloc(x->desc, n * SGPU_XF_DESC_WORDS * sizeof *p);
        if (!p)
            return NULL;
        x->desc = p;
        x->cap_desc = n;
    }
    return x->desc + x->ndesc * SGPU_XF_DESC_WORDS;
}

/* The box tests (see the description) only select the path of a draw call; they make no list data. Thus they use
 * double arithmetic with margins: the values differ from the fixed point matrix product of a vertex (floor of the exact
 * sum / 2^16) by less than 2 LSB. Each condition is linear in X, Y, Z, W, thus linear in the position: its largest and
 * smallest value over the box (over the 8 corners) are the value at the center plus and minus the sum of |gradient|
 * times the half size of the box. */
#define box_corners sgl_xf_box   /* gl_backend_hw.h */

static void box_make(const struct sgl_ctx *c, const int32_t lo[3], const int32_t hi[3], struct box_corners *b)
{
    double m[3];
    for (int j = 0; j < 3; j++) {
        m[j] = .5 * ((double)lo[j] + (double)hi[j]);
        b->e[j] = .5 * ((double)hi[j] - (double)lo[j]);
    }
    for (int i = 0; i < 4; i++) {
        double t = (double)c->xo.m[i][3];   /* the w of a position is 1.0 (65536) */
        for (int j = 0; j < 3; j++) {
            double a = (double)c->xo.m[i][j] * (1.0 / 65536.0);
            b->a[i][j] = a;
            t += a * m[j];
        }
        b->c[i] = t;
    }
}

/* the spread of u X' + v W' over the box, X' the row i */
static inline double box_spread(const struct box_corners *b, int i, double u, double v)
{
    return __builtin_fabs(u * b->a[i][0] + v * b->a[3][0]) * b->e[0] + __builtin_fabs(u * b->a[i][1] + v * b->a[3][1]) * b->e[1] +
           __builtin_fabs(u * b->a[i][2] + v * b->a[3][2]) * b->e[2];
}

/* the spread of row i alone */
static inline double box_spread1(const struct box_corners *b, int i)
{
    return __builtin_fabs(b->a[i][0]) * b->e[0] + __builtin_fabs(b->a[i][1]) * b->e[1] + __builtin_fabs(b->a[i][2]) * b->e[2];
}

/* The depth key of a draw call from the corner of its box that is the nearest to the eye: 1 - z / w as a float with 8
 * bits of mantissa (0.4 % of the distance), 0 is the nearest. w and z grow both with the distance, thus their smallest
 * values are at the same corner. The key is only for the sequence: a bad key costs no correctness. */
static uint16_t box_key(const struct box_corners *b)
{
    const double w = b->c[3] - box_spread1(b, 3), z = b->c[2] - box_spread1(b, 2);
    union { float f; uint32_t u; } v;
    if (!(w > 0.))
        return 0;   /* the box goes behind the eye */
    if (!(w - z > 0.))
        return 0xFFFFu;
    v.f = (float)((w - z) / w);
    return (uint16_t)(0xFFFFu - (v.u >> 15));
}

/* All 8 corners of the box are outside the same plane of the view volume: then each vertex is outside of it (the
 * conditions are linear in the homogeneous coordinates) and the draw call makes no entries on both paths. The
 * planes of x and y are linear in x, y, w, thus the test is also valid for corners behind the eye (w <= 0). The
 * view bits of a valid vertex come from its rounded position: the second plane, 1/16 pixel outside, makes sure that
 * the rounding (1/32 pixel) does not put a vertex on the border. */
static int box_outside(const struct sgl_ctx *c, const struct box_corners *b)
{
    const double lim = 140737488355328.0;   /* 2^47: beyond it the matrix product saturates */
    const double tol = 8.0, txy = 4096.0 * 65536.0;
    double hx = (double)c->xo.hx, hy = (double)c->xo.hy;
    for (int i = 0; i < 4; i++) {   /* each corner in the range */
        double s = box_spread1(b, i);
        if (!(b->c[i] + s < lim && b->c[i] - s > -lim))
            return 0;
    }
    const double x = b->c[0], y = b->c[1], z = b->c[2], w = b->c[3];
    if (z + w + box_spread(b, 2, 1.0, 1.0) < -tol)
        return 1;
    if (z - w - box_spread(b, 2, 1.0, -1.0) > tol)
        return 1;
    if (x * 65536.0 + hx * w + box_spread(b, 0, 65536.0, hx) < -txy &&
        x * 65536.0 + (hx + 4096.0) * w + box_spread(b, 0, 65536.0, hx + 4096.0) < -txy)
        return 1;
    if (x * 65536.0 - hx * w - box_spread(b, 0, 65536.0, -hx) > txy &&
        x * 65536.0 - (hx + 4096.0) * w - box_spread(b, 0, 65536.0, -(hx + 4096.0)) > txy)
        return 1;
    if (y * 65536.0 + hy * w + box_spread(b, 1, 65536.0, hy) < -txy &&
        y * 65536.0 + (hy + 4096.0) * w + box_spread(b, 1, 65536.0, hy + 4096.0) < -txy)
        return 1;
    if (y * 65536.0 - hy * w - box_spread(b, 1, 65536.0, -hy) > txy &&
        y * 65536.0 - (hy + 4096.0) * w - box_spread(b, 1, 65536.0, -(hy + 4096.0)) > txy)
        return 1;
    return 0;
}

/* Each vertex of the box is in front of the near plane, behind the far plane and in the guard band: no triangle
 * of the draw call needs the CPU clip. */
static int box_ok(const struct sgl_ctx *c, const struct box_corners *b)
{
    /* wmin: margin for the rounding of the matrix product (below 2 LSB). With w >= 2^14, a vertex differs by less
     * than 1 pixel from the linear value of the corners, inside the margin of the guard band (32 pixels). The software
     * path has the same arithmetic, thus a larger wmin gives no better precision. The matrix is scaled by its
     * largest entry (often the translation): a large wmin sends objects with a far origin to the software path. */
    const double wmin = 16384.0, lim = 70368744177664.0;   /* 2^46 */
    /* guard band of sgpu_xf_outcode: 32 pixels inside the vertex range of the setup, 28.4 */
    double glo = (double)SGPU_XF_VMIN + 32 * 16, ghi = (double)SGPU_XF_VMAX + 1 - 32 * 16;
    double lx = glo - c->xo.ox, rx = ghi - c->xo.ox, ly = glo - c->xo.oy, ry = ghi - c->xo.oy;
    const double x = b->c[0], y = b->c[1], z = b->c[2], w = b->c[3], sw = box_spread1(b, 3);
    if (!(w - sw >= wmin + 2.0 && z + w - box_spread(b, 2, 1.0, 1.0) >= 8.0 && w - z - box_spread(b, 2, -1.0, 1.0) >= 8.0))
        return 0;
    for (int i = 0; i < 3; i++) {
        double s = box_spread1(b, i);
        if (!(b->c[i] + s < lim && b->c[i] - s > -lim))
            return 0;
    }
    if (!(w + sw < lim))
        return 0;
    /* 16 x >= lo w and 16 x <= hi w, with 2 LSB of x and w */
    double gx = 2.0 * (16.0 + 131072.0);
    return x * 16.0 - lx * w - box_spread(b, 0, 16.0, -lx) >= gx && x * 16.0 - rx * w + box_spread(b, 0, 16.0, -rx) <= -gx &&
           y * 16.0 - ly * w - box_spread(b, 1, 16.0, -ly) >= gx && y * 16.0 - ry * w + box_spread(b, 1, 16.0, -ry) <= -gx;
}

/* box_outside and box_ok of a box with short ways for the usual cases, the results are the same: BOX_OUT (box_outside),
 * BOX_IN (not box_outside, box_ok), or 0. */
#define BOX_OUT 1
#define BOX_IN  2
static int box_class_(const struct sgl_ctx *c, const int32_t lo[3], const int32_t hi[3], const struct box_corners *b)
{
    uint32_t mag = 0;
    for (int j = 0; j < 3; j++)
        mag |= (uint32_t)(lo[j] ^ (lo[j] >> 31)) | (uint32_t)(hi[j] ^ (hi[j] >> 31));
    if (mag >> 29)
        goto slow;
    /* positions below 2^29, entries of the matrix below 2^31: |X| to |W| are below 3 2^44 + 2^31 in the box, the range
     * checks of box_outside and box_ok are true */
    const double x = b->c[0], y = b->c[1], z = b->c[2], w = b->c[3], txy = 4096.0 * 65536.0;
    const double hx = (double)c->xo.hx, hy = (double)c->xo.hy;
    const double w0 = w - box_spread1(b, 3);
    const double ax = (__builtin_fabs(x) + box_spread1(b, 0)) * 65536.0, ay = (__builtin_fabs(y) + box_spread1(b, 1)) * 65536.0;
    if (w0 > 0. && ax < hx * w0 && ay < hy * w0) {
        /* all of the box inside the four side planes. The guard band: 16 x >= lx w + gx and 16 x <= rx w - gx (box_ok) are
         * true if 16 |x| + gx <= (limit) w with the smallest limit; |x| / w < hx / 65536 */
        const double glo = (double)SGPU_XF_VMIN + 32 * 16, ghi = (double)SGPU_XF_VMAX + 1 - 32 * 16;
        const double gx = 2.0 * (16.0 + 131072.0), kx = hx * (1.0 / 4096.0), ky = hy * (1.0 / 4096.0);
        if (w0 >= 16386.0 && (c->xo.ox - glo - kx) * w0 > gx && (ghi - c->xo.ox - kx) * w0 > gx &&
            (c->xo.oy - glo - ky) * w0 > gx && (ghi - c->xo.oy - ky) * w0 > gx &&
            z + w - box_spread(b, 2, 1.0, 1.0) >= 8.0 && w - z - box_spread(b, 2, -1.0, 1.0) >= 8.0)
            return BOX_IN;
        goto slow;
    }
    /* the side that is the most probable first: an object is mostly outside at the left or at the right */
    if (w0 > 0.) {
        const double s = x < 0. ? 1.0 : -1.0;   /* s x hx' + ...: the mirrored plane */
        if (s * x * 65536.0 + hx * w + box_spread(b, 0, s * 65536.0, hx) < -txy &&
            s * x * 65536.0 + (hx + 4096.0) * w + box_spread(b, 0, s * 65536.0, hx + 4096.0) < -txy)
            return BOX_OUT;
    }
slow:
    return box_outside(c, b) ? BOX_OUT : box_ok(c, b) ? BOX_IN : 0;
}

static int box_class(const struct sgl_ctx *c, const int32_t lo[3], const int32_t hi[3], const struct box_corners *b)
{
    const int r = box_class_(c, lo, hi, b);
#ifdef SGPUGL_BOX_CHECK
    if (r != (box_outside(c, b) ? BOX_OUT : box_ok(c, b) ? BOX_IN : 0)) {
        fprintf(stderr, "sgpuGL: SGPUGL_BOX_CHECK: the short way differs (%d)\n", r);
        abort();
    }
#endif
    return r;
}

/* ------------------------------------------- cache of the vertex records -- */
/* The records of a draw call whose arrays all come from buffer objects change only if a buffer or the state in the
 * key changes. The cache keeps them with their box and alpha: no vertex fetch and no conversion for static
 * geometry. The compare mode (hwsim, SGPU_XF_COMPARE) checks it: the software path fetches each vertex again. */
#define REC_SETS  1024u   /* a set of records for each color of a mesh that is drawn with many constant colors */
#define REC_WAYS  4u
#define REC_SEEN  4096u   /* colors of meshes that were drawn once (a hash for each) */
#define REC_VOL   1024u   /* client arrays that change at each use */
#define VOL_STALE 3u
#define VOL_HALF  ((size_t)2 << 20)   /* the most bytes of changing client arrays in a frame that go to rec_mem directly */
#define REC_BYTES ((size_t)24 << 20)   /* the most record bytes of the cache */
#define REC_SHADOW ((size_t)32 << 20)  /* the most bytes of client array sources with hashes (as for copies) */

struct rec_key {
    struct {
        uint32_t buffer, version, size, type, stride;
        uintptr_t offset;
    } a[3];                    /* position, normal, color (0: not read) */
    uint32_t lo, nrec;
    uint32_t state;            /* lighting, normalize, color material, material alpha */
    int32_t color[4], normal[3];   /* the current values that replace a missing array */
};

struct rec_entry {
    struct rec_key key;
    uint32_t hash;             /* rec_hash(&key) */
    uint32_t *rec;             /* the copy in the host memory, or NULL */
    uint32_t bus;              /* the bus address of the records that stay (c->be->rec_mem), or 0 */
    size_t off;                /* their offset in rec_mem */
    uint64_t frame;            /* the frame of the last use: its records must stay until the submit */
    int32_t lo[3], hi[3];
    unsigned alpha;
    int alpha_ok;
    uint64_t used;
    uint32_t rgba;             /* const color keys (state bit 4): the color word of the records */
    uint64_t *shadow;          /* client arrays: the hashes of the source bytes the records were made from (src_hash_make,
                                * verified at each use) */
    size_t shadow_len;         /* the number of these source bytes */
};

struct sgl_xf_cache {
    struct rec_entry e[REC_SETS][REC_WAYS];
    size_t bytes;              /* of the copies in the host memory */
    size_t shadow_bytes;       /* of the sources of client arrays with hashes */
    size_t head;               /* next free offset of rec_mem (ring) */
    unsigned long hits, stale_hits, misses, uncached, patched;   /* statistics of the lookups */
    unsigned long wraps, refused;   /* of the ring: wrap arounds, allocations refused by a pinned range */
    /* the range in rec_mem of the entry with the same index (end 0: none): a small table for the search */
    struct { uint32_t off, end; } span[REC_SETS * REC_WAYS];
    /* the entries in rec_mem in the sequence of their offsets (index + 1, 0: none); cur: the first one from head on */
    uint16_t next[REC_SETS * REC_WAYS + 1u], prev[REC_SETS * REC_WAYS + 1u], first, last, cur;
    uint64_t clock;
    uint32_t seen[REC_SEEN];   /* the hash of the key with the color at the last use as a patched copy */
    struct { uint32_t hash; uint8_t stale, probe; } vol[REC_VOL];   /* by rec_hash: stale uses in a row, uses since */
    unsigned long colors, direct;   /* statistics: color entries made, draw calls written to rec_mem directly */
    unsigned long kept, batches;    /* statistics: uses of batches that stay, such batches made (batch_find) */
};

/* rec_mem: the ring of the records that stay, then two halves for the records of client arrays that change at each
 * use (one for the frame that the hardware reads, one for the frame in work) */
static size_t vol_usual(const struct sgl_backend *be)
{
    size_t h = be->rec_size / 6u & ~(size_t)4095;
    return h > VOL_HALF ? VOL_HALF : h;
}

static size_t vol_most(const struct sgl_backend *be) { return be->rec_size / 8u * 3u & ~(size_t)4095; }

static size_t vol_size(const struct sgl_xf_frame *x, const struct sgl_backend *be)
{
    size_t h = x->vbytes ? x->vbytes : vol_usual(be);
    return h > vol_most(be) ? vol_most(be) : h;   /* the back end can set rec_size to 0 */
}

/* the bytes that this frame can use (0 in the frames after a change of the size) */
static size_t vol_half(const struct sgl_xf_frame *x, const struct sgl_backend *be) { return x->vpause ? 0 : vol_size(x, be); }

static size_t ring_size(const struct sgl_xf_frame *x, const struct sgl_backend *be)
{
    size_t h = vol_size(x, be);
    if (x->vpause && x->vold > h)
        h = x->vold > vol_most(be) ? vol_most(be) : x->vold;
    return (be->rec_size - 2u * h) & ~(size_t)63;
}

static void cache_clear(struct sgl_xf_cache *h)
{
    for (unsigned s = 0; s < REC_SETS; s++)
        for (unsigned w = 0; w < REC_WAYS; w++)
            free(h->e[s][w].rec), free(h->e[s][w].shadow);
    h->shadow_bytes = 0;
    memset(h->e, 0, sizeof h->e);
    memset(h->span, 0, sizeof h->span);
    h->first = h->last = h->cur = 0;
    h->bytes = 0;
    h->head = 0;
}

static void split_free(struct sgl_xf_frame *x);

void sgl_xf_cache_free(struct sgl_ctx *c)
{
#ifdef SGPUGL_PROF
    sgl_prof_report();
#endif
    par_stop();
    if (c->xf) {
        split_free(c->xf);
        for (unsigned i = 0; i < SGL_XF_PARTS_N; i++)
            free(c->xf->parts[i].p);
        memset(c->xf->parts, 0, sizeof c->xf->parts);
    }
    if (!c->xf || !c->xf->cache)
        return;
    if (getenv("SGPU_VERBOSE"))
        fprintf(stderr,
                "sgpuGL: record ring: %lu wrap arounds, %lu allocations refused (records of a frame in use); lookups: "
                "%lu hits, %lu misses, %lu stale (client arrays changed), %lu not cacheable, %lu of the hits with another color, "
                "%lu color entries made, %lu changing arrays written directly, %lu batches of leaves made, %lu uses of them\n",
                c->xf->cache->wraps, c->xf->cache->refused, c->xf->cache->hits, c->xf->cache->misses,
                c->xf->cache->stale_hits, c->xf->cache->uncached, c->xf->cache->patched, c->xf->cache->colors,
                c->xf->cache->direct, c->xf->cache->batches, c->xf->cache->kept);
    cache_clear(c->xf->cache);
    free(c->xf->cache);
    c->xf->cache = NULL;
}

/* 0: the draw call cannot use the cache (an array in client memory) */
/* an entry that holds records */
static int entry_used(const struct rec_entry *e) { return e->rec || e->bus; }

static void entry_drop(struct sgl_xf_cache *h, struct rec_entry *e)
{
    const unsigned i = (unsigned)(e - &h->e[0][0]);
    if (h->span[i].end) {
        const uint16_t n = h->next[i + 1u], p = h->prev[i + 1u];
        *(p ? &h->next[p] : &h->first) = n;
        *(n ? &h->prev[n] : &h->last) = p;
        if (h->cur == i + 1u)
            h->cur = n;
        h->span[i].end = 0;
    }
    if (e->rec) {
        h->bytes -= 32u * (size_t)e->key.nrec;
        free(e->rec);
    }
    e->rec = NULL;
    e->bus = 0;
    if (e->shadow) {
        h->shadow_bytes -= e->shadow_len;
        free(e->shadow);
        e->shadow = NULL;
        e->shadow_len = 0;
    }
}

/* drops the copies in the host memory; the entries in rec_mem stay (a draw call of this frame can use them) */
static void drop_copies(struct sgl_xf_cache *h)
{
    for (unsigned s = 0; s < REC_SETS; s++)
        for (unsigned w = 0; w < REC_WAYS; w++)
            if (h->e[s][w].rec) {
                if (h->e[s][w].bus) {   /* the records stay in rec_mem, only the patch copy goes */
                    h->bytes -= 32u * (size_t)h->e[s][w].key.nrec;
                    free(h->e[s][w].rec);
                    h->e[s][w].rec = NULL;
                } else {
                    entry_drop(h, &h->e[s][w]);
                }
            }
}

/* n bytes of rec_mem (a ring): the entries in the range are dropped. A range with records of a frame from `pinned` on
 * (this frame, or the frame that the hardware reads) stays: the next range behind it is taken. -1: no range. The caller
 * calls ring_put before the next ring_alloc. */
static int ring_alloc(struct sgl_xf_cache *h, size_t size, size_t n, uint64_t pinned, size_t *off)
{
    n = (n + 63u) & ~(size_t)63u;
    if (n > size)
        return -1;
    const struct rec_entry *all = &h->e[0][0];
    size_t o = h->head;
    unsigned e = h->cur, t;
    int wrap = 0;
    for (;;) {
        if (o + n > size) {
            if (wrap++) {
                h->refused++;
                return -1;
            }
            o = 0, e = h->first;
            h->wraps++;
        }
        for (t = e; t && h->span[t - 1u].off < o + n && all[t - 1u].frame < pinned; t = h->next[t])
            ;
        if (!t || h->span[t - 1u].off >= o + n)
            break;
        o = (h->span[t - 1u].end + 63u) & ~(size_t)63u;
        e = h->next[t];
    }
    while (e && h->span[e - 1u].off < o + n) {
        t = h->next[e];
        entry_drop(h, &h->e[0][0] + (e - 1u));
        e = t;
    }
    h->cur = (uint16_t)e;
    h->head = o + n;
    *off = o;
    return 0;
}

/* the entry e has the range of the last ring_alloc */
static void ring_put(struct sgl_xf_cache *h, const struct rec_entry *e, size_t off, size_t n)
{
    const unsigned i = (unsigned)(e - &h->e[0][0]) + 1u, c = h->cur, p = c ? h->prev[c] : h->last;
    h->span[i - 1u].off = (uint32_t)off, h->span[i - 1u].end = (uint32_t)(off + n);
    h->next[i] = (uint16_t)c, h->prev[i] = (uint16_t)p;
    *(p ? &h->next[p] : &h->first) = (uint16_t)i;
    *(c ? &h->prev[c] : &h->last) = (uint16_t)i;
}

/* After the submit of a frame. The records of changing client arrays that do not fit into the half of their frame go through
 * the job data: they are copied twice. If VOL_FRAMES frames in a row want more than the half, it grows at the cost of the
 * ring, unless the ring would be too small for the entries of the last frames. If VOL_BACK frames need only the usual
 * size, the half gets this size again. The hardware can still read the last frame: for VOL_PAUSE frames nothing is
 * written into the memory that changes its use. Such a frame uses the job data for all records, and if they do not fit, the
 * software path draws the rest (the picture is the same). */
#define VOL_FRAMES 8u
#define VOL_BACK   256u
#define VOL_PAUSE  3u
static void vol_adapt(struct sgl_xf_frame *x, const struct sgl_backend *be)
{
    const size_t want = x->vwant, now = vol_size(x, be), usual = vol_usual(be);
    struct sgl_xf_cache *h = x->cache;
    x->vwant = 0;
    if (x->vpause) {
        x->vpause--;
        return;
    }
    if (!h || !be->rec_size)
        return;
    x->vgrow = want > now ? x->vgrow + 1u : 0u;
    x->vshrink = now > usual && want <= usual ? x->vshrink + 1u : 0u;
    size_t size = now;
    if (x->vgrow >= VOL_FRAMES) {
        size = (want + want / 4u + 4095u) & ~(size_t)4095;
        size = size > vol_most(be) ? vol_most(be) : size;
        x->vgrow = 0;
    } else if (x->vshrink >= VOL_BACK) {
        size = usual;
        x->vshrink = 0;
    }
    if (size == now)
        return;
    if (size > now) {
        const size_t ring = (be->rec_size - 2u * size) & ~(size_t)63;
        size_t live = 0;
        const struct rec_entry *all = &h->e[0][0];
        for (unsigned i = 0; i < REC_SETS * REC_WAYS; i++)
            if (h->span[i].end && all[i].frame + 64u > x->serial)
                live += h->span[i].end - h->span[i].off;
        if (live + live / 2u > ring)
            return;
        for (unsigned i = 0; i < REC_SETS * REC_WAYS; i++)
            if (h->span[i].end > ring)
                entry_drop(h, &h->e[0][0] + i);
        if (h->head > ring)
            h->head = 0, h->cur = h->first;
    }
    x->vold = now;
    x->vbytes = size;
    x->vpause = VOL_PAUSE;
}

/* The source bytes of the client arrays of a draw call that the records depend on: for each array of the key the
 * range from the first to the last element read (the whole interleaved stride in between); ranges that overlap (the
 * arrays of one interleaved array) are one range, in the first of them. base: the pointers of the three arrays of the
 * call. Returns the total number of bytes; start[] and len[] are filled (len 0: not a client array, or merged). */
static size_t client_spans(const struct rec_key *key, const uint8_t *const base[3], const uint8_t *start[3],
                           size_t len[3])
{
    size_t total = 0;
    for (int j = 0; j < 3; j++) {
        len[j] = 0;
        start[j] = NULL;
        if (!key->a[j].size || key->a[j].buffer)
            continue;
        size_t ts = key->a[j].type == GL_BYTE || key->a[j].type == GL_UNSIGNED_BYTE   ? 1u
                    : key->a[j].type == GL_SHORT || key->a[j].type == GL_UNSIGNED_SHORT ? 2u
                                                                                        : 4u;
        size_t elem = ts * key->a[j].size, stride = key->a[j].stride ? key->a[j].stride : elem;
        start[j] = base[j] + (size_t)key->lo * stride;
        len[j] = (size_t)(key->nrec - 1u) * stride + elem;
    }
    for (int again = 1; again;) {
        again = 0;
        for (int j = 0; j < 3; j++)
            for (int q = j + 1; q < 3; q++)
                if (len[j] && len[q] && start[q] < start[j] + len[j] && start[j] < start[q] + len[q]) {
                    const uint8_t *s0 = start[q] < start[j] ? start[q] : start[j];
                    const uint8_t *e0 = start[q] + len[q] > start[j] + len[j] ? start[q] + len[q] : start[j] + len[j];
                    start[j] = s0, len[j] = (size_t)(e0 - s0);
                    start[q] = NULL, len[q] = 0;
                    again = 1;
                }
    }
    for (int j = 0; j < 3; j++)
        total += len[j];
    return total;
}

static int client_equal_(const struct rec_entry *e, const uint8_t *const base[3]);
static int client_equal(const struct rec_entry *e, const uint8_t *const base[3])
{
    PROF_T(t0);
    int r = client_equal_(e, base);
    PROF_ADD(SGL_P_CEQ, t0);
    return r;
}
static int client_equal_(const struct rec_entry *e, const uint8_t *const base[3])
{
    const uint8_t *start[3];
    size_t len[3];
    client_spans(&e->key, base, start, len);
    return src_hash_equal(e->shadow, start, len);
}

/* the color word of the records of a draw call without a color array (R, G, B, A of the current color) */
static uint32_t cur_rgba(const struct sgl_ctx *c)
{
    return (uint32_t)sgl_to8(c->cur_color[0]) | (uint32_t)sgl_to8(c->cur_color[1]) << 8 |
           (uint32_t)sgl_to8(c->cur_color[2]) << 16 | (uint32_t)sgl_to8(c->cur_color[3]) << 24;
}

static int rec_key_make(const struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t nrec, struct rec_key *key)
{
    memset(key, 0, sizeof *key);
    int client = 0;
    const struct sgl_array *as[3] = { &c->va, k->np ? &c->na : NULL, k->cp ? &c->ca : NULL };
    for (int j = 0; j < 3; j++) {
        if (!as[j])
            continue;
        if (!as[j]->buffer) {
            /* an array in client memory: the key is the pointer, the content is verified at each use */
            if (nrec < 16u || !as[j]->ptr)
                return 0;
            client = 1;
        }
        key->a[j].buffer = as[j]->buffer;
        key->a[j].version = as[j]->buffer ? c->buf[as[j]->buffer].version : 0;
        key->a[j].size = (uint32_t)as[j]->size;
        key->a[j].type = as[j]->type;
        key->a[j].stride = (uint32_t)as[j]->stride;
        key->a[j].offset = (uintptr_t)as[j]->ptr;
    }
    key->lo = k->lo;
    key->nrec = nrec;
    int lit = (c->en & SGL_E_LIGHTING) != 0;
    int cmat = (c->xo.flags & SGPU_XF_O_CMAT) != 0;
    key->state = (uint32_t)lit | (uint32_t)(lit && c->light_norm) << 1 | (uint32_t)(lit && cmat) << 2 |
                 (uint32_t)(lit && !cmat ? c->xo.alpha8 : 0u) << 8 | (uint32_t)client << 3;
    /* no color array: the current color is the same for all vertices and only the color word of the records (the alpha
     * of the draw call) depends on it: not part of the key, a hit with another color patches the word */
    if (!k->cp)
        key->state |= 16u;
    if (lit && !k->np)
        memcpy(key->normal, c->cur_normal, sizeof key->normal);
    return 1;
}

/* a hash of the fields that usually differ between draw calls; the set and a first filter of the entries (the full
 * key is compared after it) */
static uint32_t rec_hash(const struct rec_key *key)
{
    uint32_t h = key->a[0].buffer * 0x9E3779B1u;
    h = (h ^ key->a[0].version) * 0x85EBCA6Bu;
    h = (h ^ (uint32_t)key->a[0].offset) * 0xC2B2AE35u;
    h = (h ^ (key->lo + (key->nrec << 16))) * 0x9E3779B1u;
    h = (h ^ (uint32_t)key->a[2].offset ^ key->state) * 0x85EBCA6Bu;
    return h ^ (h >> 16);
}

/* The indices ix (n bytes) of a buffer object with this version (each change of a buffer gives a new number) in the memory that
 * stays: an entry of the cache as for records (state bit 6), thus the ring keeps it for the frames in flight. The first use makes
 * no entry (the buffer can change in each frame). Returns the bus address, or (size_t)-1: the indices go into the job. */
static size_t idx_stay(struct sgl_ctx *c, const void *ix, size_t n, uint32_t version)
{
    struct sgl_xf_frame *x = c->xf;
    struct sgl_xf_cache *h = x->cache;
    const struct sgl_backend *be = c->be;
    if (!h || !be->rec_size || be->rec_bus < SGL_XF_JOB_BYTES || n < 64u)
        return (size_t)-1;
    struct rec_key key;
    memset(&key, 0, sizeof key);
    key.a[0].version = version;
    key.a[0].offset = (uintptr_t)ix;
    key.lo = (uint32_t)n;
    key.nrec = (uint32_t)((n + 31u) / 32u);
    key.state = 64u;
    const uint32_t hash = rec_hash(&key);
    struct rec_entry *set = h->e[hash % REC_SETS], *victim = NULL;
    for (unsigned w = 0; w < REC_WAYS; w++) {
        struct rec_entry *e = &set[w];
        if (e->hash == hash && e->bus && !memcmp(&e->key, &key, sizeof key)) {
            e->used = ++h->clock;
            e->frame = x->serial;
            return e->bus;
        }
        if (!entry_used(e)) {
            if (!victim || entry_used(victim))
                victim = e;
        } else if (e->frame < x->pinned && (!victim || (entry_used(victim) && e->used < victim->used))) {
            victim = e;
        }
    }
    uint32_t *sn = &h->seen[hash % REC_SEEN];
    if (*sn != hash) {
        *sn = hash;
        return (size_t)-1;
    }
    if (!victim)
        return (size_t)-1;
    entry_drop(h, victim);
    size_t off;
    if (ring_alloc(h, ring_size(x, be), n, x->pinned, &off))
        return (size_t)-1;
    memcpy(be->rec_mem + off, ix, n);
    memset(victim, 0, sizeof *victim);
    victim->key = key;
    victim->hash = hash;
    victim->bus = be->rec_bus + (uint32_t)off;
    victim->off = off;
    victim->used = ++h->clock;
    victim->frame = x->serial;
    ring_put(h, victim, off, n);
    return victim->bus;
}

/* the records of a part of the vertices of a draw call, in order and write only (rec can be write-combined memory) */
#define REC_MIN 64u    /* the smallest part of a loop over records */
struct conv {
    struct sgl_ctx *c;
    const struct sgl_xf_call *k;
    uint32_t *rec;
    int fast;
    struct conv_box {
        int32_t lo[3], hi[3];
        unsigned a;
        int a_ok;
    } r[PAR_PARTS];
};

static void convert_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct conv *v = arg;
    struct sgl_ctx *c = v->c;
    const struct sgl_xf_call *k = v->k;
    struct conv_box r;
    if (v->fast && sgl_xf_records_fast(c, k->vp, k->np, k->cp, k->lo + i0, i1 - i0, v->rec + 8u * (size_t)i0, r.lo, r.hi,
                                       &r.a, &r.a_ok)) {
        v->r[part] = r;
        return;
    }
    r.a = 0, r.a_ok = 1;
    for (int j = 0; j < 3; j++)
        r.lo[j] = INT32_MAX, r.hi[j] = INT32_MIN;
    for (uint32_t i = i0; i < i1; i++) {
        uint32_t w[8];
        unsigned av = sgl_xf_record(c, k->vp, k->np, k->cp, k->lo + i, w);
        memcpy(v->rec + 8u * (size_t)i, w, sizeof w);
        if (i == i0)
            r.a = av;
        else if (av != r.a)
            r.a_ok = 0;
        for (int j = 0; j < 3; j++) {
            int32_t q = (int32_t)w[j];
            r.lo[j] = q < r.lo[j] ? q : r.lo[j];
            r.hi[j] = q > r.hi[j] ? q : r.hi[j];
        }
    }
    v->r[part] = r;
}

static int xf_fast(void)
{
    static int fast = -1;
    if (fast < 0) {
        const char *e = getenv("SGPU_XF_FAST");   /* 0: the general vertex fetch (test) */
        fast = !(e && e[0] == '0');
    }
    return fast;
}

/* the records of the draw call from its arrays, with the box of the positions, the alpha of the first vertex and whether
 * all alpha values are equal */
static void convert(struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t nrec, uint32_t *rec, int32_t bl[3],
                    int32_t bh[3], unsigned *alpha, int *alpha_ok)
{
    struct conv v;
    v.c = c, v.k = k, v.rec = rec, v.fast = xf_fast();
    unsigned parts = par_run(nrec, REC_MIN, convert_part, &v);
    memcpy(bl, v.r[0].lo, sizeof v.r[0].lo);
    memcpy(bh, v.r[0].hi, sizeof v.r[0].hi);
    *alpha = v.r[0].a;
    *alpha_ok = v.r[0].a_ok;
    for (unsigned p = 1; p < parts; p++) {
        for (int j = 0; j < 3; j++) {
            bl[j] = v.r[p].lo[j] < bl[j] ? v.r[p].lo[j] : bl[j];
            bh[j] = v.r[p].hi[j] > bh[j] ? v.r[p].hi[j] : bh[j];
        }
        *alpha_ok &= v.r[p].a_ok && v.r[p].a == v.r[0].a;
    }
}

/* The records of the vertices lo .. lo + nrec - 1, with the box of the positions, the alpha and whether all alpha
 * values are equal. *vaddr gets the address for the descriptor: the offset in the data of the job, or the bus
 * address of records that stay in rec_mem. Returns 0, or -1 if the job data is full. */
static int make_records_(struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t nrec, uint32_t *vaddr, int32_t bl[3],
                        int32_t bh[3], unsigned *alpha, int *alpha_ok);
static int make_records(struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t nrec, uint32_t *vaddr, int32_t bl[3],
                        int32_t bh[3], unsigned *alpha, int *alpha_ok)
{
    PROF_T(t0);
    int r = make_records_(c, k, nrec, vaddr, bl, bh, alpha, alpha_ok);
    PROF_ADD(SGL_P_MAKE, t0);
    return r;
}
static int make_records_(struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t nrec, uint32_t *vaddr, int32_t bl[3],
                        int32_t bh[3], unsigned *alpha, int *alpha_ok)
{
    struct sgl_xf_frame *x = c->xf;
    struct sgl_xf_cache *h = x->cache;
    const struct sgl_backend *be = c->be;
    struct rec_key key;
    uint32_t hash = 0;
    struct rec_entry *victim = NULL, *stale = NULL;
    const uint8_t *const base[3] = { (const uint8_t *)k->vp, (const uint8_t *)k->np, (const uint8_t *)k->cp };
    int cacheable = rec_key_make(c, k, nrec, &key);
    if (cacheable && !h)
        h = x->cache = calloc(1, sizeof *h);
    if (cacheable)
        hash = rec_hash(&key);
    if (cacheable && h && (key.state & 8u) && h->vol[hash % REC_VOL].hash == hash &&
        h->vol[hash % REC_VOL].stale >= VOL_STALE) {
        /* These client arrays changed at each of the last uses: no copy of them, no compare, no host copy of the
         * records: they go to rec_mem directly, in the half of this frame. Two uses of 64 take the usual path: the
         * first makes the copy, the second sees whether the arrays still change. */
        uint8_t *pr = &h->vol[hash % REC_VOL].probe;
        *pr = (uint8_t)((*pr + 1u) & 63u);
        size_t half = vol_half(x, be), n = 32u * (size_t)nrec;
        x->vwant += (n + 63u) & ~(size_t)63u;
        if (*pr < 62u && be->rec_bus >= SGL_XF_JOB_BYTES && x->vpos + n <= half) {
            size_t off = ring_size(x, be) + x->vhalf * half + x->vpos;
            PROF_T(t0);
            convert(c, k, nrec, (uint32_t *)(void *)(be->rec_mem + off), bl, bh, alpha, alpha_ok);
            PROF_ADD(SGL_P_DIRECT, t0);
            x->vpos += (n + 63u) & ~(size_t)63u;
            *vaddr = be->rec_bus + (uint32_t)off;
            h->direct++;
            return 0;
        }
    }
    /* a mesh with a constant color: the records with this color */
    uint32_t now = 0, chash = 0;
    struct rec_key ckey;
    struct rec_entry *cvictim = NULL;
    if (cacheable && h && (key.state & (8u | 16u)) == 16u) {
        now = cur_rgba(c);
        ckey = key;
        ckey.state |= 32u;
        ckey.color[0] = (int32_t)now;
        chash = (hash ^ now) * 0x9E3779B1u;
        chash ^= chash >> 15;
        struct rec_entry *set = h->e[chash % REC_SETS];
        for (unsigned w = 0; w < REC_WAYS; w++) {
            struct rec_entry *e = &set[w];
            if (e->hash == chash && e->bus && !memcmp(&e->key, &ckey, sizeof ckey)) {
                *vaddr = e->bus;
                e->used = ++h->clock;
                e->frame = x->serial;
                h->hits++;
                memcpy(bl, e->lo, sizeof e->lo);
                memcpy(bh, e->hi, sizeof e->hi);
                *alpha = e->alpha;
                *alpha_ok = e->alpha_ok;
                return 0;
            }
            if (!entry_used(e)) {
                if (!cvictim || entry_used(cvictim))
                    cvictim = e;
            } else if (e->frame < x->pinned && (!cvictim || (entry_used(cvictim) && e->used < cvictim->used))) {
                cvictim = e;
            }
        }
        /* the second use of this color: an entry for it (below); the first use patches a copy, thus a color that
         * changes in each frame makes no entries */
        uint32_t *sn = &h->seen[chash % REC_SEEN];
        if (*sn != chash) {
            *sn = chash;
            cvictim = NULL;
        }
    }
    if (cacheable && (key.state & 8u) && h && h->shadow_bytes > REC_SHADOW) {
        /* too many source copies: drop those of entries that no frame in flight uses */
        struct rec_entry *all = &h->e[0][0];
        for (unsigned i = 0; i < REC_SETS * REC_WAYS; i++)
            if (all[i].shadow && all[i].frame < x->pinned)
                entry_drop(h, &all[i]);
        if (h->shadow_bytes > REC_SHADOW)
            cacheable = 0;
    }
    if (cacheable) {
        if (h) {
            struct rec_entry *set = h->e[hash % REC_SETS];
            for (unsigned w = 0; w < REC_WAYS; w++) {
                struct rec_entry *e = &set[w];
                if (e->hash == hash && entry_used(e) && !memcmp(&e->key, &key, sizeof key)) {
                    if ((key.state & 8u) && !client_equal(e, base)) {
                        /* the same arrays with other content: its records are stale; replace them if no frame in
                         * flight uses them */
                        h->stale_hits++;
                        if (h->vol[hash % REC_VOL].hash != hash) {
                            h->vol[hash % REC_VOL].hash = hash;
                            h->vol[hash % REC_VOL].stale = h->vol[hash % REC_VOL].probe = 0;
                        }
                        if (h->vol[hash % REC_VOL].stale < VOL_STALE)
                            h->vol[hash % REC_VOL].stale++;
                        if (e->frame < x->pinned)
                            stale = e;
                        continue;
                    }
                    int patch = 0;
                    if (key.state & 16u) {
                        now = cur_rgba(c);
                        patch = now != e->rgba;
                    }
                    if (patch && !e->rec) {
                        /* another color and no host copy to patch: make the records again */
                        if (e->frame < x->pinned)
                            stale = e;
                        continue;
                    }
                    if (key.state & 8u)
                        h->vol[hash % REC_VOL].stale = 0;
                    unsigned al = (key.state & 16u) && !((key.state & 1u) && !(key.state & 4u)) ? now >> 24 : e->alpha;
                    size_t coff;
                    if (patch && cvictim && cvictim != e && be->rec_size && be->rec_bus >= SGL_XF_JOB_BYTES) {
                        /* the ring can drop entries: the base entry must stay for the copy below */
                        uint64_t fr = e->frame;
                        e->frame = x->serial;
                        entry_drop(h, cvictim);
                        if (!ring_alloc(h, ring_size(x, be), 32u * (size_t)nrec, x->pinned, &coff)) {
                            uint32_t *d = (uint32_t *)(void *)(be->rec_mem + coff);
                            for (uint32_t i = 0; i < nrec; i++) {   /* write only, in order */
                                uint32_t r[8];
                                memcpy(r, e->rec + 8u * i, sizeof r);
                                r[5] = now;
                                memcpy(d + 8u * i, r, sizeof r);
                            }
                            cvictim->key = ckey;
                            cvictim->hash = chash;
                            cvictim->rec = NULL;
                            cvictim->bus = be->rec_bus + (uint32_t)coff;
                            cvictim->off = coff;
                            cvictim->rgba = now;
                            memcpy(cvictim->lo, e->lo, sizeof e->lo);
                            memcpy(cvictim->hi, e->hi, sizeof e->hi);
                            cvictim->alpha = al;
                            cvictim->alpha_ok = e->alpha_ok;
                            cvictim->used = ++h->clock;
                            cvictim->frame = x->serial;
                            ring_put(h, cvictim, coff, 32u * (size_t)nrec);
                            *vaddr = cvictim->bus;
                            h->colors++;
                        } else {
                            e->frame = fr;
                            goto patch_copy;
                        }
                    } else if (e->bus && !patch) {
                        *vaddr = e->bus;
                    } else {
                    patch_copy:;
                        size_t ro = data_alloc(x, 32u * (size_t)nrec, 64);
                        if (ro == (size_t)-1)
                            return -1;
                        uint32_t *d = (uint32_t *)(void *)(x->data + ro);
                        memcpy(d, e->rec, 32u * (size_t)nrec);
                        if (patch)
                            for (uint32_t i = 0; i < nrec; i++)
                                d[8u * i + 5u] = now;
                        *vaddr = (uint32_t)ro;
                        if (patch)
                            h->patched++;
                    }
                    e->used = ++h->clock;
                    e->frame = x->serial;
                    h->hits++;
                    memcpy(bl, e->lo, sizeof e->lo);
                    memcpy(bh, e->hi, sizeof e->hi);
                    /* the alpha is that of the current color unless light without color material gives the material
                     * alpha */
                    *alpha = al;
                    *alpha_ok = e->alpha_ok;
                    return 0;
                }
                /* the victim: a free entry, else the oldest one whose records need not stay */
                if (!entry_used(e)) {
                    if (!victim || entry_used(victim))
                        victim = e;
                } else if (e->frame < x->pinned && (!victim || (entry_used(victim) && e->used < victim->used))) {
                    victim = e;
                }
            }
        }
    }
    if (h)
        cacheable ? h->misses++ : h->uncached++;
    size_t nb = x->nbytes;
    size_t ro = data_alloc(x, 32u * (size_t)nrec, 64);
    if (ro == (size_t)-1)
        return -1;
    uint32_t *rec = (uint32_t *)(void *)(x->data + ro);
    *vaddr = (uint32_t)ro;
    unsigned a;
    int a_ok;
    PROF_T(tc0);
    convert(c, k, nrec, rec, bl, bh, &a, &a_ok);
    PROF_ADD(SGL_P_CONV, tc0);
    *alpha = a;
    *alpha_ok = a_ok;
    if (stale)
        victim = stale;
    if (!victim)
        return 0;
    uint64_t *shadow = NULL;
    size_t shadow_len = 0;
    if (key.state & 8u) {
        const uint8_t *start[3];
        size_t len[3];
        shadow_len = client_spans(&key, base, start, len);
        if (h->shadow_bytes + shadow_len > REC_SHADOW && !stale)
            return 0;
        PROF_T(ts0);
        shadow = malloc((src_nblk(len) ? src_nblk(len) : 1u) * sizeof *shadow);
        if (!shadow)
            return 0;
        src_hash_make(shadow, start, len);
        PROF_ADD(SGL_P_SHADOW, ts0);
    }
    entry_drop(h, victim);
    size_t off;
    if (be->rec_size && be->rec_bus >= SGL_XF_JOB_BYTES &&
        !ring_alloc(h, ring_size(x, be), 32u * (size_t)nrec, x->pinned, &off)) {
        /* the records go to the memory that stays: this draw call and the next frames use them there */
        PROF_T(tr0);
        memcpy(be->rec_mem + off, rec, 32u * (size_t)nrec);
        PROF_ADD(SGL_P_RINGCPY, tr0);
        victim->bus = be->rec_bus + (uint32_t)off;
        victim->off = off;
        if (key.state & 16u) {
            /* a draw call with another color patches a copy of these records: keep a copy in the host memory */
            if (h->bytes + 32u * (size_t)nrec > REC_BYTES)
                drop_copies(h);
            victim->rec = malloc(32u * (size_t)nrec);
            if (victim->rec) {
                memcpy(victim->rec, rec, 32u * (size_t)nrec);
                h->bytes += 32u * (size_t)nrec;
            }
        }
        ring_put(h, victim, off, 32u * (size_t)nrec);
        *vaddr = victim->bus;
        data_rewind(x, nb);
    } else {
        if (h->bytes + 32u * (size_t)nrec > REC_BYTES)
            drop_copies(h);
        victim->rec = malloc(32u * (size_t)nrec);
        if (!victim->rec) {
            free(shadow);
            return 0;
        }
        memcpy(victim->rec, rec, 32u * (size_t)nrec);
        h->bytes += 32u * (size_t)nrec;
    }
    victim->key = key;
    victim->hash = hash;
    victim->shadow = shadow;
    victim->shadow_len = shadow_len;
    victim->rgba = cur_rgba(c);
    h->shadow_bytes += shadow_len;
    memcpy(victim->lo, bl, sizeof victim->lo);
    memcpy(victim->hi, bh, sizeof victim->hi);
    victim->alpha = a;
    victim->alpha_ok = a_ok;
    victim->used = ++h->clock;
    victim->frame = x->serial;
    return 0;
}

/* the state of a draw call that the unit does not do: the reason SGL_XF_FB_*, or -1. ntri triangles from order on. */
static int xf_state(struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t order, unsigned ntri, int *dz)
{
    struct sgl_xf_frame *x = c->xf;
    const struct sgpu_xf_hw *hw = &x->hw;
    if (k->depth_order) {
        x->depth_seen = 1;
        if (x->hw_dz)
            x->tie = 1;
        return SGL_XF_FB_DEPTH_ORDER;
    }
    if (c->view_clip)
        return SGL_XF_FB_VIEW;
    if (x->order_sat)
        return SGL_XF_FB_ORDER;
    uint64_t o1 = k->per_prim ? (uint64_t)order + ntri - 1u : (uint64_t)order;
    /* The last order (SGL_ORDER_MAX) is not given to the unit: the CPU path saturates at it, and the CPU entries are
     * before the ITRI units in the unsorted list. A CPU entry of a later draw call would come before an ITRI unit of
     * an earlier draw call with the same order. */
    if (o1 >= SGL_ORDER_MAX) {
        x->order_sat = 1;
        return SGL_XF_FB_ORDER;
    }
    *dz = o1 >= 0x1000u && order <= 0x3FFFu;   /* the orders of the depth order (0x1000 + key) */
    if (*dz && x->depth_seen)
        return SGL_XF_FB_ORDER;
    int lit = (c->en & SGL_E_LIGHTING) != 0;
    if (lit && (!c->light_hw || !hw->light_v || c->xo.nlights > hw->lights))
        return SGL_XF_FB_LIGHT;
    if (lit && (c->xo.flags & SGPU_XF_O_TWO_SIDE) && !hw->two_side)
        return SGL_XF_FB_LIGHT;
    if (!(c->caps & SGPU_CAPS_HW_SETUP) || ((k->zflags || k->smooth) && !(c->caps & SGPU_CAPS_TRI_ZG)))
        return SGL_XF_FB_SETUP;
    if (c->va.size == 4)
        return SGL_XF_FB_ARRAY;
    return -1;
}

static unsigned xf_banks(const struct sgl_ctx *c)
{
    return (c->en & SGL_E_LIGHTING) && (c->xo.flags & SGPU_XF_O_TWO_SIDE) ? 2u : 1u;
}

/* the units of a triangle of the draw call in the sorted list, at most */
static unsigned xf_tri_units(const struct sgl_xf_call *k)
{
    return 3u + ((k->zflags & SGPU_F_Z) ? 1u : 0u) + (k->smooth ? 3u : 0u);
}

static unsigned xf_max_banks(void)
{
    static unsigned n;
    if (!n) {
        const char *e = getenv("SGPU_XF_BANKS");   /* test: the number of banks, 1 .. 8 */
        n = e && *e ? (unsigned)strtoul(e, NULL, 0) : SGPU_VB_BANKS;
        n = n < 1 ? 1 : n > SGPU_VB_BANKS ? SGPU_VB_BANKS : n;
    }
    return n;
}

/* The room of a draw call of nrec records, count indices and ntri triangles (the vertex store, the bank, the list, the
 * job region): the reason SGL_XF_FB_* or -1; *xe gets the estimate of the units after the sort. XF_DROP: the list is
 * full, the draw call cannot be drawn on either path (the software path needs the same units). */
#define XF_DROP (-2)
static int xf_room(const struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t nrec, unsigned count, unsigned ntri,
                   size_t *xe)
{
    const struct sgl_xf_frame *x = c->xf;
    uint32_t banks = xf_banks(c);
    if (nrec > (1u << x->hw.vstore_log2) || banks * nrec > SGL_XF_BANK_RECS ||
        (x->bank - x->b0[x->nb] + banks * nrec > SGL_XF_BANK_RECS && x->nb + 1u >= xf_max_banks()))
        return SGL_XF_FB_SIZE;
    /* the list buffer: the CPU part now, the expanded units of the job and of this draw call, END */
    size_t xu = (size_t)ntri * xf_tri_units(k);
    *xe = xu;
    if (x->soft && c->be->xf_fill > 0.f && !c->xf_compare &&
        (float)(c->units - x->excl_units) + (float)(x->xworst + xu) * c->be->xf_fill >
            (float)SGL_XF_LIST_BUDGET(sgl_list_units(c->be)))
        return XF_DROP;
    if (x->soft) {
        float share = c->be->xf_survive * 1.25f + .02f;   /* a margin for a change of the view */
        if (share < 1.f)
            *xe = (size_t)((float)xu * share) + 1u;
    } else if (c->units - x->excl_units + x->xunits + xu + 1u > sgl_list_units(c->be)) {
        return SGL_XF_FB_SIZE;   /* the worst case: each triangle survives (no measurement yet) */
    }
    /* the job region: this draw call at most (records, indices, descriptor, its bank records) */
    if (sgl_xf_bytes(x) + 32u * nrec + 2u * count + 64u + 8u + SGPU_XF_DESC_WORDS * 16u + 64u + 16u * banks * nrec + 16u * ntri >
        SGL_XF_JOB_BYTES)
        return SGL_XF_FB_MEM;
    return -1;
}

static int xf_range_ok(const struct sgl_ctx *c, const int32_t bl[3], const int32_t bh[3])
{
    unsigned cw = c->xf->hw.coord_w;
    if (cw < 32) {
        int32_t m = (int32_t)(1u << (cw - 1)) - 1;
        for (int j = 0; j < 3; j++)
            if (bh[j] > m || bl[j] < -m - 1)
                return 0;
    }
    return 1;
}

/* the descriptor of a draw call: records at vaddr, n indices at ix (NULL: none) of the type it minus bias. The caller
 * restores x->nbytes on a reason SGL_XF_FB_*; -1: done. a: the alpha of all vertices; va: each vertex has its own. */
void sgl_xf_set_caps3(struct sgl_ctx *c, int raster, int fog, int fog_exp, int pofs, int copy)
{
    if (c->xf) {
        c->xf->hw.raster = (unsigned)!!raster, c->xf->hw.fog = (unsigned)!!fog, c->xf->hw.fog_exp = (unsigned)!!fog_exp;
        c->xf->hw.pofs = (unsigned)!!pofs, c->xf->hw.copy = (unsigned)!!copy;
    }
}

/* draw calls of the unit with raster fields: preserve, logic, blend code, stencil, scissor; with fog, with fog
 * GL_EXP or GL_EXP2 (sgpugl_xf_check) */
static unsigned xf_raster_n[7];

static void xf_raster_count(const struct sgl_xf_call *k)
{
    xf_raster_n[0] += (k->rword >> 23 & 0xFu) != 0;
    xf_raster_n[1] += (k->rcont & 0x1Fu) != 0;
    xf_raster_n[2] += (k->rcont >> 5 & 0x7Fu) != 0;
    xf_raster_n[3] += (k->rcont >> 13 & 0x7FFu) != 0;
    xf_raster_n[4] += (k->rword >> 22 & 1u) != 0;
}

void sgl_xf_raster_counts(unsigned n[7])
{
    memcpy(n, xf_raster_n, sizeof xf_raster_n);
}

static int xf_desc(struct sgl_ctx *c, const struct sgl_xf_call *k, uint32_t vaddr, uint32_t nrec, unsigned prim,
                   const void *ix, unsigned it, unsigned n, uint32_t bias, uint32_t order, unsigned a, int va,
                   size_t xe, int dz, int clip)
{
    struct sgl_xf_frame *x = c->xf;
    int lit = (c->en & SGL_E_LIGHTING) != 0;
    if (k->raster && lit && c->xo.nlights > 7u)
        return SGL_XF_FB_LIGHT;   /* the raster words are the words of light 7 (before any allocation) */
    size_t io = 0;
    PROF_T(ti0);
    if (ix) {
        size_t nb = (size_t)n * (it == SGPU_XF_IDX_U8 ? 1u : 2u);
        /* the indices of the draw call (not those that mesh_draw made) from a buffer object */
        io = x->idx_bus ? x->idx_bus   /* they are in rec_mem (mesh_draw) */
             : idx_data(c, ix, nb, ix == k->ix && c->element_buffer ? c->buf[c->element_buffer].version : 0u);
        if (io == (size_t)-1)
            return SGL_XF_FB_MEM;
    }
    PROF_ADD(SGL_P_IDX, ti0);
    PROF_T(tp0);
    const int ext2 = lit && c->xo.full_mask, ext = (lit && (c->xo.spec_mask || ext2)) || c->xo.fog;
    const unsigned slots = ext2 ? 4u : ext ? 2u : 1u;   /* descriptor, EXT, 2 x EXT2 */
    uint32_t *w = desc_alloc(x, slots);
    if (!w)
        return SGL_XF_FB_MEM;
    /* the descriptor */
    struct sgpu_xf_desc d;   /* without d.o: the object fields come from c->xo (no copy), changed until the end of pack */
    memset((char *)&d + sizeof d.o, 0, sizeof d - sizeof d.o);
    _Static_assert(offsetof(struct sgpu_xf_desc, o) == 0, "o is the first field of sgpu_xf_desc");
    struct sgpu_xf_obj *o = &c->xo;
    const uint32_t o_flags = o->flags, o_shin = o->shin;
    const uint8_t o_nlights = o->nlights, o_spec = o->spec_mask;
    o->flags &= SGPU_XF_O_FRONT_CW | SGPU_XF_O_CULL_BACK | SGPU_XF_O_CULL_FRONT |
                (lit ? (SGPU_XF_O_LIGHT_V | SGPU_XF_O_CMAT | SGPU_XF_O_TWO_SIDE) : 0u);
    if (!lit)
        o->nlights = 0, o->spec_mask = 0, o->shin = 0;   /* an EXT block for the fog only */
    d.ext = (unsigned)ext;
    d.clip = (unsigned)clip;
    const unsigned o_ext2 = o->ext2, o_omode = o->order_mode;
    const uint32_t o_obase = o->order_base, o_omax = o->order_max;
    o->ext2 = (unsigned)ext2;
    o->order_mode = k->per_prim ? SGPU_XF_ORDER_INDEX : SGPU_XF_ORDER_CONST;
    o->order_base = order;
    o->order_max = SGL_ORDER_MAX;
    d.rec_type = SGPU_XF_REC_PNC32;
    d.prim = prim;
    d.idx_type = it;
    d.alpha = a;
    d.valpha = (unsigned)va;
    if (va && (c->en & SGL_E_ALPHA_TEST)) {   /* alpha_pass of gl_draw.c for each triangle */
        d.atest = 1;
        d.afunc = c->alpha_func - GL_NEVER;
        d.aref = sgl_to8(c->alpha_ref);
    }
    d.zfunc = (k->zflags & SGPU_F_ZFUNC) >> SGPU_F_ZFUNC_SH;
    /* the blend factors of blend_map (gl_draw.c) as modes of the unit; logic and factor codes: straight colors */
    if (k->colormask_off) {
        d.fs_mode = SGPU_XF_FS_ZERO, d.a_mode = SGPU_XF_A_0;
    } else if (k->logic) {
        d.fs_mode = SGPU_XF_FS_ONE, d.a_mode = c->overlay ? SGPU_XF_A_A : SGPU_XF_A_255;
    } else if (k->blend_code) {
        d.fs_mode = SGPU_XF_FS_ONE, d.a_mode = SGPU_XF_A_A;
    } else if (!(c->en & SGL_E_BLEND)) {
        d.fs_mode = SGPU_XF_FS_ONE, d.a_mode = SGPU_XF_A_255;
    } else {
        switch (c->blend_src) {
        case GL_ZERO: d.fs_mode = SGPU_XF_FS_ZERO; break;
        case GL_SRC_ALPHA: d.fs_mode = SGPU_XF_FS_A; break;
        case GL_ONE_MINUS_SRC_ALPHA: d.fs_mode = SGPU_XF_FS_INV_A; break;
        default: d.fs_mode = SGPU_XF_FS_ONE; break;
        }
        switch (c->blend_dst) {
        case GL_ONE: d.a_mode = SGPU_XF_A_0; break;
        case GL_ONE_MINUS_SRC_ALPHA: d.a_mode = SGPU_XF_A_A; break;
        case GL_SRC_ALPHA: d.a_mode = SGPU_XF_A_INV_A; break;
        default: d.a_mode = SGPU_XF_A_255; break;
        }
    }
    d.eflags = ((k->zflags & SGPU_F_Z) ? SGPU_XF_E_Z : 0u) | ((k->zflags & SGPU_F_ZW) ? SGPU_XF_E_ZW : 0u) |
               (k->smooth ? SGPU_XF_E_G : 0u);
    uint32_t need = xf_banks(c) * nrec, rec0 = x->bank, b0 = x->b0[x->nb];
    unsigned nb = x->nb;
    if (rec0 - b0 + need > SGL_XF_BANK_RECS) {   /* the next bank (xf_room: there is one) */
        rec0 = b0 = (rec0 + 3u) & ~3u;   /* 64-byte aligned */
        nb++;
    }
    d.bank = SGL_XF_BANK - nb;
    d.scr_w = c->W, d.scr_h = c->H;
    d.vaddr = vaddr;
    d.nrec = nrec;
    d.iaddr = (uint32_t)io;
    d.nidx = n;
    d.rebase = rec0 - b0;
    d.oaddr = 16u * rec0;
    d.bias = bias;
    if (k->raster) {
        d.raster = 1, d.rcont = k->rcont, d.rword = k->rword, d.rpofs = k->rpofs;
    }
    sgpu_xf_desc_pack_o(o, &d, w);
    if (ext)
        sgpu_xf_ext_pack(o, w + SGPU_XF_DESC_WORDS);
    if (ext2)
        sgpu_xf_ext2_pack(o, w + 2u * SGPU_XF_DESC_WORDS);
    o->flags = o_flags, o->shin = o_shin, o->nlights = o_nlights, o->spec_mask = o_spec;
    o->ext2 = o_ext2, o->order_mode = o_omode, o->order_base = o_obase, o->order_max = o_omax;
    PROF_ADD(SGL_P_PACK, tp0);
    PROF_T(tk0);
    /* The descriptor must be valid for the unit (sgpu_xf_desc_unpack). Its result depends on words 0, 2 and 63, the size
     * (word 57) and the index address (word 58) only: words 56 and 61 are checked as 0 (offsets, not aligned addresses
     * yet), word 60 has 16 bits and word 62 (the link) is 0 here. */
    if (!(x->chk_ok && w[0] == x->chk_key[0] && w[2] == x->chk_key[1] && w[63] == x->chk_key[2] &&
          w[57] <= (uint32_t)1 << x->hw.vstore_log2 && w[60] <= 0xFFFFu && !w[62] &&
          !(it == SGPU_XF_IDX_U16 && (w[58] & 1u)) && !(it == SGPU_XF_IDX_FACE && (w[58] & 0xFu)))) {
        struct sgpu_xf_desc chk;
        uint32_t wc[SGPU_XF_DESC_WORDS];
        memcpy(wc, w, sizeof wc);
        wc[56] = 0, wc[61] = 0;   /* the offsets are not aligned addresses yet */
        if (sgpu_xf_desc_unpack(wc, &x->hw, &chk))
            return SGL_XF_FB_LIGHT;
        x->chk_key[0] = w[0], x->chk_key[1] = w[2], x->chk_key[2] = w[63];
        x->chk_ok = 1;
    }
    PROF_ADD(SGL_P_CHECK, tk0);
    if (k->raster)
        xf_raster_count(k);
    xf_raster_n[5] += o->fog;
    xf_raster_n[6] += o->fog && o->fog_mode != SGPU_XF_FOG_LINEAR;
    if (x->nseq == x->cap_seq) {
        size_t m = x->cap_seq ? 2 * x->cap_seq : 256;
        void *q = realloc(x->seq, m * sizeof *x->seq);
        if (!q)
            return SGL_XF_FB_MEM;
        x->seq = q, x->cap_seq = m;
    }
    x->seq[x->nseq++] = (struct sgl_xf_seq){ (uint32_t)x->ndesc, k->run, (uint16_t)order, x->key };
    if (x->ndesc)
        x->desc[x->last_desc * SGPU_XF_DESC_WORDS + 62] = (uint32_t)(x->ndesc * SGPU_XF_DESC_WORDS * 4u);
    x->last_desc = x->ndesc;
    x->ndesc += slots;
    x->hw_dz |= dz;
    if (clip)
        x->clip_tris += prim == 0 ? n / 3u : n - 2u;
    x->xunits += xe;
    x->xworst += (size_t)(prim == 0 ? n / 3u : n - 2u) * xf_tri_units(k);
    x->nb = nb;
    x->b0[nb] = b0;
    x->bank = x->b1[nb] = rec0 + need;
    x->draws++;
    return -1;
}

/* The entries of a draw call depend on the alpha of its vertices: the alpha test, or a blend factor (the factors of
 * blend_map in gl_draw.c; the others are constants there). Else the alpha values can differ. */
static int xf_alpha_used(const struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    if (c->en & SGL_E_ALPHA_TEST)
        return 1;
    if (k->colormask_off)
        return 0;
    if (k->logic)
        return c->overlay;   /* A = a in the overlay (emit_tri) */
    if (k->blend_code)
        return 1;            /* A = a */
    if (!(c->en & SGL_E_BLEND))
        return 0;
    return c->blend_src == GL_SRC_ALPHA || c->blend_src == GL_ONE_MINUS_SRC_ALPHA || c->blend_dst == GL_SRC_ALPHA ||
           c->blend_dst == GL_ONE_MINUS_SRC_ALPHA;
}

/* The source factor depends on the alpha of the vertices and the colors are interpolated: the software path scales the
 * colors of a triangle with the alpha of the provoking vertex, the unit each vertex with its own. */
static int xf_alpha_each(const struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    return k->smooth && !k->colormask_off && !k->logic && !k->blend_code && (c->en & SGL_E_BLEND) &&
           (c->blend_src == GL_SRC_ALPHA || c->blend_src == GL_ONE_MINUS_SRC_ALPHA);
}

static unsigned ix_at(const struct sgl_xf_call *k, size_t i);

#define TRI_MIN 32u    /* the smallest part of a loop over triangles */
struct tri_alpha {
    const struct sgl_ctx *c;
    const struct sgl_xf_call *k;
    par_flag differ;
};

static void tri_alpha_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct tri_alpha *t = arg;
    const struct sgl_ctx *c = t->c;
    const struct sgl_xf_call kk = *t->k, *k = &kk;
    const size_t w = c->ca.type == GL_UNSIGNED_BYTE ? 1u : 4u;
    const size_t step = c->ca.stride ? (size_t)c->ca.stride : 4u * w;
    const uint8_t *al = k->cp + 3u * w;   /* the alpha of vertex 0 */
    (void)part;
    if (t->differ)
        return;
    for (unsigned i = i0; i < i1; i++) {
        unsigned v[3];
        sgpu_xf_tri_vertices(k->mode, i, v);
        for (int q = 0; q < 3; q++)
            v[q] = k->ix ? ix_at(k, v[q]) : k->first + v[q];
        const uint8_t *a2 = al + v[2] * step;
        if (w == 1u ? al[v[0] * step] != *a2 || al[v[1] * step] != *a2
                    : memcmp(al + v[0] * step, a2, w) || memcmp(al + v[1] * step, a2, w)) {
            t->differ = 1;
            return;
        }
    }
}

/* the three vertices of each triangle have the same alpha (the color array of the draw call) */
static int tri_alpha_same(const struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    if (!k->cp || c->ca.size != 4)
        return 1;
    struct tri_alpha t = { c, k, 0 };
    par_run(k->mode == 0 ? k->count / 3u : k->count - 2u, TRI_MIN, tri_alpha_part, &t);
    return !t.differ;
}

/* vertices lo .. hi with different alpha: byte colors only (0 for other formats: make_records finds it). Stops at the
 * first difference. */
static int alpha_differs(const struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    if (!k->cp || c->ca.size != 4 || c->ca.type != GL_UNSIGNED_BYTE ||
        ((c->en & SGL_E_LIGHTING) && !(c->xo.flags & SGPU_XF_O_CMAT)))   /* the alpha of the material */
        return 0;
    const size_t step = c->ca.stride ? (size_t)c->ca.stride : 4u;
    const uint8_t *al = k->cp + k->lo * step + 3u;
    const unsigned a0 = *al;
    for (unsigned n = k->hi - k->lo; n; n--) {
        al += step;
        if (*al != a0)
            return 1;
    }
    return 0;
}

/* the unit can draw a draw call that needs the clip (G_XF_CLIPX, G_XF_CLIPLIST) */
static int xf_clip_ok(const struct sgl_ctx *c)
{
    return c->xf->hw.cliplist && c->xf->hw.clipx && c->xo.hx >= 65536 && c->xo.hy >= 65536;
}

/* The source factor of a triangle is the alpha of its third vertex: the unit scales each vertex with its own. A draw call
 * with different alpha in a triangle gets own records for each triangle (3 in a row), all with the alpha of the third
 * vertex (alpha_records), if they fit the vertex store. */
static int xf_alpha_expand(const struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    const unsigned ntri = k->mode == 0 ? k->count / 3u : k->count - 2u;
    return c->xf->hw.valpha && k->cp && c->ca.size == 4 && 3u * ntri <= 1u << c->xf->hw.vstore_log2;
}

/* The unit cannot draw vertices with different alpha that the entries depend on (expand: 1 if the caller can make the
 * records of alpha_records) */
static int xf_alpha_fb(const struct sgl_ctx *c, const struct sgl_xf_call *k, int expand)
{
    if (!c->xf->hw.valpha || ((c->en & SGL_E_ALPHA_TEST) && !c->xf->hw.alpha_test))
        return 1;
    return xf_alpha_each(c, k) && !tri_alpha_same(c, k) && !(expand && xf_alpha_expand(c, k));
}

struct alpha_rec {
    struct sgl_ctx *c;
    const struct sgl_xf_call *k;
    uint32_t *d;
};

static void alpha_records_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    struct alpha_rec *r = arg;
    const struct sgl_xf_call *k = r->k;
    uint32_t *d = r->d;
    (void)part;
    for (unsigned i = i0; i < i1; i++) {
        unsigned v[3];
        sgpu_xf_tri_vertices(k->mode, i, v);
        for (int q = 0; q < 3; q++)
            sgl_xf_record(r->c, k->vp, k->np, k->cp, k->ix ? ix_at(k, v[q]) : k->first + v[q], d + 8u * (3u * i + (unsigned)q));
        uint32_t a = d[8u * (3u * i + 2u) + 5u] & 0xFF000000u;
        for (int q = 0; q < 2; q++) {
            uint32_t *w = d + 8u * (3u * i + (unsigned)q) + 5u;
            *w = (*w & 0xFFFFFFu) | a;
        }
    }
}

/* 3 records for each triangle of the draw call, with the alpha of the third vertex: the bytes in the job data, or -1 */
static size_t alpha_records(struct sgl_ctx *c, const struct sgl_xf_call *k, unsigned ntri)
{
    struct sgl_xf_frame *x = c->xf;
    size_t ro = data_alloc(x, 96u * (size_t)ntri, 64);
    if (ro == (size_t)-1)
        return ro;
    struct alpha_rec r = { c, k, (uint32_t *)(void *)(x->data + ro) };
    par_run(ntri, TRI_MIN, alpha_records_part, &r);
    return ro;
}

static int xf_draw_one(struct sgl_ctx *c, const struct sgl_xf_call *k, int quiet)
{
    struct sgl_xf_frame *x = c->xf;
    if (!c->xf_on || !x)
        return 0;
    unsigned ntri = k->mode == 0 ? k->count / 3u : k->count - 2u;
    size_t nb0 = x->nbytes, vp0 = x->vpos, xe = 0;
    int why, dz = 0;
#define FB(r) do { why = (r); goto fallback; } while (0)
    PROF_T(tr0);
    if ((why = xf_state(c, k, k->order, ntri, &dz)) >= 0)
        goto fallback;
    uint32_t nrec = k->hi - k->lo + 1u;
    if (k->ix && k->lo > 0xFFFFu)
        FB(SGL_XF_FB_SIZE);
    if ((why = xf_room(c, k, nrec, k->count, ntri, &xe)) >= 0)
        goto fallback;
    PROF_ADD(SGL_P_ROOM, tr0);
    if (why == XF_DROP) {
        x->dropped++;
        return 1;
    }
    int alpha_used = xf_alpha_used(c, k);
    {
        PROF_T(ta0);
        int afb = alpha_used && alpha_differs(c, k) && xf_alpha_fb(c, k, 1);
        PROF_ADD(SGL_P_ALPHA, ta0);
        if (afb)
            FB(SGL_XF_FB_ALPHA);   /* before the records are made in vain */
    }
    /* records: positions, normals, colors (and the box, the alpha) */
    uint32_t vaddr;
    int32_t bl[3], bh[3];
    unsigned a;
    int a_ok;
    if (make_records(c, k, nrec, &vaddr, bl, bh, &a, &a_ok))
        FB(SGL_XF_FB_MEM);
    if (!xf_range_ok(c, bl, bh))
        FB(SGL_XF_FB_RANGE);
    int va = !a_ok && alpha_used;
    if (va && xf_alpha_fb(c, k, 1))
        FB(SGL_XF_FB_ALPHA);   /* va: the unit takes the alpha from the vertices */
    if (k == x->whole) {
        x->whole_box = 1;
        memcpy(x->whole_lo, bl, sizeof x->whole_lo);
        memcpy(x->whole_hi, bh, sizeof x->whole_hi);
    }
    struct box_corners own;
    const struct box_corners *box = &own;
    PROF_T(tb0);
    int bc;
    if (x->obox_ok && !memcmp(bl, x->obox_lo, sizeof bl) && !memcmp(bh, x->obox_hi, sizeof bh)) {
        box = &x->obox, bc = x->obox_class;
    } else {
        box_make(c, bl, bh, &own);
        bc = box_class(c, bl, bh, &own);
    }
    if (bc == BOX_OUT) {
        PROF_ADD(SGL_P_BOX, tb0);
        data_rewind(x, nb0), x->vpos = vp0;
        x->draws++;
        return 1;
    }
    int clip = bc != BOX_IN;
    x->key = box_key(box);
    PROF_ADD(SGL_P_BOX, tb0);
    if (clip && !(x->clip_mode && xf_clip_ok(c)))
        FB(SGL_XF_FB_CLIP);
    if (!va && !sgl_xf_alpha_pass(c, a)) {
        data_rewind(x, nb0), x->vpos = vp0;   /* the alpha test drops all triangles: no entries on both paths */
        x->draws++;
        return 1;
    }
    if (va && xf_alpha_each(c, k) && !tri_alpha_same(c, k)) {   /* own records for each triangle */
        if (clip)   /* the clip interpolates the alpha of the vertices: these records do not have it */
            FB(SGL_XF_FB_ALPHA);
        if ((why = xf_room(c, k, 3u * ntri, 3u * ntri, ntri, &xe)) >= 0)
            goto fallback;
        size_t ro = alpha_records(c, k, ntri);
        if (ro == (size_t)-1)
            FB(SGL_XF_FB_MEM);
        why = xf_desc(c, k, (uint32_t)ro, 3u * ntri, 0, NULL, SGPU_XF_IDX_NONE, 3u * ntri, 0, k->order, a, va, xe, dz,
                      clip);
        if (why >= 0)
            goto fallback;
        x->tris += ntri;
        return 1;
    }
    PROF_T(td0);
    why = xf_desc(c, k, vaddr, nrec, k->mode, k->ix,
                  !k->ix ? SGPU_XF_IDX_NONE : k->type == GL_UNSIGNED_BYTE ? SGPU_XF_IDX_U8 : SGPU_XF_IDX_U16, k->count,
                  k->ix ? k->lo : 0u, k->order, a, va, xe, dz, clip);
    PROF_ADD(SGL_P_DESC, td0);
    if (why >= 0)
        goto fallback;
    x->tris += ntri;
    return 1;
fallback:
    data_rewind(x, nb0), x->vpos = vp0;
    x->why = (unsigned)why;
    if (!quiet) {
        x->fb[why]++;
        c->st.fallback++;
    }
    return 0;
#undef FB
}

/* an index of the call (all indices are read as unsigned) */
static unsigned ix_at(const struct sgl_xf_call *k, size_t i)
{
    if (k->type == GL_UNSIGNED_BYTE)
        return k->ix[i];
    uint16_t v;
    memcpy(&v, k->ix + 2u * i, 2);
    return v;
}

/* ------------------------------------------- draw calls with a part that needs the CPU clip -- */
/* A draw call whose box crosses the near plane or leaves the guard band: the triangles are cut into leaves of
 * SPLIT_LEAF consecutive triangles with a box of their own. A leaf outside the view volume makes no entries, the
 * leaves inside go to the unit (consecutive ones as one draw call), the others take the software path. A leaf has its
 * own records (the vertices it uses, each once), thus the unit gets no vertex that no triangle of the leaf uses, and
 * the box is the box of the records it gets. The entries of the software path are before the ITRI units in the list:
 * with one order for the whole draw call, the order grows by one from a run of the unit to a run of the software path
 * after it, thus the sequence of the runs stays that of the draw call. (Inside one order the sort takes the first line
 * of a triangle first: where two triangles of different runs have the same depth at a pixel, the result can differ
 * from that of the uncut draw call) */
#define SPLIT_LEAF 32u
#define SPLIT_N    16u
#define LEAF_MIN   2u    /* the smallest part of a loop over leaves */

struct xf_mesh {
    /* the indices */
    uint32_t eb, version, count, first, lo, hi;
    uintptr_t off;
    GLenum type;
    unsigned mode;
    uint8_t *ishadow;          /* client indices: a copy (verified at each use) */
    /* the leaves */
    unsigned ntri, nleaf;
    int seq;                   /* triangles without indices: vertex - lo is the position in the mesh */
    uint32_t *g0;              /* first dense vertex of each leaf (nleaf + 1) */
    uint32_t *src;             /* dense vertex to vertex - lo */
    uint32_t *idx;             /* 3 vertices - lo for each triangle */
    uint8_t *loc;              /* the same vertices as places in the dense list of the leaf (from g0) */
    uint32_t *stamp, batch;    /* vertex - lo: the last batch that used it << 16 | its record in that batch; the number of the
                                * batch, below 65536 */
    /* the records of the vertices lo .. hi (host memory), for arrays in buffer objects valid for gkey */
    struct rec_key gkey;
    int gvalid;
    uint32_t gen;              /* a new number each time rec is made (batch_find) */
    uint32_t *rec;
    int32_t (*box)[6];
    uint8_t *cls;              /* LEAF_*: the place of the leaf for the matrix of the last use */
    uint16_t *key;             /* box_key of the leaf, only for split_bands */
    unsigned a;
    int a_ok;
    int clip;                  /* the last use had to be cut */
    int bad;                   /* too many vertices, or no memory */
    uint64_t used;
    /* client arrays: the hashes of their source bytes for shkey (src_hash_make); while they stay, the records in rec
     * stay valid as for buffer objects */
    uint64_t *sh;
    struct rec_key shkey;
    int sh_ok;
    unsigned sh_skip;          /* uses without hashes left after the sources changed */
    /* direct (mesh_direct): the records of all leaves of this use are here in rec_mem, or 0; the leaves in the view at the
     * last use, of 256 */
    uint32_t place;
    unsigned share;
    /* the clusters (cluster_build), for the records with the number cgen */
    int32_t wb[6];             /* the box of the whole mesh, valid with gvalid */
    uint32_t cgen, cseen;      /* cseen: the gen of the last use */
    int cmove;                 /* clusters of neighbours (1) or of consecutive leaves (0) */
    unsigned ncl, cmiss, coff; /* cmiss: uses in a row with most records made again; coff: uses without clusters left */
    struct cluster *cl;
    unsigned *cleaf;           /* the leaves of the clusters */
    uint32_t *cvl;             /* the vertices - lo of their records */
    uint16_t *cix;             /* their indices */
};

/* Consecutive places of cleaf, cvl and cix. All vertices of the leaves have one record. */
struct cluster {
    uint32_t leaf0, nl, v0, nrec, i0, n;   /* n: indices */
    int32_t box[6];
    uint16_t key;
    uint8_t cls;               /* LEAF_* of the box, or CL_MIXED: see the classes of the leaves */
};

struct sgl_xf_split {
    struct xf_mesh m[SPLIT_N];
    uint64_t clock;
    unsigned long draws, unit, cpu, outside, bands;   /* statistics: draw calls cut, triangles, draws with bands */
};

static void mesh_free(struct xf_mesh *m)
{
    free(m->ishadow), free(m->g0), free(m->src), free(m->idx), free(m->rec), free(m->box), free(m->cls), free(m->key);
    free(m->stamp), free(m->loc), free(m->sh), free(m->cl), free(m->cleaf), free(m->cvl), free(m->cix);
    memset(m, 0, sizeof *m);
}

static void split_free(struct sgl_xf_frame *x)
{
    if (!x->split_mem)
        return;
    if (getenv("SGPU_VERBOSE"))
        fprintf(stderr, "sgpuGL: draw calls cut at the clip: %lu, %lu in depth bands; triangles: %lu unit, %lu software path, "
                        "%lu outside\n",
                x->split_mem->draws, x->split_mem->bands, x->split_mem->unit, x->split_mem->cpu, x->split_mem->outside);
    for (unsigned i = 0; i < SPLIT_N; i++)
        mesh_free(&x->split_mem->m[i]);
    free(x->split_mem);
    x->split_mem = NULL;
}

/* the leaves of the mesh of a draw call */
static int mesh_build(struct xf_mesh *m, const struct sgl_xf_call *k)
{
    unsigned nrec = m->hi - m->lo + 1u, ntri = m->ntri;
    m->nleaf = (ntri + SPLIT_LEAF - 1u) / SPLIT_LEAF;
    m->stamp = calloc(nrec, sizeof *m->stamp);
    m->loc = malloc(3u * (size_t)ntri);
    m->g0 = malloc((m->nleaf + 1u) * sizeof *m->g0);
    m->src = malloc(3u * (size_t)ntri * sizeof *m->src);
    m->idx = malloc(3u * (size_t)ntri * sizeof *m->idx);
    m->rec = malloc(32u * (size_t)nrec);
    m->box = malloc(m->nleaf * sizeof *m->box);
    m->cls = malloc(m->nleaf);
    m->key = malloc(m->nleaf * sizeof *m->key);
    if (!m->stamp || !m->loc || !m->g0 || !m->src || !m->idx || !m->rec || !m->box || !m->cls || !m->key)
        return -1;
    uint32_t g = 0;
    for (unsigned l = 0; l < m->nleaf; l++) {
        m->g0[l] = g;
        for (unsigned t = l * SPLIT_LEAF; t < ntri && t < (l + 1u) * SPLIT_LEAF; t++) {
            unsigned vn[3];
            sgpu_xf_tri_vertices(m->mode, t, vn);
            for (unsigned q = 0; q < 3; q++) {
                unsigned v = (k->ix ? ix_at(k, vn[q]) : k->first + vn[q]) - m->lo;
                m->idx[3u * t + q] = v;
                uint32_t j = m->g0[l];   /* a leaf has at most 96 vertices */
                if (m->stamp[v] != l + 1u) {
                    m->stamp[v] = l + 1u;
                    j = g;
                    m->src[g++] = v;
                } else {
                    while (m->src[j] != v)
                        j++;
                }
                m->loc[3u * t + q] = (uint8_t)(j - m->g0[l]);
            }
        }
    }
    m->g0[m->nleaf] = g;
    memset(m->stamp, 0, nrec * sizeof *m->stamp);
    m->batch = 0;
    return 0;
}

/* the mesh of a draw call (found or new); NULL: no memory */
static struct xf_mesh *mesh_get(struct sgl_ctx *c, const struct sgl_xf_call *k, unsigned ntri, int make)
{
    struct sgl_xf_frame *x = c->xf;
    if (!x->split_mem) {
        if (!make)
            return NULL;
        x->split_mem = calloc(1, sizeof *x->split_mem);
        if (!x->split_mem)
            return NULL;
    }
    struct sgl_xf_split *sp = x->split_mem;
    uint32_t eb = k->ix ? c->element_buffer : 0u;
    size_t isz = !k->ix ? 0u : (size_t)k->count * (k->type == GL_UNSIGNED_BYTE ? 1u : 2u);
    uintptr_t off = eb ? (uintptr_t)(k->ix - (const uint8_t *)c->buf[eb].data) : (uintptr_t)k->ix;
    struct xf_mesh *v = &sp->m[0];
    for (unsigned i = 0; i < SPLIT_N; i++) {
        struct xf_mesh *m = &sp->m[i];
        if (m->used && m->count == k->count && m->mode == k->mode && m->type == k->type && m->eb == eb &&
            m->off == off && m->lo == k->lo && m->hi == k->hi && (k->ix || m->first == k->first) &&
            (!eb || m->version == c->buf[eb].version) && (!m->ishadow || par_equal(m->ishadow, k->ix, isz))) {
            m->used = ++sp->clock;
            return m;
        }
        if (m->used < v->used)
            v = m;
    }
    if (!make)
        return NULL;
    mesh_free(v);
    v->used = ++sp->clock;
    v->eb = eb, v->version = eb ? c->buf[eb].version : 0u, v->off = off;
    v->count = k->count, v->first = k->first, v->lo = k->lo, v->hi = k->hi, v->type = k->type, v->mode = k->mode;
    v->ntri = ntri;
    v->seq = !k->ix && k->mode == 0 && k->count == 3u * ntri && k->lo == k->first;
    if (isz && !eb) {
        v->ishadow = malloc(isz);
        if (!v->ishadow) {
            mesh_free(v);
            return NULL;
        }
        memcpy(v->ishadow, k->ix, isz);
    }
    v->bad = mesh_build(v, k) != 0;
    return v;
}

#define REC_NEXT 8u   /* records that the loops below load ahead */
static void leaf_box_part(void *arg, unsigned part, uint32_t l0, uint32_t l1)
{
    const struct xf_mesh *m = arg;
    (void)part;
#if defined(__ARM_NEON) && !defined(SGPU_NO_NEON)
    const uint32_t *end = m->src + m->g0[l1];
    for (unsigned l = l0; l < l1; l++) {
        int32x4_t lo = vdupq_n_s32(INT32_MAX), hi = vdupq_n_s32(INT32_MIN);
        for (const uint32_t *g = m->src + m->g0[l], *e = m->src + m->g0[l + 1u]; g < e; g++) {
            if (g + REC_NEXT < end)
                __builtin_prefetch(m->rec + 8u * g[REC_NEXT]);
            int32x4_t r = vld1q_s32((const int32_t *)(const void *)(m->rec + 8u * *g));
            lo = vminq_s32(lo, r), hi = vmaxq_s32(hi, r);
        }
        int32_t t[8];
        vst1q_s32(t, lo), vst1q_s32(t + 4, hi);
        memcpy(m->box[l], t, 12), memcpy(m->box[l] + 3, t + 4, 12);
    }
#else
    for (unsigned l = l0; l < l1; l++) {
        int32_t b0 = INT32_MAX, b1 = INT32_MAX, b2 = INT32_MAX, h0 = INT32_MIN, h1 = INT32_MIN, h2 = INT32_MIN;
        for (uint32_t g = m->g0[l]; g < m->g0[l + 1u]; g++) {
            const int32_t *r = (const int32_t *)(const void *)(m->rec + 8u * m->src[g]);
            b0 = r[0] < b0 ? r[0] : b0, h0 = r[0] > h0 ? r[0] : h0;
            b1 = r[1] < b1 ? r[1] : b1, h1 = r[1] > h1 ? r[1] : h1;
            b2 = r[2] < b2 ? r[2] : b2, h2 = r[2] > h2 ? r[2] : h2;
        }
        int32_t *b = m->box[l];
        b[0] = b0, b[1] = b1, b[2] = b2, b[3] = h0, b[4] = h1, b[5] = h2;
    }
#endif
}

/* the records of the vertices and the boxes of the leaves; returns the color word of a draw call without a color
 * array in *now (patch: it replaces the color of the records) */
#define MESH_SH_SKIP 31u
#ifndef MESH_SH_NEG
#define MESH_SH_NEG 0      /* tests: 1 takes the arrays of meshes as unchanged (the checks must fail) */
#endif   /* uses without hashes after the client arrays of a mesh changed */

/* A mesh from client arrays: 1 if their source bytes still have the hashes of an earlier use (its records can stay as
 * for buffer objects). Arrays that changed get no hashes for the next MESH_SH_SKIP uses; the first use after that
 * makes them (for the next use). */
static int mesh_stable(struct sgl_ctx *c, const struct sgl_xf_call *k, struct xf_mesh *m)
{
    struct rec_key key;
    if (!rec_key_make(c, k, m->hi - m->lo + 1u, &key) || !(key.state & 8u))
        return 0;
    const uint8_t *const base[3] = { (const uint8_t *)k->vp, (const uint8_t *)k->np, (const uint8_t *)k->cp };
    const uint8_t *start[3];
    size_t len[3];
    client_spans(&key, base, start, len);
    if (m->sh_ok) {
        /* other arrays of the same mesh count as a change */
        if (!memcmp(&m->shkey, &key, sizeof key) && (src_hash_equal(m->sh, start, len) || MESH_SH_NEG))
            return 1;
        m->sh_ok = 0;
        m->sh_skip = MESH_SH_SKIP;
        return 0;
    }
    if (m->sh_skip) {
        m->sh_skip--;
        return 0;
    }
    free(m->sh);
    size_t n = src_nblk(len);
    m->sh = malloc((n ? n : 1u) * sizeof *m->sh);
    if (!m->sh)
        return 0;
    src_hash_make(m->sh, start, len);
    m->shkey = key;
    m->sh_ok = 1;
    return 0;
}

/* the box of all leaves */
static void leaves_box(const struct xf_mesh *m, int32_t b[6])
{
    for (int j = 0; j < 3; j++)
        b[j] = INT32_MAX, b[j + 3] = INT32_MIN;
    for (unsigned i = 0; i < m->nleaf; i++)
        for (int j = 0; j < 3; j++) {
            b[j] = m->box[i][j] < b[j] ? m->box[i][j] : b[j];
            b[j + 3] = m->box[i][j + 3] > b[j + 3] ? m->box[i][j + 3] : b[j + 3];
        }
}

static void mesh_records(struct sgl_ctx *c, const struct sgl_xf_call *k, struct xf_mesh *m, int *patch, uint32_t *now,
                         int stable)
{
    struct rec_key key;
    int cacheable = rec_key_make(c, k, m->hi - m->lo + 1u, &key) && (!(key.state & 8u) || stable);
    *now = cur_rgba(c);
    *patch = !k->cp;
    if (m->gvalid && cacheable && !memcmp(&m->gkey, &key, sizeof key))
        goto alpha;
    int32_t bl[3], bh[3];
    convert(c, k, m->hi - m->lo + 1u, m->rec, bl, bh, &m->a, &m->a_ok);
    par_run(m->nleaf, LEAF_MIN, leaf_box_part, m);
    static uint32_t gen;
    m->gen = ++gen;
    m->gvalid = cacheable;
    if (cacheable)
        m->gkey = key;
    leaves_box(m, m->wb);
alpha:
    if (*patch && m->a_ok && !((c->en & SGL_E_LIGHTING) && !(c->xo.flags & SGPU_XF_O_CMAT)))
        m->a = *now >> 24;
}

/* Triangles without indices from client arrays (no light, a usual format; their records are made at each use): each
 * vertex has one place in one leaf, thus the boxes come from the arrays and the records of the leaves that the unit draws
 * go to their place in write only memory: no records of the whole mesh. */
struct direct_rec {
    struct sgl_ctx *c;
    const struct sgl_xf_call *k;
    const struct xf_mesh *m;
    const unsigned *leaf;
    uint32_t *d;
};

static void direct_rec_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    const struct direct_rec *q = arg;
    const uint32_t lv = 3u * SPLIT_LEAF;
    (void)part;
    for (uint32_t i = i0, j; i < i1; i = j) {
        for (j = i + 1u; j < i1 && q->leaf[j] == q->leaf[j - 1u] + 1u; j++)
            ;
        uint32_t v0 = lv * q->leaf[i], v1 = lv * (q->leaf[j - 1u] + 1u);
        v1 = v1 < 3u * q->m->ntri ? v1 : 3u * q->m->ntri;
        int32_t bl[3], bh[3];
        unsigned a;
        int a_ok;
        sgl_xf_records_fast(q->c, q->k->vp, q->k->np, q->k->cp, q->k->lo + v0, v1 - v0, q->d + 8u * (size_t)(lv * i), bl, bh, &a,
                            &a_ok);
    }
}

struct rec_copy {
    uint32_t *d;
    const uint32_t *rec, *vl;
    int patch, ex;
    uint32_t now;
};

static void rec_copy_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    const struct rec_copy q = *(const struct rec_copy *)arg;
    (void)part;
    for (uint32_t i = i0; i < i1; i++) {   /* write only, in order */
        uint32_t r[8];
        if (i + REC_NEXT < i1)
            __builtin_prefetch(q.rec + 8u * q.vl[i + REC_NEXT]);
#if defined(__ARM_NEON) && !defined(SGPU_NO_NEON)
        if (!q.patch && !q.ex) {   /* the usual case, without a way through r */
            const uint32_t *f = q.rec + 8u * q.vl[i];
            uint32x4_t a = vld1q_u32(f), b = vld1q_u32(f + 4);
            vst1q_u32(q.d + 8u * i, a), vst1q_u32(q.d + 8u * i + 4u, b);
            continue;
        }
#endif
        memcpy(r, q.rec + 8u * q.vl[i], sizeof r);
        if (q.patch)
            r[5] = q.now;
        if (q.ex)
            r[5] = (r[5] & 0xFFFFFFu) | (q.rec[8u * q.vl[i - i % 3u + 2u] + 5u] & 0xFF000000u);
        memcpy(q.d + 8u * i, r, sizeof r);
    }
}

/* A batch of leaves whose records and indices stay in rec_mem, as one entry of the cache (state bit 7: the records, then the
 * indices). While the records of the mesh and the leaves in the view stay the same, mesh_draw makes and copies nothing. The
 * key has the number of the records (gen), the leaves have a copy in the host memory (the shadow of the entry) and are
 * compared at each use. lo[0] is the number of the indices, lo[1] the number of the records. The first use of a batch makes
 * no entry, thus the leaves of a moving view do not fill the ring. Returns the entry, or NULL; then *victim is the
 * entry to use for this batch, or NULL. */
struct batch_key {
    struct rec_key key;
    uint32_t hash;
};

static struct rec_entry *batch_find(struct sgl_ctx *c, const struct xf_mesh *m, const unsigned *leaf, unsigned nl, int patch,
                                    uint32_t now, int ex, struct batch_key *b, struct rec_entry **victim)
{
    static int on = -1;
    struct sgl_xf_frame *x = c->xf;
    const struct sgl_backend *be = c->be;
    *victim = NULL;
    if (on < 0) {
        const char *s = getenv("SGPU_MESH_KEEP");
        on = !(s && s[0] == '0');
    }
    if (!on || !m->gvalid || !be->rec_size || be->rec_bus < SGL_XF_JOB_BYTES)
        return NULL;
    if (!x->cache && !(x->cache = calloc(1, sizeof *x->cache)))
        return NULL;
    struct sgl_xf_cache *h = x->cache;
    uint32_t lh = 0x811C9DC5u;
    for (unsigned i = 0; i < nl; i++)
        lh = (lh ^ leaf[i]) * 0x9E3779B1u, lh ^= lh >> 15;
    memset(&b->key, 0, sizeof b->key);
    b->key.a[0].version = m->gen;
    b->key.a[0].offset = lh;
    b->key.lo = nl;
    b->key.state = 128u | (uint32_t)!!ex | (uint32_t)!!patch << 1;
    b->key.color[0] = patch ? (int32_t)now : 0;
    uint32_t hash = rec_hash(&b->key) ^ (uint32_t)b->key.color[0] * 0x9E3779B1u;
    b->hash = hash ^= hash >> 15;
    struct rec_entry *set = h->e[hash % REC_SETS], *v = NULL;
    for (unsigned w = 0; w < REC_WAYS; w++) {
        struct rec_entry *e = &set[w];
        if (e->hash == hash && e->bus && !memcmp(&e->key, &b->key, sizeof b->key) &&
            !memcmp(e->shadow, leaf, nl * sizeof *leaf)) {
            h->kept++;
            e->used = ++h->clock;
            e->frame = x->serial;
            return e;
        }
        if (!entry_used(e)) {
            if (!v || entry_used(v))
                v = e;
        } else if (e->frame < x->pinned && (!v || (entry_used(v) && e->used < v->used))) {
            v = e;
        }
    }
    uint32_t *sn = &h->seen[hash % REC_SEEN];
    if (*sn != hash)
        *sn = hash;
    else
        *victim = v;
    return NULL;
}

/* rec_mem for the nrec records and n indices of a new batch, or NULL. The caller writes them. */
static struct rec_entry *batch_new(struct sgl_ctx *c, struct rec_entry *e, const struct batch_key *b, const unsigned *leaf,
                                   unsigned nl, uint32_t nrec, unsigned n)
{
    struct sgl_xf_frame *x = c->xf;
    struct sgl_xf_cache *h = x->cache;
    const struct sgl_backend *be = c->be;
    const size_t bytes = 32u * (size_t)nrec + 2u * (size_t)n;
    size_t off;
    uint64_t *leaves = malloc(nl * sizeof *leaf);
    if (!leaves)
        return NULL;
    entry_drop(h, e);
    if (ring_alloc(h, ring_size(x, be), bytes, x->pinned, &off)) {
        free(leaves);
        return NULL;
    }
    memcpy(leaves, leaf, nl * sizeof *leaf);
    memset(e, 0, sizeof *e);
    e->key = b->key;
    e->hash = b->hash;
    e->bus = be->rec_bus + (uint32_t)off;
    e->off = off;
    e->shadow = leaves;
    e->shadow_len = nl * sizeof *leaf;
    h->shadow_bytes += e->shadow_len;
    e->lo[0] = (int32_t)n, e->lo[1] = (int32_t)nrec;
    h->batches++;
    e->used = ++h->clock;
    e->frame = x->serial;
    ring_put(h, e, off, bytes);
    return e;
}

/* the leaves leaf[0 .. n - 1] as one draw call of the unit (nrec: an upper limit of its records): 1, or 0. Each vertex
 * of the batch gets one record; with ex 3 records for each triangle, with the alpha of the third vertex. direct: the
 * records come from the arrays (mesh_direct). */
static int mesh_draw(struct sgl_ctx *c, const struct sgl_xf_call *k, struct xf_mesh *m, const unsigned *leaf,
                     unsigned nl, uint32_t order, int patch, uint32_t now, int va, int ex, int clip, int direct)
{
    struct sgl_xf_frame *x = c->xf;
    const struct sgl_backend *be = c->be;
    static uint16_t *ix;
    static uint32_t *vl;
    static size_t cap;
    struct batch_key bk;
    struct rec_entry *victim = NULL, *keep = direct ? NULL : batch_find(c, m, leaf, nl, patch, now, ex, &bk, &victim);
    uint32_t nrec = 0;
    unsigned n = 0;
    if (keep) {
        n = (unsigned)keep->lo[0], nrec = (uint32_t)keep->lo[1];
        goto made;
    }
    if (cap < 3u * SPLIT_LEAF * (size_t)nl) {
        size_t nc = 3u * SPLIT_LEAF * (size_t)nl;
        void *p = realloc(ix, nc * sizeof *ix);
        if (!p)
            return 0;
        ix = p;
        p = realloc(vl, nc * sizeof *vl);
        if (!p)
            return 0;
        vl = p;
        cap = nc;
    }
    if (++m->batch > 0xFFFFu) {
        memset(m->stamp, 0, (m->hi - m->lo + 1u) * sizeof *m->stamp);
        m->batch = 1;
    }
    if (direct) {   /* each vertex once, in order */
        for (unsigned i = 0; i < nl; i++)
            nrec += leaf[i] + 1u < m->nleaf ? 3u * SPLIT_LEAF : 3u * (m->ntri - SPLIT_LEAF * leaf[i]);
        n = nrec;
    }
    for (unsigned i = 0; i < nl && !direct; i++) {
        unsigned i0 = 3u * SPLIT_LEAF * leaf[i], i1 = i0 + 3u * SPLIT_LEAF;
        i1 = i1 < 3u * m->ntri ? i1 : 3u * m->ntri;
        if (ex) {
            for (unsigned j = i0; j < i1; j++, n++)
                vl[nrec++] = m->idx[j];
            continue;
        }
        /* each vertex of the leaf once, in the order of its first use, then the indices */
        uint16_t at[3u * SPLIT_LEAF];
        const uint32_t *v = m->src + m->g0[leaf[i]], bt = m->batch << 16;
        const unsigned nv = m->g0[leaf[i] + 1u] - m->g0[leaf[i]];
        for (unsigned j = 0; j < nv; j++) {
            uint32_t st = m->stamp[v[j]];
            if ((st ^ bt) >> 16) {
                st = bt | nrec;
                m->stamp[v[j]] = st;
                vl[nrec++] = v[j];
            }
            at[j] = (uint16_t)st;
        }
        for (unsigned j = i0; j < i1; j++)
            ix[n++] = at[m->loc[j]];
    }
made:;
    size_t nb0 = x->nbytes, vp0 = x->vpos, xe = 0;
    int dz = 0;
    if (xf_state(c, k, order, n / 3u, &dz) >= 0)
        return 0;
    int why = xf_room(c, k, nrec, n, n / 3u, &xe);
    if (why == XF_DROP) {
        x->dropped++;
        return 1;
    }
    if (why >= 0)
        return 0;
    size_t bytes = 32u * (size_t)nrec, half = vol_half(x, be);
    uint32_t vaddr, *d;
    if (direct && !m->place)   /* other records have a copy in the host memory: they are not a reason for a larger half */
        x->vwant += (bytes + 63u) & ~(size_t)63u;
    const int have = keep != NULL;
    if (!have && victim)
        keep = batch_new(c, victim, &bk, leaf, nl, nrec, n);
    if (direct && m->place) {
        d = NULL;   /* the records are made: the leaves are consecutive */
        vaddr = m->place + 32u * 3u * SPLIT_LEAF * leaf[0];
    } else if (keep) {
        d = (uint32_t *)(void *)(be->rec_mem + keep->off);
        vaddr = keep->bus;
        if (!have && !ex)
            memcpy(d + 8u * (size_t)nrec, ix, n * sizeof *ix);
    } else if (be->rec_bus >= SGL_XF_JOB_BYTES && x->vpos + bytes <= half) {
        size_t off = ring_size(x, be) + x->vhalf * half + x->vpos;
        d = (uint32_t *)(void *)(be->rec_mem + off);
        vaddr = be->rec_bus + (uint32_t)off;
        x->vpos += (bytes + 63u) & ~(size_t)63u;
    } else {
        size_t ro = data_alloc(x, bytes, 64);
        if (ro == (size_t)-1)
            return 0;
        d = (uint32_t *)(void *)(x->data + ro);
        vaddr = (uint32_t)ro;
    }
    if (direct && !m->place) {
        struct direct_rec q = { c, k, m, leaf, d };
        par_run(nl, LEAF_MIN, direct_rec_part, &q);
    } else if (!direct && !have) {
        struct rec_copy q = { d, m->rec, vl, patch, ex, now };
        par_run(nrec, REC_MIN, rec_copy_part, &q);
    }
    x->key = x->band_key;   /* split_bands; else 0: a draw call that the near plane or the guard band cuts is in front */
    x->idx_bus = keep ? vaddr + 32u * nrec : 0u;
    why = xf_desc(c, k, vaddr, nrec, 0, ex || direct ? NULL : keep ? (const void *)(d + 8u * (size_t)nrec) : ix,
                  ex || direct ? SGPU_XF_IDX_NONE : SGPU_XF_IDX_U16, n, 0, order, m->a, va, xe, dz, clip);
    x->idx_bus = 0;
    if (why >= 0) {
        data_rewind(x, nb0), x->vpos = vp0;
        return 0;
    }
    x->tris += n / 3u;
    return 1;
}

#define LEAF_OUT   1u    /* outside the view volume (or the user clip plane) */
#define LEAF_OK    2u    /* box_ok */
#define LEAF_RANGE 4u    /* xf_range_ok */
#define LEAF_UCUT  8u    /* the user clip plane cuts the box: the software path */
struct leaf_class {
    const struct sgl_ctx *c;
    struct xf_mesh *m;
};

/* The user clip plane in object coordinates: user_distance (gl_draw.c) is sum_r (sum_k mv[4 k + r] p[k]) clip0[r],
 * linear in the position p. */
static void ucp_make(const struct sgl_ctx *c, struct sgl_xf_frame *x)
{
    const GLfixed *mv = c->mv[c->mv_top];
    for (int k = 0; k < 4; k++) {
        x->ucp.a[k] = 0;
        for (int r = 0; r < 4; r++) {
            x->ucp.a[k] += (double)mv[4 * k + r] * (double)c->clip0[r];
            x->ucp.w[r][k] = __builtin_fabs((double)c->clip0[r] * (double)mv[4 * k + r]);
        }
    }
}

/* A box of positions against the user clip plane: 0 each vertex has a distance >= 0 (the triangles as without the
 * plane), LEAF_OUT each < 0 (no entries), LEAF_UCUT else. The distances of user_distance have a rounding error
 * far below 2^-30 of the sum of the absolute terms (a few double operations, 2^-52 each): the margin tol. */
static unsigned ucp_class(const struct sgl_xf_frame *x, const int32_t *b)
{
    double mid = x->ucp.a[3] * 65536.0, spread = 0, bound = 0, pm[4];
    for (int j = 0; j < 3; j++) {
        double lo = b[j], hi = b[j + 3];
        mid += x->ucp.a[j] * .5 * (lo + hi);
        spread += __builtin_fabs(x->ucp.a[j]) * .5 * (hi - lo);
        pm[j] = __builtin_fabs(lo) > __builtin_fabs(hi) ? __builtin_fabs(lo) : __builtin_fabs(hi);
    }
    pm[3] = 65536.0;
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++)
            bound += x->ucp.w[r][k] * pm[k];
    const double tol = bound * 0x1p-30;
    if (mid - spread > tol)
        return 0;
    if (mid + spread < -tol)
        return LEAF_OUT;
    return LEAF_UCUT;
}

static void leaf_class_part(void *arg, unsigned part, uint32_t l0, uint32_t l1)
{
    const struct leaf_class *q = arg;
    (void)part;
    for (unsigned l = l0; l < l1; l++) {
        const int32_t *b = q->m->box[l];
        struct box_corners box;
        box_make(q->c, b, b + 3, &box);
        const int bc = box_class(q->c, b, b + 3, &box);
        unsigned u = q->c->xf->ucp.on ? ucp_class(q->c->xf, b) : 0u;
        if (q->c->xf->bands && bc != BOX_OUT)   /* split_bands does not read the key of a leaf outside */
            q->m->key[l] = box_key(&box);
        q->m->cls[l] = (uint8_t)(bc == BOX_OUT || u == LEAF_OUT
                                     ? LEAF_OUT
                                     : (bc == BOX_IN ? LEAF_OK : 0u) |
                                           (xf_range_ok(q->c, b, b + 3) ? LEAF_RANGE : 0u) | u);
    }
}

struct direct_box {
    struct leaf_class lq;
    struct sgl_ctx *c;
    const struct sgl_xf_call *k;
    uint32_t *all;   /* the place of the records of all leaves, or NULL */
    struct {
        unsigned a;
        int a_ok;
    } r[PAR_PARTS];
};

/* boxes, classes and alpha of the leaves l0 .. l1 - 1 from the arrays */
static void direct_box_part(void *arg, unsigned part, uint32_t l0, uint32_t l1)
{
    struct direct_box *q = arg;
    struct xf_mesh *m = q->lq.m;
    const uint32_t lv = 3u * SPLIT_LEAF;
    unsigned a0 = 0;
    int ok = 1;
    for (unsigned l = l0; l < l1; l++) {
        uint32_t v0 = lv * l, n = 3u * m->ntri - v0;
        unsigned a;
        int a_ok;
        if (q->all)
            sgl_xf_records_fast(q->c, q->k->vp, q->k->np, q->k->cp, q->k->lo + v0, n < lv ? n : lv, q->all + 8u * (size_t)v0,
                                m->box[l], m->box[l] + 3, &a, &a_ok);
        else
            sgl_xf_box_fast(q->c, q->k->vp, q->k->cp, q->k->lo + v0, n < lv ? n : lv, m->box[l], m->box[l] + 3, &a, &a_ok);
        a0 = l == l0 ? a : a0;
        ok &= a_ok && a == a0;
    }
    q->r[part].a = a0, q->r[part].a_ok = ok;
    leaf_class_part(&q->lq, part, l0, l1);
}

/* The boxes, the classes and the alpha of a draw call for direct_rec_part: 1, or 0 (the records of the mesh are
 * needed). Records in buffer objects stay in the mesh (gkey) and do not come here. */
static int mesh_direct(struct sgl_ctx *c, const struct sgl_xf_call *k, struct xf_mesh *m)
{
    struct rec_key key;
    int32_t bl[3], bh[3];
    unsigned a;
    int a_ok;
    if (!m->seq || !xf_fast() || !sgl_xf_box_fast(c, k->vp, k->cp, k->lo, 0, bl, bh, &a, &a_ok) ||
        !rec_key_make(c, k, m->hi - m->lo + 1u, &key) || !(key.state & 8u) ||
        (xf_alpha_each(c, k) && !tri_alpha_same(c, k)))
        return 0;
    struct direct_box q = { .lq = { c, m }, .c = c, .k = k };
    /* Most leaves were in the view at the last use: one pass over the arrays makes the boxes and the records of all leaves.
     * Else the boxes first, then only the records of the leaves in the view (direct_rec_part). */
    struct sgl_xf_frame *x = c->xf;
    const struct sgl_backend *be = c->be;
    const size_t bytes = 96u * (size_t)m->ntri, half = vol_half(x, be);
    m->place = 0;
    if (m->share >= 160u && be->rec_size && be->rec_bus >= SGL_XF_JOB_BYTES) {
        x->vwant += (bytes + 63u) & ~(size_t)63u;
        if (x->vpos + bytes <= half) {
            const size_t off = ring_size(x, be) + x->vhalf * half + x->vpos;
            q.all = (uint32_t *)(void *)(be->rec_mem + off);
            m->place = be->rec_bus + (uint32_t)off;
            x->vpos += (bytes + 63u) & ~(size_t)63u;
        }
    }
    unsigned parts = par_run(m->nleaf, LEAF_MIN, direct_box_part, &q);
    m->a = q.r[0].a;
    m->a_ok = q.r[0].a_ok;
    for (unsigned p = 1; p < parts; p++)
        m->a_ok &= q.r[p].a_ok && q.r[p].a == q.r[0].a;
    m->gvalid = 0;   /* the boxes are not those of m->rec */
    unsigned in = 0;
    for (unsigned l = 0; l < m->nleaf; l++)
        in += !(m->cls[l] & LEAF_OUT);
    m->share = 256u * in / m->nleaf;
    return 1;
}

static void run_add(struct sgl_xf_frame *x, unsigned t0, unsigned t1, int hw, uint32_t order)
{
    if (x->nrun && x->run[x->nrun - 1].hw == hw && x->run[x->nrun - 1].order == order && x->run[x->nrun - 1].t1 == t0) {
        x->run[x->nrun - 1].t1 = t1;
        return;
    }
    x->run[x->nrun].t0 = t0, x->run[x->nrun].t1 = t1, x->run[x->nrun].hw = hw, x->run[x->nrun].order = order;
    x->nrun++;
}

/* A draw call that the near plane cuts is a large mesh from the eye to the horizon, for example a terrain. As one
 * descriptor it is in front of all other draw calls (key 0), also its far parts behind them. This function draws the
 * leaves in depth bands, each with its own order and key, thus xf_front puts each band at its place. Only a draw call
 * that xf_front can move, with leaves that all go to the unit, and with more than one band.
 * 1: the runs are in x->run, *order is the last order. 0: nothing done. */
static int split_bands(struct sgl_ctx *c, const struct sgl_xf_call *k, unsigned ntri, struct xf_mesh *m, int patch,
                       uint32_t now, int va, int ex, uint32_t *order)
{
    struct sgl_xf_frame *x = c->xf;
    const unsigned sh = 9u - x->bands;   /* box_key has 8 bits of mantissa: 2^(bands - 1) bands for a factor of 2 */
    const int clip = !ex && xf_clip_ok(c);   /* the clip list can draw a leaf without LEAF_OK */
    uint32_t pos[2049] = { 0 };          /* pos[b + 1]: leaves of band b, then the start of band b in leaf */
    uint32_t n = 0;
    if (!x->front || !k->run || k->per_prim)
        return 0;
    for (unsigned l = 0; l < m->nleaf; l++) {
        const unsigned cls = m->cls[l];
        if (cls & LEAF_OUT)
            continue;
        if (!(cls & LEAF_RANGE) || (cls & LEAF_UCUT) || (!(cls & LEAF_OK) && !clip))
            return 0;
        pos[(m->key[l] >> sh) + 1u]++;
        n++;
    }
    for (unsigned b = 0; b < 2048u; b++) {
        if (pos[b + 1u] == n)
            return 0;   /* one band */
        pos[b + 1u] += pos[b];
    }
    /* the second half of x->leaf has the sorted leaves (cap_run), the first half the leaves of a descriptor */
    unsigned *srt = x->leaf + m->nleaf + 1u;
    for (unsigned l = 0; l < m->nleaf; l++)
        if (!(m->cls[l] & LEAF_OUT))
            srt[pos[m->key[l] >> sh]++] = l;
        else
            run_add(x, l * SPLIT_LEAF, (l + 1u) * SPLIT_LEAF < ntri ? (l + 1u) * SPLIT_LEAF : ntri, 1, *order);
    const unsigned limit = 1u << x->hw.vstore_log2;
    int cpu = 0;
    for (uint32_t i = 0; i < n;) {
        const unsigned band = m->key[srt[i]] >> sh;
        uint32_t nrec = 0;
        unsigned nl = 0;
        uint16_t key = 0xFFFFu;
        int lclip = 0;
        for (; i < n && (unsigned)m->key[srt[i]] >> sh == band; i++) {
            const unsigned l = srt[i];
            const uint32_t v = ex ? 3u * SPLIT_LEAF : m->g0[l + 1u] - m->g0[l];
            if (nl && nrec + v > limit)
                break;
            x->leaf[nl++] = l;
            nrec += v;
            lclip |= !(m->cls[l] & LEAF_OK);
            key = m->key[l] < key ? m->key[l] : key;
        }
        x->band_key = key;
        PROF_T(pd0);
        const int hw = mesh_draw(c, k, m, x->leaf, nl, *order, patch, now, va, ex, lclip, 0);
        PROF_ADD(SGL_P_MDRAW, pd0);
        x->band_key = 0;
        for (unsigned j = 0; j < nl; j++) {
            const unsigned t0 = x->leaf[j] * SPLIT_LEAF, t1 = t0 + SPLIT_LEAF < ntri ? t0 + SPLIT_LEAF : ntri;
            run_add(x, t0, t1, hw, *order);
        }
        cpu |= !hw;
        *(hw ? &x->split_mem->unit : &x->split_mem->cpu) += nl * SPLIT_LEAF;
        if (i < n)
            (*order)++;
    }
    x->split_mem->bands++;
    return 1 + cpu;
}

/* ---- clusters: the records and indices of a static mesh stay in rec_mem ---- */
/* A cluster has up to CL_MOVE or CL_KEEP leaves with their own records and indices, as one entry of the cache (batch_find). The set
 * of its leaves does not depend on the view, thus the entry stays valid while the view moves: a frame only makes the
 * descriptors. A cluster outside the view volume takes no descriptor. A cluster that is partly outside gives the unit the
 * indices of its leaves in the view. Two kinds: a draw call that can change places (xf_front) gets clusters of neighbours
 * in space, each with its own order and depth key; every other draw call gets clusters of consecutive leaves, thus its
 * triangles keep their sequence. */
#define CL_MOVE   16u    /* leaves of a cluster of neighbours */
#define CL_KEEP   32u    /* leaves of a cluster of consecutive leaves: the largest cluster */
#define CL_MIXED  0x80u
#define CL_MISS   3u     /* uses with most records made again, then CL_OFF uses without clusters */
#define CL_OFF    64u

struct cl_sort {
    uint32_t code;
    unsigned leaf;
};

static int cl_cmp(const void *a, const void *b)
{
    const struct cl_sort *p = a, *q = b;
    return p->code != q->code ? (p->code < q->code ? -1 : 1) : p->leaf < q->leaf ? -1 : p->leaf > q->leaf;
}

/* 10 bits with two zeros after each one */
static uint32_t spread3(uint32_t v)
{
    v = (v | v << 16) & 0x030000FFu;
    v = (v | v << 8) & 0x0300F00Fu;
    v = (v | v << 4) & 0x030C30C3u;
    return (v | v << 2) & 0x09249249u;
}

/* limit: the most records of a cluster */
static int cluster_build(struct xf_mesh *m, int move, uint32_t limit)
{
    m->cgen = 0;
    if (!m->cl) {
        m->cl = malloc(m->nleaf * sizeof *m->cl);
        m->cleaf = malloc(m->nleaf * sizeof *m->cleaf);
        m->cvl = malloc(m->g0[m->nleaf] * sizeof *m->cvl);
        m->cix = malloc(3u * (size_t)m->ntri * sizeof *m->cix);
        if (!m->cl || !m->cleaf || !m->cvl || !m->cix) {
            free(m->cl), free(m->cleaf), free(m->cvl), free(m->cix);
            m->cl = NULL, m->cleaf = NULL, m->cvl = NULL, m->cix = NULL;
            return -1;
        }
    }
    for (unsigned l = 0; l < m->nleaf; l++)
        m->cleaf[l] = l;
    struct cl_sort *s = move ? malloc(m->nleaf * sizeof *s) : NULL;
    if (s) {
        /* the centers of the leaves on a grid of 1024 places for the longest side, in Morton order */
        double ext = 1.;
        for (int j = 0; j < 3; j++) {
            const double e = (double)m->wb[j + 3] - (double)m->wb[j];
            ext = e > ext ? e : ext;
        }
        for (unsigned l = 0; l < m->nleaf; l++) {
            uint32_t v = 0;
            for (int j = 0; j < 3; j++) {
                const double mid = .5 * ((double)m->box[l][j] + (double)m->box[l][j + 3]) - (double)m->wb[j];
                v |= spread3((uint32_t)(mid * (1023. / ext))) << j;
            }
            s[l].code = v, s[l].leaf = l;
        }
        qsort(s, m->nleaf, sizeof *s, cl_cmp);
        for (unsigned l = 0; l < m->nleaf; l++)
            m->cleaf[l] = s[l].leaf;
        free(s);
    }
    m->cmove = move;
    m->ncl = 0;
    uint32_t v0 = 0, i0 = 0;
    const unsigned most = move ? CL_MOVE : CL_KEEP;
    for (unsigned a = 0; a < m->nleaf; a += m->cl[m->ncl - 1u].nl) {
        struct cluster *q = &m->cl[m->ncl++];
        q->leaf0 = a, q->nl = 0;
        q->v0 = v0, q->i0 = i0;
        if (++m->batch > 0xFFFFu) {
            memset(m->stamp, 0, (m->hi - m->lo + 1u) * sizeof *m->stamp);
            m->batch = 1;
        }
        for (int j = 0; j < 3; j++)
            q->box[j] = INT32_MAX, q->box[j + 3] = INT32_MIN;
        uint32_t nrec = 0;
        for (unsigned i = a; i < m->nleaf && q->nl < most; i++, q->nl++) {
            const unsigned l = m->cleaf[i];
            if (nrec + m->g0[l + 1u] - m->g0[l] > limit)
                break;
            const unsigned t1 = (l + 1u) * SPLIT_LEAF < m->ntri ? (l + 1u) * SPLIT_LEAF : m->ntri;
            for (unsigned j = 3u * SPLIT_LEAF * l; j < 3u * t1; j++) {
                const uint32_t v = m->idx[j], bt = m->batch << 16;
                if ((m->stamp[v] ^ bt) >> 16) {
                    m->stamp[v] = bt | nrec++;
                    m->cvl[v0++] = v;
                }
                m->cix[i0++] = (uint16_t)m->stamp[v];
            }
            for (int j = 0; j < 3; j++) {
                q->box[j] = m->box[l][j] < q->box[j] ? m->box[l][j] : q->box[j];
                q->box[j + 3] = m->box[l][j + 3] > q->box[j + 3] ? m->box[l][j + 3] : q->box[j + 3];
            }
        }
        q->nrec = nrec, q->n = i0 - q->i0;
    }
    m->cgen = m->gen;
    return 0;
}

static void cluster_class_part(void *arg, unsigned part, uint32_t c0, uint32_t c1)
{
    const struct leaf_class *a = arg;
    struct xf_mesh *m = a->m;
    (void)part;
    for (unsigned i = c0; i < c1; i++) {
        struct cluster *q = &m->cl[i];
        struct box_corners box;
        box_make(a->c, q->box, q->box + 3, &box);
        const int bc = box_class(a->c, q->box, q->box + 3, &box);
        if (bc == BOX_OUT) {
            q->cls = LEAF_OUT;
            continue;
        }
        q->key = box_key(&box);
        if (bc == BOX_IN && xf_range_ok(a->c, q->box, q->box + 3)) {
            q->cls = LEAF_OK | LEAF_RANGE;
            continue;
        }
        q->cls = CL_MIXED | (xf_range_ok(a->c, q->box, q->box + 3) ? 0u : LEAF_RANGE);   /* LEAF_RANGE: not in the range */
        for (unsigned j = 0; j < q->nl; j++) {
            const unsigned l = m->cleaf[q->leaf0 + j];
            const int32_t *b = m->box[l];
            box_make(a->c, b, b + 3, &box);
            const int lc = box_class(a->c, b, b + 3, &box);
            m->cls[l] = (uint8_t)(lc == BOX_OUT ? LEAF_OUT
                                                : (lc == BOX_IN ? LEAF_OK : 0u) | (xf_range_ok(a->c, b, b + 3) ? LEAF_RANGE : 0u));
        }
    }
}

/* the leaves i0 .. i1 - 1 of cluster q in the view (skip: without those outside) as one draw call of the unit: 1, or 0.
 * *made counts the records that had to be written. */
static int cluster_draw(struct sgl_ctx *c, const struct sgl_xf_call *k, struct xf_mesh *m, const struct cluster *q, unsigned i0,
                        unsigned i1, int skip, uint32_t order, int patch, uint32_t now, int va, int clip, uint32_t *made)
{
    struct sgl_xf_frame *x = c->xf;
    const struct sgl_backend *be = c->be;
    const unsigned *leaf = m->cleaf + q->leaf0;
    uint16_t some[3u * SPLIT_LEAF * CL_KEEP];
    const uint16_t *ix = m->cix + q->i0;
    unsigned at = 0, n = 0;
    /* a leaf has 3 SPLIT_LEAF indices, the last leaf of the mesh can have less */
#define LEAF_N(l) (3u * ((l) + 1u < m->nleaf ? SPLIT_LEAF : m->ntri - SPLIT_LEAF * (l)))
    for (unsigned i = 0; i < i0; i++)
        at += LEAF_N(leaf[i]);
    if (skip) {
        for (unsigned i = i0, a = at; i < i1; i++) {
            const unsigned ln = LEAF_N(leaf[i]);
            if (!(m->cls[leaf[i]] & LEAF_OUT))
                memcpy(some + n, ix + a, ln * sizeof *ix), n += ln;
            a += ln;
        }
    } else {
        for (unsigned i = i0; i < i1; i++)
            n += LEAF_N(leaf[i]);
    }
#undef LEAF_N
    const size_t nb0 = x->nbytes, vp0 = x->vpos;
    size_t xe = 0;
    int dz = 0;
    if (xf_state(c, k, order, n / 3u, &dz) >= 0)
        return 0;
    int why = xf_room(c, k, q->nrec, n, n / 3u, &xe);
    if (why == XF_DROP) {
        x->dropped++;
        return 1;
    }
    if (why >= 0)
        return 0;
    struct batch_key bk;
    struct rec_entry *victim = NULL, *keep = batch_find(c, m, leaf, q->nl, patch, now, 0, &bk, &victim);
    const size_t bytes = 32u * (size_t)q->nrec, half = vol_half(x, be);
    uint32_t vaddr, *d = NULL;
    if (keep) {
        vaddr = keep->bus;
    } else {
        *made += q->nrec;
        if (victim)
            keep = batch_new(c, victim, &bk, leaf, q->nl, q->nrec, q->n);
        if (keep) {
            d = (uint32_t *)(void *)(be->rec_mem + keep->off);
            vaddr = keep->bus;
            memcpy(d + 8u * (size_t)q->nrec, ix, q->n * sizeof *ix);
        } else if (be->rec_bus >= SGL_XF_JOB_BYTES && x->vpos + bytes <= half) {
            const size_t off = ring_size(x, be) + x->vhalf * half + x->vpos;
            d = (uint32_t *)(void *)(be->rec_mem + off);
            vaddr = be->rec_bus + (uint32_t)off;
            x->vpos += (bytes + 63u) & ~(size_t)63u;
        } else {
            const size_t ro = data_alloc(x, bytes, 64);
            if (ro == (size_t)-1)
                return 0;
            d = (uint32_t *)(void *)(x->data + ro);
            vaddr = (uint32_t)ro;
        }
        struct rec_copy r = { d, m->rec, m->cvl + q->v0, patch, 0, now };
        par_run(q->nrec, REC_MIN, rec_copy_part, &r);
    }
    x->key = m->cmove ? q->key : 0u;
    x->idx_bus = keep && !skip ? keep->bus + 32u * q->nrec + 2u * at : 0u;
    why = xf_desc(c, k, vaddr, q->nrec, 0, skip ? some : ix + at, SGPU_XF_IDX_U16, n, 0, order, m->a, va, xe, dz, clip);
    x->idx_bus = 0;
    if (why >= 0) {
        data_rewind(x, nb0), x->vpos = vp0;
        return 0;
    }
    x->hidden |= q->cls != (LEAF_OK | LEAF_RANGE);
    x->tris += n / 3u;
    return 1;
}

/* Draws a mesh in clusters. 0: nothing done. 1: the runs are in x->run, all of the unit. 2: a part is for the software path. */
static int split_clusters(struct sgl_ctx *c, const struct sgl_xf_call *k, unsigned ntri, struct xf_mesh *m, int patch,
                          uint32_t now, int va, uint32_t *order)
{
    struct sgl_xf_frame *x = c->xf;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SGPU_CLUSTERS");
        on = !(e && e[0] == '0');
    }
    if (!on || !m->gvalid || x->hw.vstore_log2 < 10 || !c->be->rec_size || c->be->rec_bus < SGL_XF_JOB_BYTES)
        return 0;
    if (m->cseen != m->gen) {   /* the first use of these records */
        m->cseen = m->gen;
        return 0;
    }
    if (m->coff) {
        m->coff--;
        return 0;
    }
    const int move = x->front && x->bands && k->run && !k->per_prim;
    if ((m->cgen != m->gen || m->cmove != move) && cluster_build(m, move, 1u << x->hw.vstore_log2))
        return 0;
    const int clip_ok = xf_clip_ok(c);
    struct leaf_class lq = { c, m };
    par_run(m->ncl, LEAF_MIN, cluster_class_part, &lq);
    for (unsigned i = 0; i < m->ncl; i++)
        if (m->cl[i].cls & CL_MIXED)
            for (unsigned j = 0; j < m->cl[i].nl; j++) {
                const unsigned cls = m->cls[m->cleaf[m->cl[i].leaf0 + j]];
                if ((m->cl[i].cls & LEAF_RANGE) ||
                    (!(cls & LEAF_OUT) && (!(cls & LEAF_RANGE) || (!(cls & LEAF_OK) && !clip_ok))))
                    return 0;   /* a leaf for the software path */
            }
    uint32_t made = 0, used = 0;
    int last_hw = 0, cpu = 0, any = 0;
    for (unsigned i = 0; i < m->ncl; i++) {
        const struct cluster *q = &m->cl[i];
        const unsigned *leaf = m->cleaf + q->leaf0;
        const int mixed = q->cls == CL_MIXED;
        for (unsigned a = 0, b; a < q->nl; a = b) {   /* the runs of leaves in the view; b: the end of this one */
            unsigned out = 0, end = a;
            int hw = 1, clip = 0;
            b = q->nl;
            if (q->cls == LEAF_OUT) {
                end = a;
            } else if (!mixed) {
                end = b;
            } else {
                while (a < q->nl && (m->cls[leaf[a]] & LEAF_OUT)) {
                    if (c->xf_compare || cpu)
                        run_add(x, leaf[a] * SPLIT_LEAF,
                                (leaf[a] + 1u) * SPLIT_LEAF < ntri ? (leaf[a] + 1u) * SPLIT_LEAF : ntri, 1, *order);
                    a++;
                }
                for (b = end = a; b < q->nl; b++) {
                    if (!(m->cls[leaf[b]] & LEAF_OUT)) {
                        out += b - end;   /* leaves outside between two in the view */
                        end = b + 1u;
                        clip |= !(m->cls[leaf[b]] & LEAF_OK);
                    } else if (k->per_prim) {
                        break;   /* the order of a triangle is the base plus its number in the descriptor */
                    }
                }
                if (a == q->nl)
                    break;
            }
            if (end > a) {
                if (m->cmove && any)
                    (*order)++;
                any = 1;
                hw = cluster_draw(c, k, m, q, a, end, out != 0, k->per_prim ? k->order + leaf[a] * SPLIT_LEAF : *order, patch, now,
                                  va, clip, &made);
                used += q->nrec;
                *(hw ? &x->split_mem->unit : &x->split_mem->cpu) += (end - a - out) * SPLIT_LEAF;
            }
            if (!hw) {
                if (!cpu && !c->xf_compare) {   /* the runs before this one: all of the unit */
                    for (unsigned j = 0; j < q->leaf0 + a; j++) {
                        const unsigned l = m->cleaf[j];
                        run_add(x, l * SPLIT_LEAF, (l + 1u) * SPLIT_LEAF < ntri ? (l + 1u) * SPLIT_LEAF : ntri, 1, *order);
                    }
                }
                if (last_hw && !k->per_prim && !m->cmove)
                    (*order)++;
                cpu = 1;
            }
            if (end > a)
                last_hw = hw;
            if (c->xf_compare || cpu)
                for (unsigned j = a; j < b; j++) {
                    const unsigned l = leaf[j];
                    run_add(x, l * SPLIT_LEAF, (l + 1u) * SPLIT_LEAF < ntri ? (l + 1u) * SPLIT_LEAF : ntri,
                            hw || q->cls == LEAF_OUT || (mixed && (m->cls[l] & LEAF_OUT)), *order);
                }
        }
    }
    if (!c->xf_compare && !cpu)
        run_add(x, 0, ntri, 1, *order);
    if (2u * made > used) {
        if (++m->cmiss >= CL_MISS)
            m->cmiss = 0, m->coff = CL_OFF;
    } else {
        m->cmiss = 0;
    }
    return 1 + cpu;
}

/* Draws the leaves of a draw call that the unit can draw. 0: nothing done. 1: no triangle for the software path.
 * 2: the runs are in x->run. */
static int xf_split(struct sgl_ctx *c, const struct sgl_xf_call *k, unsigned ntri, struct xf_mesh *m)
{
    struct sgl_xf_frame *x = c->xf;
    if (!m || m->bad)
        return 0;
    int dz;
    if (xf_state(c, k, k->order, k->per_prim ? ntri : 1u, &dz) >= 0 ||
        (!k->per_prim && (uint64_t)k->order + m->nleaf > SGL_ORDER_MAX))
        return 0;
    if (x->cap_run < 2u * m->nleaf + 2u) {
        void *p = realloc(x->run, (2u * m->nleaf + 2u) * sizeof *x->run);
        if (!p)
            return 0;
        x->run = p;
        p = realloc(x->leaf, (2u * m->nleaf + 2u) * sizeof *x->leaf);
        if (!p)
            return 0;
        x->leaf = p;
        x->cap_run = 2u * m->nleaf + 2u;
    }
    int patch = 0;
    uint32_t now = 0;
    PROF_T(pm0);
    const int stable = mesh_stable(c, k, m);
    const int direct = !stable && mesh_direct(c, k, m);
    if (!direct)
        mesh_records(c, k, m, &patch, &now, stable);
    PROF_ADD(SGL_P_MREC, pm0);
    int va = !m->a_ok && xf_alpha_used(c, k);
    /* own records for each triangle (xf_alpha_expand); a leaf that needs the clip takes the software path then: the clip
     * interpolates the alpha of the vertices */
    const int ex = !direct && va && xf_alpha_each(c, k) && !tri_alpha_same(c, k);
    if (va && (!x->hw.valpha || ((c->en & SGL_E_ALPHA_TEST) && !x->hw.alpha_test)))   /* as xf_alpha_fb */
        return 0;
    if (!va && !sgl_xf_alpha_pass(c, m->a)) {   /* no entries on both paths */
        x->draws++;
        return 1;
    }
    struct sgl_xf_split *sp = x->split_mem;
    const unsigned limit = 1u << x->hw.vstore_log2;
    uint32_t order = k->order;
    int last_hw = 0, cpu = 0;   /* last_hw: the last run with entries was one of the unit */
    x->nrun = 0;
    struct leaf_class lq = { c, m };
    PROF_T(pc0);
    int done = 0;
    if (!direct && !ex && !x->ucp.on)
        done = split_clusters(c, k, ntri, m, patch, now, va, &order);
    if (!direct && !done)
        par_run(m->nleaf, LEAF_MIN, leaf_class_part, &lq);
    PROF_ADD(SGL_P_MCLS, pc0);
    /* A batch: leaves of the unit with the same order. A leaf outside makes no entries, thus it does not end a batch
     * (with one order for each triangle it does: the order of the unit is the base plus the triangle number). */
    unsigned l = done ? m->nleaf : 0u;
    cpu = done == 2;
    if (x->bands && !direct && !done) {
        const int b = split_bands(c, k, ntri, m, patch, now, va, ex, &order);
        if (b)
            l = m->nleaf, cpu = b == 2;
    }
    while (l < m->nleaf) {
        unsigned nl = 0, e = l, last = l;   /* last: after the last leaf of the batch */
        uint32_t nrec = 0;
        int stop = 0;   /* a leaf that the software path must draw */
        int lclip = 0;  /* a leaf of the batch needs the clip list */
        for (; e < m->nleaf; e++) {
            if (m->cls[e] & LEAF_OUT) {
                if (nl && (k->per_prim || (direct && m->place)))
                    break;
                continue;
            }
            int bok = (m->cls[e] & LEAF_OK) != 0;
            if (!(m->cls[e] & LEAF_RANGE) || (m->cls[e] & LEAF_UCUT) || (!bok && (ex || !xf_clip_ok(c)))) {
                stop = 1;
                break;
            }
            uint32_t n = ex ? 3u * SPLIT_LEAF : m->g0[e + 1u] - m->g0[e];
            if (nl && nrec + n > limit)
                break;
            x->leaf[nl++] = e;
            lclip |= !bok;
            nrec += n;
            last = e + 1u;
        }
        unsigned t0 = l * SPLIT_LEAF, t1;
        int hw = 1;
        PROF_T(pd0);
        if (nl)
            hw = mesh_draw(c, k, m, x->leaf, nl, k->per_prim ? k->order + x->leaf[0] * SPLIT_LEAF : order, patch, now,
                           va, ex, lclip, direct);
        PROF_ADD(SGL_P_MDRAW, pd0);
        if (nl && !hw) {
            /* no room: the software path draws the leaves up to the last one of the batch */
            t1 = last * SPLIT_LEAF < ntri ? last * SPLIT_LEAF : ntri;
            if (last_hw && !k->per_prim)
                order++;
            last_hw = 0, cpu = 1;
            run_add(x, t0, t1, 0, order);
            sp->cpu += t1 - t0;
            l = last;
            continue;
        }
        t1 = e * SPLIT_LEAF < ntri ? e * SPLIT_LEAF : ntri;
        if (nl)
            last_hw = 1;
        if (t1 > t0)
            run_add(x, t0, t1, 1, order);
        sp->unit += nl * SPLIT_LEAF;
        sp->outside += t1 - t0 > nl * SPLIT_LEAF ? t1 - t0 - nl * SPLIT_LEAF : 0u;
        if (stop) {
            t0 = e * SPLIT_LEAF, t1 = (e + 1u) * SPLIT_LEAF < ntri ? (e + 1u) * SPLIT_LEAF : ntri;
            if (last_hw && !k->per_prim)
                order++;
            last_hw = 0, cpu = 1;
            run_add(x, t0, t1, 0, order);
            sp->cpu += t1 - t0;
            e++;
        }
        l = e;
    }
    sp->draws++;
    /* the next use is cut at once, unless the whole draw call is inside now */
    if (direct)   /* else mesh_records has made it */
        leaves_box(m, m->wb);
    struct box_corners whole;
    box_make(c, m->wb, m->wb + 3, &whole);
    m->clip = !box_ok(c, &whole);
    x->last_order = order;
    if (cpu) {   /* a fall back of a part of the draw call */
        x->fb[SGL_XF_FB_CLIP]++;
        c->st.fallback++;
    }
    return 2;
}

static int xf_draw_parts(struct sgl_ctx *c, const struct sgl_xf_call *k);

/* 1: the box lo .. hi of the positions (16.16) is outside the view (the draw call makes no entries) */
int sgl_xf_outside(struct sgl_ctx *c, const int32_t lo[3], const int32_t hi[3])
{
    struct sgl_xf_frame *x = c->xf;
    PROF_T(tb0);
    box_make(c, lo, hi, &x->obox);
    x->obox_class = box_class(c, lo, hi, &x->obox);
    x->obox_ok = 1;
    memcpy(x->obox_lo, lo, sizeof x->obox_lo), memcpy(x->obox_hi, hi, sizeof x->obox_hi);
    const int r = x->obox_class == BOX_OUT;
    PROF_ADD(SGL_P_BOX, tb0);
    x->draws += (unsigned)r;
    return r;
}

int sgl_xf_draw(struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    struct sgl_xf_frame *x = c->xf;
    if (!c->xf_on || !x)
        return 0;
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("SGPU_XF_SPLIT");   /* 0: a draw call with a part that needs the clip takes the software path */
        on = !(e && e[0] == '0');
    }
    x->whole = k;
    unsigned ntri = k->mode == 0 ? k->count / 3u : k->count - 2u;
    int cut = on && ntri >= 2u * SPLIT_LEAF && !k->depth_order && (!k->ix || k->lo <= 0xFFFFu);
    x->last_order = k->order;
    if (c->en & SGL_E_CLIP0) {
        /* the user clip plane: only the leaves of a mesh, each against the plane (xf_split); the leaves that it
         * cuts take the software path */
        int r = 0;
        if (cut) {
            ucp_make(c, x);
            x->ucp.on = 1;
            PROF_T(tsp0);
            r = xf_split(c, k, ntri, mesh_get(c, k, ntri, 1));
            PROF_ADD(SGL_P_SPLIT, tsp0);
            x->ucp.on = 0;
        }
        if (!r) {
            x->why = SGL_XF_FB_CLIP;
            x->fb[SGL_XF_FB_CLIP]++;
            c->st.fallback++;
        }
        return r;
    }
    if (cut) {
        PROF_T(tm0);
        struct xf_mesh *m = mesh_get(c, k, ntri, 0);
        PROF_ADD(SGL_P_MESHGET, tm0);
        if (m && m->clip) {
            PROF_T(tsp0);
            int r = xf_split(c, k, ntri, m);
            PROF_ADD(SGL_P_SPLIT, tsp0);
            if (r)
                return r;
        }
    }
    /* a draw call that needs the clip: its leaves first (those outside make no work), else the clip list for all of it */
    x->clip_mode = !cut;
    int r = xf_draw_parts(c, k);
    if (r || !cut || x->why != SGL_XF_FB_CLIP)
        return r;
    r = xf_split(c, k, ntri, mesh_get(c, k, ntri, 1));
    if (!r && xf_clip_ok(c)) {
        x->clip_mode = 1;
        r = xf_draw_parts(c, k);
        if (!r)   /* counted twice: the last reason stays */
            x->fb[SGL_XF_FB_CLIP]--, c->st.fallback--;
    }
    if (r) {   /* xf_split counts the fall back if a part remains */
        x->fb[SGL_XF_FB_CLIP]--;
        c->st.fallback--;
    }
    return r;
}

/* Blocks of 16 triangles (48 indices of a list, 18 of a strip) from triangle t on that keep the vertex range of a part
 * within the limit: returns the number of triangles and the range with them. The block that does not fit is for the
 * loop over single triangles, thus the parts are the same as without the blocks. */
#define IX_BLOCK 16u
static unsigned ix_blocks(const struct sgl_xf_call *k, unsigned t, unsigned total, unsigned limit, unsigned *lo, unsigned *hi)
{
    if (k->type == GL_UNSIGNED_BYTE || ((uintptr_t)k->ix & 1u))
        return 0;
    const unsigned step = k->mode == 0 ? 3u : 1u, len = k->mode == 0 ? 3u * IX_BLOCK : IX_BLOCK + 2u;
    const uint16_t *p = (const uint16_t *)(const void *)k->ix + (size_t)step * t;
    unsigned n = 0;
    for (; n + IX_BLOCK <= total - t; n += IX_BLOCK, p += step * IX_BLOCK) {
        uint16_t a = 0xFFFFu, b = 0;
        for (unsigned i = 0; i < len; i++)
            a = p[i] < a ? p[i] : a, b = p[i] > b ? p[i] : b;
        const unsigned nlo = a < *lo ? a : *lo, nhi = b > *hi ? b : *hi;
        if (nhi - nlo + 1u > limit)
            break;
        *lo = nlo, *hi = nhi;
    }
    return n;
}

/* A draw call with more vertices than the vertex store holds: split into parts of at most the store size. Triangles
 * and strips, with and without indices (fans need the first vertex in each part: no split). Each part is a draw
 * call of the unit with its own range of vertices, indices and order (one order for each triangle: the base plus the
 * triangle offset of the part). If a part falls back for any reason, the state is restored and the whole draw call
 * is counted as one fall back with that reason. */
static int xf_draw_parts(struct sgl_ctx *c, const struct sgl_xf_call *k)
{
    struct sgl_xf_frame *x = c->xf;
    const unsigned limit = 1u << x->hw.vstore_log2;   /* the same for each draw call of a context */
    if (k->hi - k->lo + 1u <= limit || k->mode == 2 || k->depth_order || k->count < 3)
        return xf_draw_one(c, k, 0);
    struct {
        size_t nbytes, ndesc, nseq, last_desc, clip_tris, xunits, xworst, bank, draws, tris;
        uint32_t link;
        int hw_dz;
        unsigned nb;
        uint32_t b1;
    } s0 = { x->nbytes, x->ndesc, x->nseq, x->last_desc, x->clip_tris, x->xunits, x->xworst, x->bank, x->draws, x->tris,
             x->ndesc ? x->desc[x->last_desc * SGPU_XF_DESC_WORDS + 62] : 0u, x->hw_dz,
             x->nb, x->b1[x->nb] };
    const size_t isz = k->type == GL_UNSIGNED_BYTE ? 1u : 2u;
    const unsigned total = k->mode == 0 ? k->count / 3u : k->count - 2u;   /* triangles */
    unsigned tb = 0, part = 0;
    int ok = 1;
    struct sgl_xf_parts *pt = NULL;
    if (k->ix && c->element_buffer) {
        const uint32_t ver = c->buf[c->element_buffer].version;
        pt = &x->parts[((uint32_t)((uintptr_t)k->ix >> 1) * 0x9E3779B1u ^ ver * 0x85EBCA6Bu ^ k->count) >> 16 & (SGL_XF_PARTS_N - 1u)];
        if (pt->version != ver || pt->ix != k->ix || pt->count != k->count || pt->mode != k->mode || pt->type != k->type) {
            pt->version = ver, pt->ix = k->ix, pt->count = k->count, pt->mode = k->mode, pt->type = k->type;
            pt->n = 0;
        }
    }
    while (tb < total && ok) {
        struct sgl_xf_call sub = *k;
        unsigned n;   /* triangles of this part */
        if (!k->ix) {
            n = k->mode == 0 ? limit / 3u : limit - 2u;   /* strips: an even count keeps the face parity */
            if (n > total - tb)
                n = total - tb;
            sub.first = k->first + (k->mode == 0 ? 3u * tb : tb);
            sub.count = k->mode == 0 ? 3u * n : n + 2u;
            sub.lo = sub.first, sub.hi = sub.first + sub.count - 1u;
        } else if (pt && part < pt->n) {
            n = pt->p[part].n;
            sub.ix = k->ix + (k->mode == 0 ? 3u * tb : tb) * isz;
            sub.count = k->mode == 0 ? 3u * n : n + 2u;
            sub.lo = pt->p[part].lo, sub.hi = pt->p[part].hi;
            part++;
        } else {
            unsigned lo = ~0u, hi = 0;
            n = ix_blocks(k, tb, total, limit, &lo, &hi);
            while (tb + n < total) {
                unsigned v[3], nlo = lo, nhi = hi;
                for (int q = 0; q < 3; q++) {
                    v[q] = ix_at(k, k->mode == 0 ? 3u * (tb + n) + (unsigned)q : tb + n + (unsigned)q);
                    nlo = v[q] < nlo ? v[q] : nlo, nhi = v[q] > nhi ? v[q] : nhi;
                }
                if (n > 0 && nhi - nlo + 1u > limit)
                    break;
                lo = nlo, hi = nhi, n++;
            }
            if (k->mode == 1 && (n & 1u) && tb + n < total && n > 1) {
                n--;   /* an even count of triangles: the same face parity in the next part */
                lo = ~0u, hi = 0;
                for (unsigned i = 0; i < n + 2u; i++) {
                    unsigned v = ix_at(k, tb + i);
                    lo = v < lo ? v : lo, hi = v > hi ? v : hi;
                }
            }
            sub.ix = k->ix + (k->mode == 0 ? 3u * tb : tb) * isz;
            sub.count = k->mode == 0 ? 3u * n : n + 2u;
            sub.lo = lo, sub.hi = hi;
            if (pt && part == pt->n) {     /* keep the part for the next frames */
                if (pt->n == pt->cap) {
                    void *q = realloc(pt->p, (pt->cap ? 2u * pt->cap : 8u) * sizeof *pt->p);
                    if (q)
                        pt->p = q, pt->cap = pt->cap ? 2u * pt->cap : 8u;
                }
                if (pt->n < pt->cap) {
                    pt->p[pt->n].n = n, pt->p[pt->n].lo = lo, pt->p[pt->n].hi = hi;
                    pt->n++;
                }
            }
            part++;
        }
        if (k->per_prim)
            sub.order = k->order + tb;
        ok = xf_draw_one(c, &sub, 1);
        tb += n;
    }
    if (ok) {
        x->split++;
        return 1;
    }
    /* back to the state before the first part */
    unsigned why = x->why;
    data_rewind(x, s0.nbytes);
    x->ndesc = s0.ndesc, x->nseq = s0.nseq, x->last_desc = s0.last_desc, x->clip_tris = s0.clip_tris, x->xunits = s0.xunits, x->xworst = s0.xworst, x->bank = (uint32_t)s0.bank;
    for (unsigned b = s0.nb + 1u; b <= x->nb; b++)
        x->b0[b] = x->b1[b] = 0;
    x->nb = s0.nb, x->b1[s0.nb] = s0.b1;
    x->draws = (unsigned)s0.draws, x->tris = (unsigned)s0.tris, x->hw_dz = s0.hw_dz;
    if (s0.ndesc)
        x->desc[s0.last_desc * SGPU_XF_DESC_WORDS + 62] = s0.link;
    x->fb[why]++;
    c->st.fallback++;
    return 0;
}

/* ------------------------------------------------------- back end parts -- */

static size_t align64(size_t v) { return (v + 63u) & ~(size_t)63u; }

size_t sgl_xf_bytes(const struct sgl_xf_frame *x)
{
    return align64(x->ndesc * SGPU_XF_DESC_WORDS * 4u) + align64(x->nbytes) + align64(16u * (x->bank + 4u)) +
           align64(16u * x->clip_tris);
}

/* the offset of the banks in the job region */
static size_t sgl_xf_bank_off(const struct sgl_xf_frame *x)
{
    return align64(x->ndesc * SGPU_XF_DESC_WORDS * 4u) + align64(x->nbytes);
}

/* the offset of the clip list in the job region */
size_t sgl_xf_clip_off(const struct sgl_xf_frame *x)
{
    return sgl_xf_bytes(x) - align64(16u * x->clip_tris);
}

/* Front to back order. If a line has more active objects than the line walker can hold, it keeps the first ones in the
 * draw order and drops the others. Thus the near objects must come first. Opaque draw calls with GL_LESS and depth
 * write give the same picture in each sequence (the same depth in two of them: the first one wins), thus the
 * descriptors of a run of such draw calls (number run, gl_draw.c) change places: the links of the chain follow the
 * depth key, and the orders of the run are given again in that sequence. The orders of the list stay ascending, thus
 * the list sort still needs one pass. The sort is stable. Returns the slot of the first descriptor. */
static size_t xf_front(struct sgl_xf_frame *x)
{
    static struct sgl_xf_seq *t;
    static size_t cap;
    struct sgl_xf_seq *q = x->seq;
    if (!x->nseq)
        return 0;
    if (!x->front || x->nseq < 2)
        return q[0].slot;
    if (cap < x->nseq) {
        void *p = realloc(t, x->cap_seq * sizeof *t);
        if (!p)
            return q[0].slot;
        t = p, cap = x->cap_seq;
    }
    int moved = 0;
    for (size_t a = 0, b; a < x->nseq; a = b) {
        unsigned up = 1;   /* the keys are in sequence */
        for (b = a + 1; b < x->nseq && q[a].run && q[b].run == q[a].run; b++)
            up &= q[b].key >= q[b - 1].key;
        if (up)
            continue;
        moved = 1;
        const size_t n = b - a;
        struct sgl_xf_seq *s = q + a, *d = t;
        if (n < 48) {
            for (size_t i = 1; i < n; i++) {   /* only slot and key move, the orders stay */
                const uint32_t slot = s[i].slot;
                const uint16_t key = s[i].key;
                size_t j = i;
                for (; j > 0 && s[j - 1].key > key; j--)
                    s[j].slot = s[j - 1].slot, s[j].key = s[j - 1].key;
                s[j].slot = slot, s[j].key = key;
            }
            continue;
        }
        uint32_t cnt[2][256] = { { 0 } };
        for (size_t i = 0; i < n; i++)
            cnt[0][s[i].key & 255u]++, cnt[1][s[i].key >> 8]++;
        for (unsigned p = 0; p < 2; p++) {
            uint32_t sum = 0;
            for (unsigned i = 0; i < 256; i++) {
                const uint32_t v = cnt[p][i];
                cnt[p][i] = sum, sum += v;
            }
            for (size_t i = 0; i < n; i++) {
                const size_t o = cnt[p][s[i].key >> (8u * p) & 255u]++;
                d[o].slot = s[i].slot, d[o].key = s[i].key;
                d[i].order = s[i].order, d[i].run = s[i].run;
            }
            struct sgl_xf_seq *v = s;
            s = d, d = v;
        }
    }
    if (!moved)
        return q[0].slot;
    for (size_t i = 0; i < x->nseq; i++) {
        uint32_t *w = x->desc + q[i].slot * SGPU_XF_DESC_WORDS;
        w[1] = (w[1] & 0xFFFF0000u) | q[i].order;   /* order_base (sgpu_xf_desc_pack) */
        w[62] = i + 1u < x->nseq ? (uint32_t)(q[i + 1u].slot * SGPU_XF_DESC_WORDS * 4u) : 0u;
    }
    return q[0].slot;
}

/* the CPU part of the list: without the ranges of the unit (compare mode: a copy in *tmp, to be freed) */
static const struct sgpu_entry *cpu_list(const struct sgl_frame *f, size_t *n, struct sgpu_entry **tmp)
{
    const struct sgl_xf_frame *x = f->xf;
    *tmp = NULL, *n = f->units;
    if (!x || !x->nexcl)
        return f->list;
    *n = 0;
    if (!(*tmp = malloc((f->units + 1u) * sizeof **tmp)))
        return NULL;
    for (size_t r = 0, u = 0; r <= x->nexcl; r++) {
        size_t e = r < x->nexcl ? x->excl[r][0] : f->units;
        if (e > u) {
            memcpy(*tmp + *n, f->list + u, (e - u) * sizeof **tmp);
            *n += e - u;
        }
        if (r < x->nexcl)
            u = x->excl[r][1];
    }
    return *tmp;
}

/* Copy descriptors (hw.copy). Entries of the CPU that come after a draw call of the unit (the clipped part of a draw call,
 * lines, text) stood in front of its entries in the input list. The orders then do not ascend and the list sort needs three
 * passes. Here the entries behind the first draw call become segments, and the unit copies them into its output list in
 * front of the next draw call (seq after xf_front). An entry with the order of a draw call goes in front of it, as before: the
 * sorted list does not change. The sources are at the end of the input list, where the output cannot reach them before they are
 * read. No segments: the orders do not ascend anyway, too many segments, or no room. */
static void xf_weave(struct sgl_xf_frame *x, const struct sgl_frame *f, size_t units)
{
    struct sgpu_entry *tmp;
    size_t n;
    x->nseg = 0, x->copied = 0;
    const struct sgpu_entry *l = cpu_list(f, &n, &tmp);
    x->head = n;
    if (!l || !x->hw.copy || !x->nseq || x->order_sat || x->tie)
        goto end;
    size_t s = 0, head = 0, room = 0, nseg = 0;
    unsigned before = 0;
    for (size_t u = 0; u < n;) {
        __builtin_prefetch(&l[u + 24u]);   /* the list is larger than the caches */
        const unsigned o = sgpu_order(&l[u]), k = sgpu_units(&l[u]);
        if (o < before)
            goto end;
        before = o;
        size_t from = s;
        while (s < x->nseq && x->seq[s].order < o)
            s++;
        if (!s) {
            head += k;
        } else {
            if (s != from || !nseg) {
                if (nseg == SGL_XF_SEGS)
                    goto end;
                x->seg[nseg].u = u, x->seg[nseg].n = 0, x->seg[nseg].at = s;
                nseg++;
            }
            x->seg[nseg - 1u].n += k;
        }
        u += k;
    }
    if (!nseg)
        goto end;
    /* the longest output: each triangle survives */
    size_t out = n + 2u;
    for (size_t i = 0; i < x->nseq; i++) {
        const uint32_t *w = x->desc + x->seq[i].slot * SGPU_XF_DESC_WORDS;
        if (i && x->seq[i].order < x->seq[i - 1u].order)
            goto end;
        const size_t nt = ((w[0] >> SGPU_XF_D0_PRIM_SH) & 3u) == 0u ? w[59] / 3u : w[59];
        out += w[0] & SGPU_XF_D0_RASTER ? 2u * nt : nt;
    }
    for (size_t i = 0; i < nseg; i++)
        room += (x->seg[i].n + 3u) & ~(size_t)3u;
    if (room + 4u > units || out > ((units - room) & ~(size_t)3u))
        goto end;
    size_t src = (units - room) & ~(size_t)3u;
    for (size_t i = 0; i < nseg; i++) {
        x->seg[i].src = src;
        src += (x->seg[i].n + 3u) & ~(size_t)3u;
    }
    x->nseg = nseg, x->head = head, x->copied = n - head;
end:
    free(tmp);
}

struct place {
    const struct sgl_xf_frame *x;
    uint32_t *wd;
    uint32_t dbus, abus, bbus;
    int first;   /* the first descriptor is not in slot 0: offset 0 is a link */
};

/* the descriptors of the draw calls i0 .. i1 - 1 with bus addresses */
static void place_part(void *arg, unsigned part, uint32_t i0, uint32_t i1)
{
    const struct place *p = arg;
    const struct sgl_xf_frame *x = p->x;
    (void)part;
    for (uint32_t s = i0; s < i1; s++) {
        const size_t i = x->seq[s].slot;
        const uint32_t *src = x->desc + i * SGPU_XF_DESC_WORDS;
        /* only the last 16 words change; the list is not in the sequence of the memory, thus all lines of the next
         * descriptor are loaded ahead */
        uint32_t t[16];
        if (s + 1u < i1)
            for (unsigned j = 0; j < 2u * SGPU_XF_DESC_WORDS; j += 8u)
                __builtin_prefetch(x->desc + x->seq[s + 1u].slot * SGPU_XF_DESC_WORDS + j);
        memcpy(t, src + 48, sizeof t);
        if (t[8] < SGL_XF_JOB_BYTES)   /* else the bus address of records that stay (sgl_xf_draw) */
            t[8] += p->abus;
        if (((src[0] >> SGPU_XF_D0_IDX_SH) & 3u) != SGPU_XF_IDX_NONE)
            t[10] += t[10] < SGL_XF_JOB_BYTES ? p->abus : 0u;   /* else indices that stay (idx_stay) */
        t[13] += p->bbus;
        if (t[14] || (p->first && x->seq[x->nseq - 1u].slot != i))
            t[14] += p->dbus;
        uint32_t *d = p->wd + i * SGPU_XF_DESC_WORDS;
        memcpy(d, src, 48u * sizeof *d);
        memcpy(d + 48, t, sizeof t);
        if (src[0] & SGPU_XF_D0_EXT)   /* the EXT block */
            memcpy(p->wd + (i + 1u) * SGPU_XF_DESC_WORDS, src + SGPU_XF_DESC_WORDS,
                   (src[0] & SGPU_XF_D0_EXT2 ? 3u : 1u) * SGPU_XF_DESC_WORDS * sizeof *d);
    }
}

int sgl_xf_place(struct sgl_xf_frame *x, const struct sgl_frame *f, uint32_t ubus, size_t units, uint8_t *mem, uint32_t bus,
                 size_t size, uint32_t *job, uint32_t *bank)
{
    size_t dsz = align64(x->ndesc * SGPU_XF_DESC_WORDS * 4u), ddat = align64(x->nbytes);
    if (sgl_xf_bytes(x) > size)
        return -1;
    uint32_t dbus = bus, abus = bus + (uint32_t)dsz, bbus = abus + (uint32_t)ddat;
    const size_t first = xf_front(x);
    xf_weave(x, f, units);
    const size_t cpos = sgl_xf_bytes(x);   /* the copy descriptors: behind the clip list */
    if (x->nseg && cpos + x->nseg * SGPU_XF_DESC_WORDS * 4u > size)
        x->head += x->copied, x->nseg = x->copied = 0;
    struct place p = { x, (uint32_t *)(void *)mem, dbus, abus, bbus, first != 0 };
    par_run((uint32_t)x->nseq, 16u, place_part, &p);   /* each draw call has one entry in seq */
    for (size_t i = 0; i < x->nseg; i++) {
        uint32_t w[SGPU_XF_DESC_WORDS] = { SGPU_XF_D0_COPY };
        const size_t at = x->seg[i].at, off = cpos + i * sizeof w;
        w[56] = ubus + 16u * (uint32_t)x->seg[i].src;
        w[59] = (uint32_t)x->seg[i].n;
        w[62] = at < x->nseq ? dbus + x->seq[at].slot * (uint32_t)sizeof w : 0u;
        memcpy(mem + off, w, sizeof w);
        p.wd[x->seq[at - 1u].slot * SGPU_XF_DESC_WORDS + 62u] = dbus + (uint32_t)off;
    }
    par_copy(mem + dsz, x->data, x->nbytes);
    *job = dbus + (uint32_t)(first * SGPU_XF_DESC_WORDS * 4u);
    *bank = bbus;
    return 0;
}

size_t sgl_xf_cpu_part(const struct sgl_frame *f, struct sgpu_entry *dst)
{
    const struct sgl_xf_frame *x = f->xf;
    struct sgpu_entry *tmp;
    size_t n;
    const struct sgpu_entry *l = cpu_list(f, &n, &tmp);
    if (!l)
        return 0;
    if (sgl_xf_has_job(x) && x->nseg) {
        n = x->head;
        for (size_t i = 0; i < x->nseg; i++)
            memcpy(dst + x->seg[i].src, l + x->seg[i].u, x->seg[i].n * sizeof *dst);
    }
    memcpy(dst, l, n * sizeof *dst);
    free(tmp);
    return n;
}

/* ------------------------------------------------------------ the clip list -- */

static uint32_t mem_rd32(const struct sgpu_xf_mem *m, unsigned nm, uint32_t a)
{
    for (unsigned i = 0; i < nm; i++)
        if (a >= m[i].base && a - m[i].base <= m[i].size - 4u) {
            uint32_t v;
            memcpy(&v, m[i].p + (a - m[i].base), 4);
            return v;
        }
    return 0;
}

static unsigned mem_rd8(const struct sgpu_xf_mem *m, unsigned nm, uint32_t a)
{
    return mem_rd32(m, nm, a & ~3u) >> (8u * (a & 3u)) & 0xFFu;
}

/* The entries of the clip cases of a job: rec is the clip list (4 words for each of the n cases), list the output list
 * with units units (and room for cap). The entries of a case go in front of the unit with its number (the order of the
 * draw call; equal numbers: the order of the records). m: the memory regions with the descriptors, the records and the
 * indices. Returns the units, or (size_t)-1 if the list has no room (the list is not changed). */
size_t sgl_xf_clip_insert(const struct sgpu_xf_hw *hw, const struct sgpu_xf_mem *m, unsigned nm, const uint32_t *rec,
                          size_t n, struct sgpu_entry *list, size_t units, size_t cap)
{
    if (!n)
        return units;
    size_t capx = 64, nx = 0;
    struct sgpu_entry *x = malloc(capx * sizeof *x);
    size_t *at = malloc((n + 1u) * sizeof *at);   /* at[i]: the first unit in x of case i */
    if (!x || !at)
        goto fail;
    for (size_t i = 0; i < n; i++) {
        uint32_t r[4];
        memcpy(r, rec + 4 * i, sizeof r);
        at[i] = nx;
        uint32_t w[SGPU_XF_DESC_WORDS];
        struct sgpu_xf_desc d;
        for (unsigned j = 0; j < SGPU_XF_DESC_WORDS; j++)
            w[j] = mem_rd32(m, nm, r[1] + 4u * j);
        if (sgpu_xf_desc_unpack(w, hw, &d))
            continue;
        if (d.ext) {
            for (unsigned j = 0; j < SGPU_XF_DESC_WORDS; j++)
                w[j] = mem_rd32(m, nm, r[1] + 4u * (SGPU_XF_DESC_WORDS + j));
            if (sgpu_xf_ext_unpack(w, &d.o))
                continue;
            if (d.o.ext2) {
                uint32_t w2[SGPU_XF_EXT2_WORDS];
                for (unsigned j = 0; j < SGPU_XF_EXT2_WORDS; j++)
                    w2[j] = mem_rd32(m, nm, r[1] + 512u + 4u * j);
                if (sgpu_xf_ext2_unpack(w2, &d.o))
                    continue;
            }
        }
        unsigned vn[3];
        uint32_t vr[3][8];
        int ok = 1;
        sgpu_xf_tri_vertices(d.prim, r[2], vn);
        for (int k = 0; k < 3; k++) {
            uint32_t ix = d.idx_type == SGPU_XF_IDX_NONE ? d.iaddr + vn[k]
                        : d.idx_type == SGPU_XF_IDX_U8   ? mem_rd8(m, nm, d.iaddr + vn[k])
                                                         : mem_rd8(m, nm, d.iaddr + 2u * vn[k]) |
                                                               mem_rd8(m, nm, d.iaddr + 2u * vn[k] + 1u) << 8;
            ix -= d.bias;
            ok &= ix < d.nrec;
            for (unsigned j = 0; ok && j < 8; j++)
                vr[k][j] = mem_rd32(m, nm, d.vaddr + 32u * ix + 4u * j);
        }
        if (!ok)
            continue;
        for (;;) {
            int nu = sgl_clip_case(hw, &d, (const uint32_t(*)[8])vr, r[2], x + nx, capx - nx);
            if (nu >= 0) {
                nx += (size_t)nu;
                break;
            }
            void *q = realloc(x, 2 * capx * sizeof *x);
            if (!q)
                goto fail;
            x = q;
            capx *= 2;
        }
    }
    at[n] = nx;
    if (units + nx + 1u > cap)
        goto fail;
    /* from the end: the units behind a case move by the units of the cases before and at it */
    size_t end = units, put = units + nx;
    for (size_t i = n; i-- > 0;) {
        size_t u = rec[4 * i], len = at[i + 1] - at[i];
        if (u > end)
            u = end;
        memmove(list + put - (end - u), list + u, (end - u) * sizeof *list);
        put -= end - u;
        end = u;
        memcpy(list + put - len, x + at[i], len * sizeof *list);
        put -= len;
    }
    free(x), free(at);
    return units + nx;
fail:
    free(x), free(at);
    return (size_t)-1;
}

size_t sgl_xf_clip_again(const struct sgpu_xf_hw *hw, const uint8_t *mem, uint32_t base, size_t size, uint32_t job,
                         uint32_t out, uint32_t out_len, uint32_t clips, uint32_t units, struct sgpu_entry *list, size_t cap)
{
    size_t nu = (size_t)-1, len = (size + 15u) & ~(size_t)15u;
    uint8_t *copy = malloc(len + (size_t)clips * 16u);
    uint32_t *work = malloc(sgpu_xf_job_work_words(hw) * 4u);
    if (copy && work) {
        memcpy(copy, mem, size);
        struct sgpu_xf_mem m = { copy, base, (uint32_t)(len + (size_t)clips * 16u), 0 };
        struct sgpu_xf_jstat js;
        sgpu_xf_job_clip(hw, &m, job, out, out_len, base + (uint32_t)len, clips, work, &js);
        if (!m.bad && js.clips == clips && js.units == units)
            nu = sgl_xf_clip_insert(hw, &m, 1, (const uint32_t *)(const void *)(copy + len), clips, list, units, cap);
    }
    free(copy), free(work);
    return nu;
}

void sgl_xf_regs(volatile uint32_t *regs, uint32_t job, uint32_t bank, const struct sgl_xf_frame *x, uint32_t src,
                 size_t cpu, uint32_t dst, uint32_t len)
{
    uint32_t lim[SGPU_VB_BANKS / 2] = { 0 };
    for (unsigned b = 0; b <= x->nb; b++)   /* the entries use no other bank */
        sgpu_vb_set(regs, lim, SGL_XF_BANK - b, bank + 16u * x->b0[b], x->b1[b] - x->b0[b], 0);
    regs[SGPU_R_SORT_SRC / 4] = src;
    regs[SGPU_R_SORT_DST / 4] = dst;
    regs[SGPU_R_SORT_TMP / 4] = src;
    regs[SGPU_R_SORT_LEN / 4] = len;
    regs[SGPU_R_XF_JOB / 4] = job;
    regs[SGPU_R_XF_OUT / 4] = src + 16u * (uint32_t)cpu;
    regs[SGPU_R_XF_OUT_LEN / 4] = len - (uint32_t)cpu;
    if (x->clip_tris) {
        regs[SGPU_R_XF_CLIPL / 4] = bank - (uint32_t)sgl_xf_bank_off(x) + (uint32_t)sgl_xf_clip_off(x);
        regs[SGPU_R_XF_CLIP_LEN / 4] = (uint32_t)x->clip_tris;
    }
}

int sgl_xf_compare(const struct sgl_frame *f, const struct sgpu_entry *hw, size_t hw_units, unsigned lines,
                   const char *who)
{
    size_t cap = f->units + 1;
    struct sgpu_entry *sw = malloc(cap * sizeof *sw);
    if (!sw)
        return -1;
    struct sgpu_sort_info info;
    size_t n = sgpu_list_sort_ref(sw, cap, f->list, f->units, lines, &info);
    struct sgpu_entry *pk = NULL;
    for (size_t i = 0; i < hw_units; i += sgpu_units(&hw[i]))
        if (sgpu_op(&hw[i]) == SGPU_OP_PTRI) {
            /* packed triangles (G_PACK_TRI): compare the packed form of both lists */
            pk = malloc((hw_units + n) * sizeof *pk);
            if (!pk) {
                free(sw);
                return -1;
            }
            size_t nh = sgpu_list_pack(pk, hw, hw_units), ns = sgpu_list_pack(pk + hw_units, sw, n);
            memcpy(sw, pk + hw_units, ns * sizeof *sw);
            hw = pk, hw_units = nh, n = ns;
            break;
        }
    int r = 0;
    if (n != hw_units) {
        r = 1;
        fprintf(stderr, "sgpuGL %s: frame %u: the sorted list has %zu units, the software list %zu\n", who, f->frame,
                hw_units, n);
    }
    size_t m = n < hw_units ? n : hw_units;
    for (size_t i = 0; i < m; i++)
        if (memcmp(&sw[i], &hw[i], sizeof *sw)) {
            r = 1;
            fprintf(stderr, "sgpuGL %s: frame %u: unit %zu is %08x %08x %08x %08x, software %08x %08x %08x %08x\n",
                    who, f->frame, i, hw[i].w[0], hw[i].w[1], hw[i].w[2], hw[i].w[3], sw[i].w[0], sw[i].w[1],
                    sw[i].w[2], sw[i].w[3]);
            break;
        }
    free(pk);
    free(sw);
    return r;
}

void sgl_xf_report(const struct sgl_frame *f, const char *who)
{
    const struct sgl_xf_frame *x = f->xf;
    if (!x)
        return;
    static const char *nm[SGL_XF_FB_N] = { "view", "depth_order", "order", "light", "setup", "array",
                                           "size", "range", "alpha", "clip", "mem" };
    fprintf(stderr, "sgpuGL %s: frame %u: unit %u draw calls (%u triangles, %zu descriptors, %u records, %zu bytes)",
            who, f->frame, x->draws, x->tris, x->ndesc, x->bank, sgl_xf_bytes(x));
    for (int i = 0; i < SGL_XF_FB_N; i++)
        if (x->fb[i])
            fprintf(stderr, ", fall back %s %u", nm[i], x->fb[i]);
    if (x->dropped)
        fprintf(stderr, ", list full: %u draw calls not drawn", x->dropped);
    fprintf(stderr, "\n");
}

/* ------------------------------------------------------- back end hwsim -- */

#define HS_BASE   0x10000000u
#define HS_BUF    (p->buf)        /* the list buffer U (and the size of the sorted list): hs_init */
#define HS_UNITS  (HS_BUF / 16u)
#define HS_XF     SGL_XF_JOB_BYTES
#define HS_REC    (12u << 20)   /* the vertex records that stay, after the job region (as on the Zybo) */

struct hs_priv;
static const struct hs_priv *be_hwsim_priv(void);

struct hs_priv {
    size_t buf;                 /* bytes of a list buffer: 16 MiB (as the sw back end with the window of N4, 80 MiB),
                                 * 4 MiB with SGPU_XF_DUMP (the memory of tb_sgpu_xf_sys); SGPU_LIST_MIB sets it */
    unsigned W, H;
    uint32_t caps;
    struct sgpu_xf_hw hw;
    uint8_t *mem;               /* HS_BUF list U, then HS_XF job memory */
    struct sgpu_entry *dst;
    uint32_t *work;
    unsigned frames, equal, differ, ties, jobs;
    unsigned long long clips, clip_again;
    unsigned long long copies;  /* copy descriptors */
    unsigned pass3;             /* sorted lists with 3 passes */
    unsigned long long units, draws, tris;
    unsigned long fb[SGL_XF_FB_N];
    struct sgpu_xf_stat st;
    const char *dump;
    long dump_first, dump_n;
    /* overlap test: the records that the job of the last frame read, with their hashes */
    struct hs_ref { size_t off, len; uint32_t hash; } *ref;
    size_t nref, cref;
    unsigned long long ref_checked;
    unsigned ref_changed;
    unsigned refused;           /* frames without a list: larger than the list buffer (SGPU_LIST_MIB) */
    FILE *hash;                 /* SGPU_LIST_HASH */
};

static uint32_t hs_hash(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

/* The hardware reads the records of the last frame while the driver builds the next one (overlap): they must not
 * change until the next submit. */
static void hs_check_refs(struct hs_priv *p, unsigned frame)
{
    const uint8_t *rec = p->mem + HS_BUF + HS_XF;
    unsigned bad = 0;
    for (size_t i = 0; i < p->nref; i++) {
        p->ref_checked++;
        bad += hs_hash(rec + p->ref[i].off, p->ref[i].len) != p->ref[i].hash;
    }
    if (bad) {
        fprintf(stderr, "sgpuGL hwsim: frame %u: %u record ranges of the frame in flight changed\n", frame, bad);
        p->ref_changed += bad;
        p->differ++;
    }
    p->nref = 0;
}

static void hs_keep_refs(struct hs_priv *p, const struct sgl_xf_frame *x)
{
    const uint8_t *rec = p->mem + HS_BUF + HS_XF;
    for (size_t i = 0; i < x->ndesc; i++) {
        const uint32_t *w = x->desc + i * SGPU_XF_DESC_WORDS;
        if (w[0] & SGPU_XF_D0_EXT)
            i += (w[0] & SGPU_XF_D0_EXT2) ? 3u : 1u;
        if (w[56] < SGL_XF_JOB_BYTES)
            continue;
        uint32_t wc[SGPU_XF_DESC_WORDS];
        struct sgpu_xf_desc d;
        memcpy(wc, w, sizeof wc);
        wc[61] = 0;
        if (sgpu_xf_desc_unpack(wc, &p->hw, &d))
            continue;
        if (p->nref == p->cref) {
            size_t n = p->cref ? 2 * p->cref : 256;
            void *q = realloc(p->ref, n * sizeof *p->ref);
            if (!q)
                return;
            p->ref = q;
            p->cref = n;
        }
        struct hs_ref *r = &p->ref[p->nref++];
        r->off = d.vaddr - (HS_BASE + HS_BUF + HS_XF);
        r->len = 32u * (size_t)d.nrec;
        r->hash = hs_hash(rec + r->off, r->len);
    }
}

static int hs_init(struct sgl_backend *b, unsigned *w, unsigned *h, uint32_t *caps)
{
    struct hs_priv *p = calloc(1, sizeof *p);
    if (!p)
        return -1;
    b->xf_survive = SGL_XF_SURVIVE_PRIOR;
    p->W = 1280, p->H = 720;
    const char *s = getenv("SGPU_REF_SIZE");
    if (s && sscanf(s, "%ux%u", &p->W, &p->H) != 2)
        p->W = 1280, p->H = 720;
    s = getenv("SGPU_CAPS");
    p->caps = (s && *s ? (uint32_t)strtoul(s, NULL, 0) : 0x040008DFu) &
              ~(SGPU_CAPS_HW_POLY | SGPU_CAPS_POLY_Z);
    struct sgpu_xf_hw d = { 32, 8, 1, 0, 1, 0, 0, 11, 3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    s = getenv("SGPU_CAPS2");
    uint32_t c2 = s && *s ? (uint32_t)strtoul(s, NULL, 0) : sgpu_xf_caps2(&d);
    sgpu_xf_hw_from_caps2(c2, &p->hw);
    p->dump = getenv("SGPU_XF_DUMP");
    s = getenv("SGPU_LIST_HASH");
    p->hash = s && *s ? fopen(s, "w") : NULL;
    p->buf = p->dump ? 4u << 20 : 16u << 20;
    s = getenv("SGPU_LIST_MIB");
    if (s && *s) {
        unsigned long v = strtoul(s, NULL, 0);
        if (v >= 1 && v <= 128 && !(v & (v - 1)))
            p->buf = (size_t)v << 20;
    }
    b->list_units = HS_UNITS;
    p->mem = calloc(1, HS_BUF + HS_XF + HS_REC);
    p->dst = malloc(HS_BUF);
    p->work = malloc(sgpu_xf_job_work_words(&p->hw) * 4u);
    if (!p->mem || !p->dst || !p->work) {
        free(p->mem), free(p->dst), free(p->work), free(p);
        return -1;
    }
    p->dump_first = 0, p->dump_n = 1;
    s = getenv("SGPU_XF_DUMP_FRAMES");
    if (s)
        sscanf(s, "%ld,%ld", &p->dump_first, &p->dump_n);
    b->priv = p;
    b->caps2 = c2;
    b->zfunc = (c2 & SGPU_CAPS2_ZFUNC) && (p->caps & SGPU_CAPS_ZBUFFER);
    b->raster_caps2 = b->zfunc ? c2 : 0;
    const char *c3 = getenv("SGPU_CAPS3");
    b->raster_caps3 = c3 && *c3 ? (uint32_t)strtoul(c3, NULL, 0) : 0;
    p->hw.raster = !!(b->raster_caps3 & SGPU_CAPS3_XF_RASTER);   /* the job model (G_XF_RASTER, G_XF_FOG) */
    p->hw.fog = !!(b->raster_caps3 & SGPU_CAPS3_XF_FOG);
    p->hw.fog_exp = p->hw.fog && (b->raster_caps3 & SGPU_CAPS3_XF_FOG_EXP);
    p->hw.pofs = p->hw.raster && (b->raster_caps3 & SGPU_CAPS3_XF_POFS) && (b->raster_caps3 & SGPU_CAPS3_POFS);
    p->hw.copy = !!(b->raster_caps3 & SGPU_CAPS3_XF_COPY);
    s = getenv("SGPU_ASYNC");
    b->overlap = !(s && s[0] == '0');
    s = getenv("SGPU_XF_CACHE");
    /* a dump has only the list and job regions. =1: with this region too, for the sorted list of a large scene (the
     * .bin file); the job of such a dump cannot run, its records are not in the dump */
    if (p->dump ? s && s[0] == '1' : !(s && s[0] == '0')) {
        b->rec_mem = p->mem + HS_BUF + HS_XF;
        b->rec_bus = HS_BASE + HS_BUF + HS_XF;
        b->rec_size = HS_REC;
        s = getenv("SGPU_XF_CACHE_BYTES");   /* test: a small ring (wrap and reuse) */
        if (s && strtoul(s, NULL, 0) < HS_REC)
            b->rec_size = strtoul(s, NULL, 0);
    }
    *w = p->W, *h = p->H, *caps = p->caps;
    fprintf(stderr, "sgpuGL hwsim: %ux%u, CAPS %08x, CAPS2 %08x, list buffers of %zu MiB\n", p->W, p->H, p->caps, c2,
            p->buf >> 20);
    return 0;
}

/* word i of the memory of the dump is in the source of a copy descriptor: there the dump also has the words that are 0 */
static int dump_source(const struct sgl_xf_frame *x, size_t i)
{
    for (size_t k = 0; x && k < x->nseg; k++)
        if (i >= 4u * x->seg[k].src && i < 4u * (x->seg[k].src + x->seg[k].n))
            return 1;
    return 0;
}

/* The dump of a frame for tb_sgpu_xf_sys (text, hexadecimal):
 *   F W H caps caps2 job src cpu dst len bank bank_recs nw nx units
 *   W addr word    (nw lines) the memory before the job (words that are not 0, the sources of copy descriptors)
 *   X addr word    (nx lines) the words that the job writes (OUT16 bank, ITRI units, END)
 *   L word         (4 units lines) the sorted list after the expansion (with END)
 *   S <21 words>   the counters of the job (sgpu_xf_seq cnt_o)
 * and NAME.bin: the sorted list (the L units) as a binary list for sgpu_ref_render. */
static void hwsim_dump(struct hs_priv *p, const struct sgl_frame *f, const uint8_t *before, uint32_t job,
                       uint32_t src, size_t cpu, uint32_t dst, uint32_t len, uint32_t bank, uint32_t bank_recs,
                       size_t n, const struct sgpu_xf_jstat *js)
{
    char name[512];
    snprintf(name, sizeof name, p->dump, (int)f->frame);
    FILE *o = fopen(name, "w");
    if (!o) {
        perror(name);
        return;
    }
    size_t words = (HS_BUF + HS_XF) / 4u, nw = 0, nx = 0;
    const uint32_t *m0 = (const uint32_t *)(const void *)before, *m1 = (const uint32_t *)(const void *)p->mem;
    for (size_t i = 0; i < words; i++)
        nw += m0[i] || dump_source(f->xf, i), nx += m0[i] != m1[i];
    fprintf(o, "F %08x %08x %08x %08x %08x %08x %08zx %08x %08x %08x %08x %08zx %08zx %08zx\n", p->W, p->H, p->caps,
            sgpu_xf_caps2(&p->hw), job, src, cpu, dst, len, bank, bank_recs, nw, nx, n);
    for (size_t i = 0; i < words; i++)
        if (m0[i] || dump_source(f->xf, i))
            fprintf(o, "W %08x %08x\n", HS_BASE + 4u * (uint32_t)i, m0[i]);
    for (size_t i = 0; i < words; i++)
        if (m0[i] != m1[i])
            fprintf(o, "X %08x %08x\n", HS_BASE + 4u * (uint32_t)i, m1[i]);
    for (size_t i = 0; i < n; i++)
        fprintf(o, "L %08x %08x %08x %08x\n", p->dst[i].w[0], p->dst[i].w[1], p->dst[i].w[2], p->dst[i].w[3]);
    const struct sgpu_xf_stat *s = &js->s;
    uint32_t c[21] = { js->units, 0, 0, s->vertices, s->ovf_in, s->ovf_mat, s->bad_w, s->bad_near, s->bad_guard,
                       s->far_clamp, s->faces, s->culled, s->outside, s->clip, s->order_ovf, js->err, js->idx_bad,
                       js->lost, js->objects, 0, 0 };
    fprintf(o, "S");
    for (int i = 0; i < 21; i++)
        fprintf(o, " %08x", c[i]);
    fprintf(o, "\n");
    fclose(o);
    /* the sorted list as a binary file (units, little endian) for sgpu_ref_render: the reference of the pixels */
    char bn[600];
    snprintf(bn, sizeof bn, "%s.bin", name);
    o = fopen(bn, "wb");
    if (o) {
        fwrite(p->dst, sizeof *p->dst, n, o);
        fclose(o);
    }
    fprintf(stderr, "sgpuGL hwsim: frame %u: dump %s and %s (%zu + %zu words, %zu sorted units)\n", f->frame, name, bn,
            nw, nx, n);
}

/* SGPU_LIST_HASH=<file>: a line for each frame, to compare two versions of the driver (tools/list-compare.sh): the units, a
 * hash of the sorted list and a hash of the set of its entries, which does not change with their sequence and orders. The
 * triangles in the packed form of sgpu_list_pack, as in sgl_xf_compare: it has no values that the hardware does not use. */
static void hs_list_hash(struct hs_priv *p, unsigned frame, size_t n)
{
    uint64_t list = 14695981039346656037ull, set = 0;
    struct sgpu_entry *e = malloc((n + SGPU_TRI_MAX_UNITS) * sizeof *e);
    if (!e)
        return;   /* a missing line is an error for the script */
    n = sgpu_list_pack(e, p->dst, n);
    for (size_t i = 0; i < n;) {
        const size_t u = sgpu_units(&e[i]);
        uint64_t h = 14695981039346656037ull;
        for (size_t j = i; j < i + u && j < n; j++)
            for (int k = 0; k < 4; k++) {
                const uint32_t w = e[j].w[k];
                list = (list ^ w) * 1099511628211ull;
                h = (h ^ (j == i && k == 1 ? w & 0xFFFFu : w)) * 1099511628211ull;   /* without the order */
            }
        h = (h ^ h >> 31) * 0x9E3779B97F4A7C15ull;
        set += h ^ h >> 29;
        i += u;
    }
    fprintf(p->hash, "%u %zu %016llx %016llx\n", frame, n, (unsigned long long)list, (unsigned long long)set);
    free(e);
}

static int hs_submit(struct sgl_backend *b, const struct sgl_frame *f, struct sgpu_frame_stats *st)
{
    struct hs_priv *p = b->priv;
    (void)st;
    if (b->overlap)
        hs_check_refs(p, f->frame);
    memset(p->mem, 0, HS_BUF + HS_XF);
    struct sgpu_entry *u = (struct sgpu_entry *)(void *)p->mem;
    struct sgl_xf_frame *x = f->xf;
    if (f->units + 2 > HS_UNITS || !sgl_xf_fits(f, HS_UNITS)) {
        p->refused++;
        return -1;
    }
    uint32_t src = HS_BASE, dst = HS_BASE + HS_BUF + HS_XF, len = HS_UNITS - 1u;
    struct sgpu_vbank vb[SGPU_VB_BANKS];
    memset(vb, 0, sizeof vb);
    struct sgpu_xf_jstat js;
    memset(&js, 0, sizeof js);
    uint32_t job = 0, bank = 0;
    uint8_t *before = NULL;
    unsigned hard = 0;   /* counters that the rules of sgl_xf_draw exclude */
    int dump = p->dump && (long)f->frame >= p->dump_first && (long)f->frame < p->dump_first + p->dump_n;
    if (sgl_xf_has_job(x) && sgl_xf_place(x, f, src, len, p->mem + HS_BUF, HS_BASE + HS_BUF, HS_XF, &job, &bank))
        return -1;
    size_t cpu = sgl_xf_cpu_part(f, u);   /* after the segments of the copy descriptors are known */
    if (sgl_xf_has_job(x)) {
        p->copies += x->nseg;
        if (dump) {
            before = malloc(HS_BUF + HS_XF);
            if (before)
                memcpy(before, p->mem, HS_BUF + HS_XF);
        }
        struct sgpu_xf_mem m = { p->mem, HS_BASE, HS_BUF + HS_XF + (b->rec_size ? HS_REC : 0u), 0 };
        uint32_t cl = (uint32_t)sgl_xf_clip_off(x), cmax = (uint32_t)x->clip_tris;
        const char *ce = getenv("SGPU_HWSIM_CLIP_LEN");   /* a test of sgl_xf_clip_again: a shorter clip list */
        if (ce && strtoul(ce, NULL, 0) < cmax)
            cmax = (uint32_t)strtoul(ce, NULL, 0);
        sgpu_xf_job_clip(&p->hw, &m, job, src + 16u * (uint32_t)cpu, len - (uint32_t)cpu, HS_BASE + HS_BUF + cl, cmax,
                         p->work, &js);
        hard = m.bad + js.err + js.idx_bad + js.lost + js.s.ovf_in + js.s.ovf_mat;
        if (!x->clip_tris)   /* no draw call with the clip list: all vertices that a triangle uses are valid */
            hard += js.s.clip + (x->hidden ? 0u : js.s.bad_w + js.s.bad_near + js.s.bad_guard + js.s.far_clamp);
        if (js.s.clip != js.clips || js.clips > x->clip_tris)
            hard++;
        p->clips += js.clips;
        if (js.clips && !hard) {
            size_t nu = js.clips > cmax
                            ? sgl_xf_clip_again(&p->hw, p->mem, HS_BASE, m.size, job, src + 16u * (uint32_t)cpu,
                                                len - (uint32_t)cpu, js.clips, js.units, u + cpu, HS_UNITS - 1u - cpu)
                            : sgl_xf_clip_insert(&p->hw, &m, 1, (const uint32_t *)(const void *)(p->mem + HS_BUF + cl),
                                                 js.clips, u + cpu, js.units, HS_UNITS - 1u - cpu);
            p->clip_again += js.clips > cmax;
            if (nu == (size_t)-1)
                hard++;
            else
                u[cpu + nu] = sgpu_end();
        }
        if (hard)
            fprintf(stderr, "sgpuGL hwsim: frame %u: outside the rules: memory %u, err %u, idx_bad %u, lost %u, clip %u, "
                            "bad_w %u, bad_near %u, bad_guard %u, far %u, ovf_in %u, ovf_mat %u\n",
                    f->frame, m.bad, js.err, js.idx_bad, js.lost, js.s.clip, js.s.bad_w, js.s.bad_near, js.s.bad_guard,
                    js.s.far_clamp, js.s.ovf_in, js.s.ovf_mat);
        for (unsigned k = 0; k <= x->nb; k++) {
            vb[SGL_XF_BANK - k].rec = (const uint32_t *)(const void *)(p->mem + (bank - HS_BASE) + 16u * x->b0[k]);
            vb[SGL_XF_BANK - k].limit = x->b1[k] - x->b0[k];
        }
        p->jobs++;
        p->units += js.units;
        if (x->tris)
            sgl_xf_survive_update(b, (float)(js.units - x->copied) / (float)x->tris);
        p->draws += x->draws;
        p->tris += x->tris;
        for (int i = 0; i < SGL_XF_FB_N; i++)
            p->fb[i] += x->fb[i];
        uint32_t *a = (uint32_t *)(void *)&p->st, *bsum = (uint32_t *)(void *)&js.s;
        for (size_t i = 0; i < sizeof p->st / 4; i++)
            a[i] += bsum[i];
    } else {
        u[cpu] = sgpu_end();
    }
    struct sgpu_sort_info info;
    struct sgpu_ix_info ix;
    size_t n = sgpu_list_sort_ix_ref(p->dst, HS_UNITS, u, len, p->H, vb,
                                     p->caps | (b->raster_caps3 & SGPU_CAPS3_PACK_TRI ? SGPU_CAPS_PACK_TRI : 0u), 0, &info, &ix);
    p->pass3 += info.passes == 3u;
    p->frames++;
    if (p->hash)
        hs_list_hash(p, f->frame, n);
    int cmp = sgl_xf_compare(f, p->dst, n, p->H, x && x->tie ? "hwsim (tie)" : "hwsim");
    if (hard)
        p->differ++;
    else if (cmp == 0)
        p->equal++;
    else if (x && x->tie)
        p->ties++;   /* equal orders of a depth order draw call (CPU) and the unit: a different sequence */
    else
        p->differ++;
    if (dump && before)
        hwsim_dump(p, f, before, job, src, cpu, dst, len, bank, x ? x->bank : 0u, n, &js);
    free(before);
    if (b->overlap && sgl_xf_has_job(x))
        hs_keep_refs(p, x);
    if (getenv("SGPU_VERBOSE"))
        sgl_xf_report(f, "hwsim");
    return 0;
}

static void hs_term(struct sgl_backend *b)
{
    struct hs_priv *p = b->priv;
    if (!p)
        return;
    static const char *nm[SGL_XF_FB_N] = { "view", "depth_order", "order", "light", "setup", "array",
                                           "size", "range", "alpha", "clip", "mem" };
    fprintf(stderr, "sgpuGL hwsim total: %u frames, %u equal, %u differ (%s), %u tie frames; %u jobs, %llu draw calls of "
                    "the unit, %llu triangles, %llu ITRI units; vertices %u, culled %u, outside %u, clip %u, order_ovf %u, clip cases %llu",
            p->frames, p->equal, p->differ, p->differ ? "FAIL" : "PASS", p->ties, p->jobs, p->draws, p->tris, p->units,
            p->st.vertices, p->st.culled, p->st.outside, p->st.clip, p->st.order_ovf, p->clips);
    if (p->clip_again)
        fprintf(stderr, " (%llu frames again)", p->clip_again);
    if (p->copies)
        fprintf(stderr, ", copy descriptors %llu", p->copies);
    if (p->pass3)
        fprintf(stderr, ", lists with 3 sort passes %u", p->pass3);
    for (int i = 0; i < SGL_XF_FB_N; i++)
        if (p->fb[i])
            fprintf(stderr, ", fall back %s %lu", nm[i], p->fb[i]);
    if (p->refused)
        fprintf(stderr, ", %u FRAMES WITHOUT A LIST (SGPU_LIST_MIB)", p->refused);
    if (p->ref_checked)
        fprintf(stderr, ", overlap: %llu record ranges checked, %u changed", p->ref_checked, p->ref_changed);
    fprintf(stderr, "\n");
    if (p->hash)
        fclose(p->hash);
    free(p->ref);
    free(p->mem);
    free(p->dst);
    free(p->work);
    free(p);
    b->priv = NULL;
}

void sgl_hwsim_result(unsigned r[5 + SGL_XF_FB_N])
{
    const struct hs_priv *p = be_hwsim_priv();
    memset(r, 0, (5 + SGL_XF_FB_N) * sizeof *r);
    if (!p)
        return;
    r[0] = p->frames, r[1] = p->equal, r[2] = p->differ, r[3] = (unsigned)p->draws, r[4] = p->ties;
    for (int i = 0; i < SGL_XF_FB_N; i++)
        r[5 + i] = (unsigned)p->fb[i];
}

static struct sgl_backend be_hwsim = { "hwsim", hs_init, hs_submit, hs_term, 0, NULL, 0, NULL, NULL, 0, 0, 0, NULL, 0.f, 0.f, 0, 0, 0 };

struct sgl_backend *sgl_backend_hwsim(void) { return &be_hwsim; }

static const struct hs_priv *be_hwsim_priv(void) { return be_hwsim.priv; }
