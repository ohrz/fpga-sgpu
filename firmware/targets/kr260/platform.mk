#-----------------------------------------------------------------------------
# File       : platform.mk
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Platform   : KR260 (Kria K26, Zynq UltraScale+ XCK26)
#-----------------------------------------------------------------------------
# Description:
# Board profile, included by Makefiles/common.mk for each flow. Makefiles/arch-zynqmp.mk has the
# defaults for the variables that are not here.
#-----------------------------------------------------------------------------

PLATFORM_FLOWS			:= vivado sgpu kernel boot demo rootfs
PLATFORM_ARCH			:= zynqmp

# kernel: the device tree of the board and an overlay with the SGPU (dts/), one file after the build
KERNEL_XILINX_DEVICE_TREE := zynqmp-kr260-sgpu
KERNEL_DTB				:= zynqmp-kr260-sgpu.dtb
KERNEL_DTS_FILES		:= dts/zynqmp-kr260-sgpu.dtso
KERNEL_PATCHES			:= dts/0001-arm64-dts-zynqmp-kr260-sgpu.patch

# boot: the boot firmware is in the QSPI flash of the board. boot.scr loads the bitstream, there is no BOOT.bin
BOOT_FIRMWARE			:= qspi
BOOT_DEFAULT_TOPLEVEL	:= kr260_sgpu

# programs: the DisplayPort shows the picture of the PL
SGPU_BOARD_PROGRAMS		:= sw/dp-live.c

# rootfs: the FAT partition of the card (the card slot is a USB device)
ROOTFS_BOOT_DEV			:= /dev/sda1
