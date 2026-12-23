# sgpuGL: OpenGL ES 1.1 profile of the SGPU

The profile describes the driver in `firmware/common/sgpu/sw/sgpugl`. Paths are relative to `firmware/common/sgpu/`. The
options of the hardware (`G_...`) are in [OPTIONS.md](OPTIONS.md).

## 1. Scope

sgpuGL is an API-compatible subset of OpenGL ES 1.1 Common-Lite for the SGPU. It is not a conformant implementation.

- sgpuGL maps the GL calls only to the functions that the SGPU has today:
  - entries RECT, TRAP and TRI (`sw/libsgpu/sgpu_list.h`), and the ITRI entries of the F-pass of the unit,
  - flat color and Gouraud color (`G_GOURAUD`),
  - the Z buffer with 16 bits, the test `depth < Z` and the Z-write flag (`G_ZBUFFER`),
  - the one blend operation of the fill unit: `dst = min(255, src + div255(dst * (255 - A)))`,
  - the draw order (16-bit `order`) and the hardware list sort (`G_HW_SORT`).
- sgpuGL has no general textures and no multisample. These calls are stubs (section 3.3).
- More options of the bitstream add functions: all blend factor pairs, color mask, logic operation, stencil,
  horizontal scissor, fog and polygon offset (`CAPS2`, `CAPS3`). The Zybo has all of them. Without an option sgpuGL
  uses the CPU fall back or counts the draw as unsupported (sections 3.2, 3.3, 4.11).
- The CPU does the transform, the light and the clip (the software path). Section 5 is the hardware transform and light (`G_HW_XFORM`). The unit does the V-pass and the F-pass of the draw calls that it can do. The other draw calls use the software path.

## 2. Terms

| Term | Meaning |
|---|---|
| software path | sgpuGL on the CPU: transform, light and clip with `sgpu_xf.c`, then TRI or TRAP entries |
| HW path | the path with `G_HW_XFORM` (section 5) |
| back end | the part that shows a frame: `sw` (SGPU through UIO), `ref` (`sgpu_ref` into a PPM file), `null` (sort only) |
| folded matrix | viewport scale x projection x modelview as one 4 x 4 matrix (section 4.3) |
| entry, unit | an object of the SGPU list (`sgpu_list.h`), 16 bytes for each unit |

## 3. The profile

### 3.1 API

- The API is the `x` (GLfixed, 16.16) API of `GLES/gl.h` (Common-Lite).
- The build switch `SGPUGL_FLOAT_API` adds the float functions of the Common profile. Each float function rounds its values to GLfixed and calls the `x` function. `GL_FLOAT` arrays are rounded in the vertex fetch.
- The headers come from Khronos (`sw/ext/khronos/`: `GLES/gl.h` and `GLES/glext.h` MIT, `EGL/*.h` and `GLES/glplatform.h` Apache-2.0, `KHR/khrplatform.h` the Khronos MIT-style license, see `README.txt` there).
- The library defines all 145 functions of `GLES/gl.h` (with `SGPUGL_FLOAT_API`). Without it, the 38 float functions are not present.
- The rendering model is deferred. The calls make the list of the frame. `eglSwapBuffers` gives the list to the back end. `glFlush` and `glFinish` do nothing.

### 3.2 Calls

"Implemented" means: the call has the GL effect, within the deviations of section 6.

| Group | Calls | Status |
|---|---|---|
| Errors and queries | `glGetError`, `glGetString`, `glGetIntegerv`, `glGetFixedv`, `glGetBooleanv`, `glGetFloatv` (float API), `glIsEnabled`, `glGetPointerv`, `glGetLightxv`, `glGetMaterialxv`, `glGetClipPlanex`, `glGetBufferParameteriv` | implemented |
| Enables | `glEnable`, `glDisable`, `glEnableClientState`, `glDisableClientState` | implemented (all caps of ES 1.1, caps without an effect: section 3.3) |
| Matrices | `glMatrixMode`, `glLoadIdentity`, `glLoadMatrixx`, `glMultMatrixx`, `glPushMatrix`, `glPopMatrix`, `glTranslatex`, `glScalex`, `glRotatex`, `glFrustumx`, `glOrthox` | implemented. Stacks: modelview 32, projection 2, texture 2 |
| Viewport and depth range | `glViewport`, `glDepthRangex`, `glScissor` | implemented. Optional CAPS3 horizontal hardware clip (x bounds 0..2047), with Y/guard clipping in the driver |
| Arrays | `glVertexPointer` (2 to 4, BYTE, SHORT, FIXED, FLOAT), `glNormalPointer` (BYTE, SHORT, FIXED, FLOAT), `glColorPointer` (4, UNSIGNED_BYTE, FIXED, FLOAT), `glTexCoordPointer`, `glPointSizePointerOES`, `glClientActiveTexture` | implemented (texture coordinates are not used) |
| Buffer objects | `glGenBuffers`, `glDeleteBuffers`, `glIsBuffer`, `glBindBuffer`, `glBufferData`, `glBufferSubData` (ARRAY_BUFFER and ELEMENT_ARRAY_BUFFER) | implemented |
| Draw | `glDrawArrays`, `glDrawElements` (TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN, indices UNSIGNED_BYTE, UNSIGNED_SHORT) | implemented |
| Instancing extension | `sgpuDrawElementsInstancedxSGPU` | repeats ordinary indexed draws with relative modelview matrices. Restores the modelview matrix and mode. No new list ABI |
| Points and lines | `glDrawArrays` and `glDrawElements` with POINTS, LINES, LINE_STRIP, LINE_LOOP, `glPointSizex`, `glLineWidthx`, `glPointParameterx(v)` (`GL_POINT_SIZE_MIN`, `_MAX`, `GL_POINT_FADE_THRESHOLD_SIZE`, `GL_POINT_DISTANCE_ATTENUATION`) | CPU expansion, aliased widths 1 to 64. Point parameters as section 4.7 (the threshold has no effect: no multisample) |
| Current values | `glColor4x`, `glColor4ub`, `glNormal3x`, `glMultiTexCoord4x` | implemented |
| Light and material | `glLightx(v)`, `glMaterialx(v)` (face `GL_FRONT_AND_BACK`), `glLightModelx(v)` (ambient, two-sided), `GL_COLOR_MATERIAL`, `GL_NORMALIZE`, `GL_RESCALE_NORMAL`, `glShadeModel` | implemented: the full ES 1.1 light model (section 4.5) |
| Face culling | `glCullFace`, `glFrontFace`, `GL_CULL_FACE` | implemented |
| Depth | `GL_DEPTH_TEST`, `glDepthFunc`, `glDepthMask`, `glClearDepthx` | exact with `G_ZFUNC`, else LESS and NEVER exact: section 4.10 |
| Blend and alpha | `glBlendFunc`, `GL_BLEND`, `glAlphaFuncx`, `GL_ALPHA_TEST`, `glColorMask` | 16 factor pairs exact (section 4.8), alpha test for each primitive |
| Logic operations | `glLogicOp`, `GL_COLOR_LOGIC_OP` | all 16 operations. Replaces blending. Requires CAPS2 bit 31 |
| Stencil | `glStencilFunc`, `glStencilMask`, `glStencilOp`, `glClearStencil`, `GL_STENCIL_TEST` | optional one-bit buffer (CAPS3 bit 1). All compare functions and clear. KEEP, ZERO, REPLACE and INVERT. With `G_STENCIL_BITS` 2 .. 8 (Zybo: 8) the full GL stencil (section 3.3) |
| Clear | `glClear`, `glClearColorx`, `glClearStencil` | color/depth implemented. Stencil clear is ordered and honors stencil write mask |
| Read back | `glReadPixels` (RGBA, UNSIGNED_BYTE) | substitute: renders the current list with `sgpu_ref` (slow, without the video input) |
| Hints, misc. | `glHint`, `glPixelStorei`, `glPolygonOffsetx`, `glFlush`, `glFinish` | polygon offset in the triangle setup with `CAPS3` bit 22, else in the CPU setup (section 4.10) |
| Textures | `glGenTextures`, `glBindTexture`, `glTexImage2D`, `glTexSubImage2D`, `glCopyTex*`, `glCompressedTex*`, `glTexParameter*`, `glTexEnv*`, `glDeleteTextures`, `glIsTexture`, `glActiveTexture` | stub (section 3.3) |
| Multisample | `glSampleCoveragex` | stub (section 3.3) |
| Fog | `glFogx(v)`, `GL_FOG` | vertex fog: LINEAR, EXP and EXP2. In the transform unit with `G_XF_FOG` and `G_XF_FOG_EXP` (Zybo), else on the CPU |
| User clip plane | `glClipPlanex`, `GL_CLIP_PLANE0` | CPU clip in eye space |
| EGL | `eglGetDisplay`, `eglInitialize`, `eglTerminate`, `eglChooseConfig`, `eglGetConfigs`, `eglGetConfigAttrib`, `eglCreateWindowSurface`, `eglCreatePbufferSurface` (screen size), `eglDestroySurface`, `eglQuerySurface`, `eglCreateContext`, `eglDestroyContext`, `eglQueryContext`, `eglMakeCurrent`, `eglSwapBuffers`, `eglSwapInterval`, `eglQueryString`, `eglGetError`, `eglBindAPI`, `eglGetCurrent*`, `eglGetProcAddress`, `eglWait*`, `eglReleaseThread`. `eglCreatePixmapSurface`, `eglCopyBuffers`, `eglBindTexImage`, `eglReleaseTexImage`, `eglCreatePbufferFromClientBuffer` fail with an EGL error | EGL 1.4, implemented (subset, section 4.2). The EGL 1.5 calls (sync, image, platform) are not present |
| Extension | `GL_SGPU_frame_stats`: `sgpuGetFrameStats`, `sgpuHint(SGPU_ORDER_HINT, ...)` | implemented (section 4.12) |

### 3.3 Stubs

- Texture and multisample calls are accepted but have no effect. sgpuGL does not emulate them in software.
- Unsupported texture/multisample state increments `sgpu_frame_stats.ignored`. Draws using `GL_STENCIL_TEST` or `GL_COLOR_LOGIC_OP` without the corresponding advertised capability increment `unsupported`.
- The one-bit stencil buffer does not implement `GL_INCR` or `GL_DECR`. These operations are counted as unsupported.
  With `G_STENCIL_BITS` 2 .. 8 (`GL_STENCIL_BITS`, `EGL_STENCIL_SIZE` report n) all functions, masks and operations
  are exact. A frame can hold 16 different stencil states (the driver counts more as unsupported and uses
  state 15).
- The calls do the parameter checks of GL where these are simple (for example `GL_INVALID_ENUM` for a bad target).
- Textures are not supported without `G_TEXTURE`. With it (CAPS3 bit 3) sgpuGL draws one
  texture for each frame as a one-bit image (alpha >= 128, nearest, level 0, `GL_REPEAT` exact for each
  power-of-two size up to 256 × 64): `GL_ALPHA`, and `GL_LUMINANCE_ALPHA` or `GL_RGBA` whose covered texels are
  white, with `GL_MODULATE` or `GL_REPLACE`. This is text and glyphs. The hardware drops a pixel of texel 0 before
  stencil, depth and color, which is GL when the alpha test drops alpha 0, or when blending with source factor
  `GL_SRC_ALPHA` or `GL_ZERO` and destination `GL_ONE_MINUS_SRC_ALPHA` or `GL_ONE` keeps the color and no depth,
  stencil writes. With a depth or stencil write it is drawn textured and counted as `fallback` (GL writes depth
  and stencil also for alpha 0). If the alpha test passes alpha 0 and no blend factor depends on the source
  alpha (blending off, logic operation), the draw is untextured, which is the GL result in the RGB visual. Other
  combinations (for example `GL_ONE`, `GL_ONE_MINUS_SRC_ALPHA`) are drawn textured and counted as `ignored`.
  A textured primitive takes the flat color. The u/v planes are screen-affine (no perspective correction).
  With `G_TEX_A4` (CAPS3 bit 16) a blended draw with alpha between 0 and 255 uses 4-bit coverage: the source
  alpha is A · t / 15 with t = round(alpha · 15 / 255), exact for alpha values that are multiples of 17 (the
  driver sends the blend factors as a code, straight color). Approximations (smooth colors, perspective,
  linear filter, other alpha between 0 and 255, `GL_CLAMP_TO_EDGE` outside 0 .. 1) count as `fallback`. A second texture in a frame, points and lines count as `ignored`.
  The upload runs before the submit of a frame whose texture changed. The hardware texture is not double
  buffered.
- Extension `sgpuPatternSGPU(mode)` (`sgpugl.h`, CAPS3 `G_PATTERN`): a procedural pattern in window coordinates
  (origin lower left) masks the following draws (polygons, points and lines) until `sgpuPatternSGPU(0)`.
  `SGPU_PATTERN(type, dir, k, w, inv)` builds the mode word. Covered fragments take the flat color. The coverage
  gradient modulates the source alpha when blending (with `G_BLEND_FULL`, else `fallback`). A pattern replaces
  a bound texture (`ignored`). Without `G_PATTERN` the draws are not masked (`unsupported`). Modes above
  0x3FFF give `GL_INVALID_VALUE`. Not in ES 1.1 (polygon and line stipple are desktop GL).

### 3.4 Minimum values

| Value | ES 1.1 minimum | sgpuGL | Status |
|---|---|---|---|
| `MAX_LIGHTS` | 8 | 8 (in the transform unit, the full model on the CPU as fall back) | met |
| `MAX_CLIP_PLANES` | 1 | 1 | implemented |
| `MAX_MODELVIEW_STACK_DEPTH` | 16 | 32 | met |
| `MAX_PROJECTION_STACK_DEPTH` | 2 | 2 | met |
| `MAX_TEXTURE_STACK_DEPTH` | 2 | 2 (no effect) | state only |
| `MAX_TEXTURE_UNITS` | 2 | 2 (no effect) | **not met** (no textures) |
| `MAX_TEXTURE_SIZE` | 64 | 0 | **not met** |
| `NUM_COMPRESSED_TEXTURE_FORMATS` | 10 | 0 | **not met** |
| `SUBPIXEL_BITS` | 4 | 4 (28.4) | met |
| `MAX_VIEWPORT_DIMS` | screen | the video size | met |
| `ALIASED_POINT_SIZE_RANGE`, `ALIASED_LINE_WIDTH_RANGE` | 1, 1 | 1, 64 | approximate rasterization |
| `DEPTH_BITS` | - | 16 | met |
| `STENCIL_BITS` | - | `G_STENCIL_BITS` with CAPS3 bit 1 (Zybo: 8), otherwise 0 | met with 8 bits |
| color bits | - | R, G, B 8, alpha 0 or 8 (EGL configuration) | met |
| `SAMPLE_BUFFERS` | 0 | 0 | met |
| fixed-point accuracy (section 2.1.1: +-2^-15, range 2^15) | | 16.16 matrices, 64-bit products, S31.16 results | met with `coord_w` 32. Not met with 25 (section 5.2) |

## 4. The software path

### 4.1 Frame

1. `eglMakeCurrent` and each `eglSwapBuffers` start a new list.
2. Each draw call transforms its vertices, makes the triangles and writes entries (unsorted, in draw order).
3. `eglSwapBuffers` gives the list to the back end. The back end sorts it (CPU `sgpu_list_build` or the hardware sort), commits it and waits for the swap interrupt.

The back end interface (`sw/sgpugl/gl_backend.h`) also has the HW path: `struct sgl_frame` has the job of the frame (`xf`, `gl_backend_hw.h`), `struct sgl_backend` has `caps2`.

### 4.2 EGL

| Configuration | `EGL_CONFIG_ID` | Color | Depth | Use |
|---|---|---|---|---|
| RGB888 | 1 | 8/8/8, alpha 0 | 16 | opaque scenes with GL semantics, `glClear` writes an opaque RECT |
| overlay | 2 | 8/8/8/8 | 16 | the destination alpha is the coverage over the video input, select with `EGL_ALPHA_SIZE` 8 |

- There is one display and one surface size (the screen of the back end). The native window is not used.
- The environment selects the back end: `SGPU_BACKEND` = `sw`, `hw`, `hwsim`, `ref` or `null` (section 5.7). Without the variable, sgpuGL uses the SGPU if the UIO device opens, else `ref`. `sw/sgpugl/sgpugl.h` lists all variables.

### 4.3 Fixed point and matrices

- The matrices are GLfixed (16.16). `glRotatex` uses an integer CORDIC sine and cosine and a Q2.30 rotation. `glFrustumx` and `glOrthox` use exact 128-bit products and divisions. All steps are integer steps, thus the result is the same on each target.
- For each draw call, the driver folds the viewport scale, the projection and the modelview into one matrix:
  - row X = (vw / 2) x row 0 of (P x MV),
  - row Y = -(vh / 2) x row 1 of (P x MV) (screen y goes down),
  - rows Z and W unchanged,
  - screen offset ox = 16 (vx + vw / 2), oy = 16 (H - vy - vh / 2) (28.4).
- Then the driver multiplies the folded matrix by a power of 2. The largest entry is then in [2^29, 2^30). x / w, y / w and z / w do not change. The 16.16 entries then have the most significant bits.
- `sgpu_xf_vertex` (`sw/libsgpu/sgpu_xf.c`, section 5.6) transforms each vertex: one exact division for 1/w, x and y rounded once to 28.4, the depth by section 4.10.

### 4.4 Arrays and draw calls

- The vertex fetch reads BYTE, SHORT, FIXED and (float API) FLOAT arrays, from client memory or from a buffer object. Normals of type BYTE and SHORT use the signed conversion of table 2.7. Colors of type UNSIGNED_BYTE use c / 255.
- Each vertex of a draw call goes through the V-pass once (a cache for each draw call). The vertices are not kept from one draw call to the next.
- Triangles: TRIANGLES 3i, 3i+1, 3i+2, TRIANGLE_STRIP i, i+1, i+2 (odd i: i+1, i, i+2), TRIANGLE_FAN 0, i+1, i+2.
- Flat shading uses the color of the provoking vertex (table 2.10: 3i+2 for TRIANGLES, i+2 for STRIP and FAN, 0-based).
- Cull: GL front (CCW in window coordinates) is a negative determinant on the screen (y down). `glFrontFace(GL_CW)` swaps the sign. `GL_FRONT_AND_BACK` drops all triangles.
- Entries: with `G_HW_SETUP` (and `TRI_ZG` for Z or G) a TRI entry (3 to 7 units), else the CPU setup (TRAP entries with S, Z and G units). A clipped polygon is a fan of TRI entries.
- Raster metadata stays in the existing TRAP ABI. Logic operations and stencil use the first continuation. The optional horizontal scissor uses the switch unit. Without the matching capability, scissor falls back to CPU clipping, while logic/stencil draws are counted unsupported.
- `sgpuDrawElementsInstancedxSGPU(mode, count, type, indices, instance_count, matrices)` performs one ordinary indexed draw per 16.16 relative modelview matrix. It restores the modelview matrix and the selected matrix mode and does not add an FPGA descriptor.

### 4.5 Light

sgpuGL has two light paths. Both are integer paths.

1. **Hardware model** (`sgpu_xf_light`, the model of section 5.4). sgpuGL uses it if:
   - each enabled light is directional (w = 0) without a spot cut-off, or `CAPS2` has `light_full` (positional and spot lights, a constant attenuation below 1 stays on the CPU),
   - a specular term needs `light_spec` in `CAPS2` (shininess 0 to 128),
   - the upper 3 x 3 of the modelview is a rotation times a uniform scale (tolerance 2^-10).

   The driver then computes, for each draw call: the light vectors in object space (L_obj = A^T L_eye / s^p, p = 1 with `GL_NORMALIZE` or `GL_RESCALE_NORMAL`, else 2), the ambient sum, the diffuse products and the emission (U2.14). With `GL_NORMALIZE` the object normals are normalized.
2. **Full model** (`sgl_light_full`): equation 2.2 of the specification in eye space. It has the ambient, diffuse and specular terms, positional lights with attenuation, spot lights, two-sided light and `GL_COLOR_MATERIAL`. The exponents use an integer log2 and exp2. The normal matrix is the inverse transpose of the modelview.

Two-sided light (`GL_LIGHT_MODEL_TWO_SIDE`): each vertex gets a front color (n) and a back color (-n). The triangle uses the color of its face (the sign of the determinant).

The alpha of a lit vertex is the diffuse material alpha. The SGPU interpolates only R, G and B. Thus the alpha of a triangle is flat: the alpha of the provoking vertex (flat shading) or of the last vertex (smooth shading).

### 4.6 Draw order

The walker draws by `order`, then by y0, then by the list position. One `order` for a full draw call keeps the GL order only if the Z buffer decides the visibility. sgpuGL selects the order automatically for each draw call:

| State of the draw call | order | Orders used |
|---|---|---|
| depth test on, `glDepthMask(GL_TRUE)`, blending off | one order for the draw call | 1 |
| all other states (no depth test, blending, depth test without Z write) | one order for each primitive, in the call order | number of primitives |
| `sgpuHint(SGPU_ORDER_HINT, SGPU_ORDER_DEPTH)`, or depth test without `G_ZBUFFER` (back ends `ref`, `null` with `SGPU_CAPS`, section 4.11) | 0x1000 + depth key (painter's order) | key range |

- The scene orders are 1 to 0xEFFF. Order 0 is the clear (section 4.9). The orders from 0xF000 up are free for an overlay of the application.
- If a frame needs more orders, the order saturates at 0xEFFF and `order_overflow` counts. There is no GL error.
- A draw call that needs one order for each triangle (blend, no depth write, depth functions that depend on the
  sequence) and does not fit in the orders that are left gets one order for all its triangles (`order_overflow` counts).
  Its triangles then keep the sequence of the sorted list (top line first). Only overlapping blended triangles of this
  call can differ from OpenGL. 
- The unit never gets the last order 0xEFFF. The CPU path saturates at it, and the CPU entries are before the ITRI
  units in the unsorted list: a CPU entry of a later draw call with the same order would come before the ITRI units of
  an earlier one.
- Equal depth with a shared order: the SGPU decides by (y0, list position), not by the call order. This is a small deviation.

### 4.7 Clip

- Each vertex gets an outcode (`sgpu_xf_outcode`): near, far, the view volume and the guard band. The guard band is 32 pixels inside the setup range -4096 .. 8191 pixels.
- A triangle with all vertices outside one plane is dropped.
- A triangle inside the guard band, in front of the near plane and in front of the far plane goes directly to the entries. The setup clips it at the screen edge.
- Each other triangle goes through the CPU clip (`sw/sgpugl/gl_clip.c`): Sutherland-Hodgman in the homogeneous coordinates of the folded matrix, on the planes near, far and the crossed guard-band planes. If the viewport or the scissor box is smaller than the screen, the clip also uses the 4 planes of the draw rectangle.
- The plane values are exact 128-bit integers. A new vertex depends only on the two vertices of its edge. It is always computed from the inside vertex to the outside vertex. Thus two triangles that share an edge get the same new vertex, bit for bit. The edge has no gap and no double pixel (test `sgpugl_check` part j).
- Colors (front and back) are interpolated with the same factor.

The driver transforms user plane 0 by the inverse transpose of modelview
at specification time. A singular matrix leaves the previous plane and
counts `unsupported`. The CPU clips the original primitive against this
plane before the standard planes. For lines it clips the center segment,
expands it to a butt-ended quad and clips the quad to the draw rectangle.
Points use squares. Width and size round to whole pixels, limited to 1–64.
This is not the GL diamond-exit rule. Joints can overlap or have gaps.
Use `GL_LINE_LOOP` for a wire outline. No smoothing.

Point parameters (ES 1.1 section 3.3) are CPU only. The hardware sees the
same squares. The derived size is
`clamp(size * sqrt(1 / (a + b d + c d^2)))` on `POINT_SIZE_MIN` ..
`POINT_SIZE_MAX`. `d` is the Euclidean distance from the eye to the vertex
in eye coordinates (x, y, z divided by eye w, w = 0 counts as 1), as in the
specification. An implementation that takes `|z|` of the eye position as d
gives other sizes for points off the view axis.
`a + b d + c d^2 <= 0` counts as an infinite size (it becomes MAX). If MIN
is larger than MAX, MIN wins for a smaller size and MAX for a larger size.
The clamped size rounds half up to whole pixels and is limited to 1–64,
like `glPointSizex`. The computation is in double (`+ - * /` and `sqrt`),
the same bits on the host and the board.
With the default coefficients (1, 0, 0) the driver does not compute `d`:
the width is the point size clamped to MIN .. MAX, once for each draw call.
With the defaults (MIN 0, MAX 64) the lists are the same as without point
parameters. `GL_POINT_FADE_THRESHOLD_SIZE` only works with multisample
(`SAMPLE_BUFFERS` is 0): sgpuGL stores it and returns it with `glGet`, it does not
change the size or the alpha. Defaults: MIN 0, MAX 64 (the largest aliased
size), threshold 1, attenuation (1, 0, 0). Negative sizes and thresholds
give `GL_INVALID_VALUE`, an unknown name (or the attenuation in
`glPointParameterx`) `GL_INVALID_ENUM`. An error changes no state. The
point size array (`GL_POINT_SIZE_ARRAY_OES`) is still not used: the
attenuation scales the `glPointSizex` value. Test: `sgpugl_check` part t.

Fog uses absolute eye Z after homogeneous division. RGB is mixed after
lighting, before clipping and premultiplication. Alpha is unchanged.
Flat shading uses the provoking vertex's fogged color. GL_LINEAR, GL_EXP and
GL_EXP2 with an affine modelview (eye w = 1) use the fixed point model of the
transform unit (`sgpu_xf_fog_f`, section 5.6: GL_LINEAR at most 2 levels from
the GL formula, GL_EXP and GL_EXP2 a table of 1,024 entries, at most 1.4 and
0.9 levels of 256, plus density / 256 levels from the 16.16 eye z). With
`CAPS3` bit 20 GL_LINEAR draw calls go to the unit, with bit 21 also GL_EXP
and GL_EXP2. Density 0 is no fog (f = 256). Other fog (a projective
modelview, equal linear start and end: the fog color starts at that
distance) is computed in double on the CPU and bypasses the hardware
transform, not the list sort or rasterizer.

### 4.8 Blend

The fill unit computes `dst' = C + dst (255 - A) / 255` with a premultiplied color C. sgpuGL computes C = round(c fs / 255) and A from the blend factors:

| Source factor | fs | | Destination factor | A |
|---|---|---|---|---|
| `GL_ZERO` | 0 | | `GL_ZERO` | 255 |
| `GL_ONE` | 255 | | `GL_ONE` | 0 |
| `GL_SRC_ALPHA` | a | | `GL_ONE_MINUS_SRC_ALPHA` | a |
| `GL_ONE_MINUS_SRC_ALPHA` | 255 - a | | `GL_SRC_ALPHA` | 255 - a |

- These 16 pairs give the GL result in R, G and B (difference at most 1, `sgpugl_check` part f). The destination alpha is not GL alpha.
- Blending off: fs = 255, A = 255.
- Other factors (`GL_SRC_COLOR`, `GL_ONE_MINUS_SRC_COLOR`, `GL_DST_COLOR`, `GL_ONE_MINUS_DST_COLOR`, `GL_DST_ALPHA`, `GL_ONE_MINUS_DST_ALPHA`, `GL_SRC_ALPHA_SATURATE`): with `G_BLEND_FULL` (CAPS3 bit 2) the draw uses CPU TRAP setup with the straight color and the factor code. The unit computes each channel as min(255, div255(s fs + d fd)) (all 72 pairs, difference at most 1 to GL, `sgpugl_check` part p). In the RGB configuration destination alpha is 1 (`GL_DST_ALPHA` = ONE, `GL_SRC_ALPHA_SATURATE` = ZERO). In the overlay configuration destination alpha is the stored coverage, which follows the same factors. Without the option: the factor is used as `GL_ONE` (source) or `GL_ZERO` (destination), and `unsupported` counts.
- `glColorMask`: all false gives C = 0, A = 0 (a depth-only pass). With `G_COLOR_MASK` (CAPS2 bit 30), partial masks use CPU TRAP setup and hardware byte protection, including for clears. The RGB configuration ignores the alpha mask. In the overlay configuration alpha is video coverage, not an independent GL destination alpha. Without the option, partial masks count as `unsupported` and the driver writes all RGB channels if any is enabled.
- Alpha test: one decision for each primitive (the alpha is flat).

### 4.9 Clear

- `glClear` with the color bit on the full screen starts the list again (the entries before are dropped) and writes:
  - RGB888 configuration: an opaque RECT with order 0 in the clear color,
  - overlay configuration: a RECT with the premultiplied clear color, or nothing for (0, 0, 0, 0).
- With the scissor test on and a smaller box: a RECT in the box with the next order.
- A partial color mask overrides both cases with an ordered TRAP and keeps earlier entries. Translucent overlay clears blend over the previous color rather than replacing it.
- The implicit clear at line start is still `0xFFFF`. With `G_ZFUNC`, an explicit non-default or mid-frame depth clear uses a transparent TRAP with ALWAYS, Z write and a constant plane. It respects scissor and depth mask and costs one layer in the box. Without `G_ZFUNC` such clears count as `unsupported`. A full color clear still restarts the list and cannot keep the previous depth.

### 4.10 Depth

- Window depth: D = m + zw (0xFFFE - 2 m) in 16.16 depth units, with zw = n + (f - n) (z_ndc + 1) / 2 (`glDepthRangex`) and the margin m = 1. Thus the plane of a triangle does not go below 0 or above 0xFFFF, and the far plane passes against the start value 0xFFFF of the line.
- The depth is affine in screen space (an exact plane through the 3 vertices), as section 3.5.1 of the specification allows.
- `glDepthFunc` with `G_ZFUNC` (`CAPS2` bit 22): all functions, in the flags 23:21 of the entries (`SGPU_F_ZFUNC`) and of the object descriptor. `GL_EQUAL`, `GL_NOTEQUAL` and `GL_ALWAYS` (with Z write) take one order for each triangle, because the result depends on the order in the draw call. For LEQUAL and GEQUAL, as for LESS, coplanar overlapping triangles inside one opaque draw call with Z write are drawn in the order of the list, not always in the order of GL (section 4.6). See section 4.9 for depth clear.
- `glDepthFunc` without `G_ZFUNC`: `GL_LESS` exact, `GL_NEVER` drops the draw call, `GL_ALWAYS` draws without the Z test (with `glDepthMask(GL_TRUE)`: `unsupported` counts, Z is not written). The other functions are used as `GL_LESS`, and `unsupported` counts.
- `GL_POLYGON_OFFSET_FILL`: CPU bias = factor × max(|dz/dx|, |dz/dy|) + units, with one unit equal to one Z16 step. The driver saturates vertex depths before interpolation, not per fragment. A slope crossing a saturation limit can therefore change.
- `GL_POLYGON_OFFSET_FILL` with `CAPS3` bit 22 (`G_POLY_OFFSET`, TRI entries with the hardware setup): the driver writes the field of the Z unit (factor in 4.4 = round(factor × 16), units = round(units), each limited to the field) and the vertex depths without the bias. The setup adds factor × m + units × 65536 to the Z plane, m = max(|dz/dx|, |dz/dy|) of the exact plane, and limits the bias so that no vertex depth leaves 0 .. 2^32 − 1: the whole plane moves, the slope does not change (better than the CPU path). With bit 23 (`G_XF_RASTER` too) such draw calls stay on the transform and light unit (descriptor word 55).

### 4.11 CAPS fall backs

sgpuGL reads the CAPS register (back end `sw`) or the value of `SGPU_CAPS` (back ends `ref` and `null`). With `sw`, `SGPU_CAPS` is an AND mask. sgpuGL uses only the options of the bitstream. Each fall back counts in `fallback`.

| Missing option | Fall back | Pixels |
|---|---|---|
| `G_HW_SETUP` (CAPS bit 0) | CPU setup, TRAP entries | bit-identical |
| TRI Z/G (bit 4) | CPU planes, TRAP with S, Z, G | bit-identical |
| `G_GOURAUD` (bit 2) or `G_ZBUFFER` (bit 1), back end `sw` | the back end rasterizes the entries with G or Z into color runs on the CPU (`sgpu_ref_scanline_list`), one line at a time | rasterized on the CPU with the rules of `sgpu_ref` (one color and Z line in RAM) |
| `G_GOURAUD` (bit 2), back ends `ref`, `null` | flat color of the provoking vertex | flat |
| `G_ZBUFFER` (bit 1), back ends `ref`, `null` | painter's order (depth key) | order by triangle |
| `G_HW_SORT` (bit 3) | CPU sort in the back end | bit-identical |

### 4.12 Overload and the extension GL_SGPU_frame_stats

- GL has no error for overload. sgpuGL reports it and does not hide it.
- `sgpuGetFrameStats(struct sgpu_frame_stats *)` gives:
  - the hardware counters of the last full second (back end `sw`): `LINE_MISS`, `FILL_ABORT`, `FILL_MAX_CLOCKS`, `WALK_DROP`, `WALK_ACTIVE_MAX` (and `G_MAX_ACTIVE`), `LIST_UNSUP`, `TRI_DROP`, `SORT_DROP`, `CRC_OUT` (the field `poly_drop` is reserved and stays 0),
  - the software counters of the last frame: draw calls, triangles, culled, outside, clipped, entries, units, `order_overflow`, `fallback`, `ignored`, `unsupported`, `xf_ovf`, and the CPU time of the list build.
- `GL_OUT_OF_MEMORY` occurs only if the list of a frame does not fit into a list buffer (32 MiB, `SGPU_LIST_MIB`) or memory is full.

## 5. The hardware path: G_HW_XFORM

The RTL is in (`rtl/xform/`, `ARCHITECTURE.md` section 7.10), the driver part in `sw/sgpugl/gl_backend_hw.c`. The
fixed-point model `sw/libsgpu/sgpu_xf.c` (`sgpu_xf_job`) is the bit-exact reference of the RTL.
`sw/tools/sgpu_xf_hwvec.c` writes the vectors of the RTL unit test benches.

### 5.1 Overview

- The unit transforms and lights the vertices of a draw call (V-pass) and makes the triangles (F-pass). The results are OUT16 records (the vertex records of the indexed entries, `G_HW_INDEX`) and ITRI entries in the unsorted list.
- Chain: V-pass -> F-pass -> list sort with the index expander -> commit. The CPU writes the job and starts it. It does not wait between the steps.
- The hardware does not clip. A vertex outside the near plane or outside the guard band is invalid (A5). With `G_XF_CLIPLIST` and `G_XF_CLIPX` the unit writes the triangles with an invalid vertex that are not outside to the clip list, and the CPU clips them. Without these options a triangle with an invalid vertex is dropped and counted (`XF_CLIP`), and sgpuGL gives a draw call to the unit only if its bounding box is valid (section 5.7).
- The driver keeps the GL state. For each draw call it writes one object descriptor (section 5.6). The hardware has no matrix stack.

### 5.2 Generics

| Generic | Values | Meaning |
|---|---|---|
| `G_HW_XFORM` | false, true | the unit (CAPS bit 7), needs `G_HW_INDEX`, `G_HW_SORT` and `G_HW_SETUP` |
| `G_XF_COORD_W` | 25, 32 | input coordinate bits (16 fraction bits): range +-256 (25) or +-32768 (32) |
| `G_XF_LIGHTS` | 1 .. 8 | lights of the light unit |
| `G_XF_LIGHT_V` | false, true | vertex light in the V-pass (the GL mode) |
| `G_XF_TWO_SIDE` | false, true | two-sided vertex light (two OUT16 banks) |
| `G_XF_MULS` | 1, 3, 12 | matrix products in each clock (speed only) |
| `G_XF_LMULS` | 1, 3 | light products in each clock (speed only) |
| `G_XF_CLIPLIST`, `G_XF_CLIPX` | false, true | clip list for the CPU and clip codes |
| `G_XF_LIGHT_SPEC`, `G_XF_LIGHT_FULL` | false, true | specular term, positional and spot lights (FULL needs SPEC) |
| `G_XF_VALPHA`, `G_XF_ALPHA_TEST` | false, true | alpha of the vertex, alpha test in the F-pass |
| `G_XF_VPIPE`, `G_XF_SHARE_MUL` | false, true | overlap in the V-pass, shared multiplier (speed, area) |
| `G_XF_LPIPE`, `G_XF_LFAST`, `G_XF_LTAIL`, `G_XF_DPIPE` | false, true | the light unit on two vertices, its shorter schedule, overlap of its end stage with the next vertex, overlap of the V-pass with the F-pass before (speed only, no `CAPS2` bit) |
| `G_XF_LQUEUE`, `G_XF_LAHEAD`, `G_XF_FCHASE` | false, true | up to 4 vertices in the light unit with overlapped schedules, the F-pass follows the V-pass of the same descriptor (speed only, no `CAPS2` bit) |
| `G_XF_PROFILE` | false, true | counters of the V-pass (`CAPS` bit 15) |
| `G_XF_RASTER` | false, true | raster fields of the entries: each ITRI with its raster unit (`CAPS3` bit 19, `SGPU_XF_D0_RASTER`) |
| `G_XF_FOG` | false, true | GL_LINEAR fog in the V-pass (`CAPS3` bit 20, `SGPU_XF_D0_FOG`, needs `G_XF_LIGHT_SPEC`) |
| `G_XF_FOG_EXP` | false, true | GL_EXP and GL_EXP2 fog by a table of 1,024 × 18 bits (one RAMB18, `CAPS3` bit 21, `SGPU_XF_D0_FOGM`, needs `G_XF_FOG`) |
| `G_XF_COPY` | false, true | copy descriptors: entries of the CPU in the output list (`CAPS3` bit 27, `SGPU_XF_D0_COPY`) |
| `G_XF_VSTORE` | power of 2, 16 .. 32768 | records of the vertex store (the largest object), default 2048 |

### 5.3 Records

All words are 32 bits, little endian.

| Record | Size | Words |
|---|---|---|
| PNC32 (input) | 32 bytes | w0 x, w1 y, w2 z (16.16), w3 nx (15:0), ny (31:16) (s16 Q1.14), w4 nz (15:0), 31:16 reserved, must be 0, w5 color RGBA8888, not premultiplied (R 7:0, G 15:8, B 23:16, A 31:24), w6, w7 reserved, must be 0 |
| P16 (input) | 16 bytes | w0 x, w1 y, w2 z (16.16), w3 reserved, must be 0 (the color is in descriptor word 31) |
| face record (input, index type 3) | 16 bytes | w0 i0 (15:0), i1 (31:16), w1 i2 (15:0), nz (31:16), w2 nx (15:0), ny (31:16) (Q1.14), w3 face color RGBA8888, not premultiplied. sgpuGL does not use face records |
| OUT16 (output) | 16 bytes | w0 x, w1 y (28.4), w2 z (16.16 depth), w3 color R 23:16, G 15:8, B 7:0 (premultiplied), 31:24 reserved, 0 |
| index stream | | u8 or u16 indices, mode TRIANGLES, TRIANGLE_STRIP or TRIANGLE_FAN. Face records (TRIANGLES). Or no index stream (`glDrawArrays`: first, count) |

- **A5 (invalid vertex):** an invalid output vertex has x = 0x80000000 and y = the reason: 1 w <= 0, 2 in front of the near plane, 3 outside the guard band.
- Two-sided vertex light: the V-pass writes a second OUT16 bank with the back colors (directly after the front bank). The F-pass selects the bank by the sign of the determinant.
- sgpuGL converts the GL arrays of each draw call into PNC32 records (`sgl_xf_record`). The unit does not read GL strides and types.

### 5.4 Light model of the hardware

- Up to `G_XF_LIGHTS` directional lights, with color, diffuse plus ambient. The light vectors are in object space. The driver converts them for each draw call (section 4.5).
- For each light k: dk = min(0xFFFF, floor(max(0, n . L_k) / 2^14)), n and L_k in Q1.14.
- For each channel (amb, em and D_k are U2.14):
  - acc = amb 2^14 + sum dk D_k,
  - with color material acc = floor((acc cv 257 + 2^15) / 2^16),
  - v = em 2^14 + acc,
  - c = min(255, floor((v 255 + 2^27) / 2^28)).
- The model is valid for a modelview that is a rotation times a uniform scale times a translation. Other draw calls with light use the software path.
- With `G_XF_LIGHT_SPEC`, the specular term (directional lights, viewer at infinity) is in the unit. With `G_XF_LIGHT_FULL` the positional and spot lights are also in the unit. Without these options the draw call uses the software path. Two-sided light needs `G_XF_TWO_SIDE`.
- `sw/libsgpu/sgpu_xf.h` gives all steps (V-pass steps 1 to 7, F-pass).

### 5.5 Registers

`CAPS` (0x078) bit 7 is `G_HW_XFORM`. `CAPS2` (0x0BC) and the `XF_*` registers (0x200 to 0x278) are in
`ARCHITECTURE.md` section 7.10 and in `sgpu_list.h` (`SGPU_R_CAPS2`, `SGPU_R_XF_*`). `CAPS2` has: 7:0 coord_w,
11:8 lights, 12 light_v, 13 light_f, 14 light_spec, 15 cliplist, 16 two_side, 17 face_normal, 19:18 muls (0: 1, 1: 3,
2: 12), 20 lmuls (0: 1, 1: 3), 21 valpha, 22 zfunc, 23 clipx, 27:24 log2 vstore, 28 light_full, 29 alpha_test
(`sgpu_xf_caps2`, `sgpu_xf_hw_from_caps2`). Bit 13 (light_f) and bit 17 (face_normal) read 0.

### 5.6 Object descriptor

One descriptor for each draw call, 64 words (256 bytes), 64-byte aligned. `sgpu_xf_desc_pack` and
`sgpu_xf_desc_unpack` of `sgpu_xf.h` are the normative layout. The unit skips a descriptor with an error
(`SGPU_XF_DERR_*`, counter `XF_ERR`).

| Word | Bits | Field |
|---|---|---|
| 0 | 7:0 | flags `SGPU_XF_O_*`: vertex light, face light, color material, two-sided, face normal, front CW, cull back, cull front. The unit refuses the face light flag and the face normal flag: `XF_ERR` |
| 0 | 8 | EXT: the specular block (64 words) follows the descriptor (`G_XF_LIGHT_SPEC`) |
| 0 | 9 | EXT2: the block of positional and spot lights (128 words) follows at descriptor + 512 bytes (`G_XF_LIGHT_FULL`) |
| 0 | 10 | RASTER: words 53, 54 are raster fields, each ITRI gets a raster unit (`G_XF_RASTER`, at most 7 lights) |
| 0 | 11 | FOG: the fog words 40 .. 46 of the EXT block (`G_XF_FOG`, needs EXT, PNC32 records, no face light) |
| 0 | 13:12 | fog mode: 0 GL_LINEAR, 1 GL_EXP, 2 GL_EXP2 (`G_XF_FOG_EXP`, needs FOG), 3 reserved |
| 0 | 14 | COPY: a copy descriptor (`G_XF_COPY`): the unit copies word 59 units of 16 bytes from word 56 (64-byte aligned) to its output list. Only the words 0, 56, 59 and 62 have a value, all others are 0 |
| 0 | 15 | reserved, 0 |
| 0 | 17:16 | order mode: 0 constant, 1 base + face index, 2 base + depth key, 3 reserved |
| 0 | 19:18 | record type: 0 PNC32, 1 P16, 2 and 3 reserved |
| 0 | 21:20 | primitive mode: 0 TRIANGLES, 1 TRIANGLE_STRIP, 2 TRIANGLE_FAN, 3 reserved |
| 0 | 23:22 | index type: 0 none (`glDrawArrays`), 1 u8, 2 u16, 3 face records |
| 0 | 27:24 | number of lights (0 .. `G_XF_LIGHTS`) |
| 0 | 31:28 | depth key shift |
| 1 | 15:0, 31:16 | order base, order maximum |
| 2 | 7:0 | alpha of the object |
| 2 | 9:8 | source factor fs: 0 zero, 1 one (255), 2 a, 3 255 - a |
| 2 | 11:10 | A of the entries: 0 255, 1 0, 2 a, 3 255 - a |
| 2 | 14:12 | entry flags: 0 Z, 1 ZW, 2 G (G only if the three colors are not equal) |
| 2 | 17:15 | output bank (`G_HW_INDEX`) |
| 2 | 18 | clip behavior (`G_XF_CLIPLIST`): 1 clip cases go to the clip list |
| 2 | 19 | alpha of the vertex (`G_XF_VALPHA`) (`SGPU_XF_D2_VALPHA`) |
| 2 | 22:20 | depth function `SGPU_ZF_*` of the entries (`G_ZFUNC`, only with the entry flag Z) |
| 2 | 31:23 | reserved, 0 |
| 3 | 15:0, 31:16 | screen width and height of the visibility test |
| 4 .. 19 | | matrix rows X, Y, Z, W, 4 words each, S15.16 |
| 20, 21 | | ox, oy (28.4) |
| 22, 23 | | hx, hy (16.16) |
| 24 .. 27 | | dz0, dzs, dmin, dmax (section 4.10) |
| 28 .. 30 | | amb R, G, B and em R, G, B (U2.14, two for each word, low half first) |
| 31 | | color of P16 records, RGBA8888, not premultiplied |
| 32 .. 55 | | 8 lights, 3 words each: (L0, L1), (L2, D_R), (D_G, D_B), Q1.14 and U2.14 |
| 53 .. 55 | | with RASTER (in place of light 7): 53 bits 23:0 the TRAP continuation fields (logic 4:0, factor code 11:5, stencil 23:13, bit 12 is 0), 54 bits 26:0 the word 3 of TRI unit 0 (scissor 22:0, protected bytes 26:23), 55 = 0. The ITRI has the flag R (bit 16) and its raster unit {0xFF000000 \| w53, w54, 0, 0} follows. A triangle needs 2 output units |
| 56 | | address of the vertex records (64-byte aligned) |
| 57 | | number of vertex records |
| 58 | | address of the index stream (or the first vertex for `glDrawArrays`) |
| 59 | | number of indices (vertices, faces) |
| 60 | 15:0 | rebase: the bank index of OUT16 record 0 |
| 61 | | address of the OUT16 records of the object (16-byte aligned) |
| 62 | | address of the next descriptor (64-byte aligned, 0: the last object) |
| 63 | 15:0 | bias: record = index - bias |
| 63 | 31, 30:28, 27:20 | alpha test: enable, function, reference (`G_XF_ALPHA_TEST`) |

EXT block: w0 spec_mask, w1 shininess (16.16), then 3 words for each light k: w8+3k hx, hy, w9+3k hz, sR, w10+3k sG, sB,
w32, w33 the viewer axis (with EXT2). With FOG: w40 .. w43 the fog row (eye z = row · (x, y, z, 1), 16.16, the
arithmetic of a matrix row), w44 the fog color (R 7:0, G 15:8, B 23:16), w45 k (16:0), dsh (21:17, 0 .. 24) and sh (29:24),
w46 a. With FOG the EXT block does not need the vertex light flag. The V-pass fogs the colors of both sides after the
light and before the premultiplication: d = min(|e| >> dsh, 2^24 − 1), t = (d k) >> sh. GL_LINEAR f = clamp(a − t,
0, 256). GL_EXP and GL_EXP2 f = the entry min(t, 1023) of the fog table (bits 8:0 EXP: round(256 exp(−x)) with
x = (i + 0.5) 8 / 1024, bits 17:9 EXP2: round(256 exp(−x²)) with x = (i + 0.5) 4 / 1024, `sgpu_xf_fogtab.h` and
`sgpu_xf_fogtab_pkg.vhd` from `sw/tools/sgpu_xf_fogtab.c`, a is ignored). c = (256 fc + f (c − fc) + 128) >> 8
(`sgpu_xf_fog_f`, `sgpu_xf_fog_mix`). The driver puts the density into k and sh (`sgpu_xf_fog_exp`: the index is
density |z| 128 for EXP and density |z| 256 for EXP2). DERR_OPT: a fog mode other than 0 without `G_XF_FOG_EXP`,
DERR_COMB: a fog mode without FOG, DERR_RSV: mode 3. EXT2 block: 16 words for each light k: w0..2 p, w3..5 attenuation, w6 sx, sy, w7
sz and cut, w8 spot exponent, w9 bit 0 positional and bit 1 spot, w10, w11 ambient.

### 5.7 sgpuGL and the unit

sgpuGL (`sw/sgpugl/gl_backend_hw.c`) uses the unit only if all of these are true:

- `CAPS` has the bits `HW_XFORM`, `HW_INDEX`, `HW_SORT` and `HW_SETUP`.
- `CAPS2` is valid (coord_w 25 or 32, 1 to 8 lights, log2 vstore 4 to 15).
- The DDR window has space for a job region (2 × 8 MiB after the three list buffers of 32 MiB, `ARCHITECTURE.md` section 8.2, or 4 MiB each with the window of 32 MiB).

Otherwise it uses the software transform (`sgpu_xf.c` on the CPU). The same binary thus runs with and without the
unit. sgpuGL divides the CPU work between two threads (`SGPU_THREADS`). The environment variables are in section 9.

For each draw call, sgpuGL decides separately. A draw call takes the software path, and the frame counts the reason,
if one of these conditions is true:

| Reason | Condition |
|---|---|
| VIEW | the viewport or the scissor box is smaller than the screen (the unit has no screen clip rectangle, thus also scissor with `G_XF_RASTER`) |
| DEPTH_ORDER | the draw call uses the depth order (no Z buffer) |
| ORDER | an order in 0x1000 .. 0x3FFF after a depth order draw call, or an order that saturated |
| LIGHT | light outside the model of the unit: the CPU light model, a light that needs an option that `CAPS2` does not have (specular, positional or spot lights), more lights than `G_XF_LIGHTS`, no `G_XF_LIGHT_V`, two sides without `G_XF_TWO_SIDE`, or a descriptor that `sgpu_xf_desc_unpack` refuses |
| SETUP | the `CAPS` bits for the entry (TRI with Z and G) are not there |
| ARRAY | a vertex array of size 4 (x, y, z, w: the records have no w) |
| SIZE | more vertices than `G_XF_VSTORE`, a full bank (65534 records), or a list that can be larger than the list buffer |
| RANGE | a coordinate is outside the range of `G_XF_COORD_W` |
| ALPHA | the alpha of the vertices is not constant and the bitstream does not have the option for it (`G_XF_VALPHA`, `G_XF_ALPHA_TEST`) |
| (fall back) | protected bytes, logic op, stencil, factor code without `CAPS3` bit 19. Fog without bit 20, GL_EXP and GL_EXP2 without bit 21, or fog with a projective modelview. Texture, pattern, user clip plane, polygon offset without `CAPS3` bit 23 (counted as `fallback` of the frame, not as a reason of the unit) |
| CLIP | a corner of the bounding box (8 corners through `sgpu_xf_matrix`) has an input or matrix overflow, w < 2^20, z + w < 8 or w − z < 8, a value > 2^46, or the outcode GUARD, W, NEAR or FAR |
| MEM | the job region is full |

The back end does these steps for each frame:

1. It writes the job (descriptors, records, indices, the place of bank 7 for the OUT16 records) into the job region. With
   two regions it does this while the hardware works on the frame before. Indices from a buffer object are in the job
   once, also if several draw calls use them.
2. It copies the CPU entries of the frame to the start of the unsorted list.
3. It sets `VB_*` (bank 7), `SORT_*`, `XF_JOB`, `XF_OUT` = `SORT_SRC` + 16 × CPU units and `XF_OUT_LEN`.
4. It starts the job with chain (`XF_CTRL` = 3).

The sort refuses a list whose expanded units are more than `SORT_LEN`. Thus the back end drops a frame if CPU units +
Σ triangles × (3 + Z + 3 G) + 1 is more than the list buffer (262,144 units with 4 MiB, 1,048,576 with 16 MiB, 2,097,152 with 32 MiB). The
list of the hardware path is bit-identical to the list of the software path, with one exception: equal orders. The
CPU entries are before the ITRI units in the unsorted list. Thus two entries with the same order and the same y0 can
change their sequence. The back end prevents this for the normal orders. For a depth order draw call (0x1000 + key)
after a draw call of the unit with an order in the same range, it counts a "tie frame".

Environment: `SGPU_BACKEND` not set: automatic. `sw`: software transform on the SGPU. `hw`: the unit (a message and the software transform if the unit is not there). `hwsim`: host back end with the job model and the sort model, compares each frame with the software path. `ref`, `null` as before. `SGPU_XF=0`: do not use the unit. `SGPU_XF_COMPARE=1`: also make the software list and compare the sorted list of the hardware with it. `SGPU_XF_DUMP=NAME%d` and `SGPU_XF_DUMP_FRAMES=FIRST,COUNT` (hwsim) write the frames as test bench input (`tb_sgpu_xf_sys`). `SGPU_VERBOSE` prints the counters of each frame and the totals.

The descriptor uses bank 7 (`VB_BASE` 7, `VB_LIMIT` 7), order mode constant (draw call order) or base + face index (order for each primitive), and bias = the lowest index of the draw call.

### 5.8 Rules and limits

| # | Item | Rule or limit |
|---|---|---|
| D1 | Equal orders | The CPU entries are before the ITRI units in the unsorted list. Two entries with the same order and the same y0 can thus change their sequence. sgpuGL gives no draw call with an order in 0x1000 .. 0x3FFF (the depth order) to the unit after a depth order draw call in the context. If a depth order draw call comes after such a draw call of the unit in a frame, the frame is a "tie frame" (counted, hwsim compares it but does not count it as a difference). In all tests: 0 tie frames. |
| D2 | Job region | one buffer of 8 MiB, not a double buffer: the back end waits until the last job is done before it writes the next job. |
| D3 | CRC check | with a job and without `SGPU_XF_COMPARE`, the CRC reference is the sorted list that the hardware wrote (read back). Thus the CRC then does not check the transform and the light. `SGPU_XF_COMPARE=1` checks them. |
| D4 | Entry flags | the ITRI flags are Z = bit 17, G = bit 18, ZW = bit 19 of word 0 (as `sgpu_list.h`). |
| D5 | List size | the sort refuses a list whose expanded units are more than `SORT_LEN`. The back end drops a frame if the CPU units plus the most expanded units (3 + Z + 3 G for each triangle) plus END are more than the list buffer (262,144 units with 4 MiB, 1,048,576 with 16 MiB: map 1 of 80 MiB, `SGPU_LIST_MIB`). |
| D6 | Not implemented | face normal (no RTL), `XF_CTRL` bit 3 (resume). |
| D7 | CAPS2 | bits 19:18 encode `G_XF_MULS` 1, 3, 12, bit 20 `G_XF_LMULS` 1, 3, bits 27:24 log2 `G_XF_VSTORE`. |
| D8 | Registers | `XF_IDX_BAD` (0x254), `XF_LOST` (0x258), `XF_OBJECTS` (0x25C), `XF_VCLKS` (0x260), `XF_FCLKS` (0x264), `IRQ` bit 2. |
| D10 | Descriptor layout | word 0 flags are 7:0 (15:8 reserved), word 0 index type 3 = face records, word 3 = screen width and height, word 31 = color of P16 records, word 60 = rebase (bank index of record 0), word 63 = bias, word 56, 61, 62 are byte addresses with the alignment of the table. |
| D11 | Use by sgpuGL | sgpuGL writes PNC32 records. The records of buffer objects stay in a ring (`SGPU_XF_CACHE`). A draw call that the driver cuts into leaves of 32 triangles has its records and indices in the ring too, as long as the vertices and the visible leaves stay the same (`SGPU_MESH_KEEP`, from the second use on). The others are written for each draw call. It uses vertex light only, and no P16 records, no face records. |
| D9 | AXI | the unit shares the AXI master of the list sort (bus switch in `sgpu_core`). It can send W beats before the AW of the same burst (allowed by AXI4). |
| X6 | `glDepthFunc(GL_LEQUAL)` | with `G_ZFUNC` exact, else used as `GL_LESS` and counted. |
| X7 | Specular, positional and spot lights | in the unit with `G_XF_LIGHT_SPEC` and `G_XF_LIGHT_FULL`, else software path. |

## 6. Deviations from OpenGL ES 1.1

| Item | sgpuGL | Kind |
|---|---|---|
| Textures, stencil, logic operation, multisample, dither | accepted, no effect, counted | deviation |
| Points and lines | expanded quads (section 4.7) | approximation |
| Fog | vertex RGB, flat fog on flat primitives | approximation |
| User clip plane | one plane, fixed-point eye equation | CPU |
| Point sprites, point size array, matrix palette, paletted textures | not present | deviation |
| Blend factors | 16 pairs exact in R, G, B, others counted (section 4.8) | deviation |
| Destination alpha | not GL alpha (the coverage over the video in the overlay configuration) | deviation |
| Alpha with smooth shading | flat (the alpha of the last vertex), R, G, B are interpolated | deviation |
| Alpha test | one decision for each primitive | exact within the flat alpha |
| `glDepthFunc` | exact with `G_ZFUNC`. Without it: LESS, NEVER exact, ALWAYS without Z write, others as LESS, counted | exact or deviation |
| `glPolygonOffsetx` | CPU bias, vertex saturation | approximation |
| `glColorMask` | partial masks with `G_COLOR_MASK`. Overlay alpha is coverage | conditional |
| `glClear` of the depth in a frame | requires `G_ZFUNC`, section 4.9 | conditional |
| `glReadPixels` | renders the current list with `sgpu_ref`, without the video input, only RGBA, UNSIGNED_BYTE | substitute |
| Perspective-correct color | screen-linear (allowed by section 3.5.1) | no deviation |
| Depth | affine plane, 16 bits, margin 1 | small deviation |
| Draw order at equal depth | (y0, list position) inside a shared order | small deviation |
| Near and far clip | exact (CPU clip) | exact |
| Fixed point | as section 2.1.1 with 32-bit coordinates | exact within the bounds |
| Float API | build switch, values are rounded to GLfixed | Common-Lite is the base |
| Overload | counters and the extension `GL_SGPU_frame_stats` | addition |

## 7. Files

| File | Content |
|---|---|
| `sw/libsgpu/sgpu_xf.c`, `sgpu_xf.h` | fixed-point model of the transform and light unit (V-pass, F-pass) |
| `sw/sgpugl/sgpugl.h` | public header of sgpuGL (includes `GLES/gl.h`, `EGL/egl.h`), the extension, the environment |
| `sw/sgpugl/gl_internal.h` | the state of a context |
| `sw/sgpugl/gl_matrix.c` | fixed-point helpers, CORDIC, matrix stacks |
| `sw/sgpugl/gl_state.c` | state calls, queries, buffer objects, stubs |
| `sw/sgpugl/gl_light.c` | light: hardware model setup and the full model |
| `sw/sgpugl/gl_draw.c` | draw path, blend map, order rule, entries, clear, frame, `glReadPixels` |
| `sw/sgpugl/gl_clip.c`, `gl_clip.h` | CPU clip |
| `sw/sgpugl/gl_float.c` | float API (`SGPUGL_FLOAT_API`) |
| `sw/sgpugl/gl_backend.h`, `gl_backend.c`, `gl_backend_sw.c` | back end interface, back ends `ref`, `null`, `sw` (with the unit: job, registers, compare) |
| `sw/sgpugl/gl_backend_hw.c`, `gl_backend_hw.h` | the HW path (section 5.7): the decision for each draw call, the descriptors, the job region, the compare, the host back end `hwsim` |
| `sw/sgpugl/sgpu_egl.c` | EGL subset |
| `sw/ext/khronos/` | Khronos headers and licenses |
| `sw/tools/sgpu_xf_check.c`, `sgpu_xf_vec.c` | tests and test vectors of `sgpu_xf` |
| `sw/tools/sgpugl_check.c` | tests of sgpuGL |
| `sw/tools/sgpugl_xf_check.c` | random scenes through the HW path (`hwsim`) against the software path |
| `sw/tools/sgpu_xf_hwvec.c` | vectors of the RTL test benches of `G_HW_XFORM` |
| `sw/build.sh` | build for the host and the ARM board |

## 8. Tests

| Test | What it checks | Result |
|---|---|---|
| `sgpu_xf_check -w 32` and `-w 25` | 1 million random vertices against double (position <= 1/16 pixel in the domain, color +-1), exact matrix, limits (w near 0, near plane, guard band, saturation counters), F-pass rules, face normal, premultiplication. Hash of all results | PASS. Hash 32 bits `de84521622ed2c49`, 25 bits `3ad49391ef92a038`, the same on the host (x86-64) and the board (Cortex-A9) |
| mutations of `sgpu_xf.c` (`SGPU_XF_MUTATION` 1 .. 13, `sw/build.sh host check`) | the check finds each mutation | 13 of 13 found |
| `sgpugl_check` | a queries and default state, b error codes, c matrices against double, d table 2.10, e cull, f blend map, g order rule, h depth test, i light against the GL equation, j clip water tight, k CAPS fall backs. T point parameters (defaults, errors, queries, 20 sizes and 5 perspective points against the formula of section 3.3) | PASS (6074 checks). Modelview max 7.38 LSB x max(1, \|M\|), frustum and ortho 0.50 LSB, blend and light max difference 1, clip: 0 holes and 0 double pixels in 1212565 pixels. The same result on the host and the board |
| `sgpugl_xf_check` (`build.sh host check`: `-n 100`) | random scenes (40 draw calls for each frame, random GL states: matrices, light, cull, blend, depth, arrays, index types, modes) through the HW path with `hwsim`: the sorted list against the software path, 6 `CAPS`/`CAPS2` configurations (all options, smaller units with 25 bits and 3 lights, no TRI Z/G, no Z-buffer, no Gouraud) × 4 seeds, 200 frames each. Also 1500 and 2000 draw calls for each frame (order fall back) | PASS: 0 frames differ, 0 tie frames |
| C mutations of the HW path | 24 mutations of `gl_backend_hw.c`, `gl_draw.c` (records) and the job model, with `sgpugl_xf_check` | 24 of 24 found |
| board (`SGPU_CRC_FRAME`, `SGPU_XF_COMPARE`) | `CRC_OUT` of the shown frame against the CRC of the `sgpu_ref` render of the same list, and the lists of the hardware against the software path in each frame | [PERFORMANCE.md](PERFORMANCE.md) |

## 9. Build

```
sw/build.sh host [lib|xf|gl|gltest|gltest_mesa|check|all]
G=<compiler prefix> ARM_CPU=<cpu> sw/build.sh arm [targets]
```

- `OUT` selects the output directory. `NO_HW=1` builds without the `sw` back end, `NO_FLOAT=1` without the float API.
- The flags include `-ffp-contract=off`. The library uses integer arithmetic for all results that go to the list. The float API only rounds the input.

### Environment of the driver

| Variable | Function |
|---|---|
| `SGPU_BACKEND` | not set: the SGPU if the UIO device opens, else `ref`. `hw`, `sw` (CPU transform on the SGPU), `ref`, `null`, `hwsim` (host model of the unit, compares each frame) |
| `SGPU_XF=0` | do not use the transform and light unit |
| `SGPU_XF_COMPARE=1` | also make the software list and compare each frame |
| `SGPU_STRICT=1` | reject a frame with unsupported GL state |
| `SGPU_THREADS=n` | CPU threads of the driver (default 2, or 1 with one online CPU) |
| `SGPU_ASYNC=0` | no overlap of CPU and hardware |
| `SGPU_FRONT=0` | keep the sequence of the program. Default: opaque draw calls with `GL_LESS` and depth write go front to back (ARCHITECTURE.md 16.4). Off with `SGPU_XF_COMPARE=1`. `SGPU_FRONT=2`: also with the compare (tests) |
| `SGPU_WALK_LIMIT=n` | register `WALK_LIMIT` (`G_LATE_LIMIT`): active objects of a line while the line walker is late (default 1024, 0: no limit) |
| `SGPU_LINE_SKIP=0` | `WALK_LIMIT` bit 16 off (`G_LINE_SKIP`): no jump of the list fetcher. Default: on |
| `SGPU_BANDS=n` | depth bands of a draw call that the near plane cuts, for each factor of 2 of the distance: 0 (off), 1, 2, 4, 8. Default: 2 with `G_LINE_SKIP`, else 0 (ARCHITECTURE.md 16.4) |
| `SGPU_XF_COPY=0` | no copy descriptors (`G_XF_COPY`): all entries of the CPU are in front of the output of the unit |
| `SGPU_XF_PORT=0` | with `G_XF_PORT` in the bitstream: a job waits for the sort of the frame before, as without it |
| `SGPU_XF_JOBS=1` | one job region of the transform unit (default 2, if the list memory has room: the CPU writes a job while the hardware works on the one before) |
| `SGPU_XF_CACHE=0`, `SGPU_XF_CACHE_BYTES`, `SGPU_XF_FAST=0`, `SGPU_XF_SPLIT=0`, `SGPU_XF_BANKS=n`, `SGPU_THREADS_MIN=n`, `SGPU_HWSORT=0`, `SGPU_HWSIM_CLIP_LEN`, `SGPU_LIST_MIB=n` | switches for tests |
| `SGPU_CRC_FRAME=n` | check `CRC_OUT` of frame n against the reference renderer |
| `SGPU_CAPS`, `SGPU_CAPS2` | `ref`, `null`, `hwsim`: the modelled bitstream. `sw`, `hw`: AND mask on the capabilities |
| `SGPU_REF_SIZE`, `SGPU_REF_OUT`, `SGPU_REF_FRAMES`, `SGPU_LIST_OUT`, `SGPU_XF_DUMP`, `SGPU_XF_DUMP_FRAMES` | sizes and files of the `ref` and `hwsim` back ends |
| `SGPU_VERBOSE` | messages and counters on stderr |
