/* "features": a pure OpenGL ES 1.1 test of the rest of the fixed-function pipeline (no textures).
 *
 *   stencil       planar mirror: the floor is written to the stencil buffer, the scene is drawn mirrored (glScalef
 *                 with a negative factor, GL_CW front face) where the stencil is 1, then the floor is blended over it
 *   clip plane    glClipPlanef cuts a lit sphere
 *   polygon offs. GL_POLYGON_OFFSET_FILL: decal discs (triangle fans) in the plane of the floor
 *   depth func    GL_LEQUAL: a second pass over the same geometry
 *   color mask    glColorMask: a red channel only overlay
 *   scissor       the right third of the image shows the sphere as lines (GL_LINES, glLineWidth)
 *   points        GL_POINTS with glPointSize and GL_POINT_SMOOTH (client array)
 *   logic op      GL_COLOR_LOGIC_OP (GL_XOR) for a stripe
 *   fog           GL_FOG with GL_EXP2; lighting with one directional light
 * Level 1, 2, 3: tessellation of the spheres and the floor (about 20000, 70000, 200000 triangles). */
#include "gl_util.h"
#include "gltests.h"

static struct gbuf sph, tor, flr;
static GLuint lineib;
static unsigned nlines;
static int level_;
static float (*pts)[3];
static int npts;
static float disc[34][3];

static void flr_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    (void)arg;
    *p = V3((u - .5f) * 30, 0, (v - .5f) * 30);
    *n = V3(0, 1, 0);
}

static int features_init(int level)
{
    static const int sl[3] = { 40, 80, 160 }, fl[3] = { 60, 120, 240 };
    level_ = level;
    struct mesh m = { 0 };
    m_sphere(&m, 1.f, sl[level - 1], sl[level - 1] / 2);
    sph = g_upload(&m);
    /* the edges of the sphere (a client side index list for GL_LINES): 2 lines for each quad */
    nlines = 0;
    uint16_t *lines = (uint16_t *)malloc((size_t)m.ni * 2 * sizeof *lines);
    for (unsigned i = 0; lines && i + 2 < m.ni; i += 3) {
        lines[nlines++] = m.ix[i], lines[nlines++] = m.ix[i + 1];
        lines[nlines++] = m.ix[i + 1], lines[nlines++] = m.ix[i + 2];
    }
    glGenBuffers(1, &lineib);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, lineib);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(nlines * sizeof *lines), lines, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    free(lines);
    m_free(&m);
    m_torus(&m, 1.f, .35f, sl[level - 1], sl[level - 1] / 3);
    tor = g_upload(&m);
    m_free(&m);
    m_surface(&m, fl[level - 1], fl[level - 1], flr_fn, NULL, 0);
    flr = g_upload(&m);
    m_free(&m);
    npts = 4000;
    pts = (float (*)[3])malloc((size_t)npts * sizeof *pts);
    uint32_t s = 7;
    for (int i = 0; i < npts; i++)
        pts[i][0] = (u_rnd(&s) - .5f) * 26, pts[i][1] = u_rnd(&s) * 6, pts[i][2] = (u_rnd(&s) - .5f) * 26;
    disc[0][0] = disc[0][1] = disc[0][2] = 0;
    for (int i = 0; i < 33; i++)
        disc[i + 1][0] = cosf((float)i / 32.f * 2 * U_PI), disc[i + 1][1] = 0, disc[i + 1][2] = sinf((float)i / 32.f * 2 * U_PI);
    return pts ? 0 : 1;
}

static void objects(float tt)
{
    const GLfloat spec[4] = { .8f, .8f, .8f, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 40.f);
    for (int k = 0; k < 4; k++) {
        glPushMatrix();
        glTranslatef(-6.f + 4.f * (float)k, 1.6f + .5f * sinf(tt + (float)k), -2.f + 3.f * sinf(tt * .4f + (float)k));
        glColor4f(.3f + .2f * (float)k, .8f - .15f * (float)k, .4f, 1);
        if (k & 1) {
            glRotatef(tt * 40.f, 1, 0, 0);
            g_draw(&tor);
        } else {
            g_draw(&sph);
        }
        glPopMatrix();
    }
}

static void features_draw(double t, int w, int h)
{
    float tt = (float)t, a = tt * .15f;
    glViewport(0, 0, w, h);
    glClearColor(.55f, .65f, .78f, 1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    u_camera(V3(16 * cosf(a), 6.5f, 16 * sinf(a)), V3(0, 1.5f, 0), 55.f, .5f, 150.f, w, h);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glEnable(GL_NORMALIZE);
    const GLfloat dir[4] = { .5f, 1, .3f, 0 }, dif[4] = { 1, .95f, .85f, 1 }, amb[4] = { .3f, .32f, .38f, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_SPECULAR, dif);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glEnable(GL_FOG);
    glFogf(GL_FOG_MODE, GL_EXP2);
    glFogf(GL_FOG_DENSITY, .012f);
    const GLfloat fogc[4] = { .55f, .65f, .78f, 1 };
    glFogfv(GL_FOG_COLOR, fogc);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnable(GL_CULL_FACE);

    /* mirror: stencil */
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDepthMask(GL_FALSE);
    g_draw(&flr);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glPushMatrix();
    glScalef(1, -1, 1);
    glFrontFace(GL_CW);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    objects(tt);
    glFrontFace(GL_CCW);
    glPopMatrix();
    glDisable(GL_STENCIL_TEST);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);

    /* the floor over the mirror image */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(.35f, .45f, .55f, .62f);
    g_draw(&flr);
    glDisable(GL_BLEND);

    /* the scene */
    objects(tt);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY);

    /* polygon offset decals in the plane of the floor */
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.f, -2.f);
    for (int k = 0; k < 5; k++) {
        glPushMatrix();
        glTranslatef(-7.f + 3.5f * (float)k, 0, 5.f);
        glScalef(1.4f, 1, 1.4f);
        glColor4f(.9f, .25f + .15f * (float)k, .2f, 1);
        glVertexPointer(3, GL_FLOAT, 0, disc);
        glDrawArrays(GL_TRIANGLE_FAN, 0, 34);
        glPopMatrix();
    }
    glDisable(GL_POLYGON_OFFSET_FILL);

    /* a clipped sphere */
    const GLfloat plane[4] = { 0, -1, .4f * sinf(tt), 1.2f + .8f * sinf(tt * .8f) };
    glEnable(GL_CLIP_PLANE0);
    glClipPlanef(GL_CLIP_PLANE0, plane);
    glEnable(GL_LIGHTING);
    glEnableClientState(GL_NORMAL_ARRAY);
    glPushMatrix();
    glTranslatef(0, 2.2f, 7.f);
    glScalef(1.6f, 1.6f, 1.6f);
    glColor4f(.9f, .8f, .3f, 1);
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 1);
    g_draw(&sph);
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 0);
    glPopMatrix();
    glDisable(GL_CLIP_PLANE0);

    /* LEQUAL: the same sphere again, a different color, passes the depth test where it is equal */
    glPushMatrix();
    glTranslatef(4.f, 1.3f, 7.f);
    glColor4f(.8f, .3f, .3f, 1);
    g_draw(&sph);
    glDepthFunc(GL_LEQUAL);
    glColor4f(.3f, .8f, .3f, 1);
    glTranslatef(0, 0, 0);
    g_draw(&sph);
    glDepthFunc(GL_LESS);
    glPopMatrix();
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);

    /* points */
    glEnable(GL_POINT_SMOOTH);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glPointSize(3.f);
    glColor4f(1, 1, .8f, .8f);
    glVertexPointer(3, GL_FLOAT, 0, pts);
    glDrawArrays(GL_POINTS, 0, npts);
    glDisable(GL_BLEND);
    glDisable(GL_POINT_SMOOTH);

    /* scissor: the right third as lines */
    glEnable(GL_SCISSOR_TEST);
    glScissor(w * 2 / 3, 0, w - w * 2 / 3, h);
    glClearColor(.1f, .1f, .14f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glPushMatrix();
    glTranslatef(0, 2.2f, 7.f);
    glScalef(1.6f, 1.6f, 1.6f);
    glColor4f(.5f, 1, .6f, 1);
    glLineWidth(1.f);
    glBindBuffer(GL_ARRAY_BUFFER, sph.vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, lineib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct vtx), (const void *)0);
    glDrawElements(GL_LINES, (GLsizei)nlines, GL_UNSIGNED_SHORT, (const void *)0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glPopMatrix();
    glDisable(GL_SCISSOR_TEST);

    /* color mask and logic op: two full width stripes in screen space */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    static const GLfloat s1[8] = { -1, -.9f, 1, -.9f, -1, -.8f, 1, -.8f }, s2[8] = { -1, -.78f, 1, -.78f, -1, -.68f, 1, -.68f };
    glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_TRUE);
    glColor4f(1, 1, 1, 1);
    glVertexPointer(2, GL_FLOAT, 0, s1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_COLOR_LOGIC_OP);
    glLogicOp(GL_XOR);
    glColor4f(.4f, .6f, .9f, 1);
    glVertexPointer(2, GL_FLOAT, 0, s2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_NORMALIZE);
    (void)level_;
}

static void features_fini(void)
{
    g_free(&sph), g_free(&tor), g_free(&flr);
    glDeleteBuffers(1, &lineib);
    free(pts);
    pts = NULL;
}

const struct gltest gltest_features = { "features", "stencil mirror, clip plane, polygon offset, GL_LEQUAL, color mask, scissor, GL_LINES, GL_POINTS (smooth), logic op, GL_FOG exp2, blending, lighting", 3, features_init, features_draw, features_fini };
