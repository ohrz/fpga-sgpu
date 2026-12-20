# Licenses

## Own work

Copyright (c) 2021-2026 OHRZ (Konstantin Schmidt)

| Path | License |
|---|---|
| `firmware/common/sgpu/{rtl,tb,syn}`, `firmware/common/hdl`, `firmware/targets/*/{hdl,tb,constraints,scripts}`, `firmware/common/scripts/*.tcl` | [CERN-OHL-S-2.0](CERN-OHL-S-2.0.txt) (strongly reciprocal) |
| all other files that are not in the table below | [GPL-2.0-or-later](GPL-2.0.txt) |

The source location for CERN-OHL-S-2.0 is <https://github.com/ohrz/fpga-sgpu>.

Both licenses permit commercial use, on the condition that the complete source stays open under the same license. For use in
a closed product, ask the author for a different license.

An AI coding assistant (Claude, Anthropic) helped to write this work.

## Parts of other projects

| Path | Origin | License |
|---|---|---|
| `firmware/common/sgpu/sw/ext/khronos/` | Khronos OpenGL ES and EGL headers | MIT and Apache-2.0, texts in that directory |
| `firmware/targets/zybo-z7-20/board_files/` | [Digilent vivado-boards](https://github.com/Digilent/vivado-boards), Copyright (c) 2021 Digilent, Inc. | [MIT](MIT-Digilent-vivado-boards.txt) |
| `firmware/common/linux/patches/` | changes of [linux-xlnx](https://github.com/Xilinx/linux-xlnx) | GPL-2.0 |
| `firmware/targets/zcu106/scripts/si5324_regs.py` | does the same calculation as the Si5324 driver of linux-xlnx | GPL-2.0 |
| `firmware/common/linux/sgpu-uio/` | driver for the Linux kernel | GPL-2.0 |
| `firmware/targets/zybo-z7-20/dts/` | based on the Linux device tree of the Zybo Z7 | GPL-2.0-or-later |

## Not included

The flows download these projects: linux-xlnx, u-boot-xlnx and soc-prebuilt-firmware (AMD), vivado-library (Digilent),
BusyBox, Ubuntu packages. Their licenses apply to them and to each image that contains them.
