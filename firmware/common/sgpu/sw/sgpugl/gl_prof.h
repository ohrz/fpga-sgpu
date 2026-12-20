/* -----------------------------------------------------------------------------
 * File       : gl_prof.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-12-03
 * Description: Time profile of sgpuGL (build with -DSGPUGL_PROF; without it
 *              the macros are empty). The times of the calling thread per
 *              frame go to stderr at the end of the context.
 * -------------------------------------------------------------------------- */
#ifndef SGPUGL_PROF_H
#define SGPUGL_PROF_H

enum {
    SGL_P_FRAME, SGL_P_DRAW, SGL_P_UPDATE, SGL_P_XF, SGL_P_SWPATH, SGL_P_MAKE, SGL_P_CEQ, SGL_P_CONV, SGL_P_SHADOW,
    SGL_P_RINGCPY, SGL_P_DIRECT, SGL_P_DESC, SGL_P_SPLIT, SGL_P_MESHGET, SGL_P_ALPHA, SGL_P_END, SGL_P_SUBMIT,
    SGL_P_UF, SGL_P_ULIGHT, SGL_P_ROOM, SGL_P_BOX, SGL_P_PACK, SGL_P_CHECK,
    SGL_P_IDX, SGL_P_MREC, SGL_P_MCLS, SGL_P_MDRAW, SGL_P_N
};
#define SGL_P_DRAWS 16

#ifdef SGPUGL_PROF
#include <stdint.h>
/* ticks of the Cortex-A9 global timer (mapped from /dev/mem; clock_gettime is a system call on the Zybo), or of
 * clock_gettime in ns where the map fails */
extern uint64_t sgl_prof_t[SGL_P_N][SGL_P_DRAWS];
extern unsigned long sgl_prof_n[SGL_P_N], sgl_prof_frames;
extern unsigned sgl_prof_ix;
uint32_t sgl_prof_ticks(void);
void sgl_prof_report(void);
#define PROF_T(v) uint32_t v = sgl_prof_ticks()
#define PROF_ADD(id, v) (sgl_prof_t[id][sgl_prof_ix] += (uint32_t)(sgl_prof_ticks() - (v)), sgl_prof_n[id]++)
#else
#define PROF_T(v) ((void)0)
#define PROF_ADD(id, v) ((void)0)
#endif

#endif /* SGPUGL_PROF_H */
