/* -----------------------------------------------------------------------------
 * File       : gl_backend.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: Back ends of sgpuGL without hardware:
 *                ref   sorts the list (sgpu_list_build), renders it with the
 *                      reference renderer (sgpu_ref_render_caps) and writes a
 *                      PPM file (SGPU_REF_OUT, a printf pattern with %d for
 *                      the frame number; an empty value: no file). The CRC
 *                      of the image is in sgpu_frame_stats.crc_out (the
 *                      CRC_OUT of the hardware for the same list).
 *                null  sorts the list only (benchmark of the CPU part).
 *              Environment: SGPU_REF_SIZE (WxH, default 1280x720),
 *              SGPU_CAPS (CAPS value, default 0x0400183f: the Zybo 1080p
 *              bitstream), SGPU_REF_FRAMES (only frames from this number on
 *              are rendered, default 0), SGPU_LIST_OUT (pattern: the
 *              sorted list as binary file).
 * -------------------------------------------------------------------------- */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_backend.h"
#include "sgpugl.h"
#include "sgpu_ref.h"
#include "sgpu_tri.h"

#define SGL_DEFAULT_CAPS 0x04000817u

uint32_t sgl_crc_rgb(const uint32_t *ovl, unsigned w, unsigned h)
{
    static uint32_t tab[256];
    if (!tab[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            tab[i] = c;
        }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint32_t p = ovl[i];
        uint8_t b[3] = { (uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p };
        for (int k = 0; k < 3; k++)
            c = tab[(c ^ b[k]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

struct ref_priv {
    unsigned W, H;
    uint32_t caps;
    struct sgpu_entry *sorted;
    size_t cap;
    uint32_t *ovl;
    const char *out, *list_out;
    unsigned from;
    int render;
};

static void env_size(unsigned *w, unsigned *h)
{
    const char *s = getenv("SGPU_REF_SIZE");
    unsigned a, b;
    *w = 1280, *h = 720;
    if (s && sscanf(s, "%ux%u", &a, &b) == 2 && a >= 16 && b >= 16 && a <= 4096 && b <= 4096)
        *w = a, *h = b;
}

static uint32_t env_caps(void)
{
    const char *s = getenv("SGPU_CAPS");
    return (s && *s ? (uint32_t)strtoul(s, NULL, 0) : SGL_DEFAULT_CAPS) &
           ~(SGPU_CAPS_HW_POLY | SGPU_CAPS_POLY_Z);
}

static int ref_init(struct sgl_backend *b, unsigned *w, unsigned *h, uint32_t *caps)
{
    struct ref_priv *p = calloc(1, sizeof *p);
    if (!p)
        return -1;
    env_size(&p->W, &p->H);
    p->caps = env_caps();
    p->render = b->name[0] == 'r';
    p->out = getenv("SGPU_REF_OUT");
    if (!p->out)
        p->out = "sgpugl.ppm";
    p->list_out = getenv("SGPU_LIST_OUT");
    const char *fr = getenv("SGPU_REF_FRAMES");
    p->from = fr ? (unsigned)strtoul(fr, NULL, 0) : 0;
    if (p->render) {
        p->ovl = malloc((size_t)p->W * p->H * sizeof *p->ovl);
        if (!p->ovl) {
            free(p);
            return -1;
        }
    }
    b->priv = p;
    *w = p->W, *h = p->H, *caps = p->caps;
    const char *c2 = getenv("SGPU_CAPS2");
    b->zfunc = c2 && (strtoul(c2, NULL, 0) & SGPU_CAPS2_ZFUNC) && (p->caps & SGPU_CAPS_ZBUFFER);
    b->raster_caps2 = b->zfunc ? (uint32_t)strtoul(c2, NULL, 0) : 0;
    const char *c3 = getenv("SGPU_CAPS3");
    b->raster_caps3 = c3 && *c3 ? (uint32_t)strtoul(c3, NULL, 0) : 0;
    return 0;
}

static int write_ppm(const char *name, const uint32_t *ovl, unsigned w, unsigned h)
{
    FILE *f = fopen(name, "wb");
    if (!f)
        return -1;
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    unsigned char *row = malloc((size_t)w * 3);
    if (!row) {
        fclose(f);
        return -1;
    }
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            uint32_t q = ovl[(size_t)y * w + x];
            row[3 * x] = (unsigned char)(q >> 16), row[3 * x + 1] = (unsigned char)(q >> 8);
            row[3 * x + 2] = (unsigned char)q;
        }
        fwrite(row, 3, w, f);
    }
    free(row);
    return fclose(f) ? -1 : 0;
}

/* n-bit stencil: the table of the last submit */
static uint32_t ref_stab[32];
static unsigned ref_stab_bits = 1;

static int ref_stencil_table(struct sgl_backend *b, const uint32_t words[32], unsigned bits)
{
    (void)b;
    memcpy(ref_stab, words, sizeof ref_stab);
    ref_stab_bits = bits;
    return 0;
}

/* G_TEXTURE: the texture of the last upload (ref_texture) */
static uint32_t ref_tex[1u << 15];
static unsigned ref_tex_wb, ref_tex_hb;
static int ref_tex_set, ref_tex_a4;

static int ref_submit(struct sgl_backend *b, const struct sgl_frame *f, struct sgpu_frame_stats *st)
{
    struct ref_priv *p = b->priv;
    if (f->units + 1 > p->cap) {
        size_t n = (f->units + 1) * 2;
        struct sgpu_entry *q = realloc(p->sorted, n * sizeof *q);
        if (!q)
            return -1;
        p->sorted = q;
        p->cap = n;
    }
    size_t n = sgpu_list_build(p->sorted, p->cap, f->list, f->units);
    if (!n) {
        p->sorted[0] = sgpu_end();
        n = 1;
    }
    st->max_active = p->caps >> 16;
    if (!p->render || f->frame < p->from)
        return 0;
    char name[512];
    if (p->list_out && *p->list_out) {
        snprintf(name, sizeof name, p->list_out, (int)f->frame);
        FILE *lf = fopen(name, "wb");
        if (lf) {
            fwrite(p->sorted, sizeof *p->sorted, n, lf);
            fclose(lf);
        }
    }
    sgpu_ref_set_texture(ref_tex_set ? ref_tex : NULL, ref_tex_wb, ref_tex_hb);
    sgpu_ref_set_texture_a4(ref_tex_a4);
    sgpu_ref_set_pattern(!!(b->raster_caps3 & SGPU_CAPS3_PATTERN));
    sgpu_ref_set_stencil_table(ref_stab_bits > 1 ? ref_stab : NULL, ref_stab_bits);   /* the loaded texture (glReadPixels sets its own) */
    const uint32_t pack = b->raster_caps3 & SGPU_CAPS3_PACK_TRI ? SGPU_CAPS_PACK_TRI : 0u;
    if (sgpu_ref_render_caps(p->sorted, n, p->W, p->H, p->ovl, (p->caps & SGPU_CAPS_ALL) | pack) < 0)
        return -1;
    st->crc_out = sgl_crc_rgb(p->ovl, p->W, p->H);
    if (*p->out) {
        snprintf(name, sizeof name, p->out, (int)f->frame);
        if (write_ppm(name, p->ovl, p->W, p->H))
            return -1;
    }
    return 0;
}

static void ref_term(struct sgl_backend *b)
{
    struct ref_priv *p = b->priv;
    if (!p)
        return;
    free(p->sorted);
    free(p->ovl);
    free(p);
    b->priv = NULL;
}

/* G_TEXTURE (SGPU_CAPS3 with the texture bit): a copy for the reference renderer */
static int ref_texture(struct sgl_backend *b, const uint32_t *words, unsigned wbits, unsigned hbits, int a4)
{
    unsigned sh = wbits + hbits - (a4 ? 3u : 5u);
    (void)b;
    if (sh > 15u)
        return -1;
    memcpy(ref_tex, words, sizeof(uint32_t) << sh);
    ref_tex_wb = wbits, ref_tex_hb = hbits, ref_tex_set = 1, ref_tex_a4 = a4;
    return 0;
}

static struct sgl_backend be_ref = { "ref", ref_init, ref_submit, ref_term, 1, NULL, 0, NULL, NULL, 0, 0, 0, NULL, 0.f, 0.f, 0, 0, 0, 0,
                                     ref_texture, ref_stencil_table };
static struct sgl_backend be_null = { "null", ref_init, ref_submit, ref_term, 0, NULL, 0, NULL, NULL, 0, 0, 0, NULL, 0.f, 0.f, 0, 0, 0, 0,
                                      ref_texture, ref_stencil_table };

struct sgl_backend *sgl_backend_ref(void) { return &be_ref; }
struct sgl_backend *sgl_backend_null(void) { return &be_null; }
