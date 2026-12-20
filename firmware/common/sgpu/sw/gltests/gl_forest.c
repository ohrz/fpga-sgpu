/* "forest": a pure OpenGL ES 1.1 scene, written as a normal OpenGL program.
 *
 *   terrain      one indexed heightfield in a buffer object, smooth normals
 *   trees        one trunk mesh and one crown mesh (cones) in buffer objects, drawn for each tree with its own
 *                model matrix (glPushMatrix, glTranslatef, glRotatef, glScalef) and its own color: 2 draw calls a tree
 *   light        GL_LIGHTING, one directional sun and the ambient term, GL_COLOR_MATERIAL, GL_NORMALIZE
 *   fog          GL_FOG (linear) to the color of the sky
 *   depth        GL_DEPTH_TEST (GL_LESS), back face cull
 * The camera walks on a circle through the forest. Level 1, 2, 3: 150, 600, 2000 trees and a terrain grid of 64,
 * 128, 192 cells (about 20000, 90000, 280000 triangles). */
#include "gl_util.h"
#include "gltests.h"

static struct gbuf terrain, trunk, crown;
static int ntrees, grid;
static float (*tree)[5];   /* x, z, scale, yaw, shade */
static const float EXTENT = 60.f;

static float height(float x, float z)
{
    return 2.2f * sinf(x * .11f) * cosf(z * .09f) + .9f * sinf(x * .31f + z * .23f) + .35f * sinf(z * .67f - x * .41f);
}
static v3 hnormal(float x, float z)
{
    float e = .05f, dx = height(x + e, z) - height(x - e, z), dz = height(x, z + e) - height(x, z - e);
    return vunit(V3(-dx / (2 * e), 1, -dz / (2 * e)));
}

static void ground_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    (void)arg;
    float x = (u - .5f) * 2 * EXTENT, z = (v - .5f) * 2 * EXTENT;
    *p = V3(x, height(x, z), z);
    *n = hnormal(x, z);
}

static int forest_init(int level)
{
    static const int trees[3] = { 150, 600, 2000 }, cells[3] = { 64, 128, 192 };
    ntrees = trees[level - 1], grid = cells[level - 1];
    struct mesh m = { 0 };
    m_surface(&m, grid, grid, ground_fn, NULL, 0);
    terrain = g_upload(&m);
    m_free(&m);
    m_cone(&m, 0, 1.6f, .22f, .16f, 8, 2, 1);          /* trunk */
    trunk = g_upload(&m);
    m_free(&m);
    m_cone(&m, 1.0f, 2.6f, 1.5f, .1f, 14, 1, 1);       /* three stacked cones */
    m_cone(&m, 2.0f, 3.6f, 1.2f, .08f, 14, 1, 1);
    m_cone(&m, 3.0f, 4.6f, .9f, .05f, 14, 1, 1);
    crown = g_upload(&m);
    m_free(&m);
    tree = (float (*)[5])malloc((size_t)ntrees * sizeof *tree);
    uint32_t s = 4711;
    for (int i = 0; i < ntrees; i++) {
        tree[i][0] = (u_rnd(&s) - .5f) * 1.9f * EXTENT;
        tree[i][1] = (u_rnd(&s) - .5f) * 1.9f * EXTENT;
        tree[i][2] = .7f + .8f * u_rnd(&s);
        tree[i][3] = u_rnd(&s) * 360.f;
        tree[i][4] = .75f + .5f * u_rnd(&s);
    }
    return tree ? 0 : 1;
}

static void forest_draw(double t, int w, int h)
{
    const GLfloat sky[4] = { .62f, .72f, .82f, 1 };
    glViewport(0, 0, w, h);
    glClearColor(sky[0], sky[1], sky[2], 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    /* the camera circles above the forest and looks over the trees to the horizon */
    float a = (float)t * .12f, r = 34.f;
    v3 eye = V3(r * cosf(a), height(r * cosf(a), r * sinf(a)) + 9.f, r * sinf(a));
    v3 at = V3(-r * .55f * cosf(a + .35f), 2.5f, -r * .55f * sinf(a + .35f));
    u_camera(eye, at, 60.f, .5f, 200.f, w, h);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glEnable(GL_NORMALIZE);
    const GLfloat sun[4] = { .5f, 1.f, .35f, 0 }, diff[4] = { 1, .96f, .86f, 1 }, amb[4] = { .32f, .36f, .42f, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, sun);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, diff);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glEnable(GL_FOG);
    glFogf(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 30.f);
    glFogf(GL_FOG_END, 110.f);
    glFogfv(GL_FOG_COLOR, sky);

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glColor4f(.30f, .50f, .22f, 1);
    g_draw(&terrain);
    for (int i = 0; i < ntrees; i++) {
        float x = tree[i][0], z = tree[i][1], sc = tree[i][2], k = tree[i][4];
        glPushMatrix();
        glTranslatef(x, height(x, z) - .1f, z);
        glRotatef(tree[i][3], 0, 1, 0);
        glScalef(sc, sc, sc);
        glColor4f(.38f * k, .24f * k, .12f * k, 1);
        g_draw(&trunk);
        glColor4f(.10f * k, .36f * k, .14f * k, 1);
        g_draw(&crown);
        glPopMatrix();
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_FOG);
    glDisable(GL_LIGHTING);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_NORMALIZE);
    glDisable(GL_CULL_FACE);
}

static void forest_fini(void)
{
    g_free(&terrain), g_free(&trunk), g_free(&crown);
    free(tree);
    tree = NULL;
}

const struct gltest gltest_forest = { "forest", "depth test, lighting (sun + ambient), color material, normalize, GL_FOG linear, back face cull, 2 draw calls per tree with model matrices", 3, forest_init, forest_draw, forest_fini };
