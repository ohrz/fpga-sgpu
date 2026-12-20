/* -----------------------------------------------------------------------------
 * File       : gl_clip.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: CPU clip of sgpuGL (gl_clip.c).
 * -------------------------------------------------------------------------- */
#ifndef SGPUGL_CLIP_H
#define SGPUGL_CLIP_H

#include <stdint.h>

#include "sgpu_xf.h"

/* vertices of a clipped triangle: 3 + one for each plane (2 + 4 guard band + 4 rectangle) */
#define SGL_CLIP_MAXV 16

enum { SGL_PL_NEAR, SGL_PL_FAR, SGL_PL_X, SGL_PL_Y };

/* plane: NEAR z + w >= 0, FAR w - z >= 0, X and Y: s (16 c - k w) >= 0 (c = x or y, k in 28.4) */
struct sgl_plane {
    int kind;
    int s;
    int64_t k;
};

/* clip vertex: homogeneous position (S31.16) and the front and back colors R, G, B, A with 8 fraction bits */
struct sgl_cvert {
    int64_t h[4];
    int32_t c[2][4];
};

/* clips the convex polygon v[0 .. n-1] (array of SGL_CLIP_MAXV) against the planes; returns the new n */
unsigned sgl_clip_poly(struct sgl_cvert *v, unsigned n, const struct sgl_plane *pl, unsigned np);
int sgl_clip_segment(struct sgl_cvert v[2], const struct sgl_plane *pl, unsigned np);
/* Segment (2 slots) or triangle (at least 4 slots). */
unsigned sgl_clip_user(struct sgl_cvert *v, const double *distance, unsigned n);

/* 1 if h is inside the plane (value >= 0) */
int sgl_clip_inside(const struct sgl_plane *p, const int64_t h[4]);

#endif /* SGPUGL_CLIP_H */
