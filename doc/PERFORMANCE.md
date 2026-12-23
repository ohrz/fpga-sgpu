# Measured values

All values are from the boards, at 1920 × 1080 and 60 Hz. The sections up to "How to get 60 fps" are for the Zybo Z7-20: core clock
150 MHz, 2,250 core clocks for each line. The last sections are for the other boards.

## Bitstream

A build from this repository with Vivado 2025.2 on the host of the author gave the same file as the tested one, bit for bit (MD5 of `zybo-z7-20_sgpu.bit.bin`:
`9c1beba0385ba906a891dd5a575ffe62`).

| Resource | Used | SGPU core alone | Device XC7Z020-1 |
|---|---:|---:|---:|
| LUT | 41,284 | 35,626 | 53,200 |
| FF | 45,519 | 36,089 | 106,400 |
| Slices | 13,039 | – | 13,300 |
| BRAM36 | 139 | 134 | 140 |
| DSP | 209 | 208 | 220 |

**The timing is not met.** The worst slack is −0.130 ns at 150 MHz (120 end points, total −5.5 ns). This build is tested on
one board. For a design with margin, decrease the core clock or remove options
([OPTIONS.md](OPTIONS.md)). The HDMI serializer is above the limit of the −1 device in each 1080p60 build (pulse
width −0.320 ns).

| Block | LUT | FF | BRAM36 | DSP |
|---|---:|---:|---:|---:|
| Transform and light unit | 13,291 | 12,444 | 8.5 | 49 |
| Triangle setup | 6,968 | 6,754 | 10.5 | 18 |
| Fill unit (8 pixels for each clock) | 6,015 | 6,137 | 1 | 122 |
| Line walker (2,048 active objects) | 2,738 | 3,519 | 79 | 16 |
| List sort and index expander | 3,418 | 3,164 | 10.5 | 0 |
| List fetch | 1,537 | 1,056 | 2.5 | 0 |
| Line buffer and Z buffer | 494 | 797 | 18 | 0 |
| Registers, pixel engine, HUD, clock crossings | 1,206 | 2,171 | 4 | 3 |

## Show scenes

`sgpu_gltest -m <scene> -l <level> -i`, with the HUD. No line was lost.

| Scene | Level | fps | Triangles | Draw calls | CPU time for each frame |
|---|---:|---:|---:|---:|---:|
| voxel | 3 | 60 | 17,200 to 24,800 | 107 to 197 | 2.2 to 7.8 ms |
| clock | 1 | 60 | 31,700 to 32,200 | 94 to 97 | 2.8 to 4.0 ms |
| space | 3 | 60 | 9,700 to 67,100 | 49 to 131 | 2.3 to 6.1 ms |
| crystal | 2 | 60 | 11,200 to 15,400 | 86 to 115 | 2.5 to 5.7 ms |
| race | 1 | 60 | 20,100 to 32,900 | 82 to 129 | 3.6 to 9.5 ms |

The values of race are from the first 40 s. Later seconds go down to 49 fps.

## Peak rates

`sudo sgpu_perf` ([source](../firmware/common/sgpu/sw/tools/sgpu_perf.c)) measures each part alone. It increases the load until a line
is not complete. All pictures in these tables are complete: no lost line and no lost object.

**Summary**

| | Value |
|---|---:|
| Fill rate, theoretical | 1,200 Mpixel/s (8 pixels × 150 MHz) |
| Fill rate at 60 fps, opaque or blended | 1,120 Mpixel/s: 9 layers of the full screen |
| Fill rate at 60 fps, with depth test and depth write | 995 Mpixel/s: 8 layers of the full screen |
| Visible triangles at 60 fps, one color each | 200,000 in each frame = 12.0 million/s |
| Visible triangles at 60 fps, Gouraud | 180,000 in each frame = 10.8 million/s |
| Transform unit, 1 directional light | 10.3 million vertices/s, 18.8 million triangles/s |
| Transform unit, 8 positional lights with specular | 3.9 million vertices/s, 7.1 million triangles/s |
| Lights | 8 for each draw call |
| Objects in one line | 2,048 |

**Fill rate.** Layers of 1920 × 1080 pixels, back to front, thus each pixel of each layer is drawn. 1920 × 1080 at 60 Hz are 124 Mpixel/s.

| Layers | Complete at 60 fps | Rate |
|---|---:|---:|
| opaque, one color | 9 | 1,120 Mpixel/s |
| opaque, depth test and depth write | 8 | 996 Mpixel/s |
| opaque, Gouraud, depth test and depth write | 8 | 995 Mpixel/s |
| blended, `GL_SRC_ALPHA`, `GL_ONE_MINUS_SRC_ALPHA` | 9 | 1,119 Mpixel/s |
| blended, `GL_ONE`, `GL_ONE` | 9 | 1,120 Mpixel/s |

This is the best case: long spans. A span always costs complete words of 8 pixels, so a small triangle has a much lower rate. In a
short span, a blended word can also wait for the word before it.

**Triangles.** A grid of small triangles over the full screen, all visible, with depth test. The mesh is in buffer objects (561
vertices for 1,024 triangles).

| Triangles | Complete at 60 fps | Rate | Size of a triangle | CPU time |
|---|---:|---:|---:|---:|
| one color each, no light | 200,704 | 12.0 million/s | 9.5 pixels | 1.6 ms |
| one color each, 1 directional light | 200,704 | 12.0 million/s | 9.5 pixels | 1.7 ms |
| Gouraud, 1 directional light | 180,224 | 10.8 million/s | 10.6 pixels | 1.6 ms |

Behind this limit, some lines are not complete (`FILL_ABORT`). The grid has the same number of triangles in each line. A scene with
many triangles in a few lines reaches the limit of a line earlier.

**Lights.** The transform unit alone, clocks for each vertex and triangles for each second:

| Lights | Directional | Directional, specular | Positional | Positional, specular |
|---:|---:|---:|---:|---:|
| 1 | 14.6 clocks, 18.8 M/s | 16.6 clocks, 16.5 M/s | 20.5 clocks, 13.4 M/s | 20.7 clocks, 13.2 M/s |
| 2 | 14.6 clocks, 18.8 M/s | 18.6 clocks, 14.7 M/s | 21.9 clocks, 12.5 M/s | 22.4 clocks, 12.2 M/s |
| 3 | 14.6 clocks, 18.8 M/s | 20.5 clocks, 13.4 M/s | 23.7 clocks, 11.6 M/s | 24.4 clocks, 11.2 M/s |
| 4 | 14.5 clocks, 18.8 M/s | 22.4 clocks, 12.2 M/s | 25.9 clocks, 10.6 M/s | 27.1 clocks, 10.1 M/s |
| 5 | 14.5 clocks, 18.9 M/s | 24.4 clocks, 11.2 M/s | 28.0 clocks, 9.8 M/s | 29.2 clocks, 9.4 M/s |
| 6 | 14.4 clocks, 19.0 M/s | 26.4 clocks, 10.4 M/s | 31.3 clocks, 8.8 M/s | 31.8 clocks, 8.6 M/s |
| 7 | 15.8 clocks, 17.3 M/s | 29.4 clocks, 9.3 M/s | 33.7 clocks, 8.1 M/s | 35.2 clocks, 7.8 M/s |
| 8 | 17.3 clocks, 15.8 M/s | 33.4 clocks, 8.2 M/s | 38.8 clocks, 7.1 M/s | 38.8 clocks, 7.1 M/s |

Without light a vertex costs 14.4 clocks, thus up to 6 directional lights without specular are free. The clocks include the triangles
of the mesh (1.8 for each vertex) and the memory accesses. In one frame of 1/60 s the unit can do 172,000 vertices with 1 directional
light and 64,500 vertices with 8 positional lights.

## Benchmark scenes

`sgpu_gltest -m <scene> -l <level>`, without the HUD, 12 s. `FILL_ABORT`: lines for each second that the fill unit did not
complete. `DROP`: objects for each second above the limit of 2,048 in one line. A frame rate of 60 with one of these
values above 0 is not a complete picture. No line was missing (`LINE_MISS` = 0).

- forest: up to 2,000 trees with many small triangles, 1 directional light, fog
- lights: 8 moving lights (2 directional, 1 spot, 5 positional), specular, two-sided light, `GL_NORMALIZE`
- blend: 1,500 to 20,000 particles with 8 different blend functions, triangles with alpha test
- features: mirror with stencil, clip plane, polygon offset, color mask, scissor, logic operation, lines, points, fog

| Scene | Triangles | fps | Triangles for each second | CPU time | `FILL_ABORT` | `DROP` | Limit |
|---|---:|---:|---:|---:|---:|---:|---|
| forest 1 | 33,092 | 60.0 | 2.0 M | 2.8 ms | 0 | 0 | display |
| forest 2 | 132,368 | 60.0 | 7.9 M | 10.3 ms | 202 | 310,180 | active objects |
| forest 3 | 405,728 | 28.5 | 11.6 M | 35.1 ms | 1,758 | 1,154,747 | CPU, active objects |
| lights 1 | 13,712 | 60.0 | 0.8 M | 0.9 ms | 0 | 0 | display |
| lights 2 | 41,024 | 60.0 | 2.5 M | 3.1 ms | 0 | 0 | display |
| lights 3 | 116,132 | 60.0 | 7.0 M | 9.6 ms | 0 | 0 | display |
| blend 1 | 7,200 | 60.0 | 0.4 M | 2.4 ms | 1,150 | 0 | fill rate |
| blend 2 | 19,200 | 60.0 | 1.2 M | 9.3 ms | 52,949 | 0 | fill rate |
| blend 3 | 58,200 | 32.9 | 1.9 M | 30.4 ms | 65,177 | 322,060 | CPU, fill rate, active objects |
| features 1 | 29,924 | 60.0 | 1.8 M | 10.0 ms | 0 | 0 | display |
| features 2 | 119,204 | 60.0 | 7.2 M | 12.5 ms | 3,490 | 0 | fill rate |
| features 3 | 477,604 | 21.0 | 10.0 M | 20.0 ms | 28,924 | 0 | memory bandwidth |

The time of the transform unit for a frame:

| Scene | Clocks | Time | Triangles for each second of this time |
|---|---:|---:|---:|
| forest 1 | 304,586 | 2.0 ms | 16.3 M |
| forest 2 | 1,213,614 | 8.1 ms | 16.4 M |
| forest 3 | 3,866,990 | 25.8 ms | 15.7 M |
| lights 1 | 225,737 | 1.5 ms | 9.1 M |
| lights 2 | 742,507 | 5.0 ms | 8.3 M |
| lights 3 | 2,151,246 | 14.3 ms | 8.1 M |
| features 1 | 445,453 | 3.0 ms | 10.1 M |
| features 2 | 1,494,298 | 10.0 ms | 12.0 M |
| features 3 | 5,563,322 | 37.1 ms | 12.9 M |

The triangles of these two tables are the triangles of the draw calls. Triangles behind the camera or on the back of an object are
included, they do not reach the fill unit.

## How to get 60 fps

- The fill time is the first limit, not the number of triangles. A hidden surface also costs
  fill time.
- The transform unit can do 64,500 vertices (8 positional lights) to 172,000 vertices (1 directional light) in one frame.
- A draw call that crosses a clip plane costs CPU time for each of its triangles. Use small parts, each with its own
  bounding sphere.
- These draw calls go to the CPU: a light color of 4.0 or more, 8 lights together with stencil, logic
  operation or a special blend factor (7 lights are possible), `GL_POINTS`, and a `glViewport`
  for a part of the picture.
- A triangle has one alpha value. For a glow, use `GL_ONE`, `GL_ONE` and put the fall-off into the color.

## ZCU106

The RTL is the same as on the Zybo Z7-20, [OPTIONS.md](OPTIONS.md) tells the different options. The core clock is 333 MHz, the limit of the memory ports of the
processor. A line has 4,933 core clocks (pixel clock 148.5 MHz). The processor is a Cortex-A53 at 1.2 GHz.

| Resource | Used | Device XCZU7EV-2 |
|---|---:|---:|
| LUT | 36,760 | 230,400 |
| FF | 36,835 | 460,800 |
| BRAM36 | 119.5 | 312 |
| URAM | 4 | 96 |
| DSP | 208 | 1,728 |

The timing is met: worst slack +0.109 ns, hold +0.010 ns, pulse width +0.002 ns (MD5 of `zcu106_sgpu.bit.bin`:
`12e73eb9932302e2429e36d58a19aa7d`). This bitstream is not tested on the board. The values below are from release v0.1.

The show scenes voxel, clock, space and crystal run at 60 fps, and no line was lost. The benchmark scenes, 12 s each, with release v0.1:

| Scene | fps ZCU106 | CPU time ZCU106 | `FILL_ABORT` ZCU106 | `DROP` ZCU106 |
|---|---:|---:|---:|---:|
| forest 1 | 60.0 | 1.5 ms | 0 | 0 |
| forest 2 | 60.0 | 6.0 ms | 0 | 214,885 |
| forest 3 | 53.1 | 18.6 ms | 0 | 464,971 |
| lights 1 | 60.0 | 0.5 ms | 0 | 0 |
| lights 2 | 60.0 | 1.4 ms | 0 | 0 |
| lights 3 | 60.0 | 3.7 ms | 0 | 0 |
| blend 1 | 60.0 | 1.0 ms | 0 | 0 |
| blend 2 | 60.0 | 3.1 ms | 30,825 | 0 |
| blend 3 | 60.0 | 10.7 ms | 50,704 | 525,419 |
| features 1 | 60.0 | 5.2 ms | 0 | 0 |
| features 2 | 60.0 | 8.3 ms | 0 | 0 |
| features 3 | 31.4 | 13.5 ms | 33,801 | 0 |

The limit of 2,048 active objects does not depend on the clock. Thus forest 2, forest 3 and blend 3 have `DROP` on this board
too.

These values are from a Linux system that loaded the bitstream while it was in operation. The show scenes also
run from the SD card image. Not tested: other displays and video modes, and
operation for many hours.

## KR260

The RTL is the same as on the other boards, [OPTIONS.md](OPTIONS.md) tells the options. The core clock is 275 MHz: 300 MHz does not meet the timing
(worst slack −0.203 ns). A line has 4,074 core clocks. The processor is a Cortex-A53.

| Resource | Used | Device XCK26 |
|---|---:|---:|
| LUT | 35,582 | 117,120 |
| BRAM36 | 119.5 | 144 |
| URAM | 4 | 64 |
| DSP | 208 | 1,248 |

The timing is met: worst slack +0.080 ns, hold +0.008 ns (MD5 of `kr260_sgpu.bit.bin`: `dff8a6a6ad22a717daebb0b75f2faa68`).
This bitstream is not tested on the board. The values below are from release v0.1.

The show scenes voxel, clock, space, crystal and race run at 60 fps, and no line was lost. The benchmark scenes, with release v0.1:

| Scene | fps KR260 | CPU time KR260 | `FILL_ABORT` KR260 | `DROP` KR260 |
|---|---:|---:|---:|---:|
| forest 1 | 60.0 | 1.3 ms | 0 | 0 |
| forest 2 | 60.0 | 5.5 ms | 0 | 214,208 |
| forest 3 | 48.5 | 16.9 ms | 0 | 464,075 |
| lights 1 | 60.0 | 0.4 ms | 0 | 0 |
| lights 2 | 60.0 | 1.3 ms | 0 | 0 |
| lights 3 | 60.0 | 3.4 ms | 0 | 0 |
| blend 1 | 60.0 | 0.9 ms | 0 | 0 |
| blend 2 | 60.0 | 2.8 ms | 36,737 | 0 |
| blend 3 | 60.0 | 9.7 ms | 59,191 | 347,394 |
| features 1 | 60.0 | 4.7 ms | 0 | 0 |
| features 2 | 60.0 | 7.6 ms | 0 | 0 |
| features 3 | 31.0 | 12.3 ms | 37,948 | 0 |

These values are from a Linux system that loaded the bitstream while it was in operation, with an active DisplayPort to HDMI
adapter and a capture device. The show scenes also run from the SD card image. Not tested: other displays, a
different KR260, and operation for many hours.

## RK7100

The RTL is the same as on the other boards, [OPTIONS.md](OPTIONS.md) tells the options. The core clock is 240 MHz: 250 MHz does not meet the timing (worst
slack −0.164 ns, the DSP cascades of the transform unit). A line has 3,556 core clocks. The processor is a Cortex-A9 as on the
Zybo, with 800 MHz in place of 667 MHz.

| Resource | Used | Device XC7Z100-2 |
|---|---:|---:|
| LUT | 35,661 | 277,400 |
| FF | 35,188 | 554,800 |
| BRAM36 | 134 | 755 |
| DSP | 208 | 2,020 |

The timing is met: worst slack +0.010 ns, hold +0.044 ns (MD5 of `rk7100_sgpu.bit.bin`: `d57041132b12bdd1f5a0e373483e5312`).
This bitstream is not tested on the board. The values below are from release v0.1.

The show scenes voxel, clock, space, crystal and race run at 59.5 to 59.9 fps, and no line was lost. The benchmark scenes, with release v0.1:

| Scene | fps RK7100 | CPU time RK7100 | `FILL_ABORT` RK7100 | `DROP` RK7100 |
|---|---:|---:|---:|---:|
| forest 1 | 60.0 | 3.2 ms | 0 | 0 |
| forest 2 | 60.0 | 12.3 ms | 0 | 213,926 |
| forest 3 | 26.8 | 37.3 ms | 0 | 468,001 |
| lights 1 | 60.0 | 1.0 ms | 0 | 0 |
| lights 2 | 60.0 | 3.2 ms | 0 | 0 |
| lights 3 | 60.0 | 8.7 ms | 0 | 0 |
| blend 1 | 60.0 | 2.7 ms | 0 | 0 |
| blend 2 | 60.0 | 9.3 ms | 41,400 | 0 |
| blend 3 | 33.1 | 30.2 ms | 63,875 | 323,235 |
| features 1 | 60.0 | 12.8 ms | 0 | 0 |
| features 2 | 51.3 | 19.0 ms | 543 | 0 |
| features 3 | 22.8 | 32.0 ms | 40,036 | 0 |

The processor sets the limit in forest 3, blend 3 and features 2.

These values are from a Linux system that loaded the bitstream while it was in operation, with a capture device. The show
scenes also run from the SD card image. Not tested: other displays, DVI, and operation for
many hours.
