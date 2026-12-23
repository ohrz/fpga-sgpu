/* -----------------------------------------------------------------------------
 * File       : gl_backend.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Back end interface of sgpuGL. The draw path makes the entries
 *              of a frame (RECT, TRAP, TRI, POLY of sgpu_list.h, unsorted, in
 *              draw order) and gives them to the back end at eglSwapBuffers.
 *              The back end sorts the list (CPU or hardware list sort), shows
 *              it and waits for the swap. Later back ends can add indexed
 *              entries (ITRI, IPOLY with vertex banks, SGPU_CAPS_HW_INDEX)
 *              and the descriptors of the hardware transform (G_HW_XFORM):
 *              struct sgl_frame has the fields for the vertex banks already
 *              (0 today).
 * -------------------------------------------------------------------------- */
#ifndef SGPUGL_BACKEND_H
#define SGPUGL_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include "sgpu_list.h"

struct sgpu_frame_stats;
struct sgl_xf_frame;

/* one frame for the back end */
struct sgl_frame {
    const struct sgpu_entry *list;   /* unsorted units, in draw order, without END */
    size_t units;
    unsigned frame;                  /* frame number */
    /* reserved for indexed entries: vertex records and banks (not used yet, 0) */
    const uint32_t *vb;
    size_t vb_words;
    /* G_HW_XFORM: the job of the transform and light unit (gl_backend_hw.c), NULL or no descriptor: none */
    struct sgl_xf_frame *xf;
    int opaque;                     /* the frame covers the screen: a full glClear, a surface without alpha */
};

struct sgl_backend {
    const char *name;
    /* opens the device; sets the screen size and the CAPS value. Returns 0 or -1. */
    int (*init)(struct sgl_backend *b, unsigned *w, unsigned *h, uint32_t *caps);
    /* sorts and shows the frame, waits for the swap (swap_interval frames, 0: no wait if possible), fills the
     * hardware counters of st. Returns 0 or -1. */
    int (*submit)(struct sgl_backend *b, const struct sgl_frame *f, struct sgpu_frame_stats *st);
    void (*term)(struct sgl_backend *b);
    int swap_interval;
    void *priv;
    uint32_t caps2;   /* CAPS2 (transform and light unit) if the back end can run jobs, else 0 (set by init) */
    int (*hud)(struct sgl_backend *b, unsigned x, unsigned y, const uint32_t *mask);
    /* Memory of the transform unit that stays from frame to frame, for the vertex records of static buffers (set by
     * init, rec_size 0: none): CPU address (write only, can be write-combined), bus address, size. submit returns
     * only after the job of the frame is complete, thus the driver can change it during the next frame. */
    uint8_t *rec_mem;
    uint32_t rec_bus;
    size_t rec_size;
    /* 1: submit starts the frame and returns, the next submit (or finish) waits for its swap. The hardware then reads
     * the records of the last submitted frame while the driver builds the next one. */
    int overlap;
    /* waits until the last submitted frame is complete (glFinish); NULL: submit does that. Returns 0 or -1. */
    int (*finish)(struct sgl_backend *b);
    /* the largest share of the triangles of the transform unit that survived culling in the last frames (0: not
     * measured yet). The back end sets it after each job; the budget of the list uses it (gl_backend_hw.c). */
    float xf_survive;
    /* the units of the sorted list that the unit's triangles needed, as a share of the worst case (each triangle
     * survives); the largest of the last frames, decaying slowly. 0: not measured yet (no cut) */
    float xf_fill;
    int zfunc;   /* the bitstream has G_ZFUNC (CAPS2 bit 22), also if caps2 is 0 (set by init) */
    uint32_t raster_caps2, raster_caps3;   /* raster extensions */
    /* units of a list buffer of the back end: the sorted list with END (set by init; 0: 262144, a buffer of 4 MiB).
     * The budget of the transform unit uses it (sgl_list_units, gl_backend_hw.h). */
    size_t list_units;
    /* G_TEXTURE (D3): loads the texture (sgpu_list.h, SGPU_R_TEX_DATA; a4: G_TEX_A4, 4 bits per texel) before the
     * submit of a frame that uses it. NULL: the back end has no texture. Returns 0 or -1. */
    int (*texture)(struct sgl_backend *b, const uint32_t *words, unsigned wbits, unsigned hbits, int a4);
    /* n-bit stencil (G_STENCIL_BITS > 1): the state table of the frame (32 words), before each submit (bits 1: the
     * one-bit stencil, no table); the hardware takes it at the swap of the list. NULL: the back end has no table
     * (one-bit stencil). Returns 0 or -1. */
    int (*stencil_table)(struct sgl_backend *b, const uint32_t words[32], unsigned bits);
};

/* back ends */
struct sgl_backend *sgl_backend_ref(void);    /* sgpu_ref into a PPM file (host, offline) */
struct sgl_backend *sgl_backend_null(void);   /* sort only (benchmark) */
struct sgl_backend *sgl_backend_sw(void);     /* SGPU hardware through UIO (NULL with SGPUGL_NO_HW) */
struct sgl_backend *sgl_backend_hwsim(void);  /* host: the job model of G_HW_XFORM, compared with the software path */

/* zlib crc32 of the RGB bytes of an overlay image (over black, in PPM order): the CRC_OUT of the hardware for an
 * opaque frame (doc/ARCHITECTURE.md section 5) */
uint32_t sgl_crc_rgb(const uint32_t *ovl, unsigned w, unsigned h);

#endif /* SGPUGL_BACKEND_H */
