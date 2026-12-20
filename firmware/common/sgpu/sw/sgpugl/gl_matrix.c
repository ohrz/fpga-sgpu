/* -----------------------------------------------------------------------------
 * File       : gl_matrix.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-11-29
 * Description: sgpuGL fixed-point math and the matrix functions of
 *              OpenGL ES 1.1 (section 2.10.2): stacks, load, multiply,
 *              rotate, translate, scale, frustum, ortho. All values are
 *              GLfixed (16.16). A product of two matrices sums the exact
 *              products (int64) and rounds once (to nearest, saturated to
 *              int32). glRotatex uses a CORDIC sine and cosine (Q2.30, 30
 *              steps) and an integer square root: no FPU, thus the result
 *              is the same on each target.
 * -------------------------------------------------------------------------- */
#include <stdlib.h>
#include <string.h>

#include "gl_internal.h"
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

/* ----------------------------------------------------------------- math -- */

static inline int64_t sra64(int64_t v, unsigned n)
{
    return v >= 0 ? (int64_t)((uint64_t)v >> n) : -(int64_t)((~(uint64_t)v >> n)) - 1;
}

static inline GLfixed sat32(int64_t v)
{
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (GLfixed)v;
}

GLfixed sgl_mul(GLfixed a, GLfixed b)
{
    return sat32(sra64((int64_t)a * b + 0x8000, 16));
}

GLfixed sgl_div(GLfixed a, GLfixed b)
{
    if (!b)
        return 0;
    return sat32(sgpu_xf_muldiv(a, 65536, b));
}

unsigned sgl_to8(GLfixed c)
{
    if (c <= 0)
        return 0;
    if (c >= 65536)
        return 255;
    return (unsigned)(((int64_t)c * 255 + 0x8000) >> 16);
}

/* atan(2^-i) in degrees, Q8.24 */
static const int32_t cordic_atan[30] = { 754974720, 445687602, 235489088, 119537938, 60000934, 30029717, 15018523,
                                         7509720,   3754917,   1877466,   938734,    469367,   234684,   117342,
                                         58671,     29335,     14668,     7334,      3667,     1833,     917,
                                         458,       229,       115,       57,        29,       14,       7,
                                         4,         2 };

void sgl_sincos(GLfixed deg, int32_t *s30, int32_t *c30)
{
    /* reduce to [-90, 90] degrees */
    int64_t a = (int64_t)deg % (360 * 65536);
    if (a < 0)
        a += 360 * 65536;
    if (a > 180 * 65536)
        a -= 360 * 65536;
    int neg_c = 0;
    if (a > 90 * 65536) {
        a = 180 * 65536 - a;
        neg_c = 1;
    } else if (a < -90 * 65536) {
        a = -180 * 65536 - a;
        neg_c = 1;
    }
    int64_t z = a << 8;   /* Q8.24 degrees */
    int64_t x = 652032874, y = 0;   /* K in Q2.30 */
    for (int i = 0; i < 30; i++) {
        int64_t xn, yn;
        if (z >= 0) {
            xn = x - sra64(y, (unsigned)i);
            yn = y + sra64(x, (unsigned)i);
            z -= cordic_atan[i];
        } else {
            xn = x + sra64(y, (unsigned)i);
            yn = y - sra64(x, (unsigned)i);
            z += cordic_atan[i];
        }
        x = xn, y = yn;
    }
    if (x > (1 << 30))
        x = 1 << 30;
    if (y > (1 << 30))
        y = 1 << 30;
    if (y < -(1 << 30))
        y = -(1 << 30);
    /* exact values at the multiples of 90 degrees */
    if (a == 0)
        x = 1 << 30, y = 0;
    else if (a == 90 * 65536)
        x = 0, y = 1 << 30;
    else if (a == -90 * 65536)
        x = 0, y = -(1 << 30);
    *s30 = (int32_t)y;
    *c30 = (int32_t)(neg_c ? -x : x);
}

void sgl_mat_identity(GLfixed m[16])
{
    memset(m, 0, 16 * sizeof(*m));
    m[0] = m[5] = m[10] = m[15] = 65536;
}

#if defined(__ARM_NEON)
/* round(a0 b0 + a1 b1 + a2 b2 [+ a3 b3]) / 2^16 with saturation, for 4 rows. The sums must fit into 63 bits. */
static inline int32x4_t mul3n(int32x4_t a0, int32_t b0, int32x4_t a1, int32_t b1, int32x4_t a2, int32_t b2)
{
    int64x2_t lo = vmull_n_s32(vget_low_s32(a0), b0), hi = vmull_n_s32(vget_high_s32(a0), b0);
    lo = vmlal_n_s32(lo, vget_low_s32(a1), b1), hi = vmlal_n_s32(hi, vget_high_s32(a1), b1);
    lo = vmlal_n_s32(lo, vget_low_s32(a2), b2), hi = vmlal_n_s32(hi, vget_high_s32(a2), b2);
    return vcombine_s32(vqrshrn_n_s64(lo, 16), vqrshrn_n_s64(hi, 16));
}
static inline int32x4_t mul4n(int32x4_t a0, int32_t b0, int32x4_t a1, int32_t b1, int32x4_t a2, int32_t b2,
                              int32x4_t a3, int32_t b3)
{
    int64x2_t lo = vmull_n_s32(vget_low_s32(a0), b0), hi = vmull_n_s32(vget_high_s32(a0), b0);
    lo = vmlal_n_s32(lo, vget_low_s32(a1), b1), hi = vmlal_n_s32(hi, vget_high_s32(a1), b1);
    lo = vmlal_n_s32(lo, vget_low_s32(a2), b2), hi = vmlal_n_s32(hi, vget_high_s32(a2), b2);
    lo = vmlal_n_s32(lo, vget_low_s32(a3), b3), hi = vmlal_n_s32(hi, vget_high_s32(a3), b3);
    return vcombine_s32(vqrshrn_n_s64(lo, 16), vqrshrn_n_s64(hi, 16));
}
#endif

/* the number of bits of the largest magnitude of v[0 .. n - 1] */
static inline int mag_bits(const GLfixed *v, int n)
{
    uint32_t m = 0;
    for (int i = 0; i < n; i++)
        m |= (uint32_t)(v[i] ^ (v[i] >> 31));
    return m ? 32 - __builtin_clz(m) : 0;
}

/* r = a b (r can be a or b) */
void sgl_mat_mul(GLfixed r[16], const GLfixed a[16], const GLfixed b[16])
{
    GLfixed t[16];
    /* |a| < 2^ba, |b| < 2^bb, ba + bb <= 61: the sum of 4 products fits into 64 bits; its rounding (sum + 2^15) / 2^16
     * is the one of the high and low parts */
    if (mag_bits(a, 16) + mag_bits(b, 16) <= 59) {
#if defined(__ARM_NEON)
        const int32x4_t a0 = vld1q_s32(a), a1 = vld1q_s32(a + 4), a2 = vld1q_s32(a + 8), a3 = vld1q_s32(a + 12);
        for (int c = 0; c < 4; c++)
            vst1q_s32(t + 4 * c, mul4n(a0, b[4 * c], a1, b[4 * c + 1], a2, b[4 * c + 2], a3, b[4 * c + 3]));
#else
        for (int c = 0; c < 4; c++)
            for (int rr = 0; rr < 4; rr++) {
                int64_t s = 0;
                for (int k = 0; k < 4; k++)
                    s += (int64_t)a[k * 4 + rr] * b[c * 4 + k];
                t[c * 4 + rr] = sat32(sra64(s + 0x8000, 16));
            }
#endif
        memcpy(r, t, sizeof t);
        return;
    }
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++) {
            int64_t hi = 0, lo = 0;
            for (int k = 0; k < 4; k++) {
                int64_t p = (int64_t)a[k * 4 + rr] * b[c * 4 + k];
                hi += sra64(p, 16);
                lo += p & 0xFFFF;
            }
            t[c * 4 + rr] = sat32(hi + ((lo + 0x8000) >> 16));
        }
    memcpy(r, t, sizeof t);
}

/* r = r R for a rotation R (b: the 3 columns, |b| <= 2^17): the same as sgl_mat_mul, the last column does not change */
static void mat_mul_rot(GLfixed r[16], GLfixed b[3][3])
{
    if (mag_bits(r, 12) > 30) {   /* not usual: the general product */
        const GLfixed m[16] = { b[0][0], b[0][1], b[0][2], 0, b[1][0], b[1][1], b[1][2], 0, b[2][0], b[2][1], b[2][2], 0,
                                0, 0, 0, 65536 };
        sgl_mat_mul(r, r, m);
        return;
    }
#if defined(__ARM_NEON)
    const int32x4_t a0 = vld1q_s32(r), a1 = vld1q_s32(r + 4), a2 = vld1q_s32(r + 8);
    for (int c = 0; c < 3; c++)
        vst1q_s32(r + 4 * c, mul3n(a0, b[c][0], a1, b[c][1], a2, b[c][2]));
#else
    GLfixed t[12];
    for (int c = 0; c < 3; c++) {
        const int32_t b0 = b[c][0], b1 = b[c][1], b2 = b[c][2];
        for (int rr = 0; rr < 4; rr++)   /* |sum| < 3 2^47: no saturation of the sum, the result can be above 2^31 */
            t[c * 4 + rr] = sat32(((int64_t)r[rr] * b0 + (int64_t)r[4 + rr] * b1 + (int64_t)r[8 + rr] * b2 + 0x8000) >> 16);
    }
    memcpy(r, t, sizeof t);
#endif
}

void sgl_xform4(const GLfixed m[16], const GLfixed v[4], GLfixed out[4])
{
    GLfixed t[4];
    for (int rr = 0; rr < 4; rr++) {
        int64_t hi = 0, lo = 0;
        for (int k = 0; k < 4; k++) {
            int64_t p = (int64_t)m[k * 4 + rr] * v[k];
            hi += sra64(p, 16);
            lo += p & 0xFFFF;
        }
        t[rr] = sat32(hi + ((lo + 0x8000) >> 16));
    }
    memcpy(out, t, sizeof t);
}

void sgl_normalize3(GLfixed v[3])
{
    uint64_t l2 = (uint64_t)((int64_t)v[0] * v[0]) + (uint64_t)((int64_t)v[1] * v[1]) + (uint64_t)((int64_t)v[2] * v[2]);
    uint32_t l = sgpu_xf_isqrt64(l2);   /* 16.16 */
    if (!l)
        return;
    /* one reciprocal: v / l = v r / 2^40 with r = 2^56 / l (|v| <= l, thus |v r| < 2^63) */
    uint64_t rm;
    int64_t r = (int64_t)sgpu_xf_udiv64((uint64_t)1 << 56, l, &rm);
    for (int i = 0; i < 3; i++) {
        int64_t p = (int64_t)v[i] * r;
        v[i] = sat32(p >= 0 ? (int64_t)(((uint64_t)p + ((uint64_t)1 << 39)) >> 40)
                            : -(int64_t)(((uint64_t)-p + ((uint64_t)1 << 39)) >> 40));
    }
}

GLfixed *sgl_cur_matrix(struct sgl_ctx *c)
{
    switch (c->mmode) {
    case GL_PROJECTION: return c->proj[c->proj_top];
    case GL_TEXTURE: return c->tex[c->tex_top];
    default: return c->mv[c->mv_top];
    }
}

/* multiply the current matrix with m (on the right) */
/* sgl_sincos with the results of the last angles of the context (an animation repeats them in each frame) */
static void rot_sincos(struct sgl_ctx *c, GLfixed deg, int32_t *s30, int32_t *c30)
{
    if (!c->sincos_memo)
        c->sincos_memo = calloc(SGL_SINCOS_MEMO, sizeof *c->sincos_memo);
    if (!c->sincos_memo) {
        sgl_sincos(deg, s30, c30);
        return;
    }
    uint32_t h = (uint32_t)deg * 0x9E3779B1u;
    struct sgl_sincos_memo *e = &c->sincos_memo[2u * ((h ^ (h >> 16)) % (SGL_SINCOS_MEMO / 2u))];
    if (!(e[0].ok && e[0].deg == deg)) {
        struct sgl_sincos_memo t = e[1];
        e[1] = e[0];
        if (t.ok && t.deg == deg) {
            e[0] = t;   /* the second way: now the first */
        } else {
            sgl_sincos(deg, &e[0].s, &e[0].c);
            e[0].deg = deg, e[0].ok = 1;
        }
    }
    *s30 = e[0].s, *c30 = e[0].c;
}

/* a change of the current matrix: the modelview only marks SGL_D_MV, the projection the full update */
static void mat_dirty(struct sgl_ctx *c)
{
    if (c->mmode == GL_MODELVIEW)
        c->dirty |= SGL_D_MV;
    else if (c->mmode != GL_TEXTURE)
        c->dirty = 1;
}

static void mult(struct sgl_ctx *c, const GLfixed m[16])
{
    GLfixed *cm = sgl_cur_matrix(c);
    sgl_mat_mul(cm, cm, m);
    mat_dirty(c);
}

/* ------------------------------------------------------------------ API -- */

GL_API void GL_APIENTRY glMatrixMode(GLenum mode)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    c->mmode = mode;
}

GL_API void GL_APIENTRY glLoadIdentity(void)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    sgl_mat_identity(sgl_cur_matrix(c));
    if (c->mmode == GL_MODELVIEW)
        c->dirty |= SGL_D_MV;
    else
        c->dirty = 1;
}

GL_API void GL_APIENTRY glLoadMatrixx(const GLfixed *m)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    memcpy(sgl_cur_matrix(c), m, 16 * sizeof(*m));
    if (c->mmode == GL_MODELVIEW)
        c->dirty |= SGL_D_MV;
    else
        c->dirty = 1;
}

GL_API void GL_APIENTRY glMultMatrixx(const GLfixed *m)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    GLfixed t[16];
    memcpy(t, m, sizeof t);
    mult(c, t);
}

GL_API void GL_APIENTRY glPushMatrix(void)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    int *top = c->mmode == GL_PROJECTION ? &c->proj_top : c->mmode == GL_TEXTURE ? &c->tex_top : &c->mv_top;
    int max = c->mmode == GL_PROJECTION ? SGL_PROJ_DEPTH : c->mmode == GL_TEXTURE ? SGL_TEX_DEPTH : SGL_MV_DEPTH;
    if (*top + 1 >= max) {
        sgl_error(c, GL_STACK_OVERFLOW);
        return;
    }
    GLfixed *src = sgl_cur_matrix(c);
    (*top)++;
    memcpy(sgl_cur_matrix(c), src, 16 * sizeof(GLfixed));
}

GL_API void GL_APIENTRY glPopMatrix(void)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    int *top = c->mmode == GL_PROJECTION ? &c->proj_top : c->mmode == GL_TEXTURE ? &c->tex_top : &c->mv_top;
    if (*top == 0) {
        sgl_error(c, GL_STACK_UNDERFLOW);
        return;
    }
    (*top)--;
    if (c->mmode == GL_MODELVIEW)
        c->dirty |= SGL_D_MV;
    else
        c->dirty = 1;
}

GL_API void GL_APIENTRY glTranslatex(GLfixed x, GLfixed y, GLfixed z)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    /* exact: only the last column changes, m[12 + r] += m[r] x + m[4 + r] y + m[8 + r] z */
    GLfixed *m = sgl_cur_matrix(c);
#if defined(__ARM_NEON)
    const GLfixed v[3] = { x, y, z };
    if (mag_bits(m, 12) + mag_bits(v, 3) <= 59) {
        vst1q_s32(m + 12, mul4n(vld1q_s32(m), x, vld1q_s32(m + 4), y, vld1q_s32(m + 8), z, vld1q_s32(m + 12), 65536));
        mat_dirty(c);
        return;
    }
#endif
    for (int r = 0; r < 4; r++) {
        int64_t hi = 0, lo = 0;
        int64_t p[4] = { (int64_t)m[r] * x, (int64_t)m[4 + r] * y, (int64_t)m[8 + r] * z, (int64_t)m[12 + r] * 65536 };
        for (int k = 0; k < 4; k++) {
            hi += sra64(p[k], 16);
            lo += p[k] & 0xFFFF;
        }
        m[12 + r] = sat32(hi + ((lo + 0x8000) >> 16));
    }
    mat_dirty(c);
}

GL_API void GL_APIENTRY glScalex(GLfixed x, GLfixed y, GLfixed z)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    GLfixed *m = sgl_cur_matrix(c);
#if defined(__ARM_NEON)
    const GLfixed v[3] = { x, y, z };
    for (int i = 0; i < 3; i++) {
        const int32x4_t a = vld1q_s32(m + 4 * i);
        vst1q_s32(m + 4 * i, vcombine_s32(vqrshrn_n_s64(vmull_n_s32(vget_low_s32(a), v[i]), 16),
                                          vqrshrn_n_s64(vmull_n_s32(vget_high_s32(a), v[i]), 16)));
    }
#else
    for (int r = 0; r < 4; r++) {
        m[r] = sgl_mul(m[r], x);
        m[4 + r] = sgl_mul(m[4 + r], y);
        m[8 + r] = sgl_mul(m[8 + r], z);
    }
#endif
    mat_dirty(c);
}

GL_API void GL_APIENTRY glRotatex(GLfixed angle, GLfixed x, GLfixed y, GLfixed z)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    /* the axis scaled so that the largest component has 30 bits: the length has 30 significant bits also for a
     * short axis (the direction does not change) */
    int64_t u[3];
    if (c->rot_axis.ok && c->rot_axis.x == x && c->rot_axis.y == y && c->rot_axis.z == z) {
        memcpy(u, c->rot_axis.u, sizeof u);
        goto rotate;
    }
    int64_t a[3] = { x, y, z }, mx = 0;
    for (int i = 0; i < 3; i++)
        mx = (a[i] < 0 ? -a[i] : a[i]) > mx ? (a[i] < 0 ? -a[i] : a[i]) : mx;
    if (!mx)
        return;
    while (mx < ((int64_t)1 << 29)) {
        mx <<= 1;
        for (int i = 0; i < 3; i++)
            a[i] *= 2;
    }
    while (mx >= ((int64_t)1 << 30)) {
        mx >>= 1;
        for (int i = 0; i < 3; i++)
            a[i] = sra64(a[i], 1);
    }
    uint64_t l2 = (uint64_t)(a[0] * a[0]) + (uint64_t)(a[1] * a[1]) + (uint64_t)(a[2] * a[2]);
    uint32_t l = sgpu_xf_isqrt64(l2);
    if (!l)
        return;
    /* unit axis in Q2.30 */
    u[0] = sgpu_xf_muldiv(a[0], (int64_t)1 << 30, l);
    u[1] = sgpu_xf_muldiv(a[1], (int64_t)1 << 30, l);
    u[2] = sgpu_xf_muldiv(a[2], (int64_t)1 << 30, l);
    c->rot_axis.ok = 1, c->rot_axis.x = x, c->rot_axis.y = y, c->rot_axis.z = z;
    memcpy(c->rot_axis.u, u, sizeof u);
rotate:;
    int32_t s, co;
    rot_sincos(c, angle, &s, &co);
    int64_t omc = ((int64_t)1 << 30) - co;   /* 1 - cos, Q2.30 */
    /* R = c I + (1 - c) u u^T + s [u]x, Q2.30 */
    int64_t R[3][3];
    if (u[0] == 0 && u[2] == 0) {   /* about y (most objects that stand on a ground) */
        memset(R, 0, sizeof R);
        R[0][0] = R[2][2] = co;
        R[1][1] = sra64(sra64(u[1] * u[1], 30) * omc, 30) + co;
    } else {
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                R[i][j] = sra64(sra64(u[i] * u[j], 30) * omc, 30) + (i == j ? co : 0);
    }
    R[0][1] -= sra64(s * u[2], 30);
    R[0][2] += sra64(s * u[1], 30);
    R[1][0] += sra64(s * u[2], 30);
    R[1][2] -= sra64(s * u[0], 30);
    R[2][0] -= sra64(s * u[1], 30);
    R[2][1] += sra64(s * u[0], 30);
    GLfixed m[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            m[j][i] = (GLfixed)((R[i][j] + (1 << 13)) >> 14);   /* Q2.30 -> 16.16, |R| < 2^33 */
    mat_mul_rot(sgl_cur_matrix(c), m);
    mat_dirty(c);
}

GL_API void GL_APIENTRY glFrustumx(GLfixed l, GLfixed r, GLfixed b, GLfixed t, GLfixed n, GLfixed f)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if (n <= 0 || f <= 0 || l == r || b == t || n == f) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    GLfixed m[16] = { 0 };
    int64_t rl = (int64_t)r - l, tb = (int64_t)t - b, fn = (int64_t)f - n;
    m[0] = sat32(sgpu_xf_muldiv(2 * (int64_t)n, 65536, rl));
    m[5] = sat32(sgpu_xf_muldiv(2 * (int64_t)n, 65536, tb));
    m[8] = sat32(sgpu_xf_muldiv((int64_t)r + l, 65536, rl));
    m[9] = sat32(sgpu_xf_muldiv((int64_t)t + b, 65536, tb));
    m[10] = sat32(sgpu_xf_muldiv(-((int64_t)f + n), 65536, fn));
    m[11] = -65536;
    m[14] = sat32(sgpu_xf_muldiv(-2 * (int64_t)f, n, fn));
    mult(c, m);
}

GL_API void GL_APIENTRY glOrthox(GLfixed l, GLfixed r, GLfixed b, GLfixed t, GLfixed n, GLfixed f)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if (l == r || b == t || n == f) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    GLfixed m[16] = { 0 };
    int64_t rl = (int64_t)r - l, tb = (int64_t)t - b, fn = (int64_t)f - n;
    m[0] = sat32(sgpu_xf_muldiv(2 * 65536, 65536, rl));
    m[5] = sat32(sgpu_xf_muldiv(2 * 65536, 65536, tb));
    m[10] = sat32(sgpu_xf_muldiv(-2 * 65536, 65536, fn));
    m[12] = sat32(sgpu_xf_muldiv(-((int64_t)r + l), 65536, rl));
    m[13] = sat32(sgpu_xf_muldiv(-((int64_t)t + b), 65536, tb));
    m[14] = sat32(sgpu_xf_muldiv(-((int64_t)f + n), 65536, fn));
    m[15] = 65536;
    mult(c, m);
}

GL_API void GL_APIENTRY sgpuDrawElementsInstancedxSGPU(GLenum mode, GLsizei count, GLenum type,
                                                        const void *indices, GLsizei instance_count,
                                                        const GLfixed *matrices)
{
    struct sgl_ctx *c = sgl_cur;
    if (!c)
        return;
    if ((mode != GL_POINTS && mode != GL_LINES && mode != GL_LINE_LOOP &&
         mode != GL_LINE_STRIP && mode != GL_TRIANGLES &&
         mode != GL_TRIANGLE_STRIP && mode != GL_TRIANGLE_FAN) ||
        (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT)) {
        sgl_error(c, GL_INVALID_ENUM);
        return;
    }
    if (count < 0 || instance_count < 0) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (instance_count && !matrices) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
#if SIZE_MAX < UINT64_MAX
    if ((uint64_t)(unsigned)instance_count > SIZE_MAX / (16u * sizeof(*matrices))) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
#endif
    if (count && !indices && !c->element_buffer) {
        sgl_error(c, GL_INVALID_VALUE);
        return;
    }
    if (count && c->element_buffer) {
        const struct sgl_buffer *b = &c->buf[c->element_buffer];
        size_t width = type == GL_UNSIGNED_BYTE ? 1u : 2u;
        size_t offset = (size_t)(uintptr_t)indices;
        if (!b->data || offset > (size_t)b->size ||
            (size_t)count > ((size_t)b->size - offset) / width) {
            sgl_error(c, GL_INVALID_OPERATION);
            return;
        }
    }
    if (!instance_count)
        return;

    GLenum old_mode = c->mmode;
    GLfixed base[16];
    GLfixed *current = c->mv[c->mv_top];
    memcpy(base, current, sizeof base);
    c->mmode = GL_MODELVIEW;
    for (GLsizei i = 0; i < instance_count; i++) {
        sgl_mat_mul(current, base, matrices + (size_t)i * 16);
        c->dirty |= SGL_D_MV;
        glDrawElements(mode, count, type, indices);
    }
    memcpy(current, base, sizeof base);
    c->mmode = old_mode;
    c->dirty |= SGL_D_MV;
}
