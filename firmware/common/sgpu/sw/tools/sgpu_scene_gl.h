/* GLES 1.1 submission for the procedural benchmark scenes. Coordinates
 * have their origin at the top left. The scene owns the painter order. */
#ifndef SGPU_SCENE_GL_H
#define SGPU_SCENE_GL_H

#include <stdint.h>

struct scene_vertex {
    float x, y;
    uint8_t rgba[4];
};

struct scene_batch {
    struct scene_vertex vertices[2046];
    unsigned count;
    float scale_x, scale_y;
};

void scene_begin(struct scene_batch *batch, unsigned width, unsigned height);
void scene_end(struct scene_batch *batch);
void scene_triangle(struct scene_batch *batch, const int32_t points[3][2], uint32_t argb);
void scene_rectangle(struct scene_batch *batch, int x0, int y0, int x1, int y1, uint32_t argb);
void scene_polygon(struct scene_batch *batch, const int32_t (*points)[2], unsigned count, uint32_t argb);
/* Draw after a benchmark scene with its vertex and color arrays disabled. */
void scene_hud(unsigned width, unsigned height, const char *const *lines, unsigned count);
void scene_hud_mask(uint32_t *mask, unsigned width, unsigned height, const char *const *lines, unsigned count);

#endif
