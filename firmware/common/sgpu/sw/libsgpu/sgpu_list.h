/* -----------------------------------------------------------------------------
 * File       : sgpu_list.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Description: Display list format v3
 *              (doc/ARCHITECTURE.md sections 7.2, 7.4 and 7.5). The same
 *              format is in rtl/pkg/sgpu_list_pkg.vhd. Format v3 adds flags
 *              (word 0, bits 23:16) and more units to TRAP, and the TRI entry
 *              for the hardware triangle setup. A v2 list is a v3 list with
 *              all flags 0.
 *
 *              A list is a sequence of units in DDR, 16-byte aligned. A unit
 *              (struct sgpu_entry) has 4 words of 32 bits, little endian. An
 *              entry has 1 unit (END, RECT) or 2 units (TRAP):
 *
 *                word 0  31:24 op         12:0  y0 (first line)
 *                word 1  31:16 order      12:0  y1 (end line, not included)
 *              RECT:
 *                word 2  28:16 x1 (end)   12:0  x0 (first pixel)
 *                word 3  color ARGB8888, premultiplied (31:24 A)
 *              TRAP (trapezoid with a flat color, unit 0 and unit 1):
 *                word 2  color ARGB8888, premultiplied
 *                word 3  xl   int32, 16.16: left edge x at the center of
 *                             line y0, minus 0.5 pixel
 *                word 4  31:24 SGPU_OP_CONT, 23:0 reserved (0)
 *                word 5  dxl  int32, 16.16: change of xl for each line
 *                word 6  xr   int32, 16.16: right edge, as xl
 *                word 7  dxr  int32, 16.16: change of xr for each line
 *
 *              TRAP semantics (the hardware and sgpu_ref.c): for line y in
 *              [y0, min(y1, height)), k = y - y0:
 *                L = xl + k * dxl, R = xr + k * dxr  (32-bit wrap)
 *                xs = ceil(L / 65536), xe = ceil(R / 65536)
 *                x0 = max(xs, 0), x1 = min(xe, width)
 *              If x0 < x1, the pixels x0 .. x1-1 of line y get the color.
 *
 *              The op field of unit 1 is SGPU_OP_CONT, thus a unit 1 is never
 *              END. If unit 1 of a TRAP is not SGPU_OP_CONT (for example an
 *              END after LIST_MAX units), the hardware drops unit 0 and reads
 *              the next unit as a new entry. Entries with an unknown op have
 *              1 unit and the hardware drops them.
 *
 *              Format v3 (doc/ARCHITECTURE.md section 7.5):
 *                word 0  23:16 flags (0 for RECT and END)
 *              Each unit after unit 0 of an entry has op SGPU_OP_CONT in
 *              word 0, bits 31:24. The number of units is sgpu_units().
 *              TRAP flags and units, in this sequence:
 *                unit 0, unit 1      as in format v2
 *                SGPU_F_S   switch unit: word 0 12:0 ym, 16 side (0 left,
 *                           1 right); word 1 x3, word 2 dx3 (16.16).
 *                           y0 < ym < y1. On the lines y >= ym, the edge of
 *                           the side is x3 + (y - ym) * dx3 (32-bit wrap).
 *                SGPU_F_Z   Z unit: word 1 z0, word 2 zx, word 3 zy
 *                SGPU_F_G   3 G units, unit k for channel R, G, B:
 *                           word 1 c0, word 2 cx, word 3 cy
 *                SGPU_F_ZW  write Z (only with SGPU_F_Z)
 *                23:21      depth function SGPU_ZF_* (only with SGPU_F_Z,
 *                           G_ZFUNC), 0: LESS
 *              Planes (Z and G): for pixel x on line y,
 *                P(x, y) = p0 + px * x + py * y   (uint32 arithmetic, wrap)
 *              Z: depth = P >> 16 (unsigned 16 bit). The pixel passes if
 *              depth < the Z value of the pixel, or the depth function
 *              of the entry (the Z line starts at 0xFFFF). Only a pixel that passes is drawn, and with
 *              SGPU_F_ZW its Z value becomes depth. Linux keeps z in the
 *              range (the hardware does not clip z).
 *              G: channel = clamp((int32_t)P >> 16, 0, 255) (arithmetic
 *              shift). The pixel color is (A of word 2, R, G, B of the
 *              planes), premultiplied by Linux.
 *              TRI (SGPU_OP_TRI, hardware triangle setup, 3 to 7 units):
 *                word 0  23:16 flags (SGPU_F_CULL, SGPU_F_Z, SGPU_F_ZW,
 *                        SGPU_F_G), 12:0 y0 = first line of the triangle
 *                        (sgpu_tri_entry, the sort key)
 *                word 1  31:16 order
 *                word 2  color ARGB8888, premultiplied
 *                unit 1  word 1 x0, word 2 y0, word 3 x1   (28.4, int32)
 *                unit 2  word 1 y1, word 2 x2, word 3 y2
 *                SGPU_F_Z  unit 3: Z unit of the vertices: word 1 z0,
 *                          word 2 z1, word 3 z2 (16.16 depth of vertex 0,
 *                          1, 2, uint32)
 *                SGPU_F_G  3 G units after the Z unit (or after unit 2),
 *                          unit k for channel R, G, B: word 1 c0, word 2 c1,
 *                          word 3 c2 (bits 7:0: the premultiplied channel
 *                          of vertex 0, 1, 2; bits 31:8 are 0, the hardware
 *                          does not use them)
 *                SGPU_F_ZW write Z (only with SGPU_F_Z)
 *                Raster fields (SGPU_CAPS3_RASTER, sgpu_tri_set_raster): word 3
 *                of unit 0: bits 22:0 the scissor field of the TRAP
 *                (sgpu_trap_scissor, only with the enable bit 22, else 0),
 *                bits 26:23 the protected bytes (sgpu_trap_preserve), 31:27
 *                0; word 0 of unit 1: bits 23:0 the bits 23:0 of word 0 of
 *                unit 1 of the TRAP (logic, factor code, stencil; bit 12
 *                texture is 0). The setup copies them into its TRAP; a
 *                scissor field gives the TRAP a switch unit (ym 0x1FFF, side
 *                0, x3 and dx3 0 if the triangle has no switch). Without
 *                SGPU_CAPS3_RASTER the fields must be 0.
 *              The hardware makes the TRAP (with SGPU_F_S) of
 *              sgpu_tri_setup_s(). SGPU_F_CULL: the hardware drops the
 *              triangle if (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0) >= 0
 *              (clockwise or degenerate on the screen, y down). TRI with
 *              SGPU_F_Z or SGPU_F_G (F3): the hardware computes the planes
 *              of sgpu_tri_planes() from the vertex values and adds the Z
 *              unit and the 3 G units to the TRAP: the result is
 *              sgpu_tri_setup_zg() with the flags SGPU_F_S and the Z, ZW and
 *              G flags of the TRI (ZW only with Z), bit-identical
 *              (sgpu_tri_hw() of sgpu_tri.h). The hardware drops a TRI with
 *              SGPU_F_Z without the Z-buffer option or with SGPU_F_G
 *              without the Gouraud option (SGPU_CAPS_*, LIST_UNSUP).
 *              POLY (SGPU_OP_POLY, hardware polygon setup, option
 *              SGPU_CAPS_HW_POLY, the RTL is retired,
 *              doc/ARCHITECTURE.md section 7.8): a
 *              polygon with n = 4 .. 8 vertices and a flat color,
 *              1 + ceil(2 n / 3) units (4 to 7), and one Z unit more with
 *              SGPU_F_Z:
 *                word 0  23:16 flags (0, SGPU_F_Z or SGPU_F_Z | SGPU_F_ZW;
 *                        G and CULL are reserved), 12:0 y0 = first
 *                        line of the polygon (sgpu_poly_entry, the sort key)
 *                word 1  31:16 order, 12:0 n (number of vertices)
 *                word 2  color ARGB8888, premultiplied
 *                word 3  0
 *                unit 1 ..  words 1 to 3 of each unit: x0, y0, x1, y1, ...
 *                        (28.4, int32; value k = 2 i + c of vertex i is in
 *                        unit 1 + k / 3, word 1 + k % 3; the words after
 *                        the last value are 0)
 *                SGPU_F_Z  (n <= 7, option SGPU_CAPS_POLY_Z) the Z unit
 *                        after the vertex units (unit sgpu_poly_units(n)):
 *                        word 1 z0, word 2 zx, word 3 zy, the Z plane of
 *                        the polygon P(x, y) = z0 + zx * x + zy * y, as the
 *                        Z unit of a TRAP (Linux computes it, for example
 *                        with sgpu_poly_plane of sgpu_tri.h)
 *                SGPU_F_ZW write Z (only with SGPU_F_Z)
 *              The hardware result is sgpu_poly_hw() of sgpu_tri.h: for a
 *              y-monotone polygon (vertices in either orientation), one TRAP
 *              for the first band or for the first two bands (with
 *              SGPU_F_S), and one TRAP with SGPU_F_S for each other band.
 *              All have y0 of the POLY entry, thus the list stays sorted:
 *              the TRAP of a later band has an empty span (xl = 0x7FFF0000,
 *              dxl = 0) up to the switch line ym, its first line. The
 *              pixels are bit-identical to the TRAP entries of
 *              sgpu_poly_setup() (one TRAP for each band). The hardware
 *              drops a POLY that is not y-monotone (POLY_NMONO), a POLY
 *              with a vertex outside SGPU_TRI_VMIN .. SGPU_TRI_VMAX, area 0
 *              or no pixel center on the screen (POLY_DROP). With
 *              SGPU_F_Z, each TRAP of the result also has the flag
 *              SGPU_F_Z (and SGPU_F_ZW of the POLY) and a copy of the Z
 *              unit of the POLY (also a TRAP that sleeps up to its first
 *              line). A POLY with n outside 4 .. 8, with flags other than
 *              0, SGPU_F_Z and SGPU_F_Z | SGPU_F_ZW, or with SGPU_F_Z and
 *              n = 8 has 1 unit (sgpu_units): the list fetcher drops it
 *              (LIST_UNSUP) and drops the CONT units after it one by one,
 *              as unknown entries. A hardware without SGPU_CAPS_POLY_Z
 *              reads a POLY with SGPU_F_Z as 1 unit and drops it (and its
 *              CONT units one by one, as unknown entries); the hardware
 *              list sort of such a bitstream also takes it as 1 unit. A
 *              POLY with SGPU_F_Z without SGPU_CAPS_ZBUFFER is dropped.
 *              Without SGPU_CAPS_HW_POLY a POLY is an unknown entry
 *              (1 unit) and is dropped. Reserved for a later version:
 *              SGPU_F_G, SGPU_F_CULL.
 *              Indexed entries (option SGPU_CAPS_HW_INDEX, sgpu_core
 *              G_HW_INDEX, doc/ARCHITECTURE.md section 7.9. IPOLY needs the
 *              retired polygon setup): ITRI and IPOLY
 *              refer to vertex records in up to 8 vertex buffers (banks).
 *              Only the hardware list sort takes them: the last pass of the
 *              sort expands each one into the TRI or POLY entry with the
 *              vertices of the records. Linux writes them into the unsorted
 *              list (SORT_SRC); the list fetcher drops them (unknown op).
 *                ITRI (SGPU_OP_ITRI, 1 unit):
 *                  word 0  31:24 op, 23:16 flags (as TRI), 15:13 bank,
 *                          12:0 y0 (the y0 of the TRI entry)
 *                  word 1  31:16 order, 15:0 i0
 *                  word 2  color ARGB8888, premultiplied
 *                  word 3  15:0 i1, 31:16 i2
 *                  SGPU_F_R (bit 16, SGPU_CAPS3_RASTER): unit 1 is the
 *                  raster unit (C_OP_CONT): its word 0 bits 23:0 become
 *                  bits 23:0 of word 0 of unit 1 of the TRI, its word 1
 *                  becomes word 3 of unit 0 of the TRI (as they are);
 *                  word 2 bits 23:0 become bits 23:0 of word 0 of the Z unit
 *                  of the TRI (with SGPU_F_Z: the polygon offset field,
 *                  SGPU_CAPS3_POFS); word 3 is not used. 2 units.
 *                  The result is the TRI entry (sgpu_tri_entry_zg) with
 *                  the flags (without SGPU_F_R), y0, order and color of the ITRI and vertex k
 *                  = record ik: x, y; with SGPU_F_Z the Z unit z0, z1, z2;
 *                  with SGPU_F_G the 3 G units of the R, G, B bytes (23:16,
 *                  15:8, 7:0) of c0, c1, c2. 3 + Z + 3 G units.
 *                IPOLY (SGPU_OP_IPOLY, 2 units, 3 with SGPU_F_Z):
 *                  word 0  op, flags (0, SGPU_F_Z or SGPU_F_Z | SGPU_F_ZW),
 *                          15:13 bank, 12:0 y0 (the y0 of the POLY entry)
 *                  word 1  31:16 order, 15:13 0, 12:0 n (4 .. 8 vertices,
 *                          with SGPU_F_Z 4 .. 7)
 *                  word 2  color ARGB8888, premultiplied
 *                  word 3  15:0 i0, 31:16 i1
 *                  unit 1  word 0 31:24 SGPU_OP_CONT, 15:0 i2; word 1 i3
 *                          (15:0), i4 (31:16); word 2 i5, i6; word 3 i7
 *                          (15:0), 31:16 not used
 *                  unit 2  (SGPU_F_Z) word 1 z0, word 2 zx, word 3 zy: the
 *                          Z plane of the polygon (as the Z unit of POLY)
 *                  The result is the POLY entry (sgpu_poly, sgpu_poly_z)
 *                  with vertex k = (x, y) of record ik and the Z plane of
 *                  unit 2. The records of IPOLY need no z and c. An IPOLY
 *                  with n out of the range or other flags (also SGPU_F_Z
 *                  without SGPU_CAPS_POLY_Z) has 1 unit; the result is
 *                  one POLY unit 0 with these fields (word 3 0): the list
 *                  fetcher drops it (LIST_UNSUP). Without SGPU_CAPS_HW_POLY,
 *                  an IPOLY is an unknown entry (1 unit, not expanded).
 *                Vertex records: bank k starts at VB_BASE[k] (64-byte
 *                  aligned) and has VB_LIMIT[k] records (0 to 65535, 0: no
 *                  bank; the valid indices are 0 .. VB_LIMIT - 1, thus
 *                  index 65535 is never valid). Record i is at VB_BASE[k] +
 *                  i * 16 (words: x, y (28.4, int32), z (16.16), c
 *                  (premultiplied color, R G B in 23:0; bits 31:24 are
 *                  reserved for alpha: write 0, the hardware ignores them
 *                  today)) or, with VB_BASE[k] bit 0 = 1, at VB_BASE[k] +
 *                  i * 8 (x, y only). VB_BASE[k] bits 5:1 are the record
 *                  type: it must be 0 (a bank with another type has no
 *                  valid record). All vertices of an
 *                  entry are in one bank. The vertex cache reads lines of
 *                  4 records: the memory must be readable up to the end of
 *                  the line of the last record.
 *                Invalid references: an index >= VB_LIMIT of the bank, a
 *                  bank with a record type other than 0, or an ITRI with
 *                  SGPU_F_Z or SGPU_F_G in a bank of 8-byte records, gives
 *                  the vertex x = y = INT32_MIN (the mark of an invalid
 *                  vertex), z = 0 and the color word c = 0 (a color, not a
 *                  mark): the setup drops the entry (TRI_DROP, POLY_DROP),
 *                  and IDX_ERR counts it. The entry keeps its size.
 *              Packed triangle (option SGPU_CAPS3_PACK_TRI, sgpu_core
 *              G_PACK_TRI, doc/ARCHITECTURE.md section 7.9): with the
 *              option, the last pass of the hardware list sort expands an
 *              ITRI into a PTRI and not into a TRI. The list fetcher unpacks
 *              the PTRI, thus the triangle setup gets the same TRI. The sort
 *              passes a PTRI of the CPU unchanged, as a TRI.
 *              PTRI (SGPU_OP_PTRI, 2 to 4 units, a TRI has 3 to 7):
 *                unit 0  word 0  op, 23:17 flags as TRI, 16 SGPU_F_R (raster
 *                                unit), 12:0 y0
 *                        word 1  31:16 order, 15:0 0
 *                        word 2  31:24 A, 23:0 with SGPU_F_G the color of
 *                                vertex 0, else the flat color
 *                        word 3  17:0 x0, 31:18 bits 13:0 of y0v
 *                SGPU_F_R  raster unit: word 0 23:0 the bits 23:0 of word 0
 *                        of unit 1 of the TRI, word 1 23:0 the polygon
 *                        offset field, word 2 = word 2 of unit 0, word 3 =
 *                        word 3 of unit 0 of the TRI
 *                vertex unit  word 0  17:0 x1, 21:18 bits 17:14 of y0v
 *                        word 1  17:0 y1, 31:18 bits 13:0 of rgb1
 *                        word 2  17:0 x2, 27:18 bits 23:14 of rgb1
 *                        word 3  17:0 y2
 *                        (rgb1: the color of vertex 1, 0 without SGPU_F_G)
 *                SGPU_F_Z or SGPU_F_G  last unit: word 0 23:0 the color of
 *                        vertex 2, words 1 to 3 z0, z1, z2 (a value without
 *                        its flag is not used)
 *              The coordinates are signed 18-bit values in 28.4. A value
 *              outside SGPU_TRI_VMIN .. SGPU_TRI_VMAX (also an invalid
 *              reference) is SGPU_PTRI_BAD: the setup drops the triangle, as
 *              it does for the TRI. sgpu_tri_unpack() gives the TRI. With
 *              SGPU_F_G, its word 2 of unit 0 has the color of vertex 0 in
 *              bits 23:0 (the hardware uses only A).
 *              A multi-unit entry with a unit that is not SGPU_OP_CONT: the
 *              hardware drops the entry and reads the first unit that is not
 *              SGPU_OP_CONT as a new entry (for a 2-unit entry: unit 1).
 *              The list is sorted by y0. Entries with the same y0 are sorted
 *              by order. op = SGPU_OP_END ends the list. LIST_MAX counts
 *              units.
 *
 *              Draw order: a lower order is drawn first, a higher order is
 *              on top. For the same order, the entry that is earlier in the
 *              list is drawn first.
 *
 *              Blend in the line buffer ("over", premultiplied):
 *                dst = min(255, src + div255(dst * (255 - A_src)))
 *              for A, R, G and B, with div255(x) = (t + (t >> 8)) >> 8,
 *              t = x + 128.
 * -------------------------------------------------------------------------- */
#ifndef SGPU_LIST_H
#define SGPU_LIST_H

#include <stdint.h>

#define SGPU_OP_END   0x00u
#define SGPU_OP_RECT  0x01u   /* solid rectangle, 1 unit */
#define SGPU_OP_TRAP  0x02u   /* trapezoid with a flat color, 2 units */
#define SGPU_OP_TRI   0x03u   /* triangle for the hardware setup, 3 units */
#define SGPU_OP_POLY  0x04u   /* polygon (4 to 8 vertices) for the hardware setup, 4 to 7 units (Z: 5 to 7) */
#define SGPU_OP_ITRI  0x05u   /* indexed triangle, 1 unit (list sort with SGPU_CAPS_HW_INDEX) */
#define SGPU_OP_IPOLY 0x06u   /* indexed polygon, 2 units (3 with SGPU_F_Z) */
#define SGPU_OP_PTRI  0x07u   /* packed triangle, 2 to 4 units (with SGPU_CAPS3_PACK_TRI) */
#define SGPU_OP_PFLAT 0x08u   /* short packed triangle, only in the sorted list of a hardware with G_PACK_FLAT:
                               * sgpu_list_unflat() makes the PTRI of it (ARCHITECTURE.md section 7.9) */
#define SGPU_OP_CONT  0xFFu   /* op field of each unit after unit 0 */

/* indexed entries: banks of vertex records, the bank field in word 0 */
#define SGPU_VB_BANKS      8u
#define SGPU_IX_BANK_SHIFT 13u
#define SGPU_IX_BANK_MASK  0xE000u

/* vertices of a POLY entry */
#define SGPU_POLY_MINV 4u
#define SGPU_POLY_MAXV 8u
/* vertices of a POLY entry with SGPU_F_Z (the Z unit is unit 7 or less) */
#define SGPU_POLY_Z_MAXV 7u

/* flags in word 0 of unit 0 (format v3) */
#define SGPU_F_S     (1u << 16)   /* TRAP: edge switch unit */
#define SGPU_F_Z     (1u << 17)   /* TRAP: Z plane unit, Z test; TRI: Z unit of the vertices */
#define SGPU_F_G     (1u << 18)   /* TRAP: 3 color plane units (Gouraud); TRI: 3 vertex color units */
#define SGPU_F_ZW    (1u << 19)   /* TRAP and TRI: Z write */
#define SGPU_F_CULL  (1u << 20)   /* TRI: drop a clockwise triangle */
#define SGPU_F_R     (1u << 16)   /* ITRI: the raster unit follows (SGPU_CAPS3_RASTER) */
#define SGPU_F_MASK  0x00FF0000u
/* bits 23:21 of TRAP, TRI and ITRI with SGPU_F_Z: the depth function (G_ZFUNC, CAPS2 bit 22), the pixel passes if
 * depth FUNC Z. 0 without the option and in other entries. */
#define SGPU_F_ZFUNC_SH 21u
#define SGPU_F_ZFUNC    (7u << SGPU_F_ZFUNC_SH)
#define SGPU_ZF_LESS     0u
#define SGPU_ZF_LEQUAL   1u
#define SGPU_ZF_EQUAL    2u
#define SGPU_ZF_GREATER  3u
#define SGPU_ZF_GEQUAL   4u
#define SGPU_ZF_NOTEQUAL 5u
#define SGPU_ZF_ALWAYS   6u   /* 7 is reserved (as LESS) */
#define SGPU_CAPS2_ZFUNC (1u << 22)   /* register CAPS2: G_ZFUNC (the register needs G_HW_XFORM) */
#define SGPU_CAPS2_COLOR_MASK (1u << 30) /* G_COLOR_MASK, requires G_ZFUNC */
#define SGPU_CAPS2_LOGIC_OP (1u << 31) /* G_LOGIC_OP, requires G_COLOR_MASK */
#define SGPU_TRAP_LOGIC 0x10u /* first continuation word, bits 3:0 = opcode */
#define SGPU_CAPS3_SCISSOR (1u << 0)
#define SGPU_CAPS3_STENCIL (1u << 1)
#define SGPU_CAPS3_BLEND   (1u << 2)  /* G_BLEND_FULL: GL blend factors for each TRAP */
/* G_TEXTURE: one-bit texture of 2^wbits x 2^hbits texels (CAPS3 bits 7:4 wbits, 11:8 hbits).
 * TRAP with SGPU_F_G and continuation bit 12: G units 0 and 1 are the u and v planes (texel = P >> 16, wrapped),
 * unit 2 is ignored, the color is the flat TRAP color; texel 0 drops the pixel (before stencil, depth, color).
 * Upload: SGPU_R_TEX_ADDR = word index (row-major, 2^(wbits-5) words per row), then SGPU_R_TEX_DATA = 32 texels
 * (bit 0 = lowest u) for each word; the index increments. */
#define SGPU_CAPS3_TEXTURE (1u << 3)
/* G_TEX_A4: 4 bits per texel (coverage t 0 .. 15, 8 texels per word, 2^(wbits + hbits - 3) words); a textured TRAP
 * with a blend code (G_BLEND_FULL) takes A * t * 17 / 255 as the source alpha; t = 0 drops the pixel */
#define SGPU_CAPS3_TEX_A4  (1u << 16)
/* G_PATTERN: a textured TRAP whose G unit 2 has a mode word m = P >> 16 with bits 2:0 not 0 takes
 * the coverage of a procedural pattern of (u, v) = (P0 >> 16, P1 >> 16) instead of the texture (u = x, v = y: screen
 * pixels). Covered 15 or 0 (dropped), the gradient coverage 0 .. 15; with a blend code the source alpha becomes
 * A * t * 17 / 255 as with G_TEX_A4. Without G_TEXTURE mode 0 covers each pixel. rtl/fill/sgpu_pattern_pkg.vhd.
 * The mode plane must be constant along x (the fill unit decodes m once for each span). */
#define SGPU_CAPS3_PATTERN (1u << 17)
/* Raster fields of TRI and ITRI (logic, factor code, stencil, scissor, protected bytes; not texture and pattern):
 * the triangle setup copies them into its TRAP, the list sort expands an ITRI with SGPU_F_R, and the transform
 * and light unit writes them (SGPU_XF_D0_RASTER). */
#define SGPU_CAPS3_RASTER  (1u << 18)
/* G_XF_RASTER: the transform and light unit writes raster fields (SGPU_XF_D0_RASTER, sgpu_xf.h) */
#define SGPU_CAPS3_XF_RASTER (1u << 19)
/* G_XF_FOG: the transform and light unit fogs the vertex colors (SGPU_XF_D0_FOG, sgpu_xf.h) */
#define SGPU_CAPS3_XF_FOG  (1u << 20)
/* G_XF_FOG_EXP: the fog modes GL_EXP and GL_EXP2 by a table (SGPU_XF_D0_FOGM, sgpu_xf.h; needs G_XF_FOG) */
#define SGPU_CAPS3_XF_FOG_EXP (1u << 21)
/* G_POLY_OFFSET: polygon offset in the triangle setup. Bits 23:0 of word 0 of the Z unit of a TRI
 * are the offset field (sgpu_pofs_field): 7:0 factor F (signed 4.4), 23:8 units U (signed, steps of the 16-bit
 * depth). The setup adds b = ((F * m) >> 4) + U * 65536 (arithmetic shift) to p0 of the Z plane, m = min(max(|px|,
 * |py|), 2^24 - 1) of that plane; b is clamped to [-zmin, 2^32 - 1 - zmax] of the three vertex z (no wrap in the
 * triangle). sgpu_tri_pofs of sgpu_tri.h. Without SGPU_CAPS3_POFS the field must be 0. */
#define SGPU_CAPS3_POFS    (1u << 22)
/* the transform and light unit writes the polygon offset field into word 2 of the raster unit of an ITRI (descriptor
 * word 55, sgpu_xf.h; needs SGPU_CAPS3_XF_RASTER and SGPU_CAPS3_POFS) */
#define SGPU_CAPS3_XF_POFS (1u << 23)
/* G_PACK_TRI: the list sort expands an ITRI into a PTRI (SGPU_OP_PTRI), the list fetcher unpacks it. With this
 * bit a driver can also write a PTRI into the unsorted list (sgpuGL does). A TRI is valid with the bit too. */
#define SGPU_CAPS3_PACK_TRI (1u << 24)
/* G_LATE_LIMIT: the register WALK_LIMIT. While the line walker is late (a line abort, a line without its overlay) and
 * after the active list was full in the same frame, a line keeps only the first WALK_LIMIT objects in draw order. Thus
 * the walker gets its time back, and only a few lines have no overlay. 0 (reset): no limit. */
#define SGPU_CAPS3_LATE_LIMIT (1u << 25)
#define SGPU_R_WALK_LIMIT     0x03Cu   /* rw 15:0, 16 SGPU_WALK_LINE_SKIP, 17 SGPU_WALK_LATE_SKIP */
/* G_LINE_SKIP: bit 16 of WALK_LIMIT. When the active list is full, the line walker takes no more new objects of the line
 * (it would drop them), and the list fetcher jumps to the first entry of the next line. 0 (reset): off. */
#define SGPU_CAPS3_LINE_SKIP  (1u << 26)
#define SGPU_WALK_LINE_SKIP   (1u << 16)
/* bit 17 of WALK_LIMIT (G_LINE_SKIP): a line that shows no more spans (after a line abort, or a line without its overlay)
 * also takes no more new objects when it waits for the list. The objects are missing in the lines below, but these lines
 * are on time. 0 (reset): off. An older bitstream reads 0 here. */
#define SGPU_WALK_LATE_SKIP   (1u << 17)
/* G_XF_COPY: the transform and light unit takes copy descriptors (SGPU_XF_D0_COPY, sgpu_xf.h). Thus entries of the CPU can
 * stand between the entries of the unit, the orders of the input list ascend and the list sort needs one pass. */
#define SGPU_CAPS3_XF_PORT    (1u << 28)   /* the transform unit has its own AXI port (G_XF_PORT) */
#define SGPU_CAPS3_XF_SHARE   (1u << 29)   /* with XF_PORT: the list fetcher reads through the port of the unit (G_XF_SHARE) */
#define SGPU_CAPS3_XF_COPY    (1u << 27)
/* G_WRITE_BACK: complete pictures at overload (sgpu_write_back.vhd, ARCHITECTURE.md section 23). CTRL bit 13 switches the
 * mode on. Without the option the bit and the registers read 0. */
#define SGPU_CAPS3_WRITE_BACK (1u << 30)
#define SGPU_CTRL_WRITE_BACK  (1u << 13)
#define SGPU_R_WB_BASE     0x2A0u   /* rw 31:25 address of 32 MiB: picture k = 1 .. 3 at k * 8 MiB; the strips
                                     * of a picture: 9:6 number (0: none, 2 to 15), 5:0 width in units of 32 pixels */
#define SGPU_R_WB_STAT     0x2A4u   /* ro SGPU_WB_*, 5:4 the displayed picture, 13:8 pictures on the display (modulo 64) */
#define SGPU_R_WB_LINE     0x2A8u   /* 12:0 rw core clocks between two display lines; 31:16 ro lines that would be late in the
                                     * direct mode, CTRL.clear sets it to 0 */
#define SGPU_WB_DIRECT     0x02u    /* the lines go to the display */
#define SGPU_WB_SCAN       0x04u    /* the frame buffer reader shows a picture of the SGPU */
#define SGPU_WB_READY      0x08u    /* a picture waits for the display */
#define SGPU_WB_BUSY       0x40u
#define SGPU_WB_ERROR      0x80u    /* a write response other than OKAY */
#define SGPU_WB_FLIPS(s)   (((s) >> 8) & 63u)
#define SGPU_PAT_CHECKER   1u   /* (u >> k) ^ (v >> k) odd */
#define SGPU_PAT_STRIPES   2u   /* coordinate (dir: 0 u, 1 v, 2 u + v, 3 u - v) mod 2^k < w */
#define SGPU_PAT_GRID      3u   /* u mod 2^k < w or v mod 2^k < w */
#define SGPU_PAT_HATCH     4u   /* dir 0 (u + v), 1 (u - v), 2 both: mod 2^k < w */
#define SGPU_PAT_DOTS      5u   /* u mod 2^k < w and v mod 2^k < w */
#define SGPU_PAT_BAYER     6u   /* 4 x 4 Bayer threshold B(u & 3, v & 3) < w (level 0 .. 16) */
#define SGPU_PAT_GRADIENT  7u   /* g = clamp((int16) u >> k, 0, 16); dir 0: B < g (dithered), 1: coverage min(g, 15) */
#define SGPU_PAT_MODE(type, dir, k, w, inv) \
    ((type) | (unsigned)(dir) << 3 | (unsigned)(k) << 5 | (unsigned)(w) << 8 | (unsigned)(inv) << 13)
#define SGPU_CAPS3_TEX_WBITS(c) (((c) >> 4) & 15u)
#define SGPU_CAPS3_TEX_HBITS(c) (((c) >> 8) & 15u)
#define SGPU_TRAP_TEX      (1u << 12)
#define SGPU_R_TEX_ADDR    0x0B0u
#define SGPU_R_TEX_DATA    0x0B4u
/* n-bit stencil (G_STENCIL_BITS 2 .. 8, CAPS3 bits 15:12, 0: one bit): the stencil field of a TRAP
 * (sgpu_trap_stencil) keeps enable (bit 9) and depth-NEVER; bits 3:0 select one of 16 GL states of a table. Entry k:
 * SGPU_R_STENCIL_IDX = k, then SGPU_R_STENCIL_LO = bits 31:0, SGPU_R_STENCIL_HI = bits 35:32 (writes the entry,
 * increments the index). The table takes effect at the next list swap (written before COMMIT). Bits: 7:0 reference,
 * 15:8 value mask, 23:16 write mask, 26:24 function (GL_NEVER .. GL_ALWAYS order), 29:27 stencil-fail, 32:30
 * depth-fail, 35:33 pass operation (SGPU_SOP_*). The test is (ref & mask) FUNC (stencil & mask); INCR and DECR
 * saturate; the write mask selects the written bits. */
#define SGPU_CAPS3_STENCIL_BITS(c) (((c) >> 12) & 15u)
#define SGPU_R_STENCIL_IDX 0x290u
#define SGPU_R_STENCIL_LO  0x294u
#define SGPU_R_STENCIL_HI  0x298u
enum sgpu_sop { SGPU_SOP_KEEP, SGPU_SOP_ZERO, SGPU_SOP_REPLACE, SGPU_SOP_INCR, SGPU_SOP_DECR, SGPU_SOP_INVERT };
static inline void sgpu_stencil_state(uint32_t w[2], unsigned func, unsigned ref, unsigned vmask, unsigned wmask,
                                      unsigned sfail, unsigned zfail, unsigned zpass)
{
    uint64_t v = (uint64_t)(ref & 255u) | (uint64_t)(vmask & 255u) << 8 | (uint64_t)(wmask & 255u) << 16 |
                 (uint64_t)(func & 7u) << 24 | (uint64_t)(sfail & 7u) << 27 | (uint64_t)(zfail & 7u) << 30 |
                 (uint64_t)(zpass & 7u) << 33;
    w[0] = (uint32_t)v, w[1] = (uint32_t)(v >> 32);
}
/* G_BLEND_FULL: first continuation word of a TRAP, bits 11:5 = factor code
 * 1 + 8 * src + dst (1 .. 72); 0 (and 73 .. 127) is the premultiplied
 * operation dst' = C + dst (255 - A) / 255. With a code the color of the TRAP
 * (and of its G planes) is the straight GL color; each channel (alpha too) is
 * min(255, div255(s * fs + d * fd)) with the GL factors. */
enum sgpu_bf_src {   /* source factor index */
    SGPU_BFS_ZERO, SGPU_BFS_ONE, SGPU_BFS_SRC_ALPHA, SGPU_BFS_ONE_MINUS_SRC_ALPHA, SGPU_BFS_DST_ALPHA,
    SGPU_BFS_ONE_MINUS_DST_ALPHA, SGPU_BFS_DST_COLOR, SGPU_BFS_ONE_MINUS_DST_COLOR, SGPU_BFS_SRC_ALPHA_SATURATE
};
enum sgpu_bf_dst {   /* destination factor index */
    SGPU_BFD_ZERO, SGPU_BFD_ONE, SGPU_BFD_SRC_COLOR, SGPU_BFD_ONE_MINUS_SRC_COLOR, SGPU_BFD_SRC_ALPHA,
    SGPU_BFD_ONE_MINUS_SRC_ALPHA, SGPU_BFD_DST_ALPHA, SGPU_BFD_ONE_MINUS_DST_ALPHA
};
#define SGPU_BLEND_CODE(src, dst) (1u + 8u * (unsigned)(src) + (unsigned)(dst))

#define SGPU_ENTRY_WORDS 4u
#define SGPU_COORD_MASK  0x1FFFu

/* One unit of the list (16 bytes). */
struct sgpu_entry {
    uint32_t w[SGPU_ENTRY_WORDS];
};

static inline struct sgpu_entry sgpu_rect(unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                                          unsigned order, uint32_t argb)
{
    struct sgpu_entry e;
    e.w[0] = SGPU_OP_RECT << 24 | (y0 & SGPU_COORD_MASK);
    e.w[1] = (uint32_t)(order & 0xFFFFu) << 16 | (y1 & SGPU_COORD_MASK);
    e.w[2] = (x1 & SGPU_COORD_MASK) << 16 | (x0 & SGPU_COORD_MASK);
    e.w[3] = argb;
    return e;
}

/* Writes a TRAP entry (2 units) to e[0] and e[1]. */
static inline void sgpu_trap(struct sgpu_entry e[2], unsigned y0, unsigned y1, unsigned order, uint32_t argb,
                             int32_t xl, int32_t dxl, int32_t xr, int32_t dxr)
{
    e[0].w[0] = SGPU_OP_TRAP << 24 | (y0 & SGPU_COORD_MASK);
    e[0].w[1] = (uint32_t)(order & 0xFFFFu) << 16 | (y1 & SGPU_COORD_MASK);
    e[0].w[2] = argb;
    e[0].w[3] = (uint32_t)xl;
    e[1].w[0] = SGPU_OP_CONT << 24;
    e[1].w[1] = (uint32_t)dxl;
    e[1].w[2] = (uint32_t)xr;
    e[1].w[3] = (uint32_t)dxr;
}

static inline struct sgpu_entry sgpu_end(void)
{
    struct sgpu_entry e = { { SGPU_OP_END << 24, 0, 0, 0 } };
    return e;
}

/* TRAP only. Protected bytes in ARGB order, bit 0 = blue. These bits
 * belong to blend metadata in the mutually exclusive G_BLEND_FULL mode. */
static inline void sgpu_trap_preserve(struct sgpu_entry *e, unsigned keep)
{
    e->w[0] = (e->w[0] & ~0xe000u) | ((keep & 7u) << 13);
    e->w[1] = (e->w[1] & ~0x2000u) | ((keep & 8u) << 10);
}

static inline unsigned sgpu_trap_preserved(const struct sgpu_entry *e)
{
    return ((e->w[0] >> 13) & 7u) | ((e->w[1] >> 10) & 8u);
}

static inline void sgpu_trap_scissor(struct sgpu_entry *e, unsigned x0, unsigned x1)
{
    unsigned bounds = (x0 & 0x7ffu) | ((x1 & 0x7ffu) << 11);
    e[2].w[3] = (e[2].w[3] & ~0x7fffffu) | bounds | (1u << 22);
}

static inline void sgpu_trap_blend(struct sgpu_entry *e, unsigned code)
{
    e[1].w[0] = (e[1].w[0] & ~(0x7fu << 5)) | ((code & 0x7fu) << 5);
}

static inline unsigned sgpu_trap_blend_code(const struct sgpu_entry *e)
{
    unsigned code = (e[1].w[0] >> 5) & 0x7fu;
    return code <= 72u ? code : 0u;
}

static inline void sgpu_trap_stencil(struct sgpu_entry *e, unsigned control)
{
    e[1].w[0] = (e[1].w[0] & ~((0x3ffu << 14) | (1u << 13))) |
                ((control & 0x3ffu) << 14) | ((control & (1u << 10)) << 3);
}

/* Raster fields (SGPU_CAPS3_RASTER): the parts of a TRAP that a TRI or an ITRI carries to the TRAP of the setup */
struct sgpu_raster {
    uint32_t cont;      /* bits 23:0 of word 0 of unit 1 of the TRAP: logic, factor code, stencil (not texture) */
    uint32_t scissor;   /* bits 22:0 of word 3 of the switch unit (sgpu_trap_scissor), 0 without bit 22 */
    unsigned preserve;  /* 3:0 sgpu_trap_preserve */
};

#define SGPU_RASTER_CONT    0x00FFEFFFu   /* without SGPU_TRAP_TEX */
#define SGPU_RASTER_SC_EN   (1u << 22)
#define SGPU_RASTER_SCISSOR 0x007FFFFFu

static inline uint32_t sgpu_raster_sc(uint32_t sc)
{
    return (sc & SGPU_RASTER_SC_EN) ? sc & SGPU_RASTER_SCISSOR : 0u;
}

static inline int sgpu_raster_any(const struct sgpu_raster *r)
{
    return (r->cont & SGPU_RASTER_CONT) || sgpu_raster_sc(r->scissor) || (r->preserve & 15u);
}

/* word 3 of unit 0 of a TRI, word 1 of the raster unit of an ITRI */
static inline uint32_t sgpu_raster_w(const struct sgpu_raster *r)
{
    return sgpu_raster_sc(r->scissor) | (r->preserve & 15u) << 23;
}

/* The raster fields of a TRAP (e[2] is read only with SGPU_F_S) */
static inline struct sgpu_raster sgpu_trap_raster(const struct sgpu_entry *e)
{
    struct sgpu_raster r = { e[1].w[0] & SGPU_RASTER_CONT,
                             (e[0].w[0] & SGPU_F_S) ? sgpu_raster_sc(e[2].w[3]) : 0u,
                             ((e[0].w[0] >> 13) & 7u) | ((e[0].w[1] >> 10) & 8u) };
    return r;
}

/* Sets the raster fields of a TRAP; a scissor field needs the switch unit e[2] (SGPU_F_S) */
static inline void sgpu_trap_set_raster(struct sgpu_entry *e, const struct sgpu_raster *r)
{
    e[1].w[0] = (e[1].w[0] & ~SGPU_RASTER_CONT) | (r->cont & SGPU_RASTER_CONT);
    e[0].w[0] = (e[0].w[0] & ~0xe000u) | ((r->preserve & 7u) << 13);
    e[0].w[1] = (e[0].w[1] & ~0x2000u) | ((r->preserve & 8u) << 10);
    if (sgpu_raster_sc(r->scissor))
        e[2].w[3] = (e[2].w[3] & ~SGPU_RASTER_SCISSOR) | sgpu_raster_sc(r->scissor);
}

/* The raster fields of a TRI (e points to unit 0), and back */
static inline struct sgpu_raster sgpu_tri_raster(const struct sgpu_entry *e)
{
    struct sgpu_raster r = { e[1].w[0] & SGPU_RASTER_CONT, sgpu_raster_sc(e[0].w[3]), (e[0].w[3] >> 23) & 15u };
    return r;
}

static inline void sgpu_tri_set_raster(struct sgpu_entry *e, const struct sgpu_raster *r)
{
    e[0].w[3] = sgpu_raster_w(r);
    e[1].w[0] = (e[1].w[0] & 0xFF000000u) | (r->cont & SGPU_RASTER_CONT);
}

/* The raster unit of an ITRI with SGPU_F_R (unit 1), and the raster fields of an ITRI */
static inline struct sgpu_entry sgpu_itri_runit(const struct sgpu_raster *r)
{
    struct sgpu_entry e = { { 0xFFu << 24 | (r->cont & SGPU_RASTER_CONT), sgpu_raster_w(r), 0, 0 } };
    return e;
}

static inline struct sgpu_raster sgpu_itri_raster(const struct sgpu_entry *e)
{
    struct sgpu_raster r = { 0, 0, 0 };
    if ((e[0].w[0] >> 24) == SGPU_OP_ITRI && (e[0].w[0] & SGPU_F_R)) {
        r.cont = e[1].w[0] & SGPU_RASTER_CONT;
        r.scissor = sgpu_raster_sc(e[1].w[1]);
        r.preserve = (e[1].w[1] >> 23) & 15u;
    }
    return r;
}

static inline unsigned sgpu_op(const struct sgpu_entry *e)    { return e->w[0] >> 24; }
static inline unsigned sgpu_y0(const struct sgpu_entry *e)    { return e->w[0] & SGPU_COORD_MASK; }
static inline unsigned sgpu_y1(const struct sgpu_entry *e)    { return e->w[1] & SGPU_COORD_MASK; }
static inline unsigned sgpu_order(const struct sgpu_entry *e) { return e->w[1] >> 16; }
static inline unsigned sgpu_x0(const struct sgpu_entry *e)    { return e->w[2] & SGPU_COORD_MASK; }
static inline unsigned sgpu_x1(const struct sgpu_entry *e)    { return (e->w[2] >> 16) & SGPU_COORD_MASK; }

static inline uint32_t sgpu_flags(const struct sgpu_entry *e) { return e->w[0] & SGPU_F_MASK; }

/* Units of a POLY entry with n vertices and flags 0: 1 + ceil(2 n / 3) for n = 4 .. 8, else 1 (the
 * hardware drops the entry). */
static inline unsigned sgpu_poly_units(unsigned n)
{
    return n >= SGPU_POLY_MINV && n <= SGPU_POLY_MAXV ? 1u + (2u * n + 2u) / 3u : 1u;
}

/* Units of a POLY entry with n vertices and the flags f: sgpu_poly_units(n) for f = 0, one unit more (the Z
 * unit) for f = SGPU_F_Z or SGPU_F_Z | SGPU_F_ZW and n = 4 .. SGPU_POLY_Z_MAXV, else 1 (dropped). */
static inline unsigned sgpu_poly_units_f(unsigned n, uint32_t f)
{
    if (!f)
        return sgpu_poly_units(n);
    if ((f == SGPU_F_Z || f == (SGPU_F_Z | SGPU_F_ZW)) && n >= SGPU_POLY_MINV && n <= SGPU_POLY_Z_MAXV)
        return sgpu_poly_units(n) + 1u;
    return 1u;
}

/* Number of units of the entry that starts at e (format v3). */
static inline unsigned sgpu_units(const struct sgpu_entry *e)
{
    uint32_t f = sgpu_flags(e);
    if (sgpu_op(e) == SGPU_OP_POLY)
        return sgpu_poly_units_f(e->w[1] & SGPU_COORD_MASK, f);
    if (sgpu_op(e) == SGPU_OP_TRAP)
        return 2u + !!(f & SGPU_F_S) + !!(f & SGPU_F_Z) + 3u * !!(f & SGPU_F_G);
    if (sgpu_op(e) == SGPU_OP_TRI)
        return 3u + !!(f & SGPU_F_Z) + 3u * !!(f & SGPU_F_G);
    if (sgpu_op(e) == SGPU_OP_ITRI)
        return 1u + !!(f & SGPU_F_R);
    if (sgpu_op(e) == SGPU_OP_PTRI)
        return 2u + !!(f & SGPU_F_R) + !!(f & (SGPU_F_Z | SGPU_F_G));
    return 1u;
}

/* Unit index of the switch, Z and first G unit of a TRAP (valid if the flag is set) */
static inline unsigned sgpu_trap_s_unit(const struct sgpu_entry *e) { (void)e; return 2u; }
static inline unsigned sgpu_trap_z_unit(const struct sgpu_entry *e) { return 2u + !!(sgpu_flags(e) & SGPU_F_S); }
static inline unsigned sgpu_trap_g_unit(const struct sgpu_entry *e)
{
    return 2u + !!(sgpu_flags(e) & SGPU_F_S) + !!(sgpu_flags(e) & SGPU_F_Z);
}

/* Unit after unit 0 (op SGPU_OP_CONT) with 3 data words */
static inline struct sgpu_entry sgpu_cont(uint32_t w0_low, uint32_t a, uint32_t b, uint32_t c)
{
    struct sgpu_entry e = { { SGPU_OP_CONT << 24 | (w0_low & 0x00FFFFFFu), a, b, c } };
    return e;
}

/* Switch unit of a TRAP: from line ym, the edge of the side (0 left, 1 right) is x3 + (y - ym) * dx3 */
static inline struct sgpu_entry sgpu_trap_switch(unsigned ym, unsigned side, int32_t x3, int32_t dx3)
{
    return sgpu_cont((side & 1u) << 16 | (ym & SGPU_COORD_MASK), (uint32_t)x3, (uint32_t)dx3, 0);
}

/* Plane unit (Z, or one color channel): P(x, y) = p0 + px * x + py * y */
static inline struct sgpu_entry sgpu_plane(uint32_t p0, uint32_t px, uint32_t py)
{
    return sgpu_cont(0, p0, px, py);
}

/* Number of units that an entry with the op and the flags has (as sgpu_units, from values) */
static inline unsigned sgpu_units_of(unsigned op, uint32_t flags)
{
    struct sgpu_entry e = { { op << 24 | (flags & SGPU_F_MASK), 0, 0, 0 } };
    return sgpu_units(&e);
}

/* TRAP v3 fields (e points to unit 0) */
static inline unsigned sgpu_trap_ym(const struct sgpu_entry *e)   { return e[2].w[0] & SGPU_COORD_MASK; }
static inline unsigned sgpu_trap_side(const struct sgpu_entry *e) { return (e[2].w[0] >> 16) & 1u; }
static inline int32_t sgpu_trap_x3(const struct sgpu_entry *e)    { return (int32_t)e[2].w[1]; }
static inline int32_t sgpu_trap_dx3(const struct sgpu_entry *e)   { return (int32_t)e[2].w[2]; }

/* TRI entry (3 units, no Z and no G). v[i][0] = x, v[i][1] = y of vertex i in 28.4. y0 is the
 * sort key: use sgpu_tri_entry() of sgpu_tri.h, it computes y0. */
static inline void sgpu_tri(struct sgpu_entry e[3], unsigned y0, unsigned order, uint32_t argb, uint32_t flags,
                            const int32_t v[3][2])
{
    e[0].w[0] = SGPU_OP_TRI << 24 | (flags & SGPU_F_MASK) | (y0 & SGPU_COORD_MASK);
    e[0].w[1] = (uint32_t)(order & 0xFFFFu) << 16;
    e[0].w[2] = argb;
    e[0].w[3] = 0;
    e[1] = sgpu_cont(0, (uint32_t)v[0][0], (uint32_t)v[0][1], (uint32_t)v[1][0]);
    e[2] = sgpu_cont(0, (uint32_t)v[1][1], (uint32_t)v[2][0], (uint32_t)v[2][1]);
}

/* The polygon offset field (SGPU_CAPS3_POFS): factor in 4.4 (-128 .. 127 = -8 .. 7.9375), units in Z16 steps */
static inline uint32_t sgpu_pofs_field(int32_t factor44, int32_t units)
{
    if (factor44 < -128) factor44 = -128;
    if (factor44 > 127) factor44 = 127;
    if (units < -32768) units = -32768;
    if (units > 32767) units = 32767;
    return ((uint32_t)units & 0xFFFFu) << 8 | ((uint32_t)factor44 & 0xFFu);
}

/* Unit index of the Z unit and of the first G unit of a TRI (valid if the flag is set) */
static inline unsigned sgpu_tri_z_unit(const struct sgpu_entry *e) { (void)e; return 3u; }
static inline unsigned sgpu_tri_g_unit(const struct sgpu_entry *e) { return 3u + !!(sgpu_flags(e) & SGPU_F_Z); }

/* TRI vertex i (e points to unit 0): returns x (c = 0) or y (c = 1) in 28.4 */
static inline int32_t sgpu_tri_v(const struct sgpu_entry *e, unsigned i, unsigned c)
{
    unsigned k = 2u * i + c;   /* 0 .. 5 -> unit 1 words 1..3, unit 2 words 1..3 */
    return (int32_t)e[1u + k / 3u].w[1u + k % 3u];
}

/* POLY entry (n = 4 .. 8 vertices, flags 0). v[i][0] = x, v[i][1] = y of vertex i in 28.4. y0 is the sort
 * key: use sgpu_poly_entry() of sgpu_tri.h, it computes y0. Returns the units (sgpu_poly_units). */
static inline unsigned sgpu_poly(struct sgpu_entry *e, unsigned y0, unsigned order, uint32_t argb,
                                 const int32_t (*v)[2], unsigned n)
{
    unsigned nu = sgpu_poly_units(n);
    e[0].w[0] = SGPU_OP_POLY << 24 | (y0 & SGPU_COORD_MASK);
    e[0].w[1] = (uint32_t)(order & 0xFFFFu) << 16 | (n & SGPU_COORD_MASK);
    e[0].w[2] = argb;
    e[0].w[3] = 0;
    for (unsigned u = 1; u < nu; u++)
        e[u] = sgpu_cont(0, 0, 0, 0);
    for (unsigned k = 0; k < 2u * n && nu > 1; k++)
        e[1u + k / 3u].w[1u + k % 3u] = (uint32_t)v[k / 2u][k % 2u];
    return nu;
}

/* POLY entry with the Z plane z (flags SGPU_F_Z, with or without SGPU_F_ZW; 4 <= n <= SGPU_POLY_Z_MAXV):
 * sgpu_poly and the Z unit after the vertex units. Returns the units (sgpu_poly_units_f), 1 for other flags
 * or n (unit 0 only: the hardware drops it). */
static inline unsigned sgpu_poly_z(struct sgpu_entry *e, unsigned y0, unsigned order, uint32_t argb, uint32_t flags,
                                   const int32_t (*v)[2], unsigned n, uint32_t z0, uint32_t zx, uint32_t zy)
{
    unsigned nu = sgpu_poly_units_f(n, flags & SGPU_F_MASK);
    if (nu == 1u) {
        sgpu_poly(e, y0, order, argb, v, 0);
        e[0].w[0] |= flags & SGPU_F_MASK;
        e[0].w[1] |= n & SGPU_COORD_MASK;
        return 1u;
    }
    sgpu_poly(e, y0, order, argb, v, n);
    e[0].w[0] |= flags & SGPU_F_MASK;
    e[nu - 1u] = sgpu_cont(0, z0, zx, zy);
    return nu;
}

/* POLY fields (e points to unit 0): the number of vertices, x (c = 0) or y (c = 1) of vertex i in 28.4 */
static inline unsigned sgpu_poly_n(const struct sgpu_entry *e) { return e->w[1] & SGPU_COORD_MASK; }
static inline int32_t sgpu_poly_v(const struct sgpu_entry *e, unsigned i, unsigned c)
{
    unsigned k = 2u * i + c;
    return (int32_t)e[1u + k / 3u].w[1u + k % 3u];
}

/* ITRI entry (1 unit, doc/ARCHITECTURE.md section 7.9): the TRI entry with the flags (as TRI), y0, order and
 * color, vertex k = record ik of the bank (0 .. 7). y0 is the y0 of the TRI entry (sgpu_tri_entry). */
static inline struct sgpu_entry sgpu_itri(unsigned y0, unsigned order, uint32_t argb, uint32_t flags, unsigned bank,
                                          unsigned i0, unsigned i1, unsigned i2)
{
    struct sgpu_entry e;
    e.w[0] = SGPU_OP_ITRI << 24 | (flags & SGPU_F_MASK) | (bank & 7u) << SGPU_IX_BANK_SHIFT | (y0 & SGPU_COORD_MASK);
    e.w[1] = (uint32_t)(order & 0xFFFFu) << 16 | (i0 & 0xFFFFu);
    e.w[2] = argb;
    e.w[3] = (i2 & 0xFFFFu) << 16 | (i1 & 0xFFFFu);
    return e;
}

/* Index ik of an ITRI (k = 0 .. 2) or of an IPOLY (k = 0 .. 7); e points to unit 0 */
static inline unsigned sgpu_ix_index(const struct sgpu_entry *e, unsigned k)
{
    if (sgpu_op(e) == SGPU_OP_ITRI)
        return k == 0 ? e->w[1] & 0xFFFFu : k == 1 ? e->w[3] & 0xFFFFu : e->w[3] >> 16;
    if (k < 2)
        return k ? e->w[3] >> 16 : e->w[3] & 0xFFFFu;
    if (k == 2)
        return e[1].w[0] & 0xFFFFu;
    return (e[1].w[1u + (k - 3u) / 2u] >> (16u * ((k - 3u) & 1u))) & 0xFFFFu;
}

static inline unsigned sgpu_ix_bank(const struct sgpu_entry *e) { return (e->w[0] & SGPU_IX_BANK_MASK) >> SGPU_IX_BANK_SHIFT; }

/* IPOLY entry with n vertices (4 .. 8; with SGPU_F_Z 4 .. 7), the indices idx[0 .. n-1] of the bank, the flags
 * 0, SGPU_F_Z or SGPU_F_Z | SGPU_F_ZW, and with SGPU_F_Z the Z plane z0, zx, zy. Returns the units: 2, 3 with
 * SGPU_F_Z. y0 is the y0 of the POLY entry (sgpu_poly_entry). */
static inline unsigned sgpu_ipoly(struct sgpu_entry *e, unsigned y0, unsigned order, uint32_t argb, uint32_t flags,
                                  unsigned bank, const uint16_t *idx, unsigned n, uint32_t z0, uint32_t zx,
                                  uint32_t zy)
{
    uint16_t k[8] = { 0 };
    for (unsigned i = 0; i < n && i < 8u; i++)
        k[i] = idx[i];
    e[0].w[0] = SGPU_OP_IPOLY << 24 | (flags & SGPU_F_MASK) | (bank & 7u) << SGPU_IX_BANK_SHIFT |
                (y0 & SGPU_COORD_MASK);
    e[0].w[1] = (uint32_t)(order & 0xFFFFu) << 16 | (n & SGPU_COORD_MASK);
    e[0].w[2] = argb;
    e[0].w[3] = (uint32_t)k[1] << 16 | k[0];
    e[1].w[0] = SGPU_OP_CONT << 24 | k[2];
    e[1].w[1] = (uint32_t)k[4] << 16 | k[3];
    e[1].w[2] = (uint32_t)k[6] << 16 | k[5];
    e[1].w[3] = k[7];
    if (!(flags & SGPU_F_Z))
        return 2u;
    e[2] = sgpu_cont(0, z0, zx, zy);
    return 3u;
}

/* Options of the hardware: register CAPS (0x078) bits 2:0 (doc/ARCHITECTURE.md section 7.5) */
#define SGPU_CAPS_HW_SETUP  0x1u   /* sgpu_core G_HW_SETUP: TRI entries, TRAP with SGPU_F_S */
#define SGPU_CAPS_ZBUFFER   0x2u   /* sgpu_core G_ZBUFFER: TRAP with SGPU_F_Z (Z test, ZW) */
#define SGPU_CAPS_GOURAUD   0x4u   /* sgpu_core G_GOURAUD: TRAP with SGPU_F_G (color planes) */
/* CAPS bit 5: sgpu_core G_HW_POLY, POLY entries (hardware polygon setup, doc/ARCHITECTURE.md section 7.8). The
 * RTL is retired: the current bitstreams read 0. */
#define SGPU_CAPS_HW_POLY   0x20u
/* CAPS bit 12: sgpu_core G_POLY_Z (with G_HW_POLY and G_ZBUFFER, retired), POLY entries with SGPU_F_Z (Z unit,
 * Z test, SGPU_F_ZW). A bitstream without bit 12 reads such a POLY as 1 unit and drops it. */
#define SGPU_CAPS_POLY_Z    0x1000u
#define SGPU_CAPS_ALL       0x1027u  /* the render options (sgpu_ref_render -c): bits 2:0, 5 and 12 */
#define SGPU_CAPS_HUD       0x2000u  /* independent video-output diagnostic mask */
#define SGPU_CAPS_Z_FORWARD  0x4000u /* G_Z_FORWARD: depth forwarding in the fill unit (no change of the list) */
#define SGPU_CAPS_XF_PROFILE 0x8000u /* G_XF_PROFILE: the V-pass counters 0x268 .. 0x274 */
#define SGPU_CAPS_HW_SORT   0x8u   /* sgpu_core G_HW_SORT: list sort in the hardware (not a render option) */
/* CAPS bit 4: the hardware setup takes TRI entries with SGPU_F_Z (if SGPU_CAPS_ZBUFFER) and SGPU_F_G
 * (if SGPU_CAPS_GOURAUD). A bitstream without bit 4 drops these TRI entries. Bits 2:0 select the
 * semantics of the reference renderer (sgpu_ref_render_caps); bit 4 only tells Linux the bitstream. */
#define SGPU_CAPS_TRI_ZG    0x10u
/* CAPS bit 6: sgpu_core G_HW_INDEX (with G_HW_SORT and G_HW_SETUP), indexed entries ITRI and IPOLY (IPOLY
 * with SGPU_CAPS_HW_POLY, retired): the list sort expands them (doc/ARCHITECTURE.md section 7.9). Not a render
 * option (the reference renderer gets the expanded list, sgpu_ref_render_ix). */
#define SGPU_CAPS_HW_INDEX  0x40u
/* Option of the models only (bits 31:16 of the register CAPS are G_MAX_ACTIVE, which is less than 32768): G_PACK_TRI,
 * the register bit is SGPU_CAPS3_PACK_TRI. The sort model expands an ITRI into a PTRI, the renderer draws a PTRI
 * (without it a PTRI is an unknown entry of 1 unit, as in a list fetcher without the option). */
#define SGPU_CAPS_PACK_TRI  0x80000000u
/* CAPS bits 11:8: sgpu_core G_FILL_W, the pixels for each fill word (FILL_OPAQUE and FILL_BLEND count
 * words). An older bitstream reads 0 there and has 4 pixels for each word. */
#define SGPU_CAPS_FILL_W_SHIFT 8u
#define SGPU_CAPS_FILL_W_MASK  0xF00u
static inline unsigned sgpu_caps_fill_w(uint32_t caps)
{
    unsigned w = (caps & SGPU_CAPS_FILL_W_MASK) >> SGPU_CAPS_FILL_W_SHIFT;
    return w ? w : 4u;
}


/* Registers of the hardware list sort (G_HW_SORT, doc/ARCHITECTURE.md section 7.7). Byte offsets
 * in the register map (UIO map 0). With an older bitstream they read 0 and CAPS bit 3 is 0. */
#define SGPU_R_SORT_SRC    0x090u   /* rw 31:4 address of the unsorted list */
#define SGPU_R_SORT_DST    0x094u   /* rw 31:4 address of the sorted list (SORT_LEN + 1 units) */
#define SGPU_R_SORT_TMP    0x098u   /* rw 31:4 buffer of the order passes (SORT_LEN units, can be SORT_SRC) */
#define SGPU_R_SORT_LEN    0x09Cu   /* rw 23:0 maximum units of the unsorted list */
#define SGPU_R_SORT_CTRL   0x0A0u   /* w 0: start; r 0 busy, 1 start pending, 2 3 passes, 3 refused, 15:8 AXI errors */
#define SGPU_R_SORT_UNITS  0x0A4u   /* ro units of the last sorted list (without END) */
#define SGPU_R_SORT_DROP   0x0A8u   /* ro entries that the last sort dropped (y0 >= lines, cut by SORT_LEN) */
#define SGPU_R_SORT_CLKS   0x0ACu   /* ro fill clocks of the last sort (start to commit) */

/* Counters of the hardware polygon setup (G_HW_POLY, read only, CTRL.clear clears them; 0 without
 * the option). The RTL is retired: the addresses are reserved and read 0. */
#define SGPU_R_POLY_IN     0x0B0u   /* POLY entries into the setup */
#define SGPU_R_POLY_DROP   0x0B4u   /* POLY entries that the setup dropped (all causes) */
#define SGPU_R_POLY_NMONO  0x0B8u   /* of these: POLY entries that are not y-monotone */

/* Registers of the indexed entries (G_HW_INDEX, doc/ARCHITECTURE.md section 7.9; 0 without the option). The
 * sort reads the bank registers at its start. The counters are of the last sort. */
#define SGPU_R_VB_BASE(k)  (0x0C0u + 4u * (k))          /* rw 31:6 address of record 0 of bank k, 5:1 record type
                                                         * (0), 0: 8-byte records */
#define SGPU_R_VB_LIMIT(k) (0x0E0u + 4u * ((k) / 2u))   /* rw records of bank k: 15:0 (k even), 31:16 (k odd) */
#define SGPU_R_IDX_IN      0x0F0u   /* ro indexed entries that the last sort expanded */
#define SGPU_R_IDX_MISS    0x0F4u   /* ro line fills of the vertex cache in the last sort */
#define SGPU_R_IDX_ERR     0x0F8u   /* ro invalid vertex references in the last sort */
#define SGPU_R_IDX_WAIT    0x0FCu   /* ro clocks of the last sort in which the expander waited for a vertex */
#define SGPU_VB_REC8       0x1u     /* VB_BASE bit 0: 8-byte records (x, y) */
#define SGPU_VB_TYPE       0x3Eu    /* VB_BASE bits 5:1: the record type, must be 0 (other values: the bank has no
                                     * valid record, each reference counts in IDX_ERR; reserved for later types) */

/* CAPS bit 7: sgpu_core G_HW_XFORM (with G_HW_INDEX), the transform and light unit (doc/ARCHITECTURE.md
 * section 7.10, doc/GL_PROFILE.md section 5). Its options are in CAPS2 (sgpu_xf_hw_from_caps2 of sgpu_xf.h).
 * Registers (0 without the option): */
#define SGPU_CAPS_HW_XFORM 0x80u
#define SGPU_R_CAPS2       0x0BCu   /* ro options of the unit (sgpu_xf_caps2) */
#define SGPU_R_CAPS3       0x0B8u   /* ro raster extensions */
#define SGPU_R_XF_CTRL     0x200u   /* w 0 start, 1 chain (start the list sort after the job); r 0 busy, 1 done,
                                     * 15:8 AXI errors */
#define SGPU_R_XF_JOB      0x204u   /* rw 31:6 first descriptor */
#define SGPU_R_XF_OUT      0x208u   /* rw 31:4 output list (ITRI units) */
#define SGPU_R_XF_OUT_LEN  0x20Cu   /* rw units of the output list with the END unit */
#define SGPU_R_XF_CLIPL    0x210u   /* rw 31:4 clip list (G_XF_CLIPLIST): 16 bytes for each clip case */
#define SGPU_R_XF_UNITS    0x214u   /* ro ITRI units of the last job (without END) */
#define SGPU_R_XF_CLIP_UNITS 0x218u /* ro clip cases of the last job, also those after XF_CLIP_LEN */
#define SGPU_R_XF_CLKS     0x21Cu   /* ro clocks of the last job */
#define SGPU_R_XF_STAT     0x220u   /* ro 12 counters of the last job (struct sgpu_xf_stat order) */
#define SGPU_R_XF_ERR      0x250u   /* ro descriptors with an error */
#define SGPU_R_XF_IDX_BAD  0x254u   /* ro triangles with an invalid index */
#define SGPU_R_XF_LOST     0x258u   /* ro ITRI units that did not fit */
#define SGPU_R_XF_OBJECTS  0x25Cu   /* ro descriptors read */
#define SGPU_R_XF_VCLKS    0x260u   /* ro clocks of the V-passes */
#define SGPU_R_XF_FCLKS    0x264u   /* ro clocks of the F-passes */
/* G_XF_PROFILE (CAPS bit 15): clocks of the V-passes of the last job. The first three are disjoint; the rest up to
 * XF_VCLKS is setup, record transfer and normal output. OVERLAP: compute clocks with an AXI data handshake. */
#define SGPU_R_XF_V_INWAIT  0x268u /* ro the compute unit waits for input records */
#define SGPU_R_XF_V_CALC    0x26Cu /* ro compute */
#define SGPU_R_XF_V_OUTWAIT 0x270u /* ro a result waits for the write FIFO */
#define SGPU_R_XF_V_OVERLAP 0x274u /* ro */
#define SGPU_R_XF_CLIP_LEN 0x278u   /* rw records of the clip list */
#define SGPU_XF_CTRL_START 0x1u
#define SGPU_XF_CTRL_CHAIN 0x2u
#define SGPU_XF_CTRL_BUSY  0x1u
#define SGPU_XF_CTRL_DONE  0x2u
#define SGPU_XF_CTRL_HOLD  0x4u      /* w: no chain (list sort) if the job has clip cases; r: held (until the next start) */
#define SGPU_IRQ_XF        0x4u     /* IRQ_STATUS, IRQ_ENABLE bit 2: the end of a job */

/* Sets the bank registers: base (64-byte aligned: the cache reads lines of 4 records with one burst that must not
 * cross a 4 KiB boundary), records (0 .. 65535; 0: no bank), rec8: 8-byte records. The memory of the bank must be
 * readable up to the end of the last line (records up to a multiple of 4). vb_limit holds the VB_LIMIT words of
 * all banks (the bank pairs share one register). */
static inline void sgpu_vb_set(volatile uint32_t *regs, uint32_t vb_limit[SGPU_VB_BANKS / 2], unsigned k,
                               uint32_t base, unsigned records, int rec8)
{
    regs[SGPU_R_VB_BASE(k) / 4] = (base & ~0x3Fu) | (rec8 ? SGPU_VB_REC8 : 0u);
    uint32_t sh = 16u * (k & 1u);
    vb_limit[k / 2] = (vb_limit[k / 2] & ~(0xFFFFu << sh)) | (uint32_t)(records & 0xFFFFu) << sh;
    regs[SGPU_R_VB_LIMIT(k) / 4] = vb_limit[k / 2];
}

#define SGPU_SORT_BUSY     0x1u
#define SGPU_SORT_PENDING  0x2u
#define SGPU_SORT_3PASS    0x4u
#define SGPU_SORT_REF_ANY  0x10u   /* G_XF_PORT: a sort was refused since the last clear (CTRL bit 8) */
#define SGPU_SORT_LOST     0x20u   /* G_XF_PORT: a start while a start was pending: one sort is lost */
#define SGPU_SORT_REFUSED  0x8u

/* Starts the hardware sort (regs: UIO map 0 as 32-bit words). The SGPU sorts the list at src
 * (at most len units, END or len ends it) into dst and then commits dst as LIST_NEXT (as a write
 * of LIST_NEXT and COMMIT). tmp: buffer of len units for the order passes (src is possible: the
 * unit then overwrites src). Write the list into memory before the call (barrier). The sort
 * starts after the swap of a pending commit. dst must not be the active list. */
static inline void sgpu_sort_start(volatile uint32_t *regs, uint32_t src, uint32_t dst, uint32_t tmp, uint32_t len)
{
    regs[SGPU_R_SORT_SRC / 4] = src;
    regs[SGPU_R_SORT_DST / 4] = dst;
    regs[SGPU_R_SORT_TMP / 4] = tmp;
    regs[SGPU_R_SORT_LEN / 4] = len;
    regs[SGPU_R_SORT_CTRL / 4] = 1u;
}

/* Plane of a Z or G unit: P(x, y) = p0 + px * x + py * y (uint32 arithmetic) */
struct sgpu_plane {
    uint32_t p0, px, py;
};

/* Plane of unit u of an entry (e points to unit 0; u from sgpu_trap_z_unit or sgpu_trap_g_unit + k) */
static inline struct sgpu_plane sgpu_trap_plane(const struct sgpu_entry *e, unsigned u)
{
    struct sgpu_plane p = { e[u].w[1], e[u].w[2], e[u].w[3] };
    return p;
}

/* Value of a plane at pixel x of line y (32-bit wrap) */
static inline uint32_t sgpu_plane_at(const struct sgpu_plane *p, unsigned x, unsigned y)
{
    return p->p0 + p->px * (uint32_t)x + p->py * (uint32_t)y;
}

/* Depth of a Z plane value (16 bits) and channel of a G plane value: clamp((int32_t)P >> 16, 0, 255) */
static inline unsigned sgpu_plane_depth(uint32_t v) { return v >> 16; }
static inline unsigned sgpu_plane_channel(uint32_t v)
{
    int32_t s = (int32_t)v;
    return s < 0 ? 0u : s >= (256 << 16) ? 255u : (unsigned)(s >> 16);
}

/* TRAP fields (e points to unit 0, e + 1 is unit 1) */
static inline uint32_t sgpu_trap_color(const struct sgpu_entry *e) { return e[0].w[2]; }
static inline int32_t sgpu_trap_xl(const struct sgpu_entry *e)     { return (int32_t)e[0].w[3]; }
static inline int32_t sgpu_trap_dxl(const struct sgpu_entry *e)    { return (int32_t)e[1].w[1]; }
static inline int32_t sgpu_trap_xr(const struct sgpu_entry *e)     { return (int32_t)e[1].w[2]; }
static inline int32_t sgpu_trap_dxr(const struct sgpu_entry *e)    { return (int32_t)e[1].w[3]; }

#endif /* SGPU_LIST_H */
