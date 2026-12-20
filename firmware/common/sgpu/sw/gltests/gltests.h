/* Pure OpenGL ES 1.1 test scenes (sw/gltests).
 *
 * Rule: a scene file includes only <GLES/gl.h>, gltests.h, gl_util.h and the C library. No SGPU header, no
 * assumption about the hardware (no painter's order instead of the depth test, no split of draw calls to a vertex
 * limit, no pre-baked fog). The same file runs against Mesa (build.sh host mesa) and against sgpuGL. */
#ifndef GLTESTS_H
#define GLTESTS_H

struct gltest {
    const char *name;
    const char *info;                       /* the OpenGL features that the scene uses */
    int levels;                             /* detail levels 1 .. levels (the triangle count grows) */
    int (*init)(int level);                 /* with a current context; 0: ok */
    void (*draw)(double seconds, int width, int height);
    void (*fini)(void);
};

extern const struct gltest gltest_forest, gltest_lights, gltest_blend, gltest_features, gltest_torus;
/* the show scenes (gl_show.h): each one a picture that uses as much of the pipeline as the frame time permits */
extern const struct gltest gltest_space, gltest_crystal, gltest_clock,
    gltest_race, gltest_voxel;

#endif
