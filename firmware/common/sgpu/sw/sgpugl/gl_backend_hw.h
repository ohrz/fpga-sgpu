/* -----------------------------------------------------------------------------
 * File       : gl_backend_hw.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: sgpuGL and the transform and light unit (G_HW_XFORM,
 *              doc/GL_PROFILE.md section 5): the job of a frame
 *              (descriptors, vertex records, indices, the bank of the
 *              OUT16 records) and the functions of the back ends that run
 *              it (gl_backend_sw.c on the SGPU, the host back end hwsim
 *              with the job model of sgpu_xf.c). Internal header.
 * -------------------------------------------------------------------------- */
#ifndef SGPUGL_BACKEND_HW_H
#define SGPUGL_BACKEND_HW_H

#include <stddef.h>
#include <stdint.h>

#include "gl_backend.h"
#include "sgpu_xf.h"

/* the banks of the OUT16 records: the first one is VB_BASE 7, then 6, 5 ... (a bank has at most SGL_XF_BANK_RECS
 * records; a draw call is in one bank) */
#define SGL_XF_BANK 7u
#define SGL_XF_BANK_RECS 0xFFFEu
/* the sorted list buffer of the back ends: the CPU part, the expanded ITRI units and END must fit (the sort refuses a
 * list whose expanded units are more than SORT_LEN). SGL_XF_LIST_UNITS is the buffer of 4 MiB (a device tree with a
 * window of 32 MiB, and the back ends that do not set list_units); the sw back end takes the size from map 1
 * (gl_backend_sw.c, list_buf_bytes). The job region (descriptors, data, bank). */
#define SGL_XF_LIST_UNITS ((4u << 20) / 16u)
#define SGL_XF_JOB_BYTES  (8u << 20)

/* the units of the list buffer of the back end b (with END) */
static inline size_t sgl_list_units(const struct sgl_backend *b)
{
    return b && b->list_units ? b->list_units : SGL_XF_LIST_UNITS;
}

/* fall back reasons (counters of the frame, SGPU_VERBOSE) */
enum {
    SGL_XF_FB_VIEW, SGL_XF_FB_DEPTH_ORDER, SGL_XF_FB_ORDER, SGL_XF_FB_LIGHT, SGL_XF_FB_SETUP, SGL_XF_FB_ARRAY,
    SGL_XF_FB_SIZE, SGL_XF_FB_RANGE, SGL_XF_FB_ALPHA, SGL_XF_FB_CLIP, SGL_XF_FB_MEM, SGL_XF_FB_N
};

#define SGL_XF_SEGS  128u  /* copy descriptors in a job */
#define SGL_XF_PARTS_N 64u   /* draw calls whose parts are kept (a power of 2) */
#define SGL_XF_IDX_N 64u   /* entries of the table of indices in the job (a power of 2) */

/* The job of a frame. Addresses in the descriptors are offsets until sgl_xf_place: word 56 and word 58 (indexed)
 * in data, word 61 in the bank, word 62 in the descriptors (0: the last). */
struct sgl_xf_frame {
    struct sgpu_xf_hw hw;     /* the unit (CAPS2) */
    uint32_t *desc;           /* SGPU_XF_DESC_WORDS words for each descriptor */
    size_t ndesc, cap_desc;   /* slots of SGPU_XF_DESC_WORDS words: a descriptor with an EXT block has two */
    size_t last_desc;         /* the slot of the last descriptor */
    size_t clip_tris;         /* triangles of the draw calls with SGPU_XF_D2_CLIP: the records of the clip list at most */
    int hidden;               /* a descriptor has records that no triangle of it uses (clusters): they can be behind the eye */
    int clip_mode;            /* a draw call whose box needs the clip: 1 the unit draws it with the clip list, 0 reason CLIP */
    uint8_t *data;            /* vertex records and indices */
    size_t nbytes, cap_data;
    /* the indices of buffer objects that this frame already has in data: a draw call with the same indices again takes
     * them from there (idx_data). An entry is valid in the frame `serial`, up to the end of data (data_rewind). */
    struct sgl_xf_idx {
        const void *ix;
        size_t n, off;        /* bytes, offset in data or the bus address (idx_stay) */
        uint64_t serial;
        uint32_t version;     /* of the buffer object: each change of a buffer gives a new number */
    } idx[SGL_XF_IDX_N];
    /* the parts of large draw calls with indices from a buffer object (xf_draw_parts): triangles and range of the vertices */
    struct sgl_xf_parts {
        const uint8_t *ix;
        uint32_t version;     /* of the buffer object */
        unsigned count, mode, type, n, cap;
        struct { uint32_t n, lo, hi; } *p;
    } parts[SGL_XF_PARTS_N];
    size_t idx_end;           /* the end of the last of them in data */
    uint32_t idx_bus;         /* the indices of the next descriptor are here in rec_mem, or 0 (mesh_draw) */
    uint32_t bank;            /* OUT16 records in all banks (the next record) */
    unsigned nb;              /* the current bank: number 0 .. SGPU_VB_BANKS - 1 */
    uint32_t b0[SGPU_VB_BANKS], b1[SGPU_VB_BANKS];   /* its first record and the end (a multiple of 4 starts a bank) */
    unsigned why;             /* the reason of the last fall back (SGL_XF_FB_*) */
    struct {                  /* the user clip plane of the draw call in xf_split (ucp_make) */
        int on;
        double a[4];          /* the distance of an object position p (16.16, w 65536): a . p (user_distance) */
        double w[4][4];       /* |clip0[r]| |mv[4 k + r]|: the bound of the rounding of user_distance */
    } ucp;
    unsigned long long split; /* draw calls that were split into parts (more vertices than the store) */
    int order_sat;            /* an order of the frame saturated: the rest of the frame takes the software path */
    int depth_seen;           /* a draw call with the depth order (0x1000 + key) was seen (in this or an earlier
                               * frame): the unit gets no draw call with an order in 0x1000 .. 0x3FFF */
    int hw_dz;                /* a draw call of the unit in this frame has an order in 0x1000 .. 0x3FFF */
    int tie;                  /* a depth order draw call (CPU) came after such a draw call: equal orders can give
                               * a different sequence (the CPU entries are before the ITRI units in the list) */
    size_t (*excl)[2];        /* compare: the unit ranges of the software list that the unit makes */
    size_t nexcl, cap_excl, excl_units;
    size_t xunits;            /* the units of the ITRI units of the job after the sort: 7, 4 or 3 for each triangle, scaled by the
                               * share of survivors (xf_survive) if it is known (soft) */
    int soft;                 /* the budget uses the measured shares; a list that is too long is refused by the sort */
    size_t xworst;            /* the units of the job after the sort if each triangle survives */
    unsigned dropped;         /* draw calls not drawn: the list is full (the image is not complete) */
    unsigned draws, tris, fb[SGL_XF_FB_N];   /* counters of the frame */
    struct sgl_xf_cache *cache;   /* vertex records of draw calls from buffer objects (gl_backend_hw.c) */
    uint64_t serial;              /* frame count of sgl_xf_frame_begin */
    uint64_t pinned;              /* records of the frames from this serial on must stay (hardware or this frame) */
    unsigned vhalf;               /* the half of the region for changing client arrays that this frame fills */
    size_t vpos;                  /* its used bytes */
    size_t vwant;                 /* the bytes of changing client arrays in this frame */
    size_t vbytes;                /* the size of a half if vol_adapt changed it, else 0 */
    size_t vold;                  /* the size before: no ring memory until vpause ends */
    unsigned vgrow, vshrink;      /* frames in a row that want a larger half, that need only the usual size */
    unsigned vpause;              /* frames without a half: the hardware can still read the memory that gets a new use */
    struct sgl_xf_split *split_mem;   /* draw calls cut at the clip: the leaves of their meshes (gl_backend_hw.c) */
    /* the last draw call, if sgl_xf_draw returned 2: runs of triangles t0 .. t1 - 1, of the unit (hw: no entries of the
     * software path) or of the software path with that order */
    struct { unsigned t0, t1; int hw; uint32_t order; } *run;
    unsigned *leaf;               /* the leaves of a batch */
    size_t nrun, cap_run;
    uint32_t last_order;          /* the last order of the draw call */
    const struct sgl_xf_call *whole;   /* the draw call of sgl_xf_draw (not a part of it) */
    int whole_box;                /* 1: its box (16.16), set by xf_draw_one if it was drawn as one part */
    int32_t whole_lo[3], whole_hi[3];
    struct sgl_xf_box {           /* the box test of sgl_xf_outside: the same draw call does not make it again */
        double c[4];              /* X, Y, Z, W of the center, in the units of sgpu_xf_matrix */
        double a[4][3];           /* their gradients (the matrix / 2^16) */
        double e[3];              /* the half size of the box */
    } obox;
    int obox_ok, obox_class;
    int32_t obox_lo[3], obox_hi[3];
    /* words 0, 2 and 63 of the last descriptor that sgpu_xf_desc_unpack accepted (chk_ok): the check of a descriptor
     * with the same words is the check of its size and index alignment (xf_desc) */
    uint32_t chk_key[3];
    int chk_ok;
    /* the descriptors in the sequence of the draw calls, for the front to back order (xf_front) */
    struct sgl_xf_seq {
        uint32_t slot;            /* its first slot in desc */
        uint32_t run;             /* draw calls with the same number can change places (0: this one cannot) */
        uint16_t order, key;      /* the order, the depth key: 0 is the nearest */
    } *seq;
    size_t nseq, cap_seq;
    uint16_t key;                 /* the depth key of the next descriptor */
    uint16_t band_key;            /* the depth key of the next band of leaves (split_bands), else 0 */
    unsigned bands;               /* depth bands of a cut draw call: 0 off, else 1 + log2 of the bands for a factor of 2 */
    int front;                    /* 1: front to back order (off with SGPU_FRONT=0 and for the compare) */
    /* The CPU part between the draw calls of the unit (hw.copy, xf_weave): its first head units are in front of the output of
     * the unit, the others are in nseg segments. A copy descriptor puts a segment in front of the units of seq[at]. */
    struct sgl_xf_seg {
        size_t u, n;              /* its first unit in the CPU part, its units */
        size_t at, src;           /* the next draw call in seq, the place of the segment in the input list (a unit) */
    } seg[SGL_XF_SEGS];
    size_t nseg, head, copied;    /* segments, units in front, units in the segments */
};

static inline int sgl_xf_has_job(const struct sgl_xf_frame *x) { return x && x->ndesc > 0; }

/* bytes of the job memory (descriptors, data, bank) */
size_t sgl_xf_bytes(const struct sgl_xf_frame *x);
size_t sgl_xf_clip_off(const struct sgl_xf_frame *x);   /* the offset of the clip list in the job region */
size_t sgl_xf_clip_insert(const struct sgpu_xf_hw *hw, const struct sgpu_xf_mem *m, unsigned nm, const uint32_t *rec,
                          size_t n, struct sgpu_entry *list, size_t units, size_t cap);
/* The clip cases of a job whose clip list was too short: the whole job again, on a copy of its memory (size bytes at mem,
 * bus address base: descriptors, records, indices, OUT16 banks, output list) with a list for clips records, then
 * sgl_xf_clip_insert. (size_t)-1: no memory, no room, or the counters of the second run differ. */
size_t sgl_xf_clip_again(const struct sgpu_xf_hw *hw, const uint8_t *mem, uint32_t base, size_t size, uint32_t job,
                         uint32_t out, uint32_t out_len, uint32_t clips, uint32_t units, struct sgpu_entry *list, size_t cap);

/* Writes the job into mem (CPU address of the bus address bus, size bytes, 64-byte aligned): the descriptors with
 * bus addresses, the data, and the place of the bank (16 bytes per record, readable up to a multiple of 4
 * records). job, bank get the bus addresses. Returns 0, or -1 if it does not fit. ubus, units: the bus address of the
 * input list and its size without END, for the copy descriptors of the entries of the CPU (f). */
int sgl_xf_place(struct sgl_xf_frame *x, const struct sgl_frame *f, uint32_t ubus, size_t units, uint8_t *mem, uint32_t bus,
                 size_t size, uint32_t *job, uint32_t *bank);

/* The software list without the ranges of the unit (compare mode): dst (the input list) gets the units. Returns the units in
 * front of the output of the unit; with copy descriptors (after sgl_xf_place) the others are at their places seg[].src. */
size_t sgl_xf_cpu_part(const struct sgl_frame *f, struct sgpu_entry *dst);

/* The sorted list of the frame fits the list buffer (list_units with END, sgl_list_units) also if each triangle of
 * the unit is visible; else the back end drops the frame (as a list that is too large) */
static inline int sgl_xf_fits(const struct sgl_frame *f, size_t list_units)
{
    size_t cpu = f->units - (f->xf ? f->xf->excl_units : 0u);
    if (f->xf && f->xf->soft)
        return cpu + 1u <= list_units;   /* the sort refuses a list that is too long (SORT_REFUSED) */
    return cpu + (f->xf ? f->xf->xunits : 0u) + 1u <= list_units;
}

/* The share of surviving triangles that the budget assumes before the first job was measured (cull and view clip
 * remove about two thirds of the triangles of a scene). */
#define SGL_XF_SURVIVE_PRIOR .6f

/* the room of the sorted list (n units) for the estimate of a frame: a margin of 1/32, because the next view differs */
#define SGL_XF_LIST_BUDGET(n) ((n) - (n) / 32u)

static inline void sgl_xf_fill_update(struct sgl_backend *b, float fill)
{
    if (!b || fill <= 0.f)
        return;
    float s = b->xf_fill * .97f;
    b->xf_fill = fill > s ? fill : s;
}

/* after a job: the share of the triangles that survived; the largest of the last frames, decaying slowly */
static inline void sgl_xf_survive_update(struct sgl_backend *b, float share)
{
    if (!b || share <= 0.f)
        return;
    float s = b->xf_survive * .97f;
    b->xf_survive = share > s ? share : s;
}

/* SGPU (gl_backend_sw.c): the registers of a job with chain (VB bank 7, SORT_*, XF_*), not XF_CTRL. src is the
 * unsorted list (cpu units of the CPU part, the unit writes the ITRI units after it and END). */
void sgl_xf_regs(volatile uint32_t *regs, uint32_t job, uint32_t bank, const struct sgl_xf_frame *x, uint32_t src,
                 size_t cpu, uint32_t dst, uint32_t len);

/* Compare a sorted list (units with END) with the sorted software list of the frame (sgpu_list_sort_ref); prints
 * the first difference (frame f). Returns 0 if equal. */
int sgl_xf_compare(const struct sgl_frame *f, const struct sgpu_entry *hw, size_t hw_units, unsigned lines,
                   const char *who);

/* SGPU_VERBOSE: the counters of the job of a frame */
void sgl_xf_report(const struct sgl_frame *f, const char *who);
struct sgl_ctx;
/* the back end took the frame: from now on the hardware reads at most its records (overlap) or none */
void sgl_xf_submitted(struct sgl_ctx *c);
/* frees the cache of the vertex records of static buffers (context destroy) */
void sgl_xf_cache_free(struct sgl_ctx *c);

/* host back end hwsim (tests): frames, equal, differ, draw calls of the unit, tie frames (differ with tie), then
 * the fall back counters */
void sgl_hwsim_result(unsigned r[5 + SGL_XF_FB_N]);
/* draw calls of the unit with raster fields: preserve, logic, blend code, stencil, scissor; with fog, with fog
 * GL_EXP or GL_EXP2 */
void sgl_xf_raster_counts(unsigned n[7]);

#endif /* SGPUGL_BACKEND_HW_H */
