/* -----------------------------------------------------------------------------
 * File       : sgpu_perf.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Created    : 2026-12-23
 * Description: peak rates of the SGPU on the board: fill rate, triangles and
 *              lights. OpenGL ES 1.1 draws the load, the counters of the
 *              hardware (read only, UIO map 0) give the result.
 *
 *   sgpu_perf [-c core clock in MHz] [-t seconds for each step] [fill] [tri] [light]
 *
 *   fill   layers of the size of the screen, one more in each step. "complete" is the largest number of layers with
 *          FILL_ABORT, LINE_MISS and WALK_DROP = 0. "overload" is the rate of the fill unit with too many layers.
 *   tri    a grid of small triangles over the screen, one directional light. The number of triangles increases.
 *   light  a part of the same grid with 0 to 8 lights: clocks of the transform unit for each vertex and triangle.
 * Needs root. Stop the other programs that use the SGPU first.
 * -------------------------------------------------------------------------- */
#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "gl_util.h"
#include "sgpugl.h"
#include "sgpu_list.h"

#define R_FRAME_COUNT 0x01Cu
#define R_LINE_MISS   0x028u
#define R_FILL_ABORT  0x02Cu
#define R_FILL_OPAQUE 0x034u
#define R_FILL_BLEND  0x038u
#define R_WALK_DROP   0x064u
#define R_CAPS        0x078u

static volatile const uint32_t *regs;
static double core_hz = 150e6, step_s = 0.5;
static EGLDisplay dpy;
static EGLSurface surf;
static EGLint width, height;
static unsigned fill_w;

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}
static uint32_t rd(uint32_t a) { return regs[a / 4u]; }

static int map_registers(void)
{
    DIR *d = opendir("/sys/class/uio");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char p[300], name[64] = "";
        snprintf(p, sizeof p, "/sys/class/uio/%.200s/name", e->d_name);
        FILE *f = strncmp(e->d_name, "uio", 3) ? NULL : fopen(p, "r");
        if (!f)
            continue;
        if (!fgets(name, sizeof name, f))
            name[0] = 0;
        fclose(f);
        if (strncmp(name, "sgpu", 4))
            continue;
        snprintf(p, sizeof p, "/dev/%.200s", e->d_name);
        int fd = open(p, O_RDWR | O_SYNC);
        void *m = fd < 0 ? MAP_FAILED : mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
        if (fd >= 0)
            close(fd);
        closedir(d);
        if (m == MAP_FAILED)
            return -1;
        regs = (volatile const uint32_t *)m;
        return 0;
    }
    if (d)
        closedir(d);
    return -1;
}

/* the results of one step */
struct result {
    double fps, vfps, opaque, blend;          /* frames, video frames and fill words for each second */
    double abort, miss, drop;                 /* for each second */
    double cpu_ms;
    unsigned unsup, fallback, clipped, triangles;
};
typedef void (*draw_fn)(int arg);

/* a counter can be cleared by the driver: then its value is the difference */
static double diff(uint32_t *last, uint32_t reg)
{
    uint32_t v = rd(reg), d = v >= *last ? v - *last : v;
    *last = v;
    return d;
}

static struct result run(draw_fn draw, int arg)
{
    static const uint32_t cnt[6] = { R_FRAME_COUNT, R_FILL_OPAQUE, R_FILL_BLEND, R_FILL_ABORT, R_LINE_MISS, R_WALK_DROP };
    struct result r = { 0 };
    struct sgpu_frame_stats st;
    uint32_t last[6];
    double sum[6] = { 0 }, t0 = 0, t;
    unsigned n = 0;
    for (int f = 0;; f++) {
        draw(arg);
        if (!eglSwapBuffers(dpy, surf)) {
            fprintf(stderr, "eglSwapBuffers: error %x\n", eglGetError());
            exit(1);
        }
        t = now_s();
        if (f < 10) {                         /* the lists of the step before are still on the display */
            for (int i = 0; i < 6; i++)
                last[i] = rd(cnt[i]);
            t0 = t;
            continue;
        }
        sgpuGetFrameStats(&st);
        for (int i = 0; i < 6; i++)
            sum[i] += diff(&last[i], cnt[i]);
        r.cpu_ms += st.cpu_ms;
        n++;
        if (t - t0 >= step_s)
            break;
    }
    double s = t - t0;
    r.fps = n / s, r.vfps = sum[0] / s, r.opaque = sum[1] / s, r.blend = sum[2] / s;
    r.abort = sum[3] / s, r.miss = sum[4] / s, r.drop = sum[5] / s;
    r.cpu_ms /= n;
    r.unsup = st.unsupported, r.fallback = st.fallback, r.clipped = st.clipped, r.triangles = st.triangles;
    return r;
}
/* the clocks of the last job, after its end (XF_CLKS counts while a job runs) */
static double job_clocks(void)
{
    double t0 = now_s();
    while ((rd(SGPU_R_XF_CTRL) & SGPU_XF_CTRL_BUSY) && now_s() - t0 < .05)
        ;
    return rd(SGPU_R_XF_CLKS);
}

static struct result run(draw_fn draw, int arg);
static double run_clocks(draw_fn draw, int arg, struct result *r)
{
    double sum = 0;
    *r = run(draw, arg);
    for (int f = 0; f < 10; f++) {
        draw(arg);
        eglSwapBuffers(dpy, surf);
        sum += job_clocks();
    }
    return sum / 10;
}
static int complete(const struct result *r) { return r->abort == 0 && r->miss == 0 && r->drop == 0; }
static const char *note(const struct result *r) { return r->unsup || r->fallback ? "  (not all in hardware)" : ""; }

static void begin(void)
{
    glViewport(0, 0, width, height);
    glClearColor(.05f, .05f, .1f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof(-1, 1, -1, 1, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

/* ---- fill rate ---- */
enum { F_FLAT, F_DEPTH, F_GOURAUD, F_BLEND, F_ADD, F_KINDS };
static const char *const fill_name[F_KINDS] = {
    "opaque, one color", "opaque, depth test and write", "opaque, Gouraud, depth test and write",
    "blended (SRC_ALPHA, ONE_MINUS_SRC_ALPHA)", "blended (ONE, ONE)" };
static int fill_kind;

static void fill_draw(int layers)
{
    static const GLfloat pos[8] = { -1, -1, 1, -1, -1, 1, 1, 1 };
    static const GLfloat col[16] = { 1, .2f, .1f, 1, .2f, 1, .2f, 1, .2f, .2f, 1, 1, 1, 1, .3f, 1 };
    int depth = fill_kind == F_DEPTH || fill_kind == F_GOURAUD, blend = fill_kind >= F_BLEND;
    begin();
    (depth ? glEnable : glDisable)(GL_DEPTH_TEST);
    (blend ? glEnable : glDisable)(GL_BLEND);
    if (fill_kind == F_ADD)
        glBlendFunc(GL_ONE, GL_ONE);
    else
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glShadeModel(fill_kind == F_GOURAUD ? GL_SMOOTH : GL_FLAT);
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, pos);
    if (fill_kind == F_GOURAUD) {
        glEnableClientState(GL_COLOR_ARRAY);
        glColorPointer(4, GL_FLOAT, 0, col);
    }
    for (int i = 0; i < layers; i++) {        /* back to front: each layer is visible */
        float c = (float)(i % 8) / 8.f;
        if (fill_kind == F_ADD)
            glColor4f(.02f, .02f * c, .03f, 1);
        else
            glColor4f(c, 1.f - c, .5f, .5f);
        glPushMatrix();
        glTranslatef(0, 0, -.9f + 1.8f * (float)i / (float)layers);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glPopMatrix();
    }
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
}

static void fill_test(void)
{
    double mpix = 1e-6 * (double)width * (double)height;
    printf("\nFill rate (layers of %d x %d pixels)\n", width, height);
    for (fill_kind = 0; fill_kind < F_KINDS; fill_kind++) {
        int n, good = 0;
        struct result r = { 0 }, g = { 0 };
        for (n = 1; n <= 16; n++) {
            r = run(fill_draw, n);
            if (!complete(&r))
                break;
            good = n, g = r;
        }
        r = run(fill_draw, 24);               /* overload: the fill unit always has work */
        printf("  %-42s complete: %2d layers = %6.0f Mpixel/s at %.1f Hz   overload: %6.0f opaque, %6.0f blended Mpixel/s%s\n", fill_name[fill_kind], good,
               good * mpix * g.vfps, g.vfps, 1e-6 * r.opaque * fill_w, 1e-6 * r.blend * fill_w, note(&r));
        fflush(stdout);
    }
}

/* ---- triangles and lights: tiles of 32 x 16 cells (1,024 triangles, 561 vertices) over the screen ---- */
#define TILE_X 32
#define TILE_Y 16
static struct gbuf tile;
static int tiles_n, lights_n, positional, specular, smooth = 1;

static void tile_fn(float u, float v, v3 *p, v3 *n, void *arg)
{
    (void)arg;
    *p = V3(u, v, 0);
    *n = vunit(V3(.5f * sinf(6.f * u), .5f * sinf(5.f * v), 1));
}

static void grid_draw(int arg)
{
    int nx = 1;
    (void)arg;
    while (nx * nx < tiles_n)
        nx++;
    int ny = (tiles_n + nx - 1) / nx;
    begin();
    glMatrixMode(GL_PROJECTION);          /* the modelview has no scale: the light needs a uniform one */
    glLoadIdentity();
    glOrthof(-.02f * (float)nx, 1.02f * (float)nx, -.02f * (float)ny, 1.02f * (float)ny, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glEnable(GL_DEPTH_TEST);
    glShadeModel(smooth ? GL_SMOOTH : GL_FLAT);
    for (int i = 0; i < lights_n; i++) {
        GLenum l = GL_LIGHT0 + (GLenum)i;
        float a = (float)i * .8f;
        GLfloat pos[4] = { nx * (.5f + .4f * cosf(a)), ny * (.5f + .4f * sinf(a)), 1.f, 1.f };
        if (!positional)
            pos[0] = cosf(a), pos[1] = sinf(a), pos[3] = 0;
        GLfloat dif[4] = { .3f + .1f * (float)(i % 3), .4f, .5f, 1 };
        glLightfv(l, GL_POSITION, pos);
        glLightfv(l, GL_DIFFUSE, dif);
        glLightfv(l, GL_SPECULAR, dif);
        glLightf(l, GL_LINEAR_ATTENUATION, positional ? .3f : 0.f);
        glEnable(l);
    }
    const GLfloat spec[4] = { specular ? .5f : 0, specular ? .5f : 0, specular ? .5f : 0, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 20.f);
    if (lights_n)
        glEnable(GL_LIGHTING);
    glColor4f(.4f, .7f, .9f, 1);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    for (int i = 0; i < tiles_n; i++) {
        glPushMatrix();
        glTranslatef((float)(i % nx), (float)(i / nx), 0);
        g_draw(&tile);
        glPopMatrix();
    }
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    for (int i = 0; i < lights_n; i++)
        glDisable(GL_LIGHT0 + (GLenum)i);
    glDisable(GL_LIGHTING);
    glDisable(GL_DEPTH_TEST);
}

static void tri_test(void)
{
    static const struct { const char *name; int smooth, lights; } k[3] = {
        { "flat, no light", 0, 0 }, { "flat, 1 directional light", 0, 1 }, { "Gouraud, 1 directional light", 1, 1 } };
    printf("\nTriangles (depth test, all visible, %d vertices for %d triangles)\n", (TILE_X + 1) * (TILE_Y + 1), 2 * TILE_X * TILE_Y);
    positional = 0;
    for (int i = 0; i < 3; i++) {
        struct result r, g = { 0 }, over = { 0 };
        int good = 0, bad = 512;
        smooth = k[i].smooth, lights_n = k[i].lights;
        while (bad - good > 4) {
            tiles_n = (good + bad) / 2;
            r = run(grid_draw, 0);
            if (complete(&r) && r.fps > r.vfps * .985)
                good = tiles_n, g = r;
            else
                bad = tiles_n, over = r;
        }
        r = over;
        printf("  %-30s complete at %.1f fps: %7d triangles = %5.2f M/s, %4.1f pixels each, CPU %.1f ms   next step: %u at %.1f fps, "
               "FILL_ABORT %.0f/s, LINE_MISS %.0f/s, DROP %.0f/s%s\n", k[i].name, g.fps, good * 2 * TILE_X * TILE_Y,
               1e-6 * g.fps * g.triangles, good ? .92 * width * height / (good * 2. * TILE_X * TILE_Y) : 0, g.cpu_ms, r.triangles, r.fps,
               r.abort, r.miss, r.drop, note(&r));
        fflush(stdout);
    }
}

static void light_test(void)
{
    double nv = (TILE_X + 1) * (TILE_Y + 1);
    printf("\nLights (transform unit alone, core clock %.0f MHz, Gouraud)\n", 1e-6 * core_hz);
    static const char *const name[4] = { "directional", "positional", "directional, specular", "positional, specular" };
    smooth = 1, tiles_n = 32;
    for (int kind = 0; kind < 4; kind++)
        for (lights_n = kind > 0; lights_n <= 8; lights_n++) {
            positional = kind & 1, specular = kind >> 1;
            struct result r;
            double clks = run_clocks(grid_draw, 0, &r), v = nv * tiles_n, t = r.triangles;
            printf("  %d %-22s %5.1f clocks/vertex  %5.2f M vertices/s  %5.2f M triangles/s  %6.0f vertices in 1/60 s%s\n", lights_n,
                   lights_n == 0 ? "lights" : name[kind], clks / v, 1e-6 * core_hz * v / clks,
                   1e-6 * core_hz * t / clks, core_hz / 60. * v / clks, note(&r));
            fflush(stdout);
        }
}

int main(int argc, char *argv[])
{
    int opt;
    while ((opt = getopt(argc, argv, "c:t:")) != -1) {
        if (opt == 'c')
            core_hz = 1e6 * atof(optarg);
        else if (opt == 't')
            step_s = atof(optarg);
        else {
            fprintf(stderr, "usage: %s [-c core clock in MHz] [-t seconds for each step] [fill] [tri] [light]\n", argv[0]);
            return 1;
        }
    }
    const EGLint attr[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_RENDERABLE_TYPE,
                            EGL_OPENGL_ES_BIT, EGL_NONE };
    EGLConfig cfg;
    EGLint n = 0;
    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL) || !eglChooseConfig(dpy, attr, &cfg, 1, &n) || n < 1) {
        fprintf(stderr, "EGL: no display or configuration (error %x)\n", eglGetError());
        return 1;
    }
    eglBindAPI(EGL_OPENGL_ES_API);
    surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)0, NULL);
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "EGL: no surface or context (error %x)\n", eglGetError());
        return 1;
    }
    if (map_registers()) {
        fprintf(stderr, "no UIO device sgpu (root?)\n");
        return 1;
    }
    eglQuerySurface(dpy, surf, EGL_WIDTH, &width);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &height);
    fill_w = sgpu_caps_fill_w(rd(R_CAPS));
    printf("%s, %d x %d, core clock %.0f MHz\n", glGetString(GL_RENDERER), width, height, 1e-6 * core_hz);
    glDisable(GL_DITHER);
    struct mesh m = { 0 };
    m_surface(&m, TILE_X, TILE_Y, tile_fn, NULL, 0);
    tile = g_upload(&m);
    m_free(&m);
    int all = optind >= argc;
    for (int i = optind; i < argc || all; i++) {
        if (all || !strcmp(argv[i], "fill"))
            fill_test();
        if (all || !strcmp(argv[i], "tri"))
            tri_test();
        if (all || !strcmp(argv[i], "light"))
            light_test();
        if (all)
            break;
    }
    g_free(&tile);
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    return 0;
}
