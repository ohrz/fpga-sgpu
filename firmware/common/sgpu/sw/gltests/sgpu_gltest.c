/* sgpu_gltest: runs one pure OpenGL ES 1.1 test scene (sw/gltests) with EGL.
 *
 *   sgpu_gltest [-m scene] [-l level] [-t seconds] [-n frames] [-f] [-p frame] [-s seconds] [-w seconds] [-i] [-q] [-L]
 *     -f  fixed animation (frame n at n / 60 s)   -i  FPGA HUD   -q  quiet   -L  list the scenes
 *     -p  hold the animation at this frame (each frame is drawn at frame / 60 s; for a still image on the HDMI output)
 *     -s  start the animation at this time in seconds (to show or record a part of a scene)
 *     -w  hold the first frame for this time in seconds, then run (a recording can cut the start of the program off)
 * Environment: GLTEST_OUT (printf pattern with %d for a PPM file) and GLTEST_FRAMES (list of frame numbers, for
 * example 0,60) write images with glReadPixels. The program builds against sgpuGL (default) and against the system
 * OpenGL ES 1.1, e.g. Mesa (-DSGPU_SYSTEM_GLES, build.sh host mesa). Only this file knows about the SGPU: the HUD and
 * the statistics. The scenes call OpenGL only. */
#define _POSIX_C_SOURCE 200809L
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gltests.h"
#ifndef SGPU_SYSTEM_GLES
#include "sgpugl.h"
#include "sgpu_scene_gl.h"
#endif

static const struct gltest *const scenes[] = { &gltest_forest, &gltest_lights, &gltest_blend, &gltest_features, &gltest_torus,
                                               &gltest_space, &gltest_crystal, &gltest_clock, &gltest_race,
                                               &gltest_voxel };
static volatile sig_atomic_t stop;
static void on_signal(int s) { (void)s; stop = 1; }

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}
static double process_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

static int wanted_frame(long fn)
{
    const char *l = getenv("GLTEST_FRAMES");
    if (!l)
        return 0;
    for (const char *p = l; *p;) {
        char *e;
        long v = strtol(p, &e, 10);
        if (e == p)
            break;
        if (v == fn)
            return 1;
        p = *e ? e + 1 : e;
    }
    return 0;
}

static void write_frame(long fn, int w, int h)
{
    const char *pat = getenv("GLTEST_OUT");
    char name[512];
    snprintf(name, sizeof name, pat, (int)fn);
    unsigned char *px = (unsigned char *)malloc((size_t)w * h * 4);
    FILE *f = fopen(name, "wb");
    if (!px || !f) {
        fprintf(stderr, "cannot write %s\n", name);
        free(px);
        if (f)
            fclose(f);
        return;
    }
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--)
        for (int x = 0; x < w; x++)
            fwrite(px + 4 * ((size_t)y * (size_t)w + (size_t)x), 1, 3, f);
    fclose(f);
    free(px);
}

int main(int argc, char *argv[])
{
    const char *name = "forest";
    int level = 2, fixed = 0, hud = 0, quiet = 0, opt;
    long hold = -1;
    double start = 0.0, lead = 0.0;
    double seconds = 10.0;
    long frames = -1;
    while ((opt = getopt(argc, argv, "m:l:t:n:fp:s:w:iqL")) != -1) {
        switch (opt) {
        case 'm': name = optarg; break;
        case 'l': level = atoi(optarg); break;
        case 't': seconds = atof(optarg); break;
        case 'n': frames = atol(optarg); break;
        case 'f': fixed = 1; break;
        case 'p': hold = atol(optarg); break;
        case 's': start = atof(optarg); break;
        case 'w': lead = atof(optarg); break;
        case 'i': hud = 1; break;
        case 'q': quiet = 1; break;
        case 'L':
            for (unsigned i = 0; i < sizeof scenes / sizeof *scenes; i++)
                printf("%-9s levels %d: %s\n", scenes[i]->name, scenes[i]->levels, scenes[i]->info);
            return 0;
        default:
            fprintf(stderr, "usage: %s [-m scene] [-l level] [-t seconds] [-n frames] [-f] [-p frame] [-i] [-q] [-L]\n", argv[0]);
            return 1;
        }
    }
    const struct gltest *test = NULL;
    for (unsigned i = 0; i < sizeof scenes / sizeof *scenes; i++)
        if (!strcmp(scenes[i]->name, name))
            test = scenes[i];
    if (!test || level < 1 || level > test->levels) {
        fprintf(stderr, "unknown scene or level: %s %d (-L lists the scenes)\n", name, level);
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    /* like an application: ask for a depth and a stencil buffer, take what the implementation offers */
    EGLDisplay dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major, minor, n = 0;
    EGLConfig cfg;
    if (!eglInitialize(dpy, &major, &minor)) {
        fprintf(stderr, "EGL: no display (error %x)\n", eglGetError());
        return 1;
    }
    for (int tries = 0; tries < 3 && n < 1; tries++) {
        const EGLint attr[] = { EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 16,
                                EGL_STENCIL_SIZE, tries == 0 ? 8 : 0,
#ifdef SGPU_SYSTEM_GLES
                                EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
#endif
                                EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT, EGL_NONE };
        const EGLint attr_small[] = { EGL_RED_SIZE, 1, EGL_GREEN_SIZE, 1, EGL_BLUE_SIZE, 1, EGL_DEPTH_SIZE, 1,
#ifdef SGPU_SYSTEM_GLES
                                      EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
#endif
                                      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES_BIT, EGL_NONE };
        if (!eglChooseConfig(dpy, tries < 2 ? attr : attr_small, &cfg, 1, &n))
            n = 0;
        if (n < 1 && tries == 0)
            fprintf(stderr, "EGL: no configuration with a stencil buffer, trying without\n");
    }
    if (n < 1) {
        fprintf(stderr, "EGL: no configuration (error %x)\n", eglGetError());
        return 1;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API))
        return 1;
    const EGLint context_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 1, EGL_NONE };
#ifdef SGPU_SYSTEM_GLES
    EGLint width = 1280, height = 720;
    const char *size = getenv("SGPU_REF_SIZE");
    if (size && (sscanf(size, "%dx%d", &width, &height) != 2 || width < 16 || height < 16))
        return 1;
    const EGLint surface_attr[] = { EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, surface_attr);
#else
    EGLSurface surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)0, NULL);
#endif
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, context_attr);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "EGL: no surface or context (error %x)\n", eglGetError());
        return 1;
    }
    EGLint w, h;
    eglQuerySurface(dpy, surf, EGL_WIDTH, &w);
    eglQuerySurface(dpy, surf, EGL_HEIGHT, &h);
    GLint depth_bits = 0, stencil_bits = 0;
    glGetIntegerv(GL_DEPTH_BITS, &depth_bits);
    glGetIntegerv(GL_STENCIL_BITS, &stencil_bits);
    glDisable(GL_DITHER);   /* on by default in OpenGL ES 1.1; off for comparable images */
    printf("%s L%d: %s | %s | %dx%d | depth %d bits, stencil %d bits\n", name, level, glGetString(GL_RENDERER),
           glGetString(GL_VERSION), w, h, depth_bits, stencil_bits);
    int failed = test->init(level) != 0;
    if (failed)
        fprintf(stderr, "%s: init failed\n", name);

#ifndef SGPU_SYSTEM_GLES
    struct sgpu_frame_stats st = { 0 };
    int hw_hud = hud && w >= (int)SGPU_HUD_WIDTH && h >= (int)SGPU_HUD_HEIGHT && sgpuHasHardwareHud();
    if (hud)
        printf("HUD: %s\n", hw_hud ? "FPGA video plane" : "not available (no FPGA HUD)");
    double cpu = 0, hud_update = 0;
    unsigned long long tri_sum = 0, ign_max = 0, uns_max = 0, fb_sum = 0, abort_sum = 0;
#endif
    double t0 = now_s(), ts = t0, last_fps = 0, last_cpu_ms = 0, cpu_mark = process_s();
    unsigned long fn = 0, fs = 0;
    while (!failed && !stop && (frames < 0 || fn < (unsigned long)frames) && (seconds <= 0 || now_s() - t0 < seconds)) {
        double run = fixed ? (double)fn / 60.0 : now_s() - t0;
        double t = hold >= 0 ? (double)hold / 60.0 : start + (run > lead ? run - lead : 0.0);
        test->draw(t, w, h);
        if (getenv("GLTEST_OUT") && wanted_frame((long)fn))
            write_frame((long)fn, w, h);
        if (!eglSwapBuffers(dpy, surf)) {
            fprintf(stderr, "%s: frame %lu failed (EGL %#x)\n", name, fn, eglGetError());
            failed = 1;
            break;
        }
#ifndef SGPU_SYSTEM_GLES
        sgpuGetFrameStats(&st);
        cpu += st.cpu_ms;
        tri_sum += st.triangles, fb_sum += st.fallback;
        if (st.ignored > ign_max)
            ign_max = st.ignored;
        if (st.unsupported > uns_max)
            uns_max = st.unsupported;
#endif
        fn++, fs++;
        double now = now_s();
        int report = now - ts >= 1.0 || (frames >= 0 && fn == (unsigned long)frames);
        if (fn == 1 || report) {
            double used = process_s();
            last_fps = (double)fs / (now - ts);
            last_cpu_ms = 1e3 * (used - cpu_mark) / (double)fs;
            if (report)
                cpu_mark = used;
        }
#ifndef SGPU_SYSTEM_GLES
        if (hw_hud && now >= hud_update) {
            char l0[48], l1[48], l2[48], l3[48];
            const char *lines[] = { l0, l1, l2, l3 };
            snprintf(l0, sizeof l0, "%s L%d  IGN %u UNS %u", name, level, st.ignored, st.unsupported);
            snprintf(l1, sizeof l1, "%.1f FPS  CPU %.1f MS", last_fps, last_cpu_ms);
            snprintf(l2, sizeof l2, "TRI %u FILL %u ACT %u", st.triangles, st.fill_max_clocks, st.walk_active_max);
            snprintf(l3, sizeof l3, "MISS %u  ABORT %u  DROP %u", st.line_miss, st.fill_abort, st.walk_drop);
            uint32_t mask[SGPU_HUD_WORDS];
            scene_hud_mask(mask, SGPU_HUD_WIDTH, SGPU_HUD_HEIGHT, lines, 4);
            if (sgpuSetHudMask((unsigned)w - SGPU_HUD_WIDTH, 0, mask) == 0)
                hud_update = now + 1.0;
        }
        abort_sum += report ? st.fill_abort : 0;
#endif
        if (!report)
            continue;
        if (!quiet) {
#ifdef SGPU_SYSTEM_GLES
            printf("%5.1f s  fps %5.1f  frame %.2f ms\n", now - t0, last_fps, 1e3 * (now - ts) / (double)fs);
#else
            printf("%5.1f s  fps %5.1f  CPU %.2f ms  draws %u  tri %u  culled %u  clipped %u  entries %u  units %u  "
                   "fallback %u  ignored %u  unsup %u  LINE_MISS %u  FILL_ABORT %u  DROP %u  ACTIVE_MAX %u/%u  "
                   "FILL_MAX %u  CRC %08x  SORT_DROP %u\n", now - t0, last_fps, cpu / (double)fs, st.draws, st.triangles, st.culled,
                   st.clipped, st.entries, st.units, st.fallback, st.ignored, st.unsupported, st.line_miss,
                   st.fill_abort, st.walk_drop, st.walk_active_max, st.max_active, st.fill_max_clocks, st.crc_out, st.sort_drop);
#endif
            fflush(stdout);
        }
        ts = now, fs = 0;
#ifndef SGPU_SYSTEM_GLES
        cpu = 0;
#endif
    }
    GLenum e = glGetError();
    if (e != GL_NO_ERROR)
        fprintf(stderr, "%s: GL error %x\n", name, e);
    test->fini();
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
#ifndef SGPU_SYSTEM_GLES
    printf("%s L%d: %lu frames in %.1f s, triangles %llu per frame, most ignored %llu, most unsupported %llu, fallbacks %llu per frame\n",
           name, level, fn, now_s() - t0, fn ? tri_sum / fn : 0, ign_max, uns_max, fn ? fb_sum / fn : 0);
    (void)abort_sum;
#else
    printf("%s L%d: %lu frames in %.1f s\n", name, level, fn, now_s() - t0);
#endif
    return failed || e != GL_NO_ERROR;
}
