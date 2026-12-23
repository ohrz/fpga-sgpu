# SGPU architecture

This file describes the hardware design of the Simple GPU (SGPU). The RTL decides: if this file and the RTL do not
agree, the RTL is correct. The options are in [OPTIONS.md](OPTIONS.md), the measured values in
[PERFORMANCE.md](PERFORMANCE.md). Paths are relative to `firmware/common/sgpu/`.

RTL and C comments cite the section numbers. For this reason some numbers are not used.

## 1. Purpose

The SGPU is a small fixed-function GPU for FPGAs. It draws triangles over a continuous video stream.

```
video in -> SGPU (render one line ahead, blend) -> video out
```

The SGPU has no frame buffer for color or depth (exception: the optional write-back mode at overload, section 23). It
renders each line a few lines before the video output needs it. The video stream has the highest priority. The SGPU never stops or changes the video timing.

The application interface is the sgpuGL triangle profile, a subset of OpenGL ES 1.1 Common-Lite and EGL 1.4
(`GL_PROFILE.md`). The SGPU is not a general-purpose GPU. It is a deterministic real-time overlay engine.

## 2. Requirements and design principles

| ID | Requirement |
|---|---|
| R1 | No frame buffer and no full Z buffer on the FPGA. DDR holds vertices, jobs and display lists. Exception: finished pictures with `G_WRITE_BACK` (section 23) |
| R2 | Line buffers only: 4 color lines (`G_FOUR_LINES`) and 2 Z16 lines for each channel |
| R3 | Low LUT, FF, DSP and BRAM use. A generic removes each optional function |
| R4 | A small and constant video latency (7 pixel clocks, 11 with the HUD) |
| R5 | The video continues without interruption, also during an overload |
| R7 | 3D triangles: transform, projection, light, flat and Gouraud color, correct visibility with Z16 |
| R8 | Control from a Linux application through UIO |
| R11 | No DDR access in the pixel path (not in the write-back mode, section 23) |
| R12 | Portable VHDL-2008 RTL without vendor primitives in the core |
| R13 | During an overload, the SGPU drops graphics in a controlled way and counts the drops |

Design principles:

1. Store objects and lists, not images. The only exception is the write-back mode of section 23.
   It is an option, it is off after a reset, and the driver uses it only at overload.
2. Compute once for each object. Use additions for each line.
3. Keep the pixel engine small, deterministic and independent of the content.
4. Let Linux do the work without a line deadline. Let the FPGA do the work with a line deadline.
5. Never stop the video stream. Drop graphics and count the drops.
6. Measure each important value on the hardware (counters, CRC).
7. Remove each unused function with a generic. The RTL contains only general functions, no scene-specific rules.

## 3. Platform

### 3.1 Zybo Z7-20

| Parameter | Value |
|---|---|
| FPGA | XC7Z020-1 (Zynq-7000), 53200 LUT, 140 BRAM36, 220 DSP48E1 |
| Processor, OS | 2 × Cortex-A9, Ubuntu 24.04 |
| Video format | 1920×1080p60, 1 pixel for each clock (`G_PPC` = 1). The design is built for a pixel clock of 148.5 MHz (2200 × 1125). Linux sets 133.32 MHz with a short blanking (2000 × 1111, `hdmi-mode`): the serial clock of 742.5 MHz is above the limit of the −1 device |
| Core clock | 150 MHz: registers, list path, geometry, fill |
| Video source | the Linux DRM display (frame buffer read and VTC in DDR) on the local pixel clock |
| HDMI output | `rgb2dvi`, TMDS through SelectIO |
| Pixel format | RGB888 video, overlay ARGB8888 premultiplied |
| Channels | 1 |

### 3.2 ZCU106

| Parameter | Value |
|---|---|
| FPGA | XCZU7EV-2 (Zynq UltraScale+), 230400 LUT, 312 BRAM36, 96 URAM, 1728 DSP48E2 |
| Processor, OS | 4 × Cortex-A53 (64-bit programs), Linux |
| Video format | 1920×1080p60 (2200 × 1125 at 148.5 MHz), 1 pixel for each clock |
| Core clock | 333 MHz: list path, geometry, fill. The register path has 100 MHz |
| Video source | a black picture from `sgpu_axi_video`. There is no Linux display |
| HDMI output | `zcu106_hdmi_tx`: TMDS through three GTH lanes, pixel clock from the Si5324. The FPGA configures the Si5324 and the DP159 through I2C |
| List memory | 160 MiB of CMA from the driver `sgpu_uio` |
| Memory ports | transform unit and list fetch on HP1, list sort on HP3, 64 bits. The device tree sets the port widths |

### 3.3 KR260

| Parameter | Value |
|---|---|
| FPGA | XCK26-2LV (Kria K26, Zynq UltraScale+), 117120 LUT, 144 BRAM36, 64 URAM, 1248 DSP48E2 |
| Processor, OS | 4 × Cortex-A53 (64-bit programs), Linux |
| Video format | 1920×1080p60 (2200 × 1125 at 148.5 MHz), 1 pixel for each clock |
| Core clock | 275 MHz. The register path has half of it |
| Video source | a black picture from `sgpu_axi_video` |
| Video output | the DisplayPort of the processor system. `kr260_dp_live` gives the picture to its live video input, and the program `dp-live` changes the source from the Linux frame buffer to this input |
| List memory | 160 MiB of CMA from the driver `sgpu_uio` |
| Memory ports | transform unit and list fetch on HP2, list sort on HP3, 64 bits. The device tree sets the port widths |

### 3.4 RK7100

| Parameter | Value |
|---|---|
| FPGA | XC7Z100-2 (Zynq-7000), 277400 LUT, 755 BRAM36, 2020 DSP48E1 |
| Processor, OS | 2 × Cortex-A9 at 800 MHz (32-bit programs), Linux |
| Video format | 1920×1080p60 (2200 × 1125 at 148.5 MHz), 1 pixel for each clock |
| Core clock | 240 MHz. The register path has half of it |
| Video source | a black picture from `sgpu_axi_video`. `sgpu_axi3_video` gives its memory ports AXI3 for the Zynq-7000 |
| HDMI output | the ADV7511 of the board, 24-bit RGB. The program `adv7511` sets the chip through I2C |
| List memory | 160 MiB of CMA from the driver `sgpu_uio` |
| Memory ports | transform unit and list fetch on HP2, list sort on HP3, 64 bits |

The video transmitter is not part of the portable core. The core gets a video stream and gives
a video stream. The SGPU does not store the input video.

## 4. Overview and data path

The CPU prepares all work without a line deadline. The FPGA does all work with a line deadline.

```
 Cortex-A9: application -> sgpuGL (sw/sgpugl) -> libsgpu (sw/libsgpu)
     |  UIO map 0: registers (sgpu_axil_regs)      UIO map 1 (/dev/mem, write-combined): DDR window
     v
 DDR window: vertex records, object descriptors, unsorted list U, sorted lists S0 and S1
     |  m_sort_axi_* (AXI4 read and write, 64 bits)
     v
 [sgpu_xf_seq]  transform and light unit                G_HW_XFORM, G_XF_*         section 7.10
     V-pass (sgpu_xf_vpass, sgpu_xf_light)  -> OUT16 records (vertex bank 7)
     F-pass (sgpu_xf_fpass)                 -> ITRI entries in U
     |  chain (XF_CTRL bit 1); CPU entries (TRI, TRAP, RECT) are also in U
     v
 [sgpu_list_sort + sgpu_list_expand]  sort by (y0, order), ITRI -> TRI
                                                        G_HW_SORT, G_HW_INDEX      sections 7.7, 7.9
     |  writes S0 or S1, commit = LIST_NEXT + COMMIT, swap at the frame start
     v  m_axi_* (AXI4 read, 64 bits)
 [sgpu_list_fetch]   entries in slots of 128 bits       G_HW_SETUP, G_ZBUFFER, G_GOURAUD, G_ZFUNC   7.2, 7.5
     v
 [sgpu_tri_setup]    TRI -> TRAP with S, Z, G units     G_HW_SETUP, G_SETUP_FAST, G_SETUP_STREAM   7.6
     v
 [sgpu_line_walker]  active list, edge walk, planes     G_MAX_ACTIVE, G_FOUR_LINES section 7.3
     v  spans
 [sgpu_fill_unit]    Z test, blend "over", Gouraud      G_FILL_W, G_Z_FORWARD(_2), G_SPLIT_COLOR,
     |   <-> [sgpu_zbuf] 2 lines Z16                    G_COLOR_HOLD, G_ZBUFFER, G_Z_PACKED  sections 11, 12
     v
 [sgpu_line_buffer]  4 lines ARGB8888 (sgpu_lb_ram)     G_SPLIT_COLOR, G_FOUR_LINES section 8.1
 ======== core clock 150 MHz  |  pixel clock 148.5 MHz (the RAM is the clock crossing) ========
     v
 [sgpu_pixel_engine] timing, blend over the video, CRC  (sgpu_video_timing, sgpu_blend, sgpu_crc32)  section 9
     v
 [sgpu_hud_overlay]  2-bit mask after the blend         G_HUD                      section 9.1
     v
 HDMI output (rgb2dvi in the board wrapper)
```

Without `G_HW_XFORM`, the CPU writes TRI or TRAP entries into U (the software path, section 13.2). The CPU also does
this for a draw call that the unit cannot do. Without `G_HW_SORT`, the CPU sorts the list and writes `LIST_NEXT` directly.

With `G_XF_PORT` the unit has its own port `m_xf_axi_*`, and with `G_XF_SHARE` the list fetcher reads through this
port too (`sgpu_axi_rd_share`, section 7.10). The Zybo uses both: the unit and the fetcher on HP2, the
list sort on HP3, the frame buffer of Linux on HP0. `m_axi_*` then has no transaction.

The top level is `rtl/top/sgpu_core.vhd`. It has one channel. Its generics and their checks (assertions) are there.
The SGPU renders each line into a small line buffer.

1. At the end of line y, the pixel engine requests line y + n (n = 4 with `G_FOUR_LINES`, else 2). The geometry part
   then makes the spans of that line.
2. The fill unit writes these spans into a free bank of the line buffer.
3. The pixel engine reads the bank of line y, blends it over the video and clears it.

The line buffer contains premultiplied ARGB. A second buffer of two lines contains the depth (Z16).

Reasons for the line buffer (compared with a span resolver or a pixel engine with K layers):

1. The pixel engine is very small and the same for each content.
2. The scanline Z buffer solves crossing triangles exactly.
3. The dual-clock BRAM of the line buffer is also the clock domain crossing.
4. The PPC value changes only the read width of the line buffer.

Cost: the fill time increases with the pixels × the overdraw. The fill width `G_FILL_W` sets this limit (section 16.3).

## 7. Display list and line generation

### 7.1 Span

A span is the fill command of one object on one line. The line walker sends it to the fill unit.

| Field | Meaning |
|---|---|
| `x0`, `x1` | first pixel (inclusive) and end pixel (exclusive), clipped to the line |
| color | ARGB8888, premultiplied |
| flags z, zw, g | Z test, Z write, Gouraud color (with `G_ZBUFFER`, `G_GOURAUD`) |
| depth function | 3 bits (with `G_ZFUNC`) |
| protected bytes | 4 bits ARGB (`G_COLOR_MASK`), 1 keeps the destination |
| planes | the value P at the first pixel of the start word and the change px for each pixel: Z, R, G, B |

The span FIFO of the walker holds the base fields. The plane fields are in a separate LUT RAM FIFO.

### 7.2 Display list and list fetcher

The display list is in DDR. It is a sequence of 16-byte units, sorted by the first line `y0` and then by `order`
(16 bits, a lower order is drawn first). For the same order, the earlier entry is drawn first. Section 7.5 has the
format. `sgpu_list_build` (CPU) or `sgpu_list_sort` (hardware) makes the sorted list.

**Double buffer.** The SGPU has two list pointers: `LIST_ACTIVE` and `LIST_NEXT`. Linux (or the list sort) writes
`LIST_NEXT` and sets `COMMIT`. At the next frame start, the SGPU copies `LIST_NEXT` to `LIST_ACTIVE`. Thus a frame
always uses one complete list. The swap interrupt tells Linux that the old buffer is free.

**`sgpu_list_fetch`.** The list fetcher is an AXI4 read master with one ID and INCR bursts of up to 16 beats. The
bursts are also correct for AXI3 (the HP ports of the Zynq-7000). A burst does not cross a 128-byte boundary (64-bit bus). The list
base must be 16-byte aligned. Rules:

- The fetcher starts a burst only if its FIFO of 64 units has space for all open bursts (at most 4). Thus `rready` is
  always 1.
- The frame start of the walker swaps the list pointers (if a commit waits) and starts the list again. The
  fetcher discards the data of all bursts that are open at the frame start.
- A list starts only at the event of line 0. A change of `CTRL.list` in a frame takes effect at the next line 0.
- End of the list: the END entry, or `LIST_MAX` units (0: no limit). The END entry stays at the head of the output.
  After the end, the fetcher reads no new bursts.
- The fetcher writes each unit of an entry directly into its slot of the output buffer (2 entries). A slot of an
  option that is off is skipped (section 7.5). The walker reads one entry in each clock.
- A read response other than OKAY increments `LIST_RERR`. The fetcher uses the data.
- Measured rate (simulation, slave without wait states): 4000 RECT entries in 8510 clocks, about 2 beats for each
  unit. The limit is the walker and the fill unit, not the list fetch.

### 7.3 Active object list (`sgpu_line_walker`)

For each line event (line n, bank b), the line walker does these steps:

1. It reads the active array (the objects of the lines before) and the new entries with y0 ≤ n from the fetcher.
2. It merges the two streams by `order`. For the same order, the active object comes first. Thus the draw order
   stays correct without a sort.
3. For each object that covers line n, it sends one span to the fill unit.
4. It writes each object that continues into the other array, with the edge values of line n + 1 (DDA).
5. When the fill unit is idle, it sends `done` (n, b).

The two arrays are one block RAM (the address MSB selects the array). The walker reads the active array into a
prefetch FIFO, thus the merge compares registers. It takes one object in each clock. The pipeline has these stages:

| Stage | Work |
|---|---|
| merge | the active object or the new entry with the lower order |
| P | y test, ceil of the edge values, DDA add |
| Q | clip, span test, write of the active array |
| R | span FIFO write |
| S, T, U | only with Z or G: `p0 + px * xw + py * y` at the first pixel `xw` of the start word (2 DSP products for each plane) |

| Parameter | Production value |
|---|---|
| `G_MAX_ACTIVE` | 2048 objects (`CAPS` bits 31:16) |
| Array word | 658 bits without the raster options (189 base, 4 flags, 78 switch unit, 3 depth function, 96 Z plane, 288 color planes). The options of the Zybo add fields |
| Memory | 2 × 2048 × 658 bits. A power of 2 uses one RAM |

A RECT goes into the array word as a TRAP: xl = x0 × 2^16, xr = x1 × 2^16, dxl = dxr = 0.

Rules:

- The merge waits while the fetcher has no entry at its head, because a later entry can have a lower `order`.
- The first line event of a frame clears the active list and starts the list again. This event has line 0 or a
  line number less than the last one (section 8.1).
- If the array is full, the walker drops the objects after the first `G_MAX_ACTIVE` objects in draw order (the top
  objects). The objects are still drawn on the current line. `WALK_DROP` counts each drop.
- Missing line events are no problem for the y test. The walker compares `y1` with the line number.
- A line without a walk (a missing line event, or a request that was dropped because the walker was late) gets a walk
  without spans and without `done` before the next line starts, from line 0 in a new frame. Thus the merge by `order`,
  the edge walk and the edge switch at `ym` see each line of the frame, and the lines after an overload are correct.
  Such a walk takes about one clock for each active object.
- Line abort, the limit of the array while the walker is late (`G_LATE_LIMIT`) and the jump to the next line when the
  array is full (`G_LINE_SKIP`): section 16.4.

**`G_FOUR_LINES`.** The line event at the end of line y requests line y + 4. The walker keeps a queue of 4 requests.
A line must be complete before the third line event after its request. Thus a line can use more than one line time if
the lines before it used less. The average stays one line time. If the queue is full, the oldest request is dropped
and counted as an abort.

### 7.4 Rasterization rules

The fill rule is the top-left rule. Vertices have 4 fraction bits (28.4). A pixel is in a triangle if
its center is in it. The span of a trapezoid is `[ceil(xl - 0.5), ceil(xr - 0.5))`. Adjacent triangles have no gap
and no double pixel. The C reference renderer uses the same rule.

A TRAP entry has the edges `xl`, `xr` and their changes `dxl`, `dxr` for each line (16.16). An edge value is the
exact edge x at the center of line y0 minus 0.5, rounded up. Line y0 + k has `L = xl + k × dxl` and `R = xr + k × dxr` (32-bit wrap).
The span is `[ceil(L / 2^16), ceil(R / 2^16))`. The triangle setup (`sgpu_tri_setup_s` in `sw/libsgpu/sgpu_tri.c`
and `sgpu_tri_setup` in the RTL) uses these rules:

- Each edge uses only its two vertices (sorted by y, then x), with int64 floor and ceil divisions:
  lines `[ceil_div(ya - 8, 16), ceil_div(yb - 8, 16))`, `dx = floor_div((xb - xa) * 65536, yb - ya)`.
- The start value `X(n0)` is the exact edge x at the center of line n0 minus 0.5, rounded up to 16.16. Then
  `X(m) = X(n0) + (m - n0) * dx` (the hardware DDA).
- Thus two triangles that share an edge get the same span limit on each line.
- The setup rounds dx down. Thus a span limit is never right of the exact limit.
- The setup removes triangles with area 0, vertices outside -4096..8191 px, and triangles outside the screen (in x
  with a margin of 1 pixel). A trapezoid that starts above line 0 starts at line 0.

Measured (host check `make check-tri`): 161000 random triangles, 503 M pixels, 9254 pixels differ from an exact
edge-function rasterizer (1.8e-5), all at an edge. Normal meshes have no gap and no double pixel. Two very long edges
that meet at a small angle at a bottom vertex can give a double pixel. Stress meshes had 235 in 24 M pixels. 12 more
fraction bits for `dxl` and `dxr` remove this (open item O12).

**Clip.** sgpuGL removes objects outside the screen and clips at the near and far planes. The line walker clips each
span to the line width.

### 7.5 Format v3, options and CAPS (contract)

The normative format is in `sw/libsgpu/sgpu_list.h` (C) and `rtl/pkg/sgpu_list_pkg.vhd`. A unit has 4 words of 32
bits. Word 0 of unit 0 has the op in bits 31:24, the flags in bits 23:16 and y0 in bits 12:0. Word 1 has the order in
bits 31:16. Each unit after unit 0 has op `CONT` (0xFF).

| Op | Entry | Units |
|---|---|---|
| 0x00 | END | 1 |
| 0x01 | RECT: x0, x1, y0, y1, color | 1 |
| 0x02 | TRAP: unit 0, unit 1, [switch unit S], [Z unit], [3 G units] | 2 to 7 |
| 0x03 | TRI: order, flat color, flag CULL, 3 vertices in 28.4, [Z unit], [3 G units] | 3 to 7 |
| 0x04 | reserved (section 7.8) | – |
| 0x05 | ITRI: indexed triangle, expanded by the list sort (section 7.9) | 1 |
| 0x06 | reserved (section 7.8) | – |
| 0x07 | PTRI: packed triangle, made by the list sort or the CPU for the fetcher (`G_PACK_TRI`, section 7.9) | 2 to 4 |
| 0x08 | PFLAT: shorter packed triangle, made by the list sort for the fetcher (`G_PACK_FLAT`, section 7.9) | 2 to 3 |
| 0x0B | IFLAT: an ITRI that becomes a PFLAT, made by the transform unit for the list sort (`G_PACK_FLAT`) | 1 to 2 |
| 0xFF | CONT: each unit after unit 0 | – |

| Flag | Bit | Meaning |
|---|---|---|
| S | 16 | TRAP: edge switch unit |
| Z | 17 | TRAP: Z plane unit and Z test. TRI: Z unit with the vertex depths |
| G | 18 | TRAP: 3 color plane units. TRI: 3 vertex color units |
| ZW | 19 | TRAP and TRI: Z write (only with Z) |
| CULL | 20 | TRI: drop a clockwise triangle |
| depth function | 23:21 | with `G_ZFUNC` (`CAPS2` bit 22): `SGPU_ZF_*` 0 LESS, 1 LEQUAL, 2 EQUAL, 3 GREATER, 4 GEQUAL, 5 NOTEQUAL, 6 ALWAYS, 7 reserved (as LESS). Without the option the bits must be 0 |

With `G_COLOR_MASK`, TRAP word 0 bits 15:13 protect R, G, B and word 1
bit 13 protects A. Zero writes all channels. The fields do not change
the 13-bit coordinates. They are not defined for TRI, ITRI or RECT.
The option needs `G_ZFUNC`.
Dense walker entries use internal depth code 7 for Z disabled and map
incoming code 7 to LESS. This saves one bit (661 instead of 662).
Plane pools keep the separate Z enable for their address counters.

Unit contents:

- Switch unit: `ym`, side, `x3`, `dx3`. On line `ym` the edge of the side starts again with `x3` and changes by `dx3`
  for each line. One TRAP with S replaces the two trapezoids of a triangle. Thus a triangle needs one active object
  for all its lines.
- Planes: `P(x, y) = p0 + px × x + py × y`, 32-bit integer arithmetic with wrap. Z: `depth = P >> 16`. G: channel R,
  G, B = `clamp(P >> 16, 0, 255)` (arithmetic shift). The alpha comes from the flat color. Linux premultiplies the
  colors.
- TRI Z unit: words 1 to 3 are z0, z1, z2 (16.16, uint32). TRI G units: one for each channel R, G, B. Words 1 to 3
  have the channel of vertex 0, 1, 2 in bits 7:0 (premultiplied, bits 31:8 are ignored).
- `y0` of a TRI is the first line (the sort key, `sgpu_tri_entry`, `sgpu_tri_entry_zg`). The hardware result is
  `sgpu_tri_hw()`: the TRAP of `sgpu_tri_setup_s` with the Z and G units of `sgpu_trap_add_zg` and the planes of
  `sgpu_tri_planes`, bit-identical.
- Raster fields of a TRI (`CAPS3` bit 18 `SGPU_CAPS3_RASTER`: `G_HW_SETUP` and one of `G_BLEND_FULL`,
  `G_COLOR_MASK`, `G_LOGIC_OP`, `G_SCISSOR`, `G_STENCIL`): unit 0 word 3 bits 22:0 the scissor field (bit 22 enable,
  x0 10:0, x1 21:11), 26:23 the protected bytes (31:27 are 0). Unit 1 word 0 bits 23:0 the fields of the first TRAP
  continuation word (logic 4:0, factor code 11:5, stencil 23:13, bit 12, the texture, is not a raster field and the
  setup drops it). The setup copies them into its TRAP (`sgpu_tri_raster`, `sgpu_trap_set_raster`). A scissor with
  enable forces the switch unit (ym 0x1FFF if the triangle has no merge). Fields 0 give the TRAP of before. Without
  the bit the fields must be 0, and sgpuGL makes CPU TRAPs for such draw calls.
- Polygon offset of a TRI (`CAPS3` bit 22 `SGPU_CAPS3_POFS`: `G_POLY_OFFSET` with `G_HW_SETUP` and `G_ZBUFFER`):
  bits 23:0 of word 0 of the Z unit are the field (`sgpu_pofs_field`): 7:0 the factor F (signed 4.4), 23:8 the units U
  (signed, in Z16 steps). The setup adds b = floor(F · m / 16) + U · 65536 to p0 of the Z plane, with m =
  min(max(|px|, |py|), 2^24 − 1) of the plane, and limits b to [−zmin, 2^32 − 1 − zmax] of the three vertex depths
  (`sgpu_tri_pofs`, five clocks beside the plane stages). Thus no vertex leaves the depth range, and the slope stays
  exact. Field 0 gives the plane of before. Without the bit the field must be 0 (the list fetch drops the bits). An
  ITRI gives word 2 bits 23:0 of its raster unit (`SGPU_F_R`) to this field (`sgpu_ix_expand`, `sgpu_list_expand`).

**Options of `sgpu_core`.** Each option is a generic and is off by default. With all options off, the core is the
same as the core of format v2.

| Generic | Function | Work without the option |
|---|---|---|
| `G_HW_SETUP` | triangle setup in the hardware: TRI entries, TRAP with the switch unit | Linux makes TRAP entries (`sgpu_tri_setup`) |
| `G_ZBUFFER` | scanline Z buffer (2 lines Z16), TRAP with the Z unit | Linux sorts the triangles (painter's order) |
| `G_GOURAUD` | color planes for each pixel, TRAP with the G units | flat color for each triangle |
| `G_ZFUNC` | depth functions in bits 23:21 (needs `G_ZBUFFER`) | only LESS |

Rules for an option that is off:

| Entry | Behavior |
|---|---|
| TRAP with Z, without `G_ZBUFFER` | drawn without depth test and without Z write (the fetcher skips the Z unit) |
| TRAP with G, without `G_GOURAUD` | drawn with the flat color (the fetcher skips the G units) |
| TRAP with S, without `G_HW_SETUP` | dropped (all units), counter |
| TRI, without `G_HW_SETUP` | dropped (all units), counter |
| TRI with Z without `G_ZBUFFER`, or with G without `G_GOURAUD` | dropped, counter |

The counter is `LIST_UNSUP` (0x07C). An entry with a unit that is not `CONT` is dropped without a counter, and the
fetcher reads that unit as a new entry. An entry that `LIST_MAX` cuts is dropped and the list ends.

**Slots.** The list fetcher gives the walker one entry with a fixed slot layout for each configuration (`f_units`,
`f_unit_slot` of `sgpu_list_pkg`). The slots are: slot 0 = unit 0, slot 1 = unit 1, the switch slot (only with
`G_HW_SETUP`), the Z slot (only with `G_ZBUFFER`) and 3 G slots (only with `G_GOURAUD`). Thus an entry has 2 to 7
slots of 128 bits. The
flags of unit 0 are masked to the options of the configuration. `f_slot_mask` gives the bits that have a function.
The fetcher gives 0 in all other bits, thus these registers are constants.

**`CAPS` (0x078, read only).** It tells the options of the bitstream to the software (`sgpu_list.h`, `SGPU_CAPS_*`):

| Bits | Content |
|---|---|
| 0 | `G_HW_SETUP` |
| 1 | `G_ZBUFFER` |
| 2 | `G_GOURAUD` |
| 3 | `G_HW_SORT` (section 7.7) |
| 4 | TRI with Z or G (`G_HW_SETUP` and (`G_ZBUFFER` or `G_GOURAUD`)) |
| 5 | reserved, reads 0 |
| 6 | `G_HW_INDEX` (section 7.9) |
| 7 | `G_HW_XFORM` (section 7.10, options in `CAPS2`) |
| 11:8 | `G_FILL_W`, pixels for each fill word |
| 12 | reserved, reads 0 |
| 13 | `G_HUD` (section 9.1) |
| 14 | `G_ZBUFFER` and (`G_Z_FORWARD` or `G_Z_FORWARD_2`) |
| 15 | `G_HW_XFORM` and `G_XF_PROFILE` |
| 31:16 | `G_MAX_ACTIVE` |

The Zybo has `CAPS` = 0x0800E8DF. `FILL_OPAQUE` and `FILL_BLEND` count words, thus the fill rate in pixels is
words × `G_FILL_W` (`sgpu_caps_fill_w()`). With `G_FAST_CLEAR` a clear counts as one word. `VERSION` (0x004) is 0x00060000 (`C_SGPU_VERSION` in `sgpu_pkg`).

### 7.6 Hardware triangle setup (`sgpu_tri_setup`, option `G_HW_SETUP`)

The unit is between the list fetcher (port `i_*`) and the line walker (port `o_*`), with the handshake of the fetcher
on both sides. A TRI entry becomes the entry of `sgpu_tri_setup_s()` for the video size (`G_WIDTH`, `G_HEIGHT`). The
result is a TRAP (2 units), a TRAP with S (3 units) or nothing. The output is bit-identical to the C setup for all
inputs. Other entries pass unchanged and in order.

Design:

- Arithmetic. After the range check, each vertex coordinate is an 18-bit signed value. One division for each edge
  gives Q = floor(dx × 2^16 / dy) with the rest R, |Q| < 2^34. Then `dx = sat32(Q)` and
  `X(n0) = xa × 4096 − 0x8000 + c` with `k × Q = 16 q + f`, `M = f × dy + k × R`,
  `c = q + (M > 0) + (M > 16 dy)` (32-bit wrap). c uses the Q before the saturation.
- The start value at line y0 is `X(n0) + off × dx` with `off = max(0, −n0)` (at most 4096).
- The cull determinant is ± the determinant of the sorted vertices. Thus one determinant gives the cull test and the
  side of the middle vertex. One of three cases remains: TRAP with S, upper part, lower part.
- Pipeline of three stages with one entry in each stage:
  - F (6 clocks): range, flags, x reject, sort by (y, x), the determinant (DSP), line numbers, case, edge operands.
    A dropped TRI leaves here.
  - D (18 clocks): three radix-4 restoring dividers (`rtl/lib/sgpu_div_r4.vhd`), one for each edge, 17 steps of 2
    quotient bits.
  - P (14 clocks): Q, R, dx and X(n0) for the three edges through one data path. Then the left and the right start
    value (DSP) and the output entry.
- Output FIFO `rtl/lib/sgpu_bram_fifo.vhd`: block RAM of `G_DEPTH` (256) entries of `G_UNITS` × 128 bits, then the
  RAM output register and two output registers. `o_rd_i` does not go to the RAM address.
- END: the unit writes one copy of END after all entries before it and then reads nothing until `frame_i`.
  `frame_i` clears all stages and the FIFO.
- Counters: `TRI_IN` (0x084) counts the TRI entries. `TRI_DROP` (0x088) counts the dropped TRI entries (Z or G flag
  without the option, CULL, invalid, not visible). `TRI_Y0ERR` (0x08C) counts results with a wrong y0 (sort key).

Planes (`G_ZBUFFER` and `G_GOURAUD`): a TRI with Z or G also gets the Z unit and the 3 G units of `sgpu_tri_planes`.
The arithmetic is the same exact integer arithmetic.

- F (13 clocks for these TRI) computes for each plane (Z, R, G, B, one in each clock):
  - dv1, dv2 (33 bits) and 4 products with the vertex differences (DSP),
  - X and Y (53 bits) and N = X × 2^sh + (|A| >> 1) (sh 4 for Z, 20 for a color, 58 bits),
  - M = N, or not N for N < 0.
- For each group the quotient digits m = max(0, ceil((bitlen(OR of the M) − bitlen(|A|) + 1) / 2)).
- D: two groups of radix-4 dividers (`rtl/lib/sgpu_div_r4g.vhd`, Z: 2 × 56 bits, colors: 6 × 48 bits) with m steps.
  D takes max(17, mz, mc) + 1 clocks.
- P (in the 14 clocks): px, py, p0 = v0 + (px (8 − x0) + py (8 − y0) + 8)[35:4] (DSP).

Rate: one visible TRI in 18 clocks, a dropped TRI in 6 clocks, one other entry in each clock. A TRI with Z and G takes
18 clocks for typical scenes (model `sgpu_tri_vec -m`: D stage mean 18.27, 99 % 26, maximum 28).

**`G_SETUP_FAST`**: the edge dividers skip the leading quotient digits that are 0 (`sgpu_div_r4` generic
`G_STEPS`). F computes for each edge m = ceil((bitlen(|dx|) + 17 − bitlen(dy)) / 2), at least 12 (17 for dy = 0).
D then takes max(m of the edges, mz, mc) + 1 clocks, 13 for most triangles. F (14 clocks for a TRI with Z or G) and P
(14 clocks) are then the limit. Clocks for each triangle: `densetri` 18.0 → 14.1, `zgmeshtri` 18.0 → 14.3. The
output is the same entry for entry. A TRI with Z and G has 7 units (14 beats of the list read). Thus a setup faster
than 14 clocks has a use only with packed triangles (`G_PACK_TRI`, section 7.9: 6 beats).

**`G_SETUP_STREAM`** (default 0, a number N > 0 of plane dividers): `sgpu_tri_setup_stream` replaces `sgpu_tri_setup`.
The ports and the output are the same, bit for bit. It needs about 7 clocks for a TRI with Z and G with N = 6 and 8
clocks with N = 5. `G_SETUP_FAST` then has no effect, and `G_RECIP_PLANES` is not possible. There is no CAPS bit.

- The unit has no stages that hold one triangle. The edges and the planes of the triangles are two streams.
- F takes a TRI every 6 clocks. It sends up to 3 edges and up to 4 planes, one of each in a clock, into two FIFOs.
- Two rings of dividers (`rtl/lib/sgpu_div_ring.vhd`, 4 for the edges and N for the planes) take the divisions in turn.
  Each division has its own number of steps. The results have the same order as the operands.
- The edge pipeline and the plane pipeline behind the rings never stop. They write the results into distributed RAMs
  with 16 slots, one slot for each list entry. At most 7 TRI are in the unit.
- The output takes the slots in turn, when the entry is complete. A dropped TRI gives no output.
- An entry that is not a TRI sends its words through free clocks of the two pipelines (5 clocks).

The setup clears at the line 0 event (the frame start). Thus the TRI entries with y0 = 0 cannot start earlier. A dense
mesh at the top edge of the screen can make line 0 a partial line (section 16.4).

Tests: `sw/tools/sgpu_tri_vec.c` is a bit-accurate C model of the data path. It gives the same result as
`sgpu_tri_setup_s` and `sgpu_tri_cull` for 120 M random triangles in 12 classes. `tb/unit/geometry/tb_sgpu_tri_setup.vhd` runs random
TRI lists with random gaps and a random read of the walker model. The TRI test lists through the unit give exactly the
TRAP lists with S. Mutations of the RTL are found.

### 7.7 Hardware list sort (`sgpu_list_sort`, option `G_HW_SORT`)

**Task.** Linux (and the transform unit) write the entries of a frame unsorted. The unit sorts them by (y0, order),
stable. The result is bit-identical to `sgpu_list_build` of the kept entries. Without the option nothing changes.

**Method.** A counting sort (LSD radix) in DDR was selected. A sort in the fetcher or a sorting network needs the full
list on chip (more than the BRAM of the XC7Z020). A merge sort in DDR needs too much traffic.

1. Clear the counters (Y: `G_LINES` = `G_V_ACTIVE` bins, OL: order bits 7:0, OH: order bits 15:8).
2. Histogram pass: read the source to the first END or to `SORT_LEN` units. Count the units of each key. Check that
   the order fields do not decrease (`mono`). The sort drops an entry with y0 ≥ `G_LINES` or an entry cut by `SORT_LEN`
   (`SORT_DROP`). The walker never draws such an entry, thus the pixels stay the same.
3. Prefix sums of the counters (offsets in units).
4. Scatter passes: each entry goes as one write burst to its offset. `mono`: one pass on y0, source → destination.
   Else three stable passes: OL source → destination, OH destination → tmp, y0 tmp → destination.
5. Write one END unit at destination + K × 16 and wait for all write responses. Then commit the destination to the
   list fetcher (as `LIST_NEXT` and `COMMIT`).

The entry size comes from unit 0 (`unit_count`), as in the fetcher. The C model `sgpu_list_sort_ref` (`sgpu_tri.c`)
does the same steps. `sw/tools/sgpu_sort_gen -c` checks it against `sgpu_list_build`.

**AXI.** The AXI4 master `m_sort_axi_*` (read and write, 64 bits, `core_clk_i`) has these rules:

- Read bursts of ≤ 16 beats, no 128-byte crossing, ≤ 4 open bursts, `rready` = 1.
- Write: one burst for each entry (contiguous entries are merged up to 16 beats), split at 4 KiB, W only after its AW.
- At most 16 write bursts without a response, `bready` = 1. All outputs are registers.
- The SmartConnect of the board arbitrates between the fetcher and the sort port. The transform unit shares the sort
  port (section 7.10).
- `G_SORT_SLICE` (experiment, off, simulated only with `tb_sgpu_xf_sys`) adds register slices in R and W.

**Control.** A start (`SORT_CTRL` bit 0) waits while the fetcher has a commit pending. If `SORT_DST` is the active
list, the unit does not sort (refused). With `G_BOUND_OUTPUT` (on in `sgpu_core`), the unit also refuses a list whose
expanded units are more than `SORT_LEN`. While a sort waits or is busy, `STATUS.1` and `COMMIT.0` show a pending
commit. The program waits for the swap as with the CPU sort.

| Offset | Register | Content |
|---|---|---|
| 0x090 | `SORT_SRC` | 31:4 address of the unsorted list |
| 0x094 | `SORT_DST` | 31:4 address of the sorted list (`SORT_LEN` + 1 units) |
| 0x098 | `SORT_TMP` | 31:4 buffer of the order passes (`SORT_LEN` units, can be `SORT_SRC`) |
| 0x09C | `SORT_LEN` | 23:0 maximum units |
| 0x0A0 | `SORT_CTRL` | write: bit 0 start. read: 0 busy, 1 pending, 2 three passes, 3 refused, 15:8 AXI responses other than OKAY. With `G_XF_PORT` also 4 a sort was refused and 5 a start was lost (it came while a start waited), both until `CTRL` bit 8 |
| 0x0A4 | `SORT_UNITS` | units of the last sorted list (without END). With `G_XF_PORT` the value changes when a sort ends |
| 0x0A8 | `SORT_DROP` | entries that the last sort dropped |
| 0x0AC | `SORT_CLKS` | clocks from the start to the commit |

Without `G_HW_SORT` the registers read 0. `CAPS` bit 3 shows the option.

**List size.** `SORT_LEN`, the counters, the expander offsets and `SORT_UNITS` have 24 bits (2^24 − 1 units). The
list fetcher runs with `LIST_MAX` = 0 (no limit). The limit is the list buffer of sgpuGL in the DDR window (section
8.2). It has 32 MiB (2,097,151 units and END) with the window of 160 MiB, 16 MiB with 80 MiB, else 8 or 4 MiB. `SGPU_LIST_MIB`
sets it. At 1080p forest L3 needs about 626,000 sorted units, features L3 more than 1,048,575.

**Numbers (simulation, 150 MHz, slave model with random wait states).**

| Case | Clocks for each unit | Measured |
|---|---:|---|
| 1 pass | about 6 | 4826 units: 28964 clocks = 0.19 ms |
| 3 passes | about 12 | 4553 units: 52905 clocks = 0.35 ms |
 The clear and the
prefix sums add 2 × 720 clocks (measured at 720p). DDR traffic at 60 frames/s and 10000 units: 1 pass 29 MB/s, 3 passes
67 MB/s (< 6 % of the HP port). A large indexed list (300,078 expanded units) takes 11.5 clocks for each expanded unit
with random wait states, 6.2 without.

**Tests.** `tb_sgpu_list_sort` runs random lists from `sgpu_sort_gen`. The cases include entry sizes 1 to 7 units, END,
cut by `SORT_LEN`, y0 out of range, equal keys, a second start, refused and SLVERR. The AXI model checks
the burst rules.
`tb_sgpu_sort_sys`: `sgpu_core` with the sort, unsorted copies of the test lists, the pixels against the reference.
Use `SIM=nvc` for the long runs.

### 7.8 Reserved values

These values are reserved: op 0x04 and 0x06, `CAPS` bits 5 and 12 and `CAPS2` bits 13 and 17. The hardware reads op 0x04 as
an unknown entry of 1 unit and drops it. The list sort reads op 0x06 as an entry of 1 unit. The transform unit refuses
a job with the face light flag or the face normal flag (`XF_ERR`, section 7.10). The addresses 0x0B0 and 0x0B4
read 0. With `G_TEXTURE` they are the write-only texture upload (section 14). 0x0B8 is `CAPS3`.

### 7.9 Indexed entries and vertex buffer (`G_HW_INDEX`)

**Task.** A mesh has fewer vertices than triangle corners. With indexed entries, Linux (or the transform unit) writes
each vertex once into a vertex buffer and each triangle as indices. The last pass of the list sort expands the ITRI
entries into TRI entries. The list fetcher, the setup and the walker do not change. The result is bit-identical to
the list with TRI entries. The option needs `G_HW_SORT` and `G_HW_SETUP` (assertion).

**ITRI entry (op 0x05, 1 unit, `sgpu_list.h`, `sgpu_list_pkg.vhd`):**

| Word | Content |
|---|---|
| 0 | 31:24 op, 23:16 flags (as TRI: CULL, Z, ZW, G), 15:13 bank, 12:0 y0 (the y0 of the TRI entry) |
| 1 | 31:16 order, 15:0 i0 |
| 2 | color ARGB8888, premultiplied |
| 3 | 15:0 i1, 31:16 i2 |

Expansion: ITRI gives the TRI entry (unit 0 with op TRI, the flags, y0, order and color, then 2 vertex units). With Z it adds
the Z unit z0, z1, z2 of the records. With G it adds 3 G units with the color bytes 23:16, 15:8 and 7:0 of the
records. Without `G_HW_INDEX`, an ITRI is an unknown entry of 1 unit, and the walker does not draw it.
An ITRI with flag R (bit 16, `SGPU_F_R`) has 2 units: its unit 1 (op CONT) carries the raster fields, word 0 bits 23:0
go to TRI unit 1 word 0 and word 1 to TRI unit 0 word 3 (`sgpu_itri_runit`). The expansion copies them unchanged
and clears R, the setup takes the fields as above.

**Vertex buffer.** 8 banks. Bank k has `VB_BASE[k]` (0x0C0 + 4 k) and a limit in `VB_LIMIT`:

| Register | Bits | Content |
|---|---|---|
| `VB_BASE[k]` (0x0C0 + 4 k) | 31:6 | address of record 0, 64-byte aligned |
| | 5:1 | record type (only type 0 is defined) |
| | 0 | 1: 8-byte records (x, y), else 16-byte records |
| `VB_LIMIT` (0x0E0 + 4 (k / 2)) | 15:0, 31:16 | records of bank 2 j and of bank 2 j + 1 (0 to 65535, 0: no bank) |

- The valid indices of a bank are 0 to `VB_LIMIT` − 1. Index 65535 is never valid. The software uses 0xFFFF as
  "no record".
- A record has 16 bytes (x, y in 28.4, int32, z in 16.16, color word c) or 8 bytes (x, y). The color word has R, G, B
  in bits 23:0 (premultiplied). Bits 31:24 are reserved (write 0).
- A bank with a record type other than 0 has no valid record. Thus a later record type cannot give a wrong image on a
  bitstream that does not know it.
- The cache reads lines of 4 records. The memory must be readable up to the end of the line of the last record.
- The sort reads the bank registers at its start. The program does not change them or the records while the sort is
  busy or pending.

**Invalid reference.** An invalid reference gives the vertex x = y = INT32_MIN (0x80000000), z = c = 0. These are
invalid references: an index ≥ `VB_LIMIT`, a bank with a record type other than 0, an ITRI with Z or G in a bank of
8-byte records. The setup then drops the entry, because
the vertex is outside `SGPU_TRI_VMIN` .. `SGPU_TRI_VMAX` (`TRI_DROP`). The entry keeps its size. `IDX_ERR` counts each invalid reference.

**Registers** (`G_HW_INDEX`, else they read 0). `CAPS` bit 6 shows the option.

| Offset | Register | Content |
|---|---|---|
| 0x0C0 .. 0x0DC | `VB_BASE[0..7]` | see above |
| 0x0E0 .. 0x0EC | `VB_LIMIT` | see above |
| 0x0F0 | `IDX_IN` | expanded entries of the last sort |
| 0x0F4 | `IDX_MISS` | line fills of the vertex cache |
| 0x0F8 | `IDX_ERR` | invalid references |
| 0x0FC | `IDX_WAIT` | clocks that the assembler waits for a vertex |

**Method (`rtl/list/sgpu_list_expand.vhd`, a part of `sgpu_list_sort`).** The histogram pass counts two sizes. The
compact units K of the source (`ix_units`) are for the order passes and tmp. The expanded units KX (`ix_xunits`) are
for the Y counter, the END unit at destination + KX and `SORT_UNITS`. The order passes copy the compact entries. The last pass
(the y0 pass) sends all beats of the kept entries through the expander:

- Index queue: each beat with indices gives one item (bank and up to 3 indices). A skid buffer of 2 items follows.
- Tag stage: one index in each clock. The cache is direct mapped, `G_VC_LINES` = 512 lines of 4 records (2048
  records, block RAM data, LUT RAM tags). Slot of a line: (index / 4 + bank × 512 / 8) mod 512. A miss writes the tag
  and requests a fill. A miss waits while a token has the same slot or while 8 fills are open.
- Token queue (16 tokens) and data stage: the records in the sequence of the lookups. A miss token waits for its fill.
- Assembler: one entry at a time, one clock without an output beat at the start of each indexed entry. Other entries
  go through without a change.
- Line fill: one read burst at `VB_BASE` + line × 64 (8 beats) or + line × 32 (4 beats), before the list bursts. An
  owner ring sends each read burst to the list or to the expander.
- The cache is clear at the start of each sort (512 clocks, during the clear of the counters).

The software interface is in `sgpu_list.h` (`sgpu_itri()`, `sgpu_ix_index()`, `sgpu_ix_bank()`, `sgpu_vb_set()`,
`SGPU_CAPS_HW_INDEX`) and `sgpu_tri.h` (`sgpu_ix_units()`, `sgpu_ix_xunits()`, `sgpu_ix_entry()`, `sgpu_ix_convert()`).

**Packed triangles (`G_PACK_TRI`, off, needs `G_HW_INDEX` and `G_HW_SETUP`, `CAPS3` bit 24).** A TRI with Z and G has
7 units, but only 3 of them are necessary. With the option the expander makes a PTRI (op 0x07) from each ITRI, and the
list fetcher gives the setup the slots of the TRI again. The setup and the walker do not change, and the pixels are
the same. There is no run-time switch. The sort passes entries of the CPU unchanged: a TRI stays unpacked, and a
PTRI is valid too. sgpuGL writes a PTRI with the `CAPS3` bit if it is shorter than the TRI (not for a flat triangle with
raster fields), and `SGPU_XF_COMPARE` compares the packed form of both lists.

| Unit | Word 0 | Word 1 | Word 2 | Word 3 |
|---|---|---|---|---|
| 0 | op, flags 23:17 as TRI, bit 16 R, y0 | 31:16 order | 31:24 A, 23:0 RGB of vertex 0 (without G: the flat color) | 17:0 x of vertex 0, 31:18 y0v 13:0 |
| raster (only with R) | CONT, raster field 23:0 | polygon offset field (or 0) | copy of word 2 of unit 0 | word 3 of unit 0 of the TRI |
| vertex | CONT, 21:18 y0v 17:14, 17:0 x1 | 17:0 y1, 31:18 RGB1 13:0 | 17:0 x2, 27:18 RGB1 23:14 | 17:0 y2 |
| last (only with Z or G) | CONT, 23:0 RGB2 | z0 | z1 | z2 |

- x and y are 28.4 in 18 bits, signed. A coordinate that does not fit becomes −131072 (`SGPU_PTRI_BAD`). The setup
  drops such a triangle, as it drops the TRI (the valid range is smaller than 18 bits).
- Without G, RGB1 is 0. RGB2 has no meaning without G: the expander copies the color word of the record, `sgpu_tri_pack()`
  writes 0. Compare lists with `sgpu_list_pack()`, not word for word.
- Units: 2 + R + (Z or G). TRI with Z and G: 7 → 3 units, 14 → 6 beats of 64 bits.
- Without the option a PTRI is an unknown entry of 1 unit.
- C model: `sgpu_tri_pack()`, `sgpu_tri_unpack()`, `sgpu_list_pack()`.

**Short packed triangles (`G_PACK_FLAT`, off, needs `G_PACK_TRI`).** A triangle with Z and one color (flag Z, not G) has 3 units
as PTRI. If it is small, it has 2 as PFLAT (op 0x08), plus the raster unit. Order, color and the three depths stay complete.
The vertices 1 and 2 have only the low 10 bits of x and y.

| Unit | Word 0 | Word 1 | Word 2 | Word 3 |
|---|---|---|---|---|
| 0 | op, flags 23:17, bit 16 R, y0 (as PTRI) | 31:16 order, 15:0 x of vertex 0 | 31:24 A, 23:0 RGB | 15:0 y0v, 25:16 x1 9:0, 31:26 y1 5:0 |
| raster (only with R) | as PTRI | as PTRI | as PTRI | as PTRI |
| last | CONT, 3:0 y1 9:6, 13:4 x2 9:0, 23:14 y2 9:0 | z0 | z1 | z2 |

- Condition: x and y of vertex 0 fit into 16 bits signed, and each difference to vertex 0 fits into 10 bits signed (28.4: less
  than 32 pixels). The fetcher then restores each coordinate exactly (`flat_restore`).
- The F-pass of the transform unit makes the decision and writes the op IFLAT (0x0B) in place of ITRI. The list sort needs the
  length of each entry in its first pass, before it reads a vertex. The expander checks the condition again with the vertices. If it
  is not true, the sort counts an error and the list is not shown.
- The op codes are only between the transform unit, the list sort and the fetcher. The CPU does not write them, and there is no
  `CAPS` bit. The CPU path still gives PTRI.
The C models are `sgpu_ix_expand()`, `sgpu_list_sort_ix_ref()` (with the cache model: `IDX_IN`, `IDX_MISS`,
`IDX_ERR`) and `sgpu_ref_render_ix()`. Tests: `sgpu_sort_gen -c -x` (host, random lists against an independent
builder and cache model) and `tb_sgpu_list_sort -gG_INDEX=true` with the vectors of `sgpu_sort_gen -v -x` in several
cache configurations.

### 7.10 Hardware transform and light (`G_HW_XFORM`)

**Function.** The unit does the transform and the light of the OpenGL ES 1.1 profile for the draw calls that sgpuGL
gives to it. The bit-exact reference is `sw/libsgpu/sgpu_xf.c` (`sgpu_xf_job`). The unit reads a chain of object
descriptors (64 words, one for each draw call). For each object:

1. **V-pass** (`sgpu_xf_vpass`): reads the vertex records (PNC32 or P16). It multiplies each position by the 4 × 4
   matrix (S15.16, `G_XF_MULS` products in each clock). It divides by w, rounds to the 28.4 screen position and
   computes the 16.16 depth. It lights the vertex (`sgpu_xf_light`, up to `G_XF_LIGHTS` lights, ambient, emission,
   color material). It writes one OUT16 record for each vertex into the vertex bank of the object (section 7.9). It
   keeps the screen values in the vertex store (`G_XF_VSTORE` records, BRAM). With `G_XF_TWO_SIDE` it also writes
   the back colors (a second bank directly after the front bank).
2. **F-pass** (`sgpu_xf_fpass`): reads the index stream (u8, u16, or no index stream) and makes the triangles
   (TRIANGLES, TRIANGLE_STRIP, TRIANGLE_FAN). It drops invalid, culled and outside triangles. It computes the order
   (constant, or base + face index) and writes one ITRI entry for each triangle into the output list `XF_OUT`.

At the end of the job the unit writes the END unit. With chain (`XF_CTRL` bit 1) the unit then starts the list sort
with the `SORT_*` registers. The sort expands the ITRI entries with the OUT16 records and sorts them with the CPU
entries of the frame. The CPU does not wait between the steps.
The unit does not start the sort after an AXI error response (`XF_CTRL` bits 15:8) and, with the clip list, when
clip units were lost: the driver sees busy = 0 without a commit. A read error response in a descriptor read ends
the job (it counts as a descriptor error in `XF_ERR`). The descriptor data is not used. A descriptor with face
records and a count of 2^28 or more is a SIZE error.

**Own memory port (`G_XF_PORT`, `CAPS3` bit 28).** Without it the unit and the list sort share `m_sort_axi_*`: a job waits for
the sort of the frame before, and a sort waits for the unit. With it the unit has `m_xf_axi_*`, and the job of frame n + 1 runs while the sort of frame n runs. The sort takes the `SORT_*` and the bank registers
when it starts (`SORT_CTRL` bit 1 is 0 and the job is at its end). After that the program writes the registers of the next job. Rules for the
program: each frame has its own input list, job region and bank. Not more than one start can wait (`SORT_CTRL` bit 5 shows a lost
one). A sort that the program starts does not wait for a running job, so the job before must be at its end.
On the Zybo, a port next to the frame buffer on HP0 disturbs the video output (most likely a common port of the DDR
controller). Thus the Zybo uses the shared read port below.

**Shared read port (`G_XF_SHARE`, needs `G_XF_PORT`, `CAPS3` bit 29).** The list fetcher reads
through `m_xf_axi_*` too, and `m_axi_*` has no transaction: the unit and the fetcher on one port (Zybo: HP2), the list sort alone
on the other (HP3). `sgpu_axi_rd_share` passes the read addresses of both masters to the port. The fetcher has priority. An
address that the port did not take yet keeps the port. All bursts have one ID, so the port answers in the order of the addresses:
a FIFO of one bit for each open burst holds the owner, and the valid of a beat goes to that master only (both masters take each
beat, the data have no register). The unit has at most `G_XF_B_OPEN` open bursts (default 1), so the data of a fetcher burst
wait for at most that number of bursts of the unit. With `G_XF_B_DYN` the limit is 1 only while the FIFO of the fetcher has less
than 16 of its 64 units and the fetcher has more of the list to read; else it is `G_XF_B_OPEN`. Bursts that are open when the
limit falls stay open, and an address that waits for ready is not taken back. At the end of the list and without a list there
is no brake. The write channels of the port belong to the unit alone. Not possible with
`G_SORT_SLICE` (the register slice of the read data is not always ready). A reset of the core must find no open burst, as
without the block.

**Clip.** The unit does not clip. A vertex with w ≤ 0, in front of the near plane or outside the guard band is
invalid. Without the clip option, the unit drops a triangle with an invalid vertex and counts it (`XF_CLIP`). Thus
sgpuGL gives a draw call to the unit only if the 8 corners of its bounding box are valid. With
`G_XF_CLIPLIST` and `G_XF_CLIPX` (descriptor word 2 bit 18), a far vertex is also invalid and the V-pass writes clip
codes. The F-pass then writes a 16-byte record for each triangle with an invalid vertex that is not outside to the
clip list (`XF_CLIPL`, `XF_CLIP_LEN`). The CPU clips these triangles. `XF_CTRL` bit 2 (HOLD) stops the chain to the
list sort if the job has clip cases.

**Copy descriptors (`G_XF_COPY`, `CAPS3` bit 27).** The list sort needs one pass if the `order` values of its source
ascend, else three. The entries of the CPU (clipped triangles, lines, text, clear) stand in front of the output of the unit.
If the CPU draws something after a draw call of the unit, the order values do not ascend and each frame needs three passes. A
copy descriptor (word 0 bit 14) has no vertices: the unit waits for the F-pass before it, reads n units of 16 bytes
from the memory and writes them into its output list. The driver cuts the CPU part at each such position
(`xf_weave` in `gl_backend_hw.c`, at most 128 segments): the entries before the first draw call of the unit stay in front,
the other segments go to the end of the CPU part, outside the source of the sort, and one copy descriptor for each stands between the
descriptors of the draw calls. The sorted list is the same as without copies.

**RTL files** (`rtl/xform/`). `sgpu_xf_seq` is the sequencer: descriptor checks (`f_xf_check` of `sgpu_xf_pkg`),
read and write engines, vertex store and counters. It contains `sgpu_xf_vpass` (matrix, w test, division, rounding,
depth, outcodes), `sgpu_xf_light` (with `sgpu_xf_light_full`, `sgpu_xf_kram`, `sgpu_xf_norm_fast`,
`sgpu_xf_spec_pow`) and `sgpu_xf_fpass` (determinant, cull, visibility, order, ITRI). `sgpu_xf_mul` is the shared
multiplier. The files `sgpu_xf_light_extended`, `_eye`, `_terms`, `_rgb`, `sgpu_xf_norm`, `sgpu_xf_atten` and
`sgpu_xf_pow` are prototypes that `sgpu_core` does not use (open item O14).

**Pipeline.** The unit uses the core clock. Each path has at most one wide adder or comparator between two
registers. The values that the unit calculates from a descriptor are registers without an enable one or two clocks after
the descriptor read. With `G_XF_VPIPE` the V-pass works on consecutive vertices in five stages: matrix and light, checks
and normalization, division, projection, depth. The division sets the rate: 14 clocks for each vertex. The F-pass always overlaps consecutive triangles (about 7 clocks for each
triangle).

**Shared AXI port.** The unit has no own AXI port. `sgpu_core` gives the AXI master of the list sort
(`m_sort_axi_*`) to the unit with a bus switch. While the unit asks for the bus or has it, the sort holds a pending
start. The switch gives the bus to the unit when the request is 2 clocks old and the sort is idle. The unit drops the
request after its last write response. Thus the two masters never have bursts at the same time. The read engine uses
INCR bursts of at most 16 beats (not over a 4 KiB boundary). The write engine writes one burst of 2 beats for each
unit (at most 32 bursts without a response).

**Merged writes (`G_XF_WMERGE`).** The units go into blocks of 64 bytes in place of the write FIFO, and a block is one burst of 2
to 8 beats. There are two streams with 4 blocks each: the OUT16 records of the V-pass, and the output list with the clip records.
A block has only consecutive units, so all write strobes are 1. It is closed at its last unit, by a unit of its stream at
another address, or at the end of the job. The unit reports the end only when each block is sent and each burst has its response,
as without the option. The bursts of a stream keep their order; the two streams have no common address. A burst does not cross a
64-byte boundary, so also no 4 KiB boundary. The option has no `CAPS` bit: the driver sees no difference.

**Generics** of `sgpu_core`. All are ignored if `G_HW_XFORM` is false.

| Generic | Default | Values | Meaning |
|---|---|---|---|
| `G_HW_XFORM` | false | false, true | the unit (`CAPS` bit 7). It needs `G_HW_INDEX` and `G_HW_SORT` (assertion), and `G_HW_SETUP` for the ITRI entries |
| `G_XF_COORD_W` | 32 | 25, 32 | input coordinate bits (16 fraction bits): ±256 (25) or ±32768 (32) |
| `G_XF_LIGHTS` | 8 | 1 .. 8 | lights |
| `G_XF_LIGHT_V` | true | false, true | vertex light in the V-pass (the GL mode) |
| `G_XF_TWO_SIDE` | false | false, true | two-sided vertex light (two OUT16 banks) |
| `G_XF_CLIPLIST` | false | false, true | clip list for the CPU, used together with `G_XF_CLIPX` |
| `G_XF_CLIPX` | false | false, true | clip codes of invalid vertices |
| `G_XF_LIGHT_SPEC` | false | false, true | specular term (directional lights, viewer at infinity) |
| `G_XF_LIGHT_FULL` | false | false, true | positional and spot lights (needs `G_XF_LIGHT_SPEC`) |
| `G_XF_VALPHA` | false | false, true | the alpha of each vertex record in place of the alpha of the object |
| `G_XF_ALPHA_TEST` | false | false, true | alpha test in the F-pass |
| `G_XF_VPIPE` | false | false, true | overlap of consecutive vertices in the V-pass |
| `G_XF_LPIPE` | false | false, true | the light unit works on two vertices (needs `G_XF_VPIPE`) |
| `G_XF_LFAST` | false | false, true | shorter schedule of the light unit, the same sums (needs `G_XF_LPIPE`) |
| `G_XF_LTAIL` | false | false, true | the light unit starts the next vertex when the last channel went into its end stage (needs `G_XF_LPIPE`) |
| `G_XF_LQUEUE` | false | false, true | up to 4 vertices in the light unit. The positional lights of consecutive vertices overlap (needs `G_XF_LFAST`, `G_XF_LTAIL`) |
| `G_XF_LAHEAD` | false | false, true | the light unit issues the dot products and the specular power of the next vertex in the free lane clocks of the vertex before. The sums and the end stage of consecutive vertices overlap too (needs `G_XF_LQUEUE`) |
| `G_XF_FCHASE` | false | false, true | the F-pass starts during the V-pass of its own descriptor. A triangle waits until its three vertices are in the store (needs `G_XF_DPIPE`) |
| `G_XF_COPY` | false | false, true | copy descriptors: units of the CPU go into the output list at their place (`CAPS3` bit 27) |
| `G_XF_WMERGE` | false | false, true | write bursts of up to 64 bytes in place of 16 bytes |
| `G_XF_DPIPE` | false | false, true | the V-pass of a descriptor overlaps the F-pass of the one before. The vertex store is a ring |
| `G_XF_SHARE_MUL` | false | false, true | shared multiplier for area |
| `G_XF_PROFILE` | false | false, true | counters of the V-pass (`CAPS` bit 15) |
| `G_XF_RASTER` | false | false, true | raster fields (descriptor words 53, 54): each ITRI gets the flag R and its raster unit (`CAPS3` bit 19) |
| `G_XF_FOG` | false | false, true | GL_LINEAR fog: a fifth matrix row gives the eye z, the light unit mixes the fog color before the premultiplication (`CAPS3` bit 20, needs `G_XF_LIGHT_SPEC`, `GL_PROFILE.md` 5.6) |
| `G_XF_FOG_EXP` | false | false, true | GL_EXP and GL_EXP2 fog: the product of the factor indexes a table of 1,024 × 18 bits (one RAMB18, one more clock, `CAPS3` bit 21, needs `G_XF_FOG`) |
| `G_POLY_OFFSET` | false | false, true | polygon offset in the triangle setup (section 7.3, `CAPS3` bit 22, needs `G_HW_SETUP` and `G_ZBUFFER`). With `G_XF_RASTER` the unit writes descriptor word 55 bits 23:0 into word 2 of the raster unit of each ITRI (`CAPS3` bit 23) |
| `G_XF_MULS` | 3 | 1, 3, 12 | matrix products in each clock (speed only) |
| `G_XF_LMULS` | 3 | 1, 3 | light products in each clock (speed only) |
| `G_XF_VSTORE` | 2048 | a power of 2, 16 .. 32768 (`CAPS2` has 4 bits for log2) | records of the vertex store: the largest object |

With `G_HW_XFORM` false, the unit, the bus switch and the `XF_*` registers are not in the design.

**`CAPS2`** (0x0BC, read only). It has the options of the unit (`sgpu_xf_caps2` and `sgpu_xf_hw_from_caps2` of
`sgpu_xf.h`). Without the unit all bits are 0, except bits 22 and 30.

| Bits | Field |
|---|---|
| 7:0 | `G_XF_COORD_W` (25 or 32) |
| 11:8 | `G_XF_LIGHTS` |
| 12 | `G_XF_LIGHT_V` |
| 13 | reserved, reads 0 |
| 14 | `G_XF_LIGHT_SPEC` |
| 15 | `G_XF_CLIPLIST` |
| 16 | `G_XF_TWO_SIDE` |
| 17 | reserved, reads 0 |
| 19:18 | `G_XF_MULS`: 0 = 1, 1 = 3, 2 = 12 |
| 20 | `G_XF_LMULS`: 0 = 1, 1 = 3 |
| 21 | `G_XF_VALPHA` |
| 22 | `G_ZFUNC` (depth functions, `SGPU_F_ZFUNC` of `sgpu_list.h`) |
| 23 | `G_XF_CLIPX` |
| 27:24 | log2 `G_XF_VSTORE` |
| 28 | `G_XF_LIGHT_FULL` |
| 29 | `G_XF_ALPHA_TEST` |
| 30 | `G_COLOR_MASK` (TRAP channel protection) |
| 31 | reserved, reads 0 |

`G_XF_VPIPE`, `G_XF_LPIPE`, `G_XF_LFAST`, `G_XF_LTAIL`, `G_XF_LQUEUE`, `G_XF_LAHEAD`, `G_XF_FCHASE`, `G_XF_DPIPE` and `G_XF_SHARE_MUL` have no `CAPS2` bit. They change only the
speed or the area.

**Registers** (byte offsets in UIO map 0, `sgpu_list.h` `SGPU_R_XF_*`). Without the unit they read 0 and writes have
no effect.

| Offset | Name | Access | Content |
|---|---|---|---|
| 0x200 | `XF_CTRL` | w | bit 0 start (only when busy is 0: the unit ignores a start while busy, but the write clears bit 1 done), bit 1 chain (start the list sort after the job), bit 2 hold: no chain if the job has clip cases |
| | | r | bit 0 busy, bit 1 done (set at the end of a job, 0 at the start), bit 2 held, 15:8 AXI errors (8 read, 9 write) |
| 0x204 | `XF_JOB` | rw | 31:6 address of the first descriptor |
| 0x208 | `XF_OUT` | rw | 31:4 address of the output list (the ITRI units, `SORT_SRC` + 16 × CPU units with chain) |
| 0x20C | `XF_OUT_LEN` | rw | units of the output list with the END unit |
| 0x210 | `XF_CLIPL` | rw | 31:4 address of the clip list (with `G_XF_CLIPLIST`, else read 0) |
| 0x214 | `XF_UNITS` | ro | ITRI units of the last job (without END) |
| 0x218 | `XF_CLIP_UNITS` | ro | clip cases of the last job, also those after `XF_CLIP_LEN` |
| 0x21C | `XF_CLKS` | ro | clocks of the last job |
| 0x220 .. 0x24C | `XF_STAT` | ro | 12 counters in the order of `struct sgpu_xf_stat`: vertices, ovf_in, ovf_mat, bad_w, bad_near, bad_guard, far_clamp, faces, culled, outside, clip, order_ovf |
| 0x250 | `XF_ERR` | ro | descriptors with an error (the unit skips them) |
| 0x254 | `XF_IDX_BAD` | ro | triangles with an index outside the records |
| 0x258 | `XF_LOST` | ro | ITRI units that did not fit into `XF_OUT_LEN` |
| 0x25C | `XF_OBJECTS` | ro | descriptors read |
| 0x260 | `XF_VCLKS` | ro | clocks of the V-passes |
| 0x264 | `XF_FCLKS` | ro | clocks of the F-passes |
| 0x268 .. 0x274 | `XF_V_INWAIT`, `CALC`, `OUTWAIT`, `OVERLAP` | ro | V-pass profile (`G_XF_PROFILE`) |
| 0x278 | `XF_CLIP_LEN` | rw | records of the clip list (with `G_XF_CLIPLIST`) |

`IRQ_STATUS` and `IRQ_ENABLE` bit 2 (`SGPU_IRQ_XF`) show the end of a job. The start of a job clears the counters of
the last job. The descriptor layout is in `GL_PROFILE.md` section 5.6 and in `sgpu_xf.h`
(`sgpu_xf_desc_pack`, `sgpu_xf_desc_unpack`). The unit skips a descriptor that `f_xf_check` refuses (`XF_ERR`), for
example a descriptor with the face light flag.

**Software.** sgpuGL (`sw/sgpugl/gl_backend_hw.c`) uses the unit only if `CAPS` and `CAPS2` show it and the DDR
window has space for the job region (section 8.2). It decides for each draw call. A draw call that the unit cannot do
takes the software path, and the frame counts the reason. `GL_PROFILE.md` section 5.7 has the selection rules,
the fall back reasons and the steps of the back end for each frame.

**Tests.** The unit test benches in `tb/unit/xform/` use the vectors of `sw/tools/sgpu_xf_hwvec.c` (from the
bit-exact model `sgpu_xf.c`). They test the light unit (also many vertices in the pipeline and a short reset), the V-pass and whole jobs with all
options. `tb_sgpu_xf_sys`
(`tb/frame/`) runs `sgpu_core` with a frame dump of sgpuGL and compares the lists and the pixels with the software
path. On the host, `sgpugl_xf_check` runs random scenes with the `hwsim` back end. On the board, the compare mode
(`SGPU_XF_COMPARE=1`) compares each frame with the software path.

## 8. Memory

### 8.1 Line buffer (`sgpu_line_buffer`, `sgpu_lb_ram`)

The line buffer has `G_FILL_W` lanes. Pixel x is in lane x mod `G_FILL_W`, word x / `G_FILL_W`. Each lane is a true
dual port RAM with two clocks. The fill port reads and writes on the core clock. The pixel port reads and clears on the
pixel clock. A 7-series BRAM port in this mode has a maximum width of 36 bits (UG473). Thus each lane needs its own RAM.

| Configuration | Color ARGB8888 | Z16 (`sgpu_zbuf`) |
|---|---:|---:|
| 1920 pixels, `G_FOUR_LINES` | 4 lines, 30 KiB | 2 lines, 7.5 KiB |
| 1920 pixels, two banks | 2 lines, 15 KiB | 2 lines, 7.5 KiB |

**Read and clear.** The pixel port reads a word and writes zero to the same word in the same clock (`READ_FIRST`).
Thus each bank is empty after the output of its line, in all modes. The fill side needs no clear pass and no valid
bits. The bank bits are the address MSBs, so the two ports never use the same address. The RAM has an output register
on the pixel port (two clocks of read latency).

**`G_SPLIT_COLOR`.** Each lane has one RAM for the even words and one RAM for the odd words. The fill side has a
second (read) address. Thus a translucent read and an older write occur in the same clock if their
words have different parities (section 11).

**`G_FAST_CLEAR`.** `glClear` is an opaque RECT with all pixels of each line. Without the option it writes all words of
the line (240 of about 2,222 clocks at 1080p60 with `G_FILL_W` = 8). With the option the RAMs store pixel XOR key:

1. The key is 0 at the start of a line. If the first span of the line has all pixels of the line and is opaque, without
   Z, color planes, stencil, protected bytes, a blend code and a logic operation, the fill unit takes its color as key.
   The span takes one clock. Any other first span is drawn as before, and the key stays 0 for this line.
2. The bank is empty at this time (read and clear, above). A word without a write is thus 0, and 0 XOR key is the clear
   color. No valid bit for each word is necessary.
3. The fill unit does the XOR for its reads and writes. The key goes to the pixel clock with the done event of the line,
   and `sgpu_line_buffer` has a key for each bank. The pixel port does the XOR after its output register. The latency
   does not change.

The key has 25 bits: R, G, B and one bit for the 8 alpha bits. A second full span later in the line is drawn as before.
A line abort and `G_WRITE_BACK` with strips need no other rule: the key is a part of the line in its bank. In a strip,
"all pixels" is the width of the strip.

**`G_FOUR_LINES`** (needs `G_SPLIT_COLOR`). The color buffer has 4 banks. The bank number has 2 bits. The Z buffer
keeps 2 lines (section 12).

**Bank protocol.** Each bank has a tag: the last line that the fill side completed in this bank.

1. At the end of line y, the pixel engine gives its bank free with a line event. The event has the bank and the line
   y + 2 (y + 4 with `G_FOUR_LINES`).
2. The fill side renders that line into this bank. It then sends "done" with the line and the bank.
3. At the start of a line, the pixel engine shows the bank only if its tag is the line number. Else the line has no
   overlay, and `LINE_MISS` increments.
4. If the fill side is late, it stops the line (section 16.4) and `FILL_ABORT` increments.

The bank changes at each line end, also across frames. Thus an odd number of lines is no problem. A late fill never
shows old graphics, because the pixel port clears each bank. The horizontal blank must be longer than the line event
crossing: at least 16 pixel clocks.

**Source change.** A change of the source in a frame gives a frame with a wrong line count. Two rules follow:

1. `LINE_MISS` counts only from the third frame start after a reset or a change of the source.
2. The fill side finds the first line event of a frame from the line number. It is line 0, or a line number less
   than the last one. Line 0 alone is not sufficient, because the wrong count can skip line 0.

### 8.2 DDR window

UIO map 1 is a reserved DDR area of the device tree (`reserved-memory`). The Zybo has 160 MiB at 0x36000000. sgpuGL (`gl_backend_sw.c`, `list_buf_bytes`) divides it:

| Region | Size | Use |
|---|---|---|
| S0, S1 | 32 MiB each | sorted lists (double buffer, `LIST_NEXT`) |
| U | 32 MiB | unsorted list (`SORT_SRC`, also `SORT_TMP`). With `G_XF_PORT` two lists U0 and U1 in turn, and each of the four list buffers has 24 MiB (1,572,863 units) |
| job regions | 2 × 8 MiB (3 × with `G_XF_PORT`) | descriptors, records, indices and OUT16 records of the transform unit. The frames use the two regions in turn: the CPU writes a job while the unit and the sort work on the frame before. One region only if the ring would be smaller than `REC_KEEP`, or with `SGPU_XF_JOBS=1` |
| record ring | the rest (at least 12 MiB, `REC_KEEP`) | vertex records of buffer objects (`SGPU_XF_CACHE`) |

With a window of 80 MiB, each list buffer has 16 MiB. With 32 MiB, it has 4 MiB and there is one job region. `SGPU_LIST_MIB` sets the size.

UIO maps map 1 strongly ordered: each store waits for its write response (about 100 MB/s). The window is in the
memory map of the kernel, thus `/dev/mem` with `O_SYNC` maps it as normal non-cacheable, bufferable memory (about
500 MB/s). The programs write the lists through `/dev/mem` if both mappings show the same memory, else through the UIO
mapping. The memory is not cached, thus no cache maintenance is necessary. The `DSB` before `COMMIT` stays. The HP
port of the Zynq-7000 is not coherent.

## 9. Pixel engine (`sgpu_pixel_engine`)

The pixel engine is the only part in the pixel clock domain. It is fully pipelined and does not know the object
types.

| Stage | Work |
|---|---|
| 1 | source select: input video, or the pattern generator in mode Pattern (`G_DIAGNOSTICS`) |
| 2 | `sgpu_video_timing`: x, y, line and frame start. Line buffer read and clear, line event |
| 3 | output register of the line buffer RAM |
| 4 | line buffer data, bank tag check (zero if the line has no overlay) |
| 5–7 | `sgpu_blend`: `out = C + ((V × (255 − A)) / 255)`, rounded, for each component. Output CRC |

The latency is 7 pixel clocks in all modes. The sync signals have the same delay. The blend path is also active in
Bypass (with a transparent overlay), so the latency does not change with the mode. For `G_PPC` > 1, the line buffer
word contains `G_PPC` pixels and the engine has `G_PPC` blend lanes. Only `G_PPC` = 1 is built and tested.

At the start of each output frame, the engine gives one status set to the core clock domain. The set has the
measurements of the video timing, the frame counter, the line miss counter and the CRC values of the frame before.

### 9.1 Video HUD mask (`sgpu_hud_overlay`, `G_HUD`, `CAPS` bit 13)

`G_HUD` adds a mask of 384 × 80 pixels with two banks after the pixel engine (one 2-bit pixel for each video clock).
It uses no active objects and no fill clocks. The stage delays RGB, DE and sync by four clocks. `CRC_OUT` and the
raster counters describe the image before this stage. `G_HUD` needs `G_PPC` = 1. Codes: 0 pass, 1 halve, 2 white,
3 light cyan.

| Offset | Operation |
|---|---|
| `0x280` | read: bit 0 busy. write: bit 1 submits the bank, bit 0 visible or hidden |
| `0x284` | origin: X 12:0, Y 28:16 |
| `0x288` | word index 0..1919 |
| `0x28C` | packed pixels to the inactive bank, increments the word index (24 words for each row) |

Use aligned full-word writes. Wait until busy is 0 before a new mask, because writes while busy are ignored (the answer
is OKAY). A request reserves the pending bank until the video clock takes it at the next start of frame. Without video
frames, busy stays 1: use a timeout.

## 10. Not implemented

These functions are not in the RTL or not in the driver. The list helps to see the limits of the design.

| Function | Status |
|---|---|
| Fonts | not in the RTL. `G_TEXTURE` (off) adds one small glyph texture (section 14) |
| Sprites, bitmaps, textures | not in the RTL. The SGPU has no texture unit. sgpuGL texture calls are stubs |
| Palette or RGBA4444 line buffer | not in the RTL. The line buffer is ARGB8888 only |
| Circles, ellipses, waveforms, wide lines | no list op. Only RECT, TRAP, TRI and ITRI entries exist |
| GL points and lines, fog, user clip plane | not drawn by sgpuGL (counted, `GL_PROFILE.md` section 6) |
| Antialiasing | none |
| Order-independent transparency | none. The application draws translucent triangles back to front |
| More than one channel, channel scheduler | `sgpu_core` has one channel |
| More than 1 pixel for each clock | `G_PPC` exists, but only `G_PPC` = 1 is built and tested |
| Kernel driver with DMA buffers | UIO only (section 17.3) |
| Persistent objects in the hardware | none. Each frame has a new list |

## 11. Fill unit (`sgpu_fill_unit`)

The fill unit takes spans and writes them into the line buffer with the blend "over" (premultiplied, section 14).
It handles `G_FILL_W` pixels (one word) in each clock.

| Span | Rate |
|---|---|
| Opaque (A = 255), also with Z or G | one word in each clock (no read of the line buffer) |
| Translucent, one shared port | one word in two clocks (read, blend, write) |
| Translucent, `G_SPLIT_COLOR` | read and write in the same clock if the parities differ. Measured: 240 words in 247 clocks (482 with a shared port) |

Pipeline of a translucent word (issue in clock t):

| Clock | Work |
|---|---|
| t | read of the word |
| t + 1 | read data |
| t + 2 | products `dst × (255 − A) × 257` (DSP48 M register) |
| t + 3 | div255 (DSP48 P register) |
| t + 4 | sum and saturation |
| t + 5 | write of the word |

A word is not issued while an older word of the same bank and address is in the pipeline (hazard). The rate of this
case is lower, but the result is correct.

Options:

| Generic | Function |
|---|---|
| `G_GOURAUD` | lane l of word w gets P + px × (`G_FILL_W` × (w − w0) + l) for R, G, B (uint32 wrap). Channel = clamp((int32) P >> 16, 0, 255) |
| `G_ZBUFFER` | Z test and Z write (section 12) |
| `G_Z_FORWARD` | an opaque word with Z can issue while an older word of the same address commits a Z write. Only the written lanes are forwarded |
| `G_Z_FORWARD_2` | early forwarding: the youngest Z write of the same word for each lane, also the write in the same clock as the RAM read |
| `G_SPLIT_COLOR` | even and odd word RAMs with separate read and write addresses (section 8.1) |
| `G_COLOR_HOLD` | a hold register for one color write (needs `G_SPLIT_COLOR`). A read waits only if both the hold register and stage 5 have its parity |
| `G_LANE_HAZ` | a word waits for an older word of the same address only if both write a common lane. The line walker gives the lanes of the first word of a span with the span (`f_fmask_o`, computed before the span FIFO) |
| `G_FAST_CLEAR` | the clear of a complete line takes one clock (section 8.1). The line walker gives a bit "all pixels of the line" with each span (`f_full_o`) |
| `G_ZFUNC` | the depth function of the span in place of LESS |
| `G_COLOR_MASK` | read destination even for opaque masked spans. For each protected byte the existing blend computes `0 + div255(dst * 255)`. Other bytes use the original alpha. Z writes do not depend on the byte mask. |

`flush_i` stops the current span and removes the words in the pipeline (line abort). `idle_o` is 1 when no span, no
word and no held write is in work. The options are in [OPTIONS.md](OPTIONS.md).

## 12. Z buffer (`sgpu_zbuf`, `G_ZBUFFER`)

The Z buffer has two lines of Z16, one RAM for each lane (G_FILL_W × 2 × words × 16 bits, simple dual port).
`G_Z_PACKED` groups four lanes into each RAM with byte write enables. Only the core clock uses the Z lines.

- The fill unit reads the Z word at the issue of the word and compares in stage 2. The compare result is a register of
  stage 3, it does not go into the write enables of the line buffer.
- The fill unit writes Z with the color in stage 5 (only with ZW).
- Z = 0 is the nearest value. A pixel with depth 0xFFFF never passes `depth < Z`.
- There is no clear pass. At the end of a line (walker and fill unit idle, `f_lend_o`), the Z bank of the line
  becomes free. The fill unit writes 0xFFFF into it in the clocks without a Z write. It clears only the words up to
  the last word with a Z write.
- A span with Z waits only if its bank is not clear yet. This occurs after a reset, or after a very short line at full
  Z load.
- `Z_FAIL` (0x080) counts the pixels that fail the Z test.

The Z buffer has two banks also with `G_FOUR_LINES`. The Z bank changes when the walker completes a line.

## 13. 3D pipeline

### 13.2 Geometry modes

| Mode | Linux | SGPU |
|---|---|---|
| Software geometry | transform, clip, cull, light, triangle setup or TRI entries, unsorted list | sort, setup, edge walk, fill, depth |
| Hardware geometry (`G_HW_XFORM`, section 7.10) | GL state, vertex records, descriptors, clip of the few triangles that need it | transform, light, cull, sort, setup, edge walk, fill, depth |

sgpuGL selects the mode for each draw call from `CAPS` and `CAPS2` (`GL_PROFILE.md` section 5.7). 
### 13.3 Triangle setup

The CPU setup (`sgpu_tri_setup_s`, `sgpu_tri_planes` in `sw/libsgpu/sgpu_tri.c`) and the hardware setup (section 7.6)
give the same TRAP entries. The rules are in section 7.4. The switch unit changes one edge at the middle vertex.

### 13.6 and 13.7 Shading

Flat shading uses one color for each triangle. Gouraud shading (`G_GOURAUD`) uses the 3 color planes of section 7.5.
The fill unit computes R, G and B for each lane (section 11). The rate is the rate of a span without planes.

### 13.8 Visibility

The scanline Z buffer (2 lines Z16) is the visibility method. Without the Z buffer, the SGPU uses the
painter's order of the list, and Linux sorts the triangles.

| Method | Use |
|---|---|
| Back-face cull | in the transform unit, the setup (flag CULL) or the CPU |
| Painter's order | without `G_ZBUFFER`. Not correct for crossing triangles |
| Scanline Z buffer | with `G_ZBUFFER`. Correct for crossing triangles and cycles |
| Depth functions | with `G_ZFUNC`: all GL functions (section 7.5) |

### 13.9 Transparent 3D objects

The application draws translucent triangles from back to front, after the opaque triangles. They do a depth test but do
not write the depth. Order-independent transparency is not supported.

## 14. Alpha blend

The line buffer contains premultiplied color `C = alpha × color`. The equations are:

| Operation | Equation |
|---|---|
| Fill "over" | `C_dst = C_src + C_dst × (255 − A_src) / 255`, `A_dst = A_src + A_dst × (255 − A_src) / 255`, each saturated at 255 |
| Output | `V_out = C + V × (255 − A) / 255` |
| Division by 255 | `t = x × y + 128`, result `(t + (t >> 8)) >> 8` (exact rounding for 8 bits) |

With A = 0 and C = 0 (no overlay), `V_out = V` exactly. With A = 255, `V_out = C` exactly. The division is exact for
all 65536 products (`tb_sgpu_blend`).

The fill unit has one blend operation. sgpuGL maps the GL blend factors to it (`GL_PROFILE.md` section 4.8).
`G_BLEND_FULL` (off, CAPS3 bit 2) adds all GL blend factors: a TRAP carries the code 1 + 8 src + dst in bits
11:5 of its first continuation word (`sgpu_list.h`), with the straight GL color. Each lane then has two
multipliers per channel (`sgpu_blend_factors`). Byte protection and logic operations are merged in stage 5.
It works with `G_ZFUNC`, `G_COLOR_MASK`, `G_LOGIC_OP` and `G_STENCIL`.

`G_STENCIL` (off, CAPS3 bit 1) keeps a stencil line in each of the two Z banks (`sgpu_stencil_line`), tested in
stage 2 before depth. With `G_STENCIL_BITS` = 1 the TRAP carries the one-bit control (`sgpu_list.h`). With 2 to 8
bits (CAPS3 bits 15:12) bits 3:0 of the control select one of 16 GL states (function, reference, value and write
masks, three operations including saturating INCR and DECR) of a table: writes to 0x290 set the index, 0x294 and
0x298 the 36 bits of the entry (the write of 0x298 stores it and increments the index). The fill unit takes the
written table at the list swap, so the driver writes the table of a frame before its commit.

`G_TEXTURE` (off, needs `G_GOURAUD`, CAPS3 bit 3, bits 7:4 log2 width, 11:8 log2 height) adds a one-bit texture
for text and glyphs. Each fill lane has its own copy of the texture (`sgpu_glyph_tex`,
default 256 × 64 texels in distributed RAM). A TRAP with `SGPU_F_G` and bit 12 of its first continuation word
uses the G planes 0 and 1 as u and v (texel = P >> 16, wrapped, nearest) and the flat TRAP color. A texel 0
drops the pixel in stage 2, before stencil, depth and color. Writes to 0x0B0 set the word index, writes to
0x0B4 store 32 texels (bit 0 = lowest u, row after row) and increment it. The texture is not double
buffered: a write during a frame can show in it. `G_TEX_A4` (needs `G_BLEND_FULL`, CAPS3 bit 16) stores a coverage
t of 4 bits per texel (8 texels per word, 4 times the RAM). t = 0 drops the pixel. A textured TRAP with a blend
code takes A · t · 17 / 255 (rounded) as the source alpha of the factors (GL_MODULATE with an alpha texture).

`G_PATTERN` (off, needs `G_GOURAUD`, CAPS3 bit 17) adds procedural patterns (`sgpu_pattern_pkg`). A textured TRAP whose G plane 2 gives a mode word m = P >> 16 with bits 2:0 not 0 takes,
in each lane, the coverage of a pattern of (u, v) = the G planes 0 and 1 instead of the texture: checker,
stripes (u, v, u + v, u − v), grid, hatch, dots (cell size 2^k, width w), a 4 × 4 Bayer level and a gradient
along u (dithered or a coverage 0 .. 15). The phase follows from the planes: u = x, v = y are absolute pixel
coordinates, other planes scale and rotate the pattern. Coverage 0 drops the pixel as a texel 0. A blend code
modulates the source alpha as with `G_TEX_A4`. Mode word 0 uses the texture (`G_TEXTURE`) or, without it,
covers every pixel. Mode bits: 2:0 type, 4:3 direction, 7:5 k, 12:8 w, 13 invert (`sgpu_list.h` `SGPU_PAT_*`).
The mode word is constant along a span: the fill unit decodes it once from the value of G plane 2 at the start of
the span, so the plane must not change along x (dP/dx = 0, sgpuGL and the list generator give a constant plane).

Timing of the textured spans (`G_TEXTURE` or `G_PATTERN`): the fill unit keeps the lane
coordinates u, v of the word of stage 1 in registers (running value of the current word plus the lane offset), the
texture RAM and the pattern work in stage 1, and the coverage is a register of stage 2. A textured span therefore
does not issue in the clock after its take (one clock for each textured span). The modulated alpha of
`G_TEX_A4` and the patterns comes from a table of the 16 values A · t · 17 / 255 of the span (no multiplier in
the lanes).

## 15. Clock domains

| Domain | Zybo | Parts |
|---|---|---|
| Core | 150 MHz | AXI4-Lite registers, list sort, transform unit, list fetch, setup, walker, fill unit, Z buffer, fill port of the line buffer |
| Pixel | 148.5 MHz (1080p60), in operation 133.32 MHz (section 3.1) | pixel engine, pixel port of the line buffer, HUD overlay |

| Crossing | Method |
|---|---|
| core → pixel (line data) | the dual-clock BRAM of the line buffer |
| pixel → core: line events, status | `cc_vector` (`rtl/lib`, a toggle handshake that copies a stable vector) |
| core → pixel: done lines, mode, pattern | `cc_vector` |
| HUD mask | two banks, the request toggles at the start of frame |

No part of the core domain waits for the pixel clock. If the pixel clock stops, the registers stay accessible and
`STATUS.video` goes to 0.

## 16. Performance

### 16.2 Line budget

| Format | Line time | Clocks at 150 MHz | Horizontal blank |
|---|---:|---:|---:|
| 1080p60 (2200 × 1125 pixel clocks at 148.5 MHz) | 14.81 µs | 2222 | 280 pixel clocks = 283 core clocks |
| 1080p60 with a short blanking (2000 × 1111 at 133.32 MHz, the mode of the Zybo) | 15.00 µs | 2250 | 80 pixel clocks = 90 core clocks |
| 1080p30 (2200 × 1125 at 74.25 MHz, `hdmi-mode start 30`) | 29.63 µs | 4444 | 280 pixel clocks = 566 core clocks |

The walker, the setup and the fill unit share the line budget. With `G_FOUR_LINES`, a line can use the time that
the lines before it did not use (section 7.3).

### 16.3 Fill budget

At `G_FILL_W` = 8, a line of 1920 pixels is 240 words. Thus 2222 clocks give about 9 full-width opaque layers for each
line. A translucent line of 240 words took 247 clocks with `G_SPLIT_COLOR` and 482 clocks with a shared port (section 11). The fill rate in
pixels is words × `G_FILL_W` (`FILL_OPAQUE`, `FILL_BLEND`). The current limits of the benchmark scenes are in
[PERFORMANCE.md](PERFORMANCE.md).

### 16.4 Overload

A late line is a partial line, not an empty line.

| Case | Behavior |
|---|---|
| The walker or the fill unit is late | The walker stops the spans of the late line (`FILL_ABORT`), waits until the pipeline of the fill unit is empty and is idle, and sends `done`. The line shows all spans that the fill unit completed |
| `done` arrives after the line start | The pixel engine shows the line without overlay (`LINE_MISS`) |
| Next line | The walker completes the merge of the late line without spans, thus the active list stays correct, then it starts the next line |
| Too many active objects | The walker drops the objects after the first `G_MAX_ACTIVE` in draw order (`WALK_DROP`) |
| The list fetcher or the setup is late | The walker waits. The line becomes late, not wrong |
| Linux stops | The SGPU keeps the last committed list |

The video output never changes its timing. Thus an overload makes partial lines and not black bands. The SGPU returns
to normal operation at the next line without load. The done of a partial line must arrive within the horizontal
blank before the line (283 core clocks at 1080p60).

**Late limit (`G_LATE_LIMIT`, off, needs `G_FOUR_LINES`, `CAPS3` bit 25).** The walker takes one object in each clock,
thus a full array of 2,048 objects needs 92 % of a line at 1080p60, also in a walk without spans. Without the option
the walker stays late as long as the array is full, and all these lines have no overlay. With the option and
`WALK_LIMIT` = n > 0, the array takes only the first n objects in draw order while the walker is late:

| Event | Effect |
|---|---|
| a line abort, or a walk without spans | the walker is late |
| a line starts with all three line events left | the walker is not late |
| the walker drops an object | the limit is permitted until the end of the frame |
| the first line of a frame | the limit is not permitted |

Thus a frame that never fills the array does not change. The limit is constant during one walk. The objects after the
first n are lost for the lines below (`WALK_DROP` counts them), as the objects after `G_MAX_ACTIVE` without the
option. The driver writes 1,024 (46 % of a line).

**Line skip (`G_LINE_SKIP`, off, needs `G_HW_SORT`, `CAPS3` bit 26, `WALK_LIMIT` bit 16).** The sorted list has the
order (y0, order). Thus after the first drop in a line, the walker would also drop each new entry of this line that
follows, but the list fetcher and the setup must still make each one (8 clocks in the setup). With the option:

1. The walker drops a new object of line y because the array is full (also with the late limit). A drop because of a
   full plane pool does not count, because a later object can have no planes. The walker then takes no more new objects
   in this line, completes the objects in the array and shows `skip` with the line y + 1.
2. The list fetcher reads the start of line y + 1 from its line table. If its next burst is before this address, it
   discards the open bursts and the units in its FIFO and reads from there. If not, the data of the line is already
   in the FIFO or on the bus, and there is no jump.
3. The assembler of the fetcher removes entries with y0 < y + 1 in front of the setup. The walker removes the ones that
   are already in the setup, one in each clock.
4. The skip ends at the first entry of line y + 1 or a later line, or at END.

The skipped objects lose only their span of line y, because the array did not keep them without the option too. The
array after a walk is the same with and without the skip. `WALK_DROP` does not count the objects that the fetcher removed.

The line table has two banks of `G_V_ACTIVE` x 21 bits (1080 lines: 2.5 BRAM36, a list with more than 2,097,151 units has no jump). The list sort writes the start unit of
each line during its prefix sums into the bank that the list on the screen does not use. The banks change when the new
list becomes active. This is safe because the sort starts only without a pending commit. A list that the CPU commits
(`LIST_COMMIT`) has no table, and with `LIST_MAX` /= 0 there is no jump: then only steps 1, 3 and 4 operate. The jump needs
166 to 287 clocks on average from the drop to the next entry at the walker (simulation, 40 clocks memory latency).

**Late skip (`G_LINE_SKIP`, `WALK_LIMIT` bit 17).** A scene can have more list units in a line than the port or the setup can
deliver in the line time (features L3: about 5,300 clocks of list reads and 5,500 clocks of setup for a line of 2,250). The active
array is then not full. Without this bit the walker finishes each late line without spans, because the objects of the
line can also be in the lines below. It never gets its time back, and all lines down to the end of the picture have no
overlay. With the bit the skip above (steps 2 to 4) also starts when all of these are true:

- the walk has no spans any more: the line was aborted, or nobody shows it
- the walker waits for the next entry of the list (it does not wait while entries come in time)
- the line is not line 0: large objects start there

The objects that are not at the walker at this time are lost for all their lines. A partial line and missing objects replace
the black lines. A frame without an aborted or missed line does not change. `WALK_DROP` does not count these objects.

**Front to back order (driver).** The walker keeps the first objects in draw order, thus the near objects must come
first. The driver changes the sequence of draw calls that the transform unit draws, if each of them is opaque with
`GL_LESS`, depth test and depth write, and has no stencil, logic operation, color mask, texture or pattern. Each other
draw call and each clear ends such a run. The key is the depth of the corner of the bounding box that is the nearest to
the eye. The driver sorts the descriptors of a run by the key, links them in this sequence and gives them the same set
of orders in ascending sequence. Thus the list sort still needs one pass. The depth buffer is the same for each
sequence. The color can differ from OpenGL ES where two draw calls have the same 16-bit depth at a pixel: OpenGL ES
shows the first one of the program, the driver shows the first one of its sequence. `SGPU_FRONT=0` keeps the sequence of
the program.

**Depth bands (driver, with `G_LINE_SKIP`).** A draw call that the near plane cuts is mostly a terrain from the eye to the
horizon. As one draw call it has the key 0 and is in front of all others, also its far parts. The driver has a box for
each 32 triangles of such a draw call (a leaf). It sorts the leaves into depth bands (two for each factor of 2 of the
distance) and makes descriptors for each band with the key and the orders of the band. Condition: the draw call is in a run
(see above), and the transform unit can draw all its visible leaves. The depth buffer stays the same. Where two triangles of
the same draw call have the same 16-bit depth at a pixel, the color can differ from OpenGL ES, as between two draw
calls. `SGPU_BANDS` = 0 (off), 1, 2, 4 or 8. Without `CAPS3` bit 26 the default is 0.

## 17. Linux software

### 17.2 API and libraries

| Layer | Files | Function |
|---|---|---|
| sgpuGL | `sw/sgpugl` | OpenGL ES 1.1 Common-Lite and EGL 1.4 subset (`GL_PROFILE.md`), back ends `sw`, `hw`, `ref`, `null`, `hwsim` |
| libsgpu | `sw/libsgpu` | list format (`sgpu_list.h`), triangle setup and sort models (`sgpu_tri.c`), transform model (`sgpu_xf.c`), reference renderer (`sgpu_ref.c`) |
| scenes and tools | `sw/gltests`, `sw/tools` | benchmark scenes, checks, vector generators |

The software back end of libsgpu (`sgpu_ref`) renders the same display list into a memory image. It is
the C reference renderer of the simulation (section 20.1). Thus the driver, the reference and the hardware use one
list format.

The scope is only OpenGL ES 1.1, no textures, no ES 2.0.

sgpuGL reads `CAPS` and `CAPS2` at run time. It uses only the options of the bitstream. If the bitstream has no Z16
or no Gouraud, the `sw` back end rasterizes the entries that need it into color runs on the CPU.

### 17.3 Driver

The driver is UIO (`uio_pdrv_genirq`, `generic-uio`):

| UIO map | Content |
|---|---|
| map 0 | SGPU registers (AXI4-Lite, 4 KiB) |
| map 1 | the DDR window (section 8.2) |
| interrupt | `irq_o`: frame start, list swap, end of a transform job (`IRQ_STATUS`, `IRQ_ENABLE`) |

## 18. RTL

The RTL is VHDL-2008. The simulators are GHDL and NVC (NVC for long runs). Vivado builds the
designs. The core uses `numeric_std`, inferred RAM and inferred DSP. It has no vendor primitives. The board design
adds clock buffers and `rgb2dvi`.

```
rtl/
  pkg/        sgpu_pkg, sgpu_list_pkg
  video/      sgpu_video_timing, sgpu_pattern_gen, sgpu_hud_overlay
  pixel/      sgpu_pixel_engine, sgpu_blend, sgpu_crc32
  linebuf/    sgpu_line_buffer, sgpu_lb_ram, sgpu_zbuf
  list/       sgpu_list_fetch, sgpu_list_sort, sgpu_list_expand
  geometry/   sgpu_line_walker, sgpu_tri_setup, sgpu_tri_setup_stream (G_SETUP_STREAM)
  fill/       sgpu_fill_unit, sgpu_blend_factors (G_BLEND_FULL), sgpu_stencil_line (G_STENCIL),
              sgpu_glyph_tex (G_TEXTURE), sgpu_test_fill (G_DIAGNOSTICS)
  lib/        sgpu_fifo, sgpu_bram_fifo, sgpu_skid, sgpu_reg_slice, dividers
  xform/      transform and light unit (section 7.10)
  control/    sgpu_axil_regs
  top/        sgpu_core, sgpu_axi_rd_share (G_XF_SHARE)
tb/
  unit/       fill, geometry, linebuf, list, pixel, video, xform
  frame/      tb_sgpu_s01, tb_sgpu_s03, tb_sgpu_sort_sys, tb_sgpu_xf_sys
```

The test benches have their own AXI memory model.

The options of `sgpu_core`, their dependencies and their value on the Zybo are in [OPTIONS.md](OPTIONS.md). The options of the transform unit are in section 7.10. The other generics are:

| Generic | Default | Zybo | Meaning |
|---|---|---|---|
| `G_PPC` | 1 | 1 | pixels for each video clock |
| `G_FILL_W` | 4 | 8 | pixels for each fill word (`CAPS` bits 11:8) |
| `G_MAX_WIDTH` | 1280 | 1920 | line buffer length |
| `G_X_BITS` | 13 | 13 | coordinate bits |
| `G_MAX_ACTIVE` | 512 | 2048 | active objects (section 7.3) |
| `G_LIST_DATA_W` | 64 | 64 | data width of the list fetcher |
| `G_NUM_RECT` | 4 | 4 | test rectangles (`G_DIAGNOSTICS`) |
| `G_PRESENT_CLKS` | 2^24 | 2^24 | core clocks without a frame until `STATUS.video` is 0 |
| `G_H_*`, `G_V_*` | 720p60 | 1080p60 | video timing of the pattern source, the size of the setup and the lines of the sort |

The experiments `G_PLANE_POOL`, `G_GOURAUD_POOL`, `G_RECIP_PLANES` and `G_SORT_SLICE` are off.

Coding rules: fixed point, pipeline registers at each DSP, minimum widths, clock enable, synchronous reset only on
control signals, no reset on data paths.

## 19. Register map and counters

The registers are in `rtl/control/sgpu_axil_regs.vhd` (AXI4-Lite, 32 bits, core clock). Only full 32-bit writes are
supported. The response is always OKAY. An address without a register reads as zero. `CTRL.clear` (bit 8) sets the
counters of the core side to zero.

| Offset | Name | Access | Content |
|---|---|---|---|
| 0x000 | `ID` | ro | 0x53475055 ("SGPU") |
| 0x004 | `VERSION` | ro | 0x00060000 |
| 0x008 | `CTRL` | rw | 1:0 mode (section 5), 5:4 pattern, 8 clear, 12 list (0 test rectangles, 1 display list), 13 write-back (`G_WRITE_BACK`, section 23; each write of `CTRL` sets it) |
| 0x00C | `STATUS` | ro | 0 video present, 1 commit pending |
| 0x010 | `VIDEO_SIZE` | ro | 12:0 active pixels of a line, 28:16 lines |
| 0x014 | `H_TOTAL` | ro | pixel clocks of a line |
| 0x018 | `FRAME_CLOCKS` | ro | pixel clocks of a frame |
| 0x01C | `FRAME_COUNT` | ro | frames since reset |
| 0x020 | `CRC_IN` | ro | CRC-32 of the source of the last frame (`G_DIAGNOSTICS`) |
| 0x024 | `CRC_OUT` | ro | CRC-32 of the output of the last frame |
| 0x028 | `LINE_MISS` | ro | lines without overlay |
| 0x02C | `FILL_ABORT` | ro | lines that the fill side stopped |
| 0x030 | `FILL_MAX_CLOCKS` | ro | maximum fill clocks for each line |
| 0x034 | `FILL_OPAQUE` | ro | opaque words of the fill unit (`G_FAST_CLEAR`: one word for the clear of a line) |
| 0x038 | `FILL_BLEND` | ro | blended words of the fill unit |
| 0x03C | `WALK_LIMIT` | rw | 15:0 active objects of a line while the line walker is late (`G_LATE_LIMIT`, `CAPS3` bit 25, section 16.4). 0 (reset): no limit. Without the option it reads 0. 16 line skip, 17 late skip (`G_LINE_SKIP`, `CAPS3` bit 26), 0 after a reset |
| 0x040 | `LIST_NEXT` | rw | 31:4 address of the next display list |
| 0x044 | `LIST_ACTIVE` | ro | address of the active display list |
| 0x048 | `LIST_MAX` | rw | 23:0 maximum units of a list (0: no limit) |
| 0x04C | `COMMIT` | rw | write 1: `LIST_NEXT` is the list from the next frame start. read 0: pending |
| 0x050 | `IRQ_STATUS` | rw | 0 frame start, 1 list swap, 2 transform job end. Write 1 clears |
| 0x054 | `IRQ_ENABLE` | rw | 2:0 (`irq_o` = 1 if a bit is 1 in both) |
| 0x058 | `SWAP_COUNT` | ro | list swaps since reset |
| 0x05C | `FRAME_STARTS` | ro | frame starts of the display list path |
| 0x060 | `WALK_SPANS` | ro | spans of the line walker |
| 0x064 | `WALK_DROP` | ro | objects dropped (active list full) |
| 0x068 | `WALK_ACTIVE_MAX` | ro | maximum active objects of a line |
| 0x06C | `LIST_ENTRIES` | ro | entries that the list fetcher read |
| 0x070 | `LIST_BURSTS` | ro | read bursts of the list fetcher |
| 0x074 | `LIST_RERR` | ro | read responses other than OKAY |
| 0x078 | `CAPS` | ro | options (section 7.5) |
| 0x07C | `LIST_UNSUP` | ro | entries that the configuration does not support (section 7.5) |
| 0x080 | `Z_FAIL` | ro | pixels that failed the Z test |
| 0x084 .. 0x08C | `TRI_IN`, `TRI_DROP`, `TRI_Y0ERR` | ro | triangle setup (section 7.6) |
| 0x090 .. 0x0AC | `SORT_*` | | list sort (section 7.7) |
| 0x0B0 | `TEX_ADDR` | wo | `G_TEXTURE`: word index of the texture upload (section 14), reads 0 |
| 0x0B4 | `TEX_DATA` | wo | `G_TEXTURE`: 32 texels, increments `TEX_ADDR`, reads 0 |
| 0x0B8 | `CAPS3` | ro | section 7.8 |
| 0x290 .. 0x298 | `STENCIL_IDX`, `_LO`, `_HI` | wo | `G_STENCIL_BITS` > 1: state table (section 14), reads 0 |
| 0x0BC | `CAPS2` | ro | section 7.10 |
| 0x0C0 .. 0x0FC | `VB_*`, `IDX_*` | | indexed entries (section 7.9) |
| 0x100 + 16 k | `RECT_X`, `RECT_Y`, `RECT_COLOR`, `RECT_CTRL` | rw | test rectangles (`G_DIAGNOSTICS`) |
| 0x200 .. 0x278 | `XF_*` | | transform and light unit (section 7.10) |
| 0x280 .. 0x28C | HUD | | section 9.1 |
| 0x2A0 | `WB_BASE` | rw | `G_WRITE_BACK`: 31:25 address of the picture memory (32 MiB, picture k = 1 to 3 at k · 8 MiB). 9:6 vertical strips (0 none, 2 to 15), 5:0 width of a strip in units of 32 pixels (number × width = line) |
| 0x2A4 | `WB_STAT` | ro | 0 option, 1 direct mode, 2 the reader shows a picture, 3 a picture waits, 5:4 displayed picture, 6 busy, 7 write error, 13:8 displayed pictures (modulo 64) |
| 0x2A8 | `WB_LINE` | rw | 12:0 core clocks between two lines of the display (rw), 31:16 lines that would be late in the direct mode (ro, `CTRL.clear`) |

sgpuGL gives the counters to the application (`sgpuGetFrameStats`, `GL_PROFILE.md` section 4.12). The CPU
values (CPU time, list sizes, fall backs) come from sgpuGL.

## 20. Simulation

| Item | Tool |
|---|---|
| Unit and frame test benches | VHDL-2008 with GHDL and NVC, `make SIM=nvc test-unit` |
| Images | PPM files (`textio`), PNG only in the Python tools |
| Reference renderer | the software back end of libsgpu (`sgpu_ref`, C) |
| Image compare | exact compare of all pixels, CRC-32 |

A frame test bench reads a display list (or a frame dump of sgpuGL) and runs frames with the real video timing. It
writes the output frames and the counters and compares the output with the reference. The frame tests also record the
deadline counters. Thus a simulation gives a cycle-exact performance value.

### 20.1 Reference renderer rules

The reference renderer and the RTL use the same coordinate system, clip rules, top-left rule, blend equations,
fixed-point rounding, priority order and depth rules. `sgpu_ref_render -c CAPS` renders a list as a configuration
does.

## 21. Tests

| ID | Test bench or check | What it checks |
|---|---|---|
| S01 | `tb_sgpu_s01` (with `G_DIAGNOSTICS`) | video passthrough: bypass, overlay, pattern, exact pixels, latency, clock stop |
| S03, S09 | `tb_sgpu_s03` | display lists on `sgpu_core`: rectangles, triangle lists, the options, a list change at the frame start |
| S07 | `make check-tri` (host), `tb_sgpu_line_walker`, `tb_sgpu_tri_setup` | triangles: top-left rule, no gaps, setup bit-exact |
| – | `tb_sgpu_blend` | the blend and the division by 255 for all 65536 products |
| – | `tb_sgpu_fill_unit`, `tb_sgpu_list_fetch`, `tb_sgpu_hud_overlay` | the fill unit, the list fetcher, the HUD mask |
| – | `tb_sgpu_list_sort`, `tb_sgpu_sort_sys` | list sort and index expander |
| – | `tb/unit/xform`, `tb_sgpu_xf_sys` | transform and light unit, a frame of sgpuGL on `sgpu_core` |
| – | `tb_sgpu_write_back` (`run-write-back`, `run-write-back-fit`) | write-back: each picture on the display is complete, mode changes, resets, strips |
| – | `sh sw/build.sh host check` | `sgpu_xf_check`, mutations, `sgpugl_check`, `sgpugl_xf_check`, `sgpu_math_check` |

`make SIM=nvc test-unit` runs the test benches.

On the board, `SGPU_XF_COMPARE=1` compares the list of the hardware with the software path in each frame, and
`SGPU_CRC_FRAME=n` compares `CRC_OUT` with the reference renderer.

## 22. Open items

| ID | Item |
|---|---|
| O10 | Drop by the lowest priority when the active list is full (section 7.3). Today the walker drops the top objects |
| O11 | A software budget for each line in the driver (section 16.4) |
| O12 | 12 more fraction bits for `dxl` and `dxr`: no double pixels at edges longer than 4000 pixels (section 7.4). A later format version |
| O16 | The cache hit rate of `G_HW_INDEX` depends on the vertex order. A vertex reorder in the software is a possible next step |
| O20 | The timing margin on the Zybo is negative ([PERFORMANCE.md](PERFORMANCE.md)) |
| O22 | Some benchmark levels need more than 2,048 active objects and more fill for each line |
| O23 | The CPU time of the driver limits scenes with some thousand draw calls (light set-up and descriptors) |

## 23. Write-back at overload (`G_WRITE_BACK`)

In the direct mode a line has a deadline: about 2,250 core clocks at 1080p60. If a scene needs more, a part of the
picture is missing. The write-back mode has no deadline. The same fill unit draws the lines at its own rate, the lines
go to the DDR memory, and the display shows complete pictures only. The cost: the frame rate is the rate of the
hardware, a frame comes 1 to 2 display frames later, and each new picture is written to the DDR (8.3 MB at
1080p). The read of the display is there in each mode.

The mode is an option on each level:

| Level | Rule |
|---|---|
| Bitstream | generic `G_WRITE_BACK` (default false: no logic, the reader addresses pass without a change), only the wrapper of the Zybo has it (`G_WRITE_BACK true` in `sgpu_config.tcl`). Needs `G_FOUR_LINES` and `G_SCISSOR` |
| Detection | `CAPS3` bit 30. Without it the registers read 0 and the driver does not write them |
| Permission | `SGPU_WRITEBACK`: 0 never, 1 or not set at overload, 2 always (tests). Also 24 MiB free in the list window, and a display frame buffer of the size of the mode with 32 bits for each pixel. Else: the direct mode and one line in the log |
| Choice | on after 3 frames with late lines or lost objects, not in the first 10 frames of a program; off after 2 seconds without a line that would be late in the direct mode (`WB_LINE`). If the overload comes back within 3 s, the next change back needs twice the time (up to 64 s) |

### 23.1 Data path

```
direct:      line buffer -> pixel engine -> blend over the frame buffer reader -> display
write-back:  line buffer -> pixel engine -> sgpu_write_back -> DDR (3 pictures) -> frame buffer reader -> display
```

`sgpu_write_back` (`rtl/pixel`) has a FIFO of 32 words of two pixels (distributed RAM), a writer (bursts of 128 bytes,
at most 8 open), the choice of the buffers, and an address exchange for the frame buffer reader. The read
address of the reader goes through the entity. At the first address of a frame, and only there, the entity selects the
picture that the reader gets. The reader and its Linux driver do not see this. Thus no second reader and no
second DDR port are necessary: on the Zybo the frame buffer reader uses only the read channels of HP0, and the pictures
use its write channels.

The pictures are XRGB8888 at `WB_BASE` + k · 8 MiB, k = 1 to 3. One is on the display, one can wait for the display, and
one gets the new frame. No address depends on the content, thus a write outside of these 24 MiB is not possible.

### 23.2 States of the pixel engine

| State | Function |
|---|---|
| `W_DIRECT` | the direct mode |
| `W_TEE` | one frame as in the direct mode, and also to the memory: the picture for the change |
| `W_SHOW` | direct mode until the reader shows this picture |
| `W_DRAIN` | one frame without overlay and line requests: the line buffer becomes empty |
| `W_RUN` | write-back: the engine requests up to 3 lines ahead and reads two pixels in each clock. A new frame starts when the writer is free and a new list waits |
| `W_BACK` | the line requests of the direct mode start with the next frame |

The change has no black and no mixed frame in both directions. After a reset, and when `CTRL` is written without bit 13
(as each driver without this option does), the reader gets its own addresses at the next frame start.

### 23.3 Vertical strips

The active list has room for `G_MAX_ACTIVE` objects of a line. More objects are lost, also without a deadline.
`WB_BASE` 9:0 divides the picture into 2 to 15 vertical strips. The hardware then draws the list one time for each strip,
the setup drops the triangles outside of the strip, and the walker clips the spans to it. Only the objects of the strip
need an entry. The driver uses strips only for frames that lose objects (`WALK_DROP`), because the list read and the
setup then run one time for each strip. The upper two bits of the line number have a code of the strip (1 for the first
one, then 2 and 3 in turn), a list change waits for the end of the last strip. If a line of a strip has more objects than the active list
with 15 strips too, they are lost (forest L3, some frames).

### 23.4 End of a program

`sw_term` and the signal handlers of the driver clear bit 13. A program that dies without them (SIGKILL) cannot do this.
For this case the driver starts a small guard process: it waits for the end of the program, clears the bit, waits until no job,
sort or list swap is open, and gives the console back. An open swap must end first: with the list mode off it never ends.
