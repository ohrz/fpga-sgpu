/* -----------------------------------------------------------------------------
 * File       : gl_internal.h
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Internal state of sgpuGL (one context). Fixed-point values
 *              are GLfixed (16.16) unless noted. Matrices are column major
 *              as in GL: m[c * 4 + r].
 * -------------------------------------------------------------------------- */
#ifndef SGPUGL_INTERNAL_H
#define SGPUGL_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "sgpugl.h"
#include "sgpu_list.h"
#include "sgpu_xf.h"
#include "gl_backend.h"

#define SGL_MV_DEPTH   32
#define SGL_PROJ_DEPTH 2
#define SGL_TEX_DEPTH  2
#define SGL_LIGHTS     8
#define SGL_MAX_BUFFERS 4096
#define SGL_ORDER_MAX  0xEFFFu     /* orders of the scene; 0xF000 and up: the overlay of the demos */
#define SGL_SCREEN_MAX 8191

/* enable bits (struct sgl_ctx.en) */
enum {
    SGL_E_CULL = 1u << 0, SGL_E_DEPTH = 1u << 1, SGL_E_BLEND = 1u << 2, SGL_E_LIGHTING = 1u << 3,
    SGL_E_NORMALIZE = 1u << 4, SGL_E_RESCALE = 1u << 5, SGL_E_CMAT = 1u << 6, SGL_E_SCISSOR = 1u << 7,
    SGL_E_ALPHA_TEST = 1u << 8, SGL_E_TEX2D = 1u << 9, SGL_E_FOG = 1u << 10, SGL_E_DITHER = 1u << 11,
    SGL_E_STENCIL = 1u << 12, SGL_E_COLOR_LOGIC = 1u << 13, SGL_E_POLY_OFFSET = 1u << 14,
    SGL_E_MULTISAMPLE = 1u << 15, SGL_E_SAMPLE_A2C = 1u << 16, SGL_E_SAMPLE_A1 = 1u << 17,
    SGL_E_SAMPLE_COV = 1u << 18, SGL_E_POINT_SMOOTH = 1u << 19, SGL_E_LINE_SMOOTH = 1u << 20,
    SGL_E_CLIP0 = 1u << 21, SGL_E_LIGHT0 = 1u << 22 /* .. LIGHT7: bits 22 .. 29 */
};

/* client array */
struct sgl_array {
    GLint size;
    GLenum type;
    GLsizei stride;
    const void *ptr;      /* pointer, or offset in the buffer */
    GLuint buffer;        /* buffer object (0: client memory) */
    GLboolean enabled;
};

struct sgl_buffer {
    int used;
    void *data;
    GLsizeiptr size;
    GLenum usage;
    uint32_t version;     /* changes with each change of the data (sgl_xf record cache) */
};

struct sgl_light {
    GLfixed amb[4], dif[4], spec[4];
    GLfixed pos[4];       /* eye coordinates */
    GLfixed sdir[3];      /* eye coordinates */
    GLfixed sexp, scut;
    GLfixed k0, k1, k2;
};

struct sgl_material {
    GLfixed amb[4], dif[4], spec[4], em[4];
    GLfixed shin;
};

/* vertex of a draw call after the V-pass (sgpu_xf) */
struct sgl_vtx {
    struct sgpu_xf_hc h;      /* homogeneous (folded) */
    struct sgpu_xf_sv s;      /* projected */
    uint32_t oc;              /* outcode */
    unsigned bad;             /* 0 or SGPU_XF_BAD_* */
    unsigned i;               /* index of the vertex in the arrays */
    unsigned lit;             /* sides with a valid color (bit 0 front, bit 1 back): computed when a visible triangle uses it */
    int ud_ok;                /* ud is valid */
    int in_ok, in;            /* in: inside the planes of the center line clip (stroke_inside), valid with in_ok */
    double ud;                /* the distance to the user clip plane (vdist) */
    struct sgpu_xf_rgba c[2]; /* front and back color */
};

/* a texture object (D3, G_TEXTURE): the one-bit image of level 0 (alpha >= 128) */
struct sgl_tex {
    unsigned w, h;            /* 0: no image */
    int ok;                   /* the image fits the one-bit texture of the hardware */
    int white;                /* LUMINANCE_ALPHA or RGBA: the covered texels are white (GL_REPLACE: white) */
    int binary;               /* all alpha values are 0 or 255 (else the threshold is an approximation) */
    int a4exact;              /* all alpha values are multiples of 17 (exact with G_TEX_A4) */
    GLenum wrap_s, wrap_t;
    uint32_t gen;             /* changes with each image */
    uint8_t *bits;            /* w * h, the coverage 0 .. 15 (alpha * 15 / 255, rounded) */
};

struct sgl_ctx {
    GLenum error;
    GLboolean strict;
    /* matrices */
    GLenum mmode;
    GLfixed mv[SGL_MV_DEPTH][16], proj[SGL_PROJ_DEPTH][16], tex[SGL_TEX_DEPTH][16];
    int mv_top, proj_top, tex_top;
    /* viewport, depth range, scissor */
    GLint vp[4];
    GLfixed dnear, dfar;
    GLint sc[4];
    /* state */
    uint32_t en;
    GLenum cull_face, front_face, shade, depth_func, blend_src, blend_dst, alpha_func;
    GLenum logic_op, stencil_func, stencil_fail, stencil_zfail, stencil_zpass;
    GLint stencil_ref;
    GLuint stencil_value_mask, stencil_write_mask;
    GLfixed alpha_ref;
    GLboolean depth_mask, cmask[4];
    GLfixed clear_color[4], clear_depth;
    GLint clear_stencil;
    GLfixed poly_factor, poly_units, line_width, point_size;
    /* point parameters (ES 1.1 section 3.3): POINT_SIZE_MIN, _MAX, FADE_THRESHOLD_SIZE, DISTANCE_ATTENUATION a, b, c;
     * point_att_on: a, b, c differ from (1, 0, 0) (then the size of each point depends on its eye distance) */
    GLfixed point_min, point_max, point_fade, point_att[3];
    int point_att_on;
    GLenum hint_persp, hint_point, hint_line, hint_fog, hint_mipmap;
    GLenum fog_mode;
    GLfixed fog_density, fog_start, fog_end, fog_color[4];
    struct {                  /* the parameters of the last sgpu_xf_fog_linear or _exp of fog_setup and its result */
        int valid, ret;
        GLenum mode;
        GLfixed density, start, end;
    } fog_memo;
    GLfixed clip0[4];
    GLfixed cur_color[4], cur_normal[3], cur_tex[2][4];
    struct sgl_light light[SGL_LIGHTS];
    /* what sgl_light_full computes from the light alone (the same for all vertices), for the light it was made from */
    struct {
        GLfixed pos[4], sdir[3], scut;
        int valid;
        int64_t L[3], H[3];   /* directional light: unit direction, unit half vector (L + (0, 0, 1)); else L: the position */
        int64_t sd[3], cut;   /* spot: unit direction, cos of the cut off (Q2.14 as used below) */
    } lcache[SGL_LIGHTS];
    /* sgl_light_prepare: the enabled lights and the products that do not depend on the vertex */
    struct {
        unsigned n;
        uint8_t k[SGL_LIGHTS], spec[SGL_LIGHTS];
        int64_t am[SGL_LIGHTS][3], df[SGL_LIGHTS][3], sp[SGL_LIGHTS][3];   /* ambient, diffuse (without color material), specular */
    } lfull;
    /* the object space light vectors of the hardware model (gl_light.c): they change only with the upper 3 x 3 of
     * the modelview, the normal rescale and the light positions, not with a translation */
    struct {
        int valid, ok;                    /* ok: similarity and all vectors in range */
        unsigned mask, p;
        GLfixed m[9], pos[SGL_LIGHTS][3];
        int16_t l[SGL_LIGHTS][3];         /* by light number */
        int16_t h[SGL_LIGHTS][3];         /* the half vectors (viewer at infinity) */
        /* the unit direction in eye space of each light, for the position it was computed from (the same for all
         * matrices) */
        GLfixed le_pos[SGL_LIGHTS][3];
        int64_t le[SGL_LIGHTS][3], he[SGL_LIGHTS][3];
        uint8_t le_ok[SGL_LIGHTS];
    } ldir;
    struct sgl_material mat;
    GLfixed lm_amb[4];
    GLboolean two_side;
    GLenum active_tex, client_tex;
    GLuint tex_bound;
    /* arrays and buffers */
    struct sgl_array va, na, ca, ta[2], pa;
    GLuint array_buffer, element_buffer;
    struct sgl_buffer buf[SGL_MAX_BUFFERS];
    /* the smallest and largest index of draw calls from an element buffer (gl_draw.c), kept while its version is equal */
    struct sgl_range {
        uint32_t buffer, version, count, type;
        uintptr_t offset;
        unsigned lo, hi;
        /* the box of the positions (16.16) for the vertex array below, from the last use of the unit (box: 1 valid) */
        int box;
        GLuint vbuf;
        uint32_t vversion;
        GLint vsize, vstride;
        GLenum vtype;
        const void *vptr;
        int32_t blo[3], bhi[3];
    } range[256];
    uint32_t buf_version;   /* the last version given to a buffer */
    GLint pack_align, unpack_align;
    /* sgpuGL */
    GLenum order_hint;
    uint32_t front_run;     /* number of the run of opaque draw calls (sgl_xf_call.run), 0: none is open */
    uint32_t front_last;    /* the last number used in this frame */
    /* derived state of the draw calls (valid while dirty == 0): SGL_D_COLOR only the current color under color material
     * (sgl_update: only what depends on it), any other bit all of it */
    int dirty;
    struct sgpu_xf_cfg xcfg;
    struct sgpu_xf_obj xo;
    int light_late;           /* the light vectors of xo are not up to date (sgl_light_now) */
    int light_hw;             /* the light state fits the hardware model (sgpu_xf_light) */
    int light_norm;           /* normalize the object normals for the hardware model */
    GLfixed mvp_a[9];         /* upper 3 x 3 of the modelview (column major) */
    int64_t nmat[9];          /* normal matrix (inverse transpose of mvp_a), 16.16 in int64 */
    int nmat_ok;
    int view_clip;            /* the draw rectangle (viewport, scissor) is smaller than the screen */
    int32_t rect[4];          /* draw rectangle x0, y0, x1, y1 (pixels, screen y down) */
    /* frame */
    struct sgl_backend *be;
    unsigned W, H;
    uint32_t caps;
    int overlay;              /* EGL configuration with alpha 8 */
    int egl_config_id;        /* EGL_CONFIG_ID of the configuration of eglCreateContext */
    struct sgpu_entry *list;  /* unsorted entries of the frame */
    size_t units, cap_units;
    uint32_t order;           /* next order */
    int cleared;
    struct sgpu_frame_stats st, last;
    struct sgpu_xf_stat xst;
    double t_frame0;
    int list_full;
    /* G_HW_XFORM (gl_backend_hw.c) */
    int light_spec_hw;        /* the unit has the specular term (G_XF_LIGHT_SPEC) */
    int light_full_hw;        /* ... positional and spot lights (G_XF_LIGHT_FULL) */
    int xf_on;                /* the draw calls go to the transform and light unit if they fit */
    int xf_compare;           /* also the software path (SGPU_XF_COMPARE): the back end compares the lists */
    uint32_t caps2;           /* CAPS2 of the back end */
    int zfunc;                /* depth functions in the hardware (G_ZFUNC) */
    int color_mask;           /* TRAP byte protection (G_COLOR_MASK) */
    int logic_hw;
    int scissor_hw, stencil_hw;
    unsigned stencil_bits;    /* 1, or G_STENCIL_BITS (CAPS3 15:12): the state table of the frame below */
    uint32_t stab[32];        /* n-bit stencil: 16 states of two words (sgpu_list.h), nstab used */
    unsigned nstab;
    int blend_hw;           /* CAPS3 G_BLEND_FULL: all GL blend factors */
    int raster_hw;          /* CAPS3 SGPU_CAPS3_RASTER: raster fields in TRI entries (the setup) */
    int pack_hw;            /* CAPS3 SGPU_CAPS3_PACK_TRI: packed triangles (PTRI) in the list of the CPU */
    int xf_raster;          /* CAPS3 SGPU_CAPS3_XF_RASTER: raster fields of the transform unit */
    int xf_fog;             /* CAPS3 SGPU_CAPS3_XF_FOG (and G_XF_LIGHT_SPEC): fog of the transform unit */
    int xf_fog_exp;         /* CAPS3 SGPU_CAPS3_XF_FOG_EXP (and xf_fog): GL_EXP and GL_EXP2 fog of the unit */
    int pofs_hw;            /* CAPS3 SGPU_CAPS3_POFS (and the TRI Z setup): polygon offset of the setup */
    int xf_pofs;            /* CAPS3 SGPU_CAPS3_XF_POFS (and xf_raster, pofs_hw): the offset field of the unit */
    /* D3, CAPS3 G_TEXTURE: one texture of 2^tex_wbits x 2^tex_hbits texels for each frame */
    int tex_hw;
    int tex_a4;               /* G_TEX_A4: 4 bits per texel, modulated alpha with blend factors */
    int pat_hw;               /* D2, CAPS3 G_PATTERN */
    unsigned pat_mode;        /* sgpuPatternSGPU (0: off) */
    unsigned tex_wbits, tex_hbits;
    struct sgl_tex *texs;     /* indexed by name */
    unsigned ntex;
    GLenum tex_env;           /* GL_TEXTURE_ENV_MODE */
    GLuint frame_tex;         /* the texture of the frame (frame_tex_gen), valid if frame_tex_set */
    uint32_t frame_tex_gen;
    int frame_tex_set;
    GLuint hw_tex;            /* the texture in the hardware (after the last upload) */
    uint32_t hw_tex_gen;
    int hw_tex_set;
    uint32_t *tex_words;      /* the staged hardware image (2^(wbits + hbits - 5) words) */
    struct sgl_sincos_memo {  /* sgl_sincos of the last angles of glRotate (gl_matrix.c) */
        GLfixed deg;
        int32_t s, c;
        int ok;
    } *sincos_memo;           /* 2 ways in each set, the last used first */
#define SGL_SINCOS_MEMO 4096u
    struct {                  /* the unit axis of the last glRotate (gl_matrix.c) */
        int ok;
        GLfixed x, y, z;
        int64_t u[3];
    } rot_axis;
    int stencil_unsupported;
    struct sgl_xf_frame *xf;  /* the job of the frame */
};

extern struct sgl_ctx *sgl_cur;

#define SGL_D_COLOR 2
#define SGL_D_MV 4      /* only the modelview changed (sgl_update: the view and the light vectors) */

/* error: sets the first error (glGetError) */
void sgl_error(struct sgl_ctx *c, GLenum e);

/* fixed-point math (gl_matrix.c) */
GLfixed sgl_mul(GLfixed a, GLfixed b);                   /* round(a b / 2^16), saturated */
GLfixed sgl_div(GLfixed a, GLfixed b);                   /* round(a 2^16 / b), saturated; b = 0 gives 0 */
void sgl_sincos(GLfixed deg, int32_t *s30, int32_t *c30); /* sin and cos of an angle in degrees, Q2.30 */
void sgl_mat_mul(GLfixed r[16], const GLfixed a[16], const GLfixed b[16]);
void sgl_mat_identity(GLfixed m[16]);
GLfixed *sgl_cur_matrix(struct sgl_ctx *c);
void sgl_xform4(const GLfixed m[16], const GLfixed v[4], GLfixed out[4]);
unsigned sgl_to8(GLfixed c);                             /* clamp to [0, 1], round(255 c) */
void sgl_normalize3(GLfixed v[3]);

/* derived state (gl_draw.c) */
void sgl_update(struct sgl_ctx *c);

/* light (gl_light.c) */
int sgl_light_setup(struct sgl_ctx *c);                  /* sets xo light fields, returns light_hw */
int sgl_light_mv(struct sgl_ctx *c);                     /* after a modelview change only: 0 needs sgl_light_setup */
void sgl_light_full(struct sgl_ctx *c, const GLfixed pos[4], const GLfixed nrm[3], const GLfixed col[4],
                    struct sgpu_xf_rgba out[2], unsigned sides);   /* sides: bit 0 front, bit 1 back */
void sgl_light_prepare(struct sgl_ctx *c);               /* before it, for the light state of a draw call */

/* frame (gl_draw.c) */
void sgl_frame_begin(struct sgl_ctx *c);
/* textures (gl_state.c, gl_draw.c): the object of a name (create: allocate), free all, and the hardware image of the
 * texture of the frame into c->tex_words (NULL if the frame has none) */
struct sgl_tex *sgl_tex_get(struct sgl_ctx *c, GLuint name, int create);
void sgl_tex_free(struct sgl_ctx *c);
const uint32_t *sgl_tex_stage(struct sgl_ctx *c);
int sgl_frame_end(struct sgl_ctx *c);
struct sgpu_entry *sgl_alloc(struct sgl_ctx *c, size_t units);
void sgl_clear(struct sgl_ctx *c, GLbitfield mask);
void sgl_draw(struct sgl_ctx *c, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices);

/* G_HW_XFORM: a draw call for gl_backend_hw.c (sgl_draw) */
struct sgl_xf_call {
    unsigned mode;            /* 0 triangles, 1 strip, 2 fan */
    unsigned first, count;
    GLenum type;              /* 0 (glDrawArrays), GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT */
    const uint8_t *ix;        /* indices */
    unsigned lo, hi;          /* the range of the vertices */
    uint32_t zflags;          /* SGPU_F_Z, SGPU_F_ZW, SGPU_F_ZFUNC */
    int smooth, per_prim, depth_order;
    uint32_t order;
    int colormask_off;
    const uint8_t *vp, *np, *cp;   /* arrays: position, normal, color (NULL: the current value) */
    /* raster fields (SGPU_XF_D0_RASTER): words 53, 54 of the descriptor; logic and blend_code give straight colors */
    int raster;
    uint32_t rcont, rword;
    int logic, blend_code;
    uint32_t rpofs;           /* word 55: the polygon offset field (SGPU_CAPS3_XF_POFS; needs raster) */
    uint32_t run;             /* opaque draw calls with the same number can change places (xf_front); 0: not */
};
struct sgl_xf_frame;
void sgl_xf_init(struct sgl_ctx *c, uint32_t caps2);     /* at the context creation */
void sgl_xf_set_caps3(struct sgl_ctx *c, int raster, int fog, int fog_exp, int pofs, int copy);   /* SGPU_CAPS3_XF_RASTER, _XF_FOG (after sgl_xf_init) */
uint32_t sgl_pofs_field(const struct sgl_ctx *c);   /* SGPU_CAPS3_POFS: the offset field of a TRI (gl_draw.c) */
void sgl_xf_frame_begin(struct sgl_ctx *c);
void sgl_xf_drop(struct sgl_ctx *c);                     /* a full clear: drop the job (not the counters) */
/* 0: the software path draws the draw call; 1: the unit has it; 2: the unit has a part, the runs are in c->xf->run */
int sgl_xf_draw(struct sgl_ctx *c, const struct sgl_xf_call *k);
int sgl_xf_outside(struct sgl_ctx *c, const int32_t lo[3], const int32_t hi[3]);
/* f(a, part, i0, i1) for the parts (at most SGL_PARTS) of 0 .. n - 1, each at least min long, on the threads of the driver; returns
 * the number of parts */
#define SGL_PARTS 16u
unsigned sgl_par_run(uint32_t n, uint32_t min, void (*f)(void *a, unsigned part, uint32_t i0, uint32_t i1), void *a);
void sgl_xf_mark(struct sgl_ctx *c, size_t u0, size_t u1);         /* compare: software units of such a call */
unsigned sgl_xf_record(struct sgl_ctx *c, const void *vp, const void *np, const void *cp, unsigned i, uint32_t rec[8]);
/* the records of the vertices lo .. lo + n - 1 for the usual formats (positions and normals GL_FLOAT, colors 4
 * GL_UNSIGNED_BYTE or the current color), with the box of the positions, the alpha of the first vertex and whether
 * all alpha values are equal; the same records as sgl_xf_record. 0: other formats, nothing done. */
int sgl_xf_records_fast(struct sgl_ctx *c, const void *vp, const void *np, const void *cp, unsigned lo, unsigned n,
                        uint32_t *rec, int32_t bl[3], int32_t bh[3], unsigned *alpha, int *alpha_ok);
/* only the box and the alpha of these records, for a draw call without light (also 0 for float colors): no record is
 * written, the color without a color array is the current color */
int sgl_xf_box_fast(struct sgl_ctx *c, const void *vp, const void *cp, unsigned lo, unsigned n, int32_t bl[3],
                    int32_t bh[3], unsigned *alpha, int *alpha_ok);
int sgl_xf_alpha_pass(struct sgl_ctx *c, unsigned a);
int sgl_clip_case(const struct sgpu_xf_hw *hw, const struct sgpu_xf_desc *d, const uint32_t rec[3][8], unsigned t,
                  struct sgpu_entry *out, size_t cap);

/* time in seconds (monotonic) */
double sgl_now(void);

#endif /* SGPUGL_INTERNAL_H */
