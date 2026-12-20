/* -----------------------------------------------------------------------------
 * File       : sgpu_ref.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Description: Reference renderer of libsgpu (software back end).
 * -------------------------------------------------------------------------- */
#ifndef SGPU_REF_H
#define SGPU_REF_H

#include <stddef.h>
#include <stdint.h>

#include "sgpu_list.h"

/* Blend "over" of the line buffer: returns src over dst (both premultiplied). */
uint32_t sgpu_ref_over(uint32_t src, uint32_t dst);
/* G_BLEND_FULL: GL factors of code 1 .. 72 (sgpu_list.h), else sgpu_ref_over */
uint32_t sgpu_ref_blend_code(uint32_t src, uint32_t dst, unsigned code);
/* G_TEXTURE: the one-bit texture of the textured TRAPs (sgpu_list.h); NULL (default): no G_TEXTURE, bit 12 ignored.
 * The renderer keeps the pointer. */
void sgpu_ref_set_texture(const uint32_t *words, unsigned wbits, unsigned hbits);
/* G_TEX_A4: the texture has 4 bits per texel (8 texels per word, bits 4i+3 .. 4i); a textured TRAP with a blend
 * code takes A * t * 17 / 255 as its source alpha. 0: one bit per texel. */
void sgpu_ref_set_texture_a4(int a4);
/* G_PATTERN: a textured TRAP with a mode word (G plane 2, P >> 16, bits 2:0 not 0) takes the coverage of a
 * procedural pattern of (u, v) instead of the texture (sgpu_list.h SGPU_PAT_*); also modulates the source alpha
 * of a blended span like G_TEX_A4. Default off. */
void sgpu_ref_set_pattern(int on);
unsigned sgpu_ref_pattern(unsigned u, unsigned v, unsigned mode);
/* n-bit stencil (G_STENCIL_BITS, sgpu_list.h SGPU_STENCIL_*): the 16-entry state table of the frame (32 words: bits
 * 31:0, 35:32 of each entry); NULL or bits 1: the one-bit stencil. The renderer keeps the pointer. */
void sgpu_ref_set_stencil_table(const uint32_t *words, unsigned bits);

/* Renders the list (up to max_units units or SGPU_OP_END, format v3 of
 * sgpu_list.h: RECT, TRAP with S, Z and G units, TRI and POLY) into ovl (width * height words), with the
 * semantics of the hardware. max_units acts as LIST_MAX: a multi-unit entry
 * that it cuts is dropped. Link with sgpu_tri.c (TRI entries). Returns the number of units before the end (without
 * END), or -1 if out of memory. */
int sgpu_ref_render(const struct sgpu_entry *list, size_t max_units, unsigned width, unsigned height,
                    uint32_t *ovl);

/* As sgpu_ref_render, for a hardware with the options caps (SGPU_CAPS_*, the bits of the register
 * CAPS). sgpu_ref_render() is sgpu_ref_render_caps(..., SGPU_CAPS_ALL). Without SGPU_CAPS_ZBUFFER
 * a TRAP with SGPU_F_Z is drawn without the Z test and without Z write, without SGPU_CAPS_GOURAUD a
 * TRAP with SGPU_F_G is drawn with its flat color, without SGPU_CAPS_HW_SETUP TRI entries and TRAP
 * entries with SGPU_F_S are dropped, and a TRI with SGPU_F_Z without SGPU_CAPS_ZBUFFER or with SGPU_F_G without
 * SGPU_CAPS_GOURAUD is dropped (doc/ARCHITECTURE.md section 7.5). Without SGPU_CAPS_HW_POLY a POLY entry is
 * an unknown entry (1 unit, dropped); with it, the TRAP entries of sgpu_poly_hw are drawn at the place of
 * the POLY entry (the retired RTL, doc/ARCHITECTURE.md section 7.8). A POLY with flags
 * (SGPU_F_Z) without SGPU_CAPS_POLY_Z and SGPU_CAPS_ZBUFFER is 1 unit and dropped (its CONT units are skipped
 * one by one). */
int sgpu_ref_render_caps(const struct sgpu_entry *list, size_t max_units, unsigned width, unsigned height,
                         uint32_t *ovl, unsigned caps);

/* Rasterize a sorted triangle-profile list with one color and Z line in RAM.
 * The output consists of nonoverlapping one-line color runs and END.
 * Returns 0 on capacity/allocation failure; the caller must not submit it. */
size_t sgpu_ref_scanline_list(const struct sgpu_entry *list, size_t units, unsigned width, unsigned height,
                             unsigned caps, struct sgpu_entry *out, size_t capacity);

/* Section 7.9 of doc/ARCHITECTURE.md: renders an unsorted list with indexed
 * entries (ITRI, IPOLY) and the
 * vertex buffers vb as a hardware with SGPU_CAPS_HW_INDEX and the options caps: the list of the hardware list
 * sort (sgpu_list_sort_ix_ref with the lines height, len units of src), then sgpu_ref_render_caps. Link with
 * sgpu_tri.c. Returns the units of the sorted list without END, or -1 if out of memory. */
struct sgpu_vbank;
int sgpu_ref_render_ix(const struct sgpu_entry *src, size_t len, const struct sgpu_vbank *vb,
                       unsigned width, unsigned height, uint32_t *ovl, unsigned caps);

#endif /* SGPU_REF_H */
