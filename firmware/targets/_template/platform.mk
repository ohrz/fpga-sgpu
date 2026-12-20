#-----------------------------------------------------------------------------
# File       : platform.mk
# Platform   : <board> (<part>)
#-----------------------------------------------------------------------------
# Description:
# Board profile, included by Makefiles/common.mk for each flow. Copy this directory to firmware/targets/<board>
# (doc/PORTING.md). Makefiles/arch-<PLATFORM_ARCH>.mk has the defaults for the variables that are not here.
#-----------------------------------------------------------------------------

# the flows that this board has
PLATFORM_FLOWS			:= vivado sgpu kernel uboot boot demo rootfs
# zynq (Zynq-7000) or zynqmp (Zynq UltraScale+)
PLATFORM_ARCH			:= zynq

# vivado: IP sources of firmware/common/checkouts.txt, options of the XSA export
VIVADO_SETUP_CHECKOUTS	:=
VIVADO_XSA_EXPORT_ARGS	:= --fixed

# sgpu: more programs of the board, for example for the video mode
SGPU_BOARD_PROGRAMS		:=

# kernel: device tree of the kernel configuration, the one that boots, and the files for the kernel tree
KERNEL_XILINX_DEVICE_TREE :=
KERNEL_DTB				:=
KERNEL_DTS_FILES		:=
KERNEL_PATCHES			:=

# uboot
UBOOT_DEFCONFIG			:=
UBOOT_DEVICE_TREE		:=
UBOOT_DTS_FILES			:=
UBOOT_PATCHES			:=

# boot: files = FSBL and U-Boot from the flows; soc-prebuilt = the files of soc-prebuilt-firmware (zynqmp),
# BOOT_SOC_PREBUILT_PATH is the directory of the board in it; qspi = the boot firmware is in the flash of the board,
# boot.scr loads the bitstream
BOOT_FSBL_UART			:= ps7_uart_0
BOOT_FIRMWARE			:= files
BOOT_DEFAULT_TOPLEVEL	:= <board>_sgpu

# rootfs: the FAT partition of the card
ROOTFS_BOOT_DEV			:= /dev/mmcblk0p1
