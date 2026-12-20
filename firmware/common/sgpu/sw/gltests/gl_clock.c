/* "clock": the inside of a huge clockwork in a dark hall with moonlit windows. Pure OpenGL ES 1.1, no textures.
 *
 *   gears        procedural gear meshes (teeth with flat flanks and smooth tips, rims, spokes, hubs with nuts and
 *                screws, a ruby in a chaton at the end of each arbor) of brass, steel and copper; one module for the
 *                whole train, so that they mesh at the correct ratios. The pendulum drives the escapement and the
 *                train ticks once in each half swing; a beat scale under the pendulum.
 *   dial         the silvered chapter ring of a skeleton clock: engraved circles, minute marks, Roman numerals from
 *                strokes, blued hands; the seconds hand ticks with the escapement
 *   mirror       the polished stone floor: the machine is drawn mirrored (glScalef(1, -1, 1), GL_CW), then the lit
 *                floor is blended over it (the floor covers all of the mirrored hall: no stencil mask needed); a
 *                compass rose of brass inlaid in the floor (GL_POLYGON_OFFSET_FILL)
 *   shadow       the planar projection of the gears and the pendulum for the key light, blended once on each floor
 *                pixel (the floor sets the stencil; GL_EQUAL, then GL_INCR)
 *   light        three warm spot lights (GL_SPOT_CUTOFF, GL_SPOT_EXPONENT, attenuation), a cool moon light, two lamps
 *                and a point light in the orrery; each part has only the lights that reach it
 *   shading      GL_FLAT for the stone pillars and the plinth, GL_SMOOTH for the metal
 *   glass        a bell jar over an orrery: two-sided light, premultiplied blending (GL_ONE, GL_ONE_MINUS_SRC_ALPHA)
 *   beams        additive light cones under the lamps (GL_ONE, GL_ONE, the fall-off in the color), dust that drifts in
 *                the key light, glow discs, GL_FOG linear to the dark of the hall
 * Level 1, 2, 3: tooth profile with 4 or 6 points, the shadow of the small gears, the tessellation of the floor. */
#include "gl_show.h"
#include "gltests.h"

#define MOD .14f                         /* module: pitch radius = MOD * teeth / 2 */
#define ZNEAR .3f
#define ZFAR 48.f
#define HALL 18.f
#define TICK 1.f                         /* seconds per tick (half a swing of the pendulum) */

enum { BRASS, BRIGHT, STEEL, DARK, COPPER };
static const col metal[5] = { { .64f, .49f, .24f, 1 }, { .82f, .68f, .38f, 1 }, { .50f, .53f, .57f, 1 }, { .22f, .23f, .26f, 1 },
                              { .64f, .33f, .20f, 1 } };

/* the train: parent, link (0 root, 1 meshes with the parent, 2 on the axle of the parent), direction from the parent
 * (degrees), teeth, z of the gear plane, thickness, metal, spokes (0: a solid disc), saw teeth */
struct gdef { int parent, link; float dir; int n; float z, th; int mat, spokes, saw; };
static const struct gdef gdefs[] = {
    { -1, 0, 0, 56, 0, .30f, BRASS, 6, 0 },        /* 0 the great wheel */
    { 0, 1, 90, 8, 0, .34f, STEEL, 0, 0 },         /* 1 pinion of the escape wheel */
    { 1, 2, 0, 18, .55f, .10f, BRIGHT, 6, 1 },     /* 2 escape wheel */
    { 0, 1, -25, 22, 0, .28f, COPPER, 5, 0 },      /* 3 */
    { 3, 2, 0, 9, -.7f, .30f, STEEL, 0, 0 },       /* 4 */
    { 4, 1, 40, 46, -.7f, .26f, STEEL, 6, 0 },     /* 5 */
    { 0, 1, 205, 14, 0, .30f, STEEL, 0, 0 },       /* 6 */
    { 6, 2, 0, 34, -.7f, .26f, BRASS, 5, 0 },      /* 7 */
    { 7, 1, 120, 12, -.7f, .30f, COPPER, 0, 0 },   /* 8 */
    { 8, 2, 0, 28, .6f, .25f, BRASS, 6, 0 },       /* 9 */
    { 9, 1, 70, 9, .6f, .30f, STEEL, 0, 0 },       /* 10 */
    { 10, 2, 0, 26, 1.2f, .22f, COPPER, 5, 0 },    /* 11 */
    { 5, 1, 110, 17, -.7f, .28f, BRASS, 4, 0 },    /* 12 */
    { 12, 1, 50, 9, -.7f, .30f, STEEL, 0, 0 },     /* 13 */
};
#define NG ((int)(sizeof gdefs / sizeof gdefs[0]))
#define MAXAX NG

struct axle { float x, y, r, zmin, zmax, ratio; };   /* ratio: turn of the axle for one turn of the great wheel */
static struct axle ax[MAXAX];
static int nax, gear_axle[NG];
static float gphase[NG], gx[NG], gy[NG];           /* angle of a gear at a great wheel angle of 0, center */
static struct gbuf ax_buf[MAXAX], ax_mir[MAXAX], ax_sil[MAXAX], wall_flat[4], wall_win[4], pend_buf, pend_sil, frame_buf, frame_mir, flat_buf, jar_buf, beam_buf;
static struct gbuf stand_buf, stand_flat;
static struct gbuf planet_buf[4], sun_buf, dial_buf, hand_buf[3], rose_buf;
struct chunk { struct gbuf b; v3 c; float r; };
static struct chunk floor_ch[16];
static int level_;

static const v3 ROSE = { 0, 0, 6.2f }, G0 = { 0, 5.2f, 0 }, PIVOT = { 0, 11.6f, .9f }, JAR = { -8.6f, 0, 3.4f };
static const v3 LAMP[2] = { { -12.f, 14.f, 1.75f }, { 12.f, 14.f, 1.75f } };
/* L0: the key light high behind the machine (it casts the shadow to the front), L1 and L7: spots from the front */
static const v3 L0 = { -3.f, 30.f, -8.f }, L0AT = { 1.f, 0, 3.f }, L1 = { -9.f, 16.f, 7.f }, L1AT = { -3.f, 3.f, 0 };
static const v3 L7 = { 8.f, 18.f, 10.f }, L7AT = { 0, 4.f, 0 };
#define PEND_LEN 9.8f
#define DIAL_Z 1.55f                     /* the front of the chapter ring (in front of the gears, behind the frame) */
#define DIAL_R0 3.55f
#define DIAL_R1 4.3f

/* ---- mesh helpers ------------------------------------------------------------------------------------------------ */
static void add_mesh(struct cmesh *dst, const struct cmesh *src, m4 x) { cm_add_c(dst, src, x, C3(1, 1, 1)); }
static void quad4(struct cmesh *m, v3 a, v3 b, v3 c, v3 d, v3 n, col k)
{
    unsigned i = cm_vertex(m, a, n, k);
    cm_vertex(m, b, n, k), cm_vertex(m, c, n, k), cm_vertex(m, d, n, k);
    cm_quad(m, i, i + 1, i + 2, i + 3);
}
/* a prism around +z from z0 to z1 with s sides; flat: a normal for each face (else smooth); caps: 1 at z0, 2 at z1 */
static void prism_c(struct cmesh *m, m4 x, int s, float r, float z0, float z1, col c, int flat, int caps)
{
    struct cmesh t = { 0 };
    for (int i = 0; i < s && z1 > z0; i++) {
        float a0 = (float)i / (float)s * 2 * U_PI, a1 = (float)(i + 1) / (float)s * 2 * U_PI, am = (a0 + a1) * .5f;
        v3 p0 = V3(r * cosf(a0), r * sinf(a0), 0), p1 = V3(r * cosf(a1), r * sinf(a1), 0);
        v3 n0 = flat ? V3(cosf(am), sinf(am), 0) : V3(cosf(a0), sinf(a0), 0), n1 = flat ? n0 : V3(cosf(a1), sinf(a1), 0);
        unsigned k = cm_vertex(&t, V3(p0.x, p0.y, z0), n0, c);
        cm_vertex(&t, V3(p1.x, p1.y, z0), n1, c), cm_vertex(&t, V3(p1.x, p1.y, z1), n1, c), cm_vertex(&t, V3(p0.x, p0.y, z1), n0, c);
        cm_quad(&t, k, k + 1, k + 2, k + 3);
    }
    for (int e = 0; e < 2; e++) {
        if (!(caps & (1 << e)))
            continue;
        float z = e ? z1 : z0;
        v3 n = V3(0, 0, e ? 1.f : -1.f);
        unsigned k = cm_vertex(&t, V3(0, 0, z), n, c_mul(c, 1.05f));
        for (int i = 0; i <= s; i++) {
            float a = (float)i / (float)s * 2 * U_PI;
            cm_vertex(&t, V3(r * cosf(a), r * sinf(a), z), n, c);
        }
        for (int i = 0; i < s; i++)
            if (e)
                cm_tri(&t, k, k + 1 + (unsigned)i, k + 2 + (unsigned)i);
            else
                cm_tri(&t, k, k + 2 + (unsigned)i, k + 1 + (unsigned)i);
    }
    add_mesh(m, &t, x);
    cm_free(&t);
}
static void prism(struct cmesh *m, m4 x, int s, float r, float z0, float z1, col c, int flat)
{
    prism_c(m, x, s, r, z0, z1, c, flat, 3);
}
static m4 m4_y2z(void) { return m4_rot(-90, 1, 0, 0); }   /* +z of a prism to +y */

/* ---- a gear around +z, centered at z0 ------------------------------------------------------------------------------
 * mode 0: full (front face with a crowned rim, tooth sides, inner rim, spokes, hub, nut); 1: for the mirror (no inner
 * rim, a flat hub); 2: the silhouette for the shadow (front face, flat spokes). The camera stays on the +z side of the
 * machine, so no gear has a back face. */
static void gear_add(struct cmesh *m, int n, float z0, float th, col c, int spokes, int saw, int fine, int mode)
{
    static const float pn[4][2] = { { -.27f, 0 }, { -.13f, 2 }, { .13f, 2 }, { .27f, 0 } };
    static const float pf[6][2] = { { -.27f, 0 }, { -.215f, 1 }, { -.13f, 2 }, { .13f, 2 }, { .215f, 1 }, { .27f, 0 } };
    static const float ps[4][2] = { { -.40f, 0 }, { .02f, 2 }, { .10f, 2 }, { .16f, 0 } };
    const float (*pr)[2] = saw ? ps : fine ? pf : pn;
    int np = saw ? 4 : fine ? 6 : 4, nc = n * np;
    float rp = MOD * (float)n * .5f, rad[3] = { rp - 1.25f * MOD, rp, rp + MOD }, P = 2 * U_PI / (float)n;
    float rh = .16f + .06f * rp, ri = spokes ? rad[0] - (.16f + .07f * rp) : rh, h = th * .5f, z = z0 + h;
    float *ca = (float *)malloc((size_t)nc * 2 * sizeof *ca), *cr = ca + nc;
    for (int k = 0; k < n; k++)
        for (int i = 0; i < np; i++)
            ca[k * np + i] = ((float)k + pr[i][0]) * P, cr[k * np + i] = rad[(int)pr[i][1]];
    /* the front face: the normals lean out at the teeth and in at the inner ring (a crowned rim for the highlights) */
    unsigned b = m->nv;
    for (int i = 0; i < nc; i++) {
        float sh = .9f + .1f * u_noise2(ca[i] * 3.f, (float)n);
        v3 nn = vunit(V3(.5f * cosf(ca[i]), .5f * sinf(ca[i]), 1));
        cm_vertex(m, V3(cr[i] * cosf(ca[i]), cr[i] * sinf(ca[i]), z), nn, c_mul(c, sh));
    }
    unsigned q = m->nv;                           /* inner ring at the angles of the first and last profile point */
    for (int k = 0; k < n; k++)
        for (int e = 0; e < 2; e++) {
            float a = ca[k * np + (e ? np - 1 : 0)];
            v3 nn = vunit(V3(-.5f * cosf(a), -.5f * sinf(a), 1));
            cm_vertex(m, V3(ri * cosf(a), ri * sinf(a), z), nn, c_mul(c, spokes ? .8f : .62f));
        }
    for (int k = 0; k < n; k++) {
        unsigned p0 = b + (unsigned)(k * np), pl = p0 + (unsigned)np - 1, p0n = b + (unsigned)(((k + 1) % n) * np);
        unsigned q0 = q + (unsigned)k * 2, ql = q0 + 1, q0n = q + (unsigned)(((k + 1) % n) * 2);
        for (int i = 1; i + 1 < np; i++)
            cm_tri(m, p0, p0 + (unsigned)i, p0 + (unsigned)i + 1);
        cm_tri(m, q0, p0, pl), cm_tri(m, q0, pl, ql);
        cm_tri(m, ql, pl, p0n), cm_tri(m, ql, p0n, q0n);
    }
    if (mode < 2)
        for (int i = 0; i < nc; i++) {             /* the outer side: flat flanks, smooth tips and roots */
            int j = (i + 1) % nc;
            v3 a = V3(cr[i] * cosf(ca[i]), cr[i] * sinf(ca[i]), 0), bb = V3(cr[j] * cosf(ca[j]), cr[j] * sinf(ca[j]), 0);
            int smooth = fabsf(cr[i] - cr[j]) < 1e-4f;
            v3 fn = vunit(V3(bb.y - a.y, a.x - bb.x, 0));
            v3 na = smooth ? V3(cosf(ca[i]), sinf(ca[i]), 0) : fn, nb = smooth ? V3(cosf(ca[j]), sinf(ca[j]), 0) : fn;
            col k = c_mul(c, cr[i] > rad[1] && cr[j] > rad[1] ? 1.05f : .85f);
            unsigned v = cm_vertex(m, V3(a.x, a.y, z0 - h), na, k);
            cm_vertex(m, V3(bb.x, bb.y, z0 - h), nb, k), cm_vertex(m, V3(bb.x, bb.y, z0 + h), nb, k), cm_vertex(m, V3(a.x, a.y, z0 + h), na, k);
            cm_quad(m, v, v + 1, v + 2, v + 3);
        }
    if (mode == 0 && spokes) {                     /* the inner side of the rim */
        int s = n < 20 ? 20 : n;
        for (int i = 0; i < s; i++) {
            float a0 = (float)i / (float)s * 2 * U_PI, a1 = (float)(i + 1) / (float)s * 2 * U_PI;
            v3 n0 = V3(-cosf(a0), -sinf(a0), 0), n1 = V3(-cosf(a1), -sinf(a1), 0);
            col k = c_mul(c, .55f);
            unsigned v = cm_vertex(m, V3(ri * cosf(a0), ri * sinf(a0), z0 + h), n0, k);
            cm_vertex(m, V3(ri * cosf(a1), ri * sinf(a1), z0 + h), n1, k), cm_vertex(m, V3(ri * cosf(a1), ri * sinf(a1), z0 - h), n1, k);
            cm_vertex(m, V3(ri * cosf(a0), ri * sinf(a0), z0 - h), n0, k);
            cm_quad(m, v, v + 1, v + 2, v + 3);
        }
    }
    for (int s = 0; s < spokes; s++) {
        float a = ((float)s + .5f) / (float)spokes * 2 * U_PI, len = ri - rh * .8f, w = .05f + .035f * rp;
        m4 x = m4_mul(m4_rot(a * 180.f / U_PI, 0, 0, 1), m4_trans(rh * .8f + len * .5f, 0, z0));
        if (mode == 2) {
            v3 p0 = m4_point(x, V3(-len * .5f, -w, 0)), p1 = m4_point(x, V3(len * .5f, -w, 0));
            v3 p2 = m4_point(x, V3(len * .5f, w, 0)), p3 = m4_point(x, V3(-len * .5f, w, 0));
            quad4(m, p0, p1, p2, p3, V3(0, 0, 1), c);
        } else {
            cm_box(m, x, len * .5f + .02f, w, h * .7f, c_mul(c, .9f));
        }
    }
    if (mode == 0) {
        prism_c(m, m4_id(), 12, rh, z0, z0 + h * 1.7f, c_mul(c, .8f), 0, 2);                    /* hub */
        prism_c(m, m4_id(), 6, rh * .55f, z0 + h * 1.7f, z0 + h * 1.7f + .09f, metal[STEEL], 1, 2);  /* nut */
        for (int k = 0; k < 3 && spokes && rh > .2f; k++) {                                     /* screws in the hub */
            float a = ((float)k + .25f) / 3.f * 2 * U_PI;
            m4 sx = m4_trans(rh * .8f * cosf(a), rh * .8f * sinf(a), 0);
            prism_c(m, sx, 6, rh * .13f, z0 + h * 1.7f, z0 + h * 1.7f + .025f, c_mul(metal[STEEL], 1.15f), 1, 2);
        }
    } else if (spokes) {
        prism_c(m, m4_id(), 10, rh, z, z, c_mul(c, .8f), 1, 2);
    }
    free(ca);
}

/* ---- the train ------------------------------------------------------------------------------------------------- */
static void train_layout(void)
{
    nax = 0;
    for (int i = 0; i < NG; i++) {
        const struct gdef *g = &gdefs[i];
        if (g->link == 0) {
            gx[i] = G0.x, gy[i] = G0.y, gphase[i] = 0;
        } else if (g->link == 2) {
            gx[i] = gx[g->parent], gy[i] = gy[g->parent], gphase[i] = gphase[g->parent];
        } else {
            const struct gdef *p = &gdefs[g->parent];
            float phi = g->dir * U_PI / 180.f, d = MOD * (float)(p->n + g->n) * .5f;
            gx[i] = gx[g->parent] + d * cosf(phi), gy[i] = gy[g->parent] + d * sinf(phi);
            /* child angle: phi + pi + pi / Nc - (Np / Nc) (parent angle - phi) */
            gphase[i] = phi + U_PI + U_PI / (float)g->n - (float)p->n / (float)g->n * (gphase[g->parent] - phi);
        }
        if (g->link == 2) {
            gear_axle[i] = gear_axle[g->parent];
        } else {
            gear_axle[i] = nax;
            struct axle *a = &ax[nax++];
            a->x = gx[i], a->y = gy[i], a->r = 0, a->zmin = 9, a->zmax = -9;
            a->ratio = g->link == 1 ? -ax[gear_axle[g->parent]].ratio * (float)gdefs[g->parent].n / (float)g->n : 1.f;
        }
        struct axle *a = &ax[gear_axle[i]];
        float r = MOD * (float)g->n * .5f + MOD;
        a->r = r > a->r ? r : a->r;
        a->zmin = g->z - g->th < a->zmin ? g->z - g->th : a->zmin;
        a->zmax = g->z + g->th > a->zmax ? g->z + g->th : a->zmax;
    }
}
/* the angle of the great wheel: the escape wheel (gear 2) moves one tooth in each tick, with a short ease */
static float ticks(float t)                     /* the count of ticks, with a short ease in each */
{
    float u = t / TICK, k = floorf(u);
    return k + u_step(0.f, .32f, u - k);
}
static float great_angle(float t) { return -ticks(t) * (2 * U_PI / (float)gdefs[2].n) / ax[gear_axle[2]].ratio; }
static float pendulum_angle(float t) { return 6.f * sinf(U_PI * t / TICK); }

static void build_train(void)
{
    int fine_min = level_ >= 3 ? 0 : level_ == 2 ? 26 : 1000;
    for (int a = 0; a < nax; a++) {
        struct cmesh m[3] = { { 0 } };
        for (int i = 0; i < NG; i++) {
            if (gear_axle[i] != a)
                continue;
            const struct gdef *g = &gdefs[i];
            for (int k = 0; k < 3; k++) {
                struct cmesh t = { 0 };
                gear_add(&t, g->n, g->z, g->th, metal[g->mat], g->spokes, g->saw, k == 0 && g->n >= fine_min, k);
                /* rotate the mesh by its phase (the axle matrix gives the turn of the train) */
                add_mesh(&m[k], &t, m4_rot(gphase[i] * 180.f / U_PI, 0, 0, 1));
                cm_free(&t);
            }
        }
        float ze = ax[a].zmax + .25f;
        prism_c(&m[0], m4_id(), 8, .07f, -1.75f, ze, metal[STEEL], 0, 2);   /* the arbor */
        prism_c(&m[0], m4_id(), 12, .14f, ze - .03f, ze + .03f, metal[BRIGHT], 0, 2);     /* a jewel in its chaton */
        prism_c(&m[0], m4_id(), 8, .07f, ze + .03f, ze + .065f, C3(.80f, .05f, .10f), 0, 2);
        ax_buf[a] = cg_upload(&m[0]), ax_mir[a] = cg_upload(&m[1]), ax_sil[a] = cg_upload(&m[2]);
        cm_free(&m[0]), cm_free(&m[1]), cm_free(&m[2]);
    }
}

/* the pendulum and the anchor, around the pivot (origin), hanging to -y */
static void build_pendulum(void)
{
    struct cmesh m = { 0 }, s = { 0 };
    struct mesh sp = { 0 };
    cm_box(&m, m4_trans(0, -PEND_LEN * .5f, 0), .05f, PEND_LEN * .5f, .035f, metal[DARK]);
    m_sphere(&sp, 1.f, 20, 10);
    cm_add(&m, &sp, m4_mul(m4_trans(0, -PEND_LEN, 0), m4_mul(m4_rot(90, 1, 0, 0), m4_scale(.68f, .16f, .68f))), metal[BRIGHT], NULL, NULL);
    m_free(&sp);
    prism(&m, m4_trans(0, -PEND_LEN, 0), 24, .72f, -.05f, .05f, metal[BRASS], 0);    /* the rim of the bob */
    prism(&m, m4_id(), 16, .16f, -.55f, .12f, metal[STEEL], 0);                       /* pivot hub */
    prism(&m, m4_trans(0, -1.6f, 0), 6, .09f, .03f, .1f, metal[BRASS], 1);
    /* the anchor in the plane of the escape wheel (z -0.35 from the pendulum) with two pallets */
    for (int k = 0; k < 2; k++) {
        float sx = k ? -1.f : 1.f, a = sx * 58.f;
        m4 x = m4_mul(m4_trans(0, 0, -.35f), m4_mul(m4_rot(a, 0, 0, 1), m4_trans(0, -.62f, 0)));
        cm_box(&m, x, .07f, .62f, .05f, metal[STEEL]);
        m4 p = m4_mul(m4_trans(0, 0, -.35f), m4_mul(m4_rot(a, 0, 0, 1), m4_mul(m4_trans(0, -1.24f, 0), m4_rot(-sx * 40.f, 0, 0, 1))));
        cm_box(&m, m4_mul(p, m4_trans(0, -.18f, 0)), .06f, .2f, .06f, metal[BRIGHT]);
    }
    cm_box(&m, m4_trans(0, 0, -.18f), .1f, .1f, .18f, metal[STEEL]);
    prism(&m, m4_mul(m4_trans(0, -PEND_LEN - .72f, 0), m4_rot(90, 1, 0, 0)), 6, .1f, 0, .14f, metal[STEEL], 1);   /* rating nut */
    cm_box(&m, m4_trans(0, -PEND_LEN - 1.f, 0), .028f, .2f, .028f, metal[BRIGHT]);                               /* pointer */
    pend_buf = cg_upload(&m);
    quad4(&s, V3(-.05f, -PEND_LEN, 0), V3(.05f, -PEND_LEN, 0), V3(.05f, 0, 0), V3(-.05f, 0, 0), V3(0, 0, 1), metal[DARK]);
    prism_c(&s, m4_trans(0, -PEND_LEN, 0), 16, .72f, 0, 0, metal[BRASS], 1, 2);
    pend_sil = cg_upload(&s);
    cm_free(&m), cm_free(&s);
}

/* ---- the static parts: frame, struts, plinth, pillars, windows, orrery stand -------------------------------------- */
static void beam(struct cmesh *m, v3 a, v3 b, float hw, col c)    /* a box from a to b (axis-aligned) */
{
    v3 mid = vmul(vadd(a, b), .5f), d = vsub(b, a);
    cm_box(m, m4_trans(mid.x, mid.y, mid.z), fabsf(d.x) * .5f + hw, fabsf(d.y) * .5f + hw, fabsf(d.z) * .5f + hw, c);
}
static void stone_noise(struct cmesh *f)
{
    for (unsigned i = 0; i < f->nv; i++) {
        float s = .75f + .5f * u_fbm2(f->v[i].p[0] * .8f + f->v[i].p[2] * .6f, f->v[i].p[1] * .8f, 3);
        for (int k = 0; k < 3; k++)
            f->v[i].c[k] = (uint8_t)u_clamp((float)f->v[i].c[k] * s, 0, 255);
    }
}
static void build_static(void)
{
    struct cmesh m = { 0 }, f = { 0 }, mm = { 0 };   /* mm: the posts and lamps for the mirror */
    const col iron = C3(.17f, .16f, .16f);
    const float zb = -1.75f, zf = 1.75f, X = 12.f, top = 13.2f;
    struct mesh sm = { 0 };
    /* the frame of the machine */
    for (int s = -1; s <= 1; s += 2) {
        float x = (float)s * X;
        beam(&m, V3(x, .3f, zb), V3(x, top, zb), .2f, iron);
        beam(&m, V3(x, .3f, zf), V3(x, top, zf), .2f, iron);
        beam(&mm, V3(x, .3f, zb), V3(x, top, zb), .2f, iron);
        beam(&mm, V3(x, .3f, zf), V3(x, top, zf), .2f, iron);
        beam(&m, V3(x, top, zb), V3(x, top, zf), .18f, iron);
        beam(&m, V3(x, 6.6f, zb), V3(x, 6.6f, zf), .12f, iron);
        for (int k = 0; k < 4; k++) {
            float y = 1.2f + (float)k * 3.8f;
            prism_c(&m, m4_trans(x, y, zf + .2f), 6, .09f, 0, .06f, metal[BRASS], 1, 2);
        }
        for (int k = 0; k < 15; k++) {            /* rivets between the bolts */
            float y = 1.2f + (float)k * 3.8f / 4.f;
            if (k % 4)
                prism_c(&m, m4_trans(x, y, zf + .2f), 6, .045f, 0, .035f, c_mul(iron, 1.6f), 1, 2);
        }
        prism(&m, m4_mul(m4_trans(x, top + .2f, zf), m4_y2z()), 12, .32f, 0, .35f, metal[BRASS], 0);
        m_sphere(&sm, .3f, 12, 8);                    /* the lamp on the front post */
        cm_add(&m, &sm, m4_trans(x, LAMP[0].y, zf), C3(1.f, .85f, .55f), NULL, NULL);
        cm_add(&mm, &sm, m4_trans(x, LAMP[0].y, zf), C3(1.f, .85f, .55f), NULL, NULL);
        m_free(&sm);
        prism(&m, m4_mul(m4_trans(x, top + .2f, zb), m4_y2z()), 12, .32f, 0, .35f, metal[BRASS], 0);
    }
    beam(&m, V3(-X, top, zb), V3(X, top, zb), .2f, iron);
    beam(&m, V3(-X, top, zf), V3(X, top, zf), .16f, iron);
    beam(&m, V3(-X, 7.f, zb), V3(X, 7.f, zb), .15f, iron);
    beam(&m, V3(-X, 1.f, zb), V3(X, 1.f, zb), .15f, iron);
    /* struts from the back end of each arbor to the nearest back beam */
    for (int a = 0; a < nax; a++) {
        float y = ax[a].y, yb = fabsf(y - 7.f) < fabsf(y - 1.f) ? (fabsf(y - 7.f) < fabsf(y - top) ? 7.f : top) : 1.f;
        beam(&m, V3(ax[a].x, y, zb), V3(ax[a].x, yb, zb), .1f, c_mul(metal[BRASS], .8f));
        prism_c(&m, m4_trans(ax[a].x, y, zb + .2f), 8, .2f, -.14f, 0, metal[BRASS], 0, 2);
    }
    /* the beat scale under the pendulum: a silver arc with marks every 2 degrees, on two posts on the plinth */
    {
        const float rs0 = PEND_LEN + 1.05f, rs1 = PEND_LEN + 1.22f, zs = PIVOT.z - .08f;
        enum { SA = 24 };
        unsigned b = m.nv;
        for (int i = 0; i <= SA; i++) {
            float a = (-12.f + 24.f * (float)i / SA - 90.f) * U_PI / 180.f;
            cm_vertex(&m, V3(PIVOT.x + rs0 * cosf(a), PIVOT.y + rs0 * sinf(a), zs), V3(0, 0, 1), C3(.74f, .74f, .70f));
            cm_vertex(&m, V3(PIVOT.x + rs1 * cosf(a), PIVOT.y + rs1 * sinf(a), zs), V3(0, 0, 1), C3(.74f, .74f, .70f));
        }
        for (int i = 0; i < SA; i++) {
            unsigned q = b + 2u * (unsigned)i;
            cm_quad(&m, q, q + 1, q + 3, q + 2);
        }
        for (int i = -5; i <= 5; i++) {
            float a = ((float)i * 2.f - 90.f) * U_PI / 180.f, r1 = i == 0 ? rs1 - .02f : rs0 + .09f;
            v3 p0 = V3(PIVOT.x + (rs0 + .02f) * cosf(a), PIVOT.y + (rs0 + .02f) * sinf(a), zs + .01f);
            v3 p1 = V3(PIVOT.x + r1 * cosf(a), PIVOT.y + r1 * sinf(a), zs + .01f), t = V3(-sinf(a) * .012f, cosf(a) * .012f, 0);
            quad4(&m, vsub(p0, t), vsub(p1, t), vadd(p1, t), vadd(p0, t), V3(0, 0, 1), C3(.05f, .05f, .06f));
        }
        for (int s = -1; s <= 1; s += 2) {
            float a = ((float)s * 11.f - 90.f) * U_PI / 180.f, x = PIVOT.x + (rs0 + rs1) * .5f * cosf(a);
            float y = PIVOT.y + (rs0 + rs1) * .5f * sinf(a);
            beam(&m, V3(x, .36f, zs - .06f), V3(x, y, zs - .06f), .03f, metal[BRASS]);
        }
    }
    /* the bridge of the pendulum */
    beam(&m, V3(0, PIVOT.y, zb), V3(0, top, zb), .12f, iron);
    prism(&m, m4_trans(PIVOT.x, PIVOT.y, zb), 12, .12f, 0, PIVOT.z - zb - .5f, metal[STEEL], 0);

    /* the plinth (flat shaded stone) */
    cm_box(&f, m4_trans(0, .14f, 0), X + .5f, .14f, 2.05f, C3(.20f, .18f, .17f));
    cm_box(&f, m4_trans(0, .32f, 0), X + .3f, .04f, 1.9f, C3(.30f, .27f, .24f));
    /* the pillars of the hall and the windows between them */
    for (int wall = 0; wall < 4; wall++) {
        struct cmesh wf = { 0 }, ww = { 0 };
        m4 r = m4_rot((float)wall * 90.f, 0, 1, 0);
        for (int k = 0; k < 4; k++) {
            float u = -13.5f + (float)k * 9.f;
            m4 x = m4_mul(r, m4_trans(u, 0, -HALL - .3f));
            prism_c(&wf, m4_mul(x, m4_y2z()), 8, .75f, 0, 15.f, C3(.24f, .22f, .20f), 1, 0);
            cm_box(&wf, m4_mul(x, m4_trans(0, .4f, 0)), 1.f, .4f, 1.f, C3(.28f, .26f, .23f));
            cm_box(&wf, m4_mul(x, m4_trans(0, 15.f, 0)), 1.f, .35f, 1.f, C3(.28f, .26f, .23f));
        }
        for (int k = 0; k < 3; k++) {
            float u = -9.f + (float)k * 9.f;
            m4 x = m4_mul(r, m4_trans(u, 0, -HALL - .6f));
            for (int row = 0; row < 5; row++)
                for (int c = 0; c < 3; c++) {
                    float x0 = -1.6f + (float)c * 1.1f + .06f, x1 = x0 + 1.1f - .12f, y0 = 2.6f + (float)row * 1.4f + .06f, y1 = y0 + 1.4f - .12f;
                    float lit = .65f + .35f * u_hash2(wall * 31 + k * 7 + c, row);
                    col c0 = c_mul(C3(.10f, .17f, .34f), lit), c1 = c_mul(C3(.16f, .26f, .46f), lit);
                    unsigned i = cm_vertex(&ww, m4_point(x, V3(x0, y0, 0)), V3(0, 0, 1), c0);
                    cm_vertex(&ww, m4_point(x, V3(x1, y0, 0)), V3(0, 0, 1), c0);
                    cm_vertex(&ww, m4_point(x, V3(x1, y1, 0)), V3(0, 0, 1), c1);
                    cm_vertex(&ww, m4_point(x, V3(x0, y1, 0)), V3(0, 0, 1), c1);
                    cm_quad(&ww, i, i + 1, i + 2, i + 3);
                }
            for (int s = 0; s < 6; s++) {              /* the arch */
                float a0 = (float)s / 6.f * U_PI + .03f, a1 = (float)(s + 1) / 6.f * U_PI - .03f, yc = 9.6f;
                col c1 = C3(.20f, .30f, .50f);
                unsigned i = cm_vertex(&ww, m4_point(x, V3(.25f * cosf((a0 + a1) * .5f), yc + .25f * sinf((a0 + a1) * .5f), 0)), V3(0, 0, 1), c1);
                cm_vertex(&ww, m4_point(x, V3(1.6f * cosf(a1), yc + 1.6f * sinf(a1), 0)), V3(0, 0, 1), c1);
                cm_vertex(&ww, m4_point(x, V3(1.6f * cosf(a0), yc + 1.6f * sinf(a0), 0)), V3(0, 0, 1), c1);
                cm_tri(&ww, i, i + 2, i + 1);
            }
        }
        stone_noise(&wf);
        wall_flat[wall] = cg_upload(&wf), wall_win[wall] = cg_upload(&ww);
        cm_free(&wf), cm_free(&ww);
    }
    /* the stand of the orrery: a stone column with a brass top */
    struct cmesh o = { 0 }, of = { 0 };
    m4 jx = m4_trans(JAR.x, JAR.y, JAR.z);
    prism_c(&of, m4_mul(jx, m4_y2z()), 8, 1.05f, 0, 1.6f, C3(.30f, .27f, .24f), 1, 0);
    prism_c(&of, m4_mul(jx, m4_y2z()), 8, 1.3f, 0, .25f, C3(.24f, .22f, .20f), 1, 2);
    prism_c(&o, m4_mul(m4_trans(JAR.x, 1.6f, JAR.z), m4_y2z()), 32, 1.42f, 0, .16f, metal[BRASS], 0, 2);
    m_torus(&sm, 1.34f, .07f, 28, 4);
    cm_add(&o, &sm, m4_trans(JAR.x, 1.8f, JAR.z), metal[BRIGHT], NULL, NULL);
    m_free(&sm);
    prism_c(&o, m4_mul(m4_trans(JAR.x, 1.76f, JAR.z), m4_y2z()), 12, .05f, 0, 1.2f, metal[BRIGHT], 0, 2);
    stone_noise(&f), stone_noise(&of);
    frame_mir = cg_upload(&mm), cm_free(&mm);
    frame_buf = cg_upload(&m), flat_buf = cg_upload(&f), stand_buf = cg_upload(&o), stand_flat = cg_upload(&of);
    cm_free(&m), cm_free(&f), cm_free(&o), cm_free(&of);
}

/* ---- the orrery: planets on arms, the sun in the middle --------------------------------------------------------------- */
static const float orb_r[4] = { .42f, .66f, .92f, 1.12f }, orb_y[4] = { 2.75f, 2.55f, 2.35f, 2.15f }, orb_w[4] = { 52.f, -31.f, 19.f, -12.f };
static void build_orrery(void)
{
    static const col pc[4] = { { .7f, .7f, .72f, 1 }, { .25f, .45f, .85f, 1 }, { .85f, .35f, .2f, 1 }, { .85f, .72f, .45f, 1 } };
    struct mesh s = { 0 };
    for (int p = 0; p < 4; p++) {
        struct cmesh m = { 0 };
        float r = orb_r[p], y = orb_y[p];
        cm_box(&m, m4_trans(r * .5f, y, 0), r * .5f, .02f, .03f, metal[BRIGHT]);
        prism(&m, m4_mul(m4_trans(r, y, 0), m4_y2z()), 8, .018f, 0, .2f, metal[BRIGHT], 0);
        prism(&m, m4_mul(m4_trans(0, y - .03f, 0), m4_y2z()), 12, .085f, 0, .06f, metal[BRASS], 0);
        m_sphere(&s, .07f + .025f * (float)p, 16, 10);
        cm_add(&m, &s, m4_trans(r, y + .3f, 0), pc[p], NULL, NULL);
        m_free(&s);
        if (p == 1) {                              /* a moon on a small arm */
            cm_box(&m, m4_trans(r + .09f, y + .3f, 0), .09f, .008f, .008f, metal[BRIGHT]);
            m_sphere(&s, .035f, 10, 6);
            cm_add(&m, &s, m4_trans(r + .18f, y + .3f, 0), C3(.8f, .8f, .78f), NULL, NULL);
            m_free(&s);
        }
        if (p == 3) {
            m_torus(&s, .2f, .012f, 24, 4);
            cm_add(&m, &s, m4_mul(m4_trans(r, y + .3f, 0), m4_rot(20, 1, 0, 0)), C3(.9f, .8f, .6f), NULL, NULL);
            m_free(&s);
        }
        planet_buf[p] = cg_upload(&m);
        cm_free(&m);
    }
    struct cmesh m = { 0 };
    m_sphere(&s, .24f, 18, 10);
    cm_add(&m, &s, m4_trans(0, 3.05f, 0), C3(1.f, .72f, .30f), NULL, NULL);
    m_free(&s);
    sun_buf = cg_upload(&m);
    cm_free(&m);
}
/* ---- the chapter ring of a skeleton clock around the arbor of the great wheel ---------------------------------------
 * silvered ring with engraved circles, minute marks and Roman numerals (strokes), four blued screws on its feet */
static void flat_stroke(struct cmesh *m, v3 a, v3 b, float w, float z, col c)    /* a bar from a to b in the plane z */
{
    v3 d = vunit(vsub(b, a)), n = V3(-d.y * w * .5f, d.x * w * .5f, 0);
    quad4(m, V3(a.x - n.x, a.y - n.y, z), V3(b.x - n.x, b.y - n.y, z), V3(b.x + n.x, b.y + n.y, z), V3(a.x + n.x, a.y + n.y, z), V3(0, 0, 1), c);
}
static void ring_band(struct cmesh *m, float r0, float r1, float z, int segs, col c)   /* a flat annulus, normal +z */
{
    unsigned b = m->nv;
    for (int i = 0; i <= segs; i++) {
        float a = (float)i / (float)segs * 2 * U_PI;
        cm_vertex(m, V3(r0 * cosf(a), r0 * sinf(a), z), V3(0, 0, 1), c), cm_vertex(m, V3(r1 * cosf(a), r1 * sinf(a), z), V3(0, 0, 1), c);
    }
    for (int i = 0; i < segs; i++) {
        unsigned k = b + 2u * (unsigned)i;
        cm_quad(m, k, k + 1, k + 3, k + 2);
    }
}
/* the strokes of a Roman numeral in a box of height 1 (x from 0): I, V, X */
static float numeral(struct cmesh *m, const char *s, m4 x, float h, float w, float z, col c, int draw)
{
    float pos = 0;
    for (; *s; s++) {
        float cw = *s == 'I' ? .28f : .62f;
        if (draw) {
            v3 p[4];
            int n = 0;
            if (*s == 'I')
                p[0] = V3(pos + .14f, 0, 0), p[1] = V3(pos + .14f, 1, 0), n = 2;
            else if (*s == 'V')
                p[0] = V3(pos, 1, 0), p[1] = V3(pos + .31f, 0, 0), p[2] = V3(pos + .31f, 0, 0), p[3] = V3(pos + .62f, 1, 0), n = 4;
            else
                p[0] = V3(pos, 0, 0), p[1] = V3(pos + .62f, 1, 0), p[2] = V3(pos, 1, 0), p[3] = V3(pos + .62f, 0, 0), n = 4;
            for (int k = 0; k < n; k += 2) {
                v3 a = m4_point(x, vmul(p[k], h)), b = m4_point(x, vmul(p[k + 1], h));
                flat_stroke(m, a, b, w, z, c);
            }
        }
        pos += cw + .08f;
    }
    return pos - .08f;
}
static void build_dial(void)
{
    struct cmesh m = { 0 };
    const col silver = C3(.74f, .74f, .70f), ink = C3(.05f, .05f, .06f), blue = C3(.10f, .15f, .34f);
    const float z = DIAL_Z, zi = DIAL_Z + .012f;
    /* the ring: front with a slight crown, outer and inner edge */
    enum { S = 96 };
    unsigned b = m.nv;
    for (int i = 0; i <= S; i++) {
        float a = (float)i / S * 2 * U_PI, c = cosf(a), sn = sinf(a);
        cm_vertex(&m, V3(DIAL_R0 * c, DIAL_R0 * sn, z), vunit(V3(-.25f * c, -.25f * sn, 1)), silver);
        cm_vertex(&m, V3(DIAL_R1 * c, DIAL_R1 * sn, z), vunit(V3(.25f * c, .25f * sn, 1)), silver);
    }
    for (int i = 0; i < S; i++) {
        unsigned k = b + 2u * (unsigned)i;
        cm_quad(&m, k, k + 1, k + 3, k + 2);
    }
    prism_c(&m, m4_trans(0, 0, 0), S / 2, DIAL_R1, z - .1f, z, c_mul(silver, .8f), 0, 0);
    /* engraved circles, minute marks, five minute marks */
    ring_band(&m, 3.98f, 4.01f, zi, S, ink), ring_band(&m, 4.20f, 4.23f, zi, S, ink);
    ring_band(&m, 3.62f, 3.645f, zi, S, ink);
    for (int i = 0; i < 60; i++) {
        float a = U_PI * .5f - (float)i / 60.f * 2 * U_PI, c = cosf(a), sn = sinf(a), five = (i % 5) == 0;
        float r0 = five ? 3.95f : 4.01f, w = five ? .05f : .025f;
        flat_stroke(&m, V3(r0 * c, r0 * sn, 0), V3(4.20f * c, 4.20f * sn, 0), w, zi, ink);
    }
    /* Roman numerals, upright to the outside, between the inner circle and the minute track */
    static const char *rn[12] = { "XII", "I", "II", "III", "IIII", "V", "VI", "VII", "VIII", "IX", "X", "XI" };
    for (int i = 0; i < 12; i++) {
        float a = U_PI * .5f - (float)i / 12.f * 2 * U_PI, h = .26f;
        float wdt = numeral(&m, rn[i], m4_id(), h, .035f, zi, ink, 0) * h;
        m4 x = m4_mul(m4_rot(a * 180.f / U_PI - 90.f, 0, 0, 1), m4_trans(-wdt * .5f, 3.67f, 0));
        numeral(&m, rn[i], x, h, .035f, zi, ink, 1);
    }
    /* the feet: four pillars back to the plane of the gears, blued screws in front */
    for (int i = 0; i < 4; i++) {
        float a = U_PI * .25f + (float)i * U_PI * .5f;
        m4 x = m4_trans(3.92f * cosf(a), 3.92f * sinf(a), 0);
        prism_c(&m, x, 8, .1f, .95f, z - .1f, metal[BRASS], 0, 0);
        prism_c(&m, x, 10, .085f, z, z + .04f, blue, 0, 2);
        flat_stroke(&m, m4_point(x, V3(-.07f, 0, 0)), m4_point(x, V3(.07f, 0, 0)), .02f, z + .045f, ink);
    }
    prism_c(&m, m4_id(), 8, .075f, .5f, z + .2f, metal[STEEL], 0, 0);     /* the arbor of the hands */
    dial_buf = cg_upload(&m);
    cm_free(&m);
    /* the hands of blued steel, pointing to +y: hours (with a loop), minutes (with a diamond), seconds (thin, a red tip) */
    for (int k = 0; k < 3; k++) {
        struct cmesh h = { 0 };
        float zh = z + .08f + .04f * (float)k, len = k == 0 ? 2.75f : k == 1 ? 3.85f : 4.05f, w = k == 0 ? .16f : k == 1 ? .11f : .035f;
        col c = blue;
        flat_stroke(&h, V3(0, -(k == 2 ? .9f : .45f), 0), V3(0, k == 2 ? 3.3f : len, 0), w, zh, c);
        if (k == 0) {                              /* the loop of the hour hand */
            unsigned bb = h.nv;
            for (int i = 0; i <= 16; i++) {
                float a = (float)i / 16.f * 2 * U_PI;
                cm_vertex(&h, V3(.3f * cosf(a), 1.95f + .3f * sinf(a), zh), V3(0, 0, 1), c);
                cm_vertex(&h, V3(.2f * cosf(a), 1.95f + .2f * sinf(a), zh), V3(0, 0, 1), c);
            }
            for (int i = 0; i < 16; i++) {
                unsigned q = bb + 2u * (unsigned)i;
                cm_quad(&h, q + 1, q, q + 2, q + 3);
            }
        }
        if (k == 1) {                              /* the diamond of the minute hand */
            unsigned q = cm_vertex(&h, V3(0, 2.6f, zh), V3(0, 0, 1), c);
            cm_vertex(&h, V3(.2f, 3.0f, zh), V3(0, 0, 1), c), cm_vertex(&h, V3(0, 3.4f, zh), V3(0, 0, 1), c), cm_vertex(&h, V3(-.2f, 3.0f, zh), V3(0, 0, 1), c);
            cm_quad(&h, q, q + 1, q + 2, q + 3);
        }
        if (k == 2) {                              /* the red tip and the counterweight of the seconds hand */
            flat_stroke(&h, V3(0, 3.3f, 0), V3(0, len, 0), .05f, zh, C3(.75f, .06f, .05f));
            prism_c(&h, m4_trans(0, -.75f, 0), 12, .12f, zh - .01f, zh, c, 0, 2);
        }
        prism_c(&h, m4_id(), 12, k == 0 ? .26f : k == 1 ? .2f : .13f, zh - .03f, zh, c_mul(c, 1.2f), 0, 2);   /* the boss */
        hand_buf[k] = cg_upload(&h);
        cm_free(&h);
    }
}
static void jar_fn(float u, float v, v3 *p, v3 *n, col *c, void *arg)
{
    (void)arg;
    float a = u * 2 * U_PI, r = 1.25f, y0 = 1.8f, yc = 3.4f;
    if (v < .4f) {
        float y = y0 + (yc - y0) * v / .4f;
        *p = V3(r * cosf(a), y, r * sinf(a)), *n = V3(cosf(a), 0, sinf(a));
    } else {
        float b = (v - .4f) / .6f * U_PI * .5f;
        *n = V3(cosf(b) * cosf(a), sinf(b), cosf(b) * sinf(a));
        *p = V3(r * n->x, yc + r * n->y, r * n->z);
    }
    *c = C4(.07f, .08f, .09f, .2f);
}

/* ---- floor: tiles of polished marble with their own vertices (crisp joints); one alpha for each tile ------------- */
static void build_floor(void)
{
    const float T = 1.5f;
    int fine_sub = level_ >= 3 ? 3 : 2;
    for (int cj = 0; cj < 4; cj++)
        for (int ci = 0; ci < 4; ci++) {
            struct cmesh m = { 0 };
            for (int tj = 0; tj < 6; tj++)
                for (int ti = 0; ti < 6; ti++) {
                    int i = ci * 6 + ti, j = cj * 6 + tj;
                    float x0 = -HALL + (float)i * T, z0 = -HALL + (float)j * T;
                    int inner = fabsf(x0 + T * .5f) < 10.5f && fabsf(z0 + T * .5f) < 9.f, sub = inner ? fine_sub : 1;
                    int dark = (i + j) & 1;
                    unsigned b = m.nv;
                    for (int v = 0; v <= sub; v++)
                        for (int u = 0; u <= sub; u++) {
                            float x = x0 + T * (float)u / (float)sub, z = z0 + T * (float)v / (float)sub;
                            float vein = u_ridge2(x * .35f + (float)i * 3.1f, z * .35f + (float)j * 1.7f, 3);
                            col c = dark ? c_mix(C3(.05f, .05f, .055f), C3(.16f, .15f, .15f), powf(vein, 6.f))
                                         : c_mix(C3(.32f, .27f, .21f), C3(.52f, .45f, .36f), powf(vein, 4.f));
                            c = c_mul(c, (u == 0 || v == 0 || u == sub || v == sub) ? .93f : 1.f);
                            c.a = dark ? .36f : .5f;
                            cm_vertex(&m, V3(x, 0, z), V3(0, 1, 0), c);
                        }
                    for (int v = 0; v < sub; v++)
                        for (int u = 0; u < sub; u++) {
                            unsigned a = b + (unsigned)(v * (sub + 1) + u), bb = a + 1, c = a + (unsigned)(sub + 1), d = c + 1;
                            cm_quad(&m, a, c, d, bb);
                        }
                }
            struct chunk *ch = &floor_ch[cj * 4 + ci];
            ch->b = cg_upload(&m);
            ch->c = V3(-HALL + ((float)ci + .5f) * 9.f, 0, -HALL + ((float)cj + .5f) * 9.f);
            ch->r = 6.5f;
            cm_free(&m);
        }
}

/* a compass rose of brass inlaid in the floor in front of the machine: rings and a star of 16 points, each point in
 * a light and a dark half */
static void build_rose(void)
{
    struct cmesh m = { 0 };
    const v3 up = V3(0, 1, 0);
    const col lt = metal[BRIGHT], dk = c_mul(metal[BRASS], .7f), cu = metal[COPPER];
    enum { S = 64 };
    const float rr[3][2] = { { 1.95f, 2.1f }, { 1.5f, 1.56f }, { .2f, .26f } };
    for (int k = 0; k < 3; k++) {
        unsigned b = m.nv;
        for (int i = 0; i <= S; i++) {
            float a = (float)i / S * 2 * U_PI;
            cm_vertex(&m, V3(ROSE.x + rr[k][0] * cosf(a), 0, ROSE.z + rr[k][0] * sinf(a)), up, k == 1 ? cu : lt);
            cm_vertex(&m, V3(ROSE.x + rr[k][1] * cosf(a), 0, ROSE.z + rr[k][1] * sinf(a)), up, k == 1 ? cu : lt);
        }
        for (int i = 0; i < S; i++) {
            unsigned q = b + 2u * (unsigned)i;
            cm_quad(&m, q, q + 2, q + 3, q + 1);
        }
    }
    for (int i = 0; i < 16; i++) {
        float a = (float)i / 16.f * 2 * U_PI, len = (i % 4) == 0 ? 1.9f : (i % 2) == 0 ? 1.35f : .95f, wd = (i % 4) == 0 ? .2f : .13f;
        v3 c = V3(ROSE.x, 0, ROSE.z), tip = vadd(c, V3(len * cosf(a), 0, len * sinf(a)));
        v3 l = vadd(c, V3(wd * cosf(a + U_PI * .5f), 0, wd * sinf(a + U_PI * .5f))), r = vadd(c, V3(wd * cosf(a - U_PI * .5f), 0, wd * sinf(a - U_PI * .5f)));
        float y = (i % 4) == 0 ? .0f : (i % 2) == 0 ? -.001f : -.002f;      /* long points on top */
        tip.y = l.y = r.y = c.y = y;
        unsigned q = cm_vertex(&m, c, up, lt);
        cm_vertex(&m, tip, up, lt), cm_vertex(&m, l, up, lt);
        cm_tri(&m, q, q + 2, q + 1);
        q = cm_vertex(&m, c, up, dk);
        cm_vertex(&m, r, up, dk), cm_vertex(&m, tip, up, dk);
        cm_tri(&m, q, q + 2, q + 1);
    }
    rose_buf = cg_upload(&m);
    cm_free(&m);
}

/* the light cones under the lamps: additive (GL_ONE, GL_ONE), the fall-off to the floor in the color */
static void beam_cone(struct cmesh *m, v3 apex, v3 at, float half_deg, col c, float k)
{
    v3 d = vunit(vsub(at, apex)), s = vunit(vcross(d, V3(0, 0, 1))), u = vcross(s, d);
    float len = apex.y / -d.y * 1.05f, r = len * tanf(half_deg * U_PI / 180.f);
    enum { S = 20, R = 4 };
    unsigned b = m->nv;
    for (int j = 0; j <= R; j++) {
        float f = (float)j / R, a = k * (j == 0 ? .3f : 1.f) * (1.f - f) * (1.f - f);
        for (int i = 0; i <= S; i++) {
            float th = (float)i / S * 2 * U_PI;
            v3 p = vadd(apex, vadd(vmul(d, len * f), vadd(vmul(s, r * f * cosf(th)), vmul(u, r * f * sinf(th)))));
            cm_vertex(m, p, V3(0, 1, 0), C4(c.r * a, c.g * a, c.b * a, 1));
        }
    }
    for (int j = 0; j < R; j++)
        for (int i = 0; i < S; i++) {
            unsigned a = b + (unsigned)(j * (S + 1) + i);
            cm_quad(m, a, a + 1, a + S + 2, a + S + 1);
        }
}

static int clock_init(int level)
{
    level_ = level;
    train_layout();
    build_train();
    build_pendulum();
    build_static();
    build_orrery();
    build_dial();
    build_floor();
    build_rose();
    struct cmesh m = { 0 };
    cm_surface(&m, 24, 8, jar_fn, NULL);
    jar_buf = cg_upload(&m);
    cm_free(&m);
    beam_cone(&m, L0, L0AT, 18.f, C3(1.f, .85f, .6f), .09f);
    beam_cone(&m, L1, L1AT, 18.f, C3(1.f, .62f, .32f), .07f);
    beam_buf = cg_upload(&m);
    cm_free(&m);
    return 0;
}

/* ---- draw -------------------------------------------------------------------------------------------------------- */
static void set_lights(void)
{
    v3 d0 = vunit(vsub(L0AT, L0)), d1 = vunit(vsub(L1AT, L1));
    const GLfloat p0[4] = { L0.x, L0.y, L0.z, 1 }, s0[3] = { d0.x, d0.y, d0.z };
    const GLfloat p1[4] = { L1.x, L1.y, L1.z, 1 }, s1[3] = { d1.x, d1.y, d1.z };
    const GLfloat p2[4] = { -.35f, .55f, -.75f, 0 };
    const GLfloat p3[4] = { JAR.x, 3.05f, JAR.z, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, p0), glLightfv(GL_LIGHT0, GL_SPOT_DIRECTION, s0);
    glLightfv(GL_LIGHT1, GL_POSITION, p1), glLightfv(GL_LIGHT1, GL_SPOT_DIRECTION, s1);
    v3 d7 = vunit(vsub(L7AT, L7));
    const GLfloat p7[4] = { L7.x, L7.y, L7.z, 1 }, s7[3] = { d7.x, d7.y, d7.z };
    glLightfv(GL_LIGHT7, GL_POSITION, p7), glLightfv(GL_LIGHT7, GL_SPOT_DIRECTION, s7);
    glLightfv(GL_LIGHT2, GL_POSITION, p2);
    glLightfv(GL_LIGHT3, GL_POSITION, p3);
    for (int k = 0; k < 2; k++) {
        const GLfloat p[4] = { LAMP[k].x, LAMP[k].y, LAMP[k].z + .5f, 1 };
        glLightfv(GL_LIGHT4 + k, GL_POSITION, p);
    }
}
static void setup_lights(void)
{
    const GLfloat d0[4] = { 1.25f, 1.05f, .8f, 1 }, sp0[4] = { 1.f, .95f, .85f, 1 };
    const GLfloat d7[4] = { .85f, .7f, .5f, 1 }, sp7[4] = { 1.f, .9f, .7f, 1 };
    const GLfloat d1[4] = { .9f, .55f, .3f, 1 }, sp1[4] = { 1.f, .7f, .45f, 1 };
    const GLfloat d2[4] = { .16f, .22f, .38f, 1 }, sp2[4] = { .35f, .45f, .7f, 1 };
    const GLfloat d3[4] = { 1.f, .62f, .28f, 1 };
    const GLfloat amb[4] = { .07f, .065f, .075f, 1 }, zero[4] = { 0, 0, 0, 1 };
    glEnable(GL_LIGHTING);
    for (int i = 0; i < 6; i++)
        glEnable(GL_LIGHT0 + i);
    glEnable(GL_LIGHT7);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, d0), glLightfv(GL_LIGHT0, GL_SPECULAR, sp0), glLightfv(GL_LIGHT0, GL_AMBIENT, zero);
    glLightf(GL_LIGHT0, GL_SPOT_CUTOFF, 24.f), glLightf(GL_LIGHT0, GL_SPOT_EXPONENT, 5.f);
    glLightf(GL_LIGHT0, GL_QUADRATIC_ATTENUATION, .0003f);
    glLightfv(GL_LIGHT7, GL_DIFFUSE, d7), glLightfv(GL_LIGHT7, GL_SPECULAR, sp7), glLightfv(GL_LIGHT7, GL_AMBIENT, zero);
    glLightf(GL_LIGHT7, GL_SPOT_CUTOFF, 28.f), glLightf(GL_LIGHT7, GL_SPOT_EXPONENT, 8.f);
    glLightf(GL_LIGHT7, GL_QUADRATIC_ATTENUATION, .0008f);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, d1), glLightfv(GL_LIGHT1, GL_SPECULAR, sp1), glLightfv(GL_LIGHT1, GL_AMBIENT, zero);
    glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, 26.f), glLightf(GL_LIGHT1, GL_SPOT_EXPONENT, 10.f);
    glLightf(GL_LIGHT1, GL_QUADRATIC_ATTENUATION, .001f);
    glLightfv(GL_LIGHT2, GL_DIFFUSE, d2), glLightfv(GL_LIGHT2, GL_SPECULAR, sp2), glLightfv(GL_LIGHT2, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT3, GL_DIFFUSE, d3), glLightfv(GL_LIGHT3, GL_SPECULAR, d3), glLightfv(GL_LIGHT3, GL_AMBIENT, zero);
    glLightf(GL_LIGHT3, GL_QUADRATIC_ATTENUATION, .45f);
    const GLfloat d4[4] = { 1.f, .7f, .4f, 1 };
    for (int k = 0; k < 2; k++) {
        glLightfv(GL_LIGHT4 + k, GL_DIFFUSE, d4), glLightfv(GL_LIGHT4 + k, GL_SPECULAR, d4), glLightfv(GL_LIGHT4 + k, GL_AMBIENT, zero);
        glLightf(GL_LIGHT4 + k, GL_LINEAR_ATTENUATION, .05f), glLightf(GL_LIGHT4 + k, GL_QUADRATIC_ATTENUATION, .03f);
    }
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, zero);
}
/* The lights that reach a part (each enabled light costs transform time at every vertex): the orrery light only
 * near the orrery, only the moon and the lamps on the walls. */
enum { LS_ALL = 0xBF, LS_MACHINE = 0xB7, LS_WALL = 0x34 };
static void use_lights(unsigned mask)
{
    for (int i = 0; i < 8; i++)
        if (mask & (1u << i))
            glEnable(GL_LIGHT0 + i);
        else
            glDisable(GL_LIGHT0 + i);
}
static void metal_on(void)
{
    const GLfloat ms[4] = { 1.f, .95f, .85f, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, ms);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 22.f);
}
static void spec_off(void)
{
    const GLfloat zero[4] = { 0, 0, 0, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, zero);
}

/* the machine and the hall: gears, pendulum, frame, pillars, windows, orrery (mirror: cull the mirrored centers) */
static void draw_machine(const struct cam *cam, float t, int mirror)
{
    float ga = great_angle(t), pa = pendulum_angle(t), my = mirror ? -1.f : 1.f;
    use_lights(LS_MACHINE);
    metal_on();
    for (int a = 0; a < nax; a++) {
        if (s_outside(cam, V3(ax[a].x, ax[a].y * my, 0), ax[a].r + .5f, 1.25f, ZFAR))
            continue;
        glPushMatrix();
        glTranslatef(ax[a].x, ax[a].y, 0);
        glRotatef(ga * ax[a].ratio * 180.f / U_PI, 0, 0, 1);
        cg_draw(mirror ? &ax_mir[a] : &ax_buf[a]);
        glPopMatrix();
    }
    glPushMatrix();
    glTranslatef(PIVOT.x, PIVOT.y, PIVOT.z);
    glRotatef(pa, 0, 0, 1);
    cg_draw(&pend_buf);
    glPopMatrix();
    /* the dial and its hands: seconds tick with the escapement, the time starts at 10:08 */
    float e = ticks(t), sec = 6.f * e, mn = 6.f * (8.f + e / 60.f), hr = 30.f * (10.f + (8.f + e / 60.f) / 60.f);
    const float ang[3] = { hr, mn, sec };
    glPushMatrix();
    glTranslatef(G0.x, G0.y, 0);
    cg_draw(&dial_buf);
    for (int k = 0; k < 3; k++) {
        glPushMatrix();
        glRotatef(-ang[k], 0, 0, 1);
        cg_draw(&hand_buf[k]);
        glPopMatrix();
    }
    glPopMatrix();
    cg_draw(mirror ? &frame_mir : &frame_buf);     /* in the mirror only the posts of the frame, no plinth (fill) */
    use_lights(LS_ALL);
    cg_draw(&stand_buf);
    if (!s_outside(cam, V3(JAR.x, 2.5f * my, JAR.z), 1.6f, 1.25f, ZFAR))
        for (int p = 0; p < 4; p++) {
            glPushMatrix();
            glTranslatef(JAR.x, JAR.y, JAR.z);
            glRotatef(orb_w[p] * t + (float)p * 77.f, 0, 1, 0);
            cg_draw(&planet_buf[p]);
            glPopMatrix();
        }
    spec_off();
    glShadeModel(GL_FLAT);
    cg_draw(&stand_flat);
    use_lights(LS_MACHINE);
    if (!mirror)
        cg_draw(&flat_buf);
    use_lights(LS_WALL);
    int vis[4];
    for (int k = 0; k < 4; k++) {
        m4 r = m4_rot((float)k * 90.f, 0, 1, 0);
        v3 c = m4_point(r, V3(0, 7.f * my, -HALL));
        vis[k] = !s_outside(cam, c, 19.f, 1.25f, ZFAR);
        if (vis[k])
            cg_draw(&wall_flat[k]);
    }
    glShadeModel(GL_SMOOTH);
    glDisable(GL_LIGHTING), glDisable(GL_FOG);
    for (int k = 0; k < 4; k++)
        if (vis[k])
            cg_draw(&wall_win[k]);
    glPushMatrix();
    glTranslatef(JAR.x, JAR.y, JAR.z);
    cg_draw(&sun_buf);
    glPopMatrix();
    glEnable(GL_LIGHTING), glEnable(GL_FOG);
    use_lights(LS_ALL);
}

/* dust in the cone of the key light: small additive squares that drift slowly (only sines of t, no state) */
static void dust(const struct cam *cam, float t)
{
    enum { N = 110 };
    static GLfloat p[N * 4 * 3];
    static GLubyte c[N * 4 * 4];
    static GLushort ix[N * 6];
    v3 d = vunit(vsub(L0AT, L0)), sx = vunit(vcross(d, V3(0, 0, 1))), sy = vcross(sx, d);
    float len = L0.y / -d.y, r = tanf(16.f * U_PI / 180.f);
    for (int i = 0; i < N; i++) {
        float h1 = u_hash2(i, 1), h2 = u_hash2(i, 2), h3 = u_hash2(i, 3), h4 = u_hash2(i, 4);
        float f = .3f + .55f * h1 + .025f * sinf(t * (.11f + .1f * h2) + 6.3f * h3);
        float th = 6.3f * h3 + .3f * sinf(t * (.05f + .06f * h4) + 6.3f * h1), rr = sqrtf(h2) * .85f * r * f * len;
        v3 q = vadd(L0, vadd(vmul(d, len * f), vadd(vmul(sx, rr * cosf(th)), vmul(sy, rr * sinf(th)))));
        q.y += .25f * sinf(t * (.07f + .05f * h1) + 6.3f * h4);
        float sz = .018f + .022f * h4, b = (.25f + .75f * u_sat(.5f + .5f * sinf(t * (.6f + 1.4f * h2) + 6.3f * h1))) * (1.15f - f);
        v3 a = vmul(cam->right, sz), u = vmul(cam->up, sz);
        v3 v[4] = { vsub(vsub(q, a), u), vsub(vadd(q, a), u), vadd(vadd(q, a), u), vadd(vsub(q, a), u) };
        for (int k = 0; k < 4; k++) {
            GLfloat *pp = p + (i * 4 + k) * 3;
            GLubyte *cc = c + (i * 4 + k) * 4;
            pp[0] = v[k].x, pp[1] = v[k].y, pp[2] = v[k].z;
            cc[0] = (GLubyte)(u_sat(b) * 255), cc[1] = (GLubyte)(u_sat(b * .86f) * 255), cc[2] = (GLubyte)(u_sat(b * .62f) * 255), cc[3] = 255;
        }
        GLushort o = (GLushort)(i * 4);
        GLushort *x = ix + i * 6;
        x[0] = o, x[1] = (GLushort)(o + 1), x[2] = (GLushort)(o + 2), x[3] = o, x[4] = (GLushort)(o + 2), x[5] = (GLushort)(o + 3);
    }
    glVertexPointer(3, GL_FLOAT, 0, p);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
    glDrawElements(GL_TRIANGLES, N * 6, GL_UNSIGNED_SHORT, ix);
}

static void clock_draw(double td, int w, int h)
{
    float t = (float)td;
    const GLfloat dark[4] = { .018f, .016f, .02f, 1 };
    /* the camera: a slow swing in front of the machine; it comes closer and lower in the middle of the swing */
    float sw = sinf(2 * U_PI * t / 64.f), ph = U_PI * .5f + .95f * sw;
    float close = .5f + .5f * cosf(2 * U_PI * t / 26.f), side = fabsf(sw);
    float rad = 17.5f - 7.5f * close * (1.f - .6f * side), hy = 3.4f + 4.6f * (.5f + .5f * sinf(2 * U_PI * t / 37.f + 1.f)) * (1.f - .4f * close);
    v3 eye = V3(rad * cosf(ph), hy, rad * sinf(ph) + .5f);
    v3 at = V3(1.8f * sinf(2 * U_PI * t / 45.f), 4.6f + 1.2f * sinf(2 * U_PI * t / 31.f), 0);
    float roll = 3.f * sinf(2 * U_PI * t / 23.f);

    glViewport(0, 0, w, h);
    glClearColor(dark[0], dark[1], dark[2], 1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    struct cam cam = s_camera_roll(eye, at, roll, 56.f, ZNEAR, ZFAR, w, h);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glShadeModel(GL_SMOOTH);
    glEnable(GL_COLOR_MATERIAL);
    setup_lights();
    set_lights();
    glEnable(GL_FOG);
    glFogf(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 14.f);
    glFogf(GL_FOG_END, 44.f);
    glFogfv(GL_FOG_COLOR, dark);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_NORMAL_ARRAY), glEnableClientState(GL_COLOR_ARRAY);

    /* 1. the mirrored machine. No stencil mask is needed: the camera is inside the hall above the floor, and all of
     * the mirrored hall lies below the floor and inside its edges, so the floor covers every pixel of it. */
    glPushMatrix();
    glScalef(1, -1, 1);
    glFrontFace(GL_CW);
    set_lights();
    draw_machine(&cam, t, 1);
    glFrontFace(GL_CCW);
    glPopMatrix();
    set_lights();

    /* 2. the polished floor over the mirror image; it sets the stencil for the shadow */
    const GLfloat fs[4] = { .7f, .64f, .55f, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, fs);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 22.f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    for (int i = 0; i < 16; i++)
        if (!s_outside(&cam, floor_ch[i].c, floor_ch[i].r, 1.25f, ZFAR))
            cg_draw(&floor_ch[i].b);
    glDisable(GL_BLEND);
    if (!s_outside(&cam, ROSE, 2.2f, 1.25f, ZFAR)) {   /* the inlay: opaque, in the plane of the floor */
        metal_on();
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-1.f, -2.f);
        cg_draw(&rose_buf);
        glDisable(GL_POLYGON_OFFSET_FILL);
    }
    glEnable(GL_BLEND);
    glDisable(GL_STENCIL_TEST);
    spec_off();

    /* 3. the shadow of the key light: each floor pixel darkened once (one alpha for the whole shadow) */
    const GLfloat sm[16] = { L0.y, 0, 0, 0, -L0.x, 0, -L0.z, -1, 0, 0, L0.y, 0, 0, 0, 0, L0.y };
    float ga = great_angle(t);
    glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE);
    glDisableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
    glColor4f(0, 0, 0, .62f);
    glPushMatrix();
    glMultMatrixf(sm);
    for (int a = 0; a < nax; a++) {
        if (level_ == 1 && ax[a].r < .8f)
            continue;
        glPushMatrix();
        glTranslatef(ax[a].x, ax[a].y, 0);
        glRotatef(ga * ax[a].ratio * 180.f / U_PI, 0, 0, 1);
        cg_draw(&ax_sil[a]);
        glPopMatrix();
    }
    glTranslatef(PIVOT.x, PIVOT.y, PIVOT.z);
    glRotatef(pendulum_angle(t), 0, 0, 1);
    cg_draw(&pend_sil);
    glPopMatrix();
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST), glEnable(GL_CULL_FACE), glEnable(GL_LIGHTING), glEnable(GL_FOG);
    glEnableClientState(GL_COLOR_ARRAY), glEnableClientState(GL_NORMAL_ARRAY);

    /* 4. the machine */
    draw_machine(&cam, t, 0);

    /* 5. the glass jar: inner wall, then outer wall, two-sided light, premultiplied blending */
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    const GLfloat gs[4] = { 1.f, 1.f, 1.f, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, gs);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 60.f);
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 1);
    glPushMatrix();
    glTranslatef(JAR.x, JAR.y, JAR.z);
    glCullFace(GL_FRONT);
    cg_draw(&jar_buf);
    glCullFace(GL_BACK);
    cg_draw(&jar_buf);
    glPopMatrix();
    glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 0);
    spec_off();

    /* 6. the light cones (additive; they fade out when the camera comes close, as they would cover the whole picture:
     * the fade is a light from +y on the normals +y of the cone, its diffuse color the strength) and the glows */
    glBlendFunc(GL_ONE, GL_ONE);
    float fade = u_step(11.5f, 15.f, rad);
    if (fade > .02f) {
        const GLfloat up[4] = { 0, 1, 0, 0 }, k[4] = { fade, fade, fade, 1 }, zero[4] = { 0, 0, 0, 1 };
        for (int i = 0; i < 6; i++)
            glDisable(GL_LIGHT0 + i);
        glDisable(GL_LIGHT7);
        glEnable(GL_LIGHT6);
        glLightfv(GL_LIGHT6, GL_POSITION, up), glLightfv(GL_LIGHT6, GL_DIFFUSE, k);
        glLightfv(GL_LIGHT6, GL_AMBIENT, zero), glLightfv(GL_LIGHT6, GL_SPECULAR, zero);
        glLightModelfv(GL_LIGHT_MODEL_AMBIENT, zero);
        cg_draw(&beam_buf);
        glDisable(GL_LIGHT6);
    }
    glDisable(GL_LIGHTING), glDisable(GL_CULL_FACE);
    glDisableClientState(GL_NORMAL_ARRAY);
    glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    s_glow_begin();
    dust(&cam, t);
    s_glow(&cam, V3(JAR.x, 3.05f, JAR.z), .75f, C4(1.f, .55f, .18f, .7f));
    s_glow(&cam, L1, 1.2f, C4(1.f, .7f, .4f, .9f));
    for (int k = 0; k < 2; k++)
        s_glow(&cam, LAMP[k], 1.1f, C4(1.f, .7f, .35f, .8f));
    s_glow(&cam, L0, 2.f, C4(1.f, .85f, .6f, .9f));
    s_glow(&cam, L7, 1.2f, C4(1.f, .8f, .5f, .9f));
    s_glow_end();

    glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_VERTEX_ARRAY), glDisableClientState(GL_NORMAL_ARRAY), glDisableClientState(GL_COLOR_ARRAY);
    glDisable(GL_FOG), glDisable(GL_LIGHTING), glDisable(GL_COLOR_MATERIAL), glDisable(GL_CULL_FACE), glDisable(GL_BLEND);
    for (int i = 0; i < 8; i++)
        glDisable(GL_LIGHT0 + i);
    glLightf(GL_LIGHT0, GL_SPOT_CUTOFF, 180.f), glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, 180.f), glLightf(GL_LIGHT7, GL_SPOT_CUTOFF, 180.f);
    glDepthMask(GL_TRUE);
}

static void clock_fini(void)
{
    for (int a = 0; a < nax; a++)
        g_free(&ax_buf[a]), g_free(&ax_mir[a]), g_free(&ax_sil[a]);
    for (int i = 0; i < 16; i++)
        g_free(&floor_ch[i].b);
    for (int p = 0; p < 4; p++)
        g_free(&planet_buf[p]), g_free(&wall_flat[p]), g_free(&wall_win[p]);
    g_free(&pend_buf), g_free(&pend_sil), g_free(&frame_buf), g_free(&frame_mir), g_free(&flat_buf), g_free(&jar_buf), g_free(&stand_buf), g_free(&stand_flat);
    g_free(&beam_buf), g_free(&sun_buf), g_free(&dial_buf), g_free(&rose_buf);
    for (int k = 0; k < 3; k++)
        g_free(&hand_buf[k]);
}

const struct gltest gltest_clock = { "clock", "clockwork in a dark hall: meshing procedural gears, pendulum and escapement, mirror floor (glScalef -1, GL_CW), stencil planar shadow (GL_EQUAL, GL_INCR), spot lights with cutoff and exponent, specular metal, GL_FLAT stone and GL_SMOOTH metal, glass jar with two-sided light and premultiplied blending, additive light cones, dust and glows, GL_FOG linear; skeleton dial with ticking hands, beat scale, jewels, brass compass rose (polygon offset)", 3, clock_init, clock_draw, clock_fini };
