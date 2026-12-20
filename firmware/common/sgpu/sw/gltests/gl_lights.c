/* "lights": a pure OpenGL ES 1.1 lighting test with the full fixed-function light model.
 *
 *   8 lights      0 white directional (sun), 1 blue directional, 2 positional white with constant, linear and
 *                 quadratic attenuation, 3 red spot light (cutoff, exponent, direction), 4 to 7 colored positional
 *                 lights with linear attenuation; all move
 *   materials     ambient, diffuse, specular, shininess and emission (glMaterialfv, glMaterialf); some objects use
 *                 GL_COLOR_MATERIAL
 *   light model   global ambient, GL_LIGHT_MODEL_TWO_SIDE (open shells seen from inside, no cull), GL_NORMALIZE
 *   shading       GL_SMOOTH and GL_FLAT, depth test, back face cull for the closed shapes
 * A grid of spheres, tori, open shells and flat shaded polyhedra on a tessellated floor (the floor shows the light
 * of each vertex). Level 1, 2, 3: grids of 4 x 4, 8 x 8, 14 x 14 objects (about 15000, 60000, 180000 triangles).
 * Level 4: the grid of level 1 with tori only (a depth and light test of the torus). */
#include "gl_util.h"
#include "gltests.h"

static struct gbuf sph, tor, shell, poly, floor_;
static int cells, tori_only;

static void shell_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    (void)arg;
    float a = u * 2 * U_PI, b = v * .5f * U_PI;   /* the upper half */
    *n = V3(cosf(b) * cosf(a), sinf(b), cosf(b) * sinf(a));
    *p = *n;
}
static void floor_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    (void)arg;
    *p = V3((u - .5f) * 2 * 40.f, 0, (v - .5f) * 2 * 40.f);
    *n = V3(0, 1, 0);
}

static int lights_init(int level)
{
    static const int c[4] = { 4, 8, 14, 4 };
    cells = c[level - 1];
    tori_only = level == 4;
    struct mesh m = { 0 };
    m_sphere(&m, .8f, 24, 16);
    sph = g_upload(&m);
    m_free(&m);
    m_torus(&m, .65f, .28f, 32, 16);
    tor = g_upload(&m);
    m_free(&m);
    m_surface(&m, 28, 8, shell_fn, NULL, 0);
    shell = g_upload(&m);
    m_free(&m);
    m_sphere(&m, .8f, 6, 3);
    poly = g_upload(&m);
    m_free(&m);
    m_surface(&m, 48, 48, floor_fn, NULL, 0);
    floor_ = g_upload(&m);
    m_free(&m);
    return 0;
}

static void set_light(GLenum l, const GLfloat pos[4], const GLfloat dif[3], const GLfloat spec[3])
{
    const GLfloat d[4] = { dif[0], dif[1], dif[2], 1 }, s[4] = { spec[0], spec[1], spec[2], 1 }, a[4] = { 0, 0, 0, 1 };
    glLightfv(l, GL_POSITION, pos);
    glLightfv(l, GL_AMBIENT, a);
    glLightfv(l, GL_DIFFUSE, d);
    glLightfv(l, GL_SPECULAR, s);
    glEnable(l);
}

static void lights_draw(double t, int w, int h)
{
    float tt = (float)t;
    glViewport(0, 0, w, h);
    glClearColor(.04f, .05f, .08f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    float span = (float)cells * 2.2f, a = tt * .2f;
    u_camera(V3(span * .9f * cosf(a), span * .55f + 3, span * .9f * sinf(a)), V3(0, 0, 0), 50.f, .5f, 200.f, w, h);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_NORMALIZE);
    const GLfloat gamb[4] = { .06f, .06f, .08f, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, gamb);
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 1);
    /* the lights (their positions are transformed by the current model-view matrix) */
    const GLfloat white[3] = { 1, 1, 1 };
    const GLfloat sun[4] = { .4f, .8f, .45f, 0 }, back[4] = { -.5f, .3f, -.6f, 0 };
    const GLfloat dsun[3] = { .55f, .52f, .48f }, dbl[3] = { .12f, .18f, .38f };
    set_light(GL_LIGHT0, sun, dsun, white);
    set_light(GL_LIGHT1, back, dbl, dbl);
    GLfloat p2[4] = { 9 * cosf(tt * .7f), 5, 9 * sinf(tt * .7f), 1 };
    const GLfloat d2[3] = { 1, .9f, .7f };
    set_light(GL_LIGHT2, p2, d2, white);
    glLightf(GL_LIGHT2, GL_CONSTANT_ATTENUATION, 1.f);
    glLightf(GL_LIGHT2, GL_LINEAR_ATTENUATION, .04f);
    glLightf(GL_LIGHT2, GL_QUADRATIC_ATTENUATION, .008f);
    GLfloat p3[4] = { 0, span * .8f, 0, 1 }, dir3[3] = { .45f * sinf(tt * .6f), -1, .45f * cosf(tt * .6f) };
    const GLfloat d3[3] = { 1, .15f, .12f };
    set_light(GL_LIGHT3, p3, d3, d3);
    glLightfv(GL_LIGHT3, GL_SPOT_DIRECTION, dir3);
    glLightf(GL_LIGHT3, GL_SPOT_CUTOFF, 32.f);
    glLightf(GL_LIGHT3, GL_SPOT_EXPONENT, 12.f);
    glLightf(GL_LIGHT3, GL_LINEAR_ATTENUATION, .01f);
    static const GLfloat cols[4][3] = { { .2f, 1, .3f }, { 1, .2f, .9f }, { .2f, .9f, 1 }, { 1, .9f, .2f } };
    for (int k = 0; k < 4; k++) {
        float q = tt * (.5f + .17f * (float)k) + (float)k * 1.7f, rr = span * (.35f + .12f * (float)k);
        GLfloat pk[4] = { rr * cosf(q), 1.4f + (float)k * .4f, rr * sinf(q * 1.3f), 1 };
        set_light(GL_LIGHT4 + (GLenum)k, pk, cols[k], cols[k]);
        glLightf(GL_LIGHT4 + (GLenum)k, GL_LINEAR_ATTENUATION, .12f);
    }

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    /* the floor */
    const GLfloat fa[4] = { .25f, .25f, .27f, 1 }, fd[4] = { .55f, .55f, .58f, 1 }, fs[4] = { .25f, .25f, .25f, 1 }, none[4] = { 0, 0, 0, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, fa);
    glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, fd);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, fs);
    glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, none);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 20.f);
    glDisable(GL_CULL_FACE);
    glTranslatef(0, -1.2f, 0);
    g_draw(&floor_);
    glTranslatef(0, 1.2f, 0);
    /* the objects */
    uint32_t s = 99;
    for (int j = 0; j < cells; j++)
        for (int i = 0; i < cells; i++) {
            int kind = tori_only ? 1 : (i + 2 * j) % 4, idx = j * cells + i;
            float x = ((float)i - (float)(cells - 1) * .5f) * 2.4f, z = ((float)j - (float)(cells - 1) * .5f) * 2.4f;
            float hue = u_rnd(&s);
            GLfloat amb[4] = { .12f + .1f * hue, .1f, .16f - .1f * hue, 1 }, dif[4] = { .3f + .7f * hue, .8f - .5f * hue, .35f + .2f * u_rnd(&s), 1 };
            GLfloat spec[4] = { .9f, .9f, .9f, 1 }, emi[4] = { 0, 0, 0, 1 };
            if (idx % 7 == 3)
                emi[0] = .35f, emi[1] = .12f;
            glPushMatrix();
            glTranslatef(x, 0, z);
            glRotatef(tt * 20.f + (float)idx * 17.f, 0, 1, 0);
            if (idx % 5 == 1) {
                glEnable(GL_COLOR_MATERIAL);   /* color material: the vertex color is ambient and diffuse */
                glColor4f(dif[0], dif[1], dif[2], 1);
            } else {
                glDisable(GL_COLOR_MATERIAL);
                glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, amb);
                glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, dif);
            }
            glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
            glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, emi);
            glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 6.f + (float)((idx * 13) % 100));
            switch (kind) {
            case 0: glEnable(GL_CULL_FACE); glShadeModel(GL_SMOOTH); g_draw(&sph); break;
            case 1: glEnable(GL_CULL_FACE); glShadeModel(GL_SMOOTH); glRotatef(70, 1, 0, 0); g_draw(&tor); break;
            case 2: glDisable(GL_CULL_FACE); glShadeModel(GL_SMOOTH); glTranslatef(0, -.3f, 0); g_draw(&shell); break;
            default: glEnable(GL_CULL_FACE); glShadeModel(GL_FLAT); g_draw(&poly); break;
            }
            glPopMatrix();
        }
    glShadeModel(GL_SMOOTH);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    for (GLenum l = GL_LIGHT0; l <= GL_LIGHT7; l++)
        glDisable(l);
    glDisable(GL_LIGHTING);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_NORMALIZE);
    glDisable(GL_CULL_FACE);
}

static void lights_fini(void)
{
    g_free(&sph), g_free(&tor), g_free(&shell), g_free(&poly), g_free(&floor_);
}

const struct gltest gltest_lights = { "lights", "8 lights (directional, positional with attenuation, spot), materials with specular/shininess/emission, color material, two-sided lighting, GL_FLAT and GL_SMOOTH, normalize; level 4: tori only", 4, lights_init, lights_draw, lights_fini };
