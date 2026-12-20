/* "voxel": islands made of cubes with a village, block figures that jump around, animals, a wind mill, a light house,
 * a boat, a balloon and a dragon, by day and by night. Pure OpenGL ES 1.1, no textures.
 *
 *   world        a grid of 96 x 40 x 96 cubes (grass, earth, stone, sand, snow, trees, houses, a tower, a mill, a farm,
 *                a light house, a bridge, a bank of sand with palms). Only the faces next to air are in the mesh (36
 *                chunks, culled against the view; in each chunk the faces of a direction are one group, and the groups
 *                that look away from the camera are not drawn). Each face has its own color with a small random
 *                change, the shadow of the sun (a ray through the grid at the start) and ambient occlusion at its 4
 *                vertices from the 3 neighbor cubes of each corner: the smooth dark corners replace the detail of a
 *                texture.
 *   small parts  finer than a cube, only in the shots that are close: shutters, sills, flower boxes and bars at the
 *                windows, door steps, the roof of the well, market stalls with awnings, benches, barrels, a cart, a
 *                fence and a scarecrow at the farm; flat pieces seen from both sides (no culling): lines of small
 *                flags, grass and flowers with a color gradient
 *   light        GL_LIGHTING with one directional sun and ambient, GL_COLOR_MATERIAL: each side of a cube has its shade.
 *                In the night three positional lights more (of: village, tower, mill, boat, the flash of a rocket, the
 *                light house as a spot light with GL_SPOT_CUTOFF), and one for the fire of the dragon.
 *   water        the sea floor and translucent water (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA) around the islands, the deep
 *                sea opaque; a grid, because the fog is computed at the vertices. In the plane of the water with
 *                GL_POLYGON_OFFSET_FILL: foam at the shore that comes and goes, lines of light on the waves, the wake
 *                of the boat. The sun glitters (additive).
 *   figures      head, body, arms and legs are boxes with model matrices (glTranslatef, glRotatef); the face is a grid
 *                of 4 x 4 colored cells. They jump from cube to cube on circles, some dance in a ring around the well,
 *                two work with a tool, one sails. Small animals hop.
 *   machines     the sails of the mill turn, a boat sails around the islands, a balloon drifts, birds flap their
 *                wings, a dragon of 14 boxes with wings flies its round (glMultMatrixf for each part) and breathes fire
 *   blending     shadows below the figures (GL_POLYGON_OFFSET_FILL), clouds, smoke and fire as squares that face the
 *                camera, each with one alpha; additive (GL_ONE, GL_ONE, the fall-off in the color): the glow of the sun,
 *                the moon and the lamps, the stars, fire flies, the beam of the light house, the sparks of the fire
 *                works (GL_LINES)
 *   without light  a flag on the tower that waves in the wind, butterflies in the village
 *   sky          a gradient above the horizon, its colors and those of the fog and the light follow the time of the day
 *   camera       seven shots of 12 s: the islands, the village, a walk through it, the dragon, the boat, the mill,
 *                from above. Then the sun sets and the shots repeat in the night (a period of 168 s).
 * Level 1, 2, 3: 30, 45, 60 trees, 5, 7, 9 figures, 8, 12, 16 animals and 3, 5, 7 birds. */
#include "gl_show.h"
#include "gltests.h"

#define N 96
#define OX 10           /* the place of the village in the grid */
#define OZ 18
#define MX 41.5f        /* the middle of the main island */
#define MZ 49.5f
#define WX 48.f         /* the middle of the world: the cameras, the dragon and the boat turn around it */
#define WZ 44.f
#define H 40
#define PX0 83.f        /* the bank of sand with the palms */
#define PZ0 81.f
#define WL 4            /* the water level */
#define CH 16           /* cubes of a chunk */
enum { AIR, GRASS, DIRT, STONE, SAND, SNOW, WOOD, LEAF, LEAF2, PLANK, ROOF, BRICK, LAMP, PATH, WHEAT, PUMPKIN, ROOF2, PINE, WELL, SOIL, WHITE, DOOR, NTYPE };

static uint8_t vox[N][H][N];
static uint8_t hm[N][N];                  /* the height of the ground of a column */
static uint8_t top[N][N];                 /* the height of the highest cube of a column + 1 */
static struct { struct gbuf g; v3 c; float r; unsigned off[6]; } chunk[(N / CH) * (N / CH)];   /* off: the groups of faces +z, up, -z, +x, -x */
static struct gbuf head[4], body[4], arm[4], leg[4], pet[3], cloud, tool, sails, boat, bird, wing, dragon[4], dwing[2], balloon;
static int nfig, npet, nbird;
static v3 mill, tower_top, beacon;     /* the hub of the mill, the top of the tower, the lamp of the light house */
static int ntrees;
enum { MAXLAMP = 160 };
static struct cmesh lampm;
static struct gbuf lampg;
static v3 lamp_p[MAXLAMP];                /* the middle of each lamp cube */
static int nlamp;
static float village_y, farm_y;
static v3 sun;
/* the small parts of a place, finer than a cube: boxes, and flat pieces that are seen from both sides. `shots`: a bit
 * for each camera shot that is close enough to show them */
enum { ZVILLAGE, ZFARM, ZMILL, ZBANK, NZONE };
static struct { struct gbuf solid, flat; unsigned shots; } zone[NZONE];
/* the parts at the walls of the houses: those of a wall are drawn when the camera is in front of it (at: a point of it) */
static struct { struct gbuf solid, flat; v3 at, n; } wallp[12];
/* the sea: the cells of the deep sea, the blocks of the sea floor and of the water around the islands */
enum { SG = 16, SB = 8, NBL = N / SB };
static GLfloat sea_deep[(SG * SG - 4 + 8 * 5) * 18], sea_floor[(NBL + 4) * (NBL + 4) * 18], sea_water[NBL * NBL * 18];
static int nv_deep, nv_floor, nv_water;
enum { MAXFOAM = 220 };                   /* the foam at the shore: three groups of cells, each fades on its own */
static GLfloat foam[3][MAXFOAM * 18];
static int nv_foam[3];

static int solid(int x, int y, int z)
{
    return x >= 0 && x < N && z >= 0 && z < N && y < H && (y < 0 || vox[x][y][z] != AIR);
}
static void put(int x, int y, int z, int t)
{
    if (x >= 0 && x < N && z >= 0 && z < N && y >= 0 && y < H)
        vox[x][y][z] = (uint8_t)t;
}
/* the height of the ground: the main island and a small one in the north east; the deep sea floor is flat */
static int column(int x, int z)
{
    float dx = ((float)x - MX) / 36.f, dz = ((float)z - MZ) / 36.f, f1 = u_sat(1.18f - 1.15f * (dx * dx + dz * dz));
    float ex = ((float)x - 83.5f) / 11.f, ez = ((float)z - 18.5f) / 11.f, f2 = .62f * u_sat(1.15f - 1.2f * (ex * ex + ez * ez));
    float fall = f1 > f2 ? f1 : f2;
    int h = (int)(1.5f + fall * (3.2f + 14.f * powf(u_fbm2((float)x * .050f + 4.f, (float)z * .050f + 9.f, 4), 1.35f)));
    float pr = ((float)x - PX0) * ((float)x - PX0) + ((float)z - PZ0) * ((float)z - PZ0);     /* a bank of sand in the south east */
    if (pr < 22.f && (int)(WL + 2.4f - .13f * pr) > h)
        h = (int)(WL + 2.4f - .13f * pr);
    return h < WL - 2 ? WL - 2 : h;
}
static void tree(int x, int z, int y0, uint32_t *s)
{
    int pine = y0 >= 11, hgt = pine ? 2 : 3 + (int)(u_rnd(s) * 3.f), leaf = pine ? PINE : u_rnd(s) < .25f ? LEAF2 : LEAF;
    if (pine) {
        static const int rad[7] = { 2, 1, 2, 1, 1, 0, 0 };
        for (int dy = 0; dy < 7; dy++)
            for (int a = -rad[dy]; a <= rad[dy]; a++)
                for (int b = -rad[dy]; b <= rad[dy]; b++)
                    if (abs(a) + abs(b) <= rad[dy] + (rad[dy] > 1))
                        put(x + a, y0 + hgt + dy, z + b, leaf);
    } else {
        for (int dy = -1; dy <= 2; dy++) {
            int r = dy < 1 ? 2 : 1;
            for (int a = -r; a <= r; a++)
                for (int b = -r; b <= r; b++)
                    if (!(abs(a) == r && abs(b) == r && (r == 2 || dy == 2)))
                        put(x + a, y0 + hgt + dy, z + b, leaf);
        }
    }
    for (int y = 0; y < hgt + (pine ? 5 : 1); y++)
        put(x, y0 + y, z, WOOD);
}
static void palm(int x, int z, int hgt)
{
    int y0 = hm[x][z];
    for (int y = 0; y < hgt; y++)
        put(x, y0 + y, z, WOOD);
    put(x, y0 + hgt, z, LEAF);
    for (int q = 0; q < 4; q++) {
        int dx = q == 0 ? 1 : q == 1 ? -1 : 0, dz = q == 2 ? 1 : q == 3 ? -1 : 0;
        put(x + dx, y0 + hgt, z + dz, LEAF), put(x + 2 * dx, y0 + hgt - 1, z + 2 * dz, q & 1 ? LEAF : PINE);
    }
}
/* the houses of the village: place x, z, size x, z, roof, the door in the wall +x (else +z) */
static const int hs[3][6] = { { 33, 23, 7, 6, ROOF, 0 }, { 42, 33, 5, 5, ROOF2, 0 }, { 31, 35, 5, 4, ROOF, 1 } };
/* a house: walls of planks with lit windows and a door, a roof in steps */
static void house(int hx, int hz, int sx, int sz, int hy, int roof, int door_x)
{
    for (int x = 0; x < sx; x++)
        for (int z = 0; z < sz; z++) {
            int wall = x == 0 || x == sx - 1 || z == 0 || z == sz - 1;
            int door = door_x ? (x == sx - 1 && z == sz / 2) : (z == sz - 1 && x == sx / 2);
            int window = (x == 0 || x == sx - 1) ? (z > 0 && z < sz - 1 && (z & 1) == (sz / 2 + 1) % 2) : (x > 0 && x < sx - 1 && (x & 1) == (sx / 2 + 1) % 2);
            for (int y = 0; y < 3; y++)     /* filled: no faces inside, and a window shines to the outside only */
                put(hx + x, hy + y, hz + z, !wall ? PLANK : door && y < 2 ? DOOR : y == 1 && window && !door ? LAMP : PLANK);
        }
    for (int k = 0; k < 5; k++)
        for (int x = -1 + k; x <= sx - k; x++)
            for (int z = -1 + k; z <= sz - k; z++)
                put(hx + x, hy + 3 + k, hz + z, roof);
    put(hx + 1, hy + 5, hz + 1, BRICK), put(hx + 1, hy + 6, hz + 1, BRICK), put(hx + 1, hy + 7, hz + 1, BRICK);   /* the chimney */
}
static int in_rect(int x, int z, int x0, int z0, int x1, int z1) { return x >= x0 && x <= x1 && z >= z0 && z <= z1; }
static void build_world(int ntree)
{
    memset(vox, 0, sizeof vox);
    int hv = column(OX + 38, OZ + 32), hf = column(OX + 25, OZ + 33) < WL + 2 ? WL + 2 : column(OX + 25, OZ + 33);
    village_y = (float)hv, farm_y = (float)hf;
    for (int x = 0; x < N; x++)
        for (int z = 0; z < N; z++) {
            int h = column(x, z);
            if (in_rect(x, z, OX + 30, OZ + 22, OX + 47, OZ + 40))
                h = hv;                               /* the village is flat */
            if (in_rect(x, z, OX + 21, OZ + 29, OX + 29, OZ + 38))
                h = hf;                               /* the farm */
            hm[x][z] = (uint8_t)h;
            for (int y = 0; y < h; y++)
                vox[x][y][z] = (uint8_t)(y < h - 3 ? STONE : y < h - 1 ? DIRT : h >= 15 ? SNOW : h >= 13 ? STONE : h <= WL + 1 ? SAND : GRASS);
        }
    /* the village: three houses, a well, lamp posts, paths, a dock */
    for (int k = 0; k < 3; k++)
        house(OX + hs[k][0], OZ + hs[k][1], hs[k][2], hs[k][3], hv, hs[k][4], hs[k][5]);
    for (int x = 37; x <= 39; x++)
        for (int z = 32; z <= 34; z++)
            put(OX + x, hv, OZ + z, x == 38 && z == 33 ? WELL : BRICK);
    static const int post[4][2] = { { 34, 31 }, { 43, 31 }, { 36, 39 }, { 45, 39 } };
    for (int k = 0; k < 4; k++) {
        for (int y = 0; y < 3; y++)
            put(OX + post[k][0], hv + y, OZ + post[k][1], WOOD);
        put(OX + post[k][0], hv + 3, OZ + post[k][1], LAMP);
    }
    for (int x = 30; x <= 47; x++)
        put(OX + x, hv - 1, OZ + 31, PATH), put(OX + x, hv - 1, OZ + 36, PATH);
    for (int z = 29; z <= 39; z++)
        put(OX + 36, hv - 1, OZ + z, PATH), put(OX + 41, hv - 1, OZ + z, PATH);
    /* the farm: soil, rows of wheat, pumpkins */
    for (int x = 22; x <= 28; x++)
        for (int z = 30; z <= 37; z++) {
            put(OX + x, hf - 1, OZ + z, SOIL);
            if ((z & 1) == 0)
                put(OX + x, hf, OZ + z, u_hash2(x, z) < .14f ? PUMPKIN : WHEAT);
        }
    /* the tower on the highest point of the main island, the mill on the highest point away from it */
    int tx = 20, tz = 20, best = 0, mx = 44, mz = 14, mbest = 0, lx = 83, lz = 18, lbest = 0;
    for (int x = 8; x < 70; x++)
        for (int z = 8; z < N - 8; z++)
            if (hm[x][z] > best && !in_rect(x, z, OX + 19, OZ + 20, OX + 49, OZ + 42) && (x < 62 || z > 40))
                best = hm[x][z], tx = x, tz = z;
    for (int x = 8; x < 70; x++)
        for (int z = 8; z < N - 12; z++)
            if (hm[x][z] > mbest && hm[x][z] < 13 && !in_rect(x, z, OX + 19, OZ + 20, OX + 49, OZ + 42) && (x < 62 || z > 40) &&
                (x - tx) * (x - tx) + (z - tz) * (z - tz) > 20 * 20)
                mbest = hm[x][z], mx = x, mz = z;
    for (int x = 74; x < N - 4; x++)
        for (int z = 8; z < 30; z++)
            if (hm[x][z] > lbest)
                lbest = hm[x][z], lx = x, lz = z;
    for (int x = -1; x <= 1; x++)
        for (int z = -1; z <= 1; z++)
            for (int y = hm[tx + x][tz + z]; y < best + 7; y++)
                put(tx + x, y, tz + z, y == best + 4 && (x == 0 || z == 0) && (x || z) ? LAMP : BRICK);
    for (int x = -2; x <= 2; x++)
        for (int z = -2; z <= 2; z++) {
            put(tx + x, best + 7, tz + z, BRICK);
            if ((abs(x) == 2 || abs(z) == 2) && ((x + z) & 1) == 0)
                put(tx + x, best + 8, tz + z, BRICK);
        }
    tower_top = V3((float)tx + .5f, (float)best + 9.f, (float)tz + .5f);
    for (int x = -1; x <= 1; x++)
        for (int z = -1; z <= 1; z++) {
            for (int y = hm[mx + x][mz + z]; y < mbest + 8; y++)
                put(mx + x, y, mz + z, y < mbest + 2 ? BRICK : y == mbest + 4 && x == 0 && z == 1 ? LAMP : PLANK);
            put(mx + x, mbest + 8, mz + z, ROOF);
        }
    put(mx, mbest + 9, mz, ROOF);
    mill = V3((float)mx + .5f, (float)mbest + 6.5f, (float)mz + 2.15f);
    /* the light house on the small island: bands of white and red, a gallery, the lamp */
    for (int x = -1; x <= 1; x++)
        for (int z = -1; z <= 1; z++)
            for (int y = hm[lx + x][lz + z]; y < lbest + 11; y++)
                if (!(x && z) || y < lbest + 2)
                    put(lx + x, y, lz + z, ((y - lbest) / 2) & 1 ? ROOF : WHITE);
    for (int x = -2; x <= 2; x++)
        for (int z = -2; z <= 2; z++)
            if (abs(x) + abs(z) < 4)
                put(lx + x, lbest + 11, lz + z, BRICK), put(lx + x, lbest + 14, lz + z, abs(x) + abs(z) < 3 ? ROOF : AIR);
    put(lx, lbest + 12, lz, LAMP), put(lx, lbest + 13, lz, LAMP), put(lx, lbest + 15, lz, ROOF);
    beacon = V3((float)lx + .5f, (float)lbest + 13.f, (float)lz + .5f);
    /* a bridge of planks from the small island to the main one, on posts */
    for (int k = 0; k <= 120; k++) {
        float f = (float)k / 120.f;
        int x = (int)u_mix((float)lx, MX + 14.f, f), z = (int)u_mix((float)lz, MZ - 12.f, f);
        for (int q = 0; q < 3; q++) {
            int bx = x + (q == 1), bz = z + (q == 2);
            if (hm[bx][bz] <= WL) {
                put(bx, WL, bz, PLANK);
                if (q == 0 && k % 12 == 0)
                    for (int y = hm[bx][bz]; y < WL; y++)
                        put(bx, y, bz, WOOD);
            }
        }
    }
    for (int x = OX + 48; x < OX + 64; x++)         /* the dock */
        for (int z = OZ + 33; z <= OZ + 34; z++)
            if (hm[x][z] <= WL)
                put(x, WL, z, PLANK), put(x, WL - 1, z, (x & 3) == 0 ? WOOD : AIR);
    palm(81, 79, 5), palm(85, 82, 4), palm(82, 84, 6);
    uint32_t s = 99;
    for (int k = 0, n = 0; k < 1500 && n < ntree; k++) {
        int x = 5 + (int)(u_rnd(&s) * (N - 10)), z = 5 + (int)(u_rnd(&s) * (N - 10)), t = vox[x][hm[x][z] - 1][z];
        int ok = (t == GRASS || (t == STONE && hm[x][z] < 15)) && !in_rect(x, z, OX + 18, OZ + 19, OX + 50, OZ + 43) &&
                 !(abs(x - tx) < 5 && abs(z - tz) < 5) && !(abs(x - mx) < 5 && z > mz - 5 && z < mz + 9) && !(abs(x - lx) < 5 && abs(z - lz) < 5) && !(abs(x - (int)PX0) < 7 && abs(z - (int)PZ0) < 7);
        for (int a = -3; a <= 3 && ok; a++)
            for (int b = -3; b <= 3 && ok; b++)
                ok = vox[x + a][hm[x + a][z + b]][z + b] == AIR && vox[x + a][hm[x + a][z + b] + 4][z + b] == AIR;
        if (ok)
            tree(x, z, hm[x][z], &s), n++;
    }
    for (int x = 0; x < N; x++)
        for (int z = 0; z < N; z++) {
            top[x][z] = 1;
            for (int y = H - 1; y >= 0; y--)
                if (vox[x][y][z]) {
                    top[x][z] = (uint8_t)(y + 1);
                    break;
                }
        }
}

/* the color of a face of a cube: by the type and the side, with a small change for each cube */
static col face_color(int t, int side, int x, int y, int z)
{
    static const float base[NTYPE][3] = { { 0, 0, 0 }, { .34f, .66f, .20f }, { .47f, .33f, .20f }, { .50f, .51f, .54f }, { .88f, .81f, .56f },
        { .94f, .96f, 1.f }, { .36f, .25f, .14f }, { .16f, .48f, .15f }, { .86f, .48f, .12f }, { .74f, .56f, .32f }, { .72f, .20f, .15f },
        { .62f, .60f, .58f }, { 1.f, .90f, .50f }, { .70f, .62f, .46f }, { .88f, .74f, .22f }, { .92f, .50f, .10f }, { .22f, .38f, .70f },
        { .10f, .34f, .20f }, { .20f, .50f, .90f }, { .36f, .25f, .16f }, { .93f, .93f, .90f }, { .33f, .21f, .11f } };
    col c = C3(base[t][0], base[t][1], base[t][2]);
    if (t == GRASS && side != 2)
        c = C3(.29f, .54f, .19f);
    float k = u_hash3(x, y, z), v = t == LAMP ? 1.f : .86f + .28f * k;
    if (t == GRASS && side == 2 && u_hash3(x + 7, y, z) < .06f)       /* flowers */
        return k < .5f ? C3(.95f, .85f, .2f) : C3(.9f, .3f, .35f);
    if ((t == BRICK || t == PLANK || t == DOOR) && ((y + (t == BRICK ? x + z : 0)) & 1))
        v *= .86f;
    if (t == STONE && k > .93f)                                       /* ore in the rock */
        return u_hash3(x, y + 5, z) < .5f ? C3(.90f, .75f, .25f) : C3(.30f, .75f, .85f);
    if (t == WHEAT && side == 2)
        v *= 1.15f;
    return c_mul(c, v);
}
static int sun_reaches(v3 p)
{
    for (int k = 1; k < 70; k++) {
        v3 q = vadd(p, vmul(sun, .45f * (float)k));
        if (q.y >= H)
            return 1;
        if (solid((int)floorf(q.x), (int)floorf(q.y), (int)floorf(q.z)))
            return 0;
    }
    return 1;
}
static void build_chunk(int cx, int cz)
{
    /* the face 5 looks down: only the roofs have it (a camera on the ground sees below their edges) */
    static const int fn[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, -1, 0 } };
    static const int fu[6][3] = { { 0, 1, 0 }, { 0, 0, 1 }, { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 0, 0 } };
    static const int fv[6][3] = { { 0, 0, 1 }, { 0, 1, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } };
    static const int cu[4] = { -1, 1, 1, -1 }, cv[4] = { -1, -1, 1, 1 };
    /* The faces of a direction are one group of the mesh: a chunk is drawn without the groups that look away from the
     * camera (the pipeline would cull them, after it has transformed and lit their vertices). */
    static const int order[5] = { 3, 2, 4, 0, 1 };
    struct cmesh m = { 0 };
    int ymax = 0, i = cz * (N / CH) + cx;
    for (int g = 0; g < 5; g++) {
        chunk[i].off[g] = m.ni;
        for (int x = cx * CH; x < (cx + 1) * CH; x++)
            for (int z = cz * CH; z < (cz + 1) * CH; z++)
                for (int y = 0; y < top[x][z]; y++) {
                    int t = vox[x][y][z];
                    if (!t || y < WL - 2)                     /* below the plane of the sea floor: never seen */
                        continue;
                    ymax = y > ymax ? y : ymax;
                    for (int f = order[g]; f >= 0; f = f == 2 && (t == ROOF || t == ROOF2) ? 5 : -1) {
                        const int *n = fn[f], *u = fu[f], *v = fv[f];
                        if (solid(x + n[0], y + n[1], z + n[2]) || !cm_room(&m, 4))
                            continue;
                        v3 nn = V3((float)n[0], (float)n[1], (float)n[2]), c = vadd(V3((float)x + .5f, (float)y + .5f, (float)z + .5f), vmul(nn, .5f));
                        col base = face_color(t, f, x, y, z);
                        if (t == LAMP) {                          /* drawn without light */
                            if (cm_room(&lampm, 4)) {
                                unsigned i0 = lampm.nv;
                                for (int k = 0; k < 4; k++)
                                    cm_vertex(&lampm, vadd(c, V3(.5f * (float)(cu[k] * u[0] + cv[k] * v[0]), .5f * (float)(cu[k] * u[1] + cv[k] * v[1]),
                                                                 .5f * (float)(cu[k] * u[2] + cv[k] * v[2]))), nn, base);
                                cm_quad(&lampm, i0, i0 + 1, i0 + 2, i0 + 3);
                            }
                            continue;
                        }
                        if (vdot(nn, sun) > 0 && !sun_reaches(vadd(c, vmul(nn, .02f))))
                            base = c_mul(base, .60f);
                        unsigned i0 = m.nv;
                        int ao[4];
                        for (int k = 0; k < 4; k++) {
                            int s1 = solid(x + n[0] + cu[k] * u[0], y + n[1] + cu[k] * u[1], z + n[2] + cu[k] * u[2]);
                            int s2 = solid(x + n[0] + cv[k] * v[0], y + n[1] + cv[k] * v[1], z + n[2] + cv[k] * v[2]);
                            int s3 = solid(x + n[0] + cu[k] * u[0] + cv[k] * v[0], y + n[1] + cu[k] * u[1] + cv[k] * v[1], z + n[2] + cu[k] * u[2] + cv[k] * v[2]);
                            ao[k] = s1 && s2 ? 0 : 3 - s1 - s2 - s3;
                            v3 p = vadd(c, V3(.5f * (float)(cu[k] * u[0] + cv[k] * v[0]), .5f * (float)(cu[k] * u[1] + cv[k] * v[1]), .5f * (float)(cu[k] * u[2] + cv[k] * v[2])));
                            cm_vertex(&m, p, nn, c_mul(base, .52f + .16f * (float)ao[k]));
                        }
                        if (ao[0] + ao[2] >= ao[1] + ao[3])       /* the diagonal through the brighter pair */
                            cm_quad(&m, i0, i0 + 1, i0 + 2, i0 + 3);
                        else
                            cm_quad(&m, i0 + 1, i0 + 2, i0 + 3, i0);
                    }
                }
    }
    chunk[i].off[5] = m.ni;
    chunk[i].g = cg_upload(&m);
    chunk[i].c = V3((float)cx * CH + CH * .5f, (float)ymax * .5f, (float)cz * CH + CH * .5f);
    chunk[i].r = sqrtf(2.f * CH * CH * .25f + (float)(ymax * ymax) * .25f) + 1.f;
    cm_free(&m);
}

/* ---- the sea -------------------------------------------------------------------------------------------------- */
static void sea_tri(GLfloat *p, int *n, float ax, float az, float bx, float bz, float cx, float cz)
{
    if ((bz - az) * (cx - ax) - (bx - ax) * (cz - az) < 0) {      /* the normal up */
        float t = bx;
        bx = cx, cx = t, t = bz, bz = cz, cz = t;
    }
    const GLfloat q[9] = { ax, 0, az, bx, 0, bz, cx, 0, cz };
    memcpy(p + *n * 3, q, sizeof q);
    *n += 3;
}
/* The sea is a grid and not one quad: the fog is computed at the vertices. Cells of 48 for the deep sea (opaque, the
 * mixed color of water over the floor). Around the islands blocks of 8: the sea floor where the ground is not in the
 * mesh, translucent water where the ground is below it. No block below the land: what is hidden costs fill time too.
 * A cell of the deep sea beside the blocks is a fan to their vertices, so that no edge ends on another edge. */
static void build_sea(void)
{
    nv_deep = nv_floor = nv_water = 0;
    for (int j = 0; j < SG; j++)
        for (int i = 0; i < SG; i++) {
            float x0 = -336.f + 48.f * (float)i, z0 = -336.f + 48.f * (float)j, x1 = x0 + 48.f, z1 = z0 + 48.f;
            int ix = i == 7 || i == 8, jz = j == 7 || j == 8;
            if (ix && jz)
                continue;
            if ((ix && (j == 6 || j == 9)) || (jz && (i == 6 || i == 9))) {
                float e0x, e0z, e1x, e1z, f0x, f0z, f1x, f1z;        /* the edge at the blocks, the two far corners */
                if (jz)
                    e0x = e1x = i == 6 ? x1 : x0, f0x = f1x = i == 6 ? x0 : x1, e0z = f0z = z0, e1z = f1z = z1;
                else
                    e0z = e1z = j == 6 ? z1 : z0, f0z = f1z = j == 6 ? z0 : z1, e0x = f0x = x0, e1x = f1x = x1;
                for (int k = 0; k < 6; k++) {
                    float a = (float)k / 6.f, b = (float)(k + 1) / 6.f;
                    sea_tri(sea_deep, &nv_deep, k < 3 ? f0x : f1x, k < 3 ? f0z : f1z, u_mix(e0x, e1x, a), u_mix(e0z, e1z, a), u_mix(e0x, e1x, b), u_mix(e0z, e1z, b));
                }
                sea_tri(sea_deep, &nv_deep, f0x, f0z, u_mix(e0x, e1x, .5f), u_mix(e0z, e1z, .5f), f1x, f1z);
                continue;
            }
            sea_tri(sea_deep, &nv_deep, x0, z0, x0, z1, x1, z0);
            sea_tri(sea_deep, &nv_deep, x1, z0, x0, z1, x1, z1);
        }
    for (int bj = -2; bj < NBL + 2; bj++)
        for (int bi = -2; bi < NBL + 2; bi++) {
            int inside = bi >= 0 && bi < NBL && bj >= 0 && bj < NBL, deep = !inside, water = 0;
            for (int z = bj * SB; z < (bj + 1) * SB && inside; z++)
                for (int x = bi * SB; x < (bi + 1) * SB; x++)
                    deep |= hm[x][z] <= WL - 2, water |= hm[x][z] < WL;
            float x0 = (float)(bi * SB), z0 = (float)(bj * SB), x1 = x0 + SB, z1 = z0 + SB;
            if (deep)
                sea_tri(sea_floor, &nv_floor, x0, z0, x0, z1, x1, z0), sea_tri(sea_floor, &nv_floor, x1, z0, x0, z1, x1, z1);
            if (water)
                sea_tri(sea_water, &nv_water, x0, z0, x0, z1, x1, z0), sea_tri(sea_water, &nv_water, x1, z0, x0, z1, x1, z1);
        }
    /* foam: cells of water that touch the land, a part of them */
    nv_foam[0] = nv_foam[1] = nv_foam[2] = 0;
    for (int z = 1; z < N - 1; z++)
        for (int x = 1; x < N - 1; x++) {
            int g = (int)(u_hash2(x * 3 + 1, z * 5 + 2) * 2.999f);
            if (hm[x][z] >= WL || !(hm[x + 1][z] >= WL || hm[x - 1][z] >= WL || hm[x][z + 1] >= WL || hm[x][z - 1] >= WL) || u_hash2(x, z) > .62f ||
                nv_foam[g] > (MAXFOAM - 1) * 6)
                continue;
            sea_tri(foam[g], &nv_foam[g], (float)x, (float)z, (float)x, (float)z + 1.f, (float)x + 1.f, (float)z);
            sea_tri(foam[g], &nv_foam[g], (float)x + 1.f, (float)z, (float)x, (float)z + 1.f, (float)x + 1.f, (float)z + 1.f);
        }
}

/* ---- the small parts ---------------------------------------------------------------------------------------- */
enum { PX = 1, NX = 2, PY = 4, NY = 8, PZ = 16, NZ = 32 };      /* the faces of a box that are left out */
/* a box: the center, the half sizes, the faces that are never seen. In the shadow of the cubes it is darker. */
static void pbox(struct cmesh *m, float cx, float cy, float cz, float hx, float hy, float hz, col k, unsigned skip)
{
    static const float f[6][3][3] = {   /* normal, u axis, v axis of each face */
        { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } }, { { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } }, { { 0, 1, 0 }, { 1, 0, 0 }, { 0, 0, -1 } },
        { { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } }, { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } }, { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } } };
    if (!sun_reaches(V3(cx, cy + hy + .06f, cz)))
        k = c_mul(k, .66f);
    for (int q = 0; q < 6; q++) {
        if ((skip >> q & 1) || !cm_room(m, 4))
            continue;
        const float *n = f[q][0], *a = f[q][1], *b = f[q][2];
        unsigned i0 = m->nv;
        for (int j = 0; j < 4; j++) {
            float su = (j == 1 || j == 2) ? 1.f : -1.f, sv = j >= 2 ? 1.f : -1.f;
            cm_vertex(m, V3(cx + (n[0] + a[0] * su + b[0] * sv) * hx, cy + (n[1] + a[1] * su + b[1] * sv) * hy, cz + (n[2] + a[2] * su + b[2] * sv) * hz),
                      V3(n[0], n[1], n[2]), k);
        }
        cm_quad(m, i0, i0 + 1, i0 + 2, i0 + 3);
    }
}
/* a box in the frame of a thing at cx, cz: l along it, d across (the front is +d) */
static void lbox(struct cmesh *m, float cx, float cz, int along_x, float l, float y, float d, float hl, float hy, float hd, col k, unsigned skip)
{
    if (along_x)
        pbox(m, cx + l, y, cz + d, hl, hy, hd, k, skip);
    else
        pbox(m, cx + d, y, cz + l, hd, hy, hl, k, (skip & 12) | (skip & 3) << 4 | (skip & 48) >> 4);
}
/* a flat piece a b c d (a, b with the color k0; c, d with k1), drawn without culling */
static void pquad(struct cmesh *m, v3 a, v3 b, v3 c, v3 d, v3 n, col k0, col k1)
{
    if (!cm_room(m, 4))
        return;
    unsigned i = cm_vertex(m, a, n, k0);
    cm_vertex(m, b, n, k0), cm_vertex(m, c, n, k1), cm_vertex(m, d, n, k1);
    cm_quad(m, i, i + 1, i + 2, i + 3);
}
/* around a lit window: bars in front of the light, shutters, a sill or a box of flowers */
static void window(struct cmesh *m, struct cmesh *fl, int x, int y, int z, v3 n, col shutter, int flowers)
{
    static const float fc[4][3] = { { .92f, .22f, .25f }, { .98f, .82f, .22f }, { .95f, .55f, .75f }, { .96f, .96f, .94f } };
    const col dark = C3(.20f, .13f, .08f);
    v3 t = V3(-n.z, 0, n.x), c = vadd(V3((float)x + .5f, (float)y + .5f, (float)z + .5f), vmul(n, .5f)), o = vadd(c, vmul(n, .05f)), up = V3(0, .5f, 0);
    unsigned back = n.x > 0 ? NX : n.x < 0 ? PX : n.z > 0 ? NZ : PZ;
    float ax = fabsf(t.x), az = fabsf(t.z), bx = fabsf(n.x), bz = fabsf(n.z);
    v3 tv = vmul(t, .05f), th = vmul(t, .5f), uh = V3(0, .05f, 0);
    pquad(fl, vsub(vsub(o, tv), up), vsub(vadd(o, tv), up), vadd(vadd(o, tv), up), vadd(vsub(o, tv), up), n, dark, dark);
    pquad(fl, vsub(vsub(o, th), uh), vsub(vadd(o, th), uh), vadd(vadd(o, th), uh), vadd(vsub(o, th), uh), n, dark, dark);
    for (int s = -1; s <= 1; s += 2) {
        v3 p = vadd(c, vadd(vmul(t, .66f * (float)s), vmul(n, .05f)));
        pbox(m, p.x, p.y, p.z, ax * .15f + bx * .05f, .5f, az * .15f + bz * .05f, shutter, back | NY);
    }
    if (!flowers) {
        v3 p = vadd(c, vmul(n, .09f));
        pbox(m, p.x, (float)y - .04f, p.z, ax * .58f + bx * .09f, .05f, az * .58f + bz * .09f, C3(.80f, .78f, .72f), back | NY);
        return;
    }
    v3 p = vadd(c, vmul(n, .19f));
    pbox(m, p.x, (float)y - .10f, p.z, ax * .46f + bx * .17f, .12f, az * .46f + bz * .17f, C3(.58f, .30f, .20f), back | NY);
    for (int s = -1; s <= 1; s += 2) {
        const float *q = fc[(int)(u_hash3(x + s, y, z) * 3.99f)];
        v3 g = vadd(p, vmul(t, .22f * (float)s));
        pbox(m, g.x, (float)y + .10f, g.z, ax * .18f + bx * .12f, .09f, az * .18f + bz * .12f, C3(q[0], q[1], q[2]), NY);
    }
}
/* at a door: a step, a handle, a small roof */
static void door(struct cmesh *m, int x, int y, int z, v3 n, col roofc)
{
    v3 t = V3(-n.z, 0, n.x), c = vadd(V3((float)x + .5f, (float)y, (float)z + .5f), vmul(n, .5f));
    unsigned back = n.x > 0 ? NX : n.x < 0 ? PX : n.z > 0 ? NZ : PZ;
    float ax = fabsf(t.x), az = fabsf(t.z), bx = fabsf(n.x), bz = fabsf(n.z);
    v3 p = vadd(c, vmul(n, .30f)), q = vadd(c, vadd(vmul(n, .04f), vmul(t, .28f))), r = vadd(c, vmul(n, .35f));
    pbox(m, p.x, (float)y + .07f, p.z, ax * .62f + bx * .30f, .07f, az * .62f + bz * .30f, C3(.62f, .60f, .58f), back | NY);
    pbox(m, q.x, (float)y + 1.f, q.z, ax * .05f + bx * .04f, .05f, az * .05f + bz * .04f, C3(.95f, .78f, .25f), back);
    pbox(m, r.x, (float)y + 2.26f, r.z, ax * .75f + bx * .35f, .06f, az * .75f + bz * .35f, roofc, back);
}
/* a market stall: a counter with goods, four posts, an awning in stripes of two colors */
static void stall(struct cmesh *m, float cx, float cz, float y, int along_x, float front, col a, col b, const col *goods)
{
    const col wood = C3(.50f, .36f, .20f), plank = C3(.74f, .58f, .36f), crate = C3(.60f, .46f, .27f);
    lbox(m, cx, cz, along_x, 0, y + .42f, 0, 1.25f, .42f, .40f, wood, NY);
    lbox(m, cx, cz, along_x, 0, y + .88f, 0, 1.38f, .04f, .50f, plank, NY);
    for (int q = 0; q < 4; q++)
        lbox(m, cx, cz, along_x, q & 1 ? 1.3f : -1.3f, y + 1.2f, q & 2 ? .45f : -.45f, .055f, 1.2f, .055f, wood, PY | NY);
    for (int k = 0; k < 6; k++) {
        unsigned in = (k > 0 ? NX : 0) | (k < 5 ? PX : 0);
        lbox(m, cx, cz, along_x, -1.25f + .5f * (float)k, y + 2.46f, front * .12f, .25f, .05f, .85f, k & 1 ? a : b, in);
        lbox(m, cx, cz, along_x, -1.25f + .5f * (float)k, y + 2.32f, front * .94f, .25f, .10f, .03f, k & 1 ? b : a, in | PY);
    }
    for (int k = 0; k < 3; k++) {
        lbox(m, cx, cz, along_x, -.85f + .85f * (float)k, y + 1.02f, 0, .33f, .10f, .36f, crate, NY);
        lbox(m, cx, cz, along_x, -.85f + .85f * (float)k, y + 1.18f, 0, .27f, .07f, .30f, goods[k], NY);
    }
}
static void bench(struct cmesh *m, float cx, float cz, float y, int along_x, float back)
{
    const col wood = C3(.42f, .30f, .17f), plank = C3(.70f, .54f, .32f);
    lbox(m, cx, cz, along_x, 0, y + .45f, 0, .80f, .04f, .22f, plank, 0);
    lbox(m, cx, cz, along_x, 0, y + .78f, back * .20f, .80f, .18f, .035f, plank, 0);
    lbox(m, cx, cz, along_x, -.65f, y + .21f, 0, .05f, .21f, .20f, wood, PY | NY);
    lbox(m, cx, cz, along_x, .65f, y + .21f, 0, .05f, .21f, .20f, wood, PY | NY);
}
static void barrel(struct cmesh *m, float x, float z, float y)
{
    pbox(m, x, y + .42f, z, .28f, .42f, .28f, C3(.55f, .38f, .20f), NY);
    pbox(m, x, y + .20f, z, .30f, .035f, .30f, C3(.25f, .22f, .20f), PY | NY);
    pbox(m, x, y + .64f, z, .30f, .035f, .30f, C3(.25f, .22f, .20f), PY | NY);
}
static void bale(struct cmesh *m, float x, float z, float y, int along_x)
{
    lbox(m, x, z, along_x, 0, y + .30f, 0, .45f, .30f, .30f, C3(.86f, .72f, .30f), NY);
    lbox(m, x, z, along_x, 0, y + .30f, 0, .08f, .31f, .31f, C3(.62f, .48f, .20f), NY | PX | NX);
}
/* a fence from a to b with `seg` fields; `first`: 0 with the post at a, 1 without it */
static void fence(struct cmesh *m, float x0, float z0, float x1, float z1, int seg, int first, float y)
{
    const col wood = C3(.56f, .42f, .25f);
    int along_x = fabsf(x1 - x0) > fabsf(z1 - z0);
    for (int k = first; k <= seg; k++)
        pbox(m, u_mix(x0, x1, (float)k / (float)seg), y + .46f, u_mix(z0, z1, (float)k / (float)seg), .07f, .46f, .07f, wood, NY);
    for (int r = 0; r < 2; r++)
        pbox(m, .5f * (x0 + x1), y + .32f + .40f * (float)r, .5f * (z0 + z1), along_x ? .5f * fabsf(x1 - x0) : .03f, .04f, along_x ? .03f : .5f * fabsf(z1 - z0),
             c_mul(wood, 1.12f), along_x ? PX | NX : PZ | NZ);
}
/* grass or a flower: two crossed pieces, the color changes from the ground to the top */
static void tuft(struct cmesh *fl, float x, float y, float z, float w, float hgt, int turn, col k0, col k1)
{
    if (!sun_reaches(V3(x, y + .2f, z)))
        k0 = c_mul(k0, .66f), k1 = c_mul(k1, .66f);
    for (int q = 0; q < 2; q++) {
        float dx = turn ? w * .7f : q ? 0 : w, dz = turn ? (q ? w * .7f : -w * .7f) : q ? w : 0;
        pquad(fl, V3(x - dx, y, z - dz), V3(x + dx, y, z + dz), V3(x + dx, y + hgt, z + dz), V3(x - dx, y + hgt, z - dz), V3(0, 1, 0), k0, k1);
    }
}
/* a line of small flags from a to b that hangs down by `sag` */
static void bunting(struct cmesh *fl, v3 a, v3 b, float sag, int seed)
{
    static const float pc[5][3] = { { .92f, .22f, .20f }, { .98f, .82f, .20f }, { .20f, .58f, .92f }, { .30f, .76f, .36f }, { .96f, .96f, .94f } };
    const col rope = C3(.30f, .24f, .18f);
    v3 d = vsub(b, a), up = V3(0, 1, 0);
    int n = (int)(sqrtf(vdot(d, d)) / .55f);
    for (int k = 0; k < n; k++) {
        float s0 = (float)k / (float)n, s1 = (float)(k + 1) / (float)n, sm = .5f * (s0 + s1);
        v3 p0 = vadd(vadd(a, vmul(d, s0)), V3(0, -sag * 4.f * s0 * (1.f - s0), 0)), p1 = vadd(vadd(a, vmul(d, s1)), V3(0, -sag * 4.f * s1 * (1.f - s1), 0));
        v3 pm = vadd(vadd(a, vmul(d, sm)), V3(0, -sag * 4.f * sm * (1.f - sm) - .44f, 0));
        const float *q = pc[(k + seed) % 5];
        pquad(fl, p0, p1, vadd(p1, V3(0, .035f, 0)), vadd(p0, V3(0, .035f, 0)), up, rope, rope);
        if (cm_room(fl, 3)) {
            unsigned i = cm_vertex(fl, vadd(p0, vmul(vsub(p1, p0), .10f)), up, C3(q[0], q[1], q[2]));
            cm_vertex(fl, vadd(p0, vmul(vsub(p1, p0), .90f)), up, C3(q[0], q[1], q[2])), cm_vertex(fl, pm, up, c_mul(C3(q[0], q[1], q[2]), .85f));
            cm_tri(fl, i, i + 1, i + 2);
        }
    }
}
static void zone_upload(int z, struct cmesh *m, struct cmesh *fl, unsigned shots)
{
    zone[z].solid = cg_upload(m), zone[z].flat = cg_upload(fl), zone[z].shots = shots;
    cm_free(m), cm_free(fl);
}
static void build_props(void)
{
    struct cmesh m = { 0 }, fl = { 0 };
    const int hv = (int)village_y;
    const float y = village_y, yf = farm_y, bx = (float)OX, bz = (float)OZ;
    const col wood = C3(.50f, .36f, .20f), plank = C3(.74f, .58f, .36f), roofc = C3(.72f, .20f, .15f), roof2 = C3(.22f, .38f, .70f);
    static const float sh[3][3] = { { .18f, .42f, .24f }, { .88f, .84f, .74f }, { .22f, .34f, .62f } };

    /* the village: the windows and doors of the houses, wall by wall */
    for (int k = 0; k < 12; k++) {
        int h = k / 4, w = k % 4, hx = OX + hs[h][0], hz = OZ + hs[h][1], sx = hs[h][2], sz = hs[h][3];
        v3 n = w == 0 ? V3(-1, 0, 0) : w == 1 ? V3(1, 0, 0) : w == 2 ? V3(0, 0, -1) : V3(0, 0, 1);
        for (int q = 1; q < (w < 2 ? sz : sx) - 1; q++) {
            int x = hx + (w == 0 ? 0 : w == 1 ? sx - 1 : q), z = hz + (w == 2 ? 0 : w == 3 ? sz - 1 : q);
            if (vox[x][hv + 1][z] == LAMP)
                window(&m, &fl, x, hv + 1, z, n, C3(sh[h][0], sh[h][1], sh[h][2]), u_hash2(x, z) < .45f);
            else if (vox[x][hv][z] == DOOR)
                door(&m, x, hv, z, n, hs[h][4] == ROOF ? roofc : roof2);
        }
        wallp[k].solid = cg_upload(&m), wallp[k].flat = cg_upload(&fl), wallp[k].n = n;
        wallp[k].at = V3((float)hx + (w == 1 ? (float)sx : 0), y, (float)hz + (w == 3 ? (float)sz : 0));
        cm_free(&m), cm_free(&fl);
    }
    /* the well: four posts, a roof in steps, a beam with a rope and a bucket */
    const float wx = bx + 38.5f, wz = bz + 33.5f;
    for (int q = 0; q < 4; q++)
        pbox(&m, wx + (q & 1 ? 1.38f : -1.38f), y + 2.05f, wz + (q & 2 ? 1.38f : -1.38f), .08f, 1.05f, .08f, wood, PY | NY);
    pbox(&m, wx, y + 3.20f, wz, 1.80f, .10f, 1.80f, roof2, 0);
    pbox(&m, wx, y + 3.42f, wz, 1.25f, .12f, 1.25f, c_mul(roof2, .9f), NY);
    pbox(&m, wx, y + 3.66f, wz, .65f, .12f, .65f, roof2, NY);
    pbox(&m, wx, y + 2.95f, wz, 1.38f, .06f, .06f, wood, PX | NX);
    pbox(&m, wx, y + 2.30f, wz, .02f, .60f, .02f, C3(.80f, .74f, .55f), PY | NY);
    pbox(&m, wx, y + 1.58f, wz, .16f, .14f, .16f, C3(.45f, .32f, .18f), 0);
    /* lines of small flags from three lamp posts to the roof of the well, and one between the posts in the south */
    const v3 peak = V3(wx, y + 3.80f, wz);
    bunting(&fl, V3(bx + 34.5f, y + 4.05f, bz + 31.5f), peak, .35f, 0);
    bunting(&fl, V3(bx + 43.5f, y + 4.05f, bz + 31.5f), peak, .40f, 2);
    bunting(&fl, V3(bx + 36.5f, y + 4.05f, bz + 39.5f), peak, .45f, 4);
    bunting(&fl, V3(bx + 36.5f, y + 4.05f, bz + 39.5f), V3(bx + 45.5f, y + 4.05f, bz + 39.5f), .55f, 1);
    /* two market stalls, benches, barrels, crates, a cart with hay */
    const col fruit[3] = { C3(.95f, .50f, .10f), C3(.85f, .15f, .15f), C3(.35f, .70f, .25f) };
    const col bread[3] = { C3(.80f, .62f, .32f), C3(.96f, .85f, .35f), C3(.55f, .62f, .72f) };
    stall(&m, bx + 32.6f, bz + 33.0f, y, 0, 1.f, C3(.88f, .18f, .16f), C3(.96f, .95f, .92f), fruit);
    stall(&m, bx + 44.6f, bz + 29.9f, y, 1, 1.f, C3(.20f, .42f, .82f), C3(.96f, .95f, .92f), bread);
    bench(&m, bx + 39.0f, bz + 29.34f, y, 1, -1.f);
    bench(&m, bx + 41.66f, bz + 36.9f, y, 0, 1.f);
    barrel(&m, bx + 40.45f, bz + 29.45f, y), barrel(&m, bx + 40.50f, bz + 30.15f, y), barrel(&m, bx + 37.2f, bz + 39.45f, y);
    pbox(&m, bx + 30.9f, y + .32f, bz + 30.5f, .32f, .32f, .32f, C3(.62f, .47f, .27f), NY);
    pbox(&m, bx + 31.65f, y + .28f, bz + 30.35f, .28f, .28f, .28f, C3(.56f, .42f, .24f), NY);
    pbox(&m, bx + 31.2f, y + .86f, bz + 30.45f, .24f, .22f, .24f, C3(.66f, .50f, .30f), NY);
    const float kx = bx + 33.2f, kz = bz + 39.9f;
    pbox(&m, kx, y + .62f, kz, .90f, .08f, .50f, wood, 0);
    pbox(&m, kx, y + .86f, kz + .47f, .90f, .16f, .04f, plank, NY), pbox(&m, kx, y + .86f, kz - .47f, .90f, .16f, .04f, plank, NY);
    pbox(&m, kx - .87f, y + .86f, kz, .04f, .16f, .44f, plank, NY);
    pbox(&m, kx, y + 1.00f, kz, .80f, .26f, .40f, C3(.86f, .72f, .30f), NY);
    for (int q = -1; q <= 1; q += 2) {
        pbox(&m, kx - .1f, y + .38f, kz + .58f * (float)q, .38f, .13f, .05f, C3(.22f, .17f, .12f), 0);
        pbox(&m, kx - .1f, y + .38f, kz + .58f * (float)q, .13f, .38f, .05f, C3(.22f, .17f, .12f), 0);
    }
    pbox(&m, kx + 1.5f, y + .52f, kz, .62f, .035f, .035f, wood, NX);
    /* grass and flowers that stand up, where the ground is grass; none on the way of the camera */
    uint32_t s = 4711;
    for (int k = 0, n = 0; k < 900 && n < 48; k++) {
        float x = bx + 30.f + 18.f * u_rnd(&s), z = bz + 22.f + 19.f * u_rnd(&s), r = u_rnd(&s);
        int cx = (int)x, cz = (int)z;
        if (vox[cx][hv - 1][cz] != GRASS || vox[cx][hv][cz] != AIR || (x > bx + 37.3f && x < bx + 40.7f && z > bz + 35.5f))
            continue;
        if (r < .45f) {
            static const float fc[4][3] = { { .95f, .25f, .30f }, { .98f, .85f, .25f }, { .96f, .96f, .98f }, { .70f, .45f, .95f } };
            const float *q = fc[n & 3];
            tuft(&fl, x, y, z, .13f, .34f + .2f * r, n & 1, C3(.16f, .42f, .14f), C3(q[0], q[1], q[2]));
        } else {
            tuft(&fl, x, y, z, .22f, .30f + .35f * (r - .45f), n & 1, C3(.20f, .46f, .15f), C3(.46f, .78f, .26f));
        }
        n++;
    }
    zone_upload(ZVILLAGE, &m, &fl, 1u << 1 | 1u << 2);

    /* the farm: a fence with a gap as the gate, a scarecrow, bales of hay */
    const float fx0 = bx + 21.3f, fx1 = bx + 29.7f, fz0 = bz + 29.3f, fz1 = bz + 38.7f;
    fence(&m, fx0, fz0, fx1, fz0, 5, 1, yf), fence(&m, fx0, fz1, fx0, fz0, 5, 1, yf), fence(&m, fx1, fz1, fx0, fz1, 5, 1, yf);
    fence(&m, fx1, fz0, fx1, bz + 32.8f, 2, 1, yf), fence(&m, fx1, bz + 34.8f, fx1, fz1, 2, 0, yf);
    const float cx = bx + 25.5f, cz = bz + 35.5f;
    pbox(&m, cx, yf + .85f, cz, .05f, .85f, .05f, wood, NY | PY);
    pbox(&m, cx, yf + 1.38f, cz, .72f, .05f, .05f, wood, 0);
    pbox(&m, cx, yf + 1.22f, cz, .28f, .32f, .13f, C3(.75f, .22f, .18f), 0);
    pbox(&m, cx, yf + 1.86f, cz, .20f, .20f, .20f, C3(.92f, .55f, .12f), 0);
    pbox(&m, cx, yf + 2.09f, cz, .32f, .03f, .32f, C3(.36f, .26f, .14f), 0);
    pbox(&m, cx, yf + 2.22f, cz, .17f, .10f, .17f, C3(.36f, .26f, .14f), NY);
    bale(&m, bx + 30.6f, bz + 31.9f, (float)hm[OX + 30][OZ + 31], 0), bale(&m, bx + 30.6f, bz + 35.6f, (float)hm[OX + 30][OZ + 35], 1);
    bale(&m, bx + 31.3f, bz + 35.7f, (float)hm[OX + 31][OZ + 35], 0);
    for (int k = 0; k < 14; k++) {          /* high grass along the fence */
        float x = k < 7 ? fx0 - .35f : fx0 + 1.2f * (float)(k - 6), z = k < 7 ? fz0 + .8f + 1.25f * (float)k : fz1 + .35f;
        tuft(&fl, x, (float)hm[(int)x][(int)z], z, .22f, .45f + .2f * u_hash2(k, 61), k & 1, C3(.20f, .46f, .15f), C3(.50f, .80f, .28f));
    }
    zone_upload(ZFARM, &m, &fl, 1u << 1 | 1u << 5);          /* the walk does not see the farm */

    /* the mill: a door on the side, sacks, bars in front of its window */
    const int mx = (int)mill.x, mz = (int)mill.z - 2, my = (int)mill.y - 6;
    pbox(&m, (float)mx + 2.04f, (float)my + .95f, (float)mz + .5f, .04f, .95f, .42f, C3(.33f, .21f, .11f), NX);
    pbox(&m, (float)mx + 2.09f, (float)my + 1.f, (float)mz + .78f, .03f, .05f, .05f, C3(.95f, .78f, .25f), NX);
    pbox(&m, (float)mx + 2.35f, (float)my + 2.02f, (float)mz + .5f, .35f, .06f, .62f, roofc, NX);
    for (int k = 0; k < 3; k++) {
        int qx = mx + 2, qz = mz + 1 + (k > 0);
        pbox(&m, (float)mx + 2.45f + (k == 2 ? .15f : 0), (float)hm[qx][qz] + (k == 2 ? .72f : .25f), (float)mz + 1.45f + (k == 1 ? .62f : k == 2 ? .3f : 0), .24f, k == 2 ? .20f : .25f, .30f,
             C3(.82f, .76f, .60f), NY);
    }
    if (vox[mx][my + 4][mz + 1] == LAMP) {
        v3 o = V3((float)mx + .5f, (float)my + 4.5f, (float)mz + 2.05f), n = V3(0, 0, 1);
        const col dark = C3(.20f, .13f, .08f);
        pquad(&fl, vadd(o, V3(-.05f, -.5f, 0)), vadd(o, V3(.05f, -.5f, 0)), vadd(o, V3(.05f, .5f, 0)), vadd(o, V3(-.05f, .5f, 0)), n, dark, dark);
        pquad(&fl, vadd(o, V3(-.5f, -.05f, 0)), vadd(o, V3(.5f, -.05f, 0)), vadd(o, V3(.5f, .05f, 0)), vadd(o, V3(-.5f, .05f, 0)), n, dark, dark);
    }
    zone_upload(ZMILL, &m, &fl, 1u << 5);

    /* the bank of sand: a chest, a row boat on the beach, the wood of a fire, coco nuts below the palms */
    const float py = (float)hm[(int)PX0][(int)PZ0];
    pbox(&m, PX0 + .5f, py + .24f, PZ0 - .4f, .36f, .24f, .24f, C3(.48f, .30f, .14f), NY);
    pbox(&m, PX0 + .5f, py + .34f, PZ0 - .4f, .37f, .04f, .25f, C3(.95f, .78f, .25f), NY | PY);
    pbox(&m, PX0 - .9f, py + .08f, PZ0 + .8f, .40f, .07f, .07f, C3(.30f, .20f, .12f), NY), pbox(&m, PX0 - .9f, py + .08f, PZ0 + .8f, .07f, .07f, .40f, C3(.24f, .16f, .10f), NY);
    const float rx = PX0 + 3.3f, rz = PZ0 - 1.5f, ry = (float)hm[(int)rx][(int)rz];
    pbox(&m, rx, ry + .16f, rz, .50f, .16f, 1.20f, C3(.62f, .44f, .24f), NY);
    pbox(&m, rx, ry + .34f, rz, .42f, .03f, 1.10f, C3(.30f, .20f, .12f), NY);
    pbox(&m, rx, ry + .30f, rz + 1.35f, .30f, .12f, .16f, C3(.62f, .44f, .24f), NY);
    pbox(&m, rx, ry + .40f, rz - .2f, .50f, .03f, .10f, C3(.74f, .58f, .36f), NY);
    static const int nut[3][2] = { { 82, 79 }, { 85, 83 }, { 81, 84 } };
    for (int k = 0; k < 3; k++)
        pbox(&m, (float)nut[k][0] + .4f, (float)hm[nut[k][0]][nut[k][1]] + .12f, (float)nut[k][1] + .5f, .12f, .12f, .12f, C3(.36f, .24f, .12f), NY);
    tuft(&fl, PX0 + .5f, py, PZ0 + .6f, .22f, .5f, 0, C3(.20f, .46f, .15f), C3(.50f, .80f, .28f));
    zone_upload(ZBANK, &m, &fl, 1u << 4);
}

/* ---- the figures: front +z, the feet at the origin ------------------------------------------------------------- */
static void build_figures(void)
{
    static const float shirt[4][3] = { { .20f, .45f, .90f }, { .90f, .25f, .20f }, { .95f, .75f, .15f }, { .55f, .25f, .80f } };
    static const float hair[4][3] = { { .30f, .18f, .08f }, { .10f, .09f, .08f }, { .85f, .65f, .25f }, { .80f, .35f, .10f } };
    static const float skin[4][3] = { { .95f, .76f, .60f }, { .78f, .56f, .40f }, { .98f, .82f, .68f }, { .60f, .42f, .30f } };
    static const float pants[4][3] = { { .18f, .22f, .45f }, { .30f, .30f, .34f }, { .35f, .22f, .12f }, { .15f, .35f, .25f } };
    static const char face[4][5] = { "hhhh", "esse", "ssss", "smms" };       /* from the top: hair, eyes, skin, mouth */
    for (int k = 0; k < 4; k++) {
        struct cmesh m = { 0 };
        col sh = C3(shirt[k][0], shirt[k][1], shirt[k][2]), ha = C3(hair[k][0], hair[k][1], hair[k][2]);
        col sk = C3(skin[k][0], skin[k][1], skin[k][2]), pa = C3(pants[k][0], pants[k][1], pants[k][2]);
        /* the head: the pivot is the neck. A box of hair, the face as 4 x 4 cells in front of it. */
        cm_box(&m, m4_trans(0, .25f, -.01f), .25f, .25f, .24f, ha);
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 4; x++) {
                char q = face[3 - y][x];
                col c = q == 'h' ? ha : q == 'e' ? C3(.08f, .08f, .12f) : q == 'm' ? c_mul(sk, .55f) : sk;
                float x0 = -.25f + .125f * (float)x, y0 = .125f * (float)y;
                unsigned i = cm_vertex(&m, V3(x0, y0, .25f), V3(0, 0, 1), c);
                cm_vertex(&m, V3(x0 + .125f, y0, .25f), V3(0, 0, 1), c), cm_vertex(&m, V3(x0 + .125f, y0 + .125f, .25f), V3(0, 0, 1), c);
                cm_vertex(&m, V3(x0, y0 + .125f, .25f), V3(0, 0, 1), c);
                cm_quad(&m, i, i + 1, i + 2, i + 3);
            }
        head[k] = cg_upload(&m);
        cm_free(&m);
        cm_box(&m, m4_trans(0, 1.185f, 0), .25f, .315f, .125f, sh);
        cm_box(&m, m4_trans(0, .81f, 0), .255f, .06f, .13f, c_mul(pa, .6f));
        body[k] = cg_upload(&m);
        cm_free(&m);
        cm_box(&m, m4_trans(0, -.26f, 0), .12f, .26f, .12f, sh);          /* the arm: the pivot is the shoulder */
        cm_box(&m, m4_trans(0, -.635f, 0), .115f, .115f, .115f, sk);
        arm[k] = cg_upload(&m);
        cm_free(&m);
        cm_box(&m, m4_trans(0, -.30f, 0), .12f, .30f, .12f, pa);          /* the leg: the pivot is the hip */
        cm_box(&m, m4_trans(0, -.675f, .02f), .125f, .075f, .15f, C3(.12f, .10f, .09f));
        leg[k] = cg_upload(&m);
        cm_free(&m);
    }
    for (int k = 0; k < 3; k++) {        /* a small animal: body, head, ears, a tail; the third one is larger, with legs */
        struct cmesh m = { 0 };
        col c = k == 1 ? C3(.55f, .38f, .22f) : C3(.96f, .95f, .92f);
        if (k == 2) {
            cm_box(&m, m4_trans(0, .62f, 0), .34f, .30f, .50f, c);
            cm_box(&m, m4_trans(0, .74f, .58f), .19f, .19f, .19f, C3(.20f, .18f, .18f));
            for (int q = 0; q < 4; q++)
                cm_box(&m, m4_trans(q & 1 ? .20f : -.20f, .17f, q & 2 ? .32f : -.32f), .08f, .17f, .08f, C3(.20f, .18f, .18f));
            pet[k] = cg_upload(&m);
            cm_free(&m);
            continue;
        }
        cm_box(&m, m4_trans(0, .28f, 0), .22f, .20f, .32f, c);
        cm_box(&m, m4_trans(0, .50f, .34f), .17f, .16f, .16f, c);
        cm_box(&m, m4_trans(-.09f, .76f, .30f), .045f, .12f, .04f, c_mul(c, .85f));
        cm_box(&m, m4_trans(.09f, .76f, .30f), .045f, .12f, .04f, c_mul(c, .85f));
        cm_box(&m, m4_trans(0, .32f, -.36f), .07f, .07f, .06f, C3(1, 1, 1));
        cm_box(&m, m4_trans(0, .50f, .505f), .05f, .035f, .01f, C3(.9f, .45f, .5f));
        cm_box(&m, m4_trans(-.09f, .56f, .505f), .03f, .03f, .01f, C3(.05f, .05f, .08f));
        cm_box(&m, m4_trans(.09f, .56f, .505f), .03f, .03f, .01f, C3(.05f, .05f, .08f));
        pet[k] = cg_upload(&m);
        cm_free(&m);
    }
    struct cmesh m = { 0 };
    /* a tool for the arm (the pivot is the shoulder): a handle and a head */
    cm_box(&m, m4_trans(0, -.66f, .35f), .035f, .035f, .45f, C3(.45f, .30f, .15f));
    cm_box(&m, m4_trans(0, -.66f, .78f), .05f, .26f, .06f, C3(.62f, .64f, .68f));
    tool = cg_upload(&m);
    cm_free(&m);
    /* the sails of the mill in the plane z = 0, the hub at the origin */
    cm_box(&m, m4_id(), .35f, .35f, .3f, C3(.35f, .25f, .15f));
    for (int k = 0; k < 4; k++) {
        m4 r = m4_rot(90.f * (float)k, 0, 0, 1);
        cm_box(&m, m4_mul(r, m4_trans(3.2f, 0, 0)), 3.0f, .12f, .10f, C3(.45f, .32f, .18f));
        for (int q = 0; q < 4; q++)
            cm_box(&m, m4_mul(r, m4_trans(1.6f + 1.2f * (float)q, .62f, .02f)), .52f, .50f, .04f, q & 1 ? C3(.93f, .90f, .82f) : C3(.86f, .82f, .72f));
    }
    sails = cg_upload(&m);
    cm_free(&m);
    /* the boat: the bow to +z */
    cm_box(&m, m4_trans(0, .25f, 0), .9f, .30f, 2.2f, C3(.50f, .33f, .18f));
    cm_box(&m, m4_trans(0, .30f, 2.5f), .55f, .25f, .35f, C3(.50f, .33f, .18f));
    cm_box(&m, m4_trans(0, .62f, 0), .95f, .08f, 2.25f, C3(.36f, .24f, .13f));
    cm_box(&m, m4_trans(0, 2.4f, .2f), .09f, 1.9f, .09f, C3(.40f, .28f, .16f));
    cm_box(&m, m4_trans(0, 2.7f, .32f), 1.25f, 1.2f, .05f, C3(.95f, .93f, .88f));
    cm_box(&m, m4_trans(0, 3.0f, .36f), .45f, .45f, .03f, C3(.85f, .20f, .18f));
    cm_box(&m, m4_trans(0, 4.45f, .2f), .02f, .16f, .30f, C3(.85f, .20f, .18f));
    for (int q = -1; q <= 1; q += 2)                                   /* the rails; cargo, a lantern at the bow, the rudder */
        cm_box(&m, m4_trans((float)q * .90f, .80f, 0), .04f, .10f, 2.2f, C3(.30f, .20f, .11f));
    cm_box(&m, m4_trans(-.38f, .93f, 1.45f), .30f, .25f, .30f, C3(.62f, .47f, .27f));
    cm_box(&m, m4_trans(.34f, .98f, 1.15f), .24f, .30f, .24f, C3(.55f, .38f, .20f));
    cm_box(&m, m4_trans(.30f, .86f, 1.80f), .22f, .18f, .22f, C3(.70f, .52f, .30f));
    cm_box(&m, m4_trans(0, .98f, 2.62f), .04f, .30f, .04f, C3(.30f, .20f, .11f));
    cm_box(&m, m4_trans(0, 1.36f, 2.62f), .11f, .13f, .11f, C3(1.f, .85f, .45f));
    cm_box(&m, m4_trans(0, .22f, -2.36f), .04f, .36f, .20f, C3(.36f, .24f, .13f));
    cm_box(&m, m4_trans(0, .78f, 3.05f), .04f, .04f, .40f, C3(.40f, .28f, .16f));
    boat = cg_upload(&m);
    cm_free(&m);
    /* a bird: the body with a beak; a wing whose pivot is its root */
    cm_box(&m, m4_id(), .11f, .09f, .30f, C3(.95f, .95f, .97f));
    cm_box(&m, m4_trans(0, .02f, .36f), .04f, .03f, .08f, C3(.95f, .65f, .1f));
    bird = cg_upload(&m);
    cm_free(&m);
    cm_box(&m, m4_trans(.34f, 0, 0), .34f, .02f, .16f, C3(.80f, .82f, .88f));
    wing = cg_upload(&m);
    cm_free(&m);
    /* the dragon: 0 the head, 1 to 3 body parts from large to small */
    const col dr = C3(.82f, .16f, .12f), belly = C3(.95f, .78f, .25f), horn = C3(.95f, .93f, .85f);
    cm_box(&m, m4_trans(0, 0, .2f), .62f, .50f, .95f, dr);
    cm_box(&m, m4_trans(0, -.22f, 1.25f), .45f, .26f, .45f, dr);
    cm_box(&m, m4_trans(0, -.52f, .5f), .50f, .08f, .8f, belly);
    for (int q = -1; q <= 1; q += 2) {
        cm_box(&m, m4_trans((float)q * .38f, .68f, -.35f), .09f, .30f, .09f, horn);
        cm_box(&m, m4_trans((float)q * .63f, .16f, .75f), .02f, .13f, .13f, C3(1.f, .9f, .2f));
        cm_box(&m, m4_trans((float)q * .64f, .16f, .80f), .02f, .07f, .05f, C3(.05f, .05f, .05f));
    }
    dragon[0] = cg_upload(&m);
    cm_free(&m);
    for (int k = 1; k < 4; k++) {
        float sz = k == 1 ? .50f : k == 2 ? .38f : .24f;
        cm_box(&m, m4_id(), sz, sz * .85f, .62f, (k & 1) ? dr : c_mul(dr, .82f));
        cm_box(&m, m4_trans(0, -sz * .85f - .03f, 0), sz * .8f, .05f, .6f, belly);
        cm_box(&m, m4_trans(0, sz * .85f + .16f, 0), .06f, .18f, .28f, horn);
        dragon[k] = cg_upload(&m);
        cm_free(&m);
    }
    for (int q = 0; q < 2; q++) {        /* a wing of the dragon to -x (0) or +x (1): the pivot is its root */
        float sg = q ? 1.f : -1.f;
        cm_box(&m, m4_trans(sg * 2.7f, 0, .35f), 2.7f, .10f, .13f, dr);
        cm_box(&m, m4_trans(sg * 1.4f, -.03f, -.70f), 1.35f, .03f, .95f, belly);
        cm_box(&m, m4_trans(sg * 3.6f, -.03f, -.45f), .90f, .03f, .70f, c_mul(belly, .88f));
        cm_box(&m, m4_trans(sg * 4.9f, -.03f, -.15f), .45f, .03f, .40f, belly);
        dwing[q] = cg_upload(&m);
        cm_free(&m);
    }
    /* a balloon: slabs from the bottom to the top in bands of three colors, ropes, a basket; the origin is its middle */
    static const float bw[8] = { .9f, 1.7f, 2.5f, 3.0f, 3.2f, 3.1f, 2.6f, 1.6f };
    const float bs = 1.15f;
    for (int k = 0; k < 8; k++)
        cm_box(&m, m4_trans(0, bs * ((float)k - 3.5f), 0), bs * bw[k], bs * .5f, bs * bw[k], k % 3 == 0 ? C3(.90f, .20f, .16f) : k % 3 == 1 ? C3(.98f, .82f, .22f) : C3(.96f, .95f, .92f));
    for (int q = 0; q < 4; q++)
        cm_box(&m, m4_trans(q & 1 ? .55f : -.55f, bs * -4.8f, q & 2 ? .55f : -.55f), .03f, bs * .8f, .03f, C3(.25f, .20f, .15f));
    cm_box(&m, m4_trans(0, bs * -5.9f, 0), .64f, .45f, .64f, C3(.55f, .38f, .20f));
    balloon = cg_upload(&m);
    cm_free(&m);
    uint32_t s = 5;
    for (int k = 0; k < 9; k++) {        /* the clouds: groups of flat boxes; the period of the drift is 160 */
        float x = u_rnd(&s) * 160.f, z = -40.f + u_rnd(&s) * 144.f, y = 44.f + u_rnd(&s) * 6.f;
        for (int q = 0; q < 4; q++)
            cm_box(&m, m4_trans(x + (u_rnd(&s) - .5f) * 9.f, y + (float)q * .5f, z + (u_rnd(&s) - .5f) * 7.f), 3.f + 4.f * u_rnd(&s), 1.f, 2.5f + 3.f * u_rnd(&s),
                   C4(1, 1, 1, .88f));
    }
    cloud = cg_upload(&m);
    cm_free(&m);
}

static int voxel_init(int level)
{
    static const int nf[3] = { 5, 7, 9 }, np[3] = { 8, 12, 16 }, nb[3] = { 3, 5, 7 }, nt[3] = { 30, 45, 60 };
    nfig = nf[level - 1], npet = np[level - 1], nbird = nb[level - 1], ntrees = nt[level - 1];
    sun = vunit(V3(.55f, .75f, .36f));
    build_world(ntrees);
    nlamp = 0;
    for (int x = 1; x < N - 1; x++)
        for (int z = 1; z < N - 1; z++)
            for (int y = 0; y < H; y++)
                if (vox[x][y][z] == LAMP && nlamp < MAXLAMP && !(solid(x + 1, y, z) && solid(x - 1, y, z) && solid(x, y, z + 1) && solid(x, y, z - 1)))
                    lamp_p[nlamp++] = V3((float)x + .5f, (float)y + .5f, (float)z + .5f);
    for (int cz = 0; cz < N / CH; cz++)
        for (int cx = 0; cx < N / CH; cx++)
            build_chunk(cx, cz);
    lampg = cg_upload(&lampm);
    cm_free(&lampm);
    build_sea();
    build_props();
    build_figures();
    return 0;
}

static float ground(int x, int z)
{
    x = x < 0 ? 0 : x >= N ? N - 1 : x, z = z < 0 ? 0 : z >= N ? N - 1 : z;
    return top[x][z] < WL ? (float)WL - .35f : (float)top[x][z];
}
/* where a jumper is at the time t: it jumps from cell to cell on a circle. *arc: 0 on the ground .. 1 at the top */
static v3 jumper(float t, float cx, float cz, float r, float rate, float phase, float jump, float *yaw, float *arc, float *shadow_y)
{
    float f = t * rate + phase, k = floorf(f), s = f - k, da = (r > .5f ? 1.25f / r : 0);
    float a0 = k * da, a1 = (k + 1) * da;
    int x0 = (int)floorf(cx + r * cosf(a0)), z0 = (int)floorf(cz + r * sinf(a0)), x1 = (int)floorf(cx + r * cosf(a1)), z1 = (int)floorf(cz + r * sinf(a1));
    float h0 = ground(x0, z0), h1 = ground(x1, z1), e = s * s * (3 - 2 * s), up = 4.f * s * (1 - s);
    *yaw = r > .5f ? atan2f((float)(x1 - x0) + .001f * cosf(a0 + 1.6f), (float)(z1 - z0) + .001f * sinf(a0 + 1.6f)) * 180.f / U_PI : t * 140.f + phase * 90.f;
    *arc = up;
    *shadow_y = s < .5f ? h0 : h1;
    return V3(u_mix((float)x0, (float)x1, e) + .5f, u_mix(h0, h1, e) + up * (jump + .45f * fabsf(h1 - h0)), u_mix((float)z0, (float)z1, e) + .5f);
}

/* the model matrix of an object at p that looks along f (its +z), rolled around f */
static void place(v3 p, v3 f, float roll)
{
    f = vunit(f);
    v3 r = vunit(vcross(V3(0, 1, 0), f)), u = vcross(f, r);
    const GLfloat m[16] = { r.x, r.y, r.z, 0, u.x, u.y, u.z, 0, f.x, f.y, f.z, 0, p.x, p.y, p.z, 1 };
    glMultMatrixf(m);
    if (roll != 0)
        glRotatef(roll, 0, 0, 1);
}
/* the part k of the dragon (0: the head): it flies around the middle of the island and winds up and down */
static v3 dragon_pos(float t, float k)
{
    float s = t * .30f - k * .046f;
    return V3(WX + 29.f * cosf(s), 33.f + 3.f * sinf(2.f * s) + .5f * sinf(t * 3.f - k * .9f), WZ + 29.f * sinf(s));
}
static v3 boat_pos(float t, v3 *heading)
{
    float s = -t * .062f + 3.9f;
    *heading = V3(sinf(s), 0, -cosf(s));
    return V3(WX + 60.f * cosf(s), (float)WL - .45f + .07f * sinf(t * 1.7f), WZ + 60.f * sinf(s));
}

/* a figure at the origin of the model matrix: the body, the head, the arms (side 0: -x) and the legs */
static void figure(int k, float head_x, const float arm_x[2], float arm_roll, const float leg_x[2], int with_tool)
{
    cg_draw(&body[k]);
    glPushMatrix();
    glTranslatef(0, 1.5f, 0);
    glRotatef(head_x, 1, 0, 0);
    cg_draw(&head[k]);
    glPopMatrix();
    for (int q = 0; q < 2; q++) {
        float s = q ? 1.f : -1.f;
        glPushMatrix();
        glTranslatef(s * .37f, 1.5f, 0);
        glRotatef(arm_x[q], 1, 0, 0);
        glRotatef(s * arm_roll, 0, 0, 1);
        cg_draw(&arm[k]);
        if (with_tool && q)
            cg_draw(&tool);
        glPopMatrix();
        glPushMatrix();
        glTranslatef(s * .125f, .75f, 0);
        glRotatef(leg_x[q], 1, 0, 0);
        cg_draw(&leg[k]);
        glPopMatrix();
    }
}
/* a square that faces the camera, for arrays of GL_TRIANGLES (18 floats, 24 bytes) */
static void square(GLfloat *p, GLubyte *g, const struct cam *cam, v3 c, float sz, col k)
{
    static const int ix[6] = { 0, 1, 2, 0, 2, 3 };
    v3 r = vmul(cam->right, sz), up = vmul(cam->up, sz);
    v3 q[4] = { vsub(vsub(c, r), up), vsub(vadd(c, r), up), vadd(vadd(c, r), up), vadd(vsub(c, r), up) };
    for (int i = 0; i < 6; i++) {
        p[i * 3] = q[ix[i]].x, p[i * 3 + 1] = q[ix[i]].y, p[i * 3 + 2] = q[ix[i]].z;
        g[i * 4] = (GLubyte)(255.f * u_sat(k.r)), g[i * 4 + 1] = (GLubyte)(255.f * u_sat(k.g));
        g[i * 4 + 2] = (GLubyte)(255.f * u_sat(k.b)), g[i * 4 + 3] = (GLubyte)(255.f * u_sat(k.a));
    }
}
/* a glow that faces the camera, for arrays of GL_TRIANGLES with the blend function GL_ONE, GL_ONE: 4 triangles, the
 * color k in the middle and black at the 4 corners (36 floats, 48 bytes) */
static void diamond(GLfloat *p, GLubyte *g, const struct cam *cam, v3 c, float sz, col k)
{
    v3 r = vmul(cam->right, sz), up = vmul(cam->up, sz);
    v3 q[4] = { vadd(c, r), vadd(c, up), vsub(c, r), vsub(c, up) };
    memset(g, 0, 48);
    for (int i = 0; i < 4; i++) {
        const v3 t[3] = { c, q[i], q[(i + 1) & 3] };
        for (int j = 0; j < 3; j++)
            p[i * 9 + j * 3] = t[j].x, p[i * 9 + j * 3 + 1] = t[j].y, p[i * 9 + j * 3 + 2] = t[j].z, g[i * 12 + j * 4 + 3] = 255;
        g[i * 12] = (GLubyte)(255.f * u_sat(k.r * k.a)), g[i * 12 + 1] = (GLubyte)(255.f * u_sat(k.g * k.a)), g[i * 12 + 2] = (GLubyte)(255.f * u_sat(k.b * k.a));
    }
}
/* a triangle with a color for arrays of GL_TRIANGLES (9 floats, 12 bytes) */
static void utri(GLfloat *p, GLubyte *g, int *n, v3 a, v3 b, v3 c, col k)
{
    const GLfloat q[9] = { a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z };
    memcpy(p + *n * 9, q, sizeof q);
    for (int i = 0; i < 3; i++) {
        GLubyte *o = g + *n * 12 + i * 4;
        o[0] = (GLubyte)(255.f * u_sat(k.r)), o[1] = (GLubyte)(255.f * u_sat(k.g)), o[2] = (GLubyte)(255.f * u_sat(k.b)), o[3] = 255;
    }
    ++*n;
}
static void light(GLenum l, v3 p, col c, float k, float kl, float kq)
{
    const GLfloat pos[4] = { p.x, p.y, p.z, 1 }, d[4] = { u_sat(c.r * k / 3.9f) * 3.9f, u_sat(c.g * k / 3.9f) * 3.9f, u_sat(c.b * k / 3.9f) * 3.9f, 1 };
    const GLfloat zero[4] = { 0, 0, 0, 1 };
    glEnable(l);
    glLightfv(l, GL_POSITION, pos);
    glLightfv(l, GL_DIFFUSE, d);
    glLightfv(l, GL_SPECULAR, zero);
    glLightf(l, GL_CONSTANT_ATTENUATION, 1.f);
    glLightf(l, GL_LINEAR_ATTENUATION, kl);
    glLightf(l, GL_QUADRATIC_ATTENUATION, kq);
}
/* the rocket r of the fire works: a new one each 4.5 s. *age: the time since the start (it bursts at 1.1 s) */
static v3 rocket(float t, int r, float *age, col *c, int *seed)
{
    float f = t / 4.5f + (float)r * .37f, n = floorf(f);
    *age = (f - n) * 4.5f, *seed = (int)n * 7 + r;
    *c = c_hsv(u_hash2(*seed, 3), .85f, 1.f);
    return V3(OX + 38.5f + 22.f * (u_hash2(*seed, 1) - .5f), village_y + 24.f + 8.f * u_hash2(*seed, 4), OZ + 33.5f + 22.f * (u_hash2(*seed, 2) - .5f));
}

static void voxel_draw(double t, int w, int h)
{
    const float zfar = 300.f, tanh_ = 1.25f;
    float tt = (float)t, u = fmodf(tt, 84.f), tc = fmodf(tt, 168.f);
    /* the time of the day: 1 the day, 0 the night; `dusk` is 1 in the middle of the change */
    float day = 1.f - u_step(74.f, 84.f, tc) + u_step(158.f, 168.f, tc), night = 1.f - day, dusk = 4.f * day * night;
    col skyc = c_mix(c_mix(C3(.035f, .06f, .15f), C3(.62f, .80f, .96f), day), C3(.90f, .55f, .32f), .65f * dusk);
    col sky_top = c_mix(c_mix(C3(.005f, .012f, .06f), C3(.22f, .50f, .90f), day), C3(.35f, .30f, .55f), .5f * dusk);
    col sky_hor = c_mix(c_mix(C3(.05f, .09f, .22f), C3(.70f, .86f, .98f), day), C3(1.f, .55f, .22f), .8f * dusk);
    int shot = (int)(u / 12.f);
    u -= 12.f * (float)shot;
    v3 bh, bp = boat_pos(tt, &bh), at, eye;
    float fov = 38.f, znear = 2.f;
    switch (shot) {
    default: {                  /* the islands */
        float an = tt * (2 * U_PI / 56.f) + .6f, rad = 70.f + 6.f * sinf(tt * .13f);
        at = V3(WX + 3.f * sinf(tt * .1f), 7.5f, WZ), eye = V3(at.x + rad * cosf(an), 30.f + 6.f * sinf(tt * .17f), at.z + rad * sinf(an));
        break;
    }
    case 1: {                   /* the village: around the well, on the side away from the tower */
        at = V3(OX + 38.5f, village_y + 2.f + 2.f * night, OZ + 33.5f);
        float ta = atan2f(tower_top.z - at.z, tower_top.x - at.x) + U_PI - .66f + u * .11f;
        eye = V3(at.x + 21.f * cosf(ta), village_y + 16.f - 3.f * night, at.z + 21.f * sinf(ta)), fov = 46.f;
        break;
    }
    case 2:                     /* a walk through the village, at the height of the eyes */
        /* from the south between two houses to the well */
        eye = V3(OX + 39.f + .5f * sinf(u * .5f), 0, OZ + 44.5f - .5f * u);
        eye.y = u_mix((float)hm[(int)eye.x][(int)(eye.z - .5f)], (float)hm[(int)eye.x][(int)(eye.z + .5f)], eye.z - .5f - floorf(eye.z - .5f)) + 1.8f +
                .04f * sinf(tt * 7.f);
        at = V3(OX + 38.5f, village_y + 2.2f + .8f * night, OZ + 33.5f), fov = 58.f, znear = .45f;
        break;
    case 3: {                   /* beside the dragon, the island below */
        v3 d = dragon_pos(tt + .5f, 5.f), out = vunit(V3(d.x - WX, 0, d.z - WZ));
        at = dragon_pos(tt, 3.f), eye = vadd(d, vadd(vmul(out, 10.f + .5f * u), V3(0, 4.5f, 0))), fov = 50.f;
        break;
    }
    case 4: {                   /* the boat, the island behind it */
        v3 out = vunit(V3(bp.x - WX, 0, bp.z - WZ));
        at = vadd(bp, V3(0, 1.8f, 0)), eye = vadd(bp, vadd(vmul(out, 10.f), vadd(vmul(bh, -5.f + .6f * u), V3(0, 3.4f, 0)))), fov = 46.f;
        break;
    }
    case 5:                     /* the mill and the birds */
        at = vadd(mill, V3(0, .5f, 0)), eye = V3(mill.x + 15.f * cosf(.95f + u * .10f), mill.y + 5.5f, mill.z + 15.f * sinf(.95f + u * .10f)), fov = 46.f;
        break;
    case 6:                     /* from above: the sun sets or rises */
        at = V3(WX, 6.f, WZ), eye = V3(WX + 18.f * cosf(u * .2f), 112.f - 2.6f * u, WZ + 18.f * sinf(u * .2f)), fov = 42.f;
        break;
    }
    glViewport(0, 0, w, h);
    glClearColor(skyc.r, skyc.g, skyc.b, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    struct cam cam = s_camera_roll(eye, at, 0, fov, znear, zfar, w, h);
    /* the sky: a gradient from the horizon up (below it the sea covers the picture, the clear color is that of the fog) */
    float hy = -cam.fwd.y / sqrtf(1.f - cam.fwd.y * cam.fwd.y + 1e-6f) / tanf(fov * U_PI / 360.f) - .05f;
    if (hy < 1.f) {
        hy = hy < -1.f ? -1.f : hy;
        col ct = c_mix(sky_hor, sky_top, u_sat((1.f - hy) / .62f));
        const GLfloat q[8] = { -1, hy, 1, hy, -1, 1, 1, 1 };
        const GLubyte qc[16] = { (GLubyte)(255.f * u_sat(sky_hor.r)), (GLubyte)(255.f * u_sat(sky_hor.g)), (GLubyte)(255.f * u_sat(sky_hor.b)), 255,
                                 (GLubyte)(255.f * u_sat(sky_hor.r)), (GLubyte)(255.f * u_sat(sky_hor.g)), (GLubyte)(255.f * u_sat(sky_hor.b)), 255,
                                 (GLubyte)(255.f * u_sat(ct.r)), (GLubyte)(255.f * u_sat(ct.g)), (GLubyte)(255.f * u_sat(ct.b)), 255,
                                 (GLubyte)(255.f * u_sat(ct.r)), (GLubyte)(255.f * u_sat(ct.g)), (GLubyte)(255.f * u_sat(ct.b)), 255 };
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadIdentity();
        glDisable(GL_LIGHTING), glDisable(GL_FOG), glDisable(GL_DEPTH_TEST), glDisable(GL_BLEND), glDisable(GL_CULL_FACE);
        glDepthMask(GL_FALSE);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);
        glVertexPointer(2, GL_FLOAT, 0, q);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, qc);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDepthMask(GL_TRUE);
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
    }

    /* behind all: the stars, the moon and the sun (a glow far behind the island) */
    s_glow_begin();
    glDisable(GL_DEPTH_TEST);
    if (night > .02f) {
        enum { NS = 110 };
        static GLfloat sp[NS * 18];
        static GLubyte sc[NS * 24];
        for (int i = 0; i < NS; i++) {
            float a = u_hash2(i, 31) * 2 * U_PI, e = .06f + 1.35f * u_hash2(i, 32), sz = .30f + .45f * u_hash2(i, 33);
            float tw = night * (.55f + .45f * sinf(tt * (2.f + 3.f * u_hash2(i, 34)) + (float)i));
            square(sp + i * 18, sc + i * 24, &cam, vadd(eye, vmul(V3(cosf(a) * cosf(e), sinf(e), sinf(a) * cosf(e)), 200.f)), sz,
                   C4(.9f * tw, .92f * tw, tw, 1));
        }
        glVertexPointer(3, GL_FLOAT, 0, sp);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, sc);
        glDrawArrays(GL_TRIANGLES, 0, NS * 6);
        v3 moon = vadd(eye, vmul(vunit(V3(-.5f, .42f, -.6f)), 200.f));
        s_glow(&cam, moon, 13.f, C4(.55f, .65f, 1.f, .35f * night));
        s_glow(&cam, moon, 7.f, C4(.95f, .97f, 1.f, night));
    }
    if (day > .02f)
        s_glow(&cam, vadd(at, vmul(vunit(V3(sun.x, .32f - .2f * dusk, sun.z)), 190.f)), 26.f + 14.f * dusk,
               c_mix(C4(1.f, .95f, .7f, .55f * day), C4(1.f, .5f, .15f, .8f * day), dusk));
    s_glow_end();

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glShadeModel(GL_SMOOTH);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    col ldc = c_mix(c_mix(C3(.10f, .14f, .27f), C3(.62f, .58f, .50f), day), C3(.80f, .42f, .20f), .6f * dusk);
    col lac = c_mix(c_mix(C3(.15f, .19f, .34f), C3(.56f, .60f, .68f), day), C3(.50f, .40f, .42f), .5f * dusk);
    const GLfloat lp[4] = { sun.x, sun.y, sun.z, 0 }, ld[4] = { ldc.r, ldc.g, ldc.b, 1 }, la[4] = { lac.r, lac.g, lac.b, 1 }, zero[4] = { 0, 0, 0, 1 };
    const GLfloat fogc[4] = { skyc.r, skyc.g, skyc.b, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, lp);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, ld);
    glLightfv(GL_LIGHT0, GL_SPECULAR, zero);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, la);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, zero);

    /* the fire of the dragon (3 s of each 8 s), the rockets and the lights of the night */
    v3 dhead = dragon_pos(tt, 0), dfwd = vunit(vsub(dragon_pos(tt, -.5f), dragon_pos(tt, .5f))), mouth = vadd(dhead, vadd(vmul(dfwd, 1.9f), V3(0, -.25f, 0)));
    float fph = fmodf(tt + 2.f, 8.f), fire = fph < 3.f ? u_sat(fph * 4.f) * u_sat((3.f - fph) * 3.f) : 0;
    enum { NR = 3 };
    v3 rp[NR];
    col rc[NR];
    float ra[NR], flash = 0;
    int rs[NR], rmax = 0;
    for (int r = 0; r < NR; r++) {
        rp[r] = rocket(tt, r, &ra[r], &rc[r], &rs[r]);
        float f = night > .6f && ra[r] > 1.1f ? u_sat(1.f - (ra[r] - 1.1f) / 1.6f) : 0;
        if (f > flash)
            flash = f, rmax = r;
    }
    float ba = tt * .7f;                                    /* the beam of the light house turns */
    v3 bdir = vunit(V3(cosf(ba), -.16f, sinf(ba)));
    if (fire > 0)
        light(GL_LIGHT1, vadd(mouth, vmul(dfwd, 3.f)), C3(3.0f, 1.4f, .35f), fire * (.8f + .2f * sinf(tt * 31.f)) * (.35f + .65f * night), .02f, .012f);
    const int nl_max = fire > 0 ? 2 : 3;
    if (night > .02f) {
        /* The lights of the night: the village, the flash of a rocket, the light house (a spot), the tower, the mill,
         * the boat. Three of them are on, those that the shot shows: the unit computes each light at each vertex. */
        static const int order[7][6] = { { 0, 2, 1, 3, 4, 5 }, { 0, 1, 3, 2, 4, 5 }, { 0, 1, 3, 2, 4, 5 }, { 0, 1, 2, 3, 4, 5 },
                                         { 5, 2, 1, 0, 3, 4 }, { 4, 0, 1, 2, 3, 5 }, { 0, 2, 1, 3, 4, 5 } };
        for (int k = 0; k < nl_max && k < 6; k++) {
            GLenum l = GL_LIGHT2 + (GLenum)k;
            switch (order[shot][k]) {
            case 0: light(l, V3(OX + 38.5f, village_y + 4.5f, OZ + 33.5f), C3(1.7f, 1.2f, .55f), night, .04f, .022f); break;
            case 1: light(l, rp[rmax], rc[rmax], 1.8f * flash, .012f, .004f); break;
            case 2: {
                const GLfloat sd[3] = { bdir.x, bdir.y, bdir.z };
                light(l, beacon, C3(3.0f, 2.8f, 2.2f), night, .004f, .0f);
                glLightfv(l, GL_SPOT_DIRECTION, sd);
                glLightf(l, GL_SPOT_CUTOFF, 16.f);
                glLightf(l, GL_SPOT_EXPONENT, 6.f);
                break;
            }
            case 3: light(l, vadd(tower_top, V3(0, -3.f, 0)), C3(1.6f, 1.1f, .5f), night, .05f, .03f); break;
            case 4: light(l, vadd(mill, V3(0, -1.f, 1.5f)), C3(1.6f, 1.1f, .5f), night, .05f, .03f); break;
            default: light(l, vadd(bp, V3(0, 2.2f, 0)), C3(2.0f, 1.4f, .6f), night, .05f, .04f); break;
            }
        }
    }
    glEnable(GL_FOG);
    glFogf(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 90.f);
    glFogf(GL_FOG_END, 290.f);
    glFogfv(GL_FOG_COLOR, fogc);
    glEnableClientState(GL_VERTEX_ARRAY), glEnableClientState(GL_NORMAL_ARRAY), glEnableClientState(GL_COLOR_ARRAY);

    for (int i = 0; i < (N / CH) * (N / CH); i++)
        if (chunk[i].g.ni && !s_outside(&cam, chunk[i].c, chunk[i].r, tanh_, zfar)) {
            /* the groups of faces that can look at the camera: +z, up, -z are one part of the mesh, +x, -x the next */
            const unsigned *o = chunk[i].off;
            float x0 = (float)(i % (N / CH) * CH), z0 = (float)(i / (N / CH) * CH);
            unsigned a0 = eye.z > z0 + 1.f ? o[0] : o[1], a1 = eye.z < z0 + CH - 1.f ? o[3] : o[2];
            unsigned b0 = eye.x > x0 + 1.f ? o[3] : o[4], b1 = eye.x < x0 + CH - 1.f ? o[5] : o[4];
            if (a1 == b0)
                a1 = b1, b0 = b1;
            if (a1 > a0)
                cg_draw_part(&chunk[i].g, a0, a1 - a0);
            if (b1 > b0)
                cg_draw_part(&chunk[i].g, b0, b1 - b0);
        }
    for (int k = 0; k < NZONE; k++)                         /* the small parts of the places that this shot shows */
        if (zone[k].shots >> shot & 1) {
            cg_draw(&zone[k].solid);
            glDisable(GL_CULL_FACE);
            cg_draw(&zone[k].flat);
            glEnable(GL_CULL_FACE);
        }
    for (int k = 0; k < 12 && (shot == 1 || shot == 2); k++)
        if (wallp[k].solid.ni && vdot(vsub(eye, wallp[k].at), wallp[k].n) > 0) {
            cg_draw(&wallp[k].solid);
            glDisable(GL_CULL_FACE);
            cg_draw(&wallp[k].flat);
            glEnable(GL_CULL_FACE);
        }

    /* the mill, the boat with its sailor, the dragon, the birds */
    glPushMatrix();
    glTranslatef(mill.x, mill.y, mill.z);
    glRotatef(tt * 34.f, 0, 0, 1);
    cg_draw(&sails);
    glPopMatrix();
    glPushMatrix();
    place(bp, bh, 4.f * sinf(tt * 1.3f));
    cg_draw(&boat);
    glTranslatef(0, .7f, -1.3f);
    const float sa[2] = { -15.f, -150.f + 25.f * sinf(tt * 5.f) }, sl[2] = { 0, 0 };
    figure(2, 8.f * sinf(tt * .8f), sa, 10.f, sl, 0);
    glPopMatrix();
    for (int k = 0; k < 14; k++) {
        glPushMatrix();
        place(dragon_pos(tt, (float)k), vsub(dragon_pos(tt, (float)k - .5f), dragon_pos(tt, (float)k + .5f)), 10.f * sinf(tt * 1.4f - (float)k * .5f));
        cg_draw(&dragon[k == 0 ? 0 : k < 6 ? 1 : k < 11 ? 2 : 3]);
        for (int q = 0; q < 2 && k == 3; q++) {             /* the wings beat */
            glPushMatrix();
            glTranslatef(q ? .45f : -.45f, .30f, 0);
            glRotatef((q ? 1.f : -1.f) * (10.f + 36.f * sinf(tt * 3.4f)), 0, 0, 1);
            cg_draw(&dwing[q]);
            glPopMatrix();
        }
        glPopMatrix();
    }
    /* the balloon drifts around the islands, twice in a period, on the other side than the dragon */
    float bla = tt * (2 * U_PI / 84.f) + .45f;
    v3 blp = V3(WX + 40.f * cosf(bla), 27.f + 2.f * sinf(tt * (2 * U_PI / 42.f)), WZ + 40.f * sinf(bla));
    if (!s_outside(&cam, blp, 7.5f, tanh_, zfar)) {
        glPushMatrix();
        glTranslatef(blp.x, blp.y, blp.z);
        glRotatef(tt * 6.f, 0, 1, 0);
        glRotatef(3.f * sinf(tt * .9f), 1, 0, 0);
        cg_draw(&balloon);
        glPopMatrix();
    }
    for (int i = 0; i < nbird; i++) {
        float s = tt * (.55f + .06f * (float)i) + (float)i * 1.1f, r = 8.f + 1.8f * (float)i, flap = 38.f * sinf(tt * 9.f + (float)i * 2.f);
        v3 p = V3(mill.x + r * cosf(s), mill.y + 5.f + 1.6f * sinf(tt * .7f + (float)i), mill.z + r * sinf(s));
        if (s_outside(&cam, p, 1.f, tanh_, zfar))
            continue;
        glPushMatrix();
        place(p, V3(-sinf(s), .1f * cosf(tt * .7f + (float)i), cosf(s)), -18.f);
        cg_draw(&bird);
        for (int q = 0; q < 2; q++) {
            glPushMatrix();
            if (q)
                glRotatef(180.f, 0, 1, 0);
            glTranslatef(.10f, .04f, 0);
            glRotatef(q ? -flap : flap, 0, 0, 1);
            cg_draw(&wing);
            glPopMatrix();
        }
        glPopMatrix();
    }

    /* the figures and the animals; the place of the shadow of each */
    enum { MAXJ = 48 };
    static GLfloat sh[MAXJ * 18];
    int nsh = 0, nring = (nfig + 2) / 3;
    for (int i = 0; i < nfig + npet; i++) {
        int is_pet = i >= nfig, ring = !is_pet && i % 3 == 0, worker = !is_pet && (i == 1 || i == 2), kind = (i - nfig) % 3;
        float yaw, arc, sy, u1 = u_hash2(i, 21), u2 = u_hash2(i, 22), u3 = u_hash2(i, 23);
        v3 p;
        if (ring) {             /* the dancers around the well: they jump on the spot, one after the other */
            float a = ((float)(i / 3) + .25f) / (float)nring * 2 * U_PI;      /* none between the well and the camera of the walk */
            p = jumper(tt, OX + 38.5f + 2.9f * cosf(a), OZ + 33.5f + 2.9f * sinf(a), 0, 1.5f, (float)i * .23f, 1.0f, &yaw, &arc, &sy);
        } else if (worker) {    /* one works on the farm, one at the house */
            p = i == 1 ? V3(OX + 25.5f, farm_y, OZ + 33.5f) : V3(OX + 37.0f, village_y, OZ + 37.5f);
            yaw = i == 1 ? 180.f : -90.f, arc = 0, sy = p.y;
        } else if (is_pet) {
            p = jumper(tt, MX - 22.f + 44.f * u1, MZ - 22.f + 44.f * u2, 2.f + 4.f * u3, kind == 2 ? 1.3f : 2.6f, u1 * 7.f, kind == 2 ? .22f : .45f, &yaw, &arc, &sy);
        } else {
            p = jumper(tt, OX + 22.f + 20.f * u1, OZ + 22.f + 20.f * u2, 5.f + 11.f * u3, 1.55f + .3f * u1, u2 * 9.f, 1.15f, &yaw, &arc, &sy);
        }
        float half = (is_pet ? (kind == 2 ? .42f : .30f) : .36f) * (1.f - .45f * arc), y = sy + .04f;
        if (nsh < MAXJ) {
            const GLfloat q[18] = { p.x - half, y, p.z - half, p.x - half, y, p.z + half, p.x + half, y, p.z - half,
                                    p.x + half, y, p.z - half, p.x - half, y, p.z + half, p.x + half, y, p.z + half };
            memcpy(sh + nsh++ * 18, q, sizeof q);
        }
        if (s_outside(&cam, vadd(p, V3(0, 1, 0)), 1.6f, tanh_, zfar))
            continue;
        glPushMatrix();
        glTranslatef(p.x, p.y, p.z);
        glRotatef(yaw, 0, 1, 0);
        if (is_pet) {
            glRotatef(-18.f * arc, 1, 0, 0);
            cg_draw(&pet[kind]);
            glPopMatrix();
            continue;
        }
        float swing = sinf(arc * U_PI * .5f) * 50.f, work = worker ? .5f + .5f * sinf(tt * 4.2f + (float)i) : 0;
        float ax[2], lx[2];
        for (int q = 0; q < 2; q++) {
            float sg = q ? 1.f : -1.f;
            ax[q] = worker ? (q ? -125.f + 95.f * work : -20.f) : ring ? -170.f * arc - 10.f : sg * swing - 60.f * arc;
            lx[q] = ring ? sg * 22.f * arc : -sg * swing;
        }
        if (worker)
            glRotatef(8.f + 10.f * work, 1, 0, 0);
        figure(i & 3, ring ? 14.f * sinf(tt * 5.f + (float)i) : -10.f * arc, ax, ring ? 18.f : 6.f, lx, worker);
        glPopMatrix();
    }

    /* the clouds drift (two copies, one period apart); the light of the sun and of the night is on them too */
    float drift = fmodf(tt * 1.6f, 160.f);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    for (int k = 0; k < 2; k++) {
        glPushMatrix();
        glTranslatef(drift - 160.f * (float)k, 0, 14.f);
        cg_draw(&cloud);
        glPopMatrix();
    }
    glDisable(GL_BLEND);
    glDisable(GL_LIGHTING);
    cg_draw(&lampg);                                        /* the lamps and the windows shine */
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    /* without light, seen from both sides: the flag on the tower in the wind (its pole faces the camera), and
     * butterflies in the village by day */
    enum { NFLAG = 8, NBF = 8, NUT = NFLAG * 4 + 2 + NBF * 2 };
    static GLfloat up[NUT * 9];
    static GLubyte uc[NUT * 12];
    int nu = 0;
    const float lum = .28f + .72f * day;
    {
        const v3 base = vadd(tower_top, V3(0, -1.f, 0)), topp = vadd(base, V3(0, 4.6f, 0)), wd = V3(.8f, 0, .6f), sd = V3(-.6f, 0, .8f);
        v3 pr = vmul(vunit(V3(cam.right.x, 0, cam.right.z)), .06f), fp[NFLAG + 1][3];
        utri(up, uc, &nu, vsub(base, pr), vadd(base, pr), vadd(topp, pr), c_mul(C3(.50f, .38f, .22f), lum));
        utri(up, uc, &nu, vsub(base, pr), vadd(topp, pr), vsub(topp, pr), c_mul(C3(.50f, .38f, .22f), lum));
        for (int k = 0; k <= NFLAG; k++) {
            float f = (float)k / NFLAG, ph = tt * 5.5f - (float)k * .85f;
            for (int r = 0; r < 3; r++)
                fp[k][r] = vadd(topp, vadd(vadd(vmul(wd, 2.6f * f), vmul(sd, .30f * f * sinf(ph))), V3(0, -.65f * (float)r - .18f * f * f + .05f * f * cosf(ph), 0)));
        }
        for (int k = 0; k < NFLAG; k++) {
            float sh = lum * (.84f + .16f * cosf(tt * 5.5f - ((float)k + .5f) * .85f));
            for (int r = 0; r < 2; r++) {
                col c = c_mul(r ? C3(.98f, .84f, .20f) : C3(.90f, .16f, .14f), sh);
                utri(up, uc, &nu, fp[k][r], fp[k][r + 1], fp[k + 1][r + 1], c);
                utri(up, uc, &nu, fp[k][r], fp[k + 1][r + 1], fp[k + 1][r], c);
            }
        }
    }
    for (int i = 0; i < NBF && day > .3f && (shot == 1 || shot == 2); i++) {
        static const float bc[4][3] = { { .98f, .55f, .10f }, { .96f, .96f, .98f }, { .30f, .60f, .98f }, { .98f, .88f, .25f } };
        float a = tt * (.9f + .5f * u_hash2(i, 81)) + (float)i * 2.f, r = 1.2f + 1.6f * u_hash2(i, 82), th = .25f + 1.f * fabsf(sinf(tt * 13.f + (float)i * 1.7f));
        v3 p = V3(OX + 31.f + 16.f * u_hash2(i, 83) + r * cosf(a), village_y + .9f + .45f * sinf(tt * 1.7f + (float)i), OZ + 24.f + 15.f * u_hash2(i, 84) + r * sinf(a));
        v3 d = V3(-sinf(a) * .13f, 0, cosf(a) * .13f), rt = V3(cosf(a) * .26f * cosf(th), .26f * sinf(th), sinf(a) * .26f * cosf(th));
        col c = c_mul(C3(bc[i & 3][0], bc[i & 3][1], bc[i & 3][2]), lum * (day - .3f) / .7f + (1.f - (day - .3f) / .7f) * .3f);
        utri(up, uc, &nu, vadd(p, d), vsub(p, d), vadd(p, rt), c);
        utri(up, uc, &nu, vadd(p, d), vsub(p, d), vadd(p, V3(-rt.x, rt.y, -rt.z)), c);
    }
    glDisable(GL_CULL_FACE);
    glVertexPointer(3, GL_FLOAT, 0, up);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, uc);
    glDrawArrays(GL_TRIANGLES, 0, nu * 3);
    glEnable(GL_CULL_FACE);
    glDisableClientState(GL_COLOR_ARRAY), glDisableClientState(GL_NORMAL_ARRAY);

    /* the shadows of the jumpers, then the sea floor and the water */
    glEnable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.f, -2.f);
    glColor4f(0, 0, .05f, .36f * (.35f + .65f * day));
    glVertexPointer(3, GL_FLOAT, 0, sh);
    glDrawArrays(GL_TRIANGLES, 0, nsh * 6);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    /* The sea floor, the deep sea, the water over the floor (build_sea). In the walk the houses hide almost all of the
     * sea, and what is hidden costs fill time too, a blended layer twice: there the water is opaque in the mixed
     * color, without the floor, the foam and the waves. */
    const int far_sea = shot == 2;
    col bed = c_mix(C3(.012f, .04f, .12f), C3(.08f, .26f, .50f), day), wat = c_mix(c_mix(C3(.04f, .13f, .32f), C3(.14f, .50f, .86f), day), C3(.55f, .40f, .45f), .35f * dusk);
    col deep = c_mix(bed, wat, .62f);
    glPushMatrix();
    glTranslatef(0, WL - 2.f, 0);
    glColor4f(bed.r, bed.g, bed.b, 1);
    glVertexPointer(3, GL_FLOAT, 0, sea_floor);
    if (!far_sea)
        glDrawArrays(GL_TRIANGLES, 0, nv_floor);
    glTranslatef(0, 1.85f, 0);
    glColor4f(deep.r, deep.g, deep.b, 1);
    glVertexPointer(3, GL_FLOAT, 0, sea_deep);
    glDrawArrays(GL_TRIANGLES, 0, nv_deep);
    if (!far_sea)
        glEnable(GL_BLEND), glColor4f(wat.r, wat.g, wat.b, .62f);
    glVertexPointer(3, GL_FLOAT, 0, sea_water);
    glDrawArrays(GL_TRIANGLES, 0, nv_water);
    glEnable(GL_BLEND);
    glEnable(GL_POLYGON_OFFSET_FILL);           /* the foam is in the plane of the water */
    for (int g = 0; g < 3 && !far_sea; g++) {
        float f = .30f + .26f * sinf(tt * 1.15f + 2.1f * (float)g);
        glColor4f(.14f + .86f * day, .18f + .82f * day, .30f + .70f * day, f);
        glVertexPointer(3, GL_FLOAT, 0, foam[g]);
        glDrawArrays(GL_TRIANGLES, 0, nv_foam[g]);
    }
    glPopMatrix();
    /* in the plane of the water too: the wake of the boat, and lines of light that come and go on the waves */
    enum { NWAKE = 7, NWAVE = 36, NSPK2 = 28 };
    static GLfloat wp[(NWAKE + NWAVE) * 18];
    static GLubyte wc[(NWAKE + NWAVE) * 24];
    int nw = 0;
    const col seal = C3(.14f + .86f * day, .18f + .82f * day, .30f + .70f * day);
    for (int k = 0; k < NWAKE; k++) {
        v3 hd, q = boat_pos(tt - .50f - .30f * (float)k, &hd);
        float sz = .38f + .13f * (float)k;
        const struct cam fl = { .right = V3(sz, 0, 0), .up = V3(0, 0, -sz) };
        square(wp + nw * 18, wc + nw * 24, &fl, V3(q.x, WL - .15f, q.z), 1.f, C4(seal.r, seal.g, seal.b, .42f * (1.f - (float)k / NWAKE))), nw++;
    }
    for (int i = 0; i < NWAVE; i++) {
        float an = u_hash2(i, 91) * 2 * U_PI, rad = 44.f + 50.f * u_hash2(i, 92), ph = tt / 14.f + u_hash2(i, 93), len = 2.f + 3.f * u_hash2(i, 94);
        ph -= floorf(ph);
        v3 q = V3(WX + rad * cosf(an), WL - .15f, WZ + rad * sinf(an) + 6.f * (ph - .5f));
        int land = 0;
        for (int e = -1; e <= 1; e++) {
            int x = (int)floorf(q.x + (float)e * len), z = (int)floorf(q.z);
            land |= x >= 0 && x < N && z >= 0 && z < N && hm[x][z] >= WL;
        }
        if (land || s_outside(&cam, q, len, tanh_, zfar))
            continue;
        const struct cam fl = { .right = V3(len, 0, 0), .up = V3(0, 0, -.13f) };
        square(wp + nw * 18, wc + nw * 24, &fl, q, 1.f, C4(seal.r, seal.g, seal.b, .22f * sinf(U_PI * ph))), nw++;
    }
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, wp);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, wc);
    if (!far_sea)
        glDrawArrays(GL_TRIANGLES, 0, nw * 6);
    glDisable(GL_POLYGON_OFFSET_FILL);

    /* additive: the fire of the dragon, the fire works, the beam of the light house, the glow of the lamps */
    glDisable(GL_FOG), glDisable(GL_CULL_FACE);
    glBlendFunc(GL_ONE, GL_ONE);
    glDepthMask(GL_FALSE);
    glEnableClientState(GL_COLOR_ARRAY);
    if (night > .6f) {
        enum { NSPK = 44 };
        static GLfloat lp2[NR * (NSPK + 1) * 6];
        static GLubyte lc2[NR * (NSPK + 1) * 8];
        int nl = 0;
        for (int r = 0; r < NR; r++) {
            float a = ra[r] - 1.1f, k = (night - .6f) * 2.5f;
            v3 from = V3(rp[r].x + 3.f * (u_hash2(rs[r], 6) - .5f), village_y, rp[r].z + 3.f * (u_hash2(rs[r], 7) - .5f));
            for (int i = 0; i < (a < 0 ? 1 : NSPK); i++) {
                v3 p0, p1;
                col c = rc[r];
                float f;
                if (a < 0) {        /* the rocket climbs */
                    float e0 = u_sat(ra[r] / 1.1f), e1 = u_sat((ra[r] - .16f) / 1.1f);
                    p0 = vadd(from, vmul(vsub(rp[r], from), 1.f - (1.f - e0) * (1.f - e0))), p1 = vadd(from, vmul(vsub(rp[r], from), 1.f - (1.f - e1) * (1.f - e1)));
                    c = C3(1.f, .8f, .4f), f = k;
                } else {            /* the sparks: out from the middle, slower with the time, and down */
                    float az = u_hash2(rs[r] * 64 + i, 11) * 2 * U_PI, cz = 2.f * u_hash2(rs[r] * 64 + i, 12) - 1.f, sz = sqrtf(1.f - cz * cz);
                    v3 d = V3(sz * cosf(az), cz, sz * sinf(az));
                    float sp = 9.f + 3.f * u_hash2(rs[r] * 64 + i, 13), b = a > .22f ? a - .22f : 0;
                    float d0 = sp * (1.f - expf(-2.2f * a)), d1 = sp * (1.f - expf(-2.2f * b));
                    p0 = vadd(rp[r], vadd(vmul(d, d0), V3(0, -1.6f * a * a, 0))), p1 = vadd(rp[r], vadd(vmul(d, d1), V3(0, -1.6f * b * b, 0)));
                    f = k * u_sat(1.f - a / 2.4f) * (i & 1 ? 1.f : .7f + .3f * sinf(tt * 40.f + (float)i));
                    if (i % 5 == 0)
                        c = C3(1.f, 1.f, .9f);
                }
                GLfloat *q = lp2 + nl * 6;
                GLubyte *g = lc2 + nl * 8;
                q[0] = p0.x, q[1] = p0.y, q[2] = p0.z, q[3] = p1.x, q[4] = p1.y, q[5] = p1.z;
                g[0] = (GLubyte)(255.f * u_sat(c.r * f)), g[1] = (GLubyte)(255.f * u_sat(c.g * f)), g[2] = (GLubyte)(255.f * u_sat(c.b * f)), g[3] = 255;
                g[4] = g[5] = g[6] = 0, g[7] = 255;
                nl++;
            }
        }
        glLineWidth(2.f);
        glVertexPointer(3, GL_FLOAT, 0, lp2);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, lc2);
        glDrawArrays(GL_LINES, 0, nl * 2);
        glLineWidth(1.f);
    }
    if (night > .02f) {
        /* The beam: two crossed blades, bright at the lamp. Each blade is 10 strips along the beam: an implementation
         * may interpolate the colors linear on the screen, and one long triangle that comes close to the eye would
         * then be dark over most of its length. */
        enum { NB = 10 };
        static GLfloat bq[2 * NB * 18];
        static GLubyte bc[2 * NB * 24];
        v3 sd = vmul(vunit(vcross(bdir, V3(0, 1, 0))), 5.f), up = V3(0, 5.f, 0);
        for (int bl = 0, n = 0; bl < 2; bl++)
            for (int k = 0; k < NB; k++, n++) {
                float t0 = (float)k / NB, t1 = (float)(k + 1) / NB;
                v3 c0 = vadd(beacon, vmul(bdir, 46.f * t0)), c1 = vadd(beacon, vmul(bdir, 46.f * t1)), o = bl ? up : sd;
                v3 q[4] = { vsub(c0, vmul(o, t0)), vadd(c0, vmul(o, t0)), vadd(c1, vmul(o, t1)), vsub(c1, vmul(o, t1)) };
                static const int ix[6] = { 0, 1, 2, 0, 2, 3 };
                for (int j = 0; j < 6; j++) {
                    float f = .75f * night * (1.f - (ix[j] < 2 ? t0 : t1));
                    bq[n * 18 + j * 3] = q[ix[j]].x, bq[n * 18 + j * 3 + 1] = q[ix[j]].y, bq[n * 18 + j * 3 + 2] = q[ix[j]].z;
                    bc[n * 24 + j * 4] = (GLubyte)(255.f * f), bc[n * 24 + j * 4 + 1] = (GLubyte)(245.f * f);
                    bc[n * 24 + j * 4 + 2] = (GLubyte)(200.f * f), bc[n * 24 + j * 4 + 3] = 255;
                }
            }
        glVertexPointer(3, GL_FLOAT, 0, bq);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, bc);
        glDrawArrays(GL_TRIANGLES, 0, 2 * NB * 6);
    }
    enum { NF = 30 };
    v3 fp[NF];
    float fa[NF];
    for (int i = 0; i < NF && fire > 0; i++) {
        float a = fmodf(tt * 1.7f + (float)i / NF + .37f * u_hash2(i, 41), 1.f), sp = 1.f + 2.6f * a;
        fa[i] = a;
        fp[i] = vadd(mouth, vadd(vmul(dfwd, 9.f * a * (.8f + .4f * u_hash2(i, 42))),
                                 V3(sp * (u_hash2(i, 43) - .5f) * a, sp * (u_hash2(i, 44) - .35f) * a, sp * (u_hash2(i, 45) - .5f) * a)));
    }
    /* squares that fade: the fire (it is seen in front of the bright sky of the day too) and the smoke of the chimneys */
    enum { NSM = 18 };
    static GLfloat qp[(NF + NSM) * 18];
    static GLubyte qc[(NF + NSM) * 24];
    int nq = 0;
    for (int i = 0; i < NSM; i++) {
        static const float ch[3][2] = { { OX + 34.5f, OZ + 24.5f }, { OX + 43.5f, OZ + 34.5f }, { OX + 32.5f, OZ + 36.5f } };
        float a = fmodf(tt * .22f + (float)(i / 3) / 6.f + .13f * (float)(i % 3), 1.f), g = (.62f + .12f * u_hash2(i, 51)) * (.30f + .70f * day);
        v3 p = V3(ch[i % 3][0] + 2.4f * a * a + .25f * sinf(tt * 1.3f + (float)i), village_y + 8.2f + 5.5f * a, ch[i % 3][1] + .9f * a + .2f * cosf(tt * 1.1f + (float)i));
        if (!s_outside(&cam, p, 1.f, tanh_, zfar))
            square(qp + nq * 18, qc + nq * 24, &cam, p, .22f + .6f * a, C4(g, g, g * 1.05f, .5f * (1.f - a))), nq++;
    }
    for (int i = 0; i < NF && fire > 0; i++) {
        float a = fa[i];
        col c = a < .35f ? c_mix(C3(1.f, .92f, .45f), C3(1.f, .55f, .08f), a / .35f) : c_mix(C3(1.f, .55f, .08f), C3(.55f, .07f, .03f), (a - .35f) / .65f);
        c.a = fire * (1.f - a * a) * .8f;
        square(qp + nq * 18, qc + nq * 24, &cam, fp[i], .22f + .75f * a, c), nq++;
    }
    if (nq) {
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glVertexPointer(3, GL_FLOAT, 0, qp);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, qc);
        glDrawArrays(GL_TRIANGLES, 0, nq * 6);
    }
    s_glow_begin();
    enum { NFLY = 16 };
    static GLfloat gp[(MAXLAMP + NF + NFLY + NSPK2) * 36];
    static GLubyte gc[(MAXLAMP + NF + NFLY + NSPK2) * 48];
    int ng = 0;
    for (int i = 0; i < NF && fire > 0; i += 3)
        diamond(gp + ng * 36, gc + ng * 48, &cam, fp[i], 1.4f + 2.f * fa[i], C4(1.f, .5f, .12f, fire * (1.f - fa[i]) * (.12f + .5f * night))), ng++;
    /* A glow for each lamp cube, in front of it. Close to the camera it is smaller: a glow that fills a part of the
     * picture is one more layer on each of its lines. */
    for (int i = 0; i < nlamp && night > .02f; i++) {
        v3 d = vsub(eye, lamp_p[i]);
        float dist = sqrtf(vdot(d, d));
        if (dist > 1.5f && !s_outside(&cam, lamp_p[i], 1.5f, tanh_, zfar))
            diamond(gp + ng * 36, gc + ng * 48, &cam, vadd(lamp_p[i], vmul(d, .8f / dist)), u_clamp(.15f * dist, .45f, 1.3f), C4(1.f, .72f, .30f, .6f * night)), ng++;
    }
    for (int i = 0; i < NFLY && night > .3f && (shot == 1 || shot == 2); i++) {     /* fire flies in the village */
        float f = sinf(tt * (1.1f + .9f * u_hash2(i, 71)) + (float)i * 2.3f);
        v3 p = V3(OX + 30.f + 18.f * u_hash2(i, 72) + .8f * sinf(tt * .5f + (float)i), village_y + .6f + 2.2f * u_hash2(i, 73) + .3f * sinf(tt * .8f + (float)i * 1.3f),
                  OZ + 23.f + 18.f * u_hash2(i, 74) + .8f * cosf(tt * .4f + (float)i));
        if (f > 0 && !s_outside(&cam, p, .5f, tanh_, zfar))
            diamond(gp + ng * 36, gc + ng * 48, &cam, p, .20f, C4(.70f, 1.f, .30f, f * f * (night - .3f) / .7f)), ng++;
    }
    for (int i = 0; i < NSPK2 && day > .2f; i++) {          /* the sun glitters on the sea */
        float an = u_hash2(i, 95) * 2 * U_PI, rad = 46.f + 44.f * u_hash2(i, 96), f = sinf(tt * (2.5f + 2.f * u_hash2(i, 97)) + (float)i * 1.7f);
        v3 q = V3(WX + rad * cosf(an), WL + .1f, WZ + rad * sinf(an));
        int x = (int)floorf(q.x), z = (int)floorf(q.z);
        if (f > .55f && !(x >= 0 && x < N && z >= 0 && z < N && hm[x][z] >= WL) && !s_outside(&cam, q, 1.f, tanh_, zfar))
            diamond(gp + ng * 36, gc + ng * 48, &cam, q, .26f + .2f * u_hash2(i, 98), C4(1.f, .97f, .85f, (f - .55f) * (f - .55f) / .2f * (day - .2f) / .8f)), ng++;
    }
    if (ng) {
        glVertexPointer(3, GL_FLOAT, 0, gp);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, gc);
        glDrawArrays(GL_TRIANGLES, 0, ng * 12);
    }
    if (night > .02f) {
        s_glow(&cam, beacon, 3.2f, C4(1.f, .95f, .75f, .9f * night));
        s_glow(&cam, vadd(bp, vadd(vmul(bh, 2.62f), V3(0, 1.36f, 0))), 1.6f, C4(1.f, .75f, .35f, .8f * night));
        if (!s_outside(&cam, blp, 7.5f, tanh_, zfar))       /* the burner of the balloon */
            s_glow(&cam, vadd(blp, V3(0, -5.2f, 0)), 2.2f, C4(1.f, .60f, .20f, night * (.65f + .35f * sinf(tt * 23.f))));
        for (int r = 0; r < NR; r++)
            if (night > .6f && ra[r] > 1.1f && ra[r] < 1.7f)
                s_glow(&cam, rp[r], 7.f, C4(rc[r].r, rc[r].g, rc[r].b, .8f * (1.f - (ra[r] - 1.1f) / .6f)));
    }
    s_glow_end();
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_COLOR_MATERIAL);
    for (int k = 1; k < 8; k++) {
        glDisable(GL_LIGHT0 + k);
        glLightf(GL_LIGHT0 + k, GL_SPOT_CUTOFF, 180.f);
    }
}

static void voxel_fini(void)
{
    for (int i = 0; i < (N / CH) * (N / CH); i++)
        g_free(&chunk[i].g);
    for (int k = 0; k < 4; k++)
        g_free(&head[k]), g_free(&body[k]), g_free(&arm[k]), g_free(&leg[k]);
    g_free(&lampg), g_free(&pet[0]), g_free(&pet[1]), g_free(&pet[2]), g_free(&cloud), g_free(&tool), g_free(&sails), g_free(&boat), g_free(&bird), g_free(&wing);
    for (int k = 0; k < 4; k++)
        g_free(&dragon[k]);
    for (int k = 0; k < NZONE; k++)
        g_free(&zone[k].solid), g_free(&zone[k].flat);
    for (int k = 0; k < 12; k++)
        g_free(&wallp[k].solid), g_free(&wallp[k].flat);
    g_free(&dwing[0]), g_free(&dwing[1]), g_free(&balloon);
}

const struct gltest gltest_voxel = { "voxel", "islands of cubes by day and by night: faces with vertex colors, ambient occlusion and sun shadows in the colors, small parts in the close shots, lighting with up to 5 lights (a spot light), model matrices for figures, mill, boat, balloon and dragon, translucent water with foam and a wake, clouds, smoke and fire, polygon offset, additive glow, GL_LINES fire works, GL_FOG linear", 3, voxel_init, voxel_draw, voxel_fini };
