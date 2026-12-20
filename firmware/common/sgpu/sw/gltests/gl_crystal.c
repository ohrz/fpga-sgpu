/* "crystal": a cave with a lake, groups of glowing crystals on its shore and a great one on an island, lit by seven
 * colored will-o'-the-wisps. Pure OpenGL ES 1.1, no textures.
 *
 *   cave         a faceted shell (flat normals for each face) displaced by noise, a faceted floor with the basin of the
 *                lake and an island, stalagmites and stalactites; painted rock (strata, minerals) with the colored light
 *                of the crystals baked into the colors; in sectors, and the scene draws only the sectors in the view
 *   wisps        seven positional lights (GL_POSITION w = 1) with GL_CONSTANT, GL_LINEAR and GL_QUADRATIC_ATTENUATION
 *                float through the cave; each one has an additive glow disc
 *   lake         a mirror: the floor has a hole where the lake is deep; the crystals, the stalactites above the lake
 *                and the glows are drawn mirrored below it (glScalef(1, -1, 1), GL_CW, the lights set again), then the
 *                water is blended over them: lit, with a strong specular part, and its normals move in every frame
 *                (vertex arrays of the scene program)
 *   crystals     hexagonal prisms with flat facets: an opaque glowing core, and around it the glass with a strong
 *                specular part (GL_SHININESS 90) and a colored GL_EMISSION that breathes, blended after the opaque
 *                parts from far to near (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, one alpha for each triangle)
 *   gems         clusters of small opaque crystals on the walls: glossy, with an emission that breathes
 *   sparks       stars that flash at the tips of the crystals, motes of dust that take the color of the wisp that
 *                passes, drops that fall from the ceiling and their rings on the water; additive
 *   fog          GL_FOG GL_EXP in a dark blue
 * Four camera shots with hard cuts in a period of 80 s: an arc around the lake, low over the water, around the island,
 * a spiral down from the ceiling. Level 1, 2, 3: finer cave and floor, more crystals. */
#include "gl_show.h"
#include "gltests.h"

#define NW 7                        /* wisps */
#define NG 6                        /* groups of crystals */
#define MAXP 10                     /* the most prisms of a group */
#define CR 21.f                     /* the radius of the cave */
#define CH 11.f                     /* the height of the cave */
#define WL (-.5f)                   /* the level of the lake */
#define LR 8.2f                     /* about the radius of the lake */
#define PERIOD 80.f                 /* of the camera */
#define ZFAR 60.f
#define NSEC 76                     /* parts of the cave: 24 of the shell, 36 of the floor, 16 of the stalactites */
#define NHANG 4                     /* parts of the mirror set */
#define NGEM 12                     /* parts of the gems on the walls */
#define WN 21                       /* points of the water grid on a side */
#define NMOTE 48                    /* motes of dust */
#define NDRIP 6                     /* places where drops fall into the lake */
#define NPATH 320                   /* samples of the camera path */

/* a part of the scene with its sphere. The parts are small and compact: the scene draws only those in the view, and a
 * draw call that crosses the near plane of the camera costs the driver CPU time for each of its triangles. */
struct part { struct gbuf g; v3 c; float r; };
static struct gbuf glass[NG], core[NG];
static struct part sec[NSEC], hang[NHANG], gem[NGEM];
static const col gcol[NG] = { { .25f, .85f, 1.f, 1 }, { .95f, .3f, 1.f, 1 }, { .3f, 1.f, .55f, 1 },
                             { 1.f, .55f, .15f, 1 },
                              { .45f, .5f, 1.f, 1 }, { 1.f, .25f, .45f, 1 } };
static const col wcol[NW] = { { .3f, .8f, 1.f, 1 }, { 1.f, .35f, .9f, 1 }, { 1.f, .65f, .2f, 1 }, { .35f, 1.f, .5f, 1 },
                              { .5f, .45f, 1.f, 1 }, { 1.f, .3f, .3f, 1 }, { .9f, .95f, .6f, 1 } };
static const float gp[NG][2] = { { 0, 0 }, { -8.4f, -5.4f }, { 6.2f, -7.9f }, { 9.2f, 4.f }, { -3.5f, 9.4f },
                                { -18.f, 3.f } };
static v3 gpos[NG], tip[NG * MAXP], path[NPATH], drip[NDRIP];
static float gscale[NG];
static int ntip, tipg[NG * MAXP];
static GLfloat wpos[WN * WN * 3], wnrm[WN * WN * 3];
static GLubyte wcl[WN * WN * 4];
static uint16_t wix[(WN - 1) * (WN - 1) * 6];
static unsigned nwix;

/* ---- helpers ----------------------------------------------------------------------------------------------------- */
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
static void lit(int on)                                            /* lit with fog and normals, or plain colors */
{
    if (on)
        glEnable(GL_LIGHTING), glEnable(GL_FOG), glEnableClientState(GL_NORMAL_ARRAY);
    else
        glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisableClientState(GL_NORMAL_ARRAY);
}
static void utri(GLfloat *p, GLubyte *g, int *n, v3 a, v3 b, v3 c, col k)
{
    const GLfloat q[9] = { a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z };
    memcpy(p + *n * 9, q, sizeof q);
    for (int i = 0; i < 3; i++) {
        GLubyte *o = g + *n * 12 + i * 4;
        o[0] = (GLubyte)(255.f * u_sat(k.r)), o[1] = (GLubyte)(255.f * u_sat(k.g)), o[2] = (GLubyte)(255.f * u_sat(k.b));
        o[3] = 255;
    }
    ++*n;
}

/* ---- the camera -------------------------------------------------------------------------------------------------- */
static void cam_path(float t, v3 *eye, v3 *at, float *roll)
{
    float u = fmodf(t, PERIOD), f, a, r;
    if (u < 22.f) {                                                /* an arc around the lake */
        f = u / 22.f, a = .5f + 1.9f * f, r = 13.2f;
        *eye = V3(r * cosf(a), 3.2f + .8f * f, r * sinf(a)), *at = V3(0, 1.4f, 0), *roll = 2.f * sinf(f * 5.f);
    } else if (u < 40.f) {                                         /* low over the water, past the island */
        f = (u - 22.f) / 18.f, a = 2.f * f - 1.f;
        *eye = V3(u_mix(-11.5f, 2.5f, f), WL + .6f + 1.3f * a * a, u_mix(4.5f, -10.f, f));
        *at = V3(0, 1.3f + .8f * f, 0), *roll = -3.f + 6.f * f;
    } else if (u < 58.f) {                                         /* around the island, rising */
        f = (u - 40.f) / 18.f, a = 2.2f - 1.7f * f, r = 6.9f - .5f * f;
        *eye = V3(r * cosf(a), .5f + 3.f * f, r * sinf(a)), *at = V3(0, 2.6f + .8f * f, 0), *roll = 2.f * sinf(f * 4.f);
    } else {                                                       /* a spiral down from the ceiling */
        f = (u - 58.f) / 22.f, a = 3.5f + 1.8f * f, r = 13.2f;
        *eye = V3(r * cosf(a), 4.4f - 1.8f * f, r * sinf(a)), *at = V3(0, .4f, 0), *roll = -2.f * sinf(f * 4.f);
    }
}
static float path_dist(float x, float z)                           /* from the camera path, seen from above */
{
    float d = 1e9f;
    for (int i = 0; i < NPATH; i++)
        d = fminf(d, (path[i].x - x) * (path[i].x - x) + (path[i].z - z) * (path[i].z - z));
    return sqrtf(d);
}

/* ---- the cave ---------------------------------------------------------------------------------------------------- */
static float floor_h(float x, float z)
{
    float r = sqrtf(x * x + z * z), n = u_fbm2(x * .13f + 4.f, z * .13f, 3), m = u_noise2(x * .21f + 9.f, z * .21f + 2.f);
    float h = -.4f + .9f * n + 6.f * u_step(CR * .72f, CR * 1.02f, r) * (.6f + .4f * n);
    h = u_mix(h, WL - .9f - .4f * n, 1.f - u_step(LR - 1.3f, LR + .9f, r + 1.8f * (m - .5f)));   /* the basin */
    return u_mix(h, WL + .12f + .28f * n, 1.f - u_step(2.9f, 4.4f, r));                             /* the island */
}
static v3 shell_pt(float a, float e)
{
    v3 d = V3(cosf(a) * cosf(e), sinf(e), sinf(a) * cosf(e));
    float n = u_noise3(d.x * 2.5f + 3.f, d.y * 2.5f, d.z * 2.5f) * .7f + u_noise3(d.x * 6.f, d.y * 6.f, d.z * 6.f) * .3f;
    float k = .82f + .36f * n;
    return V3(d.x * CR * k, d.y * CH * (.85f + .3f * n) - .5f, d.z * CR * k);
}
static float ceil_h(float x, float z)                              /* the height of the shell above a point */
{
    float a = atan2f(z, x), r = sqrtf(x * x + z * z), lo = 0, hi = U_PI * .5f;
    for (int i = 0; i < 24; i++) {
        float e = .5f * (lo + hi);
        v3 p = shell_pt(a, e);
        if (p.x * p.x + p.z * p.z > r * r)
            lo = e;
        else
            hi = e;
    }
    return shell_pt(a, .5f * (lo + hi)).y;
}
/* the colored light of the groups of crystals on a surface near them, as a factor of its color */
static col glow_col(col c, v3 p)
{
    for (int g = 0; g < NG; g++) {
        float rad = 5.5f * gscale[g], dx = p.x - gpos[g].x, dz = p.z - gpos[g].z, d = sqrtf(dx * dx + dz * dz),
            dy = p.y - gpos[g].y;
        if (d >= rad || dy >= 3.f)
            continue;
        float f = 1.1f * (1.f - powf(d / rad, 1.6f)) * u_sat(1.f - dy / 3.f);
        c.r *= 1.f + gcol[g].r * f, c.g *= 1.f + gcol[g].g * f, c.b *= 1.f + gcol[g].b * f;
    }
    return c;
}
static col rock_col(v3 p, v3 n)
{
    float s = .5f + .5f * sinf(p.y * 2.3f + 3.f * u_noise2(p.x * .2f, p.z * .2f)),
        g = u_noise3(p.x * .5f, p.y * .5f, p.z * .5f);
    col c = c_mix(C3(.13f, .13f, .17f), C3(.30f, .27f, .30f), .55f * s + .45f * g);
    float v = u_noise3(p.x * 1.3f + 7.f, p.y * 1.3f, p.z * 1.3f);
    if (v > .72f)
        c = C3(.40f, .26f, .52f);                                  /* amethyst veins */
    else if (v < .2f)
        c = C3(.12f, .13f, .17f);
    if (n.y > .75f)
        c = c_mix(c, C3(.26f, .24f, .26f), .5f);                   /* dust on flat ground */
    return c;
}
static void facet(struct cmesh *m, v3 a, v3 b, v3 c, col ca, col cb, col cc)
{
    v3 n = vunit(vcross(vsub(b, a), vsub(c, a)));
    unsigned i = cm_vertex(m, a, n, glow_col(ca, a));
    cm_vertex(m, b, n, glow_col(cb, b)), cm_vertex(m, c, n, glow_col(cc, c));
    cm_tri(m, i, i + 1, i + 2);
}
static int sec_shell(v3 p, int upper)
{
    int a = (int)((atan2f(p.z, p.x) + U_PI) / (2 * U_PI) * 12.f);
    return (a < 0 ? 0 : a > 11 ? 11 : a) + 12 * upper;
}
static int sec_floor(v3 p)
{
    int i = (int)u_clamp((p.x + 22.f) / 44.f * 6.f, 0, 5.f), j = (int)u_clamp((p.z + 22.f) / 44.f * 6.f, 0, 5.f);
    return 24 + j * 6 + i;
}
static int sec_ceil(v3 p)
{
    int i = (int)u_clamp((p.x + 17.f) / 34.f * 4.f, 0, 3.f), j = (int)u_clamp((p.z + 17.f) / 34.f * 4.f, 0, 3.f);
    return 60 + j * 4 + i;
}
static struct part part_upload(struct cmesh *m)                   /* and free the mesh */
{
    struct part q;
    v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
    for (unsigned i = 0; i < m->nv; i++) {
        const float *p = m->v[i].p;
        lo = V3(fminf(lo.x, p[0]), fminf(lo.y, p[1]), fminf(lo.z, p[2]));
        hi = V3(fmaxf(hi.x, p[0]), fmaxf(hi.y, p[1]), fmaxf(hi.z, p[2]));
    }
    q.c = vmul(vadd(lo, hi), .5f), q.r = m->nv ? .5f * sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) : -1.f;
    q.g = cg_upload(m);
    cm_free(m);
    return q;
}
static void parts_draw(const struct cam *cam, const struct part *q, int n, int mirror)
{
    for (int i = 0; i < n; i++) {
        v3 c = q[i].c;
        if (mirror)
            c.y = 2 * WL - c.y;
        if (q[i].r > 0 && !s_outside(cam, c, q[i].r, 1.25f, ZFAR))
            cg_draw(&q[i].g);
    }
}
/* kind 0: the shell (seen from inside), kind 1: the floor (not where it is deep below the water) */
static void add_grid_facets(struct cmesh *sm, v3 *g, int nu, int nv, int kind, float rmax)
{
    for (int j = 0; j < nv; j++)
        for (int i = 0; i < nu; i++) {
            v3 a = g[j * (nu + 1) + i], b = g[j * (nu + 1) + i + 1], c = g[(j + 1) * (nu + 1) + i],
                d = g[(j + 1) * (nu + 1) + i + 1];
            if (fminf(fminf(a.x * a.x + a.z * a.z, b.x * b.x + b.z * b.z),
                      fminf(c.x * c.x + c.z * c.z, d.x * d.x + d.z * d.z)) > rmax * rmax)
                continue;                                         /* outside of the shell: hidden */
            v3 t1[3] = { a, c, d }, t2[3] = { a, d, b };
            if (!kind)
                t1[1] = d, t1[2] = c, t2[1] = b, t2[2] = d;
            for (int k = 0; k < 2; k++) {
                v3 *t = k ? t2 : t1, n = vunit(vcross(vsub(t[1], t[0]), vsub(t[2], t[0]))),
                    cen = vmul(vadd(vadd(t[0], t[1]), t[2]), 1.f / 3);
                if (kind && fmaxf(fmaxf(t[0].y, t[1].y), t[2].y) < WL - .12f)
                    continue;                                     /* the mirror image is seen here */
                col cc = rock_col(cen, n);
                facet(&sm[kind ? sec_floor(cen) : sec_shell(cen, j >= nv / 2)], t[0], t[1], t[2], cc, c_mul(cc, .92f),
                      c_mul(cc, 1.06f));
            }
        }
}
static void add_spike(struct cmesh *m, v3 base, float r, float len, float dir, uint32_t *sd)
{
    /* a faceted cone (stalagmite dir = 1, stalactite dir = -1) with a slight bend */
    enum { S = 7 };
    v3 ring[3][S];
    float bx = (u_rnd(sd) - .5f) * .3f * len, bz = (u_rnd(sd) - .5f) * .3f * len;
    for (int k = 0; k < 3; k++) {
        float f = (float)k / 3.f, rr = r * (1.f - f * .55f) * (k ? 1.f : 1.1f);
        for (int i = 0; i < S; i++) {
            float a = ((float)i + u_rnd(sd) * .4f) / S * 2 * U_PI;
            ring[k][i] = vadd(base, V3(rr * cosf(a) + bx * f * f, dir * len * f * .8f, rr * sinf(a) + bz * f * f));
        }
    }
    v3 tp = vadd(base, V3(bx, dir * len, bz));
    col c = c_mix(C3(.30f, .28f, .30f), C3(.45f, .42f, .44f), u_rnd(sd));
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < S; i++) {
            int i1 = (i + 1) % S;
            v3 a = ring[k][i], b = ring[k][i1];
            col cc = c_mul(c, .8f + .25f * (float)k / 2.f);
            if (k < 2) {
                v3 cq = ring[k + 1][i], d = ring[k + 1][i1];
                if (dir > 0)
                    facet(m, a, b, d, cc, cc, cc), facet(m, a, d, cq, cc, cc, cc);
                else
                    facet(m, a, d, b, cc, cc, cc), facet(m, a, cq, d, cc, cc, cc);
            } else if (dir > 0)
                facet(m, a, b, tp, cc, cc, c_mul(c, 1.1f));
            else
                facet(m, a, tp, b, cc, c_mul(c, 1.1f), cc);
        }
}
static void build_cave(int level)
{
    static struct cmesh sm[NSEC], hm[NHANG];
    int nu = level == 1 ? 64 : level == 2 ? 84 : 104, nv = level == 1 ? 20 : level == 2 ? 24 : 28;
    v3 *g = (v3 *)malloc((size_t)((nu + 1) * (nv + 1)) * sizeof *g);
    /* the shell: seen from inside */
    for (int j = 0; j <= nv; j++)
        for (int i = 0; i <= nu; i++)
            g[j * (nu + 1) + i] = shell_pt((float)(i % nu) / (float)nu * 2 * U_PI,
                                           ((float)j / (float)nv * 1.04f - .04f) * U_PI * .5f);
    add_grid_facets(sm, g, nu, nv, 0, 1e9f);
    free(g);
    /* the floor */
    int nf = level == 1 ? 40 : level == 2 ? 50 : 60;
    g = (v3 *)malloc((size_t)((nf + 1) * (nf + 1)) * sizeof *g);
    for (int j = 0; j <= nf; j++)
        for (int i = 0; i <= nf; i++) {
            float x = ((float)i / (float)nf * 2 - 1) * CR * 1.05f, z = ((float)j / (float)nf * 2 - 1) * CR * 1.05f;
            g[j * (nf + 1) + i] = V3(x, floor_h(x, z), z);
        }
    add_grid_facets(sm, g, nf, nf, 1, CR * .95f);
    free(g);
    /* stalagmites (rocks in the lake stand on the water line and are in the mirror set too) and stalactites (not
     * where the camera passes, and none hangs into the view) */
    uint32_t sd = 21;
    int ns = level == 1 ? 34 : 50;
    for (int i = 0; i < ns; i++) {
        float a = u_rnd(&sd) * 2 * U_PI, r = u_rnd(&sd) < .6f ? 4.4f + 9.f * u_rnd(&sd) : 16.5f + 3.5f * u_rnd(&sd);
        float x = r * cosf(a), z = r * sinf(a), h = floor_h(x, z);
        float len = 1.2f + 2.5f * u_rnd(&sd) * u_rnd(&sd) + (r > 16.f ? 2.5f : 0);
        uint32_t s1 = sd + 77u * (unsigned)i, s2 = s1;
        int ok = path_dist(x, z) > 2.4f;
        for (int k = 0; k < NG; k++)
            ok &= (x - gpos[k].x) * (x - gpos[k].x) + (z - gpos[k].z) * (z - gpos[k].z) > 2.8f * 2.8f;
        if (ok && h < WL) {
            v3 b = V3(x, WL - .04f, z);
            add_spike(&sm[sec_floor(b)], b, .3f + .1f * len, len * .7f, 1, &s1);
            add_spike(&hm[(x > 0) + 2 * (z > 0)], b, .3f + .1f * len, len * .7f, 1, &s2);
        } else if (ok)
            add_spike(&sm[sec_floor(V3(x, 0, z))], V3(x, h - .3f, z), .35f + .12f * len, len, 1, &s1);
    }
    for (int i = 0; i < ns * 3 / 2; i++) {
        float a = u_rnd(&sd) * 2 * U_PI, r = CR * (.08f + .7f * u_rnd(&sd)), x = r * cosf(a), z = r * sinf(a);
        float len = 1.f + 3.2f * u_rnd(&sd) * u_rnd(&sd), top = ceil_h(x, z) + .3f;
        uint32_t s1 = sd + 131u * (unsigned)i, s2 = s1;
        len = fminf(len, top - 4.9f);
        if (len < .9f || path_dist(x, z) < 3.f)
            continue;
        add_spike(&sm[sec_ceil(V3(x, top, z))], V3(x, top, z), .3f + .1f * len, len, -1, &s1);
        if (r < LR + 2.f)
            add_spike(&hm[(x > 0) + 2 * (z > 0)], V3(x, top, z), .3f + .1f * len, len, -1, &s2);
    }
    for (int s = 0; s < NSEC; s++)
        sec[s] = part_upload(&sm[s]);
    for (int s = 0; s < NHANG; s++)
        hang[s] = part_upload(&hm[s]);
}

/* ---- the water --------------------------------------------------------------------------------------------------- */
static void build_water(void)
{
    static const col deep = { .06f, .11f, .19f, 1 }, shallow = { .13f, .25f, .27f, 1 };
    for (int j = 0; j < WN; j++)
        for (int i = 0; i < WN; i++) {
            int k = j * WN + i;
            float x = (float)(i - WN / 2), z = (float)(j - WN / 2);
            col c = glow_col(c_mix(shallow, deep, u_sat((WL - floor_h(x, z)) / .8f)), V3(x, WL, z));
            wpos[k * 3] = x, wpos[k * 3 + 1] = WL, wpos[k * 3 + 2] = z;
            wcl[k * 4] = (GLubyte)(255.f * u_sat(c.r)), wcl[k * 4 + 1] = (GLubyte)(255.f * u_sat(c.g));
            wcl[k * 4 + 2] = (GLubyte)(255.f * u_sat(c.b)), wcl[k * 4 + 3] = 118;
        }
    nwix = 0;
    for (int j = 0; j < WN - 1; j++)
        for (int i = 0; i < WN - 1; i++) {
            float x = (float)(i - WN / 2), z = (float)(j - WN / 2);
            if (fminf(fminf(floor_h(x, z), floor_h(x + 1, z)), fminf(floor_h(x, z + 1), floor_h(x + 1, z + 1))) > WL + .03f)
                continue;
            uint16_t a = (uint16_t)(j * WN + i), b = (uint16_t)(a + 1), c = (uint16_t)(a + WN), d = (uint16_t)(c + 1);
            wix[nwix++] = a, wix[nwix++] = c, wix[nwix++] = d, wix[nwix++] = a, wix[nwix++] = d, wix[nwix++] = b;
        }
}
static void place_drips(void)                                     /* over deep water; y: the height of the ceiling */
{
    uint32_t sd = 3;
    for (int i = 0; i < NDRIP; i++)
        for (int k = 0; k < 200; k++) {
            float a = ((float)i + u_rnd(&sd)) / NDRIP * 2 * U_PI, r = 4.6f + 2.6f * u_rnd(&sd);
            drip[i] = V3(r * cosf(a), 0, r * sinf(a));
            if (floor_h(drip[i].x, drip[i].z) < WL - .4f)
                break;
        }
    for (int i = 0; i < NDRIP; i++)
        drip[i].y = ceil_h(drip[i].x, drip[i].z);
}
static void water_normals(float t)
{
    for (int k = 0; k < WN * WN; k++) {
        float x = wpos[k * 3], z = wpos[k * 3 + 2];
        float sx = .08f * sinf(1.1f * x + .6f * z + 1.3f * t) + .05f * sinf(2.3f * z - .9f * x - 1.9f * t),
            sz = .08f * sinf(.7f * x - 1.2f * z + 1.1f * t + 2.f) + .05f * sinf(1.9f * x + .8f * z + 1.6f * t);
        v3 n = vunit(V3(-sx, 1, -sz));
        wnrm[k * 3] = n.x, wnrm[k * 3 + 1] = n.y, wnrm[k * 3 + 2] = n.z;
    }
}
static void water_draw(void)
{
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glVertexPointer(3, GL_FLOAT, 0, wpos);
    glNormalPointer(GL_FLOAT, 0, wnrm);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, wcl);
    glDrawElements(GL_TRIANGLES, (GLsizei)nwix, GL_UNSIGNED_SHORT, wix);
}

/* ---- the crystals -------------------------------------------------------------------------------------------- */
/* a hexagonal prism with a pointed tip from base along axis; every face flat. Colors: c (alpha: the glass alpha; the
 * facets of the tip are denser) */
static v3 add_prism(struct cmesh *m, v3 base, v3 axis, float r, float len, col c, uint32_t *sd)
{
    v3 z = vunit(axis), up = fabsf(z.y) < .9f ? V3(0, 1, 0) : V3(1, 0, 0), x = vunit(vcross(up, z)), y = vcross(z, x);
    float body = len * .72f, rot = u_rnd(sd);
    v3 lo[6], hi[6], tp = vadd(base, vmul(z, len));
    for (int i = 0; i < 6; i++) {
        float a = ((float)i + rot) / 6.f * 2 * U_PI;
        v3 o = vadd(vmul(x, r * cosf(a)), vmul(y, r * sinf(a)));
        lo[i] = vadd(base, vmul(o, .85f)), hi[i] = vadd(vadd(base, vmul(z, body)), o);
    }
    col cb = c_mul(c, .55f), ct = c_mul(c, 1.25f), cp = ct;          /* darker at the foot */
    cb.a = ct.a = c.a, cp.a = u_sat(c.a * 1.35f);
    for (int i = 0; i < 6; i++) {
        int k = (i + 1) % 6;
        v3 n = vunit(vcross(vsub(lo[k], lo[i]), vsub(hi[k], lo[i])));
        unsigned q = cm_vertex(m, lo[i], n, cb);
        cm_vertex(m, lo[k], n, cb), cm_vertex(m, hi[k], n, ct), cm_vertex(m, hi[i], n, ct);
        cm_quad(m, q, q + 1, q + 2, q + 3);
        n = vunit(vcross(vsub(hi[k], hi[i]), vsub(tp, hi[i])));
        q = cm_vertex(m, hi[i], n, cp);
        cm_vertex(m, hi[k], n, cp), cm_vertex(m, tp, n, cp);
        cm_tri(m, q, q + 1, q + 2);
    }
    return tp;
}
static void place_groups(void)
{
    uint32_t sd = 5;
    for (int g = 0; g < NG; g++) {
        gscale[g] = g == 0 ? 1.4f : .7f + .2f * u_rnd(&sd);
        gpos[g] = V3(gp[g][0], floor_h(gp[g][0], gp[g][1]), gp[g][1]);
    }
}
static void build_crystals(int level)
{
    uint32_t sd = 5;
    int per = level == 1 ? 6 : level == 2 ? 8 : MAXP;
    ntip = 0;
    for (int g = 0; g < NG; g++) {
        struct cmesh m = { 0 }, cm = { 0 };
        float scale = gscale[g];
        for (int i = 0; i < per; i++) {
            float a = u_rnd(&sd) * 2 * U_PI, tilt = i == 0 ? .05f : .2f + .4f * u_rnd(&sd),
                off = i == 0 ? 0 : .5f + 1.f * u_rnd(&sd);
            v3 axis = V3(sinf(tilt) * cosf(a), cosf(tilt), sinf(tilt) * sinf(a)),
                base = V3(gpos[g].x + off * cosf(a) * scale, 0, gpos[g].z + off * sinf(a) * scale);
            float len = (i == 0 ? 5.f : 1.6f + 3.f * u_rnd(&sd)) * scale, r = (.28f + .1f * len / scale) * scale;
            base.y = floor_h(base.x, base.z) - .2f;
            col k = c_mul(gcol[g], .5f);                           /* dark: the wisps must not saturate the glass */
            k.a = .42f;
            tipg[ntip] = g, tip[ntip++] = add_prism(&m, base, axis, r, len, k, &sd);
            col kc = c_mul(c_mix(gcol[g], C3(1, 1, 1), .12f), .8f);
            kc.a = 1;
            add_prism(&cm, vadd(base, vmul(axis, len * .06f)), axis, r * .42f, len * .82f, kc, &sd);
        }
        glass[g] = cg_upload(&m), core[g] = cg_upload(&cm);
        cm_free(&m), cm_free(&cm);
    }
}

/* small opaque crystals in clusters on the walls: lit, glossy, with an emission in their color; one color for each
 * twelfth of the wall */
static void build_gems(int level)
{
    uint32_t sd = 77;
    int n = level == 1 ? 2 : level == 2 ? 3 : 5;
    for (int q = 0; q < NGEM; q++) {
        struct cmesh m = { 0 };
        for (int i = 0; i < n + (q & 1); i++) {
            v3 p = shell_pt(((float)q + u_rnd(&sd)) / NGEM * 2 * U_PI, .06f + .95f * u_rnd(&sd)),
                in = vunit(vsub(V3(0, 2.f, 0), p));
            for (int k = 0; k < 3; k++) {
                v3 axis = vunit(vadd(in, V3(u_rnd(&sd) - .5f, u_rnd(&sd) - .5f, u_rnd(&sd) - .5f)));
                float len = .7f + .9f * u_rnd(&sd);
                add_prism(&m, vsub(p, vmul(axis, .25f)), axis, .13f + .1f * len, len, c_mul(gcol[q * 5 % NG], .75f), &sd);
            }
        }
        gem[q] = part_upload(&m);
    }
}

static int crystal_init(int level)
{
    for (int i = 0; i < NPATH; i++) {
        v3 at;
        float roll;
        cam_path(PERIOD * (float)i / NPATH, &path[i], &at, &roll);
    }
    place_groups();
    build_cave(level);
    build_crystals(level);
    build_gems(level);
    build_water();
    place_drips();
    return 0;
}

static v3 wisp_pos(int i, float t)
{
    float k = (float)i, a = t * (.11f + .025f * k) + k * .9f,
        r = 6.f + 7.f * (.5f + .5f * sinf(t * (.07f + .013f * k) + k * 2.1f));
    return V3(r * cosf(a), 2.2f + 1.6f * sinf(t * (.23f + .04f * k) + k) + .7f * sinf(t * .9f + k * 3.f), r * sinf(a));
}
static void set_lights(const v3 *wp)
{
    for (int i = 0; i < NW; i++) {
        GLenum l = GL_LIGHT0 + (GLenum)i;
        const GLfloat pos[4] = { wp[i].x, wp[i].y, wp[i].z, 1 },
            d[4] = { wcol[i].r * 3.2f, wcol[i].g * 3.2f, wcol[i].b * 3.2f, 1 };
        const GLfloat s[4] = { wcol[i].r, wcol[i].g, wcol[i].b, 1 };
        glEnable(l);
        glLightfv(l, GL_POSITION, pos);
        glLightfv(l, GL_DIFFUSE, d);
        glLightfv(l, GL_SPECULAR, s);
        glLightf(l, GL_CONSTANT_ATTENUATION, 1.f);
        glLightf(l, GL_LINEAR_ATTENUATION, .10f);
        glLightf(l, GL_QUADRATIC_ATTENUATION, .045f);
    }
}
static int group_hidden(const struct cam *cam, int g, int mirror)
{
    v3 c = V3(gpos[g].x, gpos[g].y + 2.5f * gscale[g], gpos[g].z);
    if (mirror)
        c.y = 2 * WL - c.y;
    return s_outside(cam, c, 5.5f * gscale[g], 1.25f, ZFAR);
}
/* the glowing cores: opaque, no light */
static void draw_cores(const struct cam *cam)
{
    lit(0);
    for (int g = 0; g < NG; g++)
        if (!group_hidden(cam, g, 0))
            cg_draw_unlit(&core[g]);
    lit(1);
}
/* the glass of the groups in the order ord (far to near): the front faces only (the back faces and an additive core
 * were three blended layers for each prism: up to 1,500 clocks of a line near the great crystal); with GL_BLEND and
 * without depth writes */
static void draw_glass(const struct cam *cam, const int *ord, float t)
{
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (int k = 0; k < NG; k++) {
        int g = ord[k];
        if (group_hidden(cam, g, 0))
            continue;
        material(C3(1.f, 1.f, 1.f), 90.f, c_mul(gcol[g], .30f * (1.f + .35f * sinf(t * .9f + 1.7f * (float)g))));
        cg_draw(&glass[g]);
    }
}

static void crystal_draw(double td, int w, int h)
{
    enum { RS = 14 };                                              /* segments of a ring on the water */
    static GLfloat up[(NG * MAXP * 4 + NMOTE * 2 + NDRIP * (2 * RS + 2)) * 9];
    static GLubyte uc[(NG * MAXP * 4 + NMOTE * 2 + NDRIP * (2 * RS + 2)) * 12];
    float t = (float)td, roll;
    v3 eye, at, wp[NW], wm[NW];
    cam_path(t, &eye, &at, &roll);

    glViewport(0, 0, w, h);
    const GLfloat fogc[4] = { .01f, .02f, .06f, 1 };
    glClearColor(fogc[0], fogc[1], fogc[2], 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    struct cam cam = s_camera_roll(eye, at, roll, 62.f, .4f, ZFAR, w, h);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glShadeModel(GL_SMOOTH);
    glEnable(GL_LIGHTING);
    glEnable(GL_COLOR_MATERIAL);
    const GLfloat amb[4] = { .05f, .065f, .13f, 1 };               /* with the faint cold light from above */
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    for (int i = 0; i < NW; i++)
        wp[i] = wisp_pos(i, t), wm[i] = V3(wp[i].x, 2 * WL - wp[i].y, wp[i].z);
    set_lights(wp);
    glEnable(GL_FOG);
    glFogf(GL_FOG_MODE, GL_EXP);
    glFogf(GL_FOG_DENSITY, .035f);
    glFogfv(GL_FOG_COLOR, fogc);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_NORMAL_ARRAY), glEnableClientState(GL_COLOR_ARRAY);

    /* the cave: the sectors in the view */
    material(C3(.35f, .35f, .4f), 24.f, C3(0, 0, 0));
    parts_draw(&cam, sec, NSEC, 0);
    for (int q = 0; q < NGEM; q++) {
        material(C3(.9f, .9f, .9f), 60.f, c_mul(gcol[q * 5 % NG], .3f + .12f * sinf(t * 1.3f + 2.f * (float)q)));
        parts_draw(&cam, &gem[q], 1, 0);
    }
    material(C3(.35f, .35f, .4f), 24.f, C3(0, 0, 0));
    draw_cores(&cam);

    /* the groups from far to near */
    int ord[NG];
    float od[NG];
    for (int g = 0; g < NG; g++) {
        v3 d = vsub(gpos[g], eye);
        float dd = vdot(d, d);
        int k = g;
        for (; k > 0 && od[k - 1] < dd; k--)
            od[k] = od[k - 1], ord[k] = ord[k - 1];
        od[k] = dd, ord[k] = g;
    }

    /* 1. the mirror image below the lake: stalactites and rocks, the crystals (opaque here: under the water a blended
     * layer is not worth its fill time), the glows of the wisps. It needs no stencil: it lies below the level of the
     * water, and there the floor has its only hole. */
    glPushMatrix();
    glTranslatef(0, 2 * WL, 0);
    glScalef(1, -1, 1);
    glFrontFace(GL_CW);
    set_lights(wp);
    parts_draw(&cam, hang, NHANG, 1);
    for (int g = 0; g < NG - 1; g++)
        if (!group_hidden(&cam, g, 1)) {
            material(C3(1.f, 1.f, 1.f), 90.f, c_mul(gcol[g], .45f));
            cg_draw(&glass[g]);
        }
    glFrontFace(GL_CCW);
    glPopMatrix();
    set_lights(wp);
    s_glow_begin();
    for (int i = 0; i < NW; i++) {
        float dist = sqrtf(vdot(vsub(wm[i], eye), vsub(wm[i], eye)));
        s_glow(&cam, wm[i], fminf(1.3f, .2f * dist), C4(wcol[i].r, wcol[i].g, wcol[i].b, .7f));
    }
    s_glow_end();
    glEnableClientState(GL_COLOR_ARRAY);

    /* 2. the water over the mirror image: lit, glossy, with normals that move */
    glEnable(GL_CULL_FACE);
    lit(1);
    water_normals(t);
    material(C3(.9f, .95f, 1.f), 70.f, C3(.012f, .02f, .045f));
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    water_draw();

    /* 3. the crystals */
    glDepthMask(GL_FALSE);
    draw_glass(&cam, ord, t);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    material(C3(0, 0, 0), 1.f, C3(0, 0, 0));

    /* 4. the wisps, the stars at the tips of the crystals and the motes of dust */
    int nu = 0;
    for (int i = 0; i < ntip; i++) {
        float k = powf(.5f + .5f * sinf(t * (1.3f + .37f * (float)(i % 7)) + (float)i * 2.4f), 12.f);
        v3 d = vsub(eye, tip[i]);
        float dist = sqrtf(vdot(d, d)), s = (.2f + .45f * k) * (.5f + .06f * dist);
        if (k < .06f || s_outside(&cam, tip[i], s, 1.25f, ZFAR))
            continue;
        v3 p = vadd(tip[i], vmul(d, .15f / dist)), r = vmul(cam.right, s), u = vmul(cam.up, s);
        col c = c_mul(c_mix(gcol[tipg[i]], C3(1, 1, 1), .6f), k);
        utri(up, uc, &nu, vsub(p, r), vadd(p, r), vadd(p, vmul(u, .12f)), c);
        utri(up, uc, &nu, vadd(p, r), vsub(p, r), vsub(p, vmul(u, .12f)), c);
        utri(up, uc, &nu, vsub(p, u), vadd(p, u), vsub(p, vmul(r, .12f)), c);
        utri(up, uc, &nu, vadd(p, u), vsub(p, u), vadd(p, vmul(r, .12f)), c);
    }
    for (int i = 0; i < NMOTE; i++) {
        float k = (float)i, a = k * 2.399f, r = 1.5f + 10.5f * u_hash2(i, 7);
        v3 p = V3(r * cosf(a) + .8f * sinf(t * .2f + k), .2f + 4.6f * u_hash2(i, 3) + .4f * sinf(t * .31f + 2.f * k),
                  r * sinf(a) + .8f * cosf(t * .17f + 3.f * k));
        col c = C3(.05f, .06f, .09f);
        for (int j = 0; j < NW; j++) {
            v3 d = vsub(wp[j], p);
            float f = .9f / (1.f + .7f * vdot(d, d));
            c.r += wcol[j].r * f, c.g += wcol[j].g * f, c.b += wcol[j].b * f;
        }
        if (s_outside(&cam, p, .1f, 1.25f, ZFAR))
            continue;
        v3 rr = vmul(cam.right, .05f), uu = vmul(cam.up, .05f);
        utri(up, uc, &nu, vsub(p, rr), vadd(p, rr), vadd(p, uu), c);
        utri(up, uc, &nu, vadd(p, rr), vsub(p, rr), vsub(p, uu), c);
    }
    /* a drop falls from the ceiling (.9 s), then a ring runs over the water and fades (2.2 s) */
    for (int i = 0; i < NDRIP; i++) {
        float per = 3.4f + .45f * (float)i, u = fmodf(t + 1.3f * (float)i, per);
        v3 c = V3(drip[i].x, WL + .015f, drip[i].z);
        if (s_outside(&cam, c, 2.f, 1.25f, ZFAR) && u >= .9f)
            continue;
        if (u < .9f) {
            float f = u / .9f;
            v3 p = V3(c.x, u_mix(drip[i].y, WL, f * f), c.z), rr = vmul(cam.right, .035f);
            utri(up, uc, &nu, vsub(p, rr), vadd(p, rr), vadd(p, V3(0, .28f, 0)), C3(.5f, .6f, .7f));
        } else if (u < 3.1f) {
            float f = (u - .9f) / 2.2f, r0 = .1f + 1.7f * f, r1 = r0 + .1f + .1f * f;
            col k = c_mul(C3(.5f, .62f, .75f), (1.f - f) * (1.f - f));
            for (int j = 0; j < RS; j++) {
                float a0 = (float)j / RS * 2 * U_PI, a1 = (float)(j + 1) / RS * 2 * U_PI;
                v3 p0 = V3(cosf(a0), 0, sinf(a0)), p1 = V3(cosf(a1), 0, sinf(a1));
                utri(up, uc, &nu, vadd(c, vmul(p0, r0)), vadd(c, vmul(p0, r1)), vadd(c, vmul(p1, r1)), k);
                utri(up, uc, &nu, vadd(c, vmul(p0, r0)), vadd(c, vmul(p1, r1)), vadd(c, vmul(p1, r0)), k);
            }
        }
    }
    s_glow_begin();
    for (int i = 0; i < NW; i++) {
        float f = .85f + .15f * sinf(t * 7.f + (float)i * 2.f),
            dist = sqrtf(vdot(vsub(wp[i], eye), vsub(wp[i], eye)));
        s_glow(&cam, wp[i], fminf(1.5f, .2f * dist) * f, C4(wcol[i].r, wcol[i].g, wcol[i].b, .8f));
        s_glow(&cam, wp[i], fminf(.32f, .05f * dist), C4(1.f, 1.f, 1.f, 1.f));
    }
    if (nu) {
        glVertexPointer(3, GL_FLOAT, 0, up);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, uc);
        glDrawArrays(GL_TRIANGLES, 0, nu * 3);
    }
    s_glow_end();

    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY), glDisableClientState(GL_VERTEX_ARRAY);
    for (int i = 0; i < NW; i++)
        glDisable(GL_LIGHT0 + (GLenum)i);
    glDisable(GL_FOG), glDisable(GL_LIGHTING), glDisable(GL_COLOR_MATERIAL), glDisable(GL_CULL_FACE);
}

static void crystal_fini(void)
{
    for (int s = 0; s < NSEC; s++)
        g_free(&sec[s].g);
    for (int s = 0; s < NHANG; s++)
        g_free(&hang[s].g);
    for (int s = 0; s < NGEM; s++)
        g_free(&gem[s].g);
    for (int g = 0; g < NG; g++)
        g_free(&glass[g]), g_free(&core[g]);
}

const struct gltest gltest_crystal = { "crystal", "crystal cave with a lake: seven colored positional lights with attenuation over faceted rock, a mirror image (glScalef -1, GL_CW) under lit glossy water with moving normals, translucent crystals with glowing cores and an emission that breathes, gems on the walls, additive stars, dust, drops and rings, EXP fog; four camera shots in 80 s", 3, crystal_init, crystal_draw, crystal_fini };
