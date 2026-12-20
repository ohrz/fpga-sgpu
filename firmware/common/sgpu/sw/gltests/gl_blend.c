/* "blend": a pure OpenGL ES 1.1 transparency test.
 *
 *   particles   thousands of camera facing quads (two triangles each) with vertex colors including alpha (unsigned
 *               byte color array, a client array that the program rebuilds each frame), drawn unsorted, in 8 groups
 *               with different glBlendFunc pairs (alpha, additive, multiply, premultiplied, saturate, screen, ...),
 *               depth test on, glDepthMask(GL_FALSE) while blending
 *   foliage     many small triangles with alpha 0 or 1 and GL_ALPHA_TEST (GL_GREATER 0.5), opaque, depth write on
 *   ground      a vertex colored grid, GL_SMOOTH
 * Level 1, 2, 3: 1500, 6000, 20000 particles and 2000, 8000, 30000 foliage triangles (about 7000, 26000, 90000
 * triangles). */
#include "gl_util.h"
#include "gltests.h"

static int nparticles, nfoliage;
static float (*pp)[8];            /* x, y, z, size, r, g, b, a of the particles */
static float (*fp)[10];           /* three vertices (x, y, z) and the color index */
static struct { float p[3]; uint8_t c[4]; } *vb;
static unsigned vbsize;
static struct gbuf ground;

struct blend_pair { GLenum src, dst; };
static const struct blend_pair pairs[8] = {
    { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA }, { GL_SRC_ALPHA, GL_ONE },        { GL_DST_COLOR, GL_ZERO },
    { GL_ONE, GL_ONE_MINUS_SRC_ALPHA },       { GL_SRC_ALPHA_SATURATE, GL_ONE }, { GL_ONE_MINUS_DST_COLOR, GL_ONE },
    { GL_ZERO, GL_SRC_COLOR },                { GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA },
};

static void gfn(float u, float v, v3 *p, v3 *n, void *arg)
{
    (void)arg;
    float x = (u - .5f) * 80, z = (v - .5f) * 80;
    *p = V3(x, .9f * sinf(x * .2f) * cosf(z * .17f), z);
    *n = V3(0, 1, 0);
}

static int blend_init(int level)
{
    static const int np[3] = { 1500, 6000, 20000 }, nf[3] = { 1000, 4000, 15000 };
    nparticles = np[level - 1], nfoliage = nf[level - 1];
    pp = (float (*)[8])malloc((size_t)nparticles * sizeof *pp);
    fp = (float (*)[10])malloc((size_t)nfoliage * sizeof *fp);
    vb = malloc((size_t)(nparticles > nfoliage ? nparticles * 6 : nfoliage * 3) * sizeof *vb);
    if (!pp || !fp || !vb)
        return 1;
    uint32_t s = 2024;
    for (int i = 0; i < nparticles; i++) {
        pp[i][0] = (u_rnd(&s) - .5f) * 44, pp[i][1] = 1 + u_rnd(&s) * 14, pp[i][2] = (u_rnd(&s) - .5f) * 44;
        pp[i][3] = .3f + u_rnd(&s) * 1.1f;
        pp[i][4] = .3f + .7f * u_rnd(&s), pp[i][5] = .3f + .7f * u_rnd(&s), pp[i][6] = .3f + .7f * u_rnd(&s);
        pp[i][7] = .15f + .7f * u_rnd(&s);
    }
    for (int i = 0; i < nfoliage; i++) {
        float cx = (u_rnd(&s) - .5f) * 40, cy = .5f + u_rnd(&s) * 7, cz = (u_rnd(&s) - .5f) * 40;
        for (int k = 0; k < 3; k++) {
            fp[i][3 * k] = cx + (u_rnd(&s) - .5f) * .9f;
            fp[i][3 * k + 1] = cy + (u_rnd(&s) - .5f) * .9f;
            fp[i][3 * k + 2] = cz + (u_rnd(&s) - .5f) * .9f;
        }
        fp[i][9] = (float)(i % 5);
    }
    struct mesh m = { 0 };
    m_surface(&m, 40, 40, gfn, NULL, 0);
    ground = g_upload(&m);
    m_free(&m);
    return 0;
}

static void emit(unsigned *n, v3 p, const uint8_t c[4])
{
    vb[*n].p[0] = p.x, vb[*n].p[1] = p.y, vb[*n].p[2] = p.z;
    memcpy(vb[*n].c, c, 4);
    ++*n;
}

static void blend_draw(double t, int w, int h)
{
    float tt = (float)t, a = tt * .18f;
    glViewport(0, 0, w, h);
    glClearColor(.05f, .07f, .12f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    v3 eye = V3(30 * cosf(a), 9 + 3 * sinf(a * 2), 30 * sinf(a));
    u_camera(eye, V3(0, 5, 0), 55.f, .5f, 200.f, w, h);
    v3 f = vunit(vsub(V3(0, 5, 0), eye)), rt = vunit(vcross(f, V3(0, 1, 0))), up = vcross(rt, f);

    glEnable(GL_DEPTH_TEST);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    /* ground: the vertex array of the buffer, the color from a constant */
    glDisableClientState(GL_COLOR_ARRAY);
    glColor4f(.20f, .32f, .22f, 1);
    glBindBuffer(GL_ARRAY_BUFFER, ground.vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ground.ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct vtx), (const void *)0);
    glDrawElements(GL_TRIANGLES, (GLsizei)ground.ni, GL_UNSIGNED_SHORT, (const void *)0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableClientState(GL_COLOR_ARRAY);

    /* foliage: alpha test, opaque */
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, .5f);
    unsigned n = 0;
    static const uint8_t pal[5][3] = { { 40, 120, 40 }, { 70, 150, 50 }, { 30, 100, 60 }, { 110, 160, 60 }, { 60, 90, 30 } };
    for (int i = 0; i < nfoliage; i++) {
        uint8_t c[4] = { pal[(int)fp[i][9]][0], pal[(int)fp[i][9]][1], pal[(int)fp[i][9]][2], (uint8_t)(((i * 7 + (int)(tt * 2)) % 3) ? 255 : 0) };
        for (int k = 0; k < 3; k++)
            emit(&n, V3(fp[i][3 * k], fp[i][3 * k + 1], fp[i][3 * k + 2]), c);
    }
    glVertexPointer(3, GL_FLOAT, sizeof *vb, vb->p);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *vb, vb->c);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)n);
    glDisable(GL_ALPHA_TEST);

    /* particles: 8 groups, blended, no depth write, camera facing quads built each frame */
    glEnable(GL_BLEND);
    glDepthMask(GL_FALSE);
    for (int g = 0; g < 8; g++) {
        n = 0;
        for (int i = g; i < nparticles; i += 8) {
            float ph = tt * .6f + (float)i * .37f;
            v3 c = V3(pp[i][0] + 1.2f * sinf(ph), pp[i][1] + .5f * cosf(ph * 1.3f), pp[i][2] + 1.2f * cosf(ph));
            float sz = pp[i][3];
            v3 r = vmul(rt, sz), u = vmul(up, sz);
            uint8_t col[4] = { (uint8_t)(pp[i][4] * 255), (uint8_t)(pp[i][5] * 255), (uint8_t)(pp[i][6] * 255), (uint8_t)(pp[i][7] * 255) };
            v3 q0 = vsub(vsub(c, r), u), q1 = vsub(vadd(c, r), u), q2 = vadd(vadd(c, r), u), q3 = vadd(vsub(c, r), u);
            emit(&n, q0, col), emit(&n, q1, col), emit(&n, q2, col);
            emit(&n, q0, col), emit(&n, q2, col), emit(&n, q3, col);
        }
        glBlendFunc(pairs[g].src, pairs[g].dst);
        glVertexPointer(3, GL_FLOAT, sizeof *vb, vb->p);
        glColorPointer(4, GL_UNSIGNED_BYTE, sizeof *vb, vb->c);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)n);
    }
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static void blend_fini(void)
{
    free(pp), free(fp), free(vb);
    pp = NULL, fp = NULL, vb = NULL;
    g_free(&ground);
}

const struct gltest gltest_blend = { "blend", "glBlendFunc with 8 factor pairs, unsorted blended particles (depth mask off), alpha test, unsigned byte color arrays rebuilt each frame (client arrays)", 3, blend_init, blend_draw, blend_fini };
