# Measured values

All values are from the boards, at 1920 × 1080 and 60 Hz. The sections up to "How to get 60 fps" are for the Zybo Z7-20: core clock
150 MHz, 2,250 core clocks for each line. The last sections are for the other boards.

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

## ZCU106

The RTL and the options are the same as on the Zybo Z7-20. The core clock is 333 MHz, the limit of the memory ports of the
processor. A line has 4,933 core clocks (pixel clock 148.5 MHz). The processor is a Cortex-A53 at 1.2 GHz.

| Resource | Used | Device XCZU7EV-2 |
|---|---:|---:|
| LUT | 38,409 | 230,400 |
| FF | 39,306 | 460,800 |
| BRAM36 | 119.5 | 312 |
| URAM | 4 | 96 |
| DSP | 208 | 1,728 |

The timing is met: worst slack +0.028 ns, hold +0.010 ns, pulse width +0.002 ns. A build from this repository gave the
same file as the tested one, bit for bit (MD5 of `zcu106_sgpu.bit.bin`: `16623f5ce448b5733f0502465ef8c730`).

The show scenes voxel, clock, space and crystal run at 60 fps, and no line was lost. The benchmark scenes, 12 s each:

| Scene | fps Zybo | fps ZCU106 | CPU time Zybo | CPU time ZCU106 | `FILL_ABORT` ZCU106 | `DROP` ZCU106 |
|---|---:|---:|---:|---:|---:|---:|
| forest 1 | 60.0 | 60.0 | 3.8 ms | 1.5 ms | 0 | 0 |
| forest 2 | 60.0 | 60.0 | 15.1 ms | 6.0 ms | 0 | 214,885 |
| forest 3 | 22.1 | 53.1 | 45.2 ms | 18.6 ms | 0 | 464,971 |
| lights 1 | 60.0 | 60.0 | 1.3 ms | 0.5 ms | 0 | 0 |
| lights 2 | 60.0 | 60.0 | 3.9 ms | 1.4 ms | 0 | 0 |
| lights 3 | 44.1 | 60.0 | 10.6 ms | 3.7 ms | 0 | 0 |
| blend 1 | 60.0 | 60.0 | 3.4 ms | 1.0 ms | 0 | 0 |
| blend 2 | 60.0 | 60.0 | 11.2 ms | 3.1 ms | 30,825 | 0 |
| blend 3 | 26.8 | 60.0 | 37.4 ms | 10.7 ms | 50,704 | 525,419 |
| features 1 | 59.9 | 60.0 | 15.0 ms | 5.2 ms | 0 | 0 |
| features 2 | 43.3 | 60.0 | 23.1 ms | 8.3 ms | 0 | 0 |
| features 3 | 17.7 | 31.4 | 39.0 ms | 13.5 ms | 33,801 | 0 |

The limit of 2,048 active objects does not depend on the clock. Thus forest 2, forest 3 and blend 3 have `DROP` on this board
too.

These values are from a Linux system that loaded the bitstream while it was in operation. The show scenes also
run from the SD card image. Not tested: other displays and video modes, and
operation for many hours.

## KR260

The RTL and the options are the same as on the other boards. The core clock is 275 MHz: 300 MHz does not meet the timing
(worst slack −0.203 ns). A line has 4,074 core clocks. The processor is a Cortex-A53.

| Resource | Used | Device XCK26 |
|---|---:|---:|
| LUT | 37,208 | 117,120 |
| BRAM36 | 119.5 | 144 |
| URAM | 4 | 64 |
| DSP | 208 | 1,248 |

The timing is met: worst slack +0.039 ns, hold +0.010 ns. A build from this repository gave the same file
as the tested one, bit for bit (MD5 of `kr260_sgpu.bit.bin`: `3dd7a88206e17cd2430905d48965fa45`).

The show scenes voxel, clock, space, crystal and race run at 60 fps, and no line was lost. The benchmark scenes:

| Scene | fps Zybo | fps KR260 | fps ZCU106 | CPU time KR260 | `FILL_ABORT` KR260 | `DROP` KR260 |
|---|---:|---:|---:|---:|---:|---:|
| forest 1 | 60.0 | 60.0 | 60.0 | 1.3 ms | 0 | 0 |
| forest 2 | 60.0 | 60.0 | 60.0 | 5.5 ms | 0 | 214,208 |
| forest 3 | 22.1 | 48.5 | 53.1 | 16.9 ms | 0 | 464,075 |
| lights 1 | 60.0 | 60.0 | 60.0 | 0.4 ms | 0 | 0 |
| lights 2 | 60.0 | 60.0 | 60.0 | 1.3 ms | 0 | 0 |
| lights 3 | 44.1 | 60.0 | 60.0 | 3.4 ms | 0 | 0 |
| blend 1 | 60.0 | 60.0 | 60.0 | 0.9 ms | 0 | 0 |
| blend 2 | 60.0 | 60.0 | 60.0 | 2.8 ms | 36,737 | 0 |
| blend 3 | 26.8 | 60.0 | 60.0 | 9.7 ms | 59,191 | 347,394 |
| features 1 | 59.9 | 60.0 | 60.0 | 4.7 ms | 0 | 0 |
| features 2 | 43.3 | 60.0 | 60.0 | 7.6 ms | 0 | 0 |
| features 3 | 17.7 | 31.0 | 31.4 | 12.3 ms | 37,948 | 0 |

These values are from a Linux system that loaded the bitstream while it was in operation, with an active DisplayPort to HDMI
adapter and a capture device. The show scenes also run from the SD card image. Not tested: other displays, a
different KR260, and operation for many hours.

## RK7100

The RTL and the options are the same as on the other boards. The core clock is 240 MHz: 250 MHz does not meet the timing (worst
slack −0.164 ns, the DSP cascades of the transform unit). A line has 3,556 core clocks. The processor is a Cortex-A9 as on the
Zybo, with 800 MHz in place of 667 MHz.

| Resource | Used | Device XC7Z100-2 |
|---|---:|---:|
| LUT | 37,471 | 277,400 |
| FF | 38,122 | 554,800 |
| BRAM36 | 134 | 755 |
| DSP | 208 | 2,020 |

The timing is met: worst slack +0.077 ns, hold +0.036 ns. A build from this repository gave the same file
as the tested one, bit for bit (MD5 of `rk7100_sgpu.bit.bin`: `c373198e70db1b495c3e6e56dac44901`).

The show scenes voxel, clock, space, crystal and race run at 59.5 to 59.9 fps, and no line was lost. The benchmark scenes:

| Scene | fps Zybo | fps RK7100 | CPU time Zybo | CPU time RK7100 | `FILL_ABORT` RK7100 | `DROP` RK7100 |
|---|---:|---:|---:|---:|---:|---:|
| forest 1 | 60.0 | 60.0 | 3.8 ms | 3.2 ms | 0 | 0 |
| forest 2 | 60.0 | 60.0 | 15.1 ms | 12.3 ms | 0 | 213,926 |
| forest 3 | 22.1 | 26.8 | 45.2 ms | 37.3 ms | 0 | 468,001 |
| lights 1 | 60.0 | 60.0 | 1.3 ms | 1.0 ms | 0 | 0 |
| lights 2 | 60.0 | 60.0 | 3.9 ms | 3.2 ms | 0 | 0 |
| lights 3 | 44.1 | 60.0 | 10.6 ms | 8.7 ms | 0 | 0 |
| blend 1 | 60.0 | 60.0 | 3.4 ms | 2.7 ms | 0 | 0 |
| blend 2 | 60.0 | 60.0 | 11.2 ms | 9.3 ms | 41,400 | 0 |
| blend 3 | 26.8 | 33.1 | 37.4 ms | 30.2 ms | 63,875 | 323,235 |
| features 1 | 59.9 | 60.0 | 15.0 ms | 12.8 ms | 0 | 0 |
| features 2 | 43.3 | 51.3 | 23.1 ms | 19.0 ms | 543 | 0 |
| features 3 | 17.7 | 22.8 | 39.0 ms | 32.0 ms | 40,036 | 0 |

The processor sets the limit in forest 3, blend 3 and features 2.

These values are from a Linux system that loaded the bitstream while it was in operation, with a capture device. The show
scenes also run from the SD card image. Not tested: other displays, DVI, and operation for
many hours.
