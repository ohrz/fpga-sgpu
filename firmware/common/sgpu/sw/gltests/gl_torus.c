/* "torus": a pure OpenGL ES 1.1 depth test with tori that turn about two axes.
 *
 * A torus hides parts of itself: when it turns, the far inner side of the ring faces the camera and must stay behind
 * the near side. The depth test (GL_LESS) must resolve this in each pixel, also where the near and the far surface
 * are close (the tube wall seen at a flat angle).
 *   level 1   one large torus, back face cull on, one directional light
 *   level 2   the same torus without back face cull (all hidden surfaces go to the depth test)
 *   level 3   two linked tori without cull, the second one in a different color
 * The torus has 64 x 32 quads (4096 triangles each). */
#include "gl_util.h"
#include "gltests.h"

static struct gbuf tor;
static int level_;

static int torus_init(int level)
{
    level_ = level;
    struct mesh m = { 0 };
    m_torus(&m, 1.f, .4f, 64, 32);
    tor = g_upload(&m);
    m_free(&m);
    return 0;
}

static void torus_draw(double t, int w, int h)
{
    float tt = (float)t;
    glViewport(0, 0, w, h);
    glClearColor(.12f, .13f, .16f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    u_camera(V3(0, 0, 4.2f), V3(0, 0, 0), 45.f, .5f, 50.f, w, h);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glEnable(GL_NORMALIZE);
    const GLfloat dir[4] = { .4f, .7f, 1, 0 }, dif[4] = { .9f, .9f, .85f, 1 }, amb[4] = { .2f, .2f, .25f, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glShadeModel(GL_SMOOTH);
    if (level_ == 1)
        glEnable(GL_CULL_FACE);
    else
        glDisable(GL_CULL_FACE);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);

    glPushMatrix();
    glRotatef(tt * 71.f, 1, 0, 0);    /* a full tumble: all three axes, different periods */
    glRotatef(tt * 53.f, 0, 1, 0);
    glRotatef(tt * 31.f, 0, 0, 1);
    glColor4f(.9f, .55f, .2f, 1);
    g_draw(&tor);
    if (level_ == 3) {
        glTranslatef(1.f, 0, 0);
        glRotatef(90.f, 1, 0, 0);
        glColor4f(.25f, .6f, .95f, 1);
        g_draw(&tor);
    }
    glPopMatrix();
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static void torus_fini(void)
{
    g_free(&tor);
}

const struct gltest gltest_torus = { "torus", "depth test of turning tori (self occlusion), cull on and off", 3,
                                     torus_init, torus_draw, torus_fini };
