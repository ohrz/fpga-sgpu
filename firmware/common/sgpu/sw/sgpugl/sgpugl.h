/* -----------------------------------------------------------------------------
 * File       : sgpugl.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: sgpuGL: an API-compatible subset of OpenGL ES 1.1
 *              Common-Lite for the SGPU (doc/GL_PROFILE.md). The
 *              application includes this header (or GLES/gl.h and
 *              EGL/egl.h of sw/ext/khronos) and links the files of
 *              sw/sgpugl with sw/libsgpu/sgpu_xf.c, sgpu_tri.c and
 *              sgpu_ref.c.
 *
 *              Build switches:
 *                SGPUGL_FLOAT_API  the float functions of the Common
 *                                  profile (glRotatef, ...) and GL_FLOAT
 *                                  arrays, converted to GLfixed at the API
 *                SGPUGL_NO_HW      no hardware back end (host builds)
 *              Run time (environment, read by eglInitialize):
 *                SGPU_BACKEND      not set: the SGPU through UIO if the
 *                                  device opens, with the transform and
 *                                  light unit if CAPS bit 7 reports it,
 *                                  else ref; sw: the SGPU through UIO with
 *                                  the software transform (sgpu_xf on the
 *                                  CPU); hw: the SGPU with the transform and
 *                                  light unit (software transform and a
 *                                  message if the bitstream does not have
 *                                  it); ref: render each frame with
 *                                  sgpu_ref into a PPM file; null: make and
 *                                  sort the lists only; hwsim (host): the
 *                                  model of the unit, compared with the
 *                                  software path in each frame
 *                SGPU_XF           0: no transform and light unit (as
 *                                  SGPU_BACKEND=sw)
 *                SGPU_XF_COMPARE   1 (with the unit): also the software
 *                                  path; the back end compares the sorted
 *                                  list of the hardware with the sorted
 *                                  software list in each frame (totals at
 *                                  eglTerminate)
 *                SGPU_REF_OUT      ref: PPM file name (a printf pattern with
 *                                  %d gets the frame number; default:
 *                                  sgpugl.ppm, the last frame)
 *                SGPU_REF_SIZE     ref and null: WxH (default 1280x720)
 *                SGPU_CAPS         ref and null: the CAPS register value of
 *                                  the modelled bitstream (default
 *                                  0x04000817); sw: AND mask on the CAPS of
 *                                  the hardware (to test the fallbacks)
 *                SGPU_CAPS2        ref, null: depth functions (22), color
 *                                  mask (30), logic op (31); hwsim: CAPS2
 *                                  of the modelled unit
 *                SGPU_CAPS3        ref, null: raster features (horizontal
 *                                  scissor bit 0, one-bit stencil bit 1)
 *                SGPU_STRICT       1: reject a frame with unsupported GL
 *                                  state instead of showing an approximation
 *                SGPU_REF_FRAMES   ref: render and write only the frames from
 *                                  this number on (default 0)
 *                SGPU_LIST_OUT     ref: file name (printf pattern), the
 *                                  sorted list of each rendered frame
 *                                  (binary units)
 *                SGPU_LIST_MIB     sw, hwsim: the size of a list buffer in
 *                                  MiB (a power of 2, 1 to 128; default:
 *                                  sw 16 if map 1 has 68 MiB or more,
 *                                  else 8 or 4; hwsim 16, 4 with
 *                                  SGPU_XF_DUMP)
 *                SGPU_HWSORT       sw: 0 uses the CPU sort also if the
 *                                  bitstream has G_HW_SORT
 *                SGPU_CRC_FRAME    sw: frame number of the CRC check (the
 *                                  list stays on the screen for 3 video
 *                                  frames, CRC_OUT against the CRC of the
 *                                  reference render of the same list)
 *                SGPU_VERBOSE      set: messages of the back end on stderr
 *
 *              Extension GL_SGPU_frame_stats: sgpuGetFrameStats() returns
 *              the counters of the last frame (hardware counters of the
 *              last shown frame with the sw back end, and the software
 *              counters of the library).
 * -------------------------------------------------------------------------- */
#ifndef SGPUGL_H
#define SGPUGL_H

#include <GLES/gl.h>
#include <EGL/egl.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GL_SGPU_frame_stats 1

/* Counters of one frame (sgpuGetFrameStats) */
struct sgpu_frame_stats {
    /* hardware (sw back end; 0 with the other back ends), of the last second of the display */
    uint32_t line_miss;        /* LINE_MISS: lines without overlay (difference) */
    uint32_t fill_abort;       /* FILL_ABORT */
    uint32_t fill_max_clocks;  /* FILL_MAX_CLOCKS */
    uint32_t walk_drop;        /* WALK_DROP */
    uint32_t walk_active_max;  /* WALK_ACTIVE_MAX */
    uint32_t max_active;       /* G_MAX_ACTIVE (CAPS 31:16) */
    uint32_t list_unsup;       /* LIST_UNSUP */
    uint32_t tri_drop;         /* TRI_DROP */
    uint32_t poly_drop;        /* reserved in the triangle profile */
    uint32_t sort_drop;        /* SORT_DROP */
    uint32_t crc_out;          /* CRC_OUT of the last frame */
    /* software, of the last frame */
    uint32_t frame;            /* frame number */
    uint32_t draws;            /* draw calls */
    uint32_t triangles;        /* triangles in */
    uint32_t culled;           /* triangles dropped by the cull rule */
    uint32_t outside;          /* triangles outside the view volume */
    uint32_t clipped;          /* triangles through the CPU clip */
    uint32_t clip_drop;        /* clip results without an entry */
    uint32_t entries;          /* entries in the list */
    uint32_t units;            /* units in the list (without END) */
    uint32_t order_overflow;   /* orders saturated at 0xEFFF */
    uint32_t fallback;         /* fall backs because of missing CAPS bits (flat, painter, CPU setup, TRI fan) */
    uint32_t ignored;          /* calls/state without effect (textures, multisample, ...) */
    uint32_t unsupported;      /* requested state not implemented by this back end */
    uint32_t xf_ovf;           /* saturations in sgpu_xf (input, matrix) */
    uint32_t caps;             /* CAPS of the back end */
    double cpu_ms;             /* CPU time of the list build (glClear to eglSwapBuffers, without the wait) */
};

GL_API void GL_APIENTRY sgpuGetFrameStats(struct sgpu_frame_stats *s);

/* Draw the indexed mesh once per column-major 16.16 modelview-relative matrix.
 * Each draw is emitted normally and in array order. */
GL_API void GL_APIENTRY sgpuDrawElementsInstancedxSGPU(GLenum mode, GLsizei count, GLenum type,
                                                        const void *indices, GLsizei instance_count,
                                                        const GLfixed *matrices);

/* SGPU_pattern (D2, CAPS3 G_PATTERN): a procedural screen pattern masks the fragments of the following draws
 * (polygons, lines and points) until sgpuPatternSGPU(0). The pattern is anchored in window coordinates (u = x,
 * v = y, origin lower left). Covered fragments are drawn with the flat fragment color, uncovered ones are dropped
 * (no depth, stencil or color write). SGPU_PATTERN_GRADIENT with dir 1 gives a coverage t = 0 .. 15: with blending
 * the source alpha is A * t / 15, without blending t > 0 covers. A pattern replaces a bound texture (ignored).
 * Without G_PATTERN the draws are not masked (counted as unsupported). Mode word (rtl/fill/sgpu_pattern_pkg.vhd):
 * type, dir, cell size 2^k, width or level w (0 .. 31), invert. */
#define SGPU_PATTERN_CHECKER  1u   /* (u >> k) ^ (v >> k) odd */
#define SGPU_PATTERN_STRIPES  2u   /* coordinate (dir: 0 u, 1 v, 2 u + v, 3 u - v) mod 2^k < w */
#define SGPU_PATTERN_GRID     3u   /* u mod 2^k < w or v mod 2^k < w */
#define SGPU_PATTERN_HATCH    4u   /* dir 0 (u + v), 1 (u - v), 2 both: mod 2^k < w */
#define SGPU_PATTERN_DOTS     5u   /* u mod 2^k < w and v mod 2^k < w */
#define SGPU_PATTERN_BAYER    6u   /* ordered dither, level w = 0 .. 16 of 16 */
#define SGPU_PATTERN_GRADIENT 7u   /* g = clamp(u >> k, 0, 16); dir 0 dithered (level g), 1 coverage min(g, 15) */
#define SGPU_PATTERN(type, dir, k, w, inv) \
    ((GLuint)(type) | (GLuint)(dir) << 3 | (GLuint)(k) << 5 | (GLuint)(w) << 8 | (GLuint)(inv) << 13)
GL_API void GL_APIENTRY sgpuPatternSGPU(GLuint mode);

#define SGPU_HUD_WIDTH 384u
#define SGPU_HUD_HEIGHT 80u
#define SGPU_HUD_WORDS (SGPU_HUD_WIDTH * SGPU_HUD_HEIGHT / 16u)
/* Optional diagnostic plane, independent of GLES. Use the current context.
 * The mask has 2 bits per pixel (0 transparent, 1 half-bright background,
 * 2 white, 3 cyan), low bits first. NULL hides the plane at the next frame.
 * Returns 0 queued, 1 busy (retry later), or -1 unavailable/invalid. */
int sgpuHasHardwareHud(void);
int sgpuSetHudMask(unsigned x, unsigned y, const uint32_t mask[SGPU_HUD_WORDS]);

/* sgpuHint(SGPU_ORDER_HINT, mode): SGPU_ORDER_AUTO (default, doc/GL_PROFILE.md section 4.6) or
 * SGPU_ORDER_DEPTH (order = base + depth key for each triangle of the next draw calls, painter's order) */
#define SGPU_ORDER_HINT  0x9F00
#define SGPU_ORDER_AUTO  0x9F01
#define SGPU_ORDER_DEPTH 0x9F02
GL_API void GL_APIENTRY sgpuHint(GLenum target, GLenum mode);

/* EGL config attribute of the overlay configuration: EGL_ALPHA_SIZE 8 selects it (the destination alpha is the
 * coverage over the video). EGL_ALPHA_SIZE 0 (default) is the RGB888 configuration (opaque scenes). */

#ifdef __cplusplus
}
#endif

#endif /* SGPUGL_H */
