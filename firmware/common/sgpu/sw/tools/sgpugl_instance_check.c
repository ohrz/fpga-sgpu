#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sgpugl.h"

#define W 128
#define H 128
static EGLDisplay display;
static EGLSurface surface;
static EGLContext context;
static unsigned char image_a[W * H * 4], image_b[W * H * 4];
static unsigned checks, failures;

#define CHECK(c, msg) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)

static void reset(void)
{
    if (context != EGL_NO_CONTEXT) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(display, context);
    }
    EGLConfig cfg;
    EGLint n;
    static const EGLint attr[] = { EGL_ALPHA_SIZE, 0, EGL_NONE };
    eglChooseConfig(display, attr, &cfg, 1, &n);
    context = eglCreateContext(display, cfg, EGL_NO_CONTEXT, NULL);
    eglMakeCurrent(display, surface, surface, context);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthox(-65536, 65536, -65536, 65536, -65536, 65536);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColorx(0, 0, 0, 65536);
    glClear(GL_COLOR_BUFFER_BIT);
}

int main(void)
{
    setenv("SGPU_BACKEND", "ref", 1);
    setenv("SGPU_REF_OUT", "", 1);
    setenv("SGPU_REF_SIZE", "128x128", 1);
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display, NULL, NULL))
        return 2;
    EGLint n;
    EGLConfig config;
    static const EGLint attr[] = { EGL_ALPHA_SIZE, 0, EGL_NONE };
    if (!eglChooseConfig(display, attr, &config, 1, &n) || n < 1)
        return 2;
    surface = eglCreateWindowSurface(display, config, (EGLNativeWindowType)0, NULL);
    context = EGL_NO_CONTEXT;
    reset();

    static const GLfixed vertices[] = {
        -12000, -12000, 0, 12000, -12000, 0, 0, 12000, 0
    };
    static const GLubyte indices[] = { 0, 1, 2 };
    static const GLfixed rel[][16] = {
        {65536,0,0,0, 0,65536,0,0, 0,0,65536,0, -30000,-20000,0,65536},
        {65536,0,0,0, 0,65536,0,0, 0,0,65536,0,  30000,-20000,0,65536},
        {65536,0,0,0, 0,65536,0,0, 0,0,65536,0, 0,25000,0,65536}
    };
    const GLfixed base[16] = {65536,0,0,0, 0,65536,0,0, 0,0,65536,0,
                               5000,0,0,65536};
    GLuint vb;
    glGenBuffers(1, &vb);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof vertices, vertices, GL_STATIC_DRAW);
    glVertexPointer(3, GL_FIXED, 0, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glColor4x(65536, 0, 0, 65536);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixx(base);
    sgpuDrawElementsInstancedxSGPU(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, indices, 3, &rel[0][0]);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, image_a);
    unsigned nonempty = 0;
    for (size_t i = 0; i < sizeof image_a; i += 4)
        nonempty |= image_a[i] | image_a[i + 1] | image_a[i + 2];
    CHECK(nonempty != 0, "instanced result is empty");
    GLfixed state[16];
    glGetFixedv(GL_MODELVIEW_MATRIX, state);
    CHECK(memcmp(state, base, sizeof base) == 0, "modelview matrix was not restored");

    reset();
    /* Buffer names are context-local; reset() created a new context. */
    glGenBuffers(1, &vb);
    glBindBuffer(GL_ARRAY_BUFFER, vb);
    glBufferData(GL_ARRAY_BUFFER, sizeof vertices, vertices, GL_STATIC_DRAW);
    glVertexPointer(3, GL_FIXED, 0, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glColor4x(65536, 0, 0, 65536);
    for (unsigned i = 0; i < 3; i++) {
        GLfixed m[16];
        memcpy(m, rel[i], sizeof m);
        glLoadMatrixx(base);
        glMultMatrixx(m);
        glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, indices);
    }
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, image_b);
    CHECK(memcmp(image_a, image_b, sizeof image_a) == 0, "image differs from repeated draws");

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    sgpuDrawElementsInstancedxSGPU(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, NULL, 1, rel[0]);
    CHECK(glGetError() == GL_INVALID_VALUE, "null client indices accepted");
    sgpuDrawElementsInstancedxSGPU(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, indices, 1, NULL);
    CHECK(glGetError() == GL_INVALID_VALUE, "null matrix array accepted");
    sgpuDrawElementsInstancedxSGPU(GL_TRIANGLES, 3, 0xDEAD, indices, 1, rel[0]);
    CHECK(glGetError() == GL_INVALID_ENUM, "invalid index type accepted");
    eglTerminate(display);
    printf("%s (%u checks, %u failures)\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures != 0;
}
