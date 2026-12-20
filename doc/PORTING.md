# Port to a new board

A board is one directory, `firmware/targets/<board>/`. Nothing else in the repository knows the board. The examples
are the Zybo Z7-20 and the RK7100 (Zynq-7000), and the ZCU106 and the KR260 (Zynq UltraScale+).

| File | Content |
|---|---|
| `platform.mk` | the profile: flows, architecture (`zynq` or `zynqmp`), device tree, boot. Start with a copy of [_template/platform.mk](../firmware/targets/_template/platform.mk) |
| `scripts/<version>/<design>.tcl` | the block design: processor, clocks, display, SGPU, HDMI |
| `scripts/<version>/sgpu_config.tcl` | the options of the SGPU for this board |
| `hdl/` | the wrapper of `sgpu_core` (the video output and the pixel clock of the board) |
| `constraints/` | pins, clocks and, if necessary, fixed block RAM places |
| `dts/` | the device tree with the SGPU node and its reserved memory |
| `files/` | `uEnv.txt` (kernel arguments), optional `kernel.config` and `rootfs/` (more files for the board) |

## What the core needs

1. **Two clocks.** The core clock (Zybo: 150 MHz) and the pixel clock. At 1 pixel for each clock, a 1080p60 line is
   14.8 µs. A higher core clock gives more fill time for each line.
2. **A video stream** with sync signals (RGB888) at the input and the same stream at the output, 7 clocks later (11 with
   the HUD). The source can be a frame buffer read or a constant color with the video timing.
3. **AXI ports to the DDR memory**, 64 bits: `m_sort_axi` (list sort), `m_xf_axi` (transform unit and list fetch with
   `G_XF_SHARE`). Without `G_XF_PORT` the list fetch uses `m_axi`. Do not use the port group of the frame buffer.
4. **AXI4-Lite**, 4 KiB, for the registers, and one interrupt line.
5. **A DDR window** for the lists. The Zybo has 160 MiB. The addresses have 32 bits: the window must be below 4 GiB.

## Device tree

The driver uses UIO. Map 0 has the registers, map 1 the DDR window:

```dts
reserved-memory {
	sgpu-lists@36000000 { reg = <0x36000000 0x0a000000>; no-map; };
};
sgpu@43c30000 {
	compatible = "generic-uio";
	reg = <0x43c30000 0x10000>, <0x36000000 0x0a000000>;
	interrupts = <0 34 4>;
};
```

Without reserved memory, and on each 64-bit processor, use the driver `sgpu_uio` ([source](../firmware/common/linux/sgpu-uio/sgpu_uio.c)). It takes the list memory
from CMA and gives the same two maps. The option `CONFIG_UIO_SGPU` puts it into the kernel. The kernel arguments must have
`cma=256M`:

```dts
sgpu@a0000000 {
	compatible = "konstantin,sgpu-uio";
	reg = <0x0 0xa0000000 0x0 0x10000>;
	interrupts = <0 89 4>;
	konstantin,list-bytes = <0x0a000000>;
};
```

A Zynq UltraScale+ also needs a node `xlnx,afi-fpga` with the widths of the PS-PL ports
([example](../firmware/targets/zcu106/dts/zynqmp-zcu106-sgpu.dts)).

A board without a frame buffer can use the wrapper `firmware/common/hdl/sgpu_axi_video.vhd`: it has AXI4 ports and a black
picture as the source (`sgpu_axi3_video.vhd`: AXI3 for the Zynq-7000). `firmware/common/hdl/hdmi-tx` makes the HDMI symbols. The KR260 uses the DisplayPort of the
processor in place of a transmitter in the FPGA.

## Steps

1. Copy `_template` to `firmware/targets/<board>` and fill in `platform.mk`.
2. Start with a small configuration ([OPTIONS.md](OPTIONS.md), "Useful configurations"). The driver adapts to the
   bitstream.
3. Run `sgpu_gltest -m torus -l 1`. With `SGPU_XF_COMPARE=1` the driver compares each list of the hardware with the C
   model. With `SGPU_CRC_FRAME=20` it compares the CRC of the picture with the reference renderer.
4. Add the options until the area or the timing is at its limit.

The RTL has no vendor primitives. `G_PPC` (more than 1 pixel for each clock, for 4K) exists in the interface, but only
the value 1 is built and tested.
