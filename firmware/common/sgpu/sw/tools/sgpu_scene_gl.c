#include "sgpu_scene_gl.h"

#include <GLES/gl.h>
#include <string.h>

static void screen_batch(struct scene_batch *batch, unsigned width, unsigned height)
{
    batch->count = 0;
    /* Convert from 28.4 pixels to normalized coordinates here. The fixed
     * point sgpuGL matrix would otherwise round 2/width before the transform. */
    batch->scale_x = 1.0f / (8.0f * width);
    batch->scale_y = 1.0f / (8.0f * height);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glShadeModel(GL_FLAT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
}

void scene_begin(struct scene_batch *batch, unsigned width, unsigned height)
{
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glViewport(0, 0, (GLsizei)width, (GLsizei)height);
    screen_batch(batch, width, height);
}

static void flush(struct scene_batch *batch)
{
    if (!batch->count)
        return;
    const struct scene_vertex *v = batch->vertices;
    glVertexPointer(2, GL_FLOAT, sizeof(*v), &v->x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(*v), v->rgba);
    glDrawArrays(GL_TRIANGLES, 0, (GLsizei)batch->count);
    batch->count = 0;
}

void scene_end(struct scene_batch *batch)
{
    flush(batch);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

static void triangle(struct scene_batch *batch, const int32_t a[2], const int32_t b[2],
                     const int32_t c[2], uint32_t argb)
{
    unsigned alpha = argb >> 24;
    if (!alpha)
        return;
    if (batch->count == sizeof(batch->vertices) / sizeof(*batch->vertices))
        flush(batch);
    struct scene_vertex vertex = { .rgba = {
        (uint8_t)((((argb >> 16) & 255) * 255 + alpha / 2) / alpha),
        (uint8_t)((((argb >> 8) & 255) * 255 + alpha / 2) / alpha),
        (uint8_t)(((argb & 255) * 255 + alpha / 2) / alpha),
        (uint8_t)alpha,
    } };
    const int32_t *p[] = { a, b, c };
    for (unsigned k = 0; k < 3; k++) {
        vertex.x = p[k][0] * batch->scale_x - 1.0f;
        vertex.y = 1.0f - p[k][1] * batch->scale_y;
        batch->vertices[batch->count++] = vertex;
    }
}

void scene_triangle(struct scene_batch *batch, const int32_t points[3][2], uint32_t argb)
{
    triangle(batch, points[0], points[1], points[2], argb);
}

void scene_rectangle(struct scene_batch *batch, int x0, int y0, int x1, int y1, uint32_t argb)
{
    const int32_t p[4][2] = { {16 * x0, 16 * y0}, {16 * x1, 16 * y0},
                             {16 * x1, 16 * y1}, {16 * x0, 16 * y1} };
    triangle(batch, p[0], p[1], p[2], argb);
    triangle(batch, p[0], p[2], p[3], argb);
}

static int64_t cross(const int32_t a[2], const int32_t b[2], const int32_t c[2])
{
    return ((int64_t)b[0] - a[0]) * ((int64_t)c[1] - a[1]) -
           ((int64_t)b[1] - a[1]) * ((int64_t)c[0] - a[0]);
}

void scene_polygon(struct scene_batch *batch, const int32_t (*points)[2], unsigned count, uint32_t argb)
{
    if (count < 3 || count > 64)
        return;
    if (count == 3) {
        scene_triangle(batch, points, argb);
        return;
    }
    /* Ear clipping for simple contours, including the two halves of a ring.
     * Do not submit a partial contour if quantization makes it invalid. */
    unsigned ring[64], ears[62][3], n = count, num_ears = 0;
    int64_t area = 0;
    for (unsigned i = 0; i < count; i++) {
        ring[i] = i;
        area += cross(points[0], points[i], points[(i + 1) % count]);
    }
    if (!area)
        return;
    int direction = area > 0 ? 1 : -1;
    while (n > 2) {
        unsigned i;
        for (i = 0; i < n; i++) {
            unsigned a = ring[(i + n - 1) % n], b = ring[i], c = ring[(i + 1) % n];
            int64_t turn = direction * cross(points[a], points[b], points[c]);
            if (turn < 0)
                continue;
            if (turn) {
                unsigned j;
                for (j = 0; j < n; j++) {
                    unsigned p = ring[j];
                    if (p != a && p != b && p != c &&
                        direction * cross(points[a], points[b], points[p]) >= 0 &&
                        direction * cross(points[b], points[c], points[p]) >= 0 &&
                        direction * cross(points[c], points[a], points[p]) >= 0)
                        break;
                }
                if (j != n)
                    continue;
                ears[num_ears][0] = a;
                ears[num_ears][1] = b;
                ears[num_ears++][2] = c;
            }
            for (unsigned j = i + 1; j < n; j++)
                ring[j - 1] = ring[j];
            n--;
            break;
        }
        if (i == n)
            return;
    }
    for (unsigned i = 0; i < num_ears; i++)
        triangle(batch, points[ears[i][0]], points[ears[i][1]], points[ears[i][2]], argb);
}

/* The benchmark's fixed 5x7 lettering. Each set run becomes two solid
 * triangles. There are no glyph images or texture calls. */
static const char glyph_chars[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ.:-/";
static const uint8_t glyphs[][7] = {
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
    {31,2,4,2,1,17,14}, {2,6,10,18,31,2,2}, {31,16,30,1,1,17,14},
    {6,8,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
    {14,17,17,15,1,2,12},
    {14,17,17,17,31,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14},
    {28,18,17,17,17,18,28}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
    {7,2,2,2,2,18,12}, {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4}, {17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4}, {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
    {0,0,0,0,0,12,12}, {0,12,12,0,12,12,0}, {0,0,0,31,0,0,0}, {0,1,2,4,8,16,0},
};

struct hud_target {
    struct scene_batch *batch;
    uint32_t *mask;
    unsigned stride;
};

static void hud_rect(const struct hud_target *target, int x0, int y0, int x1, int y1, unsigned code)
{
    if (target->batch) {
        scene_rectangle(target->batch, x0, y0, x1, y1, code == 1 ? 0xc0000000u : 0xffffffffu);
        return;
    }
    for (int y = y0; y < y1; y++) {
        uint32_t *row = target->mask + y * target->stride;
        for (int x = x0; x < x1; x++) {
            unsigned shift = 2 * (x % 16);
            row[x / 16] = (row[x / 16] & ~(UINT32_C(3) << shift)) | (uint32_t)code << shift;
        }
    }
}

static void hud_text(const struct hud_target *target, const char *text, int x, int y, int scale, size_t columns)
{
    for (size_t i = 0; i < columns && text[i]; i++, x += 6 * scale) {
        char ch = text[i];
        if (ch >= 'a' && ch <= 'z')
            ch -= 'a' - 'A';
        const char *glyph = strchr(glyph_chars, ch);
        if (!glyph)
            continue;
        const uint8_t *rows = glyphs[glyph - glyph_chars];
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5;) {
                if (!(rows[row] & (16u >> col))) {
                    col++;
                    continue;
                }
                int first = col++;
                while (col < 5 && (rows[row] & (16u >> col)))
                    col++;
                hud_rect(target, x + first * scale, y + row * scale,
                         x + col * scale, y + (row + 1) * scale, 2);
            }
        }
    }
}

static void hud_panel(const struct hud_target *target, unsigned width, unsigned height, int scale,
                      const char *const *lines, unsigned count)
{
    const unsigned margin = 4;
    if (!count || width < 24 || height < 24)
        return;
    size_t max_cols = (width - 4 * margin) / (6 * scale), columns = 0;
    unsigned max_rows = (height - 3 * margin + 2 * scale) / (9 * scale);
    if (count > max_rows)
        count = max_rows;
    for (unsigned i = 0; i < count; i++) {
        size_t length = strlen(lines[i]);
        if (length > columns)
            columns = length;
    }
    if (columns > max_cols)
        columns = max_cols;
    if (!columns || !count)
        return;
    const int right = (int)width - margin;
    const int left = right - (int)columns * 6 * scale - 2 * margin;
    hud_rect(target, left, margin, right, 3 * margin + (int)count * 9 * scale - 2 * scale, 1);
    for (unsigned i = 0; i < count; i++)
        hud_text(target, lines[i], left + margin, 2 * margin + (int)i * 9 * scale, scale, columns);
}

void scene_hud_mask(uint32_t *mask, unsigned width, unsigned height, const char *const *lines, unsigned count)
{
    unsigned stride = width / 16;
    memset(mask, 0, stride * height * sizeof(*mask));
    const struct hud_target target = { .mask = mask, .stride = stride };
    hud_panel(&target, stride * 16, height, 2, lines, count);
}

void scene_hud(unsigned width, unsigned height, const char *const *lines, unsigned count)
{
    GLint matrix, shade, src, dst, vbo;
    glGetIntegerv(GL_MATRIX_MODE, &matrix);
    glGetIntegerv(GL_SHADE_MODEL, &shade);
    glGetIntegerv(GL_BLEND_SRC, &src);
    glGetIntegerv(GL_BLEND_DST, &dst);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &vbo);
    static const GLenum modes[] = { GL_CULL_FACE, GL_DEPTH_TEST, GL_LIGHTING, GL_BLEND };
    GLboolean enabled[sizeof(modes) / sizeof(*modes)];
    for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); i++)
        enabled[i] = glIsEnabled(modes[i]);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    struct scene_batch batch;
    screen_batch(&batch, width, height);
    const struct hud_target target = { .batch = &batch };
    /* Preserve the original background opacity in the GLES fallback. */
    hud_panel(&target, width, height, width >= 480 ? 2 : 1, lines, count);
    scene_end(&batch);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode((GLenum)matrix);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)vbo);
    glShadeModel((GLenum)shade);
    glBlendFunc((GLenum)src, (GLenum)dst);
    for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); i++) {
        if (enabled[i])
            glEnable(modes[i]);
        else
            glDisable(modes[i]);
    }
}
