/* "race": hover racers at dusk on a banked track through a canyon. Pure OpenGL ES 1.1, no textures.
 *
 *   track        a closed spline, banked in the turns; rings every 2 units in chunks that the scene program culls
 *                against the view, each chunk in two resolutions (near: road panels, curbs, barriers, light poles;
 *                far: coarse). Canyon rock and two rock arches with flat normals for each face (GL_FLAT), in strata;
 *                the wall on the outer side of the loop is low and gives a view of the desert
 *   start        a grandstand with a crowd (a quad for each person), its roof with lamps and flags; the pits with
 *                lit garages and a control tower; an LED band in front of the crowd
 *   desert       the floor beyond the canyon in sectors (rays from the middle of the loop), dunes, stony patches
 *                and buttes; for the high camera only (from a low one its large triangles cost CPU time in the clip)
 *   decals       seams, lane dashes, chevrons, the start grid and boost pad plates in the plane of the road
 *                (GL_POLYGON_OFFSET_FILL); edge strips and pad frames that glow (no light); pad arrows (additive) with
 *                a pulse that runs forward
 *   light        the low sun (directional), a spot light as the head light of racer 0 (GL_SPOT_CUTOFF, exponent,
 *                attenuation), colored positional lights at the two nearest gates (they fade in and out); a sheen on
 *                the road (specular); the pools of light of the lamp masts are in the colors of the road
 *   shadows      a soft ellipse under each racer, long away from the sun, multiplied into the road
 *                (glBlendFunc GL_DST_COLOR, GL_ZERO)
 *   LED boards   billboards and the band at the start: a grid of cells with one alpha each; GL_ALPHA_TEST with a
 *                moving threshold wipes them on and off
 *   racers       six in a pack that overtake; procedural models, glass canopies (blended, one alpha, specular),
 *                heat trails and engine glows (additive, the gradient in RGB)
 *   fog          GL_FOG GL_EXP2 to the haze of the horizon (the density follows the far plane of the view)
 *   sky          a dome (not below the horizon: the clear color is the haze there), stars as small triangles,
 *                clouds with a lit lower edge, a far city with windows and red lamps, a ringed planet lit by the sun
 *                with a halo (windows, lamps, ring and halo additive)
 *   cameras      four shots of 10 s: chase, beside the track, high over the track, in front of the pack
 *   rear view    in the chase shot, at the top center: glScissor clears a frame, a stencil mask keeps the second
 *                camera in it (full viewport, the projection maps into the frame)
 *   HUD          speed and lap bars in screen space with a logic op (GL_XOR) and a red channel only bar (glColorMask)
 * Level 1, 2, 3: the range of the fine track chunks and the detail of the rock. */
#include "gl_show.h"
#include "gltests.h"

#define NS 4096                      /* samples of the center line */
#define CH 24                        /* rings in a chunk */
#define ZNEAR .9f
#define ZFAR 290.f
#define LAP 24.f                     /* seconds for a lap of the leader */
#define HALF 8.f                     /* half width of the road */
#define NGATE 9
#define NR 6                         /* racers */
#define NPAD 6                       /* boost pads (at most) */
#define NARCH 2                      /* rock arches over the track */
#define NARROW 5                     /* arrows on a boost pad */

struct fr { v3 p, t, r, u; float bank, curv; };
static float tab_th[NS + 1], tlen;   /* the curve parameter at equal steps of the arc length */
static int nring, nchunk, level_;
static float ring_len;
static struct fr *rings;

struct chunk { struct gbuf fine, coarse, rock, glow, decal, line, led; v3 c; float r; };
static struct chunk *chunks;
#define NSECT 8                      /* the desert floor in sectors around the middle of the track, each culled */
static struct gbuf ground[NSECT][2];               /* [0]: the outer side of the loop, [1]: the inner side */
static v3 ground_c[NSECT][2];
static float ground_r[NSECT][2];
static int high_cam;
#define NVEN 4                       /* the grandstand and the pits in pieces along the track, each culled */
static struct gbuf venue[NVEN], venue_glow[NVEN];
static unsigned char venue_vis[NVEN];
static v3 venue_c[NVEN];
static float venue_r[NVEN];
static struct gbuf dome, sky_back, sky_add, racer_buf[NR], racer_lo[NR], canopy_buf;
static GLfloat arrow_p[NPAD][NARROW][8][3];        /* the arrows of the boost pads: one client array, colors each frame */
static GLubyte arrow_c[NPAD][NARROW][8][4];
static GLushort arrow_ix[NPAD * NARROW * 12], arrow_q[12];
static int npad, pad_k[NPAD], arch_k[NARCH];
static const v3 SUN = { -.62f, .13f, -.77f }, PLANET = { .85f, .20f, -.48f };
#define VENUE0 2                     /* the rings of the start: grandstand on the right, pits on the left */
#define VENUE1 26
static float fine_range, gate_s[NGATE];
static col gate_col[NGATE];

/* ---- the center line ---------------------------------------------------------------------------------------------- */
static v3 raw(float th)
{
    return V3(160.f * cosf(th) + 25.f * cosf(2 * th + .7f), 6.f * sinf(2 * th + 1.1f) + 3.f * sinf(3 * th),
              115.f * sinf(th) + 18.f * sinf(3 * th + .3f));
}
static v3 center(float s)                       /* s: arc length, any value (the track is closed) */
{
    float f = s / tlen;
    f = (f - floorf(f)) * NS;
    int k = (int)f;
    if (k >= NS)
        k = NS - 1;
    return raw(u_mix(tab_th[k], tab_th[k + 1], f - (float)k));
}
static float signed_curv(float s)               /* 1 / radius, positive in a left turn */
{
    v3 a = vunit(vsub(center(s), center(s - 3.f))), b = vunit(vsub(center(s + 3.f), center(s)));
    return vcross(a, b).y / 3.f;
}
static struct fr frame_at(float s)
{
    struct fr f;
    float k = 0;
    for (int i = -3; i <= 3; i++)
        k += signed_curv(s + (float)i * 4.f) / 7.f;
    f.curv = k;
    f.bank = u_clamp(k * 14.f, -.55f, .55f);     /* radians; a left turn lifts the right edge */
    f.p = center(s);
    f.t = vunit(vsub(center(s + .5f), center(s - .5f)));
    v3 r0 = vunit(vcross(f.t, V3(0, 1, 0))), u0 = vcross(r0, f.t);
    float c = cosf(f.bank), sn = sinf(f.bank);
    f.r = vadd(vmul(r0, c), vmul(u0, sn)), f.u = vsub(vmul(u0, c), vmul(r0, sn));
    return f;
}
static v3 at(const struct fr *f, float x, float y) { return vadd(f->p, vadd(vmul(f->r, x), vmul(f->u, y))); }

/* ---- mesh helpers ------------------------------------------------------------------------------------------------ */
static void quadc(struct cmesh *m, v3 a, v3 b, v3 c, v3 d, col k)   /* one flat quad, normal from the corners */
{
    v3 n = vunit(vcross(vsub(b, a), vsub(d, a)));
    unsigned i = cm_vertex(m, a, n, k);
    cm_vertex(m, b, n, k), cm_vertex(m, c, n, k), cm_vertex(m, d, n, k);
    cm_quad(m, i, i + 1, i + 2, i + 3);
}
static void tric(struct cmesh *m, v3 a, v3 b, v3 c, col k)          /* one flat triangle */
{
    v3 n = vunit(vcross(vsub(b, a), vsub(c, a)));
    unsigned i = cm_vertex(m, a, n, k);
    cm_vertex(m, b, n, k), cm_vertex(m, c, n, k);
    cm_tri(m, i, i + 1, i + 2);
}
/* a flat quad that faces along `out` */
static void quad_out(struct cmesh *m, v3 a, v3 b, v3 c, v3 d, v3 out, col k)
{
    if (vdot(vcross(vsub(b, a), vsub(d, a)), out) < 0)
        quadc(m, d, c, b, a, k);
    else
        quadc(m, a, b, c, d, k);
}
/* a box in the frame of the track: lateral x0..x1, height y0..y1, along the track from ring k0 to k1 */
static void track_box(struct cmesh *m, const struct fr *f, float x0, float x1, float y0, float y1, float l0, float l1, col c)
{
    v3 p[8];
    for (int i = 0; i < 8; i++) {
        float x = (i & 1) ? x1 : x0, y = (i & 2) ? y1 : y0, l = (i & 4) ? l1 : l0;
        p[i] = vadd(at(f, x, y), vmul(f->t, l));
    }
    quadc(m, p[0], p[4], p[6], p[2], c), quadc(m, p[1], p[3], p[7], p[5], c);       /* -x, +x */
    quadc(m, p[2], p[6], p[7], p[3], c_mul(c, 1.1f)), quadc(m, p[0], p[1], p[5], p[4], c);   /* top, bottom */
    quadc(m, p[0], p[2], p[3], p[1], c), quadc(m, p[4], p[5], p[7], p[6], c);       /* back, front */
}

/* ---- decals: in the plane of the road, drawn with polygon offset ---------------------------------------------------- */
/* a quad on the road between ring k and k + 1: x lateral, l along (0 .. 1); corners counter-clockwise from above */
static v3 road_pt(int k, float x, float l)
{
    const struct fr *f = &rings[k % nring], *g = &rings[(k + 1) % nring];
    return vadd(at(f, x, 0), vmul(vsub(at(g, x, 0), at(f, x, 0)), l));
}
static void decal_poly(struct cmesh *m, int k, const float x[4], const float l[4], col c)
{
    const struct fr *f = &rings[k % nring];
    unsigned i = m->nv;
    for (int j = 0; j < 4; j++)
        cm_vertex(m, road_pt(k, x[j], l[j]), f->u, c);
    cm_quad(m, i, i + 1, i + 2, i + 3);
}
static void decal_quad(struct cmesh *m, int k, float x0, float x1, float l0, float l1, col c)
{
    const float x[4] = { x0, x1, x1, x0 }, l[4] = { l0, l0, l1, l1 };
    decal_poly(m, k, x, l, c);
}
/* ---- the chunks of the track ------------------------------------------------------------------------------------- */
static col asphalt(v3 p)
{
    float n = u_fbm2(p.x * .3f, p.z * .3f, 2);
    return c_mul(C3(.24f, .23f, .28f), .8f + .4f * n);
}
/* the pools of light of the lamp masts (every 6 rings, alternating sides, see build_pole), baked into the road */
static int near_gate(int k, int d);
static col pool_light(col c, int k, float x)
{
    float w = 0;
    for (int kp = (k / 6) * 6 - 9; kp <= k + 9; kp += 6) {
        int kq = kp + 3;
        if (kq < 0 || near_gate(kq, 4))
            continue;
        float xa = ((kq / 6) & 1 ? 1.f : -1.f) * (HALF + 1.45f - 3.4f), dx = (x - xa) / 4.6f, dz = (float)(k - kq) * ring_len / 5.5f;
        w += u_sat(1.f - (dx * dx + dz * dz));
    }
    w = u_sat(w);
    w = w * w * (3.f - 2.f * w);
    return C4(c.r + .70f * w, c.g + .52f * w, c.b + .28f * w, c.a);
}
static void build_road(struct cmesh *m, int k0, int k1, int fine)
{
    int step = fine ? 1 : 2;
    if (fine) {
        /* panels: a lane wide (the lane lines are on their seams), 3 rings long, each with its own shade */
        for (int k = k0; k < k1; k++)
            for (int i = 0; i < 6; i++) {
                const struct fr *f = &rings[k % nring], *g = &rings[(k + 1) % nring];
                float x0 = -HALF + 2 * HALF * (float)i / 6.f, x1 = x0 + 2 * HALF / 6.f;
                int kk = k % nring;
                col c = c_mul(asphalt(at(f, (x0 + x1) * .5f, 0)), .82f + .36f * u_hash2(kk / 3, i * 7 + 1));
                unsigned a = cm_vertex(m, at(f, x0, 0), f->u, pool_light(c, k, x0));
                cm_vertex(m, at(f, x1, 0), f->u, pool_light(c, k, x1)), cm_vertex(m, at(g, x1, 0), g->u, pool_light(c, k + 1, x1));
                cm_vertex(m, at(g, x0, 0), g->u, pool_light(c, k + 1, x0));
                cm_quad(m, a, a + 1, a + 2, a + 3);
            }
    } else {
        unsigned b = m->nv;
        int nr = 0;
        for (int k = k0; k <= k1; k += step, nr++) {
            const struct fr *f = &rings[k % nring];
            for (int i = 0; i <= 2; i++)
                cm_vertex(m, at(f, -HALF + HALF * (float)i, 0), f->u, asphalt(f->p));
        }
        for (int j = 0; j + 1 < nr; j++)
            for (int i = 0; i < 2; i++) {
                unsigned a = b + (unsigned)(j * 3 + i);
                cm_quad(m, a, a + 1, a + 4, a + 3);
            }
    }
    /* curbs (red and white stripes) and barriers */
    for (int k = k0; k < k1; k += step) {
        const struct fr *f = &rings[k % nring], *g = &rings[(k + step) % nring];
        for (int s = -1; s <= 1; s += 2) {
            float x0 = (float)s * HALF, x1 = (float)s * (HALF + 1.2f), x2 = (float)s * (HALF + 1.7f);
            col curb = fine ? (((k / 2) & 1) ? C3(.85f, .1f, .08f) : C3(.92f, .92f, .9f)) : C3(.8f, .45f, .42f);
            col wall = C3(.22f, .23f, .27f);
            v3 a0 = at(f, x0, 0), a1 = at(f, x1, .25f), b0 = at(g, x0, 0), b1 = at(g, x1, .25f);
            v3 a2 = at(f, x1, 1.4f), b2 = at(g, x1, 1.4f), a3 = at(f, x2, 1.4f), b3 = at(g, x2, 1.4f);
            v3 a4 = at(f, x2, -1.f), b4 = at(g, x2, -1.f);
            if (s > 0) {
                quadc(m, a0, a1, b1, b0, curb);
                quadc(m, a1, a2, b2, b1, wall);           /* inner face of the barrier */
                quadc(m, a2, a3, b3, b2, c_mul(wall, 1.3f));
                if (fine)
                    quadc(m, a3, a4, b4, b3, c_mul(wall, .7f));
            } else {
                quadc(m, a0, b0, b1, a1, curb);
                quadc(m, a1, b1, b2, a2, wall);
                quadc(m, a2, b2, b3, a3, c_mul(wall, 1.3f));
                if (fine)
                    quadc(m, a3, b3, b4, a4, c_mul(wall, .7f));
            }
        }
    }
}
/* neon strips on the barriers (unlit, bright) */
static void build_neon(struct cmesh *m, int k0, int k1)
{
    for (int k = k0; k < k1; k++) {
        const struct fr *f = &rings[k % nring], *g = &rings[(k + 1) % nring];
        for (int s = -1; s <= 1; s += 2) {
            float x = (float)s * (HALF + 1.17f);
            col c = s < 0 ? C3(.15f, .85f, 1.f) : C3(1.f, .25f, .75f);
            if ((k % 12) == 0)
                c = C3(1.f, 1.f, 1.f);
            v3 a0 = at(f, x, .95f), a1 = at(f, x, 1.15f), b0 = at(g, x, .95f), b1 = at(g, x, 1.15f);
            if (s > 0)
                quadc(m, a0, a1, b1, b0, c);
            else
                quadc(m, a0, b0, b1, a1, c);
        }
    }
}
/* the canyon: a coarse strip on each side, flat faces, strata colors; the inner side of a turn is shorter */
static const float rock_d[7] = { 0, 4.f, 10.f, 17.f, 26.f, 38.f, 54.f }, rock_h[7] = { -1.f, -1.2f, 3.f, 15.f, 27.f, 31.f, 24.f };
static v3 loop_mid;                             /* the middle of the loop */
static v3 rock_pt(int k, int side, int j)
{
    const struct fr *f = &rings[k % nring];
    float reach = 1.f;
    if ((float)side * f->curv < 0)              /* the inner side of a turn */
        reach = u_clamp(.8f / (fabsf(f->curv) * 64.f + 1e-4f), .35f, 1.f);
    int dk = (k % nring - (VENUE0 + VENUE1) / 2 + nring + nring / 2) % nring - nring / 2;
    float open = 1.f - u_step(14.f, 26.f, (float)abs(dk));        /* room for the grandstand and the pits */
    float d = HALF + 1.7f + rock_d[j] * reach + (j >= 1 ? 9.f * open : 0), h = rock_h[j];
    v3 base = at(f, (float)side * d, 0);
    float n = u_fbm2(base.x * .021f + (float)side * 7.f, base.z * .021f, 3), m = u_noise2(base.x * .11f, base.z * .11f);
    if (j >= 2)
        h = h * (.45f + 1.3f * n) + 3.f * (m - .5f);
    if (j >= 2 && vdot(vmul(f->r, (float)side), vsub(f->p, loop_mid)) > 0)
        h *= .45f;                                /* the outer side of the loop is low: a view of the desert */
    v3 p = vadd(V3(f->p.x, f->p.y, f->p.z), vmul(vunit(V3(f->r.x, 0, f->r.z)), (float)side * d));
    p.y = f->p.y + (j == 0 ? -1.f : h);
    return p;
}
static col rock_color(v3 a, v3 b, v3 c)
{
    float y = (a.y + b.y + c.y) / 3.f, n = u_noise2(a.x * .3f + b.z * .2f, c.y * .4f);
    v3 nn = vunit(vcross(vsub(b, a), vsub(c, a)));
    float band = .5f + .5f * sinf(y * .7f + 3.f * n), fine = u_hash2((int)(a.x * 3.f + c.z * 5.f), (int)(b.y * 7.f));
    col k = c_mix(C3(.26f, .12f, .09f), C3(.70f, .40f, .24f), u_step(.2f, .8f, .65f * band + .35f * n));
    k = c_mix(k, C3(.90f, .74f, .54f), u_step(.82f, .95f, band) * .85f);     /* pale bands */
    k = c_mul(k, .9f + .2f * fine);
    k = c_mix(k, C3(.22f, .18f, .17f), u_step(.75f, .95f, nn.y) * .6f);     /* flat tops: darker */
    if (y < .5f)
        k = C3(.17f, .13f, .12f);
    return k;
}
static void build_rock(struct cmesh *m, int k0, int k1, int step)
{
    for (int k = k0; k < k1; k += step)
        for (int side = -1; side <= 1; side += 2)
            for (int j = 0; j < 6; j++) {
                v3 a = rock_pt(k, side, j), b = rock_pt(k, side, j + 1), c = rock_pt(k + step, side, j + 1), d = rock_pt(k + step, side, j);
                if (side > 0) {                   /* the faces look at the track */
                    v3 q = a;
                    a = d, d = q, q = b, b = c, c = q;
                }
                /* two triangles, each with its own normal and color (facets) */
                tric(m, a, c, b, rock_color(a, c, b));
                tric(m, a, d, c, rock_color(a, d, c));
            }
}
/* a rock arch over the track at ring k: faceted, the legs go into the ground beside the barriers */
static void build_arch(struct cmesh *m, int k)
{
    const struct fr *f = &rings[k % nring];
    v3 c = at(f, 0, -1.5f);
    enum { NA = 11 };
    v3 in[NA + 1][2], out[NA + 1][2];
    for (int i = 0; i <= NA; i++) {
        float a = U_PI * (float)i / NA, ri = 12.5f + 1.2f * u_hash2(k, i), ro = ri + 3.f + 2.2f * u_hash2(k + 7, i);
        float th = 2.2f + 1.4f * u_hash2(k + 3, i);
        v3 dir = vadd(vmul(f->r, cosf(a)), vmul(f->u, sinf(a)));
        for (int e = 0; e < 2; e++) {
            v3 l = vmul(f->t, e ? th : -th);
            in[i][e] = vadd(c, vadd(vmul(dir, ri), l)), out[i][e] = vadd(c, vadd(vmul(dir, ro), vmul(l, 1.25f)));
        }
    }
    for (int i = 0; i < NA; i++) {
        float am = U_PI * ((float)i + .5f) / NA;
        v3 dir = vadd(vmul(f->r, cosf(am)), vmul(f->u, sinf(am)));
        v3 a = in[i][0], b = in[i + 1][0], cc = in[i + 1][1], d = in[i][1];
        quad_out(m, a, b, cc, d, vmul(dir, -1.f), rock_color(a, b, cc));
        a = out[i][0], b = out[i + 1][0], cc = out[i + 1][1], d = out[i][1];
        quad_out(m, a, b, cc, d, dir, rock_color(a, cc, b));
        for (int e = 0; e < 2; e++) {
            a = in[i][e], b = in[i + 1][e], cc = out[i + 1][e], d = out[i][e];
            quad_out(m, a, b, cc, d, vmul(f->t, e ? 1.f : -1.f), rock_color(a, b, cc));
        }
    }
}
/* a light pole on the barrier with an arm over the road; the lamp goes into the glow mesh */
static void build_pole(struct cmesh *m, struct cmesh *g, int k, int side)
{
    const struct fr *f = &rings[k % nring];
    const col metal = C3(.34f, .35f, .40f);
    float x = (float)side * (HALF + 1.45f), xa = x - (float)side * 3.4f;
    track_box(m, f, x - .13f, x + .13f, 1.4f, 8.4f, -.13f, .13f, metal);
    track_box(m, f, fminf(x, xa), fmaxf(x, xa), 8.1f, 8.35f, -.1f, .1f, metal);
    track_box(g, f, xa - .55f, xa + .55f, 7.92f, 8.1f, -.22f, .22f, C3(1.f, .92f, .75f));
}
static int near_gate(int k, int d)
{
    for (int g = 0; g < NGATE; g++) {
        int kg = (int)(gate_s[g] / ring_len + .5f), dk = abs(k % nring - kg);
        if (dk < d || nring - dk < d)
            return 1;
    }
    return 0;
}
/* glowing decals (no light): edge strips, the frames of the boost pads */
static void build_lines(struct cmesh *m, int k0, int k1)
{
    for (int k = k0; k < k1; k++) {
        const struct fr *f = &rings[k % nring];
        for (int s = -1; s <= 1; s += 2) {
            col c = s < 0 ? C3(.10f, .55f, .70f) : C3(.70f, .16f, .50f);
            float x = (float)s * (HALF - .6f);
            unsigned i = m->nv;
            const float xs[4] = { x - .14f, x + .14f, x + .14f, x - .14f }, ls[4] = { 0, 0, 1, 1 };
            for (int j = 0; j < 4; j++)
                cm_vertex(m, road_pt(k, xs[j], ls[j]), f->u, c);
            cm_quad(m, i, i + 1, i + 2, i + 3);
        }
        for (int p = 0; p < npad; p++) {
            int d = k % nring - pad_k[p];
            if (d < 0 || d >= NARROW)
                continue;
            for (int s = -1; s <= 1; s += 2) {
                float x = (float)s * 2.25f;
                unsigned i = m->nv;
                const float xs[4] = { x - .1f, x + .1f, x + .1f, x - .1f }, ls[4] = { 0, 0, 1, 1 };
                for (int j = 0; j < 4; j++)
                    cm_vertex(m, road_pt(k, xs[j], ls[j]), f->u, C3(.2f, .85f, 1.f));
                cm_quad(m, i, i + 1, i + 2, i + 3);
            }
        }
    }
}

/* ---- the desert floor beyond the canyon: rays from the middle of the loop outward (they never cross), dunes,
 * dark patches of rock and a few buttes; flat facets like the canyon ---------------------------------------------- */
#define GROUND_Y -13.f
static col ground_color(v3 a, v3 b, v3 c)
{
    v3 m = vmul(vadd(vadd(a, b), c), 1.f / 3.f);
    float n = u_fbm2(m.x * .012f, m.z * .012f, 3), r = u_noise2(m.x * .05f + 3.f, m.z * .05f);
    col k = c_mix(C3(.50f, .27f, .19f), C3(.78f, .48f, .30f), u_step(.25f, .75f, n));
    k = c_mix(k, C3(.28f, .15f, .13f), u_step(.62f, .78f, r) * .8f);       /* dark stony patches */
    return c_mul(k, .9f + .2f * u_hash2((int)(m.x * 3.f), (int)(m.z * 3.f)));
}
static v3 ground_pt(int k, int side, int row)          /* row 0: the top of the canyon, 1: its foot, 2..4: the plain */
{
    v3 e = rock_pt(k, side, 6);
    v3 dh = vsub(e, loop_mid);
    dh.y = 0;
    float len = sqrtf(vdot(dh, dh));
    dh = vmul(dh, 1.f / len);
    int outer = vdot(vmul(rings[k % nring].r, (float)side), dh) > 0;
    if (row == 0)
        return e;
    v3 f = vadd(e, vmul(dh, outer ? 9.f : -9.f));
    float n = u_fbm2(f.x * .02f, f.z * .02f, 2);
    f.y = GROUND_Y + 2.f * n;
    if (row == 1)
        return f;
    const float fo[3] = { 30.f, 75.f, 140.f }, fi[3] = { .4f, .75f, 1.f };
    v3 g;
    if (outer)
        g = vadd(f, vmul(dh, fo[row - 2]));
    else
        g = vadd(f, vmul(vsub(V3(loop_mid.x, f.y, loop_mid.z), f), fi[row - 2]));
    g.y = GROUND_Y + (row < 4 ? 5.f * u_fbm2(g.x * .015f, g.z * .015f, 2) - 1.f : 0);
    return g;
}
static void butte(struct cmesh *m, v3 p, float r, float h)    /* a mesa: a tapered prism with a flat top */
{
    enum { S = 6 };
    v3 lo[S], hi[S];
    for (int i = 0; i < S; i++) {
        float a = (float)i / S * 2 * U_PI + p.x, w = .8f + .4f * u_hash2((int)p.x + i, (int)p.z);
        lo[i] = vadd(p, V3(r * w * cosf(a), -2.f, r * w * sinf(a)));
        hi[i] = vadd(p, V3(.7f * r * w * cosf(a), h, .7f * r * w * sinf(a)));
    }
    for (int i = 0; i < S; i++) {
        int j = (i + 1) % S;
        tric(m, lo[i], hi[j], lo[j], rock_color(lo[i], hi[j], lo[j]));
        tric(m, lo[i], hi[i], hi[j], rock_color(lo[i], hi[i], hi[j]));
        if (i >= 1 && i < S - 1)
            tric(m, hi[0], hi[i + 1], hi[i], rock_color(hi[0], hi[i + 1], hi[i]));
    }
}
static int ground_outer(int k, int side) { return vdot(vmul(rings[k % nring].r, (float)side), vsub(rings[k % nring].p, loop_mid)) > 0; }
static void build_ground(void)
{
    for (int q = 0; q < NSECT; q++) {
        struct cmesh m[2] = { { 0 }, { 0 } };
        int k0 = q * nring / NSECT, k1 = (q + 1) * nring / NSECT;
        for (int k = k0; k < k1; k += 3) {
            int kn = k + 3 < k1 ? k + 3 : k1;
            for (int side = -1; side <= 1; side += 2) {
                struct cmesh *g = &m[!ground_outer(k, side)];
                for (int r = 0; r < 4; r++) {
                    v3 a = ground_pt(k, side, r), b = ground_pt(k, side, r + 1), c = ground_pt(kn, side, r + 1), d = ground_pt(kn, side, r);
                    if (vcross(vsub(b, a), vsub(d, a)).y < 0) {           /* face up */
                        v3 t = b;
                        b = d, d = t;
                    }
                    if (r == 0)
                        tric(g, a, b, c, rock_color(a, b, c)), tric(g, a, c, d, rock_color(a, c, d));
                    else
                        tric(g, a, b, c, ground_color(a, b, c)), tric(g, a, c, d, ground_color(a, c, d));
                }
                if ((k / 3) % 3 == 1 && (ground_outer(k, side) || u_hash2(k, side + 5) < .5f)) {   /* buttes on the plain */
                    v3 a = ground_pt(k, side, 2), b = ground_pt(k, side, 3);
                    v3 p = vadd(a, vmul(vsub(b, a), .2f + .6f * u_hash2(k, side)));
                    p.y = GROUND_Y + 1.f;
                    butte(g, p, 4.f + 6.f * u_hash2(k, 3), 6.f + 18.f * u_hash2(k, 4) * u_hash2(k, 4));
                }
            }
        }
        for (int h = 0; h < 2; h++) {
            ground[q][h] = cg_upload(&m[h]);
            v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
            for (unsigned i = 0; i < m[h].nv; i++) {
                const float *pp = m[h].v[i].p;
                lo = V3(fminf(lo.x, pp[0]), fminf(lo.y, pp[1]), fminf(lo.z, pp[2])), hi = V3(fmaxf(hi.x, pp[0]), fmaxf(hi.y, pp[1]), fmaxf(hi.z, pp[2]));
            }
            ground_c[q][h] = vmul(vadd(lo, hi), .5f);
            ground_r[q][h] = sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) * .5f;
            cm_free(&m[h]);
        }
    }
}

/* ---- the sky around the eye: stars, clouds, a far city, a ringed planet ------------------------------------------- */
#define SKY_R 240.f
static v3 sky_dir(float az, float el) { return V3(cosf(el) * cosf(az), sinf(el), cosf(el) * sinf(az)); }
static void sky_quad(struct cmesh *m, v3 a, v3 b, v3 c, v3 d, col ka, col kb, col kc, col kd)
{
    unsigned i = cm_vertex(m, a, V3(0, 1, 0), ka);
    cm_vertex(m, b, V3(0, 1, 0), kb), cm_vertex(m, c, V3(0, 1, 0), kc), cm_vertex(m, d, V3(0, 1, 0), kd);
    cm_quad(m, i, i + 1, i + 2, i + 3);            /* the sky is drawn without culling */
}
/* a rectangle in the sky: azimuth a0..a1, elevation e0..e1 (radians), on the sphere of radius r */
static void sky_rect(struct cmesh *m, float a0, float a1, float e0, float e1, float r, col lo, col hi)
{
    sky_quad(m, vmul(sky_dir(a0, e0), r), vmul(sky_dir(a1, e0), r), vmul(sky_dir(a1, e1), r), vmul(sky_dir(a0, e1), r), lo, lo, hi, hi);
}
static void build_sky(struct cmesh *bk, struct cmesh *ad)
{
    const float D = U_PI / 180.f, saz = atan2f(SUN.z, SUN.x);
    v3 pd = vunit(PLANET);
    float paz = atan2f(pd.z, pd.x), pel = asinf(pd.y), prad = 6.5f * D;
    uint32_t sd = 11;
    /* stars: small triangles high up (points would be drawn by the CPU) */
    for (int i = 0; i < 170; i++) {
        float a = u_rnd(&sd) * 2 * U_PI, e = (28.f + 60.f * u_rnd(&sd)) * D, z = .12f + .25f * u_rnd(&sd) * u_rnd(&sd);
        if (fabsf(remainderf(a - paz, 2 * U_PI)) < 14.f * D && fabsf(e - pel) < 14.f * D)
            continue;
        v3 c = vmul(sky_dir(a, e), SKY_R), r = vmul(vunit(vcross(c, V3(0, 1, 0))), z), u = vmul(vunit(vcross(r, c)), z);
        col k = c_mul(C3(1.f, .93f, .86f), .5f + .5f * u_sat((e / D - 28.f) / 30.f));
        unsigned b = cm_vertex(bk, vadd(c, u), V3(0, 1, 0), k);
        cm_vertex(bk, vsub(vsub(c, u), r), V3(0, 1, 0), k), cm_vertex(bk, vadd(vsub(c, u), r), V3(0, 1, 0), k);
        cm_tri(bk, b, b + 1, b + 2);
    }
    /* clouds: long thin streaks, dark violet on top, the lower edge lit by the sun near its side */
    for (int i = 0; i < 11; i++) {
        float a = saz + ((float)i * 33.f + 20.f * u_hash2(i, 1)) * D, e = (7.f + 13.f * u_hash2(i, 2)) * D;
        float w = (14.f + 18.f * u_hash2(i, 3)) * D, h = (1.f + 1.3f * u_hash2(i, 4)) * D;
        if (fabsf(remainderf(a - paz, 2 * U_PI)) < 12.f * D + w * .5f)
            continue;
        float sun = powf(u_sat(.5f + .5f * cosf(a - saz)), 3.f);
        col top = c_mix(C3(.42f, .22f, .30f), C3(.62f, .34f, .36f), sun), bot = c_mix(C3(.75f, .40f, .36f), C3(1.f, .72f, .46f), sun);
        enum { NS2 = 10 };
        unsigned b = bk->nv;
        for (int j = 0; j <= NS2; j++) {
            float l = (float)j / NS2, th = sinf(l * U_PI), az = a - w * .5f + w * l, off = .3f * h * sinf(l * 9.f + (float)i);
            cm_vertex(bk, vmul(sky_dir(az, e - h * .35f * th + off), SKY_R), V3(0, 1, 0), c_mix(top, bot, th));
            cm_vertex(bk, vmul(sky_dir(az, e + h * th + off), SKY_R), V3(0, 1, 0), top);
        }
        for (int j = 0; j < NS2; j++)
            cm_quad(bk, b + (unsigned)(2 * j), b + (unsigned)(2 * j + 2), b + (unsigned)(2 * j + 3), b + (unsigned)(2 * j + 1));
    }
    /* the far city: three clusters on the horizon, one silhouette color each; windows and red lamps are additive */
    const float caz[3] = { 35.f, 105.f, 175.f }, cw[3] = { 40.f, 28.f, 46.f };
    for (int c = 0; c < 3; c++) {
        col sil = c_mix(C3(.17f, .09f, .17f), C3(.50f, .26f, .27f), .2f + .25f * (float)c);
        float a = saz + caz[c] * D, x = -cw[c] * .5f;
        while (x < cw[c] * .5f) {
            float bw = 1.f + 2.2f * u_hash2((int)(x * 10.f), c), edge = 1.f - fabsf(x) / (cw[c] * .5f);
            float bh = (.8f + (1.f + 6.f * u_hash2((int)(x * 10.f), c + 7)) * edge) * D;
            float a0 = a + x * D, a1 = a0 + bw * D;
            sky_rect(bk, a0, a1, -2.f * D, bh, SKY_R, sil, sil);
            if (u_hash2((int)(x * 10.f), c + 13) > .55f && bh > 3.f * D) {     /* a spire with a red lamp */
                float am = (a0 + a1) * .5f;
                sky_rect(bk, am - .12f * D, am + .12f * D, bh, bh + 1.5f * D, SKY_R, sil, sil);
                sky_rect(ad, am - .25f * D, am + .25f * D, bh + 1.4f * D, bh + 1.8f * D, SKY_R - 1.f, C3(.9f, .1f, .06f), C3(.9f, .1f, .06f));
            }
            for (float wy = .3f * D; wy < bh - .4f * D; wy += .6f * D)           /* rows of windows */
                for (float wx = .2f; wx < bw - .3f; wx += .45f)
                    if (u_hash3((int)(x * 10.f + wx * 10.f), (int)(wy * 900.f), c) > .72f) {
                        col k = u_hash3((int)(wx * 7.f), (int)(wy * 500.f), c + 2) > .2f ? C3(.75f, .5f, .22f) : C3(.3f, .5f, .7f);
                        k = c_mul(k, .55f - .12f * (float)c);
                        sky_rect(ad, a0 + wx * D, a0 + (wx + .26f) * D, wy, wy + .26f * D, SKY_R - 1.f, k, k);
                    }
            x += bw + .15f * u_hash2((int)(x * 10.f), c + 3);
        }
    }
    /* the planet: a sphere lit by the sun (bands of a gas giant), its ring additive, the back half hidden */
    v3 pc = vmul(pd, SKY_R), pr = vunit(vcross(pd, V3(0, 1, 0))), pu = vcross(pr, pd);
    float R = SKY_R * tanf(prad);
    enum { PU = 28, PV = 7 };
    unsigned b = bk->nv;
    for (int j = 0; j <= PV; j++)
        for (int i = 0; i < PU; i++) {
            float rr = (float)j / PV, a = (float)i / PU * 2 * U_PI, x = rr * cosf(a), y = rr * sinf(a);
            v3 n = vadd(vadd(vmul(pr, x), vmul(pu, y)), vmul(pd, -sqrtf(fmaxf(0, 1.f - x * x - y * y))));
            float li = u_sat(vdot(n, vunit(SUN)) * 1.2f + .1f), band = .5f + .5f * sinf(y * 9.f + 1.5f * sinf(y * 23.f));
            col k = c_mix(C3(.42f, .55f, .70f), C3(.72f, .62f, .55f), band);
            k = c_mul(k, .14f + .86f * li);
            k = c_mix(k, C3(.70f, .45f, .45f), .25f * rr * rr);        /* the haze of the air at the rim */
            cm_vertex(bk, vadd(pc, vadd(vmul(pr, x * R), vmul(pu, y * R))), V3(0, 1, 0), k);
            if (j == 0)
                break;
        }
    for (int i = 0; i < PU; i++)
        cm_tri(bk, b, b + 1 + (unsigned)i, b + 1 + (unsigned)((i + 1) % PU));
    for (int j = 1; j < PV; j++)
        for (int i = 0; i < PU; i++) {
            unsigned a0 = b + 1 + (unsigned)((j - 1) * PU + i), a1 = b + 1 + (unsigned)((j - 1) * PU + (i + 1) % PU);
            cm_quad(bk, a0, a0 + PU, a1 + PU, a1);
        }
    for (int i = 0; i < PU; i++) {                 /* its halo: a ring around the disc, additive, the fall-off in RGB */
        float a0 = (float)i / PU * 2 * U_PI, a1 = (float)(i + 1) / PU * 2 * U_PI;
        v3 p0 = vadd(vmul(pr, cosf(a0)), vmul(pu, sinf(a0))), p1 = vadd(vmul(pr, cosf(a1)), vmul(pu, sinf(a1)));
        col hc = C3(.20f, .15f, .24f), z = C3(0, 0, 0);
        sky_quad(ad, vadd(pc, vmul(p0, R)), vadd(pc, vmul(p1, R)), vadd(pc, vmul(p1, R * 1.6f)), vadd(pc, vmul(p0, R * 1.6f)), hc, hc, z, z);
    }
    v3 ra = vunit(vadd(pr, vmul(pu, .32f))), rb = vunit(vadd(vmul(pd, .9f), vmul(vcross(ra, pd), .45f)));
    enum { RN = 64 };
    for (int i = 0; i < RN; i++) {
        float a0 = (float)i / RN * 2 * U_PI, a1 = (float)(i + 1) / RN * 2 * U_PI;
        v3 p[4];
        const float rad[2] = { 1.45f * R, 2.25f * R };
        int hidden = 0;
        for (int q = 0; q < 4; q++) {
            float a = q == 0 || q == 3 ? a0 : a1, r = rad[q / 2];
            v3 o = vadd(vmul(ra, r * cosf(a)), vmul(rb, r * sinf(a)));
            p[q] = vadd(pc, o);
            float lat = sqrtf(vdot(o, o) - vdot(o, pd) * vdot(o, pd));
            hidden |= vdot(o, pd) > 0 && lat < R * 1.02f;
        }
        if (hidden)
            continue;
        float sh = .5f + .5f * cosf((a0 + a1) * .5f - .6f);
        col ki = c_mul(C3(.30f, .26f, .22f), .4f + .6f * sh), ko = c_mul(C3(.18f, .18f, .20f), .4f + .6f * sh);
        sky_quad(ad, p[0], p[1], p[2], p[3], ki, ki, ko, ko);
    }
}

/* ---- the start: grandstand with a crowd, pit building with a control tower, flags ---------------------------------- */
static v3 at_k(int k, float x, float y) { return at(&rings[(k % nring + nring) % nring], x, y); }
static void quad_k(struct cmesh *m, int k0, int k1, float x0, float y0, float x1, float y1, v3 out, col c)   /* from ring k0 to k1 */
{
    quad_out(m, at_k(k0, x0, y0), at_k(k1, x0, y0), at_k(k1, x1, y1), at_k(k0, x1, y1), out, c);
}
static void build_venue(struct cmesh *m, struct cmesh *g, int crowd, int ka, int kb, int tower)   /* rings ka..kb */
{
    const col conc = C3(.42f, .40f, .40f), dark = C3(.20f, .20f, .24f), roofc = C3(.55f, .56f, .60f);
    for (int k = ka; k < kb; k += 2) {
        const struct fr *f = &rings[k];
        v3 up = f->u, rt = f->r;
        /* grandstand on the right: 8 tiers, risers face the track */
        for (int i = 0; i < 8; i++) {
            float x0 = HALF + 4.2f + (float)i * 1.4f, x1 = x0 + 1.4f, y0 = (float)i * 1.f, y1 = y0 + 1.f;
            quad_k(m, k, k + 2, x0, i ? y0 : -1.2f, x0, y1, vmul(rt, -1.f), c_mul(conc, .8f));
            quad_k(m, k, k + 2, x0, y1, x1, y1, up, conc);
            for (int q = 0; q < 3 && crowd; q++) {     /* the crowd: one colored quad for each person */
                float h = u_hash3(k, i, q), l = ((float)q + .2f + .6f * u_hash3(k, i, q + 9)) / 3.f;
                col c = h < .3f ? C3(.7f, .7f, .68f) : c_hsv(u_hash3(k, q, i + 3), .75f, .75f);
                v3 base = vadd(at_k(k, x0 + .5f, y1), vmul(vsub(at_k(k + 2, x0, y1), at_k(k, x0, y1)), l));
                v3 a = base, w = vmul(vunit(vsub(at_k(k + 2, 0, 0), at_k(k, 0, 0))), .3f);
                float ht = .55f + .2f * u_hash3(i, q, k);
                quad_out(m, vsub(a, w), vadd(a, w), vadd(vadd(a, w), vmul(up, ht)), vadd(vsub(a, w), vmul(up, ht)), vmul(rt, -1.f), c);
            }
        }
        quad_k(m, k, k + 2, HALF + 4.2f + 8 * 1.4f, 8.f, HALF + 4.2f + 8 * 1.4f, 12.5f, vmul(rt, -1.f), dark);   /* back wall */
        quad_k(m, k, k + 2, HALF + 4.2f + 8 * 1.4f, -1.2f, HALF + 4.2f + 8 * 1.4f, 12.5f, rt, c_mul(conc, .7f));
        /* the roof: slants forward, strip lights under its front edge */
        quad_k(m, k, k + 2, HALF + 5.5f, 11.2f, HALF + 16.f, 12.8f, up, roofc);
        quad_k(m, k, k + 2, HALF + 5.5f, 11.2f, HALF + 16.f, 12.8f, vmul(up, -1.f), dark);
        quad_k(g, k, k + 2, HALF + 5.6f, 11.05f, HALF + 6.2f, 11.1f, vmul(up, -1.f), C3(1.f, .95f, .8f));
        if ((k - VENUE0) % 6 == 0) {
            track_box(m, f, HALF + 5.5f, HALF + 5.8f, 0, 11.2f, -.15f, .15f, dark);          /* roof post */
            track_box(m, f, HALF + 15.6f, HALF + 15.8f, 12.8f, 15.5f, -.06f, .06f, dark);     /* flag pole */
            col fc = c_hsv(u_hash2(k, 5), .8f, 1.f);
            v3 a = at_k(k, HALF + 15.7f, 15.4f), b = at_k(k, HALF + 15.7f, 14.3f), c = vadd(at_k(k, HALF + 15.7f, 14.85f), vmul(f->t, 1.6f));
            tric(g, a, b, c, fc), tric(g, a, c, b, fc);
        }
        /* pits on the left: a low building with lit garages, a band of signs on the roof */
        float px0 = -HALF - 4.f, px1 = -HALF - 13.f;
        quad_k(m, k, k + 2, px0, 3.f, px0, 5.5f, rt, C3(.32f, .33f, .37f));
        quad_k(m, k, k + 2, px0, 5.5f, px1, 5.5f, up, C3(.26f, .26f, .29f));
        quad_k(m, k, k + 2, px1, -1.2f, px1, 5.5f, vmul(rt, -1.f), C3(.30f, .30f, .33f));
        col team = c_hsv(u_hash2(k / 2, 9), .7f, 1.f);
        quad_k(g, k, k + 2, px0 + .01f, -1.f, px0 + .01f, 3.f, rt, C3(.16f, .13f, .12f));            /* a garage, dim inside */
        quad_k(g, k, k + 2, px0 + .02f, 2.75f, px0 + .02f, 3.f, rt, C3(1.f, .9f, .7f));           /* its lamp strip */
        quad_k(g, k, k + 2, px0 + .02f, -1.f, px0 + .02f, -.6f, rt, c_mul(team, .8f));            /* team color at the foot */
        quad_k(g, k, k + 2, px0 + .01f, 3.8f, px0 + .01f, 5.f, rt, (k / 2) & 1 ? C3(.1f, .6f, .9f) : C3(.9f, .2f, .6f));
        track_box(m, f, px0 - .05f, px0 + .25f, -1.f, 3.2f, -.12f, .12f, dark);                     /* the post between garages */
    }
    if (!tower)
        return;
    /* the control tower over the pits */
    const struct fr *f = &rings[(VENUE0 + VENUE1) / 2];
    track_box(m, f, -HALF - 11.f, -HALF - 6.f, 5.5f, 11.f, -2.5f, 2.5f, C3(.30f, .30f, .34f));
    track_box(g, f, -HALF - 11.2f, -HALF - 5.8f, 11.f, 13.f, -2.7f, 2.7f, C3(.25f, .75f, .85f));
    track_box(m, f, -HALF - 11.4f, -HALF - 5.6f, 13.f, 13.6f, -2.9f, 2.9f, C3(.35f, .35f, .4f));
}

/* an LED board: a grid of cells with one alpha each (GL_ALPHA_TEST: a threshold that moves with t lets the cells
 * appear in a wave); along the track from ring k0 to k1 at x, from height y0 to y1 */
static void build_led(struct cmesh *m, int k0, int k1, float x, float y0, float y1, int rows, int per, int seed)
{
    int cols = (k1 - k0) * per;   /* per: cells for each ring */
    v3 nrm = vmul(rings[k0 % nring].r, x > 0 ? -1.f : 1.f);
    for (int j = 0; j < rows; j++)
        for (int i = 0; i < cols; i++) {
            int k = k0 + i / per;
            float l0 = (float)(i % per) / (float)per + .02f, l1 = (float)(i % per + 1) / (float)per - .02f;
            float ya = y0 + (y1 - y0) * ((float)j + .1f) / (float)rows, yb = y0 + (y1 - y0) * ((float)j + .9f) / (float)rows;
            const struct fr *f = &rings[k % nring], *g = &rings[(k + 1) % nring];
            v3 a = vadd(at(f, x, ya), vmul(vsub(at(g, x, ya), at(f, x, ya)), l0)), b = vadd(at(f, x, ya), vmul(vsub(at(g, x, ya), at(f, x, ya)), l1));
            v3 up = vmul(f->u, yb - ya);
            float ph = (float)i / (float)cols, al = ((float)(int)(15.99f * u_mix(ph, u_hash3(i, j, seed), .25f)) + .5f) / 16.f;
            int band = (i / 8 + seed) % 3;
            col c = band == 0 ? C3(.2f, .9f, 1.f) : band == 1 ? C3(1.f, .3f, .8f) : C3(1.f, .75f, .2f);
            c.a = al;
            if ((j == 0 || j == rows - 1) && (i & 1))
                c = C4(1.f, 1.f, 1.f, al);
            unsigned q = cm_vertex(m, a, nrm, c);
            cm_vertex(m, b, nrm, c), cm_vertex(m, vadd(b, up), nrm, c), cm_vertex(m, vadd(a, up), nrm, c);
            if (vdot(vcross(vsub(b, a), up), nrm) > 0)
                cm_quad(m, q, q + 1, q + 2, q + 3);
            else
                cm_quad(m, q, q + 3, q + 2, q + 1);
        }
}

/* a gate over the track at ring k: two pylons, a beam, light bars (bars go into the glow mesh) */
static void build_gate(struct cmesh *m, struct cmesh *g, int k, col lc)
{
    const struct fr *f = &rings[k % nring];
    const col metal = C3(.30f, .31f, .36f);
    for (int s = -1; s <= 1; s += 2) {
        float x = (float)s * (HALF + 2.6f);
        track_box(m, f, x - .5f, x + .5f, -1.f, 10.5f, -.5f, .5f, metal);
        track_box(m, f, x - .8f, x + .8f, -1.f, .6f, -.8f, .8f, c_mul(metal, .8f));
        track_box(g, f, x - (float)s * .52f - .06f, x - (float)s * .52f + .06f, 1.f, 9.5f, -.3f, .3f, lc);
    }
    track_box(m, f, -HALF - 3.1f, HALF + 3.1f, 9.6f, 11.f, -.6f, .6f, metal);
    track_box(g, f, -HALF - 2.f, HALF + 2.f, 9.45f, 9.6f, -.4f, .4f, lc);
    for (int i = 0; i < 6; i++) {                 /* panels on the beam */
        float x = -6.f + (float)i * 2.4f;
        track_box(g, f, x - .7f, x + .7f, 10.f, 10.6f, .61f, .63f, (i & 1) ? lc : C3(1.f, .95f, .85f));
        track_box(g, f, x - .7f, x + .7f, 10.f, 10.6f, -.63f, -.61f, (i & 1) ? lc : C3(1.f, .95f, .85f));
    }
}
/* a tower beside the track with a beacon on top */
static void build_tower(struct cmesh *m, struct cmesh *g, int k, int side, float hgt)
{
    const struct fr *f = &rings[k % nring];
    float x = (float)side * (HALF + 7.f);
    track_box(m, f, x - 1.2f, x + 1.2f, -1.f, hgt, -1.2f, 1.2f, C3(.20f, .20f, .24f));
    track_box(m, f, x - .7f, x + .7f, hgt, hgt + 4.f, -.7f, .7f, C3(.28f, .28f, .32f));
    for (int i = 1; i < (int)(hgt / 3.f); i++)    /* lit windows in bands */
        track_box(g, f, x - 1.21f, x + 1.21f, (float)i * 3.f, (float)i * 3.f + .35f, -1.f, 1.f, (i % 3) ? C3(.95f, .6f, .25f) : C3(.3f, .7f, 1.f));
}

static void build_decals(struct cmesh *m, int k0, int k1)
{
    for (int k = k0; k < k1; k++) {
        const struct fr *f = &rings[k % nring];
        int kk = k % nring;
        if (kk < 2) {                             /* the start line: a checker band */
            for (int i = 0; i < 16; i++)
                for (int h = 0; h < 2; h++)
                    decal_quad(m, k, -HALF + (float)i, -HALF + (float)i + 1.f, (float)h * .5f, (float)h * .5f + .5f,
                               ((i + h + kk * 2) & 1) ? C3(.95f, .95f, .95f) : C3(.05f, .05f, .06f));
            continue;
        }
        if (kk >= 4 && kk < 22 && (kk % 3) == 1)   /* the start grid: a box for each slot */
            for (int s = -1; s <= 1; s += 2) {
                float x = (float)s * 4.f * (kk % 2 ? 1.f : -1.f);
                decal_quad(m, k, x - 1.6f, x + 1.6f, 0, .12f, C3(.9f, .9f, .9f));
                decal_quad(m, k, x - 1.6f, x - 1.45f, 0, 1.f, C3(.9f, .9f, .9f));
                decal_quad(m, k, x + 1.45f, x + 1.6f, 0, 1.f, C3(.9f, .9f, .9f));
            }
        int pad = 0;
        for (int p = 0; p < npad; p++)            /* the plates of the boost pads */
            if (kk - pad_k[p] >= 0 && kk - pad_k[p] < NARROW)
                decal_quad(m, k, -2.15f, 2.15f, 0, 1, C3(.10f, .12f, .22f)), pad = 1;
        if ((kk % 3) == 0 && !pad)                /* the seams across the panels */
            decal_quad(m, k, -HALF, HALF, 0, .05f, C3(.07f, .07f, .08f));
        if ((kk % 3) == 0)                        /* lane dashes */
            for (int s = -1; s <= 1; s += 2)
                decal_quad(m, k, (float)s * 2.67f - .14f, (float)s * 2.67f + .14f, 0, 1, C3(.85f, .85f, .8f));
        if (fabsf(f->curv) > .012f && (kk % 6) == 3) {     /* chevrons that point into the turn */
            float dir = f->curv > 0 ? 1.f : -1.f, wd = .45f;
            for (int i = 0; i < 3; i++) {
                float xc = dir * (-3.5f + (float)i * 2.4f), tip = xc + dir * 1.2f;
                const float xa[4] = { xc - wd, xc + wd, tip + wd, tip - wd }, la[4] = { 0, 0, .5f, .5f };
                const float xb[4] = { tip - wd, tip + wd, xc + wd, xc - wd }, lb[4] = { .5f, .5f, 1.f, 1.f };
                decal_poly(m, k, xa, la, C3(1.f, .6f, .1f));
                decal_poly(m, k, xb, lb, C3(1.f, .6f, .1f));
            }
        }
    }
}

/* ---- the racers: nose to +z, up +y ------------------------------------------------------------------------------- */
struct rpaint { col a, b; };
static const struct rpaint paint[NR] = { { { .85f, .08f, .10f, 1 }, { .95f, .95f, .95f, 1 } }, { { .08f, .30f, .90f, 1 }, { 1.f, .55f, .05f, 1 } },
                                         { { .85f, .80f, .08f, 1 }, { .08f, .08f, .10f, 1 } }, { { .05f, .62f, .32f, 1 }, { .92f, .92f, .90f, 1 } },
                                         { { .48f, .12f, .78f, 1 }, { .75f, .78f, .82f, 1 } }, { { .92f, .92f, .94f, 1 }, { .05f, .65f, .85f, 1 } } };
static const col engine_col[NR] = { { 1.f, .45f, .2f, 1 }, { .3f, .6f, 1.f, 1 }, { .6f, 1.f, .3f, 1 }, { .3f, 1.f, .7f, 1 },
                                    { .8f, .4f, 1.f, 1 }, { .3f, .9f, 1.f, 1 } };
static v3 hull_pos(float u, float v)
{
    float z = u_mix(2.9f, -2.4f, v), a = u * 2 * U_PI;
    float w = .9f * powf(sinf(u_clamp(v * 1.1f, 0, 1) * U_PI * .5f), .8f) * u_mix(1.f, .8f, u_step(.65f, 1.f, v));
    float hgt = .46f * powf(sinf(u_clamp(v * 1.4f, 0, 1) * U_PI * .5f), 1.1f) * u_mix(.55f, 1.f, u_step(0, .55f, v));
    float c = cosf(a), s = sinf(a);
    float sx = (c > 0 ? 1.f : -1.f) * powf(fabsf(c), .6f), sy = (s > 0 ? 1.f : -1.f) * powf(fabsf(s), .8f);
    return V3(w * sx, hgt * sy * (s > 0 ? 1.f : .55f), z);
}
static void hull_fn(float u, float v, v3 *p, v3 *n, col *c, void *arg)
{
    const struct rpaint *pt = (const struct rpaint *)arg;
    float e = .004f, vv = u_clamp(v, .02f, .98f);
    *p = hull_pos(u, v);
    *n = vunit(vcross(vsub(hull_pos(u, vv + e), hull_pos(u, vv - e)), vsub(hull_pos(u + e, vv), hull_pos(u - e, vv))));
    float top = sinf(u * 2 * U_PI);
    *c = top < -.2f ? C3(.1f, .1f, .12f) : (fabsf(cosf(u * 2 * U_PI)) < .25f && v > .15f && v < .8f) ? pt->b : pt->a;
    if (v < .03f)
        *c = C3(.12f, .12f, .14f);
}
static struct gbuf build_racer(int i, int lo)       /* lo: the version for far racers and the rear view */
{
    struct cmesh m = { 0 };
    struct mesh s = { 0 };
    const struct rpaint *pt = &paint[i];
    const int n = lo ? 8 : 14;
    cm_surface(&m, lo ? 10 : 18, lo ? 8 : 16, hull_fn, (void *)pt);
    for (int k = 0; k < 2; k++) {
        float x = k ? -1.1f : 1.1f;
        m_cone(&s, -2.4f, .5f, .32f, .26f, n, lo ? 1 : 3, 0);
        cm_add(&m, &s, m4_mul(m4_trans(x, -.02f, 0), m4_rot(90, 1, 0, 0)), c_mul(pt->a, .75f), NULL, NULL);
        m_cone(&s, -1.9f, -1.5f, .335f, .33f, n, 1, 0);
        cm_add(&m, &s, m4_mul(m4_trans(x, -.02f, 0), m4_rot(90, 1, 0, 0)), pt->b, NULL, NULL);
        m_free(&s);
        m_torus(&s, .31f, .06f, n, lo ? 3 : 4);
        cm_add(&m, &s, m4_mul(m4_trans(x, -.02f, .5f), m4_rot(90, 1, 0, 0)), C3(.8f, .82f, .85f), NULL, NULL);
        m_free(&s);
        m_cone(&s, -2.7f, -2.4f, .24f, .32f, n, 1, 1);          /* nozzle */
        cm_add(&m, &s, m4_mul(m4_trans(x, -.02f, 0), m4_rot(90, 1, 0, 0)), C3(.15f, .15f, .17f), NULL, NULL);
        m_free(&s);
        cm_box(&m, m4_trans(x * .7f, 0, -.9f), .3f, .06f, .5f, pt->a);                       /* pylon to the hull */
        cm_box(&m, m4_mul(m4_trans(x * .45f, .5f, -1.95f), m4_rot(k ? 14.f : -14.f, 0, 0, 1)), .04f, .3f, .22f, c_mul(pt->a, .8f));   /* struts */
    }
    cm_box(&m, m4_trans(0, -.08f, 2.3f), 1.45f, .035f, .2f, pt->b);                         /* front wing */
    cm_box(&m, m4_trans(0, .8f, -2.0f), .95f, .035f, .24f, pt->b);                          /* rear wing */
    if (!lo) {                                    /* small parts for the close shots */
        for (int k = 0; k < 2; k++) {
            float x = k ? -1.f : 1.f;
            cm_box(&m, m4_trans(x * .97f, .74f, -2.02f), .025f, .17f, .27f, pt->a);           /* end plates of the wing */
            cm_box(&m, m4_mul(m4_trans(x * 1.22f, .36f, -1.75f), m4_rot(x * 20.f, 0, 0, 1)), .02f, .16f, .38f, pt->b);  /* fins */
        }
        cm_box(&m, m4_trans(0, .55f, -2.1f), .26f, .17f, .02f, pt->b);                       /* number plate under the wing */
        static const unsigned char seg[7] = { 0, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d };       /* 7 segments: a..g = bits 0..6 */
        const float sx[7] = { 0, -.07f, -.07f, 0, .07f, .07f, 0 }, sy[7] = { .12f, .06f, -.06f, -.12f, -.06f, .06f, 0 };
        for (int j = 0; j < 7; j++)                   /* the number, seen from behind (screen right is -x) */
            if (seg[i + 1 < 7 ? i + 1 : 6] & (1u << j)) {
                int vert = j == 1 || j == 2 || j == 4 || j == 5;
                cm_box(&m, m4_trans(sx[j], .55f + sy[j], -2.125f), vert ? .014f : .06f, vert ? .05f : .014f, .006f, pt->a);
            }
        struct mesh h = { 0 };
        m_sphere(&h, .15f, 10, 7);                    /* the pilot's helmet under the canopy, a dark visor */
        cm_add(&m, &h, m4_trans(0, .42f, .15f), pt->b, NULL, NULL);
        m_free(&h);
        cm_box(&m, m4_trans(0, .44f, .29f), .11f, .045f, .02f, C3(.05f, .05f, .07f));
    }
    struct gbuf b = cg_upload(&m);
    cm_free(&m);
    return b;
}
static void canopy_fn(float u, float v, v3 *p, v3 *n, col *c, void *arg)
{
    (void)arg;
    float a = u * U_PI, b = v * U_PI;               /* the upper half of an ellipsoid */
    v3 q = V3(cosf(a) * sinf(b), sinf(a) * sinf(b), cosf(b));
    *p = V3(.36f * q.x, .3f * q.y + .3f, .95f * q.z + .35f);
    *n = vunit(V3(q.x / .36f, q.y / .3f, q.z / .95f));
    *c = C4(.05f, .09f, .16f, .55f);
}

/* ---- init -------------------------------------------------------------------------------------------------------- */
static int race_init(int level)
{
    level_ = level;
    fine_range = level == 1 ? 110.f : level == 2 ? 150.f : 200.f;
    /* arc length table */
    enum { M = NS * 8 };
    float *cum = (float *)malloc((M + 1) * sizeof *cum);
    if (!cum)
        return 1;
    cum[0] = 0;
    v3 prev = raw(0);
    for (int i = 1; i <= M; i++) {
        v3 p = raw((float)i / M * 2 * U_PI);
        cum[i] = cum[i - 1] + sqrtf(vdot(vsub(p, prev), vsub(p, prev)));
        prev = p;
    }
    tlen = cum[M];
    for (int k = 0, i = 0; k <= NS; k++) {
        float s = tlen * (float)k / NS;
        while (i < M - 1 && cum[i + 1] < s)
            i++;
        float f = (s - cum[i]) / (cum[i + 1] - cum[i] + 1e-9f);
        tab_th[k] = ((float)i + u_clamp(f, 0, 1)) / M * 2 * U_PI;
    }
    free(cum);
    nring = (int)(tlen / 2.f);
    nring -= nring % CH;
    ring_len = tlen / (float)nring;
    nchunk = nring / CH;
    rings = (struct fr *)malloc((size_t)nring * sizeof *rings);
    chunks = (struct chunk *)calloc((size_t)nchunk, sizeof *chunks);
    if (!rings || !chunks)
        return 1;
    for (int k = 0; k < nring; k++)
        rings[k] = frame_at((float)k * ring_len);

    static const col gc[3] = { { .2f, .8f, 1.f, 1 }, { 1.f, .25f, .8f, 1 }, { 1.f, .6f, .15f, 1 } };
    for (int g = 0; g < NGATE; g++)
        gate_s[g] = (float)(g * nring / NGATE + 6) * ring_len, gate_col[g] = gc[g % 3];
    arch_k[0] = nring * 30 / 100, arch_k[1] = nring * 68 / 100;
    loop_mid = V3(0, 0, 0);
    for (int k = 0; k < nring; k++)
        loop_mid = vadd(loop_mid, rings[k].p);
    loop_mid = vmul(loop_mid, 1.f / (float)nring);
    npad = 0;                                     /* boost pads on straight parts, away from the gates and the start */
    for (int k = 30, last = -1000; k < nring - 20 && npad < NPAD; k++) {
        int ok = k - last > 50 && !near_gate(k, 10) && abs(k - arch_k[0]) > 8 && abs(k - arch_k[1]) > 8;
        for (int j = 0; j < NARROW && ok; j++)
            ok = fabsf(rings[k + j].curv) < .006f;
        if (ok)
            pad_k[npad++] = k, last = k;
    }
    for (int c = 0; c < nchunk; c++) {
        struct chunk *ch = &chunks[c];
        struct cmesh fm = { 0 }, cmh = { 0 }, rm = { 0 }, gm = { 0 }, dm = { 0 }, lm = { 0 }, em = { 0 }, xm = { 0 };   /* xm: the glow of the coarse copies, not used */
        int k0 = c * CH, k1 = k0 + CH;
        build_road(&fm, k0, k1, 1);
        build_road(&cmh, k0, k1, 0);
        build_rock(&rm, k0, k1, level_ >= 3 ? 2 : 3);
        build_neon(&gm, k0, k1);
        build_decals(&dm, k0, k1);
        build_lines(&lm, k0, k1);
        for (int a = 0; a < NARCH; a++)
            if (arch_k[a] >= k0 && arch_k[a] < k1)
                build_arch(&rm, arch_k[a]);
        for (int k = k0 + 3; k < k1; k += 6)          /* light poles, on alternating sides, with pools of light */
            if (!near_gate(k, 4)) {
                int sd = (k / 6) & 1 ? 1 : -1;
                build_pole(&fm, &gm, k, sd), build_pole(&cmh, &xm, k, sd);
            }
        if (c == 0) {                                 /* the start: grandstand, pits, an LED band in front of the crowd */
            for (int k = VENUE0; k < VENUE1; k += 2)
                quad_k(&fm, k, k + 2, HALF + 3.75f, .3f, HALF + 3.75f, 1.9f, vmul(rings[k].r, -1.f), C3(.05f, .05f, .07f));
            build_led(&em, VENUE0, VENUE1, HALF + 3.7f, .4f, 1.8f, 2, 2, 1);
        } else if (c % 3 == 2) {                      /* a billboard on the outer side */
            int kb = k0 + CH / 2 - 2, sd = rings[kb].curv > 0 ? 1 : -1;
            float x = (float)sd * (HALF + 4.6f);
            if (!near_gate(kb, 8)) {
                for (int e = 0; e < 2; e++)
                    track_box(&fm, &rings[kb + e * 5], x + (float)sd * .3f - .12f, x + (float)sd * .3f + .12f, -1.f, 3.f, -.12f, .12f, C3(.25f, .25f, .3f));
                for (int k = kb; k < kb + 5; k++)
                    quad_k(&fm, k, k + 1, x + (float)sd * .1f, 2.8f, x + (float)sd * .1f, 7.2f, vmul(rings[k].r, -(float)sd), C3(.05f, .05f, .07f));
                build_led(&em, kb, kb + 5, x, 3.f, 7.f, 8, 4, c);
            }
        }
        for (int g = 0; g < NGATE; g++) {
            int kg = (int)(gate_s[g] / ring_len + .5f);
            if (kg >= k0 && kg < k1) {
                build_gate(&fm, &gm, kg, gate_col[g]);
                build_gate(&cmh, &xm, kg, gate_col[g]);
            }
        }
        if ((c % 2) == 1) {
            int kt = k0 + CH / 2, side = (c % 4) == 1 ? 1 : -1;
            if (rings[kt].curv * (float)side < 0)
                side = -side;                     /* on the outer side of the turn */
            build_tower(&fm, &gm, kt, side, 22.f + 10.f * u_hash2(c, 3));
            build_tower(&cmh, &xm, kt, side, 22.f + 10.f * u_hash2(c, 3));
        }
        ch->fine = cg_upload(&fm), ch->coarse = cg_upload(&cmh), ch->rock = cg_upload(&rm), ch->glow = cg_upload(&gm), ch->decal = cg_upload(&dm);
        ch->line = cg_upload(&lm), ch->led = cg_upload(&em);
        v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
        for (unsigned i = 0; i < rm.nv; i++) {
            const float *p = rm.v[i].p;
            lo = V3(fminf(lo.x, p[0]), fminf(lo.y, p[1]), fminf(lo.z, p[2])), hi = V3(fmaxf(hi.x, p[0]), fmaxf(hi.y, p[1]), fmaxf(hi.z, p[2]));
        }
        ch->c = vmul(vadd(lo, hi), .5f);
        ch->r = sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) * .5f;
        cm_free(&fm), cm_free(&cmh), cm_free(&rm), cm_free(&gm), cm_free(&dm), cm_free(&lm), cm_free(&em), cm_free(&xm);
    }
    build_ground();
    for (int q = 0; q < NVEN; q++) {             /* the start in pieces, each with its glow (a piece that the near plane
                                                  * cuts costs CPU time for each triangle) */
        struct cmesh vm = { 0 }, vx = { 0 };
        int ka = VENUE0 + q * (VENUE1 - VENUE0) / NVEN, kb = VENUE0 + (q + 1) * (VENUE1 - VENUE0) / NVEN;
        build_venue(&vm, &vx, 1, ka, kb, q == NVEN / 2);
        venue[q] = cg_upload(&vm), venue_glow[q] = cg_upload(&vx);
        v3 lo = V3(1e9f, 1e9f, 1e9f), hi = V3(-1e9f, -1e9f, -1e9f);
        for (unsigned i = 0; i < vm.nv; i++) {
            const float *pp = vm.v[i].p;
            lo = V3(fminf(lo.x, pp[0]), fminf(lo.y, pp[1]), fminf(lo.z, pp[2])), hi = V3(fmaxf(hi.x, pp[0]), fmaxf(hi.y, pp[1]), fmaxf(hi.z, pp[2]));
        }
        venue_c[q] = vmul(vadd(lo, hi), .5f), venue_r[q] = sqrtf(vdot(vsub(hi, lo), vsub(hi, lo))) * .5f;
        cm_free(&vm), cm_free(&vx);
    }
    for (int i = 0; i < NR; i++)
        racer_buf[i] = build_racer(i, 0), racer_lo[i] = build_racer(i, 1);
    for (int p = 0; p < npad; p++)                /* the arrows of the boost pads (they light up in turn) */
        for (int j = 0; j < NARROW; j++) {
            struct cmesh am = { 0 };
            int k = pad_k[p] + j;
            const float xa[4] = { -1.7f, -1.1f, .3f, -.3f }, la[4] = { .05f, .05f, .7f, .7f };
            const float xb[4] = { 1.1f, 1.7f, .3f, -.3f }, lb[4] = { .05f, .05f, .7f, .7f };
            decal_poly(&am, k, xa, la, C3(1, 1, 1));
            decal_poly(&am, k, xb, lb, C3(1, 1, 1));
            for (unsigned v = 0; v < 8 && v < am.nv; v++)
                memcpy(arrow_p[p][j][v], am.v[v].p, sizeof arrow_p[p][j][v]);
            for (unsigned q = 0; q < 12 && q < am.ni; q++)
                arrow_q[q] = am.ix[q];
            cm_free(&am);
        }
    struct cmesh m = { 0 };
    cm_surface(&m, 14, 6, canopy_fn, NULL);
    canopy_buf = cg_upload(&m);
    cm_free(&m);
    cm_skydome(&m, 260.f, C3(.05f, .05f, .17f), C3(.98f, .50f, .32f), C3(.30f, .16f, .17f), SUN, C4(1.f, .78f, .45f, .95f));
    {   /* no dome below the horizon (the clear color is the haze there): one layer less on the lower lines */
        unsigned n = 0;
        for (unsigned i = 0; i + 2 < m.ni; i += 3) {
            float y = fmaxf(m.v[m.ix[i]].p[1], fmaxf(m.v[m.ix[i + 1]].p[1], m.v[m.ix[i + 2]].p[1]));
            if (y > -1.f)
                m.ix[n] = m.ix[i], m.ix[n + 1] = m.ix[i + 1], m.ix[n + 2] = m.ix[i + 2], n += 3;
        }
        m.ni = n;
        for (unsigned i = 0; i < m.nv; i++)
            if (m.v[i].p[1] < 0)
                m.v[i].c[0] = 199, m.v[i].c[1] = 107, m.v[i].c[2] = 84;
    }
    dome = cg_upload(&m);
    cm_free(&m);
    struct cmesh am = { 0 };
    build_sky(&m, &am);
    sky_back = cg_upload(&m), sky_add = cg_upload(&am);
    cm_free(&m), cm_free(&am);
    return 0;
}

/* ---- the race: where is each racer ------------------------------------------------------------------------------- */
/* Each racer: the speed of the pack plus a slow swing along the track (overtaking) and a swing across. Racers that are
 * near each other along the track push apart across it. Racer 0 is the one the cameras follow. */
static const float r_off[NR] = { 0, -6, -12, -19, -25, -32 }, r_amp[NR] = { 5, 8, 9, 7, 10, 8 };
static const float r_per[NR] = { 12, 15, 20, 17, 13, 19 }, r_ph[NR] = { 0, 1.3f, 4.f, 2.2f, 5.1f, .7f };
static const float x_per[NR] = { 7, 9.5f, 11, 8, 10.5f, 12.5f }, x_ph[NR] = { 0, 2.f, 4.1f, 1.f, 3.3f, 5.5f };
struct rstate { float s, x, y; };
static float racer_s(int i, float t) { return tlen / LAP * t + r_off[i] + r_amp[i] * sinf(2 * U_PI * t / r_per[i] + r_ph[i]); }
static float racer_x0(int i, float t) { return 4.2f * sinf(2 * U_PI * t / x_per[i] + x_ph[i]); }
static struct rstate racer_at(int i, float t)
{
    struct rstate r;
    r.s = racer_s(i, t);
    float x = racer_x0(i, t), push = 0;
    for (int j = 0; j < NR; j++) {
        if (j == i)
            continue;
        float w = 1.f - u_step(4.5f, 8.f, fabsf(r.s - racer_s(j, t))), dx = x - racer_x0(j, t);
        push += w * dx / sqrtf(dx * dx + .01f) * fmaxf(0, 3.7f - fabsf(dx)) * .55f;
    }
    r.x = u_clamp(x + push, -5.8f, 5.8f);
    r.y = .85f + .08f * sinf(t * 3.1f + (float)i * 2.f);
    return r;
}
/* the racers of this frame */
static struct racer { GLfloat m[16]; struct fr f; struct rstate r; } rc_now[NR];
static void racers_update(float t)
{
    for (int i = 0; i < NR; i++) {
        struct racer *q = &rc_now[i];
        q->r = racer_at(i, t);
        q->f = frame_at(q->r.s);
        float dx = racer_at(i, t + .05f).x - racer_at(i, t - .05f).x;          /* yaw into the lane change */
        v3 p = at(&q->f, q->r.x, q->r.y), fw = vunit(vadd(q->f.t, vmul(q->f.r, u_clamp(dx * .25f, -.08f, .08f))));
        float wob = .05f * sinf(t * 2.3f + (float)i) - u_clamp(dx * .6f, -.2f, .2f);
        v3 u0 = vunit(vsub(q->f.u, vmul(fw, vdot(q->f.u, fw))));             /* orthonormal: u0 normal to fw */
        v3 l0 = vcross(u0, fw);
        v3 u = vunit(vadd(u0, vmul(l0, wob))), l = vcross(u, fw);
        const GLfloat m[16] = { l.x, l.y, l.z, 0, u.x, u.y, u.z, 0, fw.x, fw.y, fw.z, 0, p.x, p.y, p.z, 1 };
        memcpy(q->m, m, sizeof m);
        q->f.p = p;
    }
}

/* ---- draw -------------------------------------------------------------------------------------------------------- */
/* Four lights (the light time grows with each light at each vertex): the sun, the head light of racer 0 and the two
 * nearest gates ahead. A gate light fades in at 150 units and out 40 units behind; there are never more than two gates
 * in that window, so a light slot changes its gate only while it is dark. */
static void lights(void)
{
    const GLfloat sun[4] = { SUN.x, SUN.y, SUN.z, 0 };
    glLightfv(GL_LIGHT0, GL_POSITION, sun);
    const struct racer *q = &rc_now[0];
    v3 fw = V3(q->m[8], q->m[9], q->m[10]), up = V3(q->m[4], q->m[5], q->m[6]);
    v3 p = vadd(q->f.p, vadd(vmul(fw, 2.6f), vmul(up, .1f))), d = vunit(vsub(fw, vmul(up, .12f)));
    const GLfloat pp[4] = { p.x, p.y, p.z, 1 }, dd[3] = { d.x, d.y, d.z };
    glLightfv(GL_LIGHT1, GL_POSITION, pp);
    glLightfv(GL_LIGHT1, GL_SPOT_DIRECTION, dd);
    float s0 = q->r.s;
    int slot = 0;
    for (int g = 0; g < NGATE && slot < 2; g++) {
        float ds = gate_s[g] - s0;
        ds -= floorf((ds + 40.f) / tlen) * tlen;          /* -40 .. tlen - 40 */
        if (ds >= 150.f)
            continue;
        float k = u_step(-40.f, -15.f, ds) * (1.f - u_step(100.f, 150.f, ds));
        struct fr f = frame_at(gate_s[g]);
        v3 gp = at(&f, 0, 8.5f);
        const GLfloat gpp[4] = { gp.x, gp.y, gp.z, 1 };
        const GLfloat dc[4] = { gate_col[g].r * k, gate_col[g].g * k, gate_col[g].b * k, 1 };
        glLightfv(GL_LIGHT2 + slot, GL_POSITION, gpp);
        glLightfv(GL_LIGHT2 + slot, GL_DIFFUSE, dc);
        glLightfv(GL_LIGHT2 + slot, GL_SPECULAR, dc);
        slot++;
    }
    for (; slot < 2; slot++) {
        const GLfloat z[4] = { 0, 0, 0, 1 };
        glLightfv(GL_LIGHT2 + slot, GL_DIFFUSE, z);
        glLightfv(GL_LIGHT2 + slot, GL_SPECULAR, z);
    }
}
static void setup_lights(void)
{
    const GLfloat sd[4] = { 1.1f, .58f, .34f, 1 }, amb[4] = { .20f, .17f, .30f, 1 }, zero[4] = { 0, 0, 0, 1 };
    const GLfloat hd[4] = { 1.8f, 1.75f, 1.6f, 1 };
    glEnable(GL_LIGHTING);
    for (int i = 0; i < 4; i++)
        glEnable(GL_LIGHT0 + i), glLightfv(GL_LIGHT0 + i, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, sd), glLightfv(GL_LIGHT0, GL_SPECULAR, sd);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, hd), glLightfv(GL_LIGHT1, GL_SPECULAR, hd);
    glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, 28.f), glLightf(GL_LIGHT1, GL_SPOT_EXPONENT, 6.f);
    glLightf(GL_LIGHT1, GL_LINEAR_ATTENUATION, .02f), glLightf(GL_LIGHT1, GL_QUADRATIC_ATTENUATION, .004f);
    for (int i = 2; i < 4; i++)
        glLightf(GL_LIGHT0 + i, GL_LINEAR_ATTENUATION, .03f), glLightf(GL_LIGHT0 + i, GL_QUADRATIC_ATTENUATION, .006f);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, zero);
}
static void spec(float k, float shin)
{
    const GLfloat s[4] = { k, k, k, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, s);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, shin);
}

/* additive batch: glow discs and heat trails of a view go into one draw call (a draw call costs CPU time) */
enum { BV = 1400, BI = 3000 };
static GLfloat bp[BV * 3];
static GLubyte bc[BV * 4];
static GLushort bix[BI];
static int bnv, bni;
static void b_vert(v3 p, col c)
{
    bp[bnv * 3] = p.x, bp[bnv * 3 + 1] = p.y, bp[bnv * 3 + 2] = p.z;
    bc[bnv * 4] = (GLubyte)(u_sat(c.r) * 255), bc[bnv * 4 + 1] = (GLubyte)(u_sat(c.g) * 255);
    bc[bnv * 4 + 2] = (GLubyte)(u_sat(c.b) * 255), bc[bnv * 4 + 3] = 255;
    bnv++;
}
static void b_glow(const struct cam *c, v3 pos, float radius, col k)   /* a disc, the color fades to black in RGB */
{
    enum { N = 10 };
    if (bnv + N + 1 > BV || bni + 3 * N > BI)
        return;
    GLushort o = (GLushort)bnv;
    b_vert(pos, c_mul(k, k.a));
    for (int i = 0; i < N; i++) {
        float a = (float)i / (float)N * 2 * U_PI;
        b_vert(vadd(pos, vadd(vmul(c->right, radius * cosf(a)), vmul(c->up, radius * sinf(a)))), C3(0, 0, 0));
        bix[bni++] = o, bix[bni++] = (GLushort)(o + 1 + i), bix[bni++] = (GLushort)(o + 1 + (i + 1) % N);
    }
}
/* heat trails behind the engines: two crossed ribbons for each engine */
static void b_trails(const struct racer *q, col ec, float t, int i)
{
    enum { SEG = 4 };
    if (bnv + 4 * 2 * (SEG + 1) > BV || bni + 4 * SEG * 6 > BI)
        return;
    v3 l = V3(q->m[0], q->m[1], q->m[2]), u = V3(q->m[4], q->m[5], q->m[6]), f = V3(q->m[8], q->m[9], q->m[10]), o = q->f.p;
    for (int e = 0; e < 2; e++)
        for (int rb = 0; rb < 2; rb++) {
            v3 side = rb ? u : l;
            v3 base = vadd(o, vadd(vmul(l, e ? -1.1f : 1.1f), vadd(vmul(f, -2.75f), vmul(u, -.02f))));
            float len = 5.5f + .5f * sinf(t * 23.f + (float)(i * 2 + e));
            for (int k = 0; k <= SEG; k++) {
                float a = (float)k / SEG, w = u_mix(.16f, .04f, a), b = (1.f - a) * (1.f - a) * .5f;
                v3 m = vadd(base, vmul(f, -len * a));
                b_vert(vadd(m, vmul(side, -w)), c_mul(ec, b));
                b_vert(vadd(m, vmul(side, w)), c_mul(ec, b));
                if (k < SEG) {
                    GLushort a0 = (GLushort)(bnv - 2);
                    bix[bni++] = a0, bix[bni++] = a0 + 1, bix[bni++] = a0 + 3, bix[bni++] = a0, bix[bni++] = a0 + 3, bix[bni++] = a0 + 2;
                }
            }
        }
}
static void b_flush(void)
{
    if (bni) {
        glVertexPointer(3, GL_FLOAT, 0, bp);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, bc);
        glDrawElements(GL_TRIANGLES, bni, GL_UNSIGNED_SHORT, bix);
    }
    bnv = bni = 0;
}

/* the world for one view; rear: the coarse version for the rear view */
/* soft shadows of the racers: an ellipse on the road, gray in the center and white at the rim; the blend multiplies it
 * into the picture (GL_DST_COLOR, GL_ZERO), no light, no fog, no depth write; called with polygon offset on */
static void draw_shadows(const struct cam *cam, float th, float zfar)
{
    enum { N = 12, NV = 2 * N + 1 };
    static GLfloat p[NR * NV * 3];
    static GLubyte c[NR * NV * 4];
    static GLushort ix[NR * N * 9];
    int n = 0, ni = 0;
    for (int i = 0; i < NR; i++) {
        const struct racer *q = &rc_now[i];
        if (s_outside(cam, q->f.p, 6.f, th, zfar))
            continue;
        const GLfloat *m = q->m;
        v3 u = q->f.u, fm = V3(m[8], m[9], m[10]), f = vunit(vsub(fm, vmul(u, vdot(fm, u)))), l = vcross(u, f);
        v3 sd = vunit(vsub(vmul(vunit(SUN), -1.f), vmul(u, vdot(vmul(vunit(SUN), -1.f), u))));   /* away from the sun */
        v3 o = vsub(q->f.p, vmul(u, q->r.y - .02f));
        float lift = u_sat((q->r.y - .4f) * 1.2f);   /* higher: lighter */
        for (int j = 0; j < NV; j++) {
            v3 v = o;
            float g = j == 0 ? .22f : j <= N ? .42f : 1.f;
            if (j > 0) {
                float a = (float)((j - 1) % N) / N * 2 * U_PI, r = j <= N ? .6f : 1.f;
                v3 d = vadd(vmul(f, 3.2f * r * cosf(a) - .2f), vmul(l, 1.9f * r * sinf(a)));
                v = vadd(o, vadd(d, vmul(sd, 1.6f * r * fmaxf(0, vdot(d, sd)) / (r * 2.f) + .5f)));   /* a long shadow */
            }
            g = u_mix(g, 1.f, .4f * lift);
            GLfloat *pp = &p[(n + j) * 3];
            GLubyte *cc = &c[(n + j) * 4];
            pp[0] = v.x, pp[1] = v.y, pp[2] = v.z;
            cc[0] = (GLubyte)(g * 255.f), cc[1] = (GLubyte)(g * 247.f), cc[2] = (GLubyte)(fminf(1.f, g * 1.08f) * 255.f), cc[3] = 255;
        }
        for (int j = 0; j < N; j++) {
            unsigned a0 = (unsigned)(n + 1 + j), a1 = (unsigned)(n + 1 + (j + 1) % N);
            ix[ni++] = (GLushort)n, ix[ni++] = (GLushort)a0, ix[ni++] = (GLushort)a1;
            ix[ni++] = (GLushort)a0, ix[ni++] = (GLushort)(a0 + N), ix[ni++] = (GLushort)(a1 + N);
            ix[ni++] = (GLushort)a0, ix[ni++] = (GLushort)(a1 + N), ix[ni++] = (GLushort)a1;
        }
        n += NV;
    }
    if (!ni)
        return;
    glDisable(GL_FOG);
    glEnable(GL_BLEND);
    glBlendFunc(GL_DST_COLOR, GL_ZERO);
    glDepthMask(GL_FALSE);
    glPolygonOffset(-2.f, -4.f);
    glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glVertexPointer(3, GL_FLOAT, 0, p);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
    glDrawElements(GL_TRIANGLES, ni, GL_UNSIGNED_SHORT, ix);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glPolygonOffset(-1.f, -2.f);
    glEnable(GL_FOG);
}
static void draw_world(const struct cam *cam, float t, int rear, float zfar)   /* zfar: of the cull and the fog */
{
    const GLfloat haze[4] = { .78f, .42f, .33f, 1 };
    const float th = rear ? .8f : 1.25f;
    if (!rear) {                                  /* the rear view has its own sky */
        s_dome_draw(&dome, cam->eye);
        glPushMatrix();                           /* stars, clouds, the city, the planet (no depth: in order) */
        glDisable(GL_DEPTH_TEST), glDisable(GL_CULL_FACE);
        glTranslatef(cam->eye.x, cam->eye.y, cam->eye.z);
        glEnableClientState(GL_COLOR_ARRAY);
        cg_draw(&sky_back);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE);
        cg_draw(&sky_add);                        /* windows, lamps and the ring of the planet: additive */
        glPopMatrix();
        s_glow_begin();
        glDisable(GL_DEPTH_TEST);
        v3 sp = vadd(cam->eye, vmul(vunit(SUN), 240.f));
        s_glow(cam, sp, 40.f, C4(1.f, .55f, .25f, .8f));
        s_glow(cam, sp, 11.f, C4(1.f, .92f, .7f, 1.f));
        s_glow_end();
    }

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_COLOR_MATERIAL);
    glEnable(GL_FOG);
    glFogf(GL_FOG_MODE, GL_EXP2);                 /* dusty air: the haze grows with the square of the distance */
    glFogf(GL_FOG_DENSITY, 1.9f / zfar);
    glFogfv(GL_FOG_COLOR, haze);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_NORMAL_ARRAY), glEnableClientState(GL_COLOR_ARRAY);
    lights();

    /* track, rock, gates, towers */
    static unsigned char vis[256], fine[256];
    for (int c = 0; c < nchunk && c < 256; c++) {
        const struct chunk *ch = &chunks[c];
        vis[c] = !s_outside(cam, ch->c, ch->r, th, zfar);
        v3 d = vsub(ch->c, cam->eye);
        fine[c] = !rear && sqrtf(vdot(d, d)) - ch->r < fine_range;
    }
    spec(.45f, 18.f);                             /* a sheen on the road from the low sun and the gate lights */
    for (int c = 0; c < nchunk && c < 256; c++)
        if (vis[c])
            cg_draw(fine[c] ? &chunks[c].fine : &chunks[c].coarse);
    for (int q = 0; q < NVEN; q++)                /* the start (not in the rear view) */
        if ((venue_vis[q] = !rear && !s_outside(cam, venue_c[q], venue_r[q], th, zfar)))
            cg_draw(&venue[q]);
    spec(0, 1);
    glShadeModel(GL_FLAT);
    glDisable(GL_LIGHT1);                         /* the head light does not reach the rock (fewer lights: less fill time) */
    for (int c = 0; c < nchunk && c < 256 && !rear; c++)    /* the rear view has no rock (fill time) */
        if (vis[c])
            cg_draw(&chunks[c].rock);
    for (int q = 0; q < NSECT && !rear && high_cam; q++)   /* the floor only from the high camera: from a low one
                                                            * it costs CPU time in the clip (large triangles) */
        for (int h = 0; h < 2; h++)
            if (ground[q][h].ni && !s_outside(cam, ground_c[q][h], ground_r[q][h], th, zfar))
                cg_draw(&ground[q][h]);
    glEnable(GL_LIGHT1);
    glShadeModel(GL_SMOOTH);
    if (!rear) {                                  /* decals: lit (paint), then glowing (no light) */
        spec(.45f, 18.f);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(-1.f, -2.f);
        for (int c = 0; c < nchunk && c < 256; c++)
            if (vis[c] && fine[c])
                cg_draw(&chunks[c].decal);
        spec(0, 1);
        glDisable(GL_LIGHTING);
        glDisableClientState(GL_NORMAL_ARRAY);
        for (int c = 0; c < nchunk && c < 256; c++)
            if (vis[c] && fine[c])
                cg_draw(&chunks[c].line);
        draw_shadows(cam, th, zfar);              /* soft shadows under the racers: multiplied into the road */
        glEnableClientState(GL_NORMAL_ARRAY);
        glEnable(GL_LIGHTING);
        glDisable(GL_POLYGON_OFFSET_FILL);
    }

    /* racers */
    static unsigned char rv[NR];
    for (int i = 0; i < NR; i++)
        rv[i] = !(rear && i == 0) && !s_outside(cam, rc_now[i].f.p, 3.f, th, zfar);
    spec(.9f, 50.f);
    for (int i = 0; i < NR; i++)
        if (rv[i]) {
            glPushMatrix();
            glMultMatrixf(rc_now[i].m);
            v3 d = vsub(rc_now[i].f.p, cam->eye);
            cg_draw(rear || vdot(d, d) > 45.f * 45.f ? &racer_lo[i] : &racer_buf[i]);
            glPopMatrix();
        }
    spec(0, 1);

    /* emissive parts: neon, gate bars, windows, lamps (no light, with fog) */
    glDisable(GL_LIGHTING);
    glDisableClientState(GL_NORMAL_ARRAY);
    for (int c = 0; c < nchunk && c < 256; c++)
        if (vis[c])
            cg_draw(&chunks[c].glow);
    for (int q = 0; q < NVEN; q++)
        if (venue_vis[q])
            cg_draw(&venue_glow[q]);
    if (!rear) {                                  /* LED boards: each cell has one alpha, the alpha test wipes them */
        float ph = t * .21f - floorf(t * .21f), v = ph < .5f ? ph * 2.f : 2.f - ph * 2.f;
        glEnable(GL_ALPHA_TEST);
        glAlphaFunc(GL_GREATER, floorf(v * 16.99f) / 16.f);
        for (int c = 0; c < nchunk && c < 256; c++)
            if (vis[c] && fine[c] && chunks[c].led.ni)
                cg_draw(&chunks[c].led);
        glDisable(GL_ALPHA_TEST);
    }
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnable(GL_LIGHTING);

    /* canopies: glass, one alpha for all vertices, specular */
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    spec(1.f, 80.f);
    for (int i = 0; i < NR; i++)
        if (rv[i] && !rear) {                     /* (too small in the rear view) */
            glPushMatrix();
            glMultMatrixf(rc_now[i].m);
            cg_draw(&canopy_buf);
            glPopMatrix();
        }
    spec(0, 1);
    glDisable(GL_BLEND);

    /* additive: the arrows of the boost pads (a pulse runs forward), heat trails, glows */
    s_glow_begin();
    if (!rear) {
        int na = 0;
        for (int p = 0; p < npad; p++) {
            int c = pad_k[p] / CH;
            if (!vis[c] || !fine[c])
                continue;
            for (int j = 0; j < NARROW; j++) {
                float ph = t * 2.2f - (float)j * .2f, b = .25f + .75f * powf(1.f - (ph - floorf(ph)), 3.f);
                for (int v = 0; v < 8; v++)
                    arrow_c[p][j][v][0] = (GLubyte)(.15f * b * 255.f), arrow_c[p][j][v][1] = (GLubyte)(.75f * b * 255.f),
                    arrow_c[p][j][v][2] = (GLubyte)(b * 255.f), arrow_c[p][j][v][3] = 255;
                for (int q = 0; q < 12; q++)
                    arrow_ix[na++] = (GLushort)((p * NARROW + j) * 8 + arrow_q[q]);
            }
        }
        if (na) {                                 /* all arrows in one draw call */
            glEnable(GL_FOG);
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(-2.f, -4.f);
            glVertexPointer(3, GL_FLOAT, 0, arrow_p);
            glColorPointer(4, GL_UNSIGNED_BYTE, 0, arrow_c);
            glDrawElements(GL_TRIANGLES, na, GL_UNSIGNED_SHORT, arrow_ix);
            glDisable(GL_POLYGON_OFFSET_FILL);
            glDisable(GL_FOG);
        }
    }
    for (int i = 0; i < NR; i++)
        if (rv[i])
            b_trails(&rc_now[i], engine_col[i], t, i);
    for (int i = 0; i < NR; i++) {
        if (!rv[i])
            continue;
        const GLfloat *m = rc_now[i].m;
        v3 l = V3(m[0], m[1], m[2]), u = V3(m[4], m[5], m[6]), f = V3(m[8], m[9], m[10]), p = V3(m[12], m[13], m[14]);
        for (int k = 0; k < 2; k++) {
            v3 e = vadd(p, vadd(vmul(l, k ? -1.1f : 1.1f), vadd(vmul(f, -2.75f), vmul(u, -.02f))));
            b_glow(cam, e, .7f + .08f * sinf(t * 37.f + (float)(i * 2 + k)), c_mix(engine_col[i], C3(1, 1, 1), .35f));
        }
        v3 hl = vadd(p, vadd(vmul(f, 2.75f), vmul(u, .05f)));
        if (vdot(vsub(cam->eye, hl), f) > 0)          /* the head light only from the front */
            b_glow(cam, hl, .65f, C4(.9f, .95f, 1.f, 1.f));
    }
    if (!rear)
        for (int c = 1; c < nchunk; c += 2) {     /* beacons, blinking */
            if (!vis[c])
                continue;
            int kt = c * CH + CH / 2, side = (c % 4) == 1 ? 1 : -1;
            if (rings[kt].curv * (float)side < 0)
                side = -side;
            float hgt = 22.f + 10.f * u_hash2(c, 3), b = u_step(.6f, 1.f, sinf(t * 4.f + (float)c));
            v3 p = at(&rings[kt], (float)side * (HALF + 7.f), hgt + 4.4f);
            b_glow(cam, p, 2.6f, C4(1.f, .15f, .1f, .25f + .75f * b));
        }
    b_flush();
    s_glow_end();
    glDisable(GL_FOG), glDisable(GL_LIGHTING), glDisable(GL_CULL_FACE);
}

/* screen-space bars: x, y, w, h in pixels from the lower left */
static void bar(float x, float y, float w, float h)
{
    const GLfloat p[8] = { x, y, x + w, y, x, y + h, x + w, y + h };
    glVertexPointer(2, GL_FLOAT, 0, p);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* ---- cameras: four shots of 10 s (chase, beside the track, high over the track, in front of the pack) ------------ */
static float wrap_d(float d) { return d - floorf(d / tlen + .5f) * tlen; }   /* -tlen/2 .. tlen/2 */
static int clear_spot(float s)                    /* no gate, tower or arch at the arc length s */
{
    for (int g = 0; g < NGATE; g++)
        if (fabsf(wrap_d(s - gate_s[g])) < 9.f)
            return 0;
    for (int a = 0; a < NARCH; a++)
        if (fabsf(wrap_d(s - (float)arch_k[a] * ring_len)) < 50.f)
            return 0;
    int k = (int)(s / ring_len) % nring;
    if (k < 0)
        k += nring;
    int c = k / CH;
    if ((c & 1) && abs(k - (c * CH + CH / 2)) * ring_len < 14.f)
        return 0;
    return 1;
}
static float clear_s(float s)
{
    for (int i = 0; i < 20 && !clear_spot(s); i++)
        s += 3.f;
    return s;
}
static int shot_camera(float t, int w, int h, struct cam *cam)
{
    const struct racer *q = &rc_now[0];
    int shot = (int)floorf(t / 10.f) & 3;
    float ts = floorf(t / 10.f) * 10.f;
    v3 eye, aim;
    float roll = 0, fov = 58.f;
    if (shot == 0) {                              /* chase: low and close behind racer 0 */
        struct fr fc = frame_at(q->r.s - 8.5f), fa = frame_at(q->r.s + 14.f);
        eye = at(&fc, q->r.x * .85f, 2.7f), aim = at(&fa, q->r.x * .6f, .8f);
        roll = -q->f.bank * 180.f / U_PI * .75f;
    } else if (shot == 1) {                       /* a drone over the road, beside and a bit ahead of racer 0 */
        float side = ((int)floorf(t / 40.f) & 1) ? 1.f : -1.f;
        struct fr fc = frame_at(q->r.s + 3.5f), fa = frame_at(q->r.s - 2.f);
        eye = at(&fc, side * 5.f, 3.7f), aim = at(&fa, q->r.x * .7f, 1.1f);   /* away from the rock: CPU time of the clip */
        roll = -fc.bank * 180.f / U_PI * .4f;
        fov = 60.f;
    } else if (shot == 2) {                       /* high over the track, slower than the pack: it comes from below */
        float sa = clear_s(racer_s(0, ts + 5.f) + 6.f), sc = sa + (t - ts - 5.f) * tlen / LAP * .75f;
        struct fr f = frame_at(sc);
        eye = at(&f, f.curv > 0 ? 3.f : -3.f, 21.f);
        aim = at(&q->f, q->r.x * .5f, 0);
        fov = 52.f;
    } else {                                      /* in front of the pack, looking back */
        float sm = q->r.s;
        for (int i = 1; i < NR; i++)
            sm = fmaxf(sm, rc_now[i].r.s);
        struct fr fc = frame_at(sm + 9.f), fa = frame_at(q->r.s - 8.f);
        eye = at(&fc, q->r.x * .5f, 2.f), aim = at(&fa, q->r.x * .5f, .6f);
        roll = q->f.bank * 180.f / U_PI * .5f;
        fov = 56.f;
    }
    *cam = s_camera_roll(eye, aim, roll, fov, ZNEAR, ZFAR, w, h);
    return shot;
}

static void race_draw(double td, int w, int h)
{
    float t = (float)td;
    racers_update(t);
    const struct racer *q = &rc_now[0];

    glViewport(0, 0, w, h);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(.78f, .42f, .33f, 1);
    glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    struct cam cam;
    int shot = shot_camera(t, w, h, &cam);
    high_cam = shot == 2;
    setup_lights();
    draw_world(&cam, t, 0, ZFAR);

    /* the rear view (in the chase shot): a frame at the top center (the HUD is in the upper right corner); at the
     * start of the race it opens after the grandstand (CPU time) */
    float mopen = t < 10.f ? u_clamp((t - 3.2f) / .35f, 0.f, 1.f) : 1.f;
    if (shot == 0 && mopen > 0.f) {
        /* The frame, its depth and a stencil mask are cleared with glScissor. The rear camera draws with the full
         * viewport and a projection that maps its view into the frame; the stencil test keeps it there. (A small
         * glViewport or a scissor for the draw calls would work the same in OpenGL, but sgpuGL then transforms on
         * the CPU.) */
        int mw = w * 26 / 100, mf = mw * 30 / 100, mh = (int)((float)mf * mopen) | 1, mx = (w - mw) / 2;
        int my = h - mf - h * 3 / 100 + (mf - mh) / 2, bd = 6;
        glEnable(GL_SCISSOR_TEST);
        glScissor(mx - bd, my - bd, mw + 2 * bd, mh + 2 * bd);
        glClearColor(.06f, .06f, .08f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glScissor(mx, my, mw, mh);
        glClearStencil(1);
        glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
        glClearStencil(0);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(GL_EQUAL, 1, 0xFF);
        glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        /* the sky of the rear view: a gradient in the frame */
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrthof(0, (float)w, 0, (float)h, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glDisable(GL_DEPTH_TEST), glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_CULL_FACE), glDisable(GL_BLEND);
        glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDisableClientState(GL_NORMAL_ARRAY);
        glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_COLOR_ARRAY);
        const GLfloat sq[8] = { (float)mx, (float)my, (float)(mx + mw), (float)my, (float)mx, (float)(my + mh), (float)(mx + mw), (float)(my + mh) };
        static const GLubyte sk[16] = { 200, 108, 84, 255, 200, 108, 84, 255, 70, 44, 80, 255, 70, 44, 80, 255 };
        glVertexPointer(2, GL_FLOAT, 0, sq);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, sk);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisableClientState(GL_COLOR_ARRAY);
        /* the rear camera */
        struct fr fb = frame_at(q->r.s - 30.f);
        v3 reye = at(&q->f, 0, 1.5f), raim = at(&fb, q->r.x * .5f, .2f);
        const float fov = 26.f, tq = ZNEAR * tanf(fov * U_PI / 360.f), rq = tq * (float)mw / (float)mh;
        struct cam rc = s_camera_roll(reye, raim, q->f.bank * 180.f / U_PI * .5f, fov, ZNEAR, ZFAR, mw, mh);
        const float sx = (float)mw / (float)w, sy = (float)mh / (float)h;
        const float cx = 2.f * ((float)mx + (float)mw * .5f) / (float)w - 1.f, cy = 2.f * ((float)my + (float)mh * .5f) / (float)h - 1.f;
        const GLfloat post[16] = { sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, 1, 0, cx, cy, 0, 1 };
        glMatrixMode(GL_PROJECTION);
        glLoadMatrixf(post);
        glFrustumf(-rq, rq, -tq, tq, ZNEAR, ZFAR);
        glMatrixMode(GL_MODELVIEW);
        draw_world(&rc, t, 1, 60.f);
        glDisable(GL_STENCIL_TEST);
    }

    /* the HUD of the game: bars with XOR (visible on every background) and a red channel bar (color mask) */
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof(0, (float)w, 0, (float)h, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST), glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_BLEND), glDisable(GL_CULL_FACE);
    glDisableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
    glBindBuffer(GL_ARRAY_BUFFER, 0), glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    float sc = (float)h / 1080.f, ds = racer_s(0, t + .05f) - racer_s(0, t - .05f);   /* units in 0.1 s */
    float speed = u_clamp((ds * 10.f / (tlen / LAP) - .6f) * 1.2f, .05f, 1.f), lap = q->r.s / tlen - floorf(q->r.s / tlen);
    glEnable(GL_COLOR_LOGIC_OP);
    glLogicOp(GL_XOR);
    glColor4f(.2f, .9f, 1.f, 1);
    int nseg = 20;
    for (int i = 0; i < nseg; i++) {               /* speed: segments that grow in height */
        float on = (float)i < speed * (float)nseg ? 1.f : .25f;
        float bh = (14.f + (float)i * 3.2f) * sc * on;
        bar((60.f + (float)i * 16.f) * sc, 60.f * sc, 11.f * sc, bh);
    }
    glColor4f(1.f, .75f, .2f, 1);
    bar(w * .5f - 360.f * sc, 40.f * sc, 720.f * sc * lap, 8.f * sc);          /* lap progress */
    for (int i = 0; i <= 8; i++)
        bar(w * .5f - 360.f * sc + 90.f * sc * (float)i - 1.f, 34.f * sc, 2.f * sc, 20.f * sc);
    glDisable(GL_COLOR_LOGIC_OP);
    glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_FALSE);   /* boost: the red channel only, the scene stays visible */
    glColor4f(1, 1, 1, 1);
    float boost = .5f + .5f * sinf(2 * U_PI * t / 9.f);
    bar((float)w - 90.f * sc, 60.f * sc, 24.f * sc, 300.f * sc * boost);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisableClientState(GL_VERTEX_ARRAY);
    glEnable(GL_DEPTH_TEST);
    for (int i = 0; i < 8; i++)
        glDisable(GL_LIGHT0 + i);
    glLightf(GL_LIGHT1, GL_SPOT_CUTOFF, 180.f);
    glDisable(GL_COLOR_MATERIAL);
}

static void race_fini(void)
{
    for (int c = 0; chunks && c < nchunk; c++) {
        struct chunk *ch = &chunks[c];
        g_free(&ch->fine), g_free(&ch->coarse), g_free(&ch->rock), g_free(&ch->glow), g_free(&ch->decal), g_free(&ch->line), g_free(&ch->led);
    }
    for (int i = 0; i < NR; i++)
        g_free(&racer_buf[i]), g_free(&racer_lo[i]);
    g_free(&canopy_buf), g_free(&dome), g_free(&sky_back), g_free(&sky_add);
    for (int q = 0; q < NSECT; q++)
        g_free(&ground[q][0]), g_free(&ground[q][1]);
    for (int q = 0; q < NVEN; q++)
        g_free(&venue[q]), g_free(&venue_glow[q]);
    free(chunks), free(rings);
    chunks = NULL, rings = NULL;
}

const struct gltest gltest_race = { "race", "hover race at dusk: six racers in a pack, four camera shots, banked spline track in culled chunks with two resolutions, road panels with a sheen and pools of lamp light, faceted canyon and rock arches (GL_FLAT), a grandstand with a crowd, pits and a control tower, desert floor with buttes, polygon offset decals, glowing edge strips and boost pads, LED boards (GL_ALPHA_TEST), soft racer shadows (GL_DST_COLOR, GL_ZERO), spot head light and fading gate lights, specular racers with glass canopies, heat trails and glows (additive), GL_FOG GL_EXP2, sky with stars, clouds, a far city and a ringed planet, rear view with glScissor clears and a stencil mask, HUD bars with GL_XOR logic op and glColorMask", 3, race_init, race_draw, race_fini };
