/* -----------------------------------------------------------------------------
 * File       : gl_state.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: sgpuGL state functions of OpenGL ES 1.1 Common-Lite:
 *              errors, enables, light and material, blend, depth, cull,
 *              viewport, scissor, arrays, buffer objects, queries
 *              (glGet*, glGetString) and the stubs (textures, stencil,
 *              multisampling: accepted, no effect,
 *              counted in sgpu_frame_stats.ignored; doc/GL_PROFILE.md
 *              section 3).
 * -------------------------------------------------------------------------- */
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "gl_internal.h"

struct sgl_ctx *sgl_cur;

void sgl_error(struct sgl_ctx *c, GLenum e)
{
    if (c && c->error == GL_NO_ERROR)
        c->error = e;
}

#define CTX(c)                                                                                                       \
    struct sgl_ctx *c = sgl_cur;                                                                                     \
    if (!c)                                                                                                          \
    return

static void ignored(struct sgl_ctx *c) { c->st.ignored++; }

/* --------------------------------------------------------------- errors -- */

GL_API GLenum GL_APIENTRY glGetError(void)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return GL_NO_ERROR;
    GLenum e = c->error;
    c->error = GL_NO_ERROR;
    return e;
}

/* -------------------------------------------------------------- enables -- */

static uint32_t cap_bit(GLenum cap, int *ok)
{
    *ok = 1;
    switch (cap) {
    case GL_CULL_FACE: return SGL_E_CULL;
    case GL_DEPTH_TEST: return SGL_E_DEPTH;
    case GL_BLEND: return SGL_E_BLEND;
    case GL_LIGHTING: return SGL_E_LIGHTING;
    case GL_NORMALIZE: return SGL_E_NORMALIZE;
    case GL_RESCALE_NORMAL: return SGL_E_RESCALE;
    case GL_COLOR_MATERIAL: return SGL_E_CMAT;
    case GL_SCISSOR_TEST: return SGL_E_SCISSOR;
    case GL_ALPHA_TEST: return SGL_E_ALPHA_TEST;
    case GL_TEXTURE_2D: return SGL_E_TEX2D;
    case GL_FOG: return SGL_E_FOG;
    case GL_DITHER: return SGL_E_DITHER;
    case GL_STENCIL_TEST: return SGL_E_STENCIL;
    case GL_COLOR_LOGIC_OP: return SGL_E_COLOR_LOGIC;
    case GL_POLYGON_OFFSET_FILL: return SGL_E_POLY_OFFSET;
    case GL_MULTISAMPLE: return SGL_E_MULTISAMPLE;
    case GL_SAMPLE_ALPHA_TO_COVERAGE: return SGL_E_SAMPLE_A2C;
    case GL_SAMPLE_ALPHA_TO_ONE: return SGL_E_SAMPLE_A1;
    case GL_SAMPLE_COVERAGE: return SGL_E_SAMPLE_COV;
    case GL_POINT_SMOOTH: return SGL_E_POINT_SMOOTH;
    case GL_LINE_SMOOTH: return SGL_E_LINE_SMOOTH;
    case GL_CLIP_PLANE0: return SGL_E_CLIP0;
    default:
        if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + SGL_LIGHTS)
            return SGL_E_LIGHT0 << (cap - GL_LIGHT0);
        *ok = 0;
        return 0;
    }
}

static void set_cap(GLenum cap, int on)
{
    CTX(c);
    int ok;
    uint32_t b = cap_bit(cap, &ok);
    if (!ok) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    uint32_t n = on ? c->en | b : c->en & ~b;
    if (n != c->en) {
        c->en = n;
        c->dirty = 1;
    }
    /* color material: the current color is the material at once (section 2.12.3) */
    if (on && cap == GL_COLOR_MATERIAL) {
        memcpy(c->mat.amb, c->cur_color, sizeof c->mat.amb);
        memcpy(c->mat.dif, c->cur_color, sizeof c->mat.dif);
        c->dirty |= SGL_D_COLOR;   /* also when it was on: a glMaterial since then gave the material other colors */
    }
}

GL_API void GL_APIENTRY glEnable(GLenum cap) { set_cap(cap, 1); }
GL_API void GL_APIENTRY glDisable(GLenum cap) { set_cap(cap, 0); }

GL_API GLboolean GL_APIENTRY glIsEnabled(GLenum cap)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return GL_FALSE;
    int ok;
    uint32_t b = cap_bit(cap, &ok);
    if (ok)
        return (c->en & b) ? GL_TRUE : GL_FALSE;
    switch (cap) {
    case GL_VERTEX_ARRAY: return c->va.enabled;
    case GL_NORMAL_ARRAY: return c->na.enabled;
    case GL_COLOR_ARRAY: return c->ca.enabled;
    case GL_TEXTURE_COORD_ARRAY: return c->ta[c->client_tex - GL_TEXTURE0].enabled;
    case GL_POINT_SIZE_ARRAY_OES: return c->pa.enabled;
    default: sgl_error(c, GL_INVALID_ENUM); return GL_FALSE;
    }
}

static struct sgl_array *client_array(struct sgl_ctx *c, GLenum a)
{
    switch (a) {
    case GL_VERTEX_ARRAY: return &c->va;
    case GL_NORMAL_ARRAY: return &c->na;
    case GL_COLOR_ARRAY: return &c->ca;
    case GL_TEXTURE_COORD_ARRAY: return &c->ta[c->client_tex - GL_TEXTURE0];
    case GL_POINT_SIZE_ARRAY_OES: return &c->pa;
    default: return NULL;
    }
}

GL_API void GL_APIENTRY glEnableClientState(GLenum array)
{
    CTX(c);
    struct sgl_array *a = client_array(c, array);
    if (!a) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    a->enabled = GL_TRUE;
}

GL_API void GL_APIENTRY glDisableClientState(GLenum array)
{
    CTX(c);
    struct sgl_array *a = client_array(c, array);
    if (!a) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    a->enabled = GL_FALSE;
}

/* ------------------------------------------------------- simple state -- */

GL_API void GL_APIENTRY glShadeModel(GLenum mode)
{
    CTX(c);
    if (mode != GL_FLAT && mode != GL_SMOOTH) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->shade = mode;
}

GL_API void GL_APIENTRY glCullFace(GLenum mode)
{
    CTX(c);
    if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->cull_face = mode;
    c->dirty = 1;
}

GL_API void GL_APIENTRY glFrontFace(GLenum mode)
{
    CTX(c);
    if (mode != GL_CW && mode != GL_CCW) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->front_face = mode;
    c->dirty = 1;
}

GL_API void GL_APIENTRY glDepthFunc(GLenum func)
{
    CTX(c);
    if (func < GL_NEVER || func > GL_ALWAYS) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->depth_func = func;
}

GL_API void GL_APIENTRY glDepthMask(GLboolean flag)
{
    CTX(c);
    c->depth_mask = flag ? GL_TRUE : GL_FALSE;
}

GL_API void GL_APIENTRY glDepthRangex(GLfixed n, GLfixed f)
{
    CTX(c);
    c->dnear = n < 0 ? 0 : n > 65536 ? 65536 : n;
    c->dfar = f < 0 ? 0 : f > 65536 ? 65536 : f;
    c->dirty = 1;
}

static int blend_factor_ok(GLenum f, int src)
{
    switch (f) {
    case GL_ZERO: case GL_ONE: case GL_SRC_COLOR: case GL_ONE_MINUS_SRC_COLOR: case GL_SRC_ALPHA:
    case GL_ONE_MINUS_SRC_ALPHA: case GL_DST_ALPHA: case GL_ONE_MINUS_DST_ALPHA:
        return src ? f != GL_SRC_COLOR && f != GL_ONE_MINUS_SRC_COLOR : 1;
    case GL_DST_COLOR: case GL_ONE_MINUS_DST_COLOR: case GL_SRC_ALPHA_SATURATE:
        return src;
    default: return 0;
    }
}

GL_API void GL_APIENTRY glBlendFunc(GLenum sfactor, GLenum dfactor)
{
    CTX(c);
    if (!blend_factor_ok(sfactor, 1) || !blend_factor_ok(dfactor, 0)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->blend_src = sfactor;
    c->blend_dst = dfactor;
}

GL_API void GL_APIENTRY glAlphaFuncx(GLenum func, GLclampx ref)
{
    CTX(c);
    if (func < GL_NEVER || func > GL_ALWAYS) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->alpha_func = func;
    c->alpha_ref = ref < 0 ? 0 : ref > 65536 ? 65536 : ref;
}

GL_API void GL_APIENTRY glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    CTX(c);
    c->cmask[0] = r ? GL_TRUE : GL_FALSE, c->cmask[1] = g ? GL_TRUE : GL_FALSE;
    c->cmask[2] = b ? GL_TRUE : GL_FALSE, c->cmask[3] = a ? GL_TRUE : GL_FALSE;
}

GL_API void GL_APIENTRY glClearColorx(GLfixed r, GLfixed g, GLfixed b, GLfixed a)
{
    CTX(c);
    GLfixed v[4] = { r, g, b, a };
    for (int i = 0; i < 4; i++)
        c->clear_color[i] = v[i] < 0 ? 0 : v[i] > 65536 ? 65536 : v[i];
}

GL_API void GL_APIENTRY glClearDepthx(GLfixed depth)
{
    CTX(c);
    c->clear_depth = depth < 0 ? 0 : depth > 65536 ? 65536 : depth;
}

GL_API void GL_APIENTRY glClearStencil(GLint s)
{
    CTX(c);
    c->clear_stencil = s & (GLint)((1u << c->stencil_bits) - 1u);   /* the stencil bit planes */
}

GL_API void GL_APIENTRY glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    CTX(c);
    if (width < 0 || height < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->vp[0] = x, c->vp[1] = y;
    c->vp[2] = width > SGL_SCREEN_MAX ? SGL_SCREEN_MAX : width;
    c->vp[3] = height > SGL_SCREEN_MAX ? SGL_SCREEN_MAX : height;
    c->dirty = 1;
}

GL_API void GL_APIENTRY glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    CTX(c);
    if (width < 0 || height < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->sc[0] = x, c->sc[1] = y, c->sc[2] = width, c->sc[3] = height;
    c->dirty = 1;
}

GL_API void GL_APIENTRY glPolygonOffsetx(GLfixed factor, GLfixed units)
{
    CTX(c);
    c->poly_factor = factor;
    c->poly_units = units;
}

GL_API void GL_APIENTRY glLineWidthx(GLfixed width)
{
    CTX(c);
    if (width <= 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->line_width = width;
}

GL_API void GL_APIENTRY glPointSizex(GLfixed size)
{
    CTX(c);
    if (size <= 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    c->point_size = size;
}

/* Point parameters (ES 1.1 section 3.3). The sizes and the threshold are not negative (0 is valid). The coefficients
 * a, b, c of GL_POINT_DISTANCE_ATTENUATION have no limit and only the vector form takes them. An error changes no
 * state. The draw (gl_draw.c, point_width) uses the eye distance only when a, b, c differ from (1, 0, 0). */
static void point_param(struct sgl_ctx *c, GLenum pname, const GLfixed *v, int vec)
{
    switch (pname) {
    case GL_POINT_SIZE_MIN: case GL_POINT_SIZE_MAX: case GL_POINT_FADE_THRESHOLD_SIZE:
        if (v[0] < 0) {
            sgl_error(c, GL_INVALID_VALUE);
            return;
        }
        if (pname == GL_POINT_SIZE_MIN)
            c->point_min = v[0];
        else if (pname == GL_POINT_SIZE_MAX)
            c->point_max = v[0];
        else
            c->point_fade = v[0];   /* only with multisample: here no effect on the size */
        return;
    case GL_POINT_DISTANCE_ATTENUATION:
        if (!vec)
            break;
        for (int i = 0; i < 3; i++)
            c->point_att[i] = v[i];
        c->point_att_on = v[0] != 65536 || v[1] || v[2];
        return;
    default:
        break;
    }
    sgl_error(c, GL_INVALID_ENUM);
}

GL_API void GL_APIENTRY glPointParameterx(GLenum pname, GLfixed param)
{
    CTX(c);
    point_param(c, pname, &param, 0);
}

GL_API void GL_APIENTRY glPointParameterxv(GLenum pname, const GLfixed *params)
{
    CTX(c);
    point_param(c, pname, params, 1);
}

GL_API void GL_APIENTRY glHint(GLenum target, GLenum mode)
{
    CTX(c);
    if (mode != GL_FASTEST && mode != GL_NICEST && mode != GL_DONT_CARE) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    switch (target) {
    case GL_PERSPECTIVE_CORRECTION_HINT: c->hint_persp = mode; break;
    case GL_POINT_SMOOTH_HINT: c->hint_point = mode; break;
    case GL_LINE_SMOOTH_HINT: c->hint_line = mode; break;
    case GL_FOG_HINT: c->hint_fog = mode; break;
    case GL_GENERATE_MIPMAP_HINT: c->hint_mipmap = mode; break;
    default: sgl_error(c, GL_INVALID_ENUM); break;
    }
}

GL_API void GL_APIENTRY sgpuHint(GLenum target, GLenum mode)
{
    CTX(c);
    if (target != SGPU_ORDER_HINT || (mode != SGPU_ORDER_AUTO && mode != SGPU_ORDER_DEPTH)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->order_hint = mode;
}

GL_API void GL_APIENTRY glFlush(void) {}
GL_API void GL_APIENTRY glFinish(void)
{
    CTX(c);
    if (c->be && c->be->finish)
        c->be->finish(c->be);
}

GL_API void GL_APIENTRY glClear(GLbitfield mask)
{
    CTX(c);
    if (mask & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    sgl_clear(c, mask);
}

/* ------------------------------------------------------ light, material -- */

GL_API void GL_APIENTRY glColor4x(GLfixed r, GLfixed g, GLfixed b, GLfixed a)
{
    CTX(c);
    c->cur_color[0] = r, c->cur_color[1] = g, c->cur_color[2] = b, c->cur_color[3] = a;
    if (c->en & SGL_E_CMAT) {
        memcpy(c->mat.amb, c->cur_color, sizeof c->mat.amb);
        memcpy(c->mat.dif, c->cur_color, sizeof c->mat.dif);
        c->dirty |= SGL_D_COLOR;
    }
}

GL_API void GL_APIENTRY glColor4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a)
{
    /* Table 2.7: c / 255, as 16.16 rounded */
    glColor4x((GLfixed)(((uint32_t)r * 65536u + 127u) / 255u), (GLfixed)(((uint32_t)g * 65536u + 127u) / 255u),
              (GLfixed)(((uint32_t)b * 65536u + 127u) / 255u), (GLfixed)(((uint32_t)a * 65536u + 127u) / 255u));
}

GL_API void GL_APIENTRY glNormal3x(GLfixed nx, GLfixed ny, GLfixed nz)
{
    CTX(c);
    c->cur_normal[0] = nx, c->cur_normal[1] = ny, c->cur_normal[2] = nz;
}

GL_API void GL_APIENTRY glMultiTexCoord4x(GLenum target, GLfixed s, GLfixed t, GLfixed r, GLfixed q)
{
    CTX(c);
    if (target != GL_TEXTURE0 && target != GL_TEXTURE1) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    GLfixed *v = c->cur_tex[target - GL_TEXTURE0];
    v[0] = s, v[1] = t, v[2] = r, v[3] = q;
}

static int light_index(struct sgl_ctx *c, GLenum light)
{
    if (light < GL_LIGHT0 || light >= GL_LIGHT0 + SGL_LIGHTS) {
        sgl_error(c, GL_INVALID_ENUM);
        return -1;
    }
    return (int)(light - GL_LIGHT0);
}

static void light_set(GLenum light, GLenum pname, const GLfixed *p, int vec)
{
    CTX(c);
    int i = light_index(c, light);
    if (i < 0)
        return;
    struct sgl_light *l = &c->light[i];
    const GLfixed *m = c->mv[c->mv_top];
    switch (pname) {
    case GL_AMBIENT: if (!vec) goto bad_enum; memcpy(l->amb, p, 4 * sizeof *p); break;
    case GL_DIFFUSE: if (!vec) goto bad_enum; memcpy(l->dif, p, 4 * sizeof *p); break;
    case GL_SPECULAR: if (!vec) goto bad_enum; memcpy(l->spec, p, 4 * sizeof *p); break;
    case GL_POSITION: {
        if (!vec)
            goto bad_enum;
        GLfixed v[4] = { p[0], p[1], p[2], p[3] };
        sgl_xform4(m, v, l->pos);   /* the modelview at the time of the call */
        break;
    }
    case GL_SPOT_DIRECTION: {
        if (!vec)
            goto bad_enum;
        GLfixed v[4] = { p[0], p[1], p[2], 0 }, o[4];
        sgl_xform4(m, v, o);   /* w = 0: the upper 3 x 3 only */
        memcpy(l->sdir, o, 3 * sizeof *o);
        break;
    }
    case GL_SPOT_EXPONENT:
        if (p[0] < 0 || p[0] > 128 * 65536) { sgl_error(c, GL_INVALID_VALUE); return; }
        l->sexp = p[0];
        break;
    case GL_SPOT_CUTOFF:
        if ((p[0] < 0 || p[0] > 90 * 65536) && p[0] != 180 * 65536) { sgl_error(c, GL_INVALID_VALUE); return; }
        l->scut = p[0];
        break;
    case GL_CONSTANT_ATTENUATION:
        if (p[0] < 0) { sgl_error(c, GL_INVALID_VALUE); return; }
        l->k0 = p[0];
        break;
    case GL_LINEAR_ATTENUATION:
        if (p[0] < 0) { sgl_error(c, GL_INVALID_VALUE); return; }
        l->k1 = p[0];
        break;
    case GL_QUADRATIC_ATTENUATION:
        if (p[0] < 0) { sgl_error(c, GL_INVALID_VALUE); return; }
        l->k2 = p[0];
        break;
    default:
    bad_enum:
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->dirty = 1;
}

GL_API void GL_APIENTRY glLightx(GLenum light, GLenum pname, GLfixed param) { light_set(light, pname, &param, 0); }
GL_API void GL_APIENTRY glLightxv(GLenum light, GLenum pname, const GLfixed *params)
{
    light_set(light, pname, params, 1);
}

static void material_set(GLenum face, GLenum pname, const GLfixed *p, int vec)
{
    CTX(c);
    if (face != GL_FRONT_AND_BACK) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    switch (pname) {
    case GL_AMBIENT: if (!vec) goto bad_enum; memcpy(c->mat.amb, p, 4 * sizeof *p); break;
    case GL_DIFFUSE: if (!vec) goto bad_enum; memcpy(c->mat.dif, p, 4 * sizeof *p); break;
    case GL_AMBIENT_AND_DIFFUSE:
        if (!vec) goto bad_enum;
        memcpy(c->mat.amb, p, 4 * sizeof *p);
        memcpy(c->mat.dif, p, 4 * sizeof *p);
        break;
    case GL_SPECULAR: if (!vec) goto bad_enum; memcpy(c->mat.spec, p, 4 * sizeof *p); break;
    case GL_EMISSION: if (!vec) goto bad_enum; memcpy(c->mat.em, p, 4 * sizeof *p); break;
    case GL_SHININESS:
        if (p[0] < 0 || p[0] > 128 * 65536) { sgl_error(c, GL_INVALID_VALUE); return; }
        c->mat.shin = p[0];
        break;
    default:
    bad_enum:
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->dirty = 1;
}

GL_API void GL_APIENTRY glMaterialx(GLenum face, GLenum pname, GLfixed param)
{
    material_set(face, pname, &param, 0);
}
GL_API void GL_APIENTRY glMaterialxv(GLenum face, GLenum pname, const GLfixed *params)
{
    material_set(face, pname, params, 1);
}

static void lmodel_set(GLenum pname, const GLfixed *p, int vec)
{
    CTX(c);
    if (pname == GL_LIGHT_MODEL_AMBIENT && vec)
        memcpy(c->lm_amb, p, 4 * sizeof *p);
    else if (pname == GL_LIGHT_MODEL_TWO_SIDE)
        c->two_side = p[0] != 0;
    else {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->dirty = 1;
}

GL_API void GL_APIENTRY glLightModelx(GLenum pname, GLfixed param) { lmodel_set(pname, &param, 0); }
GL_API void GL_APIENTRY glLightModelxv(GLenum pname, const GLfixed *params) { lmodel_set(pname, params, 1); }

GL_API void GL_APIENTRY glGetLightxv(GLenum light, GLenum pname, GLfixed *p)
{
    CTX(c);
    int i = light_index(c, light);
    if (i < 0)
        return;
    struct sgl_light *l = &c->light[i];
    switch (pname) {
    case GL_AMBIENT: memcpy(p, l->amb, 4 * sizeof *p); break;
    case GL_DIFFUSE: memcpy(p, l->dif, 4 * sizeof *p); break;
    case GL_SPECULAR: memcpy(p, l->spec, 4 * sizeof *p); break;
    case GL_POSITION: memcpy(p, l->pos, 4 * sizeof *p); break;
    case GL_SPOT_DIRECTION: memcpy(p, l->sdir, 3 * sizeof *p); break;
    case GL_SPOT_EXPONENT: p[0] = l->sexp; break;
    case GL_SPOT_CUTOFF: p[0] = l->scut; break;
    case GL_CONSTANT_ATTENUATION: p[0] = l->k0; break;
    case GL_LINEAR_ATTENUATION: p[0] = l->k1; break;
    case GL_QUADRATIC_ATTENUATION: p[0] = l->k2; break;
    default: sgl_error(c, GL_INVALID_ENUM); break;
    }
}

GL_API void GL_APIENTRY glGetMaterialxv(GLenum face, GLenum pname, GLfixed *p)
{
    CTX(c);
    if (face != GL_FRONT && face != GL_BACK) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    switch (pname) {
    case GL_AMBIENT: memcpy(p, c->mat.amb, 4 * sizeof *p); break;
    case GL_DIFFUSE: memcpy(p, c->mat.dif, 4 * sizeof *p); break;
    case GL_SPECULAR: memcpy(p, c->mat.spec, 4 * sizeof *p); break;
    case GL_EMISSION: memcpy(p, c->mat.em, 4 * sizeof *p); break;
    case GL_SHININESS: p[0] = c->mat.shin; break;
    default: sgl_error(c, GL_INVALID_ENUM); break;
    }
}

/* ------------------------------------------------------- fog and clip -- */

static void fog_set(GLenum pname, const GLfixed *p, int vec)
{
    CTX(c);
    switch (pname) {
    case GL_FOG_MODE:
        if (p[0] != GL_LINEAR && p[0] != GL_EXP && p[0] != GL_EXP2) { sgl_error(c, GL_INVALID_ENUM); return; }
        c->fog_mode = (GLenum)p[0];
        break;
    case GL_FOG_DENSITY:
        if (p[0] < 0) { sgl_error(c, GL_INVALID_VALUE); return; }
        c->fog_density = p[0];
        break;
    case GL_FOG_START: c->fog_start = p[0]; break;
    case GL_FOG_END: c->fog_end = p[0]; break;
    case GL_FOG_COLOR:
        if (!vec) { sgl_error(c, GL_INVALID_ENUM); return; }
        memcpy(c->fog_color, p, 4 * sizeof *p);
        break;
    default: sgl_error(c, GL_INVALID_ENUM); return;
    }
}

GL_API void GL_APIENTRY glFogx(GLenum pname, GLfixed param)
{
    /* GL_FOG_MODE takes the enum value as the parameter */
    fog_set(pname, &param, 0);
}
GL_API void GL_APIENTRY glFogxv(GLenum pname, const GLfixed *param) { fog_set(pname, param, 1); }

GL_API void GL_APIENTRY glClipPlanex(GLenum plane, const GLfixed *equation)
{
    CTX(c);
    if (plane != GL_CLIP_PLANE0) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    /* Solve transpose(modelview) * eye_plane = object_plane once, when
     * specified. A singular transform has no unique eye plane. */
    double a[4][5];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++)
            a[i][j] = c->mv[c->mv_top][4*i+j] / 65536.0;
        a[i][4] = equation[i];
    }
    for (int i = 0; i < 4; i++) {
        int pivot = i;
        for (int j = i+1; j < 4; j++)
            if (fabs(a[j][i]) > fabs(a[pivot][i]))
                pivot = j;
        if (!a[pivot][i]) {
            c->st.unsupported++;
            return;
        }
        double divisor = a[pivot][i];
        for (int k = i; k <= 4; k++) {
            double t = a[pivot][k];
            a[pivot][k] = a[i][k];
            a[i][k] = t / divisor;
        }
        for (int j = 0; j < 4; j++)
            if (j != i) {
                double f = a[j][i];
                for (int k = i; k <= 4; k++)
                    a[j][k] -= f * a[i][k];
            }
    }
    for (int i = 0; i < 4; i++)
        c->clip0[i] = (GLfixed)round(fmax(INT32_MIN, fmin(INT32_MAX, a[i][4])));
}

GL_API void GL_APIENTRY glGetClipPlanex(GLenum plane, GLfixed *eqn)
{
    CTX(c);
    if (plane != GL_CLIP_PLANE0) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    memcpy(eqn, c->clip0, 4 * sizeof *eqn);
}

/* --------------------------------------------------------------- arrays -- */

static void set_array(struct sgl_array *a, GLint size, GLenum type, GLsizei stride, const void *ptr)
{
    a->size = size;
    a->type = type;
    a->stride = stride;
    a->ptr = ptr;
    a->buffer = sgl_cur->array_buffer;
}

static int fx_type_ok(GLenum t)
{
#ifdef SGPUGL_FLOAT_API
    if (t == GL_FLOAT)
        return 1;
#endif
    return t == GL_FIXED;
}

GL_API void GL_APIENTRY glVertexPointer(GLint size, GLenum type, GLsizei stride, const void *pointer)
{
    CTX(c);
    if (size < 2 || size > 4 || stride < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (type != GL_BYTE && type != GL_SHORT && !fx_type_ok(type)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->va, size, type, stride, pointer);
}

GL_API void GL_APIENTRY glNormalPointer(GLenum type, GLsizei stride, const void *pointer)
{
    CTX(c);
    if (stride < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (type != GL_BYTE && type != GL_SHORT && !fx_type_ok(type)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->na, 3, type, stride, pointer);
}

GL_API void GL_APIENTRY glColorPointer(GLint size, GLenum type, GLsizei stride, const void *pointer)
{
    CTX(c);
    if (size != 4 || stride < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (type != GL_UNSIGNED_BYTE && !fx_type_ok(type)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->ca, size, type, stride, pointer);
}

GL_API void GL_APIENTRY glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *pointer)
{
    CTX(c);
    if (size < 2 || size > 4 || stride < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (type != GL_BYTE && type != GL_SHORT && !fx_type_ok(type)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->ta[c->client_tex - GL_TEXTURE0], size, type, stride, pointer);
}

GL_API void GL_APIENTRY glPointSizePointerOES(GLenum type, GLsizei stride, const void *pointer)
{
    CTX(c);
    if (stride < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (!fx_type_ok(type)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    set_array(&c->pa, 1, type, stride, pointer);
}

GL_API void GL_APIENTRY glGetPointerv(GLenum pname, void **params)
{
    CTX(c);
    switch (pname) {
    case GL_VERTEX_ARRAY_POINTER: *params = (void *)c->va.ptr; break;
    case GL_NORMAL_ARRAY_POINTER: *params = (void *)c->na.ptr; break;
    case GL_COLOR_ARRAY_POINTER: *params = (void *)c->ca.ptr; break;
    case GL_TEXTURE_COORD_ARRAY_POINTER: *params = (void *)c->ta[c->client_tex - GL_TEXTURE0].ptr; break;
    case GL_POINT_SIZE_ARRAY_POINTER_OES: *params = (void *)c->pa.ptr; break;
    default: sgl_error(c, GL_INVALID_ENUM); break;
    }
}

/* -------------------------------------------------------------- buffers -- */

GL_API void GL_APIENTRY glGenBuffers(GLsizei n, GLuint *buffers)
{
    CTX(c);
    if (n < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint k = 1;
        while (k < SGL_MAX_BUFFERS && c->buf[k].used)
            k++;
        if (k >= SGL_MAX_BUFFERS) {
            sgl_error(c, GL_OUT_OF_MEMORY);
            buffers[i] = 0;
            continue;
        }
        c->buf[k].used = 1;
        buffers[i] = k;
    }
}

GL_API void GL_APIENTRY glDeleteBuffers(GLsizei n, const GLuint *buffers)
{
    CTX(c);
    if (n < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        GLuint k = buffers[i];
        if (!k || k >= SGL_MAX_BUFFERS || !c->buf[k].used)
            continue;
        free(c->buf[k].data);
        memset(&c->buf[k], 0, sizeof c->buf[k]);
        if (c->array_buffer == k)
            c->array_buffer = 0;
        if (c->element_buffer == k)
            c->element_buffer = 0;
        struct sgl_array *as[] = { &c->va, &c->na, &c->ca, &c->ta[0], &c->ta[1], &c->pa };
        for (unsigned j = 0; j < sizeof as / sizeof *as; j++)
            if (as[j]->buffer == k)
                as[j]->buffer = 0;
    }
}

GL_API GLboolean GL_APIENTRY glIsBuffer(GLuint buffer)
{
    struct sgl_ctx *c = sgl_cur;
    return c && buffer && buffer < SGL_MAX_BUFFERS && c->buf[buffer].used ? GL_TRUE : GL_FALSE;
}

GL_API void GL_APIENTRY glBindBuffer(GLenum target, GLuint buffer)
{
    CTX(c);
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (buffer >= SGL_MAX_BUFFERS) {
        sgl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    if (buffer)
        c->buf[buffer].used = 1;   /* a name that glGenBuffers did not return also makes a buffer (ES 1.1) */
    if (target == GL_ARRAY_BUFFER)
        c->array_buffer = buffer;
    else
        c->element_buffer = buffer;
}

static struct sgl_buffer *bound(struct sgl_ctx *c, GLenum target)
{
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        sgl_error(c, GL_INVALID_ENUM);
        return NULL;
    }
    GLuint k = target == GL_ARRAY_BUFFER ? c->array_buffer : c->element_buffer;
    if (!k) {
        sgl_error(c, GL_INVALID_OPERATION);
        return NULL;
    }
    return &c->buf[k];
}

GL_API void GL_APIENTRY glBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    CTX(c);
    if (target != GL_ARRAY_BUFFER && target != GL_ELEMENT_ARRAY_BUFFER) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (size < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (usage != GL_STATIC_DRAW && usage != GL_DYNAMIC_DRAW) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    struct sgl_buffer *b = bound(c, target);
    if (!b)
        return;
    void *p = malloc(size ? (size_t)size : 1);
    if (!p) {
        sgl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    if (data)
        memcpy(p, data, (size_t)size);
    else
        memset(p, 0, (size_t)size);
    free(b->data);
    b->data = p;
    b->size = size;
    b->usage = usage;
    b->version = ++c->buf_version;
}

GL_API void GL_APIENTRY glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data)
{
    CTX(c);
    struct sgl_buffer *b = bound(c, target);
    if (!b)
        return;
    if (offset < 0 || size < 0 || offset + size > b->size) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    memcpy((char *)b->data + offset, data, (size_t)size);
    b->version = ++c->buf_version;
}

GL_API void GL_APIENTRY glGetBufferParameteriv(GLenum target, GLenum pname, GLint *params)
{
    CTX(c);
    struct sgl_buffer *b = bound(c, target);
    if (!b)
        return;
    switch (pname) {
    case GL_BUFFER_SIZE: *params = (GLint)b->size; break;
    case GL_BUFFER_USAGE: *params = (GLint)(b->usage ? b->usage : GL_STATIC_DRAW); break;
    default: sgl_error(c, GL_INVALID_ENUM); break;
    }
}

/* ------------------------------------------------------------ textures -- */

/* D3: with G_TEXTURE (c->tex_hw) the driver keeps the level-0 image of each texture object as one bit
 * per texel (alpha >= 128) and draws GL_ALPHA textures (LUMINANCE_ALPHA and RGBA with white texels) with the
 * one-bit texture of the hardware (gl_draw.c). Without G_TEXTURE textures are ignored, as before. */

static GLuint tex_next = 1;
static uint32_t tex_gen_next = 1;

struct sgl_tex *sgl_tex_get(struct sgl_ctx *c, GLuint name, int create)
{
    if (name >= c->ntex) {
        if (!create)
            return NULL;
        unsigned n = name + 16u;
        struct sgl_tex *t = realloc(c->texs, n * sizeof *t);
        if (!t)
            return NULL;
        memset(t + c->ntex, 0, (n - c->ntex) * sizeof *t);
        for (unsigned k = c->ntex; k < n; k++)
            t[k].wrap_s = t[k].wrap_t = GL_REPEAT;
        c->texs = t, c->ntex = n;
    }
    return &c->texs[name];
}

void sgl_tex_free(struct sgl_ctx *c)
{
    for (unsigned k = 0; k < c->ntex; k++)
        free(c->texs[k].bits);
    free(c->texs);
    free(c->tex_words);
    free(c->sincos_memo);
    c->texs = NULL, c->ntex = 0, c->tex_words = NULL, c->sincos_memo = NULL;
}

GL_API void GL_APIENTRY glGenTextures(GLsizei n, GLuint *textures)
{
    CTX(c);
    if (n < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++)
        textures[i] = tex_next++;
    if (!c->tex_hw)
        ignored(c);
}

GL_API void GL_APIENTRY glDeleteTextures(GLsizei n, const GLuint *textures)
{
    CTX(c);
    if (n < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    for (GLsizei i = 0; i < n; i++) {
        struct sgl_tex *t = textures[i] ? sgl_tex_get(c, textures[i], 0) : NULL;
        if (t) {
            free(t->bits);
            memset(t, 0, sizeof *t);
            t->wrap_s = t->wrap_t = GL_REPEAT;
        }
        if (textures[i] && textures[i] == c->tex_bound)
            c->tex_bound = 0;
    }
    if (!c->tex_hw)
        ignored(c);
}

GL_API GLboolean GL_APIENTRY glIsTexture(GLuint texture)
{
    return texture && texture < tex_next ? GL_TRUE : GL_FALSE;
}

GL_API void GL_APIENTRY glBindTexture(GLenum target, GLuint texture)
{
    CTX(c);
    if (target != GL_TEXTURE_2D) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->tex_bound = texture;
    if (!c->tex_hw)
        ignored(c);
}

GL_API void GL_APIENTRY glActiveTexture(GLenum texture)
{
    CTX(c);
    if (texture != GL_TEXTURE0 && texture != GL_TEXTURE1) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->active_tex = texture;
}

GL_API void GL_APIENTRY glClientActiveTexture(GLenum texture)
{
    CTX(c);
    if (texture != GL_TEXTURE0 && texture != GL_TEXTURE1) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->client_tex = texture;
}

/* bytes of one texel, 0: not a format of the one-bit texture */
static unsigned tex_bytes(GLenum format)
{
    switch (format) {
    case GL_ALPHA: return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGBA: return 4;
    default: return 0;
    }
}

/* the texels of a rectangle of the image into t->bits (format and type checked) */
static void tex_store(struct sgl_ctx *c, struct sgl_tex *t, unsigned x0, unsigned y0, unsigned w, unsigned h,
                      GLenum format, const uint8_t *pixels)
{
    unsigned bpp = tex_bytes(format);
    size_t row = ((size_t)w * bpp + (size_t)c->unpack_align - 1) / (size_t)c->unpack_align * (size_t)c->unpack_align;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            const uint8_t *p = pixels + y * row + (size_t)x * bpp;
            unsigned a = p[bpp - 1];
            int bit = a >= 128;
            t->bits[(size_t)(y0 + y) * t->w + x0 + x] = (uint8_t)((a * 15u + 127u) / 255u);
            if (a != 0 && a != 255)
                t->binary = 0;
            if (a % 17u)
                t->a4exact = 0;
            if (bit && bpp > 1)
                for (unsigned k = 0; k + 1 < bpp; k++)
                    if (p[k] != 255)
                        t->white = 0, t->ok = 0;
        }
    t->gen = tex_gen_next++;
}

GL_API void GL_APIENTRY glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                                     GLint border, GLenum format, GLenum type, const void *pixels)
{
    CTX(c);
    if (target != GL_TEXTURE_2D) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (width < 0 || height < 0 || border != 0 || level < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if ((GLenum)internalformat != format) {
        sgl_error(c, GL_INVALID_OPERATION);
        return;
    }
    if (!c->tex_hw || level > 0) {   /* no texture in the hardware; mipmap levels are not used (nearest of level 0) */
        if (!c->tex_hw)
            ignored(c);
        return;
    }
    struct sgl_tex *t = sgl_tex_get(c, c->tex_bound, 1);
    if (!t) {
        sgl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    free(t->bits);
    t->bits = NULL;
    t->w = (unsigned)width, t->h = (unsigned)height;
    t->ok = 0, t->white = 0, t->binary = 1, t->a4exact = 1;
    t->gen = tex_gen_next++;
    unsigned wb = 1u << c->tex_wbits, hb = 1u << c->tex_hbits;
    int pow2 = width > 0 && height > 0 && !(width & (width - 1)) && !(height & (height - 1));
    if (!tex_bytes(format) || type != GL_UNSIGNED_BYTE || !pow2 || t->w > wb || t->h > hb)
        return;   /* drawn without the texture (counted in the draw call) */
    t->bits = calloc((size_t)t->w * t->h, 1);
    if (!t->bits) {
        sgl_error(c, GL_OUT_OF_MEMORY);
        return;
    }
    t->ok = 1;
    t->white = tex_bytes(format) > 1;
    if (pixels)
        tex_store(c, t, 0, 0, t->w, t->h, format, pixels);
}

GL_API void GL_APIENTRY glTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                                        GLsizei height, GLenum format, GLenum type, const void *pixels)
{
    CTX(c);
    if (target != GL_TEXTURE_2D) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (!c->tex_hw) {
        ignored(c);
        return;
    }
    struct sgl_tex *t = sgl_tex_get(c, c->tex_bound, 0);
    if (level > 0 || !t || !t->bits || width < 0 || height < 0 || xoffset < 0 || yoffset < 0 ||
        (unsigned)xoffset + (unsigned)width > t->w || (unsigned)yoffset + (unsigned)height > t->h) {
        if (level >= 0 && t && t->bits && width >= 0 && height >= 0)
            sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (!tex_bytes(format) || type != GL_UNSIGNED_BYTE) {
        t->ok = 0;
        return;
    }
    if (pixels && width && height)
        tex_store(c, t, (unsigned)xoffset, (unsigned)yoffset, (unsigned)width, (unsigned)height, format, pixels);
}

GL_API void GL_APIENTRY glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                               GLsizei height, GLint border, GLsizei imageSize, const void *data)
{
    CTX(c);
    (void)target, (void)level, (void)width, (void)height, (void)border, (void)imageSize, (void)data;
    (void)internalformat;
    sgl_error(c, GL_INVALID_ENUM);   /* no compressed formats (NUM_COMPRESSED_TEXTURE_FORMATS 0) */
    ignored(c);
}

GL_API void GL_APIENTRY glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset,
                                                  GLsizei width, GLsizei height, GLenum format, GLsizei imageSize,
                                                  const void *data)
{
    CTX(c);
    (void)target, (void)level, (void)xoffset, (void)yoffset, (void)width, (void)height, (void)format;
    (void)imageSize, (void)data;
    sgl_error(c, GL_INVALID_ENUM);
    ignored(c);
}

GL_API void GL_APIENTRY glCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y,
                                         GLsizei width, GLsizei height, GLint border)
{
    CTX(c);
    (void)target, (void)level, (void)internalformat, (void)x, (void)y, (void)width, (void)height, (void)border;
    ignored(c);
}

GL_API void GL_APIENTRY glCopyTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x,
                                            GLint y, GLsizei width, GLsizei height)
{
    CTX(c);
    (void)target, (void)level, (void)xoffset, (void)yoffset, (void)x, (void)y, (void)width, (void)height;
    ignored(c);
}

static void tex_parameter(struct sgl_ctx *c, GLenum target, GLenum pname, GLint param)
{
    if (!c->tex_hw)
        ignored(c);
    if (target != GL_TEXTURE_2D) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    struct sgl_tex *t = sgl_tex_get(c, c->tex_bound, 1);
    switch (pname) {
    case GL_TEXTURE_WRAP_S:
    case GL_TEXTURE_WRAP_T:
        if (param != GL_REPEAT && param != GL_CLAMP_TO_EDGE) {
            sgl_error(c, GL_INVALID_ENUM);
            return;
        }
        if (t)
            *(pname == GL_TEXTURE_WRAP_S ? &t->wrap_s : &t->wrap_t) = (GLenum)param;
        return;
    case GL_TEXTURE_MIN_FILTER:
    case GL_TEXTURE_MAG_FILTER:
        /* nearest of level 0; a linear filter is approximated */
        if (param != GL_NEAREST && param != GL_NEAREST_MIPMAP_NEAREST && c->tex_hw)
            c->st.fallback++;
        return;
    default:
        ignored(c);
        return;
    }
}

GL_API void GL_APIENTRY glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    CTX(c);
    tex_parameter(c, target, pname, param);
}
GL_API void GL_APIENTRY glTexParameteriv(GLenum target, GLenum pname, const GLint *params)
{
    CTX(c);
    tex_parameter(c, target, pname, params[0]);
}
GL_API void GL_APIENTRY glTexParameterx(GLenum target, GLenum pname, GLfixed param)
{
    CTX(c);
    tex_parameter(c, target, pname, (GLint)param);   /* enum values, not fixed point */
}
GL_API void GL_APIENTRY glTexParameterxv(GLenum target, GLenum pname, const GLfixed *params)
{
    CTX(c);
    tex_parameter(c, target, pname, (GLint)params[0]);
}

static void tex_env(struct sgl_ctx *c, GLenum target, GLenum pname, GLint param)
{
    if (!c->tex_hw)
        ignored(c);
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE) {
        switch (param) {
        case GL_MODULATE: case GL_REPLACE: case GL_DECAL: case GL_BLEND: case GL_ADD: case GL_COMBINE:
            c->tex_env = (GLenum)param;
            return;
        default:
            sgl_error(c, GL_INVALID_ENUM);
            return;
        }
    }
    ignored(c);
}

GL_API void GL_APIENTRY glTexEnvi(GLenum target, GLenum pname, GLint param)
{
    CTX(c);
    tex_env(c, target, pname, param);
}
GL_API void GL_APIENTRY glTexEnviv(GLenum target, GLenum pname, const GLint *params)
{
    CTX(c);
    tex_env(c, target, pname, params[0]);
}
GL_API void GL_APIENTRY glTexEnvx(GLenum target, GLenum pname, GLfixed param)
{
    CTX(c);
    tex_env(c, target, pname, (GLint)param);
}
GL_API void GL_APIENTRY glTexEnvxv(GLenum target, GLenum pname, const GLfixed *params)
{
    CTX(c);
    tex_env(c, target, pname, (GLint)params[0]);
}
GL_API void GL_APIENTRY glGetTexEnviv(GLenum target, GLenum pname, GLint *params)
{
    CTX(c);
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE) {
        params[0] = (GLint)c->tex_env;
        return;
    }
    params[0] = 0;
    ignored(c);
}
GL_API void GL_APIENTRY glGetTexEnvxv(GLenum target, GLenum pname, GLfixed *params)
{
    CTX(c);
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE) {
        params[0] = (GLfixed)c->tex_env;
        return;
    }
    params[0] = 0;
    ignored(c);
}
GL_API void GL_APIENTRY glGetTexParameteriv(GLenum target, GLenum pname, GLint *params)
{
    CTX(c);
    struct sgl_tex *t = sgl_tex_get(c, c->tex_bound, 0);
    if (target == GL_TEXTURE_2D && (pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T)) {
        params[0] = (GLint)(!t ? GL_REPEAT : pname == GL_TEXTURE_WRAP_S ? t->wrap_s : t->wrap_t);
        return;
    }
    params[0] = 0;
    ignored(c);
}
GL_API void GL_APIENTRY glGetTexParameterxv(GLenum target, GLenum pname, GLfixed *params)
{
    GLint v = 0;
    glGetTexParameteriv(target, pname, &v);
    params[0] = (GLfixed)v;
}

/* ------------------------------------------- stencil, logic op, misc -- */

GL_API void GL_APIENTRY glStencilFunc(GLenum func, GLint ref, GLuint mask)
{
    CTX(c);
    switch (func) {
    case GL_NEVER: case GL_LESS: case GL_EQUAL: case GL_LEQUAL:
    case GL_GREATER: case GL_NOTEQUAL: case GL_GEQUAL: case GL_ALWAYS:
        c->stencil_func = func; c->stencil_ref = ref; c->stencil_value_mask = mask; return;
    default: sgl_error(c, GL_INVALID_ENUM); return;
    }
}
GL_API void GL_APIENTRY glStencilMask(GLuint mask)
{
    CTX(c);
    c->stencil_write_mask = mask;
}
GL_API void GL_APIENTRY glStencilOp(GLenum fail, GLenum zfail, GLenum zpass)
{
    CTX(c);
    GLenum ops[] = { fail, zfail, zpass };
    for (unsigned i = 0; i < 3; i++)
        switch (ops[i]) {
        case GL_KEEP: case GL_ZERO: case GL_REPLACE: case GL_INVERT: break;
        case GL_INCR: case GL_DECR: break;
        default: sgl_error(c, GL_INVALID_ENUM); return;
        }
    c->stencil_fail = fail; c->stencil_zfail = zfail; c->stencil_zpass = zpass;
}
GL_API void GL_APIENTRY glLogicOp(GLenum opcode)
{
    CTX(c);
    if (opcode < GL_CLEAR || opcode > GL_SET) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->logic_op = opcode;
}
GL_API void GL_APIENTRY glSampleCoveragex(GLclampx value, GLboolean invert)
{
    CTX(c);
    (void)value, (void)invert;
    ignored(c);
}
GL_API void GL_APIENTRY glSampleCoverage(GLfloat value, GLboolean invert)
{
    CTX(c);
    (void)value, (void)invert;
    ignored(c);
}

GL_API void GL_APIENTRY glPixelStorei(GLenum pname, GLint param)
{
    CTX(c);
    if (param != 1 && param != 2 && param != 4 && param != 8) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (pname == GL_PACK_ALIGNMENT)
        c->pack_align = param;
    else if (pname == GL_UNPACK_ALIGNMENT)
        c->unpack_align = param;
    else
        sgl_error(c, GL_INVALID_ENUM);
}

/* -------------------------------------------------------------- queries -- */

static const GLubyte *str_vendor = (const GLubyte *)"OHRZ";
static const GLubyte *str_version = (const GLubyte *)"OpenGL ES-CL 1.1 sgpuGL";
static const GLubyte *str_ext = (const GLubyte *)"GL_SGPU_frame_stats GL_OES_read_format";

GL_API const GLubyte *GL_APIENTRY glGetString(GLenum name)
{
    struct sgl_ctx *c = sgl_cur;
    switch (name) {
    case GL_VENDOR: return str_vendor;
    case GL_RENDERER:
        return (const GLubyte *)(c && c->xf_on ? "SGPU (sgpuGL hardware transform available)" :
                                                "SGPU (sgpuGL software transform)");
    case GL_VERSION: return str_version;
    case GL_EXTENSIONS: return str_ext;
    default: sgl_error(c, GL_INVALID_ENUM); return NULL;
    }
}

/* the value kinds of the generic query */
enum { K_INT, K_FIX, K_BOOL, K_ENUM };

/* returns the number of values (0: unknown pname); v gets the values, *kind the kind */
static int get_state(struct sgl_ctx *c, GLenum p, int64_t v[16], int *kind)
{
    *kind = K_INT;
    int ok;
    uint32_t b = cap_bit(p, &ok);
    if (ok) {
        *kind = K_BOOL;
        v[0] = (c->en & b) != 0;
        return 1;
    }
    switch (p) {
    case GL_MAX_LIGHTS: v[0] = SGL_LIGHTS; return 1;
    case GL_MAX_CLIP_PLANES: v[0] = 1; return 1;
    case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = SGL_MV_DEPTH; return 1;
    case GL_MAX_PROJECTION_STACK_DEPTH: v[0] = SGL_PROJ_DEPTH; return 1;
    case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = SGL_TEX_DEPTH; return 1;
    case GL_MAX_TEXTURE_UNITS: v[0] = c->strict ? 0 : 2; return 1;
    case GL_MAX_TEXTURE_SIZE:   /* D3: each square size fits the one-bit texture (wider images up to 2^tex_wbits) */
        v[0] = c->tex_hw ? 1 << (c->tex_wbits < c->tex_hbits ? c->tex_wbits : c->tex_hbits) : 0;
        return 1;
    case GL_SUBPIXEL_BITS: v[0] = 4; return 1;
    case GL_MAX_VIEWPORT_DIMS: v[0] = c->W, v[1] = c->H; return 2;
    case GL_RED_BITS: case GL_GREEN_BITS: case GL_BLUE_BITS: v[0] = 8; return 1;
    case GL_ALPHA_BITS: v[0] = c->overlay ? 8 : 0; return 1;
    case GL_DEPTH_BITS: v[0] = 16; return 1;
    case GL_STENCIL_BITS: v[0] = c->stencil_hw ? (GLint)c->stencil_bits : 0; return 1;
    case GL_SAMPLE_BUFFERS: case GL_SAMPLES: v[0] = 0; return 1;
    case GL_NUM_COMPRESSED_TEXTURE_FORMATS: v[0] = 0; return 1;
    case GL_COMPRESSED_TEXTURE_FORMATS: return 0;
    case GL_IMPLEMENTATION_COLOR_READ_TYPE_OES: *kind = K_ENUM; v[0] = GL_UNSIGNED_BYTE; return 1;
    case GL_IMPLEMENTATION_COLOR_READ_FORMAT_OES: *kind = K_ENUM; v[0] = GL_RGBA; return 1;
    case GL_ALIASED_POINT_SIZE_RANGE: case GL_ALIASED_LINE_WIDTH_RANGE:
        *kind = K_FIX; v[0] = 65536, v[1] = 64 * 65536; return 2;
    case GL_SMOOTH_POINT_SIZE_RANGE: case GL_SMOOTH_LINE_WIDTH_RANGE:
        *kind = K_FIX; v[0] = 65536, v[1] = 65536; return 2;
    case GL_VIEWPORT: for (int i = 0; i < 4; i++) v[i] = c->vp[i]; return 4;
    case GL_SCISSOR_BOX: for (int i = 0; i < 4; i++) v[i] = c->sc[i]; return 4;
    case GL_DEPTH_RANGE: *kind = K_FIX; v[0] = c->dnear, v[1] = c->dfar; return 2;
    case GL_COLOR_CLEAR_VALUE: *kind = K_FIX; for (int i = 0; i < 4; i++) v[i] = c->clear_color[i]; return 4;
    case GL_DEPTH_CLEAR_VALUE: *kind = K_FIX; v[0] = c->clear_depth; return 1;
    case GL_STENCIL_CLEAR_VALUE: v[0] = c->clear_stencil; return 1;
    case GL_CURRENT_COLOR: *kind = K_FIX; for (int i = 0; i < 4; i++) v[i] = c->cur_color[i]; return 4;
    case GL_CURRENT_NORMAL: *kind = K_FIX; for (int i = 0; i < 3; i++) v[i] = c->cur_normal[i]; return 3;
    case GL_CURRENT_TEXTURE_COORDS:
        *kind = K_FIX; for (int i = 0; i < 4; i++) v[i] = c->cur_tex[c->active_tex - GL_TEXTURE0][i]; return 4;
    case GL_MATRIX_MODE: *kind = K_ENUM; v[0] = c->mmode; return 1;
    case GL_MODELVIEW_MATRIX: *kind = K_FIX; for (int i = 0; i < 16; i++) v[i] = c->mv[c->mv_top][i]; return 16;
    case GL_PROJECTION_MATRIX: *kind = K_FIX; for (int i = 0; i < 16; i++) v[i] = c->proj[c->proj_top][i]; return 16;
    case GL_TEXTURE_MATRIX: *kind = K_FIX; for (int i = 0; i < 16; i++) v[i] = c->tex[c->tex_top][i]; return 16;
    case GL_MODELVIEW_STACK_DEPTH: v[0] = c->mv_top + 1; return 1;
    case GL_PROJECTION_STACK_DEPTH: v[0] = c->proj_top + 1; return 1;
    case GL_TEXTURE_STACK_DEPTH: v[0] = c->tex_top + 1; return 1;
    case GL_CULL_FACE_MODE: *kind = K_ENUM; v[0] = c->cull_face; return 1;
    case GL_FRONT_FACE: *kind = K_ENUM; v[0] = c->front_face; return 1;
    case GL_SHADE_MODEL: *kind = K_ENUM; v[0] = c->shade; return 1;
    case GL_DEPTH_FUNC: *kind = K_ENUM; v[0] = c->depth_func; return 1;
    case GL_DEPTH_WRITEMASK: *kind = K_BOOL; v[0] = c->depth_mask; return 1;
    case GL_BLEND_SRC: *kind = K_ENUM; v[0] = c->blend_src; return 1;
    case GL_BLEND_DST: *kind = K_ENUM; v[0] = c->blend_dst; return 1;
    case GL_ALPHA_TEST_FUNC: *kind = K_ENUM; v[0] = c->alpha_func; return 1;
    case GL_ALPHA_TEST_REF: *kind = K_FIX; v[0] = c->alpha_ref; return 1;
    case GL_COLOR_WRITEMASK: *kind = K_BOOL; for (int i = 0; i < 4; i++) v[i] = c->cmask[i]; return 4;
    case GL_LIGHT_MODEL_AMBIENT: *kind = K_FIX; for (int i = 0; i < 4; i++) v[i] = c->lm_amb[i]; return 4;
    case GL_LIGHT_MODEL_TWO_SIDE: *kind = K_BOOL; v[0] = c->two_side; return 1;
    case GL_ARRAY_BUFFER_BINDING: v[0] = c->array_buffer; return 1;
    case GL_ELEMENT_ARRAY_BUFFER_BINDING: v[0] = c->element_buffer; return 1;
    case GL_VERTEX_ARRAY_SIZE: v[0] = c->va.size; return 1;
    case GL_VERTEX_ARRAY_TYPE: *kind = K_ENUM; v[0] = c->va.type; return 1;
    case GL_VERTEX_ARRAY_STRIDE: v[0] = c->va.stride; return 1;
    case GL_VERTEX_ARRAY_BUFFER_BINDING: v[0] = c->va.buffer; return 1;
    case GL_NORMAL_ARRAY_TYPE: *kind = K_ENUM; v[0] = c->na.type; return 1;
    case GL_NORMAL_ARRAY_STRIDE: v[0] = c->na.stride; return 1;
    case GL_NORMAL_ARRAY_BUFFER_BINDING: v[0] = c->na.buffer; return 1;
    case GL_COLOR_ARRAY_SIZE: v[0] = c->ca.size; return 1;
    case GL_COLOR_ARRAY_TYPE: *kind = K_ENUM; v[0] = c->ca.type; return 1;
    case GL_COLOR_ARRAY_STRIDE: v[0] = c->ca.stride; return 1;
    case GL_COLOR_ARRAY_BUFFER_BINDING: v[0] = c->ca.buffer; return 1;
    case GL_TEXTURE_COORD_ARRAY_SIZE: v[0] = c->ta[c->client_tex - GL_TEXTURE0].size; return 1;
    case GL_TEXTURE_COORD_ARRAY_TYPE: *kind = K_ENUM; v[0] = c->ta[c->client_tex - GL_TEXTURE0].type; return 1;
    case GL_TEXTURE_COORD_ARRAY_STRIDE: v[0] = c->ta[c->client_tex - GL_TEXTURE0].stride; return 1;
    case GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING: v[0] = c->ta[c->client_tex - GL_TEXTURE0].buffer; return 1;
    case GL_VERTEX_ARRAY: *kind = K_BOOL; v[0] = c->va.enabled; return 1;
    case GL_NORMAL_ARRAY: *kind = K_BOOL; v[0] = c->na.enabled; return 1;
    case GL_COLOR_ARRAY: *kind = K_BOOL; v[0] = c->ca.enabled; return 1;
    case GL_TEXTURE_COORD_ARRAY: *kind = K_BOOL; v[0] = c->ta[c->client_tex - GL_TEXTURE0].enabled; return 1;
    case GL_POINT_SIZE: *kind = K_FIX; v[0] = c->point_size; return 1;
    case GL_LINE_WIDTH: *kind = K_FIX; v[0] = c->line_width; return 1;
    case GL_POLYGON_OFFSET_FACTOR: *kind = K_FIX; v[0] = c->poly_factor; return 1;
    case GL_POLYGON_OFFSET_UNITS: *kind = K_FIX; v[0] = c->poly_units; return 1;
    case GL_ACTIVE_TEXTURE: *kind = K_ENUM; v[0] = c->active_tex; return 1;
    case GL_CLIENT_ACTIVE_TEXTURE: *kind = K_ENUM; v[0] = c->client_tex; return 1;
    case GL_TEXTURE_BINDING_2D: v[0] = c->tex_bound; return 1;
    case GL_PACK_ALIGNMENT: v[0] = c->pack_align; return 1;
    case GL_UNPACK_ALIGNMENT: v[0] = c->unpack_align; return 1;
    case GL_PERSPECTIVE_CORRECTION_HINT: *kind = K_ENUM; v[0] = c->hint_persp; return 1;
    case GL_POINT_SMOOTH_HINT: *kind = K_ENUM; v[0] = c->hint_point; return 1;
    case GL_LINE_SMOOTH_HINT: *kind = K_ENUM; v[0] = c->hint_line; return 1;
    case GL_FOG_HINT: *kind = K_ENUM; v[0] = c->hint_fog; return 1;
    case GL_GENERATE_MIPMAP_HINT: *kind = K_ENUM; v[0] = c->hint_mipmap; return 1;
    case GL_FOG_MODE: *kind = K_ENUM; v[0] = c->fog_mode; return 1;
    case GL_FOG_DENSITY: *kind = K_FIX; v[0] = c->fog_density; return 1;
    case GL_FOG_START: *kind = K_FIX; v[0] = c->fog_start; return 1;
    case GL_FOG_END: *kind = K_FIX; v[0] = c->fog_end; return 1;
    case GL_FOG_COLOR: *kind = K_FIX; for (int i = 0; i < 4; i++) v[i] = c->fog_color[i]; return 4;
    case GL_STENCIL_FUNC: *kind = K_ENUM; v[0] = c->stencil_func; return 1;
    case GL_STENCIL_VALUE_MASK: *kind = K_INT; v[0] = (GLint)c->stencil_value_mask; return 1;
    case GL_STENCIL_WRITEMASK: *kind = K_INT; v[0] = (GLint)c->stencil_write_mask; return 1;
    case GL_STENCIL_REF: v[0] = c->stencil_ref; return 1;
    case GL_STENCIL_FAIL: *kind = K_ENUM; v[0] = c->stencil_fail; return 1;
    case GL_STENCIL_PASS_DEPTH_FAIL: *kind = K_ENUM; v[0] = c->stencil_zfail; return 1;
    case GL_STENCIL_PASS_DEPTH_PASS: *kind = K_ENUM; v[0] = c->stencil_zpass; return 1;
    case GL_LOGIC_OP_MODE: *kind = K_ENUM; v[0] = c->logic_op; return 1;
    case GL_SAMPLE_COVERAGE_VALUE: *kind = K_FIX; v[0] = 65536; return 1;
    case GL_SAMPLE_COVERAGE_INVERT: *kind = K_BOOL; v[0] = 0; return 1;
    case GL_POINT_SIZE_MIN: *kind = K_FIX; v[0] = c->point_min; return 1;
    case GL_POINT_SIZE_MAX: *kind = K_FIX; v[0] = c->point_max; return 1;
    case GL_POINT_FADE_THRESHOLD_SIZE: *kind = K_FIX; v[0] = c->point_fade; return 1;
    case GL_POINT_DISTANCE_ATTENUATION: *kind = K_FIX; for (int i = 0; i < 3; i++) v[i] = c->point_att[i]; return 3;
    default: return -1;
    }
}

static int get_check(struct sgl_ctx *c, GLenum p, int64_t v[16], int *kind)
{
    int n = get_state(c, p, v, kind);
    if (n < 0)
        sgl_error(c, GL_INVALID_ENUM);
    return n;
}

GL_API void GL_APIENTRY glGetIntegerv(GLenum pname, GLint *data)
{
    CTX(c);
    int64_t v[16];
    int kind, n = get_check(c, pname, v, &kind);
    for (int i = 0; i < n; i++)
        data[i] = kind == K_FIX ? (GLint)((v[i] + (v[i] >= 0 ? 0x8000 : -0x8000)) / 65536) : (GLint)v[i];
}

GL_API void GL_APIENTRY glGetFixedv(GLenum pname, GLfixed *data)
{
    CTX(c);
    int64_t v[16];
    int kind, n = get_check(c, pname, v, &kind);
    for (int i = 0; i < n; i++)
        data[i] = kind == K_FIX ? (GLfixed)v[i] : kind == K_BOOL ? (v[i] ? 65536 : 0) : (GLfixed)(v[i] * 65536);
}

GL_API void GL_APIENTRY glGetBooleanv(GLenum pname, GLboolean *data)
{
    CTX(c);
    int64_t v[16];
    int kind, n = get_check(c, pname, v, &kind);
    for (int i = 0; i < n; i++)
        data[i] = v[i] ? GL_TRUE : GL_FALSE;
}

#ifdef SGPUGL_FLOAT_API
GL_API void GL_APIENTRY glGetFloatv(GLenum pname, GLfloat *data)
{
    CTX(c);
    int64_t v[16];
    int kind, n = get_check(c, pname, v, &kind);
    for (int i = 0; i < n; i++)
        data[i] = kind == K_FIX ? (GLfloat)((double)v[i] / 65536.0) : (GLfloat)v[i];
}
#endif

GL_API void GL_APIENTRY sgpuGetFrameStats(struct sgpu_frame_stats *s)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c) {
        memset(s, 0, sizeof *s);
        return;
    }
    *s = c->last;
}
