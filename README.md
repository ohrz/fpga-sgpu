# fpga-sgpu

The SGPU is a small 3D graphics processor for FPGAs, written in VHDL. It draws OpenGL ES 1.1 scenes at 1920 × 1080 and
60 frames per second on a Zynq-7020. It has **no frame buffer and no textures**: it renders each line a short time before
the display needs it.

| | |
|---|---|
| ![voxel](doc/img/show-voxel.gif)<br>**voxel**: islands of cubes by day and by night | ![space](doc/img/show-space.gif)<br>**space**: a station over a planet with rings, up to 67,000 triangles |
| ![clock](doc/img/show-clock.gif)<br>**clock**: a clockwork with a mirror floor | ![crystal](doc/img/show-crystal.gif)<br>**crystal**: a cave with a lake and seven moving lights |
| ![race](doc/img/show-race.gif)<br>**race**: hover racers at dusk, with a rear view mirror | |

The pictures are recordings of the HDMI output of a Zybo Z7-20. All five scenes run at 60 fps. Each scene is an
OpenGL ES 1.1 program ([source](firmware/common/sgpu/sw/gltests)), and the same source also runs on a PC.

> **Made with AI, based on experience.** An AI coding assistant (Claude, Anthropic) helped to write the code and the
> documents. The experience and the expertise of 25 years of FPGA development went into this project.

## Functions

- Transform and light in hardware: 8 lights, specular, spot, two-sided, fog
- Flat and Gouraud triangles, Z16 depth test, 8-bit stencil, all blend factors, logic operations, scissor, polygon offset
- 8 pixels for each clock at 150 MHz. An overload drops graphics and never stops the video
- The driver `sgpuGL` has the OpenGL ES 1.1 and EGL 1.4 calls. The CPU does what the bitstream cannot do
- Each function is a generic. The core has no vendor primitives
- A C model gives the same result as the hardware, bit for bit

```
 OpenGL ES program -> sgpuGL (CPU) -> lists in DDR memory
                                         |
   transform, light -> sort -> triangle setup -> line walker -> fill unit -> line buffer -> HDMI
```

## Boards

| Board | FPGA | Status |
|---|---|---|
| Digilent Zybo Z7-20 | XC7Z020-1 | 1080p60, core 150 MHz: 41,284 LUT, 139 BRAM36, 209 DSP. **The timing is not met** (worst slack −0.130 ns): tested on one board |
| AMD ZCU106 | XCZU7EV-2 | 1080p60, core 333 MHz: 36,760 LUT, 119.5 BRAM36, 4 URAM, 208 DSP. The timing is met. Release v0.1 is tested on one board, the bitstream of v0.2 is not |
| AMD KR260 | XCK26-2LV | 1080p60 on the DisplayPort, core 275 MHz: 35,582 LUT, 119.5 BRAM36, 4 URAM, 208 DSP. The timing is met. Release v0.1 is tested on one board, the bitstream of v0.2 is not |
| RK7100 | XC7Z100-2 | 1080p60, core 240 MHz: 35,661 LUT, 134 BRAM36, 208 DSP. The timing is met. Release v0.1 is tested on one board, the bitstream of v0.2 is not |

[PORTING.md](doc/PORTING.md) tells how to add a board.

## Performance

Measured on the Zybo Z7-20 at 1080p60, core clock 150 MHz. More values: [PERFORMANCE.md](doc/PERFORMANCE.md).

| | Value |
|---|---:|
| Fill rate, opaque or blended | 1,120 Mpixel/s, 9 full screen layers at 60 fps (theoretical 1,200 Mpixel/s) |
| Fill rate with depth test and depth write | 995 Mpixel/s, 8 full screen layers at 60 fps |
| Visible triangles at 60 fps | 200,000 in each frame with one color, 180,000 Gouraud: 12.0 and 10.8 million/s |
| Transform and light, 1 directional light | 18.8 million triangles/s, 10.3 million vertices/s |
| Transform and light, 8 positional lights with specular | 7.1 million triangles/s, 3.9 million vertices/s |
| Scene with 8 lights | 116,132 triangles at 60 fps |

## Try it

Download the SD card image of your board from [Releases](https://github.com/ohrz/fpga-sgpu/releases) and write it to a card, for
example with balenaEtcher or Raspberry Pi Imager. On Linux (this erases the card):

    xz -dc fpga-sgpu-demo-<board>.img.xz | sudo dd of=/dev/sdX bs=4M conv=fsync

| Board | Start from the SD card | 1080p60 display |
|---|---|---|
| Zybo Z7-20 | jumper JP5 to SD | HDMI TX |
| ZCU106 | switch SW6 to SD | HDMI output |
| KR260 | no switch. Remove all USB disks | DisplayPort monitor, or an **active** adapter to HDMI |
| RK7100 | boot mode of the board to SD | HDMI output |

The scenes start after some seconds. The image has no network and no password, and it writes nothing to the card.

## Build

Vivado 2025.2 on Ubuntu 24.04. The packages are in [BUILD.md](doc/BUILD.md).

    source /opt/Xilinx/2025.2/Vivado/settings64.sh
    PLATFORM=zybo-z7-20 make demo-image                           # bitstream, U-Boot, Linux, SD card image with the scenes
    PLATFORM=zybo-z7-20 FLOW=demo SDCARD=/dev/sdX make write      # erases the card

The other boards are `zcu106`, `kr260` and `rk7100`. `make image` makes an image with Ubuntu and SSH. To run the tests without a board and without Vivado:

    make test

## Documents

| Document | Content |
|---|---|
| [BUILD.md](doc/BUILD.md) | packages, build steps, use of the board, tests |
| [PORTING.md](doc/PORTING.md) | a new board |
| [OPTIONS.md](doc/OPTIONS.md) | the generics of the core |
| [PERFORMANCE.md](doc/PERFORMANCE.md) | area, timing, frame rates of the boards |
| [ARCHITECTURE.md](doc/ARCHITECTURE.md) | the hardware, the list format, the registers |
| [GL_PROFILE.md](doc/GL_PROFILE.md) | the OpenGL ES profile and the driver |

## License

Open source with copyleft: the hardware (VHDL, constraints, Tcl) has the license
[CERN-OHL-S-2.0](LICENSES/CERN-OHL-S-2.0.txt), the software and the build flow have the license
[GPL-2.0-or-later](LICENSES/GPL-2.0.txt). If you give a product with this design to other persons, you must also give them
its complete source under the same license. For use in a closed product, ask the author for a different license.
Details and parts of other projects: [LICENSES](LICENSES/README.md).

This is a hobby project without warranty. It has no connection to Khronos, AMD or Digilent. OpenGL® is a
registered trademark of Hewlett Packard Enterprise, used by permission by Khronos. The SGPU has a subset of the OpenGL ES
1.1 functions. It did not go through the Khronos conformance process and is not a conformant implementation.
