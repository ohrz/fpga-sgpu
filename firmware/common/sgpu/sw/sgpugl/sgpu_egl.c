/* -----------------------------------------------------------------------------
 * File       : sgpu_egl.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: EGL 1.4 subset of sgpuGL: one display, two configurations
 *              (1: RGB888 with depth 16, the SGPU output over the video
 *              input is opaque; 2: ARGB8888 with depth 16, the overlay:
 *              EGL_ALPHA_SIZE 8, the destination alpha is the transparency
 *              over the video input), one window surface (the screen of the
 *              back end; the native window is not used), OpenGL ES 1.x
 *              contexts. eglSwapBuffers gives the entries of the frame to the
 *              back end (gl_backend.h).
 *
 *              The back end comes from SGPU_BACKEND (ref, sw, hw, hwsim,
 *              null). Without the variable: the SGPU through UIO if it
 *              opens (with the transform and light unit if CAPS bit 7 and
 *              CAPS2 report it), else ref. sw: the SGPU with the software
 *              transform (also if the bitstream has the unit); hw: the SGPU
 *              with the unit (a message and the software transform if the
 *              bitstream does not have it); hwsim: the host model of the
 *              unit (gl_backend_hw.c). SGPU_CAPS: with ref and
 *              null the CAPS value, with sw a mask (AND) for the CAPS of the
 *              bitstream (for the test of the fall backs on the board).
 * -------------------------------------------------------------------------- */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"
#include "gl_backend_hw.h"

#define DPY ((EGLDisplay)(uintptr_t)1)

struct egl_cfg {
    EGLint id, alpha;
};

static const struct egl_cfg cfgs[2] = { { 1, 0 }, { 2, 8 } };

struct egl_surf {
    const struct egl_cfg *cfg;
    EGLint w, h;
};

static EGLint egl_err = EGL_SUCCESS;
static int egl_init;
static struct sgl_backend *be;
static unsigned be_w, be_h;
static uint32_t be_caps;
static int be_xf = -1;   /* transform and light unit: -1 if CAPS reports it, 0 no, 1 yes (SGPU_BACKEND=hw) */
static struct egl_surf *cur_surf;

int sgpuHasHardwareHud(void)
{
    return sgl_cur && be && be->hud && (be_caps & SGPU_CAPS_HUD);
}

int sgpuSetHudMask(unsigned x, unsigned y, const uint32_t mask[SGPU_HUD_WORDS])
{
    if (!sgpuHasHardwareHud() || x > 8191 || y > 8191)
        return -1;
    return be->hud(be, x, y, mask);
}

static EGLBoolean fail(EGLint e)
{
    egl_err = e;
    return EGL_FALSE;
}

static const struct egl_cfg *cfg_of(EGLConfig c)
{
    for (int i = 0; i < 2; i++)
        if (c == (EGLConfig)&cfgs[i])
            return &cfgs[i];
    return NULL;
}

EGLAPI EGLint EGLAPIENTRY eglGetError(void)
{
    EGLint e = egl_err;
    egl_err = EGL_SUCCESS;
    return e;
}

EGLAPI EGLDisplay EGLAPIENTRY eglGetDisplay(EGLNativeDisplayType display_id)
{
    (void)display_id;
    return DPY;
}

static struct sgl_backend *open_backend(const char *name)
{
    struct sgl_backend *b = NULL;
    if (!strcmp(name, "ref"))
        b = sgl_backend_ref();
    else if (!strcmp(name, "null"))
        b = sgl_backend_null();
    else if (!strcmp(name, "sw"))
        b = sgl_backend_sw();
    else if (!strcmp(name, "hwsim"))
        b = sgl_backend_hwsim();
    if (b && b->init(b, &be_w, &be_h, &be_caps) == 0)
        return b;
    return NULL;
}

EGLAPI EGLBoolean EGLAPIENTRY eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (!egl_init) {
        const char *n = getenv("SGPU_BACKEND");
        if (n && *n) {
            be_xf = !strcmp(n, "sw") ? 0 : !strcmp(n, "hw") ? 1 : -1;
            be = open_backend(be_xf == 1 ? "sw" : n);
        } else {
            be = open_backend("sw");
            if (!be)
                be = open_backend("ref");
        }
        if (!be) {
            fprintf(stderr, "sgpuGL: back end %s does not open\n", n ? n : "sw/ref");
            return fail(EGL_NOT_INITIALIZED);
        }
        if (!(be_caps & SGPU_CAPS_HW_XFORM))
            be->caps2 = 0;
        if (be_xf == 1 && !be->caps2)
            fprintf(stderr, "sgpuGL: hardware transform and light unavailable (CAPS %08x), using the CPU\n", be_caps);
        if (getenv("SGPU_VERBOSE"))
            fprintf(stderr, "sgpuGL: back end %s, %ux%u, CAPS %08x\n", be->name, be_w, be_h, be_caps);
        egl_init = 1;
    }
    if (major)
        *major = 1;
    if (minor)
        *minor = 4;
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglTerminate(EGLDisplay dpy)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (egl_init && be) {
        be->term(be);
        be = NULL;
    }
    egl_init = 0;
    return EGL_TRUE;
}

EGLAPI const char *EGLAPIENTRY eglQueryString(EGLDisplay dpy, EGLint name)
{
    if (dpy != DPY) {
        fail(EGL_BAD_DISPLAY);
        return NULL;
    }
    switch (name) {
    case EGL_VENDOR: return "OHRZ";
    case EGL_VERSION: return "1.4 sgpuGL";
    case EGL_EXTENSIONS: return "";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    default: fail(EGL_BAD_PARAMETER); return NULL;
    }
}

static int cfg_attrib(const struct egl_cfg *c, EGLint a, EGLint *v)
{
    switch (a) {
    case EGL_BUFFER_SIZE: *v = c->alpha ? 32 : 24; return 1;
    case EGL_RED_SIZE: case EGL_GREEN_SIZE: case EGL_BLUE_SIZE: *v = 8; return 1;
    case EGL_ALPHA_SIZE: *v = c->alpha; return 1;
    case EGL_DEPTH_SIZE: *v = 16; return 1;
    case EGL_STENCIL_SIZE:
        *v = !be || !(be->raster_caps3 & SGPU_CAPS3_STENCIL) ? 0 :
             SGPU_CAPS3_STENCIL_BITS(be->raster_caps3) > 1 && be->stencil_table ?
             (EGLint)SGPU_CAPS3_STENCIL_BITS(be->raster_caps3) : 1;
        return 1;
    case EGL_SAMPLES: case EGL_SAMPLE_BUFFERS: case EGL_LUMINANCE_SIZE:
    case EGL_ALPHA_MASK_SIZE: case EGL_LEVEL: case EGL_NATIVE_VISUAL_ID: case EGL_NATIVE_VISUAL_TYPE:
    case EGL_TRANSPARENT_RED_VALUE: case EGL_TRANSPARENT_GREEN_VALUE: case EGL_TRANSPARENT_BLUE_VALUE:
    case EGL_MIN_SWAP_INTERVAL: case EGL_BIND_TO_TEXTURE_RGB: case EGL_BIND_TO_TEXTURE_RGBA:
        *v = 0; return 1;
    case EGL_MAX_SWAP_INTERVAL: *v = 1; return 1;
    case EGL_CONFIG_ID: *v = c->id; return 1;
    case EGL_CONFIG_CAVEAT: *v = EGL_NONE; return 1;
    case EGL_COLOR_BUFFER_TYPE: *v = EGL_RGB_BUFFER; return 1;
    case EGL_SURFACE_TYPE: *v = EGL_WINDOW_BIT | EGL_PBUFFER_BIT; return 1;
    case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT: *v = EGL_OPENGL_ES_BIT; return 1;
    case EGL_NATIVE_RENDERABLE: *v = EGL_FALSE; return 1;
    case EGL_TRANSPARENT_TYPE: *v = EGL_NONE; return 1;
    case EGL_MAX_PBUFFER_WIDTH: *v = (EGLint)be_w; return 1;
    case EGL_MAX_PBUFFER_HEIGHT: *v = (EGLint)be_h; return 1;
    case EGL_MAX_PBUFFER_PIXELS: *v = (EGLint)(be_w * be_h); return 1;
    default: return 0;
    }
}

EGLAPI EGLBoolean EGLAPIENTRY eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint config_size, EGLint *num_config)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (!num_config)
        return fail(EGL_BAD_PARAMETER);
    EGLint n = 0;
    for (int i = 0; i < 2; i++)
        if (!configs)
            n++;
        else if (n < config_size)
            configs[n++] = (EGLConfig)&cfgs[i];
    *num_config = n;
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list, EGLConfig *configs,
                                              EGLint config_size, EGLint *num_config)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (!num_config)
        return fail(EGL_BAD_PARAMETER);
    int ok[2] = { 1, 1 };
    for (const EGLint *a = attrib_list; a && a[0] != EGL_NONE; a += 2) {
        EGLint want = a[1];
        if (want == EGL_DONT_CARE)
            continue;
        for (int i = 0; i < 2; i++) {
            EGLint v;
            if (!cfg_attrib(&cfgs[i], a[0], &v)) {
                if (a[0] == EGL_MATCH_NATIVE_PIXMAP)
                    continue;
                return fail(EGL_BAD_ATTRIBUTE);
            }
            switch (a[0]) {
            case EGL_SURFACE_TYPE: case EGL_RENDERABLE_TYPE: case EGL_CONFORMANT:
                ok[i] &= (v & want) == want;
                break;
            case EGL_CONFIG_ID: case EGL_COLOR_BUFFER_TYPE: case EGL_CONFIG_CAVEAT: case EGL_TRANSPARENT_TYPE:
            case EGL_NATIVE_RENDERABLE: case EGL_LEVEL:
                ok[i] &= v == want;
                break;
            case EGL_MAX_PBUFFER_WIDTH: case EGL_MAX_PBUFFER_HEIGHT: case EGL_MAX_PBUFFER_PIXELS:
            case EGL_NATIVE_VISUAL_ID:
                break;   /* ignored for the selection (EGL 1.4 table 3.4) */
            default:
                ok[i] &= v >= want;   /* the minimum sizes */
                break;
            }
        }
    }
    EGLint n = 0;
    for (int i = 0; i < 2; i++) {
        if (!ok[i])
            continue;
        if (!configs)
            n++;
        else if (n < config_size)
            configs[n++] = (EGLConfig)&cfgs[i];
    }
    *num_config = n;
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute, EGLint *value)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    const struct egl_cfg *c = cfg_of(config);
    if (!c)
        return fail(EGL_BAD_CONFIG);
    if (!cfg_attrib(c, attribute, value))
        return fail(EGL_BAD_ATTRIBUTE);
    return EGL_TRUE;
}

static EGLSurface new_surface(const struct egl_cfg *c, EGLint w, EGLint h)
{
    struct egl_surf *s = calloc(1, sizeof *s);
    if (!s) {
        fail(EGL_BAD_ALLOC);
        return EGL_NO_SURFACE;
    }
    s->cfg = c;
    s->w = w;
    s->h = h;
    return (EGLSurface)s;
}

EGLAPI EGLSurface EGLAPIENTRY eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, EGLNativeWindowType win,
                                                     const EGLint *attrib_list)
{
    (void)win, (void)attrib_list;
    if (dpy != DPY || !egl_init) {
        fail(dpy != DPY ? EGL_BAD_DISPLAY : EGL_NOT_INITIALIZED);
        return EGL_NO_SURFACE;
    }
    const struct egl_cfg *c = cfg_of(config);
    if (!c) {
        fail(EGL_BAD_CONFIG);
        return EGL_NO_SURFACE;
    }
    return new_surface(c, (EGLint)be_w, (EGLint)be_h);
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint *attrib_list)
{
    (void)attrib_list;
    /* the pbuffer is the screen of the back end (one surface size) */
    return eglCreateWindowSurface(dpy, config, (EGLNativeWindowType)0, NULL);
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig config, EGLNativePixmapType pixmap,
                                                     const EGLint *attrib_list)
{
    (void)dpy, (void)config, (void)pixmap, (void)attrib_list;
    fail(EGL_BAD_MATCH);
    return EGL_NO_SURFACE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglDestroySurface(EGLDisplay dpy, EGLSurface surface)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (surface == (EGLSurface)cur_surf)
        cur_surf = NULL;
    free(surface);
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint *value)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    struct egl_surf *s = surface;
    if (!s)
        return fail(EGL_BAD_SURFACE);
    switch (attribute) {
    case EGL_WIDTH: *value = s->w; break;
    case EGL_HEIGHT: *value = s->h; break;
    case EGL_CONFIG_ID: *value = s->cfg->id; break;
    case EGL_RENDER_BUFFER: *value = EGL_BACK_BUFFER; break;
    case EGL_SWAP_BEHAVIOR: *value = EGL_BUFFER_DESTROYED; break;
    default: return fail(EGL_BAD_ATTRIBUTE);
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint value)
{
    (void)dpy, (void)surface, (void)attribute, (void)value;
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglBindAPI(EGLenum api)
{
    return api == EGL_OPENGL_ES_API ? EGL_TRUE : fail(EGL_BAD_PARAMETER);
}

EGLAPI EGLenum EGLAPIENTRY eglQueryAPI(void) { return EGL_OPENGL_ES_API; }

/* the default state of OpenGL ES 1.1 (tables 6.4 to 6.25 of the specification) */
static void ctx_defaults(struct sgl_ctx *c)
{
    const GLfixed one = 65536;
    c->mmode = GL_MODELVIEW;
    sgl_mat_identity(c->mv[0]);
    sgl_mat_identity(c->proj[0]);
    sgl_mat_identity(c->tex[0]);
    c->dfar = one;
    c->en = SGL_E_DITHER | SGL_E_MULTISAMPLE;
    c->cull_face = GL_BACK;
    c->front_face = GL_CCW;
    c->shade = GL_SMOOTH;
    c->depth_func = GL_LESS;
    c->blend_src = GL_ONE;
    c->logic_op = GL_COPY;
    c->stencil_func = GL_ALWAYS;
    c->stencil_fail = c->stencil_zfail = c->stencil_zpass = GL_KEEP;
    c->stencil_value_mask = c->stencil_write_mask = ~0u;
    c->blend_dst = GL_ZERO;
    c->alpha_func = GL_ALWAYS;
    c->depth_mask = GL_TRUE;
    for (int i = 0; i < 4; i++)
        c->cmask[i] = GL_TRUE;
    c->clear_depth = one;
    c->line_width = c->point_size = one;
    c->point_max = 64 * one;   /* the largest aliased size (GL_ALIASED_POINT_SIZE_RANGE) */
    c->point_fade = one;
    c->point_att[0] = one;
    c->hint_persp = c->hint_point = c->hint_line = c->hint_fog = c->hint_mipmap = GL_DONT_CARE;
    c->fog_mode = GL_EXP;
    c->fog_density = one;
    c->fog_end = one;
    for (int i = 0; i < 4; i++)
        c->cur_color[i] = one;
    c->cur_normal[2] = one;
    c->cur_tex[0][3] = c->cur_tex[1][3] = one;
    for (int k = 0; k < SGL_LIGHTS; k++) {
        struct sgl_light *l = &c->light[k];
        l->amb[3] = one;
        for (int i = 0; i < 4; i++)
            l->dif[i] = l->spec[i] = k == 0 ? one : (i == 3 ? one : 0);
        l->pos[2] = one;
        l->sdir[2] = -one;
        l->scut = 180 * one;
        l->k0 = one;
    }
    const GLfixed p2 = 13107, p8 = 52429;   /* 0.2, 0.8 */
    for (int i = 0; i < 3; i++) {
        c->mat.amb[i] = p2;
        c->mat.dif[i] = p8;
        c->lm_amb[i] = p2;
    }
    c->mat.amb[3] = c->mat.dif[3] = c->mat.spec[3] = c->mat.em[3] = c->lm_amb[3] = one;
    c->active_tex = c->client_tex = GL_TEXTURE0;
    c->va.size = 4, c->va.type = GL_FIXED;
    c->na.size = 3, c->na.type = GL_FIXED;
    c->ca.size = 4, c->ca.type = GL_FIXED;
    c->ta[0].size = c->ta[1].size = 4, c->ta[0].type = c->ta[1].type = GL_FIXED;
    c->pa.size = 1, c->pa.type = GL_FIXED;
    c->pack_align = c->unpack_align = 4;
    c->tex_env = GL_MODULATE;
    c->order_hint = SGPU_ORDER_AUTO;
    c->xcfg = sgpu_xf_cfg_default();
    c->dirty = 1;
}

EGLAPI EGLContext EGLAPIENTRY eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context,
                                               const EGLint *attrib_list)
{
    (void)share_context;
    if (dpy != DPY) {
        fail(EGL_BAD_DISPLAY);
        return EGL_NO_CONTEXT;
    }
    if (!cfg_of(config)) {
        fail(EGL_BAD_CONFIG);
        return EGL_NO_CONTEXT;
    }
    for (const EGLint *a = attrib_list; a && a[0] != EGL_NONE; a += 2)
        if (a[0] == EGL_CONTEXT_CLIENT_VERSION && a[1] != 1) {
            fail(EGL_BAD_MATCH);
            return EGL_NO_CONTEXT;
        }
    struct sgl_ctx *c = calloc(1, sizeof *c);
    if (!c) {
        fail(EGL_BAD_ALLOC);
        return EGL_NO_CONTEXT;
    }
    ctx_defaults(c);
    const char *strict = getenv("SGPU_STRICT");
    c->strict = strict && !strcmp(strict, "1");
    c->vp[2] = -1;   /* set at the first eglMakeCurrent */
    c->egl_config_id = cfg_of(config)->id;
    return (EGLContext)c;
}

EGLAPI EGLBoolean EGLAPIENTRY eglDestroyContext(EGLDisplay dpy, EGLContext ctx)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    struct sgl_ctx *c = ctx;
    if (!c)
        return fail(EGL_BAD_CONTEXT);
    if (sgl_cur == c)
        sgl_cur = NULL;
    for (unsigned k = 0; k < SGL_MAX_BUFFERS; k++)
        free(c->buf[k].data);
    sgl_xf_cache_free(c);
    sgl_tex_free(c);
    free(c->list);
    free(c);
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint attribute, EGLint *value)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    struct sgl_ctx *c = ctx;
    if (!c)
        return fail(EGL_BAD_CONTEXT);
    if (!value)
        return fail(EGL_BAD_PARAMETER);
    switch (attribute) {
    case EGL_CONFIG_ID: *value = c->egl_config_id; break;
    case EGL_CONTEXT_CLIENT_TYPE: *value = EGL_OPENGL_ES_API; break;
    case EGL_CONTEXT_CLIENT_VERSION: *value = 1; break;
    case EGL_RENDER_BUFFER: *value = (c == sgl_cur && cur_surf) ? EGL_BACK_BUFFER : EGL_NONE; break;
    default: return fail(EGL_BAD_ATTRIBUTE);
    }
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (draw != read)
        return fail(EGL_BAD_MATCH);
    struct sgl_ctx *c = ctx;
    if (!c) {
        sgl_cur = NULL;
        cur_surf = NULL;
        return EGL_TRUE;
    }
    struct egl_surf *s = draw;
    if (!s)
        return fail(EGL_BAD_SURFACE);
    c->be = be;
    c->W = (unsigned)s->w;
    c->H = (unsigned)s->h;
    c->caps = be_caps;
    c->zfunc = be->zfunc;
    c->color_mask = !!(be->raster_caps2 & SGPU_CAPS2_COLOR_MASK);
    c->logic_hw = c->color_mask && (be->raster_caps2 & SGPU_CAPS2_LOGIC_OP);
    c->scissor_hw = c->color_mask && (be->raster_caps3 & SGPU_CAPS3_SCISSOR);
    c->stencil_hw = c->color_mask && (be->raster_caps3 & SGPU_CAPS3_STENCIL);
    c->stencil_bits = SGPU_CAPS3_STENCIL_BITS(be->raster_caps3) > 1 && be->stencil_table ?
                      SGPU_CAPS3_STENCIL_BITS(be->raster_caps3) : 1;
    c->blend_hw = !!(be->raster_caps3 & SGPU_CAPS3_BLEND);
    c->raster_hw = (be->raster_caps3 & SGPU_CAPS3_RASTER) && (c->caps & SGPU_CAPS_HW_SETUP);
    c->pack_hw = (be->raster_caps3 & SGPU_CAPS3_PACK_TRI) && (c->caps & SGPU_CAPS_HW_SETUP) &&
                 (c->caps & SGPU_CAPS_ZBUFFER) && (c->caps & SGPU_CAPS_GOURAUD);
    c->xf_raster = c->raster_hw && (be->raster_caps3 & SGPU_CAPS3_XF_RASTER);
    c->pofs_hw = (be->raster_caps3 & SGPU_CAPS3_POFS) && (c->caps & SGPU_CAPS_HW_SETUP) &&
                 (c->caps & SGPU_CAPS_TRI_ZG);
    c->tex_wbits = SGPU_CAPS3_TEX_WBITS(be->raster_caps3), c->tex_hbits = SGPU_CAPS3_TEX_HBITS(be->raster_caps3);
    c->tex_hw = (be->raster_caps3 & SGPU_CAPS3_TEXTURE) && (c->caps & SGPU_CAPS_GOURAUD) && be->texture &&
                c->tex_wbits >= 5 && c->tex_wbits + c->tex_hbits <= 18;
    c->tex_a4 = c->tex_hw && (be->raster_caps3 & SGPU_CAPS3_TEX_A4) && c->blend_hw;
    c->pat_hw = (be->raster_caps3 & SGPU_CAPS3_PATTERN) && (c->caps & SGPU_CAPS_GOURAUD);
    sgl_xf_init(c, be_xf == 0 ? 0u : be->caps2);
    c->xf_fog = c->light_spec_hw && (be->raster_caps3 & SGPU_CAPS3_XF_FOG);   /* the fog words are in the EXT block */
    c->xf_fog_exp = c->xf_fog && (be->raster_caps3 & SGPU_CAPS3_XF_FOG_EXP);
    c->xf_pofs = c->xf_raster && c->pofs_hw && (be->raster_caps3 & SGPU_CAPS3_XF_POFS);
    if (!c->xf_on)
        c->xf_raster = c->xf_fog = c->xf_fog_exp = c->xf_pofs = 0;
    else
    {
        const char *cp = getenv("SGPU_XF_COPY");   /* 0: no copy descriptors */
        sgl_xf_set_caps3(c, c->xf_raster, c->xf_fog, c->xf_fog_exp, c->xf_pofs,
                         (be->raster_caps3 & SGPU_CAPS3_XF_COPY) && !(cp && cp[0] == '0'));
    }
    c->overlay = s->cfg->alpha != 0;
    if (c->vp[2] < 0) {   /* the first binding: viewport and scissor box are the surface */
        c->vp[0] = c->vp[1] = 0, c->vp[2] = s->w, c->vp[3] = s->h;
        c->sc[0] = c->sc[1] = 0, c->sc[2] = s->w, c->sc[3] = s->h;
    }
    c->dirty = 1;
    sgl_cur = c;
    cur_surf = s;
    sgl_frame_begin(c);
    return EGL_TRUE;
}

EGLAPI EGLContext EGLAPIENTRY eglGetCurrentContext(void) { return sgl_cur ? (EGLContext)sgl_cur : EGL_NO_CONTEXT; }
EGLAPI EGLDisplay EGLAPIENTRY eglGetCurrentDisplay(void) { return sgl_cur ? DPY : EGL_NO_DISPLAY; }
EGLAPI EGLSurface EGLAPIENTRY eglGetCurrentSurface(EGLint readdraw)
{
    (void)readdraw;
    return cur_surf ? (EGLSurface)cur_surf : EGL_NO_SURFACE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglSwapBuffers(EGLDisplay dpy, EGLSurface surface)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (!sgl_cur || surface != (EGLSurface)cur_surf)
        return fail(EGL_BAD_SURFACE);
    return sgl_frame_end(sgl_cur) ? fail(EGL_BAD_NATIVE_WINDOW) : EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglSwapInterval(EGLDisplay dpy, EGLint interval)
{
    if (dpy != DPY)
        return fail(EGL_BAD_DISPLAY);
    if (be)
        be->swap_interval = interval < 0 ? 0 : interval > 1 ? 1 : interval;
    return EGL_TRUE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglCopyBuffers(EGLDisplay dpy, EGLSurface surface, EGLNativePixmapType target)
{
    (void)dpy, (void)surface, (void)target;
    return fail(EGL_BAD_NATIVE_PIXMAP);
}

/* No texture-bindable surface and no client buffer (sgpuGL has no textures) */
EGLAPI EGLBoolean EGLAPIENTRY eglBindTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
    (void)surface, (void)buffer;
    return fail(dpy != DPY ? EGL_BAD_DISPLAY : EGL_BAD_MATCH);
}

EGLAPI EGLBoolean EGLAPIENTRY eglReleaseTexImage(EGLDisplay dpy, EGLSurface surface, EGLint buffer)
{
    (void)surface, (void)buffer;
    return fail(dpy != DPY ? EGL_BAD_DISPLAY : EGL_BAD_MATCH);
}

EGLAPI EGLSurface EGLAPIENTRY eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype, EGLClientBuffer buffer,
                                                               EGLConfig config, const EGLint *attrib_list)
{
    (void)buftype, (void)buffer, (void)config, (void)attrib_list;
    fail(dpy != DPY ? EGL_BAD_DISPLAY : EGL_BAD_PARAMETER);
    return EGL_NO_SURFACE;
}

EGLAPI EGLBoolean EGLAPIENTRY eglWaitGL(void) { return EGL_TRUE; }
EGLAPI EGLBoolean EGLAPIENTRY eglWaitNative(EGLint engine) { (void)engine; return EGL_TRUE; }
EGLAPI EGLBoolean EGLAPIENTRY eglWaitClient(void) { return EGL_TRUE; }
EGLAPI EGLBoolean EGLAPIENTRY eglReleaseThread(void)
{
    sgl_cur = NULL;
    cur_surf = NULL;
    return EGL_TRUE;
}

EGLAPI __eglMustCastToProperFunctionPointerType EGLAPIENTRY eglGetProcAddress(const char *procname)
{
    if (procname && !strcmp(procname, "sgpuGetFrameStats"))
        return (__eglMustCastToProperFunctionPointerType)sgpuGetFrameStats;
    if (procname && !strcmp(procname, "sgpuHint"))
        return (__eglMustCastToProperFunctionPointerType)sgpuHint;
    return NULL;
}
