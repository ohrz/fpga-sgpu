# Measured values: Zybo Z7-20

All values are from the board: 1920 × 1080 at 60 Hz, core clock 150 MHz, 2,250 core clocks for each line.

## Bitstream

A build from this repository with Vivado 2025.2 on the host of the author gave the same file, bit for bit (MD5 of `zybo-z7-20_sgpu.bit.bin`:
`dadbc67df7bf4e795511ff6ae1dbe77e`).

| Resource | Used | SGPU core alone | Device XC7Z020-1 |
|---|---:|---:|---:|
| LUT | 42,442 | 36,838 | 53,200 |
| FF | 47,546 | 38,151 | 106,400 |
| Slices | 13,160 | – | 13,300 |
| BRAM36 | 139 | 134 | 140 |
| DSP | 209 | 208 | 220 |

**The timing is not met.** The worst slack is −0.219 ns at 150 MHz (69 end points, total −3.8 ns). This build is tested on
one board. For a design with margin, decrease the core clock or remove options
([OPTIONS.md](OPTIONS.md)). The HDMI serializer is above the limit of the −1 device in each 1080p60 build (pulse
width −0.320 ns).

| Block | LUT | FF | BRAM36 | DSP |
|---|---:|---:|---:|---:|
| Transform and light unit | 13,460 | 12,601 | 8.5 | 49 |
| Triangle setup | 7,879 | 7,077 | 10.5 | 18 |
| Fill unit (8 pixels for each clock) | 7,100 | 7,820 | 1 | 122 |
| Line walker (2,048 active objects) | 2,335 | 3,462 | 79 | 16 |
| List sort and index expander | 3,175 | 3,154 | 10.5 | 0 |
| List fetch | 1,282 | 1,031 | 2.5 | 0 |
| Line buffer and Z buffer | 459 | 826 | 18 | 0 |
| Registers, pixel engine, HUD, clock crossings | 1,234 | 2,180 | 4 | 3 |

## Show scenes

`sgpu_gltest -m <scene> -l <level> -i`, with the HUD. No line was lost.

| Scene | Level | fps | Triangles | Draw calls | CPU time for each frame |
|---|---:|---:|---:|---:|---:|
| voxel | 3 | 60 | 17,200 to 24,800 | 107 to 197 | 3.4 to 9.6 ms |
| clock | 1 | 60 | 31,700 to 32,200 | 94 to 97 | 3.1 to 4.3 ms |
| space | 3 | 60 | 9,700 to 67,100 | 49 to 131 | 2.7 to 7.3 ms |
| crystal | 2 | 60 | 11,200 to 15,400 | 86 to 115 | 2.8 to 6.7 ms |
| race | 1 | 60 | 20,100 to 32,900 | 82 to 129 | 3.6 to 9.5 ms |

The values of race are from the first 40 s. Later seconds go down to 49 fps.

## Benchmark scenes

`sgpu_gltest -m <scene> -l <level>`, without the HUD, 10 s. `FILL_ABORT`: lines for each second that the fill unit did not
complete. `DROP`: objects for each second above the limit of 2,048 in one line. A frame rate of 60 with one of these
values above 0 is not a complete picture.

| Scene | Triangles | fps | CPU time | `FILL_ABORT` | `DROP` | Limit |
|---|---:|---:|---:|---:|---:|---|
| forest 1 | 33,092 | 60.0 | 3.8 ms | 0 | 0 | display |
| forest 2 | 132,368 | 60.0 | 15.1 ms | 615 | 513,346 | active objects |
| forest 3 | 405,728 | 22.1 | 45.2 ms | 3,975 | 1,405,252 | CPU, active objects |
| lights 1 | 13,712 | 60.0 | 1.3 ms | 0 | 0 | display |
| lights 2 | 41,024 | 60.0 | 3.9 ms | 0 | 0 | display |
| lights 3 | 116,132 | 44.1 | 10.6 ms | 3 | 0 | transform unit |
| blend 1 | 7,200 | 60.0 | 3.4 ms | 7,354 | 0 | fill rate |
| blend 2 | 19,200 | 60.0 | 11.2 ms | 55,270 | 0 | fill rate |
| blend 3 | 58,200 | 26.8 | 37.4 ms | 65,462 | 323,538 | CPU, fill rate, active objects |
| features 1 | 29,924 | 59.9 | 15.0 ms | 0 | 0 | display |
| features 2 | 119,204 | 43.3 | 23.1 ms | 12,017 | 0 | CPU, fill rate |
| features 3 | 477,604 | 17.7 | 39.0 ms | 40,695 | 0 | transform unit, list sort, list reads |

## How to get 60 fps

- The fill time is the first limit, not the number of triangles. A blended word costs 2 clocks. A hidden surface also costs
  fill time.
- The transform unit can do about 90,000 vertices in one frame.
- A draw call that crosses a clip plane costs CPU time for each of its triangles. Use small parts, each with its own
  bounding sphere.
- These draw calls go to the CPU: a light color of 4.0 or more, 8 lights together with stencil, logic
  operation or a special blend factor (7 lights are possible), `GL_POINTS`, and a `glViewport`
  for a part of the picture.
- A triangle has one alpha value. For a glow, use `GL_ONE`, `GL_ONE` and put the fall-off into the color.
