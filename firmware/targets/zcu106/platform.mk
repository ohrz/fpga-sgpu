#-----------------------------------------------------------------------------
# File       : platform.mk
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Platform   : ZCU106 (Zynq UltraScale+ XCZU7EV)
#-----------------------------------------------------------------------------
# Description:
# Board profile, included by Makefiles/common.mk for each flow. Makefiles/arch-zynqmp.mk has the
# defaults for the variables that are not here.
#-----------------------------------------------------------------------------

PLATFORM_FLOWS			:= vivado sgpu kernel boot demo rootfs
PLATFORM_ARCH			:= zynqmp

# kernel: the device tree of the board with the SGPU (dts/), it includes the one of the kernel
KERNEL_XILINX_DEVICE_TREE := zynqmp-zcu106-sgpu
KERNEL_DTB				:= zynqmp-zcu106-sgpu.dtb
KERNEL_DTS_FILES		:= dts/zynqmp-zcu106-sgpu.dts
KERNEL_PATCHES			:=

# boot: FSBL, PMU firmware, TF-A and U-Boot of soc-prebuilt-firmware
BOOT_FIRMWARE			:= soc-prebuilt
BOOT_SOC_PREBUILT_PATH	:= zcu106-zynqmp
BOOT_DEFAULT_TOPLEVEL	:= zcu106_sgpu

# rootfs: the FAT partition of the card
ROOTFS_BOOT_DEV			:= /dev/mmcblk0p1
