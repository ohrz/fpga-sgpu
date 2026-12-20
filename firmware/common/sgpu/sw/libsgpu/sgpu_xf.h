/* -----------------------------------------------------------------------------
 * File       : sgpu_xf.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Fixed-point model of the transform and light unit (option
 *              G_HW_XFORM, not in RTL yet; doc/GL_PROFILE.md section 5).
 *              This model is the bit-exact reference of the later hardware
 *              and the transform of the software path of sgpuGL
 *              (sw/sgpugl). It uses only int32 and int64 arithmetic, no
 *              floating point, no __int128 and no library call. Thus the
 *              result is the same on the host (x86-64), on the board
 *              (Cortex-A9) and on wasm32. The file needs only stdint.h and
 *              stddef.h (it does not include sgpu_list.h).
 *
 *              V-pass (one vertex):
 *                1. Input clamp: x, y, z, w (16.16) to the signed range of
 *                   coord_w bits (25 or 32). A clamp counts in ovf_in.
 *                2. Matrix: for each row r, s = sum_j m[r][j] * p[j]
 *                   (exact, 66 bits), v = floor(s / 2^16) (S31.16), then
 *                   saturation to 48 bits (+-2^47). A saturation counts in
 *                   ovf_mat. Row 0 is X (the viewport x scale is in the
 *                   row), row 1 is Y (the y scale with the sign for y
 *                   down), row 2 is the clip z, row 3 is the clip w.
 *                3. Tests: W <= 0 (reason SGPU_XF_BAD_W), Z < -W (near,
 *                   SGPU_XF_BAD_NEAR), |X| > 2^13 W or |Y| > 2^13 W
 *                   (SGPU_XF_BAD_GUARD). Z > W (far) clamps Z to W.
 *                4. Reciprocal: e = bit length of W, s = e - 24,
 *                   m = W >> s (s >= 0, floor) or W << -s, thus
 *                   2^23 <= m < 2^24. r = floor(2^47 / m), one exact
 *                   unsigned division (sgpu_div_r4, 48 / 24 bits).
 *                5. Screen: X' = X >> s (or << -s), the same for Y.
 *                   sx = ox + floor((X' r + 2^42) / 2^43), sy likewise:
 *                   28.4, rounded once (floor(v * 16 + 1/2)). A result
 *                   out of SGPU_XF_VMIN .. SGPU_XF_VMAX is SGPU_XF_BAD_GUARD.
 *                6. Depth: Z' = Z >> s (or << -s),
 *                   zn = floor((Z' r + 2^16) / 2^17), clamped to +-2^30
 *                   (zn = 2^30 z/w). D = dz0 + floor((dzs zn + 2^29) / 2^30),
 *                   clamped to dmin .. dmax (16.16 depth of the TRI entry).
 *                7. Light (flag SGPU_XF_O_LIGHT_V): for each light k,
 *                   dk = min(0xFFFF, floor(max(0, n . L_k) / 2^14)) with n
 *                   and L_k in Q1.14. For each channel:
 *                     acc = amb * 2^14 + sum_k dk * D_k          (Q.28)
 *                     with SGPU_XF_O_CMAT: acc = floor((acc * cv * 257
 *                       + 2^15) / 2^16)       (cv: vertex color 0..255)
 *                     v = em * 2^14 + acc
 *                     c = min(255, floor((v * 255 + 2^27) / 2^28))
 *                   amb, em and D_k are U2.14 (0 .. 0xFFFF). Two-sided
 *                   (SGPU_XF_O_TWO_SIDE): the back color uses -n. Alpha
 *                   is the vertex alpha with SGPU_XF_O_CMAT, else alpha8.
 *                   Without light the color is the vertex color.
 *              An invalid vertex has x = INT32_MIN and y = the reason
 *              (output record, doc/GL_PROFILE.md A5).
 *
 *              F-pass (one triangle of 3 output vertices):
 *                det = (x1 - x0)(y2 - y0) - (x2 - x0)(y1 - y0) of the
 *                rounded 28.4 vertices (y down). GL front (CCW in window
 *                coordinates, y up) is det < 0. sgpu_xf_front(),
 *                sgpu_xf_cull() and sgpu_xf_provoking() give the face
 *                (front or back), the cull decision and the provoking
 *                vertex (Table 2.10 of the ES 1.1 specification). The
 *                order modes, the depth key, the face normal and the
 *                premultiplication for the blend modes are also here.
 *
 *              Records (memory, 32-bit words, little endian):
 *                PNC32 (input, 32 bytes): w0 x, w1 y, w2 z (16.16),
 *                  w3 nx (15:0) ny (31:16) (s16 Q1.14), w4 nz (15:0),
 *                  31:16 reserved (0), w5 color RGBA8888 not premultiplied
 *                  (R 7:0, G 15:8, B 23:16, A 31:24, the byte order of a
 *                  GL color array), w6 and w7 reserved (0).
 *                P16 (input, 16 bytes): w0 x, w1 y, w2 z, w3 reserved (0).
 *                OUT16 (output, the vertex record of the indexed entries
 *                  of sgpu_list.h): w0 x, w1 y (28.4), w2 z (16.16 depth),
 *                  w3 color R 23:16, G 15:8, B 7:0 (premultiplied),
 *                  31:24 reserved (0).
 * -------------------------------------------------------------------------- */
#ifndef SGPU_XF_H
#define SGPU_XF_H

#include <stddef.h>
#include <stdint.h>

/* Build defaults of the configuration (struct sgpu_xf_cfg): coordinate width 25 or 32 bits and number of
 * hardware lights (1 .. 8). The model also takes other values at run time. */
#ifndef SGPU_XF_COORD_W
#define SGPU_XF_COORD_W 32
#endif
#ifndef SGPU_XF_LIGHTS
#define SGPU_XF_LIGHTS 8
#endif
#define SGPU_XF_LIGHTS_MAX 8u

/* Vertex range of the triangle setup in 28.4 (as SGPU_TRI_VMIN, SGPU_TRI_VMAX of sgpu_tri.h) */
#define SGPU_XF_VMIN (-4096 * 16)
#define SGPU_XF_VMAX (8192 * 16 - 1)

/* Saturation limit of the matrix result (S31.16 in 48 bits) */
#define SGPU_XF_HC_MAX ((int64_t)0x7FFFFFFFFFFF)
#define SGPU_XF_HC_MIN (-SGPU_XF_HC_MAX - 1)

/* Reason of an invalid vertex (y of the output record when x = INT32_MIN) */
#define SGPU_XF_BAD_W     1u   /* w <= 0 */
#define SGPU_XF_BAD_NEAR  2u   /* z < -w */
#define SGPU_XF_BAD_GUARD 3u   /* outside the vertex range of the setup */
#define SGPU_XF_BAD_FAR   4u   /* z > w, only with SGPU_XF_D2_CLIP (without it the depth is clamped) */

/* Clip outcode bits (sgpu_xf_outcode) */
#define SGPU_XF_OC_NEAR  0x001u   /* z < -w */
#define SGPU_XF_OC_FAR   0x002u   /* z > w */
#define SGPU_XF_OC_LEFT  0x004u   /* x < -hx w (view volume) */
#define SGPU_XF_OC_RIGHT 0x008u   /* x > hx w */
#define SGPU_XF_OC_TOP   0x010u   /* y < -hy w (y down: above the viewport) */
#define SGPU_XF_OC_BOT   0x020u   /* y > hy w */
#define SGPU_XF_OC_GL    0x040u   /* left of the guard band (screen x < SGPU_XF_VMIN) */
#define SGPU_XF_OC_GR    0x080u   /* right of the guard band */
#define SGPU_XF_OC_GT    0x100u   /* above the guard band */
#define SGPU_XF_OC_GB    0x200u   /* below the guard band */
#define SGPU_XF_OC_W     0x400u   /* w <= 0 */
#define SGPU_XF_OC_VIEW  0x03Fu   /* the 6 planes of the view volume */
#define SGPU_XF_OC_GUARD 0x3C0u   /* the 4 planes of the guard band */

/* Object flags (struct sgpu_xf_obj.flags) */
#define SGPU_XF_O_LIGHT_V   0x0001u   /* vertex light (G_XF_LIGHT_V) */
#define SGPU_XF_O_LIGHT_F   0x0002u   /* face light (G_XF_LIGHT_F), F-pass */
#define SGPU_XF_O_CMAT      0x0004u   /* color material: cv from the record (else 255) */
#define SGPU_XF_O_TWO_SIDE  0x0008u   /* two-sided light: back color with -n */
#define SGPU_XF_O_FACE_NRM  0x0010u   /* face light: normal from the cross product (G_XF_FACE_NORMAL) */
#define SGPU_XF_O_FRONT_CW  0x0020u   /* front face is CW in window coordinates (glFrontFace(GL_CW)) */
#define SGPU_XF_O_CULL_BACK 0x0040u   /* drop back faces */
#define SGPU_XF_O_CULL_FRONT 0x0080u  /* drop front faces */

/* Order modes (struct sgpu_xf_obj.order_mode, doc/GL_PROFILE.md section 4.6) */
#define SGPU_XF_ORDER_CONST 0u   /* order = base */
#define SGPU_XF_ORDER_INDEX 1u   /* order = base + face index */
#define SGPU_XF_ORDER_DEPTH 2u   /* order = base + depth key */

/* Configuration of the unit (generics) */
struct sgpu_xf_cfg {
    unsigned coord_w;   /* G_XF_COORD_W: 25 or 32 (input coordinate bits, 16 fraction bits) */
    unsigned lights;    /* G_XF_LIGHTS: 1 .. 8 */
};

/* One directional light of the hardware model */
struct sgpu_xf_light {
    int16_t l[3];    /* direction to the light in object coordinates, Q1.14 */
    uint16_t d[3];   /* diffuse product (R, G, B), U2.14 */
};

/* Object (draw call) part of the job descriptor */
struct sgpu_xf_obj {
    int32_t m[4][4];        /* rows X, Y, Z, W; 16.16 */
    int32_t ox, oy;         /* screen offset of the viewport center, 28.4 */
    int32_t hx, hy;         /* half size of the viewport in pixels, 16.16 (outcodes only) */
    uint32_t dz0;           /* depth: D = dz0 + dzs * z / w (16.16 depth units) */
    int32_t dzs;
    uint32_t dmin, dmax;    /* clamp of D */
    uint32_t flags;         /* SGPU_XF_O_* */
    uint16_t amb[3];        /* ambient sum (R, G, B), U2.14 */
    uint16_t em[3];         /* emission (R, G, B), U2.14 */
    uint8_t alpha8;         /* alpha without SGPU_XF_O_CMAT */
    uint8_t nlights;        /* active lights (<= cfg.lights) */
    struct sgpu_xf_light light[SGPU_XF_LIGHTS_MAX];
    /* specular term (EXT block, G_XF_LIGHT_SPEC): directional lights, viewer at infinity */
    uint8_t spec_mask;      /* bit k: light k has a specular product (0: no specular term) */
    uint32_t shin;          /* exponent, 16.16 (0 .. 128) */
    struct {
        int16_t h[3];       /* half vector in object coordinates, Q1.14 */
        uint16_t s[3];      /* specular product (R, G, B), U2.14 */
    } spec[SGPU_XF_LIGHTS_MAX];
    /* positional lights (EXT2 block, G_XF_LIGHT_FULL): light k is positional, has a spot */
    uint8_t full_mask, spot_mask;
    unsigned ext2;          /* word 0 bit 9 */
    int16_t eye[3];         /* the axis to the viewer (infinite) in object coordinates, Q1.14 */
    struct {
        int32_t p[3];       /* position in object coordinates, 16.16 */
        uint32_t k[3];      /* attenuation for the object distance, Q16.16 (< 2^31) */
        int16_t s[3];       /* spot axis in object coordinates, Q1.14 */
        uint16_t cut;       /* cosine of the cut off angle, Q1.14 (0 .. 16384) */
        uint32_t sexp;      /* spot exponent, 16.16 (0 .. 128) */
        uint16_t amb[3];    /* ambient product (R, G, B), U2.14 */
    } full[SGPU_XF_LIGHTS_MAX];
    unsigned clip;          /* SGPU_XF_D2_CLIP: clip codes of invalid vertices, a far vertex is invalid (sgpu_xf_project) */
    unsigned order_mode;    /* SGPU_XF_ORDER_* */
    uint32_t order_base;    /* first order of the object */
    uint32_t order_max;     /* largest order (the scene range; for example 0xEFFF) */
    unsigned key_shift;     /* depth key: (3 * 0xFFFF - sum of the 3 depths >> 16) >> key_shift */
    /* fog (SGPU_XF_D0_FOG, EXT words 40 .. 46, G_XF_FOG): see sgpu_xf_fog_f */
    unsigned fog;           /* word 0 bit 11 */
    unsigned fog_mode;      /* word 0 bits 13:12: SGPU_XF_FOG_LINEAR, _EXP, _EXP2 (EXP and EXP2: G_XF_FOG_EXP) */
    int32_t fog_row[4];     /* eye z = row . (x, y, z, 1): 16.16, the arithmetic of a matrix row */
    uint8_t fog_c[3];       /* fog color R, G, B */
    uint32_t fog_k;         /* 17 bits */
    unsigned fog_dsh;       /* 0 .. 24 */
    unsigned fog_sh;        /* 0 .. 63 */
    int32_t fog_a;          /* GL_LINEAR only (EXP, EXP2: ignored) */
};

/* Counters (the XF_* counter registers, doc/GL_PROFILE.md section 5.5) */
struct sgpu_xf_stat {
    uint32_t vertices;      /* vertices of the V-pass */
    uint32_t ovf_in;        /* input clamps (coord_w) */
    uint32_t ovf_mat;       /* saturations of the matrix result */
    uint32_t bad_w;         /* vertices with w <= 0 */
    uint32_t bad_near;      /* vertices in front of the near plane */
    uint32_t bad_guard;     /* vertices outside the guard band */
    uint32_t far_clamp;     /* vertices behind the far plane (depth clamped) */
    uint32_t faces;         /* triangles of the F-pass */
    uint32_t culled;        /* triangles dropped by the cull rule */
    uint32_t outside;       /* triangles with all vertices outside one plane */
    uint32_t clip;          /* triangles with an invalid vertex that are not outside (CPU clip) */
    uint32_t order_ovf;     /* orders that saturated at order_max */
};

/* Homogeneous result of the matrix (S31.16 in int64, |v| <= 2^47) */
struct sgpu_xf_hc {
    int64_t x, y, z, w;
};

/* Projected vertex */
struct sgpu_xf_sv {
    int32_t x, y;     /* 28.4, or x = INT32_MIN and y = reason */
    uint32_t z;       /* 16.16 depth */
};

/* Lit color: R, G, B, A (0 .. 255, not premultiplied) */
struct sgpu_xf_rgba {
    uint8_t r, g, b, a;
};

/* Default configuration (SGPU_XF_COORD_W, SGPU_XF_LIGHTS) */
struct sgpu_xf_cfg sgpu_xf_cfg_default(void);

/* Step 1 and 2: the matrix of p (x, y, z, w in 16.16). st can be NULL. */
struct sgpu_xf_hc sgpu_xf_matrix(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[4],
                                 struct sgpu_xf_stat *st);

/* Clip code of a homogeneous point for SGPU_XF_D2_CLIP (bits 0 .. 6: NEAR, FAR, LEFT, RIGHT, TOP, BOT, W, the first
 * six as SGPU_XF_OC_*). The view planes use a power of two bound W << s in place of hx w (hy w): s rounded up for W > 0
 * and down for W <= 0, thus each bit is in the outcode of sgpu_xf_outcode too. */
#define SGPU_XF_CC_W 0x40u
uint32_t sgpu_xf_clipcode(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h);

/* x^e for the specular term: q 0 .. 65536 (Q16, clamped), e 16.16 (0 .. 128); result Q14 (0 .. 16384). e = 0: 16384;
 * q = 0: 0; q >= 65536: 16384. log2 with 64 and exp2 with 16 table intervals, linear; error < 11 / 16384. */
uint32_t sgpu_xf_pow(uint32_t q, uint32_t e);

/* The unit vector (Q16, signed) and the length (Q of the input, saturated at 2^47 - 1) of v (|v[i]| < 2^46 + 1, Q16), with
 * an approximate reciprocal square root (48 linear intervals; the fast normalization of the unit). Component error < 25
 * LSB, length error < 0.04 %. The zero vector gives 0. */
void sgpu_xf_norm_fast(const int64_t v[3], int32_t u[3], uint64_t *len);

/* Step 7 with the object position p (16.16) for positional lights (SGPU_XF_D0_EXT2, the full_mask of o); p NULL: no
 * positional lights. sgpu_xf_light is this with p = NULL. */
struct sgpu_xf_rgba;
void sgpu_xf_light_at(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[3], const int16_t n[3],
                      struct sgpu_xf_rgba cv, struct sgpu_xf_rgba *front, struct sgpu_xf_rgba *back);

/* Outcode of a homogeneous point (SGPU_XF_OC_*). The guard band bits use the screen range of step 5. */
uint32_t sgpu_xf_outcode(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h);

/* Steps 3 to 6: projection. Returns 0 (valid) or the reason SGPU_XF_BAD_*; v gets x = INT32_MIN, y = reason
 * for an invalid vertex. st can be NULL. */
unsigned sgpu_xf_project(const struct sgpu_xf_obj *o, const struct sgpu_xf_hc *h, struct sgpu_xf_sv *v,
                         struct sgpu_xf_stat *st);

/* Step 7: the light of one vertex. n: normal Q1.14, cv: the vertex color. Writes the front color to front and,
 * with SGPU_XF_O_TWO_SIDE, the back color to back (back can be NULL; without two-sided light *back = *front).
 * Without SGPU_XF_O_LIGHT_V (and without SGPU_XF_O_LIGHT_F) the color is cv. */
void sgpu_xf_light(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int16_t n[3],
                   struct sgpu_xf_rgba cv, struct sgpu_xf_rgba *front, struct sgpu_xf_rgba *back);

/* Complete V-pass for one PNC32 record (8 words): writes the OUT16 record of the front color (out[4]) and, if
 * back is not NULL, the OUT16 record with the back color (back[4]; the two banks of two-sided light). The color
 * of the record is premultiplied with sgpu_xf_premul(c, fs) (fs: the source factor of the blend mode,
 * 255 for GL_ONE; bit 8 set: bits 1:0 are the mode SGPU_XF_FS_* for the alpha of the vertex, see
 * SGPU_XF_D2_VALPHA). Returns 0 or the reason of an invalid vertex. */
unsigned sgpu_xf_vertex(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const uint32_t rec[8],
                        unsigned fs, uint32_t out[4], uint32_t back[4], struct sgpu_xf_stat *st);

/* The V-pass for one P16 record (4 words, no light): out gets x, y, z and the color 0. */
unsigned sgpu_xf_vertex_p16(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const uint32_t rec[4],
                            uint32_t out[4], struct sgpu_xf_stat *st);

/* F-pass helpers */

/* Determinant of three 28.4 vertices (y down) */
int64_t sgpu_xf_det(const int32_t v0[2], const int32_t v1[2], const int32_t v2[2]);

/* Face of a triangle: returns 1 for a front face, 0 for a back face (glFrontFace and SGPU_XF_O_FRONT_CW; det 0
 * is a back face for CCW and CW, as a = 0 in section 2.12.1 of the specification). */
int sgpu_xf_front(const struct sgpu_xf_obj *o, int64_t det);

/* Cull decision: 1 if the triangle with the determinant det is dropped (SGPU_XF_O_CULL_BACK, _FRONT). */
int sgpu_xf_cull(const struct sgpu_xf_obj *o, int64_t det);

/* Provoking vertex of triangle i (0-based) of a draw call (Table 2.10): mode 0 independent triangles (3 i + 2),
 * 1 strip (i + 2), 2 fan (i + 2). The index is the vertex number in the draw call (0-based). */
unsigned sgpu_xf_provoking(unsigned mode, unsigned i);

/* Vertex numbers of triangle i of a draw call (mode as sgpu_xf_provoking). A strip triangle with an odd i has
 * the vertices i + 1, i, i + 2 (the same orientation as the even triangles). A fan triangle has 0, i + 1, i + 2. */
void sgpu_xf_tri_vertices(unsigned mode, unsigned i, unsigned v[3]);

/* Depth key of a triangle: (3 * 0xFFFF - sum of (z_k >> 16)) >> key_shift (far: small key, drawn first) */
uint32_t sgpu_xf_depth_key(const struct sgpu_xf_obj *o, const uint32_t z[3]);

/* Order of face index face (order modes), saturated at order_max (counts order_ovf). key: the depth key. */
uint32_t sgpu_xf_order(const struct sgpu_xf_obj *o, uint32_t face, uint32_t key, struct sgpu_xf_stat *st);

/* Premultiplied color for the record and the entry: R, G, B times fs / 255 (fs 0 .. 255, the blend source
 * factor), with div255 of sgpu_list.h. Returns R 23:16, G 15:8, B 7:0. */
uint32_t sgpu_xf_premul(struct sgpu_xf_rgba c, unsigned fs);

/* Fog (G_XF_FOG GL_LINEAR, G_XF_FOG_EXP GL_EXP and GL_EXP2): the V-pass fogs the colors of both sides after the light
 * and before the premultiplication.
 *   e = the eye z of the vertex: fog_row as a fifth matrix row (the saturated input, the exact floor of the sum / 2^16,
 *       saturated to +-2^47; no counter)
 *   d = min(|e| >> fog_dsh, 2^24 - 1)                      (the distance, 24 bits)
 *   t = (d * fog_k) >> fog_sh
 *   f = clamp(fog_a - t, 0, 256)                           (LINEAR: the fog factor, 256: no fog)
 *   f = the table entry min(t, 1023), bits 8:0 or 17:9     (EXP, EXP2: sgpu_xf_fogtab.h)
 *   c = (256 fog_c + f (c - fog_c) + 128) >> 8             (R, G, B; alpha is not changed)
 * GL_EXP and GL_EXP2 (sgpu_xf_fog_exp): the table index is density |z| 128 (EXP, up to density z = 8) or
 * density |z| 256 (EXP2, up to 4): fog_dsh the smallest shift with zmax 2^16 >> fog_dsh < 2^24 (zmax = 8 or 4 /
 * density), fog_k / 2^fog_sh = 2^(fog_dsh - 16) density 128 (or 256), the largest fog_k < 2^17.
 * GL_LINEAR (sgpu_xf_fog_linear): fog_dsh the smallest shift with end 2^16 >> fog_dsh < 2^24 (a larger distance
 * saturates, and its f is 0), fog_k / 2^fog_sh = 2^(fog_dsh - 8) / (end - start), the largest fog_k < 2^17,
 * fog_a = round(256 end / (end - start)). */
int64_t sgpu_xf_fog_e(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[4]);
unsigned sgpu_xf_fog_f(const struct sgpu_xf_obj *o, int64_t e);
struct sgpu_xf_rgba sgpu_xf_fog_mix(const struct sgpu_xf_obj *o, struct sgpu_xf_rgba c, unsigned f);
/* fog_k, fog_sh, fog_a of GL_LINEAR fog from start to end (eye units): 0, or -1 if end <= start or the range does
 * not fit (the CPU path then has no fog model). Sets fog_mode SGPU_XF_FOG_LINEAR. */
int sgpu_xf_fog_linear(struct sgpu_xf_obj *o, double start, double end);
/* GL_EXP (exp2 0) or GL_EXP2 (exp2 1) with the density (eye units): fog_mode, fog_k, fog_sh, fog_dsh; 0, or -1 if the
 * density does not fit. Density 0 gives GL_LINEAR with fog_a 256 and fog_k 0 (f = 256, no fog color). */
int sgpu_xf_fog_exp(struct sgpu_xf_obj *o, double density, int exp2);

/* Face normal from three object vertices (16.16, G_XF_FACE_NORMAL): the cross product (p1 - p0) x (p2 - p0),
 * both shifted right to 30 bits (if longer), the product shifted to a bit length of exactly 30 (right or left),
 * then n = round(c * 2^14 / isqrt(c . c)).
 * A degenerate face gives (0, 0, 0). */
void sgpu_xf_face_normal(const int32_t p0[3], const int32_t p1[3], const int32_t p2[3], int16_t n[3]);

/* Triangle classification for the F-pass: returns 0 (draw), 1 (outside: all three vertices outside one plane
 * of oc), 2 (clip: a vertex is invalid). oc[k]: outcodes of the vertices; bad: bit k set if vertex k is
 * invalid. Counts outside and clip in st. */
unsigned sgpu_xf_classify(const uint32_t oc[3], unsigned bad, struct sgpu_xf_stat *st);

/* View bits (SGPU_XF_OC_LEFT, _RIGHT, _TOP, _BOT) of a valid projected vertex from its rounded screen position
 * (28.4): left if x < ox - (hx >> 12), right if x > ox + (hx >> 12), top if y < oy - (hy >> 12), bottom if
 * y > oy + (hy >> 12). The F-pass of the hardware has only the rounded vertices (OUT16); sgpuGL uses these bits
 * for the valid vertices of the software path too, thus both paths drop the same triangles. */
uint32_t sgpu_xf_outcode_sv(const struct sgpu_xf_obj *o, const struct sgpu_xf_sv *v);

/* One vertex of a CPU path: h = sgpu_xf_matrix, the result and v of sgpu_xf_project, and *oc = sgpu_xf_outcode with
 * the view bits of a valid vertex replaced by sgpu_xf_outcode_sv. The same values and counts in st, with fewer
 * 64-bit operations (the model functions stay as they are). */
unsigned sgpu_xf_cpu_vertex(const struct sgpu_xf_cfg *cfg, const struct sgpu_xf_obj *o, const int32_t p[4],
                            struct sgpu_xf_hc *h, uint32_t *oc, struct sgpu_xf_sv *v, struct sgpu_xf_stat *st);

/* Screen test of a triangle with three valid 28.4 vertices: the same result as sgpu_tri_visible() of sgpu_tri.h
 * (a copy, sgpu_xf.c does not include sgpu_tri.h). y0 gets the first line of the TRI entry (sgpu_tri_entry). */
int sgpu_xf_visible(const int32_t v[3][2], unsigned width, unsigned height, unsigned *y0);

/* ------------------------------------------------------------------------------------------------------------
 * Job model of the hardware (G_HW_XFORM, doc/GL_PROFILE.md sections 5.5 and 5.6). The hardware reads a chain of
 * object descriptors (64 words each) from memory; for each object the V-pass transforms and lights the vertex
 * records into OUT16 records (and a vertex store on the chip), and the F-pass makes the ITRI entries of the
 * triangles. sgpu_xf_job() is the bit-exact model of the unit: the memory after the job and the counters are the
 * same as the memory and the XF_* registers of the hardware.
 * ------------------------------------------------------------------------------------------------------------ */

#define SGPU_XF_DESC_WORDS 64u

/* Descriptor word 0 */
#define SGPU_XF_D0_FLAGS     0x000000FFu   /* SGPU_XF_O_* (bits 15:10 are reserved, 0) */
#define SGPU_XF_D0_EXT       0x00000100u   /* 8 the EXT block (64 words) follows the descriptor (G_XF_LIGHT_SPEC) */
#define SGPU_XF_D0_EXT2      0x00000200u   /* 9 the EXT2 block (128 words) follows at descriptor + 512 bytes (G_XF_LIGHT_FULL) */
#define SGPU_XF_D0_RASTER    0x00000400u   /* 10 raster fields in words 53, 54 (G_XF_RASTER, SGPU_CAPS3_XF_RASTER) */
#define SGPU_XF_D0_FOG       0x00000800u   /* 11 fog, EXT words 40 .. 46 (G_XF_FOG, SGPU_CAPS3_XF_FOG) */
#define SGPU_XF_D0_FOGM_SH   12             /* 13:12 fog mode (SGPU_XF_FOG_*; EXP, EXP2: G_XF_FOG_EXP, SGPU_CAPS3_XF_FOG_EXP) */
#define SGPU_XF_D0_FOGM      0x00003000u
#define SGPU_XF_D0_COPY      0x00004000u   /* 14 copy descriptor (G_XF_COPY, SGPU_CAPS3_XF_COPY), see below */
#define SGPU_XF_D0_RSV       0x00008000u
#define SGPU_XF_FOG_LINEAR   0u
#define SGPU_XF_FOG_EXP      1u
#define SGPU_XF_FOG_EXP2     2u
#define SGPU_XF_D0_OMODE_SH  16u           /* 17:16 order mode SGPU_XF_ORDER_* */
#define SGPU_XF_D0_REC_SH    18u           /* 19:18 record type SGPU_XF_REC_* */
#define SGPU_XF_D0_PRIM_SH   20u           /* 21:20 0 TRIANGLES, 1 TRIANGLE_STRIP, 2 TRIANGLE_FAN */
#define SGPU_XF_D0_IDX_SH    22u           /* 23:22 index type SGPU_XF_IDX_* */
#define SGPU_XF_D0_NL_SH     24u           /* 27:24 number of lights */
#define SGPU_XF_D0_KEY_SH    28u           /* 31:28 depth key shift */
#define SGPU_XF_REC_PNC32    0u
#define SGPU_XF_REC_P16      1u
#define SGPU_XF_IDX_NONE     0u            /* glDrawArrays: index n = word 58 + n */
#define SGPU_XF_IDX_U8       1u
#define SGPU_XF_IDX_U16      2u
#define SGPU_XF_IDX_FACE     3u            /* face records (16 bytes, TRIANGLES only): w0 i0 (15:0), i1 (31:16);
                                            * w1 i2 (15:0), nz (31:16); w2 nx (15:0), ny (31:16) (Q1.14);
                                            * w3 face color RGBA8888, not premultiplied */
/* Copy descriptor (SGPU_XF_D0_COPY): the unit copies word 59 units of 16 bytes from word 56 (64-byte aligned) to its output
 * list, in front of the units of the next descriptor. It takes no vertices and makes no triangles: the counters of the V-pass
 * and of the F-pass stay. Only the words 0, 56, 59 and 62 have an effect; the others must pass the checks of a descriptor
 * (0 is correct). A unit without room (n_units + 2 > XF_OUT_LEN) counts in XF_LOST. The copied units count in XF_UNITS. The
 * unit does not look at their content. DERR_OPT without the option in the bitstream (CAPS3 bit 27), DERR_SIZE with 2^28
 * units or more. */
/* Descriptor word 2 */
#define SGPU_XF_D2_ALPHA     0x000000FFu   /* 7:0 alpha of the object */
#define SGPU_XF_D2_FS_SH     8u            /* 9:8 source factor fs SGPU_XF_FS_* */
#define SGPU_XF_D2_A_SH      10u           /* 11:10 A of the entries SGPU_XF_A_* */
#define SGPU_XF_D2_EF_SH     12u           /* 14:12 entry flags SGPU_XF_E_* */
#define SGPU_XF_D2_BANK_SH   15u           /* 17:15 bank of the OUT16 records */
#define SGPU_XF_D2_CLIP      0x00040000u   /* 18 clip behavior: 1 write to the clip list (G_XF_CLIPLIST) */
#define SGPU_XF_D2_VALPHA    0x00080000u   /* 19 alpha of the vertex in place of 7:0 (G_XF_VALPHA), see below */
#define SGPU_XF_D2_ZFUNC_SH  20u           /* 22:20 depth function SGPU_ZF_* of the entries (G_ZFUNC) */
#define SGPU_XF_D2_RSV       0xFF800000u
/* Depth function not 0: DERR_OPT without the option in the bitstream (CAPS2 bit 22), DERR_COMB without SGPU_XF_E_Z. 7 is
 * reserved: the unit copies it to the entries (there as LESS). */
/* SGPU_XF_D2_VALPHA: the alpha va of each vertex replaces the alpha of the object. va is the alpha of the record (word
 * 5, 31:24); with LIGHT_V and without CMAT it is alpha8. V-pass: fs = sgpu_xf_fs(fs_mode, va), and word 3 bits 31:24 of
 * both OUT16 records are va, also for a vertex that is not valid (0 without the flag; the expansion does not read
 * them). F-pass: A = sgpu_xf_a(a_mode, va of the third vertex of the triangle). DERR_OPT without the option in the
 * bitstream (CAPS2 bit 21); DERR_COMB with P16 records or face records. */
/* Alpha test of the F-pass (word 63, G_XF_ALPHA_TEST): a triangle that fails the test with the alpha of its third vertex
 * (va of SGPU_XF_D2_VALPHA, else the alpha of the object) is dropped without a counter, after the cull test and before
 * the order. The functions are in the order of the GL enums (GL_NEVER + n). DERR_OPT without the option in the
 * bitstream (CAPS2 bit 29); bits 19:16 are reserved, 0. */
#define SGPU_XF_D63_AT_EN    0x80000000u
#define SGPU_XF_D63_AF_SH    28u
#define SGPU_XF_D63_AREF_SH  20u
#define SGPU_XF_D63_RSV      0x000F0000u
#define SGPU_XF_AF_NEVER     0u
#define SGPU_XF_AF_LESS      1u
#define SGPU_XF_AF_EQUAL     2u
#define SGPU_XF_AF_LEQUAL    3u
#define SGPU_XF_AF_GREATER   4u
#define SGPU_XF_AF_NOTEQUAL  5u
#define SGPU_XF_AF_GEQUAL    6u
#define SGPU_XF_AF_ALWAYS    7u
#define SGPU_XF_FS_ZERO      0u
#define SGPU_XF_FS_ONE       1u            /* fs = 255 */
#define SGPU_XF_FS_A         2u            /* fs = alpha */
#define SGPU_XF_FS_INV_A     3u            /* fs = 255 - alpha */
#define SGPU_XF_A_255        0u
#define SGPU_XF_A_0          1u
#define SGPU_XF_A_A          2u
#define SGPU_XF_A_INV_A      3u
#define SGPU_XF_E_Z          0x1u          /* SGPU_F_Z of the entries */
#define SGPU_XF_E_ZW         0x2u          /* SGPU_F_ZW (only with SGPU_XF_E_Z) */
#define SGPU_XF_E_G          0x4u          /* smooth shading: SGPU_F_G if the three colors are not equal */

/* Configuration of a bitstream (the generics of sgpu_core, register CAPS2) */
struct sgpu_xf_hw {
    unsigned coord_w;      /* G_XF_COORD_W: 25 or 32 */
    unsigned lights;       /* G_XF_LIGHTS: 1 .. 8 */
    unsigned light_v;      /* G_XF_LIGHT_V */
    unsigned light_f;      /* G_XF_LIGHT_F */
    unsigned two_side;     /* G_XF_TWO_SIDE: two banks for two-sided vertex light */
    unsigned face_normal;  /* G_XF_FACE_NORMAL (not in the RTL yet: 0) */
    unsigned cliplist;     /* G_XF_CLIPLIST (not in the RTL yet: 0) */
    unsigned vstore_log2;  /* G_XF_VSTORE: the vertex store has 2^vstore_log2 records (the largest object) */
    unsigned muls, lmuls;  /* G_XF_MULS (1, 3, 12 matrix products in a clock), G_XF_LMULS (1, 3 light products):
                            * only the speed */
    unsigned valpha;       /* G_XF_VALPHA: the alpha of the vertex (SGPU_XF_D2_VALPHA) */
    unsigned zfunc;        /* G_ZFUNC: depth functions (an option of the fill unit too) */
    unsigned alpha_test;   /* G_XF_ALPHA_TEST: the F-pass drops triangles with the alpha test (word 63) */
    unsigned clipx;        /* G_XF_CLIPX: clip codes (SGPU_XF_D2_CLIP needs clipx and cliplist) */
    unsigned light_spec;   /* G_XF_LIGHT_SPEC: the specular term (EXT block) */
    unsigned light_full;   /* G_XF_LIGHT_FULL: positional and spot lights (EXT2 block; needs light_spec) */
    unsigned raster;       /* G_XF_RASTER: raster fields of the entries (SGPU_XF_D0_RASTER; CAPS3, not CAPS2) */
    unsigned fog;          /* G_XF_FOG: fog of the V-pass (SGPU_XF_D0_FOG; CAPS3, not CAPS2; needs light_spec) */
    unsigned fog_exp;      /* G_XF_FOG_EXP: the fog modes EXP and EXP2 by the fog table (CAPS3; needs fog) */
    unsigned pofs;         /* G_POLY_OFFSET with G_XF_RASTER: word 55 the polygon offset field (CAPS3 bit 23) */
    unsigned copy;         /* G_XF_COPY: copy descriptors (CAPS3 bit 27) */
};

/* SGPU_XF_D0_RASTER (G_XF_RASTER): the F-pass writes each ITRI with SGPU_F_R and its raster unit (sgpu_list.h,
 * sgpu_itri_runit): word 0 = 0xFF000000 | word 53 (bits 23:0), word 1 = word 54, word 2 = word 55, word 3 = 0. The
 * words 53 .. 55 (light 7) then hold: 53 bits 23:0 the raster field of unit 1 word 0 of the TRAP (logic, factor code,
 * stencil; bit 12 texture must be 0), 54 the word 3 of unit 0 of a TRI (22:0 scissor, 26:23 protected bytes), 55 bits
 * 23:0 the polygon offset field of the Z unit (sgpu_pofs_field; DERR_OPT without hw.pofs, SGPU_CAPS3_XF_POFS); the
 * other bits are 0 (reserved), and nlights <= 7. A triangle then needs 2 units of the output (lost if units + 3 >
 * out_len). */
#define SGPU_XF_R_POFS  0x00FFFFFFu
#define SGPU_XF_R_CONT  0x00FFEFFFu
#define SGPU_XF_R_WORD  0x07FFFFFFu

/* CAPS2 (0x0BC) of a configuration, and back: 7:0 coord_w, 11:8 lights, 12 light_v, 13 light_f, 15 cliplist,
 * 14 light_spec, 16 two_side, 17 face_normal, 19:18 muls (0: 1, 1: 3, 2: 12), 20 lmuls (0: 1, 1: 3), 21 valpha,
 * 22 zfunc, 23 clipx, 28 light_full, 27:24 vstore_log2, 29 alpha_test */
uint32_t sgpu_xf_caps2(const struct sgpu_xf_hw *hw);
void sgpu_xf_hw_from_caps2(uint32_t caps2, struct sgpu_xf_hw *hw);

/* One object descriptor in its fields */
struct sgpu_xf_desc {
    struct sgpu_xf_obj o;   /* m, ox, oy, hx, hy, dz0, dzs, dmin, dmax, flags, amb, em, nlights, light,
                             * order_mode, order_base, order_max, key_shift (alpha8 = alpha) */
    unsigned rec_type;      /* SGPU_XF_REC_* */
    unsigned prim;          /* 0 TRIANGLES, 1 TRIANGLE_STRIP, 2 TRIANGLE_FAN */
    unsigned idx_type;      /* SGPU_XF_IDX_* */
    unsigned alpha;         /* 0 .. 255 */
    unsigned fs_mode;       /* SGPU_XF_FS_* */
    unsigned a_mode;        /* SGPU_XF_A_* */
    unsigned eflags;        /* SGPU_XF_E_* */
    unsigned bank;          /* 0 .. 7 */
    unsigned clip;          /* word 2 bit 18 */
    unsigned valpha;        /* word 2 bit 19 */
    unsigned zfunc;         /* word 2 bits 22:20 */
    unsigned scr_w, scr_h;  /* word 3: the screen of the visibility test */
    uint32_t color;         /* word 31: color of P16 records, RGBA8888 not premultiplied */
    uint32_t vaddr;         /* word 56: address of the vertex records (64-byte aligned) */
    uint32_t nrec;          /* word 57: number of vertex records */
    uint32_t iaddr;         /* word 58: address of the index stream, or the first vertex (SGPU_XF_IDX_NONE) */
    uint32_t nidx;          /* word 59: number of indices (vertices, faces) */
    uint32_t rebase;        /* word 60 15:0: bank index of OUT16 record 0 */
    uint32_t oaddr;         /* word 61: address of the OUT16 records (16-byte aligned) */
    uint32_t next;          /* word 62: next descriptor (64-byte aligned, 0: the last) */
    uint32_t bias;          /* word 63 15:0: record = index - bias */
    unsigned ext;           /* word 0 bit 8 */
    unsigned atest;         /* word 63 31: alpha test; 30:28 the function (SGPU_XF_AF_*), 27:20 the reference */
    unsigned afunc, aref;
    unsigned raster;        /* word 0 bit 10: SGPU_XF_D0_RASTER */
    uint32_t rcont, rword;  /* words 53, 54 with raster */
    uint32_t rpofs;         /* word 55 with raster: the polygon offset field (hw.pofs) */
    unsigned copy;          /* word 0 bit 14: SGPU_XF_D0_COPY */
};

void sgpu_xf_desc_pack(const struct sgpu_xf_desc *d, uint32_t w[SGPU_XF_DESC_WORDS]);
/* the same with the object fields from o in place of d->o (no copy of o for each draw call) */
void sgpu_xf_desc_pack_o(const struct sgpu_xf_obj *o, const struct sgpu_xf_desc *d, uint32_t w[SGPU_XF_DESC_WORDS]);
/* Returns 0, or a mask of the errors (SGPU_XF_DERR_*): the hardware then skips the object (XF_ERR). */
unsigned sgpu_xf_desc_unpack(const uint32_t w[SGPU_XF_DESC_WORDS], const struct sgpu_xf_hw *hw,
                             struct sgpu_xf_desc *d);
/* The EXT block (64 words after the descriptor; only with SGPU_XF_D0_EXT): w0 7:0 spec_mask (31:8 reserved, 0), w1 shin
 * (0 .. 128 in 16.16), for light k: w8 + 3k hx, hy; w9 + 3k hz, sR; w10 + 3k sG, sB (low, high half). With
 * SGPU_XF_D0_FOG: w40 .. 43 fog_row, w44 the fog color (R 7:0, G 15:8, B 23:16), w45 fog_k (16:0), fog_dsh (21:17,
 * 0 .. 24) and fog_sh (29:24), w46 fog_a; the other bits are reserved. All other words are reserved, 0; a light word of k >= nlights is 0 too.
 * SGPU_XF_D0_FOG: DERR_OPT without G_XF_FOG, DERR_COMB without SGPU_XF_D0_EXT, with P16 records or with
 * SGPU_XF_O_LIGHT_F. With fog the EXT block does not need SGPU_XF_O_LIGHT_V. The unit checks the descriptor first and reads the block only
 * if the descriptor has no error. ext_unpack: the error mask SGPU_XF_DERR_*. */
void sgpu_xf_ext_pack(const struct sgpu_xf_obj *o, uint32_t w[SGPU_XF_DESC_WORDS]);
unsigned sgpu_xf_ext_unpack(const uint32_t w[SGPU_XF_DESC_WORDS], struct sgpu_xf_obj *o);
/* The EXT2 block (128 words at the descriptor + 512 bytes; only with SGPU_XF_D0_EXT2): 16 words for each light k, w0..2 p,
 * w3..5 k, w6 sx, sy, w7 sz, cut, w8 sexp, w9 bit 0 positional, bit 1 spot, w10 amb R, G, w11 amb B; the others are 0. A
 * light that is not positional, or k >= nlights: all words 0. EXT w32 ex, ey, w33 ez: the viewer axis (0 without EXT2). */
#define SGPU_XF_EXT2_WORDS 128u
void sgpu_xf_ext2_pack(const struct sgpu_xf_obj *o, uint32_t w[SGPU_XF_EXT2_WORDS]);
unsigned sgpu_xf_ext2_unpack(const uint32_t w[SGPU_XF_EXT2_WORDS], struct sgpu_xf_obj *o);
#define SGPU_XF_DERR_RSV    0x01u   /* a reserved field is not 0 (also order mode 3, record type 2, 3, primitive 3) */
#define SGPU_XF_DERR_OPT    0x02u   /* an option that the bitstream does not have, nlights > lights */
#define SGPU_XF_DERR_COMB   0x04u   /* P16 with vertex light or vertex alpha; face records with vertex alpha; a depth function without E_Z; face light without face records; face records not
                                     * TRIANGLES; two-sided without vertex light and face light */
#define SGPU_XF_DERR_SIZE   0x08u   /* more records than the vertex store, or 2^28 or more face records */
#define SGPU_XF_DERR_ALIGN  0x10u   /* u16 indices at an odd address, face records not 16-byte aligned */

/* Counters of a job (the XF_* registers) */
struct sgpu_xf_jstat {
    struct sgpu_xf_stat s;  /* 0x220 .. 0x24C */
    uint32_t units;         /* XF_UNITS: ITRI units written (without END) */
    uint32_t err;           /* XF_ERR: objects with a descriptor error */
    uint32_t idx_bad;       /* XF_IDX_BAD: triangles with an index outside the records (or an ITRI index > 65534) */
    uint32_t lost;          /* XF_LOST: entries that did not fit into XF_OUT_LEN */
    uint32_t objects;       /* XF_OBJECTS: descriptors read */
    uint32_t clips;         /* XF_CLIP_UNITS: clip cases (SGPU_XF_D2_CLIP), also those that did not fit the clip list */
};

/* Memory of the job model: bytes p[0 .. size-1] at the bus address base. Reads outside give 0, writes outside
 * have no effect (and count in bad). */
struct sgpu_xf_mem {
    uint8_t *p;
    uint32_t base, size;
    uint32_t bad;
};

/* The job: the descriptor chain from address job (64-byte aligned), the output list at out (16-byte aligned,
 * at most out_len units with the END unit). For each object: V-pass (OUT16 records at word 61; with two-sided
 * vertex light the back colors at word 61 + 16 nrec), F-pass (ITRI units, in the order of the triangles), then
 * the next descriptor. At the end one END unit after the ITRI units (if out_len > units). A descriptor with an
 * error is skipped (no V-pass, no F-pass), the chain continues. At most 65536 descriptors (a guard against a
 * loop, as the hardware). work: sgpu_xf_job_work_words(hw) words (the vertex store of the model). Returns the
 * ITRI units. */
size_t sgpu_xf_job_work_words(const struct sgpu_xf_hw *hw);
uint32_t sgpu_xf_job(const struct sgpu_xf_hw *hw, struct sgpu_xf_mem *m, uint32_t job, uint32_t out,
                     uint32_t out_len, uint32_t *work, struct sgpu_xf_jstat *st);

/* The same with the clip list (G_XF_CLIPLIST): a triangle of an object with SGPU_XF_D2_CLIP that has an invalid vertex
 * and is not outside writes a record of 16 bytes to clipl + 16 n (n < clip_len): the number of ITRI units before it, the
 * address of the descriptor, the triangle number t, 0. Records after clip_len only count (clips). The triangles of other
 * objects with an invalid vertex are dropped (counter clip) as before. With clips = 0 the result is that of
 * sgpu_xf_job. */
uint32_t sgpu_xf_job_clip(const struct sgpu_xf_hw *hw, struct sgpu_xf_mem *m, uint32_t job, uint32_t out,
                          uint32_t out_len, uint32_t clipl, uint32_t clip_len, uint32_t *work,
                          struct sgpu_xf_jstat *st);

/* The V-pass of one object into arrays (no memory): rec points to the records (8 words for PNC32, 4 for P16).
 * out gets nrec OUT16 records (4 words each) and, with two-sided vertex light, back gets the back records (else
 * back can be NULL). */
void sgpu_xf_vpass_obj(const struct sgpu_xf_hw *hw, const struct sgpu_xf_desc *d, const uint32_t *rec,
                       uint32_t *out, uint32_t *back, struct sgpu_xf_stat *st);

/* Alpha test of the F-pass: 1 if a (0 .. 255) passes func (SGPU_XF_AF_*) with the reference ref (0 .. 255) */
int sgpu_xf_alpha_test(unsigned func, unsigned a, unsigned ref);

/* The F-pass of triangle t of an object: r[3] the records of the vertices (index - bias), the OUT16 records
 * front[r] and back[r] (back: NULL without two-sided vertex light), face: the face record (4 words) with
 * SGPU_XF_IDX_FACE, else NULL. Returns 1 and the ITRI unit in it[4], or 0 (no entry). Counts clip, outside
 * (also a triangle without a pixel center on the screen), culled and order_ovf (not faces, not idx_bad). */
int sgpu_xf_face(const struct sgpu_xf_hw *hw, const struct sgpu_xf_desc *d, const uint32_t *front,
                 const uint32_t *back, const uint32_t r[3], const uint32_t *face, unsigned t, uint32_t it[4],
                 struct sgpu_xf_stat *st);

/* The source factor fs (0 .. 255) and the A of the entries of a descriptor */
unsigned sgpu_xf_fs(unsigned fs_mode, unsigned alpha);
unsigned sgpu_xf_a(unsigned a_mode, unsigned alpha);

/* Exact helpers (also used by the CPU clip of sgpuGL) */

/* floor(sqrt(v)) */
uint64_t sgpu_xf_udiv64(uint64_t p, uint64_t d, uint64_t *r);   /* p, d < 2^63, exact floor and remainder */
uint32_t sgpu_xf_isqrt64(uint64_t v);
uint32_t sgpu_xf_isqrt64_ref(uint64_t v);   /* bit by bit, for the tests */

/* round(a * b / c) with a 128-bit product (round half away from zero), c != 0. Saturates to int64. */
int64_t sgpu_xf_muldiv(int64_t a, int64_t b, int64_t c);

#endif /* SGPU_XF_H */
