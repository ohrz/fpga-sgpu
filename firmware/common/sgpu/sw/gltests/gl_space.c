/* "space": a space station in orbit over a ringed planet. Five camera shots of 8 s with hard cuts, a period of 40 s.
 * Pure OpenGL ES 1.1, no textures.
 *
 *   shots        0 the station over the planet, a comet in the sky; 1 close to the hub and the turning wheel (an
 *                astronaut at work, a robot arm beside the astronaut, a flood light, a work pod); 2 behind a shuttle
 *                that docks at the end of the spine, the approach lights run towards the port; 3 behind three fighters
 *                with engine trails through a field of tumbling asteroids; 4 an eclipse: the moon in front of the
 *                sun, a corona, the station dark with its lit windows, then the sun comes out at the limb of the moon
 *                (a diamond ring) and lights the edges of the station. The small parts (seams, rails, clamps, the
 *                details of the shuttle and the fighters) are drawn only in the shot that is close enough.
 *   planet       a sphere with oceans, shelves, beaches, forests, deserts, mountains and ice caps (vertex colors); the
 *                triangles at the coast are cut at the coast line (two vertices at each crossing: a sharp coast);
 *                city lights on the night side (GL_ONE_MINUS_DST_COLOR, GL_ONE); a cloud shell that drifts over the
 *                ground (lit, GL_ONE_MINUS_DST_COLOR, GL_ONE) and the shadows of the clouds near the edge of the day
 *                (multiplicative: GL_ZERO, GL_ONE_MINUS_SRC_COLOR); its own depth range (glDepthRangef)
 *   culling      the planet, the clouds, the city lights and the rings in sectors with their own vertices: only the
 *                sectors that face the eye and are in the picture are drawn (glDrawElements on index ranges, in runs);
 *                the station in compact parts with a sphere each (a draw call that reaches behind the camera costs
 *                the driver CPU time for each triangle)
 *   rings        ringlets with gaps (strips with shared vertices), a faint inner ring and a narrow outer ring; the
 *                shadow of the planet on the rings is baked into the colors; the sectors hidden behind the planet are
 *                skipped
 *   moon         a faceted sphere with craters and darker plains (flat normals), its night side lit by the planet
 *   lightning    short flashes in the clouds of the night side (additive)
 *   atmosphere   a thin camera-facing ring at the rim of the planet, additive (GL_ONE, GL_ONE)
 *   station      a lattice spine, a hub with ribs, cable ducts and clamps, a cupola, tanks, a camera mast, hatches and
 *                hand rails, two habitat modules with tanks, a docking module, a rotating wheel of modules, solar
 *                arrays with cells, radiators, a dish and antennas; a robot arm with two joints (inverse kinematics);
 *                specular metal (GL_SHININESS), lit windows (GL_EMISSION) that go dark and light again one after the
 *                other (GL_ALPHA_TEST, GL_GREATER with a reference that changes with the time); blinking beacons,
 *                strobes and approach lights
 *   ships        a shuttle with engines, windows, navigation lights and brake thrusters (short puffs); faceted
 *                fighters with engine glow, trails (additive ribbons along the path) and navigation lights; a work
 *                pod with a blinking lamp circles the hub
 *   asteroids    rocks of six sizes with flat facets, each turning around its own axis (a model matrix for each); none
 *                in the line of sight of shot 3 or in front of the eclipse
 *   sky          stars (GL_POINTS), a comet with a dust tail and an ion tail, the sun with glow discs (all additive)
 * Level 1, 2, 3: finer planet, rings and moon, more rocks and more parts on the station. */
#include "gl_show.h"
#include "gltests.h"

#define PR 100.f                    /* the radius of the planet */
#define NSTAR 300
#define SHOT 8.f                    /* the length of a camera shot */
#define NSHOT 5
#define PSEC 24                     /* the planet in sectors: 24 of longitude, 6 bands of latitude */
#define PBAND 6
#define NROCK 64
#define NRS 6                       /* rock shapes */
#define MOONR 24.f

static struct gbuf planet, clouds, cities, rings, moon, comet, fighter, shuttle, shwin, shdet, fdet, astro, podm,
    rock[NRS];
static struct { v3 p, axis; float spin, ph; int shape; } rk[NROCK];
static int nrock, nband;
static GLfloat stars[NSTAR * 3];
static GLubyte starc[NSTAR * 4];
static v3 sun, pc, sun_p, moonp;               /* the sun, the planet's center, the sun in the ring frame, the moon */

static const float rs_size[NRS] = { .35f, .6f, 1.0f, 1.6f, 2.5f, 3.8f };

/* ---- helpers (candidates for gl_show.h) ------------------------------------------------------------------------ */
static void cm_facet(struct cmesh *m, v3 a, v3 b, v3 c, col k)
{
    v3 n = vunit(vcross(vsub(b, a), vsub(c, a)));
    unsigned i = cm_vertex(m, a, n, k);
    cm_vertex(m, b, n, k), cm_vertex(m, c, n, k);
    cm_tri(m, i, i + 1, i + 2);
}
/* a box between two points (a beam of the half thickness r), the orientation from the direction */
static void cm_beam(struct cmesh *m, v3 a, v3 b, float r, col c)
{
    v3 d = vsub(b, a), z = vunit(d), up = fabsf(z.y) < .9f ? V3(0, 1, 0) : V3(1, 0, 0), x = vunit(vcross(up, z)),
        y = vcross(z, x);
    v3 o = vmul(vadd(a, b), .5f);
    m4 t = { { x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, o.x, o.y, o.z, 1 } };
    cm_box(m, t, r, r, sqrtf(vdot(d, d)) * .5f, c);
}
static void cm_add_col(struct cmesh *m, const struct mesh *s, m4 x, col c) { cm_add(m, s, x, c, NULL, NULL); }
/* a cylinder along x from x0 to x1 (radius r, n sides), placed by the matrix x */
static void cm_cyl_x(struct cmesh *m, m4 x, float x0, float x1, float r0, float r1, int n, col c)
{
    struct mesh t = { 0 };
    m_cone(&t, x0, x1, r0, r1, n, 1, 0);
    cm_add_col(m, &t, m4_mul(x, m4_rot(-90, 0, 0, 1)), c);
    m_free(&t);
}
static void set_light(GLenum l, const GLfloat *pos, col diff, col spec)
{
    const GLfloat d[4] = { diff.r, diff.g, diff.b, 1 }, s[4] = { spec.r, spec.g, spec.b, 1 };
    glEnable(l);
    glLightfv(l, GL_POSITION, pos);
    glLightfv(l, GL_DIFFUSE, d);
    glLightfv(l, GL_SPECULAR, s);
}
static void material(col spec, float shine, col emit)
{
    const GLfloat s[4] = { spec.r, spec.g, spec.b, 1 }, e[4] = { emit.r, emit.g, emit.b, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, s);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, shine);
    glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, e);
}
static void cg_draw_unlit(const struct gbuf *b)
{
    glBindBuffer(GL_ARRAY_BUFFER, b->vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b->ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct cvtx), (const void *)0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct cvtx), (const void *)(6 * sizeof(float)));
    glDrawElements(GL_TRIANGLES, (GLsizei)b->ni, GL_UNSIGNED_SHORT, (const void *)0);
}

/* a mesh in compact parts, each with a sphere for the culling: a draw call that reaches behind the camera or far out of
 * the picture costs the driver CPU time for each of its triangles. The triangles go to the part of their center (a key
 * of the center: x along the spine, or the angle around x for the wheel). */
enum { PMAX = 8 };
struct parts { struct gbuf b[PMAX]; v3 c[PMAX]; float r[PMAX]; int n; };
static float key_x(v3 p) { return p.x; }
static float key_ang(v3 p) { return atan2f(p.z, p.y) * 180.f / U_PI + 180.f; }    /* 0 .. 360 degrees */
static void cm_split(const struct cmesh *m, float (*key)(v3), const float *edge, int n, struct parts *o)
{
    int *map = (int *)malloc(sizeof(int) * (m->nv ? m->nv : 1));
    o->n = 0;
    for (int k = 0; k < n; k++) {
        struct cmesh s = { 0 };
        v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
        for (unsigned i = 0; i < m->nv; i++)
            map[i] = -1;
        for (unsigned i = 0; i + 2 < m->ni; i += 3) {
            const struct cvtx *a = &m->v[m->ix[i]], *b = &m->v[m->ix[i + 1]], *c = &m->v[m->ix[i + 2]];
            float x = key(V3((a->p[0] + b->p[0] + c->p[0]) / 3.f, (a->p[1] + b->p[1] + c->p[1]) / 3.f,
                             (a->p[2] + b->p[2] + c->p[2]) / 3.f));
            if (x < edge[k] || x >= edge[k + 1])
                continue;
            unsigned q[3];
            for (int e = 0; e < 3; e++) {
                unsigned j = m->ix[i + (unsigned)e];
                if (map[j] < 0) {
                    const struct cvtx *v = &m->v[j];
                    v3 p = V3(v->p[0], v->p[1], v->p[2]);
                    map[j] = (int)cm_vertex(&s, p, V3(v->n[0], v->n[1], v->n[2]),
                                            C4(v->c[0] / 255.f, v->c[1] / 255.f, v->c[2] / 255.f, v->c[3] / 255.f));
                    lo = V3(fminf(lo.x, p.x), fminf(lo.y, p.y), fminf(lo.z, p.z));
                    hi = V3(fmaxf(hi.x, p.x), fmaxf(hi.y, p.y), fmaxf(hi.z, p.z));
                }
                q[e] = (unsigned)map[j];
            }
            cm_tri(&s, q[0], q[1], q[2]);
        }
        if (!s.ni)
            continue;
        o->c[o->n] = vmul(vadd(lo, hi), .5f);
        o->r[o->n] = sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) * .5f;
        o->b[o->n++] = cg_upload(&s);
        cm_free(&s);
    }
    free(map);
}
/* draw the parts that can be in the picture; x: the model matrix of the mesh (for the spheres) */
static void parts_draw(const struct parts *p, const struct cam *c, m4 x)
{
    for (int k = 0; k < p->n; k++)
        if (!s_outside(c, m4_point(x, p->c[k]), p->r[k], 1.25f, 160.f))
            cg_draw(&p->b[k]);
}
static struct parts station, sdet, wings, swin, wheel, wdet, wwin;
static void parts_free(struct parts *p)
{
    for (int k = 0; k < p->n; k++)
        g_free(&p->b[k]);
    p->n = 0;
}

/* glow discs in one draw call: additive, the color falls off to black at the rim; the radius is limited to an angle
 * (a light close to the camera does not fill the screen). Between s_glow_begin and s_glow_end. */
enum { GMAX = 96, GSEG = 10 };
static GLfloat gpos[GMAX * (GSEG + 1) * 3];
static GLubyte gcol[GMAX * (GSEG + 1) * 4];
static GLushort gidx[GMAX * GSEG * 3];
static int ng;
static void glow(const struct cam *c, v3 p, float r, col k, float amax)
{
    v3 d = vsub(p, c->eye);
    float z = vdot(d, c->fwd);
    if (ng == GMAX || z < .3f || k.a <= 0)
        return;
    r = fminf(r, z * amax);
    int b = ng * (GSEG + 1);
    gpos[b * 3] = p.x, gpos[b * 3 + 1] = p.y, gpos[b * 3 + 2] = p.z;
    gcol[b * 4] = (GLubyte)(u_sat(k.r * k.a) * 255), gcol[b * 4 + 1] = (GLubyte)(u_sat(k.g * k.a) * 255);
    gcol[b * 4 + 2] = (GLubyte)(u_sat(k.b * k.a) * 255), gcol[b * 4 + 3] = 255;
    for (int i = 0; i < GSEG; i++) {
        float a = (float)i / GSEG * 2 * U_PI;
        v3 q = vadd(p, vadd(vmul(c->right, r * cosf(a)), vmul(c->up, r * sinf(a))));
        int v = b + 1 + i;
        gpos[v * 3] = q.x, gpos[v * 3 + 1] = q.y, gpos[v * 3 + 2] = q.z;
        gcol[v * 4] = gcol[v * 4 + 1] = gcol[v * 4 + 2] = 0, gcol[v * 4 + 3] = 255;
        GLushort *x = &gidx[(ng * GSEG + i) * 3];
        x[0] = (GLushort)b, x[1] = (GLushort)(b + 1 + i), x[2] = (GLushort)(b + 1 + (i + 1) % GSEG);
    }
    ng++;
}
static void glow_flush(void)
{
    if (!ng)
        return;
    glVertexPointer(3, GL_FLOAT, 0, gpos);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, gcol);
    glDrawElements(GL_TRIANGLES, ng * GSEG * 3, GL_UNSIGNED_SHORT, gidx);
    ng = 0;
}

/* ---- the planet (in its own frame: center at the origin, the axis +y) -------------------------------------------- */
static float land(v3 d)
{
    return u_noise3(d.x * 2.1f + 5.f, d.y * 2.1f, d.z * 2.1f) * .65f +
           u_noise3(d.x * 5.f, d.y * 5.f + 3.f, d.z * 5.f) * .35f;
}
#define COAST .53f                  /* the height of the coast line */
/* the color of the ground at the direction d for the height h (h below COAST: the sea) */
static col surf_col(v3 d, float h)
{
    float lat = fabsf(d.y), dr = u_noise3(d.x * 4.f, d.y * 4.f + 9.f, d.z * 4.f);
    col c;
    if (h < COAST)
        c = c_mix(C3(.02f, .07f, .20f), C3(.05f, .22f, .38f), u_step(.43f, COAST, h));          /* deep sea, shelf */
    else {
        c = c_mix(C3(.48f, .45f, .30f), C3(.10f, .27f, .07f), u_step(COAST, COAST + .02f, h));  /* beach, forest */
        c = c_mix(c, C3(.30f, .37f, .12f), u_step(.62f, .68f, h));                             /* grass */
        c = c_mix(c, C3(.66f, .49f, .27f), u_step(.50f, .53f, dr) * (1 - u_step(.5f, .7f, lat)));  /* deserts */
        c = c_mix(c, C3(.40f, .36f, .32f), u_step(.72f, .75f, h));                             /* mountains */
        c = c_mix(c, C3(.85f, .86f, .88f), u_step(.79f, .81f, h));                             /* snow */
    }
    return c_mix(c, C3(.74f, .78f, .84f), u_step(.895f, .91f, lat + .08f * (h - .5f)));        /* ice caps */
}
static v3 sph(float a, float b) { return V3(cosf(b) * cosf(a), sinf(b), cosf(b) * sinf(a)); }
/* a triangle of the surface: the grid vertices if it is all land or all sea, else split at the coast line with two
 * vertices at each crossing (the color of the land and the color of the sea): a sharp coast */
enum { EHASH = 4096 };
static uint32_t ekey[EHASH], eval[EHASH];      /* the crossings on the edges of a sector: an edge -> its vertices */
static void coast_tri(struct cmesh *m, const unsigned *q, const v3 *d, const float *h)
{
    int ld[3] = { h[0] >= COAST, h[1] >= COAST, h[2] >= COAST };
    if (ld[0] == ld[1] && ld[1] == ld[2]) {
        cm_tri(m, q[0], q[1], q[2]);
        return;
    }
    unsigned poly[2][4];
    int np[2] = { 0, 0 };
    for (int e = 0; e < 3; e++) {
        int f = (e + 1) % 3;
        poly[ld[e]][np[ld[e]]++] = q[e];
        if (ld[e] != ld[f]) {
            uint32_t key = q[e] < q[f] ? q[e] << 16 | q[f] : q[f] << 16 | q[e], hs = (key * 2654435761u) >> 20, v;
            while (ekey[hs] && ekey[hs] != key)
                hs = (hs + 1) & (EHASH - 1);
            if (ekey[hs])
                v = eval[hs];
            else {
                v3 x = vunit(vadd(d[e], vmul(vsub(d[f], d[e]), (COAST - h[e]) / (h[f] - h[e]))));
                v = cm_vertex(m, vmul(x, PR), x, surf_col(x, COAST - .001f));
                cm_vertex(m, vmul(x, PR), x, surf_col(x, COAST + .001f));
                ekey[hs] = key, eval[hs] = v;
            }
            poly[0][np[0]++] = v, poly[1][np[1]++] = v + 1;
        }
    }
    for (int k = 0; k < 2; k++)
        for (int i = 2; i < np[k]; i++)
            cm_tri(m, poly[k][0], poly[k][i - 1], poly[k][i]);
}
/* a sphere in sectors (bands of latitude, then sectors of longitude), each with its own vertices and a range of
 * indices, a sphere around it for the culling and sample directions for the test of the side that faces the eye;
 * cloud: the cloud shell (only the cells with clouds), else the ground with the coast lines */
struct sectors { unsigned cell[PBAND * PSEC][2]; v3 n[PBAND * PSEC][9], c[PBAND * PSEC]; float r[PBAND * PSEC]; };
static struct sectors psec, csec;
static unsigned ccell[PBAND * PSEC][2];         /* the city lights of each sector */
static float cloud_cov(v3 d)
{
    /* bands along the latitude, swirled by a warp of the direction */
    v3 w = V3(u_noise3(d.x * 2.f + 3.f, d.y * 2.f, d.z * 2.f) - .5f,
              u_noise3(d.x * 2.f, d.y * 2.f + 7.f, d.z * 2.f) - .5f,
              u_noise3(d.x * 2.f, d.y * 2.f, d.z * 2.f + 5.f) - .5f);
    d = vadd(d, vmul(w, .7f));
    float cl = u_noise3(d.x * 3.f + 11.f, d.y * 6.f, d.z * 3.f) * .7f +
               u_noise3(d.x * 7.f, d.y * 9.f + 4.f, d.z * 7.f) * .3f;
    return .9f * u_step(.53f, .68f, cl) * (1 - u_step(.80f, .95f, fabsf(d.y)));
}
static void build_sphere(struct cmesh *m, struct sectors *sc, int nu, int nv, float rad, int cloud)
{
    float *hh = (float *)malloc(sizeof(float) * (size_t)((nu + 1) * (nv + 1)));
    for (int j = 0; j <= nv; j++)
        for (int i = 0; i <= nu; i++) {
            v3 d = sph((float)i / (float)nu * 2 * U_PI, ((float)j / (float)nv - .5f) * U_PI);
            hh[j * (nu + 1) + i] = cloud ? cloud_cov(d) : land(d);
        }
    for (int b = 0; b < PBAND; b++)
        for (int s = 0; s < PSEC; s++) {
            int j0 = b * nv / PBAND, j1 = (b + 1) * nv / PBAND, i0 = s * nu / PSEC, i1 = (s + 1) * nu / PSEC,
                k = b * PSEC + s;
            unsigned base = m->nv, w = (unsigned)(i1 - i0 + 1);
            v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
            for (int j = j0; j <= j1; j++)
                for (int i = i0; i <= i1; i++) {
                    v3 d = sph((float)i / (float)nu * 2 * U_PI, ((float)j / (float)nv - .5f) * U_PI), p = vmul(d, rad);
                    float h = hh[j * (nu + 1) + i];
                    cm_vertex(m, p, d, cloud ? C3(.92f * h, .93f * h, .96f * h) : surf_col(d, h));
                    lo = V3(fminf(lo.x, p.x), fminf(lo.y, p.y), fminf(lo.z, p.z));
                    hi = V3(fmaxf(hi.x, p.x), fmaxf(hi.y, p.y), fmaxf(hi.z, p.z));
                }
            sc->cell[k][0] = m->ni;
            memset(ekey, 0, sizeof ekey);
            for (int j = 0; j < j1 - j0; j++)
                for (int i = 0; i < i1 - i0; i++) {
                    unsigned q = base + (unsigned)j * w + (unsigned)i;
                    int g = (j0 + j) * (nu + 1) + i0 + i;
                    if (cloud) {
                        if (hh[g] + hh[g + 1] + hh[g + nu + 1] + hh[g + nu + 2] > 0)
                            cm_quad(m, q, q + w, q + w + 1, q + 1);
                        continue;
                    }
                    const unsigned t[2][3] = { { q, q + w, q + w + 1 }, { q, q + w + 1, q + 1 } };
                    const int tg[2][3] = { { g, g + nu + 1, g + nu + 2 }, { g, g + nu + 2, g + 1 } };
                    for (int e = 0; e < 2; e++) {
                        v3 dd[3];
                        float h3[3];
                        for (int c = 0; c < 3; c++) {
                            const struct cvtx *v = &m->v[t[e][c]];
                            dd[c] = V3(v->n[0], v->n[1], v->n[2]), h3[c] = hh[tg[e][c]];
                        }
                        coast_tri(m, t[e], dd, h3);
                    }
                }
            sc->cell[k][1] = m->ni - sc->cell[k][0];
            sc->c[k] = vmul(vadd(lo, hi), .5f), sc->r[k] = sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) * .5f;
            for (int q = 0; q < 9; q++)
                sc->n[k][q] = sph(((float)i0 + (float)(i1 - i0) * (float)(q % 3) * .5f) / (float)nu * 2 * U_PI,
                                  (((float)j0 + (float)(j1 - j0) * (float)(q / 3) * .5f) / (float)nv - .5f) * U_PI);
        }
    free(hh);
}
/* the sectors that face the eye and are in the picture; x: the model matrix, xinv its inverse */
static void sectors_vis(const struct sectors *sc, const struct cam *c, m4 x, m4 xinv, float rad, unsigned char *vis)
{
    v3 ep = m4_point(xinv, c->eye);
    float el = sqrtf(vdot(ep, ep)), thr = rad / el - .12f;
    v3 en = vmul(ep, 1.f / el);
    for (int k = 0; k < PBAND * PSEC; k++) {
        int v = 0;
        for (int q = 0; q < 9 && !v; q++)
            v = vdot(sc->n[k][q], en) > thr;
        vis[k] = (unsigned char)(v && !s_outside(c, m4_point(x, sc->c[k]), sc->r[k], 1.25f, 700.f));
    }
}
/* draw the cells (first index, count) whose vis is set, in runs of index ranges */
static void runs_draw(const struct gbuf *b, const unsigned (*cell)[2], const unsigned char *vis, int n, int lit)
{
    glBindBuffer(GL_ARRAY_BUFFER, b->vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b->ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct cvtx), (const void *)0);
    if (lit)
        glNormalPointer(GL_FLOAT, sizeof(struct cvtx), (const void *)(3 * sizeof(float)));
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct cvtx), (const void *)(6 * sizeof(float)));
    for (int k = 0, run = -1; k <= n; k++) {
        int v = k < n && vis[k] && cell[k][1];
        if (v && run < 0)
            run = k;
        if (!v && run >= 0) {
            unsigned f = cell[run][0], e = cell[run][0];
            for (int i = run; i < k; i++)
                e = cell[i][1] ? cell[i][0] + cell[i][1] : e;
            glDrawElements(GL_TRIANGLES, (GLsizei)(e - f), GL_UNSIGNED_SHORT, (const void *)(f * sizeof(GLushort)));
            run = -1;
        }
    }
}
static void build_planet(int nu, int nv)
{
    struct cmesh m = { 0 }, c = { 0 };
    build_sphere(&m, &psec, nu, nv, PR, 0);
    planet = cg_upload(&m);
    cm_free(&m);
    m = (struct cmesh){ 0 };
    /* city lights: small additive quads on land, in clusters, in the order of the sectors */
    enum { NCITY = 900 };
    v3 *cd = (v3 *)malloc(sizeof(v3) * NCITY);
    int *ck = (int *)malloc(sizeof(int) * NCITY), nc = 0;
    uint32_t sd = 5;
    for (int i = 0; i < 20000 && nc < NCITY; i++) {
        v3 d = vunit(V3(u_rnd(&sd) * 2 - 1, (u_rnd(&sd) * 2 - 1) * .8f, u_rnd(&sd) * 2 - 1));
        float h = land(d), k = u_noise3(d.x * 9.f, d.y * 9.f, d.z * 9.f);
        if (h < COAST + .02f || h > .74f || fabsf(d.y) > .7f || k < .5f)
            continue;
        float lon = atan2f(d.z, d.x);
        int s = (int)((lon < 0 ? lon + 2 * U_PI : lon) / (2 * U_PI) * PSEC), b = (int)((asinf(d.y) / U_PI + .5f) * PBAND);
        cd[nc] = d, ck[nc++] = (b < PBAND ? b : PBAND - 1) * PSEC + (s < PSEC ? s : PSEC - 1);
    }
    for (int k = 0; k < PBAND * PSEC; k++) {
        ccell[k][0] = c.ni;
        for (int i = 0; i < nc; i++) {
            if (ck[i] != k)
                continue;
            v3 d = cd[i], p = vmul(d, PR * 1.002f), e1 = vunit(vcross(d, V3(0, 1, 0))), e2 = vcross(d, e1);
            float s = .25f + .35f * u_hash2(i, 1), b = .5f + .5f * u_hash2(i, 2);
            col cc = C3(1.f * b, .72f * b, .35f * b);
            unsigned q = cm_vertex(&c, vadd(p, vmul(e1, -s)), d, cc);
            cm_vertex(&c, vadd(p, vmul(e2, -s)), d, cc), cm_vertex(&c, vadd(p, vmul(e1, s)), d, cc),
                cm_vertex(&c, vadd(p, vmul(e2, s)), d, cc);
            cm_quad(&c, q, q + 1, q + 2, q + 3);
        }
        ccell[k][1] = c.ni - ccell[k][0];
    }
    free(cd), free(ck);
    cities = cg_upload(&c);
    cm_free(&c);
    build_sphere(&m, &csec, nu * 5 / 6, nv * 5 / 6, PR * 1.012f, 1);
    clouds = cg_upload(&m);
    cm_free(&m);
}

/* the rings in the plane y = 0 of the ring frame (the planet frame without its turn): radii in units of PR */
#define RG0 1.12f
#define RG1 2.30f
#define RSEC 24                     /* the rings in sectors of 15 degrees, an inner and an outer half */
static unsigned rcell[2 * RSEC][2];
static v3 rcc[2 * RSEC];
static float rcr[2 * RSEC];
static col ring_col(v3 p, float r, float bright)
{
    /* the shadow: the point is behind the planet seen from the sun */
    float along = vdot(p, sun_p), side = sqrtf(fmaxf(vdot(p, p) - along * along, 0));
    float sh = along < 0 ? u_step(PR * .96f, PR * 1.04f, side) : 1.f;
    return c_mul(c_mix(C3(.60f, .50f, .38f), C3(.78f, .72f, .62f), u_sat((r - 1.5f) * 1.5f)), bright * (.07f + .85f * sh));
}
static void build_rings(int nseg)
{
    struct cmesh m = { 0 };
    for (int g = 0; g < 2; g++)
        for (int s = 0; s < RSEC; s++) {
            int i0 = s * nseg / RSEC, i1 = (s + 1) * nseg / RSEC, k0 = g * RSEC + s;
            v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
            rcell[k0][0] = m.ni;
            for (int k = 0; k < nband; k++) {
                float ra = u_mix(RG0, RG1, (float)k / (float)nband), rb = u_mix(RG0, RG1, (float)(k + 1) / (float)nband),
                    rm = (ra + rb) * .5f;
                if ((rm < 1.7f) != (g == 0))
                    continue;
                /* the density of this ringlet: a faint inner ring, a few broad gaps and many thin ones, a narrow outer
                 * ring */
                float dens = u_noise2(rm * 9.f, 3.7f) * .7f + u_hash2(k, 77) * .3f;
                int gap = dens < .32f || (rm > 1.86f && rm < 1.93f) || (rm > 1.30f && rm < 1.34f) ||
                          (rm > 2.12f && rm < 2.22f);
                float bright = .35f + .65f * u_step(.3f, .8f, dens);
                if (rm < 1.32f)                                       /* the faint inner ring */
                    gap = u_hash2(k, 5) < .3f, bright = .16f + .1f * u_hash2(k, 9);
                if (rm > 2.22f)                                       /* the narrow outer ring */
                    gap = !(rm > 2.245f && rm < 2.275f), bright = 1.f;
                if (gap)
                    continue;
                unsigned base = m.nv;
                for (int i = i0; i <= i1; i++) {                      /* a strip with shared vertices */
                    float a = (float)i / (float)nseg * 2 * U_PI;
                    v3 pa = V3(ra * PR * cosf(a), 0, ra * PR * sinf(a)), pb = V3(rb * PR * cosf(a), 0, rb * PR * sinf(a));
                    cm_vertex(&m, pa, V3(0, 1, 0), ring_col(pa, ra, bright));
                    cm_vertex(&m, pb, V3(0, 1, 0), ring_col(pb, rb, bright));
                    lo = V3(fminf(lo.x, fminf(pa.x, pb.x)), 0, fminf(lo.z, fminf(pa.z, pb.z)));
                    hi = V3(fmaxf(hi.x, fmaxf(pa.x, pb.x)), 0, fmaxf(hi.z, fmaxf(pa.z, pb.z)));
                }
                for (int i = 0; i < i1 - i0; i++) {
                    unsigned q = base + (unsigned)i * 2;
                    cm_quad(&m, q, q + 1, q + 3, q + 2);
                }
            }
            rcell[k0][1] = m.ni - rcell[k0][0];
            rcc[k0] = vmul(vadd(lo, hi), .5f), rcr[k0] = sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) * .5f;
        }
    rings = cg_upload(&m);
    cm_free(&m);
}
/* ---- the moon: craters and darker plains, flat facets -------------------------------------------------------------- */
static float moon_h(v3 d, const v3 *cc, const float *cr, int nc)
{
    float h = 0;
    for (int i = 0; i < nc; i++) {
        float x = acosf(u_clamp(vdot(d, cc[i]), -1.f, 1.f)) / cr[i];
        if (x < 1.f)
            h -= (1.f - x * x) * cr[i] * .5f;
        else if (x < 1.6f)
            h += cr[i] * .22f * (1.f - (x - 1.f) / .6f) * (1.f - (x - 1.f) / .6f);
    }
    return h;
}
static void build_moon(int nu, int nv)
{
    enum { NC = 70 };
    v3 cc[NC];
    float cr[NC];
    uint32_t sd = 21;
    for (int i = 0; i < NC; i++)
        cc[i] = vunit(V3(u_rnd(&sd) * 2 - 1, u_rnd(&sd) * 2 - 1, u_rnd(&sd) * 2 - 1)),
        cr[i] = .05f + .28f * powf(u_rnd(&sd), 3.f);
    struct cmesh m = { 0 };
    v3 *p = (v3 *)malloc(sizeof(v3) * (size_t)((nu + 1) * (nv + 1)));
    for (int j = 0; j <= nv; j++)
        for (int i = 0; i <= nu; i++) {
            v3 d = sph((float)i / (float)nu * 2 * U_PI, ((float)j / (float)nv - .5f) * U_PI);
            p[j * (nu + 1) + i] = vmul(d, MOONR * (1.f + moon_h(d, cc, cr, NC) * .5f));
        }
    for (int j = 0; j < nv; j++)
        for (int i = 0; i < nu; i++) {
            v3 a = p[j * (nu + 1) + i], b = p[j * (nu + 1) + i + 1], c = p[(j + 1) * (nu + 1) + i],
               d = p[(j + 1) * (nu + 1) + i + 1];
            v3 md = vunit(vadd(a, d));
            float mare = u_step(.5f, .62f, u_noise3(md.x * 2.f + 3.f, md.y * 2.f, md.z * 2.f));
            float r = sqrtf(vdot(vadd(a, d), vadd(a, d))) * .5f / MOONR;
            col k = c_mul(c_mix(C3(.62f, .60f, .57f), C3(.30f, .30f, .31f), mare), .85f + 1.2f * (r - 1.f) +
                          .15f * u_hash2(i, j));
            if (j > 0)
                cm_facet(&m, a, c, b, k);
            if (j < nv - 1)
                cm_facet(&m, b, c, d, k);
        }
    free(p);
    moon = cg_upload(&m);
    cm_free(&m);
}

/* ---- the comet: at infinity (drawn around the eye like the stars), a head and two tails, additive ---------------- */
static void build_comet(void)
{
    struct cmesh m = { 0 };
    v3 cd = vunit(V3(-.19f, .04f, -.98f)), away = vunit(vsub(vmul(sun, -1.f), vmul(cd, vdot(vmul(sun, -1.f), cd))));
    v3 side = vunit(vcross(cd, away));
    const float R = 400.f;
    /* two tails: the dust tail curves and is yellow-white, the ion tail is straight and blue */
    for (int k = 0; k < 2; k++) {
        enum { NS = 14 };
        float len = k ? 95.f : 70.f;
        col c0 = k ? C3(.30f, .55f, 1.f) : C3(1.f, .92f, .75f);
        unsigned base = m.nv;
        for (int j = 0; j <= NS; j++) {
            float s = (float)j / NS, w = (k ? 1.2f : 2.5f) + s * (k ? 3.5f : 12.f),
                b = powf(1.f - s, 1.5f) * (k ? .55f : .7f);
            v3 c = vadd(vmul(cd, R), vadd(vmul(away, len * s), vmul(side, k ? 0 : 14.f * s * s)));
            for (int e = 0; e < 3; e++)
                cm_vertex(&m, vadd(c, vmul(side, w * (float)(e - 1))), cd, e == 1 ? c_mul(c0, b) : C3(0, 0, 0));
        }
        for (int j = 0; j < NS; j++)
            for (int e = 0; e < 2; e++) {
                unsigned a = base + (unsigned)(j * 3 + e);
                cm_quad(&m, a, a + 3, a + 4, a + 1);
            }
    }
    /* the head: a small disc */
    v3 h = vmul(cd, R), up = vunit(vcross(side, cd));
    unsigned c = cm_vertex(&m, h, cd, C3(1.f, 1.f, .95f));
    for (int i = 0; i < 12; i++) {
        float a = (float)i / 12.f * 2 * U_PI;
        cm_vertex(&m, vadd(h, vadd(vmul(side, 3.2f * cosf(a)), vmul(up, 3.2f * sinf(a)))), cd, C3(0, 0, 0));
    }
    for (int i = 0; i < 12; i++)
        cm_tri(&m, c, c + 1 + (unsigned)i, c + 1 + (unsigned)((i + 1) % 12));
    comet = cg_upload(&m);
    cm_free(&m);
}

/* ---- the station: the spine along x, the wheel turns around x ---------------------------------------------------- */
static col metal(uint32_t *sd)
{
    float g = .45f + .3f * u_rnd(sd);
    float k = u_rnd(sd);
    return k < .08f ? C3(.80f, .42f, .08f) : k < .14f ? C3(.70f, .68f, .62f) : k < .2f ? C3(.10f, .11f, .12f) : C3(g,
        g, g * 1.06f);
}
/* a solar wing in the plane y = 0 from x = 0 to 2.6, z from 0 to 12: cells (only the top faces) on a thin back plate,
 * a gold frame */
static void solar_wing(struct cmesh *m, m4 x, int nc, int nr)
{
    float cw = 2.6f / (float)nc, ch = 12.f / (float)nr;
    for (int j = 0; j < nr; j++)
        for (int i = 0; i < nc; i++) {
            float g = u_hash2(i, j + nr), x0 = cw * (float)i + cw * .06f, x1 = cw * (float)(i + 1) - cw * .06f,
                  z0 = ch * (float)j + ch * .05f, z1 = ch * (float)(j + 1) - ch * .05f;
            col c = c_mix(C3(.05f, .09f, .25f), C3(.10f, .18f, .42f), g);
            v3 n = m4_normal(x, V3(0, 1, 0));
            unsigned q = cm_vertex(m, m4_point(x, V3(x0, .035f, z0)), n, c);
            cm_vertex(m, m4_point(x, V3(x0, .035f, z1)), n, c), cm_vertex(m, m4_point(x, V3(x1, .035f, z1)), n, c),
                cm_vertex(m, m4_point(x, V3(x1, .035f, z0)), n, c);
            cm_quad(m, q, q + 1, q + 2, q + 3);
        }
    cm_box(m, m4_mul(x, m4_trans(1.3f, 0, 6.f)), 1.3f, .03f, 6.f, C3(.22f, .22f, .25f));     /* the back plate */
    col gold = C3(.80f, .58f, .18f);
    for (int j = 0; j <= nr; j += nr / 2)
        cm_box(m, m4_mul(x, m4_trans(1.3f, 0, ch * (float)j)), 1.32f, .05f, .05f, gold);
    cm_box(m, m4_mul(x, m4_trans(2.62f, 0, 6.f)), .05f, .05f, 6.02f, gold);
    cm_box(m, m4_mul(x, m4_trans(-.2f, 0, 6.f)), .08f, .08f, 6.1f, C3(.6f, .6f, .62f));
}
/* a hand rail along x at the angle a (degrees) on a cylinder of the radius r around x: a bar on posts */
static void hand_rail(struct cmesh *m, float x0, float x1, float a, float r, col c)
{
    m4 ra = m4_rot(a, 1, 0, 0);
    cm_beam(m, m4_point(ra, V3(x0, r + .3f, 0)), m4_point(ra, V3(x1, r + .3f, 0)), .035f, c);
    for (float x = x0; x <= x1 + .01f; x += 1.f)
        cm_beam(m, m4_point(ra, V3(x, r, 0)), m4_point(ra, V3(x, r + .3f, 0)), .03f, c);
}
/* a window: the alpha is a random key for the alpha test (windows go dark and light again one after the other) */
static col win(col c, float key) { c.a = .04f + .96f * key; return c; }
/* a tank along x from x0 to x1 (radius r) with rounded ends and straps, placed by the matrix x */
static void tank_x(struct cmesh *m, struct cmesh *d, m4 x, float x0, float x1, float r, int n, col c, col strap)
{
    cm_cyl_x(m, x, x0, x1, r, r, n, c);
    cm_cyl_x(m, x, x1, x1 + r * .45f, r, r * .45f, n, c);
    cm_cyl_x(m, m4_mul(x, m4_mul(m4_trans(x0 + x1, 0, 0), m4_rot(180, 0, 1, 0))), x1, x1 + r * .45f, r, r * .45f, n, c);
    for (int k = 1; k <= 2; k++) {
        float xs = u_mix(x0, x1, (float)k / 3.f);
        cm_cyl_x(d, x, xs - .06f, xs + .06f, r * 1.06f, r * 1.06f, n, strap);
    }
}
/* the parts of the hub with a purpose (in place of random boxes): cable ducts with clamps, a cupola with windows, the
 * turret of the robot arm, a flood light on a boom for the work place of the astronaut, tanks, a camera on a mast */
static void hub_parts(struct cmesh *m, struct cmesh *d, struct cmesh *sw, int sides)
{
    const col dark = C3(.16f, .17f, .19f), grey = C3(.58f, .59f, .62f), white = C3(.82f, .82f, .80f),
        foil = C3(.80f, .62f, .25f);
    static const float duct[3] = { 101.25f, 168.75f, 303.75f };
    for (int i = 0; i < 3; i++) {                           /* cable ducts along the hub, clamps */
        m4 ra = m4_rot(duct[i], 1, 0, 0);
        cm_beam(m, m4_point(ra, V3(-5.9f, 3.1f, 0)), m4_point(ra, V3(5.9f, 3.1f, 0)), .075f, i ? grey : foil);
        for (int k = 0; k < 10; k++)
            cm_box(d, m4_mul(ra, m4_trans(-5.4f + (float)k * 1.2f, 3.08f, 0)), .05f, .09f, .13f, dark);
    }
    /* the cupola at the angle 112, x 3.75: a ring, a frame with six windows and a window on top */
    m4 cu = m4_mul(m4_rot(112.f, 1, 0, 0), m4_trans(3.75f, 2.95f, 0));
    struct mesh t = { 0 };
    m_cone(&t, 0, .35f, 1.0f, 1.0f, 12, 1, 0);
    cm_add_col(m, &t, cu, grey);
    m_free(&t);
    m_cone(&t, .35f, .9f, .95f, .62f, 6, 1, 0);
    cm_add_col(m, &t, cu, white);
    m_free(&t);
    m_cone(&t, .9f, .92f, .62f, .0f, 6, 1, 0);
    cm_add_col(m, &t, cu, white);
    m_free(&t);
    for (int k = 0; k < 6; k++) {
        float a = ((float)k + .5f) / 6.f * 360.f;
        m4 w = m4_mul(cu, m4_mul(m4_rot(-a, 0, 1, 0), m4_trans(.80f, .62f, 0)));
        cm_box(sw, m4_mul(w, m4_rot(-21.f, 0, 0, 1)), .03f, .2f, .26f, C3(1.f, .82f, .55f));
    }
    cm_box(sw, m4_mul(cu, m4_trans(0, .93f, 0)), .3f, .02f, .3f, C3(1.f, .82f, .55f));
    /* the turret of the robot arm (the arm itself moves: arm_draw) at the angle 70, x 1.25 */
    m4 tu = m4_mul(m4_rot(70.f, 1, 0, 0), m4_trans(1.25f, 3.0f, 0));
    m_cone(&t, 0, .45f, .55f, .45f, 12, 1, 0);
    cm_add_col(m, &t, tu, white);
    m_free(&t);
    cm_box(m, m4_mul(tu, m4_trans(0, .5f, 0)), .3f, .12f, .3f, dark);
    /* the flood light: a boom at the angle 20, x -5.4, the lamp head towards the astronaut */
    m4 fb = m4_rot(20.f, 1, 0, 0);
    v3 f0 = m4_point(fb, V3(-5.4f, 3.0f, 0)), f1 = m4_point(fb, V3(-5.4f, 5.2f, 0)),
       f2 = m4_point(fb, V3(-4.6f, 5.4f, .3f));
    cm_beam(d, f0, f1, .06f, grey), cm_beam(d, f1, f2, .05f, grey);
    cm_box(d, m4_mul(fb, m4_trans(-4.5f, 5.4f, .3f)), .18f, .14f, .14f, dark);
    /* propellant tanks in pairs below the hub (the angle 225 and 255), straps */
    for (int k = 0; k < 2; k++)
        for (int e = -1; e <= 1; e += 2)
            tank_x(m, d, m4_mul(m4_rot(225.f + (float)k * 30.f, 1, 0, 0), m4_trans(0, 3.45f, 0)), e > 0 ? .6f : -4.3f,
                   e > 0 ? 4.3f : -.6f, .42f, sides / 2, white, dark);
    /* a camera on a mast at the angle 340, x 4.4 */
    m4 cm = m4_mul(m4_rot(340.f, 1, 0, 0), m4_trans(4.4f, 3.0f, 0));
    cm_beam(d, m4_point(cm, V3(0, 0, 0)), m4_point(cm, V3(0, 1.1f, 0)), .04f, grey);
    cm_box(d, m4_mul(cm, m4_trans(0, 1.2f, 0)), .16f, .12f, .12f, white);
    cm_cyl_x(d, m4_mul(cm, m4_trans(0, 1.2f, 0)), -.32f, -.16f, .07f, .09f, 8, dark);
    (void)sides;
}
/* the robot arm: an upper arm and a fore arm with a gripper, each along +z from the joint (length 1 is scaled out:
 * two meshes of the real lengths) */
#define ARM_U 2.7f
#define ARM_F 2.5f
static struct gbuf armu, armf;
static void build_arm(void)
{
    struct cmesh u = { 0 }, f = { 0 };
    const col white = C3(.85f, .85f, .82f), dark = C3(.16f, .17f, .19f), grey = C3(.55f, .56f, .58f);
    cm_box(&u, m4_trans(0, 0, ARM_U * .5f), .13f, .13f, ARM_U * .5f, white);
    cm_cyl_x(&u, m4_id(), -.22f, .22f, .2f, .2f, 10, dark);                     /* the shoulder joint */
    cm_box(&u, m4_trans(0, .15f, ARM_U * .5f), .04f, .03f, ARM_U * .35f, grey);  /* a cable */
    cm_box(&f, m4_trans(0, 0, ARM_F * .5f), .1f, .1f, ARM_F * .5f, white);
    cm_cyl_x(&f, m4_id(), -.2f, .2f, .17f, .17f, 10, dark);                     /* the elbow */
    cm_box(&f, m4_trans(0, 0, ARM_F + .1f), .16f, .16f, .1f, dark);              /* the wrist and the gripper */
    for (int e = -1; e <= 1; e += 2)
        cm_box(&f, m4_trans((float)e * .1f, 0, ARM_F + .32f), .03f, .07f, .14f, grey);
    armu = cg_upload(&u), armf = cg_upload(&f);
    cm_free(&u), cm_free(&f);
}
/* a matrix that puts +z along the way from p to q, +y close to up */
static m4 seg_frame(v3 p, v3 q, v3 up)
{
    v3 z = vunit(vsub(q, p)), x = vunit(vcross(up, z)), y = vcross(z, x);
    m4 r = { { x.x, x.y, x.z, 0, y.x, y.y, y.z, 0, z.x, z.y, z.z, 0, p.x, p.y, p.z, 1 } };
    return r;
}
/* the arm reaches from its turret to a point beside the astronaut that moves slowly (two joints, an inverse
 * kinematics in the plane of the shoulder, the target and the normal of the hub) */
static void arm_draw(float t, v3 *grip)
{
    m4 tu = m4_rot(70.f, 1, 0, 0), wk = m4_rot(48.f, 1, 0, 0);
    v3 sh = m4_point(tu, V3(1.25f, 3.6f, 0)), up = m4_normal(tu, V3(0, 1, 0));
    v3 tg = m4_point(wk, V3(-2.4f + .5f * sinf(t * .45f), 4.3f + .25f * sinf(t * .7f), .4f * sinf(t * .33f)));
    v3 dv = vsub(tg, sh);
    float dl = sqrtf(vdot(dv, dv));
    dl = fminf(dl, ARM_U + ARM_F - .05f);
    v3 dir = vunit(dv);
    float a = (ARM_U * ARM_U + dl * dl - ARM_F * ARM_F) / (2.f * dl), hh = sqrtf(fmaxf(ARM_U * ARM_U - a * a, 0));
    v3 pp = vunit(vsub(up, vmul(dir, vdot(up, dir)))), el = vadd(sh, vadd(vmul(dir, a), vmul(pp, hh)));
    v3 tip = vadd(sh, vmul(dir, dl));
    m4 mu = seg_frame(sh, el, up), mf = seg_frame(el, tip, up);
    glPushMatrix();
    glMultMatrixf(mu.m);
    cg_draw(&armu);
    glPopMatrix();
    glPushMatrix();
    glMultMatrixf(mf.m);
    cg_draw(&armf);
    glPopMatrix();
    *grip = vadd(tip, vmul(vunit(vsub(tip, el)), .45f));
}
static void build_station(int level)
{
    struct cmesh m = { 0 }, d = { 0 }, wg = { 0 }, w = { 0 }, wd = { 0 }, sw = { 0 }, ww = { 0 };
    struct mesh t = { 0 };
    uint32_t sd = 3;
    const col grey = C3(.58f, .59f, .62f), dark = C3(.16f, .17f, .19f), white = C3(.82f, .82f, .80f),
        orange = C3(.85f, .45f, .10f), lamp = C3(.7f, .9f, 1.f);
    int sides = level == 1 ? 14 : 20;
    m4 rx = m4_rot(-90, 0, 0, 1);    /* +y of a cone to +x */
    /* the spine: a square lattice from x = -24 to 24, a cable tray inside, boxes of equipment at some nodes */
    for (int i = 0; i < 24; i++) {
        float x0 = -24.f + (float)i * 2.f, x1 = x0 + 2.f;
        if (x0 > -6.f && x1 < 6.f)
            continue;
        for (int k = 0; k < 4; k++) {
            float y0 = k & 1 ? .8f : -.8f, z0 = k & 2 ? .8f : -.8f;
            cm_beam(&m, V3(x0, y0, z0), V3(x1, y0, z0), .09f, grey);
        }
        cm_beam(&m, V3(x0, -.8f, -.8f), V3(x1, .8f, -.8f), .05f, dark),
            cm_beam(&m, V3(x0, .8f, .8f), V3(x1, -.8f, .8f), .05f, dark);
        cm_beam(&m, V3(x0, .8f, -.8f), V3(x1, .8f, .8f), .05f, dark),
            cm_beam(&m, V3(x0, -.8f, .8f), V3(x1, -.8f, -.8f), .05f, dark);
        cm_box(&d, m4_trans((x0 + x1) * .5f, -.3f, 0), 1.f, .08f, .22f, C3(.35f, .33f, .30f));
        if (u_hash2(i, 3) < .45f)
            cm_box(&m, m4_trans(x0 + 1.f, .1f, (u_hash2(i, 4) - .5f) * .6f), .35f, .3f, .25f, metal(&sd));
    }
    /* the hub: a cylinder along x with ribs, end caps, seams, hatches and hand rails */
    m_cone(&t, -6.f, 6.f, 3.f, 3.f, sides, 6, 0);
    cm_add_col(&m, &t, rx, grey);
    m_free(&t);
    for (int i = 0; i < 5; i++) {
        m_cone(&t, -.25f, .25f, 3.25f, 3.25f, sides, 1, 0);
        cm_add_col(&m, &t, m4_mul(m4_trans(-5.f + (float)i * 2.5f, 0, 0), rx), dark);
        m_free(&t);
    }
    for (int s = -1; s <= 1; s += 2) {
        m_cone(&t, 6.f, 7.2f, 3.f, 1.6f, sides, 1, 0);
        cm_add_col(&m, &t, s > 0 ? rx : m4_rot(90, 0, 0, 1), white);
        m_free(&t);
    }
    m_cone(&t, 7.2f, 9.5f, 1.2f, 1.2f, 10, 1, 0);
    cm_add_col(&m, &t, rx, grey);
    m_free(&t);
    m_torus(&t, 1.35f, .2f, 16, 6);
    cm_add_col(&m, &t, m4_mul(m4_trans(9.5f, 0, 0), m4_rot(90, 0, 0, 1)), orange);
    m_free(&t);
    hub_parts(&m, &d, &sw, sides);
    for (int i = 0; i < sides; i++) {                       /* seams between the panels of the hub */
        float a = ((float)i + .5f) / (float)sides * 360.f;
        for (int k = 0; k < 4; k++)
            cm_box(&d, m4_mul(m4_rot(a, 1, 0, 0), m4_trans(-3.75f + (float)k * 2.5f, 3.0f, 0)), 1.0f, .02f, .025f, dark);
    }
    for (int i = 0; i < 8; i++) {                           /* hatches: a dark frame, a lighter door, a lamp */
        float a = 20.f + (float)i * 45.f, x = -3.75f + (float)(i % 4) * 2.5f + .3f;
        m4 h = m4_mul(m4_rot(a, 1, 0, 0), m4_trans(x, 3.0f, 0));
        cm_box(&d, h, .5f, .03f, .42f, dark);
        cm_box(&d, m4_mul(h, m4_trans(0, .03f, 0)), .4f, .02f, .32f, C3(.74f, .72f, .66f));
        cm_box(&sw, m4_mul(h, m4_trans(.56f, .03f, 0)), .05f, .03f, .05f, i & 1 ? C3(.3f, 1.f, .4f) : C3(1.f, .8f, .4f));
    }
    for (int i = 0; i < 4; i++)
        hand_rail(&d, -5.5f, 5.5f, 30.f + (float)i * 90.f, 3.0f, C3(.9f, .8f, .2f));
    for (int s = -1; s <= 1; s += 2)                        /* thrusters at the ends of the hub */
        for (int i = 0; i < 4; i++) {
            m4 h = m4_mul(m4_rot(45.f + (float)i * 90.f, 1, 0, 0), m4_trans((float)s * 5.6f, 3.2f, 0));
            cm_box(&d, h, .25f, .2f, .25f, C3(.7f, .7f, .68f));
            for (int k = -1; k <= 1; k++)
                cm_box(&d, m4_mul(h, m4_trans((float)k * .14f, .22f, 0)), .05f, .04f, .05f, dark);
        }
    for (int i = 0; i < 16; i++) {       /* window rows on the hub */
        float a = (float)i / 16.f * 360.f;
        for (int k = 0; k < 12; k++)
            cm_box(&sw, m4_mul(m4_rot(a, 1, 0, 0),
                m4_trans(-4.4f + (float)(k / 3) * 2.5f + (float)(k % 3) * .5f, 3.02f, 0)),
                   .16f, .02f, .08f, win(u_hash2(i, k) < .15f ? C3(1.f, .7f, .35f) : lamp, u_hash2(i * 7, k + 40)));
    }
    /* two habitat modules beside the spine at x -11.5 .. -6.8, z = +-2.6 */
    for (int s = -1; s <= 1; s += 2) {
        m4 b = m4_trans(0, 0, (float)s * 2.6f);
        cm_cyl_x(&m, b, -11.f, -6.8f, 1.3f, 1.3f, sides, white);
        cm_cyl_x(&m, b, -11.8f, -11.f, .8f, 1.3f, sides, grey);
        for (int k = 0; k < 3; k++)
            cm_cyl_x(&m, b, -10.6f + (float)k * 1.4f, -10.4f + (float)k * 1.4f, 1.38f, 1.38f, sides,
                k == 1 ? orange : dark);
        for (int k = 0; k < 6; k++)                         /* windows on the outer side */
            cm_box(&sw, m4_mul(b,
                m4_mul(m4_rot((float)s * 90.f + 20.f, 1, 0, 0), m4_trans(-10.f + (float)k * .55f, 1.31f, 0))),
                   .16f, .02f, .2f, win(k == 3 ? C3(1.f, .7f, .35f) : lamp, u_hash2(k + 3 * s, 17)));
        for (int k = -1; k <= 1; k += 2)                    /* tanks on the modules */
            tank_x(&m, &d, m4_mul(b, m4_mul(m4_rot((float)s * 90.f + (float)k * 50.f + 180.f, 1, 0, 0),
                                             m4_trans(0, 1.62f, 0))), -10.5f, -7.6f, .3f, 10, C3(.80f, .62f, .25f),
                   C3(.16f, .17f, .19f));
        hand_rail(&d, -10.8f, -7.2f, (float)s * 90.f - 40.f, 1.3f, C3(.9f, .8f, .2f));
    }
    /* the docking module at the end of the spine (x -24 .. -28.6), a ring, a cross as a target */
    cm_cyl_x(&m, m4_id(), -28.4f, -23.6f, 1.5f, 1.5f, sides, white);
    cm_cyl_x(&m, m4_id(), -26.4f, -25.8f, 1.62f, 1.62f, sides, orange);
    m_torus(&t, 1.2f, .22f, 18, 6);
    cm_add_col(&m, &t, m4_mul(m4_trans(-28.6f, 0, 0), m4_rot(90, 0, 0, 1)), C3(.85f, .85f, .82f));
    m_free(&t);
    cm_box(&m, m4_trans(-28.45f, 0, 0), .05f, .9f, .08f, dark);
    cm_box(&m, m4_trans(-28.45f, 0, 0), .05f, .08f, .9f, dark);
    for (int k = 0; k < 4; k++)
        cm_box(&sw, m4_mul(m4_rot((float)k * 90.f + 45.f, 1, 0, 0), m4_trans(-28.5f, 1.5f, 0)), .08f, .08f, .08f,
               k & 1 ? C3(1.f, .3f, .2f) : C3(.3f, 1.f, .4f));
    /* solar arrays: four wings at each end of the spine */
    for (int e = -1; e <= 1; e += 2)
        for (int k = 0; k < 2; k++) {
            float x = (float)e * (14.f + (float)k * 5.f);
            for (int s = -1; s <= 1; s += 2) {
                m4 x0 = s > 0 ? m4_trans(x - 1.3f, 0, 1.f) : m4_mul(m4_trans(x + 1.3f, 0, -1.f), m4_rot(180, 0, 1, 0));
                solar_wing(&wg, m4_mul(x0, m4_rot(-25.f, 0, 0, 1)), level == 1 ? 4 : 6, level == 1 ? 10 : 16);
            }
            cm_cyl_x(&m, m4_id(), x - .35f, x + .35f, 1.0f, 1.0f, 10, dark);         /* the joint */
        }
    /* radiators: white fins above and below the spine */
    for (int e = -1; e <= 1; e += 2)
        for (int s = -1; s <= 1; s += 2) {
            for (int i = 0; i < 3; i++)
                cm_box(&m, m4_trans((float)e * (8.5f + (float)i * 1.3f), (float)s * 3.2f, 0), .5f, 2.3f, .06f,
                       C3(.9f, .9f, .88f));
            cm_beam(&m, V3((float)e * 7.8f, (float)s * .8f, 0), V3((float)e * 7.8f, (float)s * 5.5f, 0), .07f, dark);
            for (int i = 0; i < 3; i++)                     /* the pipes along the fins */
                cm_beam(&d, V3((float)e * (8.5f + (float)i * 1.3f), (float)s * 1.0f, .09f),
                        V3((float)e * (8.5f + (float)i * 1.3f), (float)s * 5.4f, .09f), .03f, C3(.6f, .6f, .6f));
        }
    /* a dish on a mast at the other end */
    cm_beam(&m, V3(24.f, 0, 0), V3(27.f, 0, 0), .15f, grey);
    m_cone(&t, 0, 1.0f, .2f, 2.4f, 18, 2, 0);
    cm_add_col(&m, &t, m4_mul(m4_trans(27.f, 0, 0), rx), white);
    m_free(&t);
    cm_beam(&m, V3(27.2f, 0, 0), V3(28.6f, 0, 0), .05f, dark);
    /* antennas: masts on the hub and the modules */
    static const float ant[5][4] = { { -2.f, 80.f, 3.2f, 5.f }, { 4.f, 160.f, 3.2f, 3.5f }, { -4.6f, 270.f, 3.2f, 4.f },
                                     { 1.5f, 330.f, 3.2f, 2.6f }, { 20.f, 90.f, .8f, 4.5f } };
    for (int i = 0; i < 5; i++) {
        m4 ra = m4_rot(ant[i][1], 1, 0, 0);
        cm_beam(&m, m4_point(ra, V3(ant[i][0], ant[i][2], 0)), m4_point(ra, V3(ant[i][0], ant[i][2] + ant[i][3], 0)),
            .06f,
                white);
        cm_beam(&d, m4_point(ra, V3(ant[i][0] - .5f, ant[i][2] + ant[i][3] * .7f, 0)),
                m4_point(ra, V3(ant[i][0] + .5f, ant[i][2] + ant[i][3] * .7f, 0)), .03f, white);
    }
    static const float ex[7] = { -40.f, -20.f, -12.f, -6.5f, 6.5f, 17.f, 40.f };
    cm_split(&m, key_x, ex, 6, &station), cm_split(&d, key_x, ex, 6, &sdet), cm_split(&wg, key_x, ex, 6, &wings);
    cm_split(&sw, key_x, ex, 6, &swin);
    cm_free(&m), cm_free(&d), cm_free(&wg), cm_free(&sw);
    /* the wheel: modules on a ring of radius 14 in the plane x = 0, tubes between them, four spokes */
    const int nmod = 12;
    for (int i = 0; i < nmod; i++) {
        float a = (float)i / (float)nmod * 360.f, a2 = ((float)i + .5f) / (float)nmod * 2 * U_PI;
        m4 r = m4_rot(a, 1, 0, 0);
        cm_box(&w, m4_mul(r, m4_trans(0, 14.f, 0)), 2.0f, 1.1f, 2.6f, metal(&sd));
        cm_box(&w, m4_mul(r, m4_trans(0, 15.2f, 0)), 1.6f, .12f, 2.2f, dark);
        for (int s2 = -1; s2 <= 1; s2 += 2)
            for (int k = 0; k < 2; k++)
                cm_box(&w, m4_mul(r, m4_trans((float)s2 * 2.03f, 13.6f + (float)k * .75f, 0)), .05f, .3f, 2.4f,
                       metal(&sd));
        for (int k = 0; k < 5; k++)
            for (int s = -1; s <= 1; s += 2)
                cm_box(&ww, m4_mul(r, m4_trans((float)s * 2.02f, 14.2f, -1.8f + (float)k * .9f)), .02f, .22f, .3f,
                       win(k == 2 ? C3(1.f, .55f, .2f) : lamp, u_hash2(i * 10 + k, s + 5)));
        /* a tube to the next module (along the circle) */
        v3 p0 = V3(0, 14.f * cosf(a2 - .12f), 14.f * sinf(a2 - .12f)),
            p1 = V3(0, 14.f * cosf(a2 + .12f), 14.f * sinf(a2 + .12f));
        cm_beam(&w, p0, p1, .55f, grey);
        for (int e = -1; e <= 1; e += 2)                    /* water tanks below the module */
            tank_x(&w, &w, m4_mul(r, m4_mul(m4_trans((float)e * .9f, 12.6f, 0), m4_rot(90, 0, 1, 0))), -2.f, 2.f, .32f, 8,
                   C3(.75f, .76f, .78f), C3(.16f, .17f, .19f));
        /* the small parts: a rail on the roof, a hatch on each side, a small dish, vents */
        cm_beam(&wd, m4_point(r, V3(-1.4f, 15.45f, -1.8f)), m4_point(r, V3(-1.4f, 15.45f, 1.8f)), .03f,
            C3(.9f, .8f, .2f));
        cm_beam(&wd, m4_point(r, V3(1.4f, 15.45f, -1.8f)), m4_point(r, V3(1.4f, 15.45f, 1.8f)), .03f, C3(.9f, .8f, .2f));
        for (int s = -1; s <= 1; s += 2) {
            cm_box(&wd, m4_mul(r, m4_trans((float)s * 2.04f, 13.5f, 1.9f)), .03f, .45f, .35f, dark);
            cm_box(&wd, m4_mul(r, m4_trans((float)s * 2.06f, 13.5f, 1.9f)), .02f, .36f, .26f, C3(.75f, .73f, .68f));
        }
        if (i % 3 == 1) {
            cm_beam(&wd, m4_point(r, V3(0, 15.3f, 0)), m4_point(r, V3(0, 16.2f, 0)), .05f, white);
            m_cone(&t, 0, .3f, .05f, .6f, 12, 1, 0);
            cm_add_col(&wd, &t, m4_mul(r, m4_trans(0, 16.2f, 0)), white);
            m_free(&t);
        }
        for (int k = 0; k < 4; k++)
            cm_box(&wd, m4_mul(r, m4_trans(-.9f + (float)k * .6f, 15.33f, -1.2f)), .2f, .03f, .5f, C3(.3f, .3f, .32f));
    }
    for (int i = 0; i < 4; i++) {
        float a = ((float)i / 4.f + 1.f / 24.f) * 2 * U_PI;
        cm_beam(&w, V3(0, 3.2f * cosf(a), 3.2f * sinf(a)), V3(0, 13.f * cosf(a), 13.f * sinf(a)), .35f, white);
        cm_beam(&wd, V3(.4f, 3.6f * cosf(a), 3.6f * sinf(a)), V3(.4f, 12.6f * cosf(a), 12.6f * sinf(a)), .04f,
                C3(.9f, .8f, .2f));
    }
    static const float ea[5] = { 0, 90.f, 180.f, 270.f, 361.f };
    cm_split(&w, key_ang, ea, 4, &wheel), cm_split(&wd, key_ang, ea, 4, &wdet), cm_split(&ww, key_ang, ea, 4, &wwin);
    cm_free(&w), cm_free(&wd), cm_free(&ww);
}

/* ---- an astronaut on the hub (feet at the origin, up +y, looking +z), a tether to the hand rail ------------------ */
static void build_astronaut(void)
{
    struct cmesh m = { 0 };
    const col suit = C3(.92f, .92f, .90f), pack = C3(.75f, .75f, .72f), gold = C3(.9f, .65f, .2f);
    cm_box(&m, m4_trans(0, 1.05f, 0), .24f, .30f, .16f, suit);                    /* body */
    cm_box(&m, m4_trans(0, 1.05f, -.26f), .22f, .30f, .12f, pack);                 /* back pack */
    cm_box(&m, m4_trans(0, 1.52f, 0), .15f, .15f, .15f, suit);                     /* helmet */
    cm_box(&m, m4_trans(0, 1.52f, .13f), .11f, .09f, .04f, gold);                  /* visor */
    for (int s = -1; s <= 1; s += 2) {
        cm_beam(&m, V3((float)s * .30f, 1.30f, 0), V3((float)s * .36f, .95f, .25f), .07f, suit);   /* arms */
        cm_beam(&m, V3((float)s * .36f, .95f, .25f), V3((float)s * .22f, .9f, .5f), .06f, suit);
        cm_beam(&m, V3((float)s * .12f, .76f, 0), V3((float)s * .16f, .05f, .12f), .09f, suit);    /* legs */
    }
    cm_beam(&m, V3(.2f, .9f, -.2f), V3(.9f, .25f, -.9f), .015f, C3(.9f, .9f, .9f));                /* tether */
    astro = cg_upload(&m);
    cm_free(&m);
}

/* ---- a work pod: a box with a window and two arms, nose to +z -------------------------------------------------- */
static void build_pod(void)
{
    struct cmesh m = { 0 };
    const col y = C3(.9f, .7f, .15f), g = C3(.4f, .4f, .42f);
    cm_box(&m, m4_trans(0, 0, 0), .45f, .4f, .5f, y);
    cm_box(&m, m4_trans(0, .1f, .5f), .3f, .2f, .04f, C3(.08f, .12f, .18f));
    cm_box(&m, m4_trans(0, -.45f, 0), .3f, .06f, .3f, g);
    for (int s = -1; s <= 1; s += 2) {
        cm_beam(&m, V3((float)s * .3f, -.2f, .5f), V3((float)s * .35f, -.3f, 1.1f), .04f, g);
        cm_beam(&m, V3((float)s * .35f, -.3f, 1.1f), V3((float)s * .25f, -.1f, 1.35f), .035f, g);
        cm_box(&m, m4_trans((float)s * .47f, .25f, -.3f), .04f, .08f, .08f, g);
    }
    podm = cg_upload(&m);
    cm_free(&m);
}

/* ---- a fighter: nose to +z, faceted ---------------------------------------------------------------------------- */
static void build_fighter(void)
{
    struct cmesh m = { 0 };
    const col hull = C3(.42f, .44f, .48f), lite = C3(.70f, .72f, .75f), stripe = C3(.9f, .35f, .08f),
        glass = C3(.05f, .12f, .2f);
    v3 n = V3(0, 0, 3.2f), t = V3(0, .45f, -.4f), b = V3(0, -.3f, -.2f), l = V3(-.55f, 0, -.6f),
        r = V3(.55f, 0, -.6f), e = V3(0, .2f, -2.f);
    v3 el = V3(-.5f, 0, -2.f), er = V3(.5f, 0, -2.f);
    cm_facet(&m, n, t, l, lite), cm_facet(&m, n, r, t, lite), cm_facet(&m, n, l, b, hull), cm_facet(&m, n, b, r, hull);
    cm_facet(&m, t, e, l, hull), cm_facet(&m, t, r, e, hull), cm_facet(&m, l, e, el, hull), cm_facet(&m, r, er, e, hull);
    cm_facet(&m, b, l, el, hull), cm_facet(&m, b, er, r, hull), cm_facet(&m, b, el, er, hull),
        cm_facet(&m, e, er, el, C3(.1f, .1f, .1f));
    /* canopy */
    v3 c0 = V3(0, .62f, .5f), c1 = V3(-.22f, .38f, .2f), c2 = V3(.22f, .38f, .2f), c3 = V3(0, .45f, 1.2f);
    cm_facet(&m, c3, c0, c1, glass), cm_facet(&m, c3, c2, c0, glass), cm_facet(&m, c0, t, c1, glass),
        cm_facet(&m, c0, c2, t, glass);
    /* wings: swept, with an orange stripe, both sides */
    for (int s = -1; s <= 1; s += 2) {
        float x = (float)s;
        v3 w0 = V3(.4f * x, 0, .2f), w1 = V3(2.6f * x, -.15f, -1.3f), w2 = V3(2.6f * x, -.15f, -1.9f),
            w3 = V3(.45f * x, 0, -1.8f);
        v3 w1s = V3(2.0f * x, -.1f, -.95f), w2s = V3(2.0f * x, -.1f, -1.85f);
        if (s > 0) {
            cm_facet(&m, w0, w1s, w2s, lite), cm_facet(&m, w0, w2s, w3, lite), cm_facet(&m, w1s, w1, w2, stripe),
                cm_facet(&m, w1s, w2, w2s, stripe);
            cm_facet(&m, w0, w2s, w1s, hull), cm_facet(&m, w0, w3, w2s, hull), cm_facet(&m, w1s, w2, w1, hull),
                cm_facet(&m, w1s, w2s, w2, hull);
        } else {
            cm_facet(&m, w0, w2s, w1s, lite), cm_facet(&m, w0, w3, w2s, lite), cm_facet(&m, w1s, w2, w1, stripe),
                cm_facet(&m, w1s, w2s, w2, stripe);
            cm_facet(&m, w0, w1s, w2s, hull), cm_facet(&m, w0, w2s, w3, hull), cm_facet(&m, w1s, w1, w2, hull),
                cm_facet(&m, w1s, w2, w2s, hull);
        }
        /* a fin at the wing tip */
        v3 f0 = V3(2.6f * x, -.15f, -1.2f), f1 = V3(2.6f * x, -.15f, -1.95f), f2 = V3(2.6f * x, .7f, -2.0f);
        cm_facet(&m, f0, f1, f2, hull), cm_facet(&m, f0, f2, f1, hull);
    }
    fighter = cg_upload(&m);
    cm_free(&m);
    /* the small parts, only in the shot behind the fighters: nozzles, intakes, guns, missiles, an antenna */
    struct cmesh dm = { 0 };
    struct mesh tm = { 0 };
    const col dark = C3(.12f, .12f, .14f), metal = C3(.6f, .6f, .62f);
    for (int s = -1; s <= 1; s += 2) {
        float x = (float)s;
        m_cone(&tm, -2.45f, -1.95f, .2f, .16f, 10, 1, 0);
        cm_add_col(&dm, &tm, m4_mul(m4_trans(.28f * x, .08f, 0), m4_rot(90, 1, 0, 0)), dark);
        m_free(&tm);
        m_cone(&tm, -2.40f, -2.30f, .14f, .14f, 10, 1, 0);
        cm_add_col(&dm, &tm, m4_mul(m4_trans(.28f * x, .08f, 0), m4_rot(90, 1, 0, 0)), C3(1.f, .55f, .2f));
        m_free(&tm);
        cm_box(&dm, m4_trans(.56f * x, .02f, -.45f), .1f, .14f, .35f, dark);                         /* intakes */
        cm_beam(&dm, V3(1.05f * x, -.12f, -.9f), V3(1.05f * x, -.12f, 1.1f), .045f, metal);       /* guns */
        cm_beam(&dm, V3(1.75f * x, -.25f, -1.4f), V3(1.75f * x, -.25f, .1f), .07f, C3(.85f, .85f, .82f));
        cm_box(&dm, m4_trans(1.75f * x, -.25f, .15f), .05f, .05f, .08f, C3(.8f, .2f, .1f));        /* missile tips */
        cm_box(&dm, m4_trans(1.4f * x, -.06f, -1.35f), .5f, .015f, .03f, dark);                   /* panel lines */
    }
    cm_beam(&dm, V3(0, .42f, -.9f), V3(0, .75f, -1.25f), .025f, metal);                             /* antenna */
    fdet = cg_upload(&dm);
    cm_free(&dm);
}

/* ---- the shuttle: nose to +z (z -3.3 .. 3.9), the docking collar at the nose ------------------------------------- */
static void build_shuttle(void)
{
    struct cmesh m = { 0 }, w = { 0 };
    struct mesh t = { 0 };
    const col white = C3(.85f, .85f, .82f), grey = C3(.5f, .5f, .52f), dark = C3(.14f, .15f, .17f),
        orange = C3(.85f, .45f, .1f);
    cm_box(&m, m4_trans(0, 0, 0), 1.1f, .75f, 2.4f, white);
    cm_box(&m, m4_trans(0, -.78f, -.2f), .9f, .06f, 2.0f, dark);                  /* the belly */
    cm_box(&m, m4_trans(0, .2f, -.9f), 1.12f, .1f, .5f, orange);                  /* a stripe */
    /* the nose: faceted, the cockpit windows on top */
    v3 a = V3(-1.1f, .75f, 2.4f), b = V3(1.1f, .75f, 2.4f), c = V3(1.1f, -.75f, 2.4f), d = V3(-1.1f, -.75f, 2.4f),
       e = V3(-.6f, .35f, 3.5f), f = V3(.6f, .35f, 3.5f), g = V3(.6f, -.5f, 3.5f), h = V3(-.6f, -.5f, 3.5f);
    cm_facet(&m, a, e, f, grey), cm_facet(&m, a, f, b, grey), cm_facet(&m, b, f, g, white), cm_facet(&m, b, g, c, white);
    cm_facet(&m, c, g, h, white), cm_facet(&m, c, h, d, white), cm_facet(&m, d, h, e, white),
        cm_facet(&m, d, e, a, white);
    cm_facet(&m, e, h, g, white), cm_facet(&m, e, g, f, white);
    m_cone(&t, 3.5f, 3.9f, .45f, .45f, 12, 1, 0);                                 /* the docking collar */
    cm_add_col(&m, &t, m4_rot(90, 1, 0, 0), grey);
    m_free(&t);
    for (int s = -1; s <= 1; s += 2) {
        /* engines */
        m_cone(&t, -3.3f, -2.3f, .42f, .5f, 12, 1, 0);
        cm_add_col(&m, &t, m4_mul(m4_trans((float)s * .6f, 0, 0), m4_rot(90, 1, 0, 0)), dark);
        m_free(&t);
        /* stub wings with a fin */
        cm_box(&m, m4_trans((float)s * 1.6f, -.3f, -1.f), .55f, .07f, 1.0f, white);
        cm_box(&m, m4_trans((float)s * 2.1f, .1f, -1.4f), .04f, .45f, .5f, white);
        /* windows: a row on each side, the cockpit */
        for (int k = 0; k < 5; k++)
            cm_box(&w, m4_trans((float)s * 1.11f, .3f, 1.6f - (float)k * .7f), .02f, .12f, .2f, C3(.8f, .9f, 1.f));
    }
    cm_box(&w, m4_trans(0, .62f, 3.0f), .45f, .02f, .2f, C3(.8f, .9f, 1.f));
    for (int k = 0; k < 4; k++)                                                    /* RCS blocks */
        cm_box(&m, m4_trans(k & 1 ? 1.15f : -1.15f, k & 2 ? .5f : -.5f, 1.9f), .12f, .12f, .15f, dark);
    shuttle = cg_upload(&m), shwin = cg_upload(&w);
    cm_free(&m), cm_free(&w);
    /* the small parts, only in the docking shot: seams, a radiator, a hatch, an antenna, markings, lamps, vents */
    struct cmesh dm = { 0 };
    for (int k = 0; k < 4; k++)
        cm_box(&dm, m4_trans(0, 0, -1.6f + (float)k * 1.15f), 1.115f, .765f, .025f, C3(.35f, .35f, .36f));
    cm_box(&dm, m4_trans(0, .78f, -1.1f), .62f, .03f, .95f, C3(.70f, .72f, .74f));               /* radiator */
    for (int k = 0; k < 7; k++)
        cm_box(&dm, m4_trans(-.54f + (float)k * .18f, .82f, -1.1f), .02f, .02f, .92f, dark);
    for (int s = -1; s <= 1; s += 2) {
        float x = (float)s;
        cm_box(&dm, m4_trans(1.105f * x, -.05f, -1.9f), .02f, .5f, .38f, dark);                    /* hatch */
        cm_box(&dm, m4_trans(1.12f * x, -.05f, -1.9f), .02f, .42f, .3f, C3(.75f, .74f, .7f));
        cm_box(&dm, m4_trans(1.13f * x, -.05f, -1.6f), .015f, .05f, .03f, orange);
        for (int k = 0; k < 4; k++)                                                               /* markings */
            cm_box(&dm, m4_trans(1.11f * x, -.35f, 1.9f - (float)k * .22f), .015f, .1f, .07f, dark);
        cm_box(&dm, m4_trans(.85f * x, .55f, 3.15f), .1f, .06f, .06f, C3(.95f, .95f, .9f));       /* lamps */
        for (int k = 0; k < 3; k++)                                                               /* vents */
            cm_box(&dm, m4_trans(.6f * x, -.4f + (float)k * .25f, -2.42f), .3f, .05f, .02f, dark);
        cm_box(&dm, m4_trans(1.12f * x, .5f, -2.2f), .1f, .1f, .12f, dark);                        /* rear thrusters */
    }
    cm_beam(&dm, V3(.5f, .75f, .6f), V3(.5f, 1.5f, .4f), .025f, C3(.8f, .8f, .8f));                 /* antenna */
    cm_box(&dm, m4_trans(.5f, 1.5f, .4f), .12f, .02f, .12f, C3(.8f, .8f, .8f));
    shdet = cg_upload(&dm);
    cm_free(&dm);
}

/* ---- the asteroids: cube spheres with bumps, flat facets ---------------------------------------------------------- */
static void build_rock(struct cmesh *m, int n, float size, int seed)
{
    static const float f[6][3][3] = { { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } },
        { { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
                                      { { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } },
                                          { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
                                      { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } },
                                          { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } } };
    float sx = 1.f + .5f * u_hash2(seed, 1), sy = .55f + .3f * u_hash2(seed, 2), so = (float)seed * 3.7f;
    v3 cut[4];                                            /* planes that cut flat faces off the rock */
    for (int i = 0; i < 4; i++)
        cut[i] = vunit(V3(u_hash2(seed, 10 + i) - .5f, u_hash2(seed, 20 + i) - .5f, u_hash2(seed, 30 + i) - .5f));
    for (int k = 0; k < 6; k++) {
        v3 N = V3(f[k][0][0], f[k][0][1], f[k][0][2]), U = V3(f[k][1][0], f[k][1][1], f[k][1][2]),
           W = V3(f[k][2][0], f[k][2][1], f[k][2][2]);
        v3 g[8][8];
        for (int j = 0; j <= n; j++)
            for (int i = 0; i <= n; i++) {
                v3 d = vunit(vadd(N, vadd(vmul(U, (float)i / (float)n * 2 - 1), vmul(W, (float)j / (float)n * 2 - 1))));
                float r = .62f + .6f * u_noise3(d.x * 1.6f + so, d.y * 1.6f, d.z * 1.6f) +
                          .16f * u_noise3(d.x * 4.f, d.y * 4.f + so, d.z * 4.f);
                for (int c = 0; c < 4; c++)
                    if (vdot(d, cut[c]) > .2f)
                        r = fminf(r, .62f / vdot(d, cut[c]));
                g[j][i] = V3(d.x * r * size * sx, d.y * r * size * sy, d.z * r * size);
            }
        for (int j = 0; j < n; j++)
            for (int i = 0; i < n; i++) {
                v3 a = g[j][i], b = g[j][i + 1], c = g[j + 1][i + 1], d = g[j + 1][i];
                float h = u_hash3(i + k * 9, j, seed);
                col c1 = c_mix(C3(.30f, .27f, .24f), C3(.52f, .47f, .40f), h);
                col c2 = c_mul(c1, .88f + .2f * u_hash3(j, i, seed + 7));
                if (h > .93f)
                    c1 = C3(.75f, .78f, .82f);                 /* a fleck of ice */
                cm_facet(m, a, b, c, c1), cm_facet(m, a, c, d, c2);
            }
    }
}
/* the loops of the fighters */
struct loop { float per, ph, rx, rz, tilt, dir; v3 c; };
static const struct loop fl[3] = { { 20.f, .272f, 48.f, 34.f, 12.f, 1, { 0, 4.f, 0 } },       /* two in formation */
                                   { 20.f, .257f, 53.f, 39.f, 12.f, 1, { 0, 6.f, 0 } },
                                   { 20.f, .5f, 50.f, 36.f, -18.f, -1, { 0, -6.f, 0 } } };
static v3 loop_pos(const struct loop *l, float t)
{
    float th = l->dir * 2 * U_PI * (t / l->per + l->ph);
    return vadd(l->c, m4_point(m4_rot(l->tilt, 1, 0, 0), V3(l->rx * cosf(th), 0, l->rz * sinf(th))));
}
/* is p close to the path of a fighter, the shuttle or the station? */
static int rock_blocked(v3 p, float r)
{
    if (fabsf(p.x) < 34.f && p.y * p.y + p.z * p.z < 20.f * 20.f)
        return 1;                                                         /* the station */
    if (p.x < -20.f && fabsf(p.y) < 6.f + r && fabsf(p.z) < 6.f + r)
        return 1;                                                         /* the way of the shuttle */
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 120; i++) {
            v3 d = vsub(p, loop_pos(&fl[k], (float)i / 120.f * fl[k].per));
            if (vdot(d, d) < (r + (k ? 4.f : 7.f)) * (r + (k ? 4.f : 7.f)))
                return 1;
        }
    return 0;
}
/* the distance of p from the segment a .. b */
static float seg_dist(v3 p, v3 a, v3 b)
{
    v3 ab = vsub(b, a), ap = vsub(p, a);
    float k = u_sat(vdot(ap, ab) / fmaxf(vdot(ab, ab), 1e-6f));
    v3 d = vsub(ap, vmul(ab, k));
    return sqrtf(vdot(d, d));
}
static void shot_camera(int shot, float u, float t, v3 *eye, v3 *at, float *roll, float *fov);
/* is a rock at p (radius r) in the way of shot 3 (between the camera and the fighters) or of shot 4 (in front of
 * the eclipse)? */
static int rock_in_view(v3 p, float r)
{
    for (int i = 0; i <= 80; i++) {
        float u = (float)i * .1f, rl, fv;
        v3 e, a;
        shot_camera(3, u, 3 * SHOT + u, &e, &a, &rl, &fv);
        for (int k = 0; k < 2; k++)
            if (seg_dist(p, e, loop_pos(&fl[k], 3 * SHOT + u)) < r + 2.5f)
                return 1;
        shot_camera(4, u, 4 * SHOT + u, &e, &a, &rl, &fv);
        v3 d = vsub(p, e);
        float l = sqrtf(vdot(d, d));
        if (vdot(d, sun) > l * cosf(.30f + asinf(fminf(r / l, 1.f))))
            return 1;
    }
    return 0;
}
static void place_rocks(int n)
{
    /* a field along the loop of the fighters where shot 3 follows them (theta 175 .. 335 degrees), none close to
     * an eye */
    static const v3 eyes[4] = { { -16.f, 14.f, 63.f }, { -28.f, 7.f, 44.f }, { -12.f, 6.5f, 9.5f },
        { 37.f, -9.f, -18.f } };
    uint32_t sd = 77;
    nrock = 0;
    for (int tries = 0; tries < 40000 && nrock < n; tries++) {
        int shape = (int)(powf(u_rnd(&sd), 1.4f) * NRS);
        float r = rs_size[shape], th = (175.f + 160.f * u_rnd(&sd)) * U_PI / 180.f;
        v3 p = vadd(fl[0].c, m4_point(m4_rot(fl[0].tilt, 1, 0, 0), V3(fl[0].rx * cosf(th), 0, fl[0].rz * sinf(th))));
        p = vadd(p, V3((u_rnd(&sd) - .5f) * 40.f, (u_rnd(&sd) - .5f) * 24.f, (u_rnd(&sd) - .5f) * 40.f));
        int bad = rock_blocked(p, r) || rock_in_view(p, r);
        for (int e = 0; e < 4 && !bad; e++) {
            v3 de = vsub(p, eyes[e]);
            bad = vdot(de, de) < (r + 9.f) * (r + 9.f);
        }
        for (int i = 0; i < nrock && !bad; i++) {
            v3 dd = vsub(p, rk[i].p);
            float rr = r + rs_size[rk[i].shape] + .5f;
            bad = vdot(dd, dd) < rr * rr;
        }
        if (bad)
            continue;
        rk[nrock].p = p, rk[nrock].shape = shape;
        rk[nrock].axis = vunit(V3(u_rnd(&sd) - .5f, u_rnd(&sd) - .5f, u_rnd(&sd) - .5f));
        rk[nrock].spin = (6.f + 20.f * u_rnd(&sd)) / (1.f + r * .5f), rk[nrock].ph = u_rnd(&sd) * 360.f;
        nrock++;
    }
}

static int space_init(int level)
{
    sun = vunit(V3(-.83f, .43f, .30f));
    pc = V3(20.f, -145.f, -165.f);
    sun_p = vunit(m4_point(m4_rot(-18.f, 0, 0, 1), sun));      /* the ring plane is tilted by 18 degrees around z */
    build_planet(level == 1 ? 96 : level == 2 ? 128 : 192, level == 1 ? 56 : level == 2 ? 72 : 112);
    nband = level == 1 ? 48 : level == 2 ? 64 : 80;
    build_rings(level == 1 ? 96 : level == 2 ? 120 : 144);
    build_moon(level == 1 ? 40 : level == 2 ? 52 : 64, level == 1 ? 20 : level == 2 ? 26 : 32);
    build_comet();
    build_station(level + 1);
    build_fighter();
    build_shuttle();
    build_astronaut();
    build_pod();
    build_arm();
    for (int s = 0; s < NRS; s++) {
        struct cmesh m = { 0 };
        build_rock(&m, s < 2 ? 2 : s < 4 ? 3 : s < 5 ? 4 : 5, rs_size[s], s * 13 + 1);
        rock[s] = cg_upload(&m);
        cm_free(&m);
    }
    place_rocks(level == 1 ? 32 : level == 2 ? 48 : NROCK);
    uint32_t sd = 11;
    for (int i = 0; i < NSTAR; i++) {
        v3 d = vunit(V3(u_rnd(&sd) * 2 - 1, u_rnd(&sd) * 2 - 1, u_rnd(&sd) * 2 - 1));
        float b = .25f + .75f * powf(u_rnd(&sd), 3.f), h = u_rnd(&sd);
        col c = h < .2f ? C3(.7f, .8f, 1.f) : h < .35f ? C3(1.f, .85f, .65f) : C3(1, 1, 1);
        stars[i * 3] = d.x * 400.f, stars[i * 3 + 1] = d.y * 400.f, stars[i * 3 + 2] = d.z * 400.f;
        starc[i * 4] = (GLubyte)(c.r * b * 255), starc[i * 4 + 1] = (GLubyte)(c.g * b * 255),
            starc[i * 4 + 2] = (GLubyte)(c.b * b * 255);
        starc[i * 4 + 3] = 255;
    }
    return 0;
}

/* the atmosphere: a ring around the disc of the planet on the screen, made each frame in the plane through the
 * planet's center that faces the camera; bright at the planet's rim, black outside and inside, on the day side */
static void draw_atmosphere(const struct cam *c, v3 eye)
{
    enum { N = 64 };
    v3 d = vsub(pc, eye);
    float dist = sqrtf(vdot(d, d)), rs = PR * dist / sqrtf(dist * dist - PR * PR) * .995f;   /* the silhouette radius */
    v3 f = vmul(d, 1.f / dist), x = vunit(vcross(f, c->up)), y = vcross(x, f);
    GLfloat p[(N + 1) * 3 * 3];
    GLubyte q[(N + 1) * 3 * 4];
    GLushort ix[N * 12];
    const float rr[3] = { .90f, 1.f, 1.06f };
    for (int i = 0; i <= N; i++) {
        float a = (float)i / N * 2 * U_PI;
        v3 dir = vadd(vmul(x, cosf(a)), vmul(y, sinf(a)));
        float lit = u_sat(vdot(dir, sun) * .8f + .45f);
        lit = lit * lit;
        for (int k = 0; k < 3; k++) {
            v3 v = vadd(pc, vmul(dir, rs * rr[k]));
            float b = k == 1 ? lit : 0;
            p[(i * 3 + k) * 3] = v.x, p[(i * 3 + k) * 3 + 1] = v.y, p[(i * 3 + k) * 3 + 2] = v.z;
            q[(i * 3 + k) * 4] = (GLubyte)(b * .35f * 255), q[(i * 3 + k) * 4 + 1] = (GLubyte)(b * .62f * 255);
            q[(i * 3 + k) * 4 + 2] = (GLubyte)(b * 255), q[(i * 3 + k) * 4 + 3] = 255;
        }
    }
    for (int i = 0, n = 0; i < N; i++)
        for (int k = 0; k < 2; k++) {
            GLushort a = (GLushort)(i * 3 + k), b = (GLushort)(a + 1), e = (GLushort)(a + 3), g = (GLushort)(a + 4);
            ix[n++] = a, ix[n++] = e, ix[n++] = g, ix[n++] = a, ix[n++] = g, ix[n++] = b;
        }
    glVertexPointer(3, GL_FLOAT, 0, p);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, q);
    glDrawElements(GL_TRIANGLES, N * 12, GL_UNSIGNED_SHORT, ix);
}

/* a fighter's pose on its loop (an ellipse with the radii rx, rz, tilted around x by `tilt` degrees, the center c, one
 * lap in `per` seconds, dir +1 or -1); it banks into the turn */
static m4 fighter_pose(const struct loop *l, float t, float roll, v3 *pos, v3 *fwd, v3 *up)
{
    *pos = loop_pos(l, t);
    *fwd = vunit(vsub(loop_pos(l, t + .05f), *pos));
    v3 r0 = vunit(vcross(V3(0, 1, 0), *fwd)), u0 = vcross(*fwd, r0);
    float cr = cosf(roll * l->dir), sr = sinf(roll * l->dir);
    v3 r = vadd(vmul(r0, cr), vmul(u0, sr)), u = vsub(vmul(u0, cr), vmul(r0, sr));
    *up = u;
    m4 m = { { r.x, r.y, r.z, 0, u.x, u.y, u.z, 0, fwd->x, fwd->y, fwd->z, 0, pos->x, pos->y, pos->z, 1 } };
    return m;
}
/* the shuttle: far away in shots 0 and 1, it docks in shot 2 (the cycle of 40 s), docked after that */
static float shuttle_x(float t)
{
    float c = fmodf(t, SHOT * NSHOT), d;
    if (c < 2 * SHOT)
        d = 34.f + (2 * SHOT - c) * 9.f;
    else if (c < 2 * SHOT + 7.5f) {
        float s = 1.f - (c - 2 * SHOT) / 7.5f;
        d = 34.f * s * s;
    } else
        d = 0;
    return -32.75f - d;
}
static int blink(float t, float per, float ph, float on) { return fmodf(t / per + ph + 10.f, 1.f) < on; }

/* the camera of each shot (u: the time in the shot, 0 .. 8 s) */
static void shot_camera(int shot, float u, float t, v3 *eye, v3 *at, float *roll, float *fov)
{
    *roll = 0, *fov = 52.f;
    switch (shot) {
    case 0: {                                                  /* the station over the planet */
        float ca = (104.f + 2.4f * u) * U_PI / 180.f, ce = (12.f - .5f * u) * U_PI / 180.f, cd = 66.f - 1.6f * u;
        *eye = V3(cd * cosf(ce) * cosf(ca), cd * sinf(ce), cd * cosf(ce) * sinf(ca));
        *at = V3(-3.f, -9.f, 0), *roll = -7.f + .4f * u, *fov = 55.f;
        break;
    }
    case 1:                                                    /* close to the hub and the wheel */
        *eye = V3(-12.f + .45f * u, 8.f - .18f * u, 9.f - .19f * u);
        *at = V3(.5f - .2f * u, 2.f - .06f * u, 1.5f - .06f * u), *roll = 6.f, *fov = 50.f;
        break;
    case 2: {                                                  /* behind the docking shuttle */
        v3 s = V3(shuttle_x(t), 0, 0);
        *eye = vadd(s, V3(-8.5f + .25f * u, 3.1f - .1f * u, 6.4f - .25f * u));
        *at = vadd(s, V3(14.f, -.8f, -1.8f)), *roll = -4.f, *fov = 50.f;
        break;
    }
    case 3: {                                                  /* behind the fighters through the asteroid field */
        v3 p = loop_pos(&fl[0], t), f = vunit(vsub(loop_pos(&fl[0], t + .05f), p)),
           c = vunit(vsub(fl[0].c, p)), up = V3(0, 1, 0);
        *eye = vadd(p, vadd(vmul(f, -13.f), vadd(vmul(up, 3.2f), vmul(c, -3.5f))));
        *at = vadd(p, vadd(vmul(f, 20.f), vadd(vmul(c, 3.f), vmul(up, -2.f)))), *roll = -12.f, *fov = 55.f;
        break;
    }
    default: {                                                 /* against the sun: the eclipse */
        v3 ri = vunit(vcross(sun, V3(0, 1, 0))), up = vcross(ri, sun);
        *eye = vadd(vmul(sun, -58.f + .5f * u), vadd(vmul(ri, 25.f - .5f * u), vmul(up, 15.f - .3f * u)));
        *at = vadd(vmul(ri, 14.f), vmul(up, 7.f)), *roll = 3.f - .3f * u, *fov = 55.f;
        break;
    }
    }
}

static void space_draw(double td, int w, int h)
{
    float t = (float)td, u;
    int shot = (int)(fmodf(t, SHOT * NSHOT) / SHOT);
    u = fmodf(t, SHOT * NSHOT) - SHOT * (float)shot;
    v3 eye, at;
    float roll, fov;
    shot_camera(shot, u, t, &eye, &at, &roll, &fov);
    const int close = shot == 1 || shot == 2;                 /* the shots that show the small parts */
    /* shot 4: the moon moves in front of the sun and the sun comes out at its limb (a corona, then a diamond ring);
     * sv: the visible part of the sun */
    float sv = 1.f, mrad = 0;
    v3 mdir = sun, sdir = sun;
    if (shot == 4) {
        v3 ri = vunit(vcross(sun, V3(0, 1, 0))), up = vcross(ri, sun);
        float del = (2.6f + .55f * u) * U_PI / 180.f;
        sdir = vunit(vadd(vmul(ri, .6f), vmul(up, .8f)));      /* the way the sun comes out: away from the station */
        mdir = vunit(vadd(vmul(sun, cosf(del)), vmul(sdir, -sinf(del))));
        moonp = vadd(eye, vmul(mdir, 260.f));
        mrad = asinf(MOONR / 260.f);
        sv = u_sat((del - (mrad - .022f)) / .044f);
    }

    glViewport(0, 0, w, h);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    struct cam cam = s_camera_roll(eye, at, roll, fov, 40.f, 700.f, w, h);

    /* stars, the comet and the sun (at infinity: around the eye, no depth) */
    glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_CULL_FACE), glDisable(GL_DEPTH_TEST);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
    glPushMatrix();
    glTranslatef(eye.x, eye.y, eye.z);
    glVertexPointer(3, GL_FLOAT, 0, stars);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, starc);
    glDrawArrays(GL_POINTS, 0, NSTAR);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    cg_draw_unlit(&comet);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glPopMatrix();
    v3 sunp = vadd(eye, vmul(sun, 500.f));
    s_glow_begin();
    glDisable(GL_DEPTH_TEST);
    s_glow(&cam, sunp, 120.f, C4(1.f, .75f, .45f, .35f));
    s_glow(&cam, sunp, 34.f, C4(1.f, .9f, .7f, .9f * sv));
    s_glow(&cam, sunp, 11.f, C4(1.f, 1.f, .95f, 1.f));
    if (shot == 4) {                                           /* the corona around the moon: a glow and streamers */
        float cr = 500.f * tanf(mrad);
        s_glow(&cam, sunp, cr * 1.9f, C4(.70f, .80f, 1.f, .55f));
        GLfloat sp3[18 * 3];
        GLubyte sc3[18 * 4];
        for (int k = 0; k < 6; k++) {
            float a = (float)k * 1.047f + .35f * sinf((float)k * 2.3f), len = cr * (2.2f + .9f * u_hash2(k, 5)),
                  wd = cr * .22f;
            v3 dx = vadd(vmul(cam.right, cosf(a)), vmul(cam.up, sinf(a))),
               dy = vadd(vmul(cam.right, -sinf(a)), vmul(cam.up, cosf(a)));
            v3 q[3] = { vadd(sunp, vmul(dy, -wd)), vadd(sunp, vmul(dy, wd)), vadd(sunp, vmul(dx, len)) };
            for (int e = 0; e < 3; e++) {
                sp3[(k * 3 + e) * 3] = q[e].x, sp3[(k * 3 + e) * 3 + 1] = q[e].y, sp3[(k * 3 + e) * 3 + 2] = q[e].z;
                GLubyte c = e < 2 ? 90 : 0;
                sc3[(k * 3 + e) * 4] = (GLubyte)(c * .8f), sc3[(k * 3 + e) * 4 + 1] = (GLubyte)(c * .88f);
                sc3[(k * 3 + e) * 4 + 2] = c, sc3[(k * 3 + e) * 4 + 3] = 255;
            }
        }
        glVertexPointer(3, GL_FLOAT, 0, sp3);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, sc3);
        glDrawArrays(GL_TRIANGLES, 0, 18);
    }
    s_glow_end();

    /* the planet, its city lights, the ring shadow, the rings, the moon: far depth range */
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthRangef(.5f, 1.f);
    glEnable(GL_LIGHTING);
    glEnable(GL_COLOR_MATERIAL);
    glShadeModel(GL_SMOOTH);
    const GLfloat amb0[4] = { .02f, .02f, .03f, 1 }, sp[4] = { sun.x, sun.y, sun.z, 0 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb0);
    set_light(GL_LIGHT0, sp, C3(1.05f, 1.f, .92f), C3(1.f, .9f, .75f));
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glEnableClientState(GL_NORMAL_ARRAY), glEnableClientState(GL_COLOR_ARRAY);
    /* the moon, its night side faint (earth shine) */
    if (shot == 4) {
        /* the light of the planet's day side on the night side of the moon */
        v3 pm = vunit(vsub(pc, moonp));
        const GLfloat pl[4] = { pm.x, pm.y, pm.z, 0 };
        set_light(GL_LIGHT1, pl, C3(.30f, .40f, .62f), C3(0, 0, 0));
        material(C3(0, 0, 0), 1.f, C3(.01f, .012f, .016f));
        glPushMatrix();
        glTranslatef(moonp.x, moonp.y, moonp.z);
        glRotatef(t * 2.f, 0, 1, 0);
        cg_draw(&moon);
        glPopMatrix();
        glDisable(GL_LIGHT1);
    }
    glPushMatrix();
    glTranslatef(pc.x, pc.y, pc.z);
    glRotatef(18.f, 0, 0, 1);
    glPushMatrix();
    float spin = t * 1.2f;
    glRotatef(spin, 0, 1, 0);
    material(C3(.16f, .19f, .25f), 40.f, C3(0, 0, 0));
    v3 pdir = vsub(pc, eye);
    float pdist = sqrtf(vdot(pdir, pdir)), pang = asinf(PR / pdist);
    pdir = vmul(pdir, 1.f / pdist);
    m4 mr = m4_mul(m4_trans(pc.x, pc.y, pc.z), m4_rot(18.f, 0, 0, 1)), mp = m4_mul(mr, m4_rot(spin, 0, 1, 0));
    m4 mpi = m4_mul(m4_rot(-spin, 0, 1, 0), m4_mul(m4_rot(-18.f, 0, 0, 1), m4_trans(-pc.x, -pc.y, -pc.z)));
    unsigned char vis[PBAND * PSEC];
    sectors_vis(&psec, &cam, mp, mpi, PR, vis);
    runs_draw(&planet, (const unsigned (*)[2])psec.cell, vis, PBAND * PSEC, 1);
    /* city lights without light: GL_ONE_MINUS_DST_COLOR, GL_ONE adds little on the bright day side */
    glDisable(GL_LIGHTING);
    glDisableClientState(GL_NORMAL_ARRAY);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ONE);
    glDepthMask(GL_FALSE);
    glDepthFunc(GL_LEQUAL);
    v3 sl = m4_normal(mpi, sun);                               /* no city lights in the sectors in full day light */
    for (int k = 0; k < PBAND * PSEC; k++) {
        int night = 0;
        for (int q = 0; q < 9 && !night; q++)
            night = vdot(psec.n[k][q], sl) < .25f;
        vis[k] = (unsigned char)(vis[k] && night);
    }
    runs_draw(&cities, (const unsigned (*)[2])ccell, vis, PBAND * PSEC, 0);
    /* the clouds: a shell that drifts over the ground, lit, blended as a screen (GL_ONE_MINUS_DST_COLOR, GL_ONE) */
    float drift = t * .35f;
    sectors_vis(&csec, &cam, m4_mul(mp, m4_rot(drift, 0, 1, 0)), m4_mul(m4_rot(-drift, 0, 1, 0), mpi), PR * 1.012f, vis);
    glEnable(GL_LIGHTING);
    glEnableClientState(GL_NORMAL_ARRAY);
    material(C3(0, 0, 0), 1.f, C3(0, 0, 0));
    /* the shadows of the clouds, before the clouds: the shell moved away from the sun, a multiplicative blend
     * (GL_ZERO, GL_ONE_MINUS_SRC_COLOR) with the color of the global ambient light only (the same darkening at each
     * angle of the sun); only in the sectors close to the edge of the day, where the shadow falls beside its cloud */
    m4 mci = m4_mul(m4_rot(-drift, 0, 1, 0), mpi);
    v3 sc = m4_normal(mci, sun), so = vmul(sc, -1.8f);
    unsigned char vsh[PBAND * PSEC];
    for (int k = 0; k < PBAND * PSEC; k++) {
        float lo = 1.f, hi = -1.f;
        for (int q = 0; q < 9; q++)
            lo = fminf(lo, vdot(csec.n[k][q], sc)), hi = fmaxf(hi, vdot(csec.n[k][q], sc));
        vsh[k] = (unsigned char)(vis[k] && hi > .02f && lo < .45f);
    }
    const GLfloat amb_sh[4] = { .5f, .5f, .5f, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb_sh);
    glDisable(GL_LIGHT0);
    glBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_COLOR);
    glPushMatrix();
    glRotatef(drift, 0, 1, 0);
    glTranslatef(so.x, so.y, so.z);
    runs_draw(&clouds, (const unsigned (*)[2])csec.cell, vsh, PBAND * PSEC, 1);
    glPopMatrix();
    glEnable(GL_LIGHT0);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb0);
    glBlendFunc(GL_ONE_MINUS_DST_COLOR, GL_ONE);
    glPushMatrix();
    glRotatef(drift, 0, 1, 0);
    runs_draw(&clouds, (const unsigned (*)[2])csec.cell, vis, PBAND * PSEC, 1);
    glPopMatrix();
    glDisable(GL_LIGHTING);
    glDisableClientState(GL_NORMAL_ARRAY);
    glPopMatrix();
    /* the rings: opaque, both sides */
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glDisable(GL_CULL_FACE);
    glBindBuffer(GL_ARRAY_BUFFER, rings.vb);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, rings.ib);
    glVertexPointer(3, GL_FLOAT, sizeof(struct cvtx), (const void *)0);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct cvtx), (const void *)(6 * sizeof(float)));
    for (int g = 0; g < 2; g++)                                 /* the sectors in the picture, in runs */
        for (int k = g * RSEC, run = -1; k <= (g + 1) * RSEC; k++) {
            v3 rc = m4_point(mr, rcc[k]), dr = vsub(rc, eye);
            float lr = sqrtf(vdot(dr, dr));
            /* hidden behind the planet: farther than its center and inside its disc as seen from the eye */
            int hid = lr > pdist && vdot(dr, pdir) > lr * cosf(fmaxf(pang - asinf(fminf(rcr[k] / lr, 1.f)), 0));
            int vis = k < (g + 1) * RSEC && rcell[k][1] && !hid && !s_outside(&cam, rc, rcr[k], 1.25f, 700.f);
            if (vis && run < 0)
                run = k;
            if (!vis && run >= 0) {
                glDrawElements(GL_TRIANGLES, (GLsizei)(rcell[k - 1][0] + rcell[k - 1][1] - rcell[run][0]),
                               GL_UNSIGNED_SHORT, (const void *)(rcell[run][0] * sizeof(GLushort)));
                run = -1;
            }
        }
    glPopMatrix();
    /* the atmosphere */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glDepthMask(GL_FALSE);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glEnableClientState(GL_COLOR_ARRAY);
    draw_atmosphere(&cam, eye);
    /* lightning in the clouds of the night side: short flashes near the edge of the day */
    v3 tc = vunit(vsub(eye, pc)), ns = vunit(vsub(tc, vmul(sun, vdot(tc, sun) + .45f)));
    v3 ax = vunit(vcross(ns, sun)), ay = vcross(ax, ns);
    for (int k = 0; k < 6; k++) {
        if (u_hash2((int)(t * 9.f) + k * 31, k) < .9f)
            continue;
        v3 n = vunit(vadd(ns, vadd(vmul(ax, (u_hash2(k, 1) - .5f) * .7f), vmul(ay, (u_hash2(k, 2) - .5f) * .5f))));
        if (vdot(n, sun) < -.05f && vdot(n, tc) > .2f)
            glow(&cam, vadd(pc, vmul(n, PR * 1.01f)), 2.2f + 2.f * u_hash2(k, 3), C4(.6f, .7f, 1.f, .9f), 1.f);
    }
    glow_flush();
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);

    /* the near depth range: station, ships, rocks */
    glDepthRangef(0.f, .5f);
    s_camera_roll(eye, at, roll, fov, 1.f, 160.f, w, h);
    glEnable(GL_LIGHTING);
    glEnable(GL_CULL_FACE);
    glEnableClientState(GL_NORMAL_ARRAY), glEnableClientState(GL_COLOR_ARRAY);
    const GLfloat amb1[4] = { .07f, .08f, .11f, 1 };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb1);
    glLightfv(GL_LIGHT0, GL_POSITION, sp);
    v3 pd = vunit(pc);
    const GLfloat pp[4] = { pd.x, pd.y, pd.z, 0 };
    set_light(GL_LIGHT1, pp, C3(.10f, .20f, .38f), C3(0, 0, 0));        /* the light of the planet from below */
    const GLfloat sdim[4] = { 1.f * sv, .96f * sv, .88f * sv, 1 };
    glLightfv(GL_LIGHT0, GL_DIFFUSE, sdim);
    material(shot == 4 ? C3(.8f, .76f, .68f) : C3(.7f, .7f, .7f), shot == 4 ? 6.f : 64.f, C3(0, 0, 0));
    const m4 id = m4_id(), mw = m4_rot(t * 6.f, 1, 0, 0);
    parts_draw(&station, &cam, id);
    if (close)
        parts_draw(&sdet, &cam, id);
    v3 grip = V3(0, 0, 0);
    if (shot != 3)
        arm_draw(t, &grip);
    material(C3(.9f, .8f, .6f), 30.f, C3(0, 0, 0));
    glDisable(GL_CULL_FACE);                                   /* the solar wings: both sides */
    parts_draw(&wings, &cam, id);
    glEnable(GL_CULL_FACE);
    material(shot == 4 ? C3(.8f, .76f, .68f) : C3(.7f, .7f, .7f), shot == 4 ? 6.f : 64.f, C3(0, 0, 0));
    glPushMatrix();
    float wa = t * 6.f;
    glRotatef(wa, 1, 0, 0);
    parts_draw(&wheel, &cam, mw);
    if (shot == 1)
        parts_draw(&wdet, &cam, mw);
    glPopMatrix();
    /* the astronaut on the hub, the shuttle */
    if (shot == 1) {
        glPushMatrix();
        glRotatef(45.f, 1, 0, 0);
        glTranslatef(-3.6f, 3.05f, 0);
        glRotatef(8.f * sinf(t * .7f), 0, 0, 1);
        glRotatef(-70.f, 0, 1, 0);
        cg_draw(&astro);
        glPopMatrix();
    }
    /* a work pod flies slowly around the hub */
    float pa = t * 14.f;
    v3 pod = m4_point(m4_rot(pa, 1, 0, 0), V3(-4.2f + 1.5f * sinf(t * .4f), 6.2f, 0));
    glPushMatrix();
    glRotatef(pa, 1, 0, 0);
    glTranslatef(-4.2f + 1.5f * sinf(t * .4f), 6.2f, 0);
    glRotatef(180.f, 0, 1, 0);
    cg_draw(&podm);
    glPopMatrix();
    float sx = shuttle_x(t);
    glPushMatrix();
    glTranslatef(sx, 0, 0);
    glRotatef(90.f, 0, 1, 0);
    cg_draw(&shuttle);
    if (shot == 2)
        cg_draw(&shdet);
    material(C3(0, 0, 0), 1.f, C3(.9f, .9f, .9f));
    cg_draw(&shwin);
    glPopMatrix();
    /* the windows: GL_ALPHA_TEST with a reference that changes with the time, the windows whose key is below go
     * dark */
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, .08f + .16f * (.5f + .5f * sinf(t * .5f)));
    glPushMatrix();
    glRotatef(wa, 1, 0, 0);
    parts_draw(&wwin, &cam, mw);
    glPopMatrix();
    parts_draw(&swin, &cam, id);
    glDisable(GL_ALPHA_TEST);
    /* fighters */
    material(C3(1.f, 1.f, 1.f), 60.f, C3(0, 0, 0));
    v3 fp[3], ff[3], fu[3];
    m4 fm[3];
    for (int i = 0; i < 3; i++) {
        fm[i] = fighter_pose(&fl[i], t, .6f + .15f * sinf(t * .8f + (float)i), &fp[i], &ff[i], &fu[i]);
        glPushMatrix();
        glMultMatrixf(fm[i].m);
        cg_draw(&fighter);
        if (shot == 3)
            cg_draw(&fdet);
        glPopMatrix();
    }
    /* the asteroids */
    material(C3(.15f, .15f, .15f), 12.f, C3(0, 0, 0));
    for (int i = 0; i < nrock; i++) {
        if (s_outside(&cam, rk[i].p, rs_size[rk[i].shape] * 1.6f, 1.25f, 160.f))
            continue;
        glPushMatrix();
        glTranslatef(rk[i].p.x, rk[i].p.y, rk[i].p.z);
        glRotatef(rk[i].ph + t * rk[i].spin, rk[i].axis.x, rk[i].axis.y, rk[i].axis.z);
        cg_draw(&rock[rk[i].shape]);
        glPopMatrix();
    }
    material(C3(0, 0, 0), 1.f, C3(0, 0, 0));

    /* glows: engines, navigation lights, beacons, strobes, the approach lights; small in the close shots */
    s_glow_begin();
    {   /* the trails of the fighters: ribbons that face the camera, along the loop back in time, fading out */
        enum { NT = 14 };
        GLfloat tp[3 * (NT + 1) * 2 * 3];
        GLubyte tc[3 * (NT + 1) * 2 * 4];
        GLushort ti[3 * NT * 6];
        int nt = 0;
        for (int i = 0; i < 3; i++)
            for (int k = 0; k <= NT; k++) {
                float tk = t - (float)k * .03f, f = 1.f - (float)k / NT;
                v3 p = loop_pos(&fl[i], tk), d = vunit(vsub(loop_pos(&fl[i], tk + .05f), p));
                p = vadd(p, vmul(d, -2.3f));
                v3 sd = vcross(d, vsub(eye, p));
                float sl = sqrtf(vdot(sd, sd));
                sd = vmul(sd, (.07f + .06f * (1.f - f)) / fmaxf(sl, 1e-4f));
                for (int e = 0; e < 2; e++) {
                    v3 q = vadd(p, vmul(sd, e ? 1.f : -1.f));
                    int v = (i * (NT + 1) + k) * 2 + e;
                    tp[v * 3] = q.x, tp[v * 3 + 1] = q.y, tp[v * 3 + 2] = q.z;
                    tc[v * 4] = (GLubyte)(f * f * f * 110.f), tc[v * 4 + 1] = (GLubyte)(f * f * f * 170.f);
                    tc[v * 4 + 2] = (GLubyte)(f * f * f * 240.f), tc[v * 4 + 3] = 255;
                }
                if (k < NT) {
                    GLushort a = (GLushort)((i * (NT + 1) + k) * 2);
                    ti[nt++] = a, ti[nt++] = (GLushort)(a + 1), ti[nt++] = (GLushort)(a + 3);
                    ti[nt++] = a, ti[nt++] = (GLushort)(a + 3), ti[nt++] = (GLushort)(a + 2);
                }
            }
        glVertexPointer(3, GL_FLOAT, 0, tp);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, tc);
        glDrawElements(GL_TRIANGLES, nt, GL_UNSIGNED_SHORT, ti);
    }
    float am = close ? .035f : .06f;
    for (int i = 0; i < 3; i++) {
        v3 e = vadd(fp[i], vmul(ff[i], -2.2f)), r = vcross(ff[i], fu[i]);
        glow(&cam, e, 1.6f, C4(.4f, .7f, 1.f, 1.f), am);
        glow(&cam, e, .6f, C4(1.f, 1.f, 1.f, 1.f), am);
        glow(&cam, vadd(vadd(fp[i], vmul(r, -2.6f)), vmul(ff[i], -1.6f)), .35f, C4(1.f, .1f, .05f, 1.f), am);
        glow(&cam, vadd(vadd(fp[i], vmul(r, 2.6f)), vmul(ff[i], -1.6f)), .35f, C4(.1f, 1.f, .2f, 1.f), am);
        if (blink(t, 1.1f, (float)i * .3f, .08f))
            glow(&cam, vadd(vadd(fp[i], vmul(fu[i], .6f)), vmul(ff[i], -2.f)), 1.f, C4(1.f, 1.f, 1.f, 1.f), am);
    }
    for (int k = 0; k < 4; k++) {                               /* beacons at the ends of the spine */
        float on = blink(t, 1.1f, (float)k * .25f, .12f) ? 1.f : .15f;
        v3 p = V3(k < 2 ? -24.f : 24.f, k & 1 ? .9f : -.9f, 0);
        glow(&cam, p, 1.2f, k < 2 ? C4(1.f, .15f, .1f, on) : C4(.2f, 1.f, .3f, on), am);
    }
    for (int k = 0; k < 10; k++) {                              /* approach lights: a pulse runs to the docking port */
        float ph = fmodf(t * .9f - (float)k * .1f + 10.f, 1.f);
        float on = ph < .12f ? 1.f : .12f;
        glow(&cam, V3(-6.5f - (float)k * 1.75f, .95f, 0), .55f, C4(1.f, .75f, .3f, on), am);
    }
    for (int k = 0; k < 4; k++)                                 /* the lights of the docking ring */
        glow(&cam, m4_point(m4_rot((float)k * 90.f + 45.f, 1, 0, 0), V3(-28.6f, 1.5f, 0)), .5f,
             k & 1 ? C4(1.f, .3f, .2f, 1.f) : C4(.3f, 1.f, .4f, 1.f), am);
    for (int k = 0; k < 4; k++)                                 /* strobes on the wheel */
        if (blink(t, 1.6f, (float)k * .5f, .06f))
            glow(&cam, m4_point(m4_rot(wa + (float)k * 90.f + 15.f, 1, 0, 0), V3(0, 15.4f, 0)), 1.2f, C4(1, 1, 1, 1), am);
    /* the shuttle: engines while it flies, navigation lights, a strobe */
    v3 sxv = V3(sx, 0, 0);
    float cyc = fmodf(t, SHOT * NSHOT);
    if (cyc < 2 * SHOT)                                         /* the main engines while it comes closer */
        for (int s = -1; s <= 1; s += 2)
            glow(&cam, vadd(sxv, V3(-3.4f, 0, (float)s * .6f)), 1.0f, C4(1.f, .6f, .3f, 1.f), am);
    else if (sx < -33.f)                                        /* thrusters at the nose brake: short puffs */
        for (int k = 0; k < 4; k++)
            if (u_hash2((int)(t * 7.f), k * 13) > .55f)
                glow(&cam, vadd(sxv, V3(2.3f, k & 2 ? .5f : -.5f, k & 1 ? 1.3f : -1.3f)), .35f,
                    C4(.9f, .95f, 1.f, .8f), am);
    glow(&cam, vadd(sxv, V3(-1.4f, .1f, -2.15f)), .45f, C4(1.f, .1f, .05f, 1.f), am);
    glow(&cam, vadd(sxv, V3(-1.4f, .1f, 2.15f)), .45f, C4(.1f, 1.f, .2f, 1.f), am);
    if (blink(t, 1.3f, .4f, .08f))
        glow(&cam, vadd(sxv, V3(-.5f, .8f, 0)), .8f, C4(1, 1, 1, 1), am);
    if (blink(t, .9f, .2f, .15f))
        glow(&cam, vadd(pod, m4_normal(m4_rot(pa, 1, 0, 0), V3(0, .45f, 0))), .4f, C4(1.f, .65f, .1f, 1.f), am);
    if (shot == 1)                                              /* the helmet lamp of the astronaut */
        glow(&cam, m4_point(m4_rot(45.f, 1, 0, 0), V3(-3.6f, 4.6f, .2f)), .3f, C4(1.f, .95f, .8f, .8f), am);
    v3 lamp = m4_point(m4_rot(20.f, 1, 0, 0), V3(-4.5f, 5.25f, .3f));
    if (close) {                                                /* the flood light and the lamp of the gripper */
        glow(&cam, lamp, .5f, C4(1.f, .92f, .75f, 1.f), am);
        if (shot != 3)
            glow(&cam, grip, .25f, C4(.8f, .9f, 1.f, blink(t, 2.f, .1f, .5f) ? 1.f : .3f), am);
    }
    glow_flush();
    if (shot == 1) {                                            /* the cone of the flood light on the work place */
        v3 tg = m4_point(m4_rot(45.f, 1, 0, 0), V3(-3.6f, 3.4f, 0)), ax = vunit(vsub(tg, lamp));
        v3 e1 = vunit(vcross(ax, V3(1, 0, 0))), e2 = vcross(ax, e1);
        GLfloat cp[13 * 3];
        GLubyte cc[13 * 4];
        GLushort ci[12 * 3];
        cp[0] = lamp.x, cp[1] = lamp.y, cp[2] = lamp.z, cc[0] = 46, cc[1] = 42, cc[2] = 34, cc[3] = 255;
        for (int i = 0; i < 12; i++) {
            float a = (float)i / 12.f * 2 * U_PI;
            v3 q = vadd(tg, vadd(vmul(e1, 1.1f * cosf(a)), vmul(e2, 1.1f * sinf(a))));
            cp[(i + 1) * 3] = q.x, cp[(i + 1) * 3 + 1] = q.y, cp[(i + 1) * 3 + 2] = q.z;
            cc[(i + 1) * 4] = cc[(i + 1) * 4 + 1] = cc[(i + 1) * 4 + 2] = 0, cc[(i + 1) * 4 + 3] = 255;
            ci[i * 3] = 0, ci[i * 3 + 1] = (GLushort)(i + 1), ci[i * 3 + 2] = (GLushort)(1 + (i + 1) % 12);
        }
        glVertexPointer(3, GL_FLOAT, 0, cp);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, cc);
        glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, ci);
    }
    glow_flush();
    /* lens flares when the sun is in view: discs along the line from the sun through the middle of the picture */
    float sf = vdot(sun, cam.fwd);
    if (sf > .55f) {
        glDisable(GL_DEPTH_TEST);
        v3 off = vsub(vmul(sun, 1.f / sf), cam.fwd);
        static const float fk[5][5] = { { .55f, .05f, .5f, .8f, 1.f }, { .25f, .02f, .4f, 1.f, .6f },
            { -.25f, .035f, .9f, .6f, .3f },
                                        { -.6f, .08f, .3f, .6f, 1.f }, { -1.f, .05f, .8f, .4f, .9f } };
        for (int k = 0; k < 5; k++) {
            v3 p = vadd(eye, vmul(vunit(vadd(cam.fwd, vmul(off, fk[k][0]))), 50.f));
            glow(&cam, p, 50.f * fk[k][1], C4(fk[k][2], fk[k][3], fk[k][4], .4f * sv * u_step(.55f, .8f, sf)), 1.f);
        }
        if (shot == 4 && sv > 0 && sv < .7f) {                 /* the diamond ring at the limb of the moon */
            float k = u_step(0, .04f, sv) * (1 - u_step(.08f, .7f, sv));
            v3 dp = vadd(eye, vmul(vunit(vadd(sun, vmul(sdir, mrad - .012f))), 50.f));
            glow(&cam, dp, 4.5f, C4(1.f, .97f, .9f, k), 1.f);
            glow(&cam, dp, 1.2f, C4(1.f, 1.f, 1.f, k), 1.f);
            for (int e = -1; e <= 1; e += 2)                  /* a streak */
                glow(&cam, vadd(dp, vmul(cam.right, (float)e * 2.f)), 1.6f, C4(.8f, .85f, 1.f, k * .6f), 1.f);
        }
        glow_flush();
    }
    s_glow_end();

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY), glDisableClientState(GL_VERTEX_ARRAY);
    glDepthRangef(0.f, 1.f);
    glDisable(GL_LIGHT0), glDisable(GL_LIGHT1);
    glDisable(GL_LIGHTING), glDisable(GL_COLOR_MATERIAL), glDisable(GL_CULL_FACE);
}

static void space_fini(void)
{
    g_free(&planet), g_free(&cities), g_free(&rings), g_free(&moon), g_free(&comet);
    parts_free(&station), parts_free(&sdet), parts_free(&wings), parts_free(&swin), parts_free(&wheel), parts_free(&wdet);
    parts_free(&wwin);
    g_free(&fighter), g_free(&shuttle), g_free(&shwin), g_free(&shdet), g_free(&fdet), g_free(&astro), g_free(&podm);
    g_free(&armu), g_free(&armf);
    for (int s = 0; s < NRS; s++)
        g_free(&rock[s]);
}

const struct gltest gltest_space = { "space", "orbit: five camera shots of a space station over a ringed planet: an astronaut, a robot arm and a work pod at the hub, a shuttle docks, fighters with trails fly through tumbling asteroids, an eclipse of the sun by the moon with a corona and a diamond ring: planet with sharp coast lines, drifting clouds (screen blend) and their shadows (multiplicative blend GL_ZERO, GL_ONE_MINUS_SRC_COLOR), night lights, planet, clouds and rings drawn in culled sectors, station in compact culled parts, windows that go dark one by one (GL_ALPHA_TEST), faceted moon lit by the planet, comet, lightning, additive atmosphere, glDepthRangef, specular metal, emissive windows, small parts only in the close shots, stars as points, glow and lens flares", 3, space_init, space_draw, space_fini };
