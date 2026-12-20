#-----------------------------------------------------------------------------
# File       : platform.mk
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Platform   : Zybo Z7-20 (XC7Z020-1)
#-----------------------------------------------------------------------------
# Description:
# Board profile, included by Makefiles/common.mk for each flow. Makefiles/arch-zynq.mk has the
# defaults for the variables that are not here.
#-----------------------------------------------------------------------------

PLATFORM_FLOWS			:= vivado sgpu kernel uboot boot demo rootfs
PLATFORM_ARCH			:= zynq

# vivado: the Digilent IP rgb2dvi; a fixed XSA for the FSBL
VIVADO_SETUP_CHECKOUTS	:= vivado-library
VIVADO_XSA_EXPORT_ARGS	:= --fixed

# sgpu: the video mode of the HDMI output
SGPU_BOARD_PROGRAMS		:= sw/hdmi-mode.c

# kernel: the DTS files go into the kernel tree, KERNEL_DTB is the one that boots
KERNEL_XILINX_DEVICE_TREE := zynq-zybo-z7-sgpu
KERNEL_DTB				:= zynq-zybo-z7-sgpu.dtb
KERNEL_DTS_FILES		:= dts/zynq-zybo-z7.dts dts/zynq-zybo-z7-sgpu.dts
KERNEL_PATCHES			:=

# uboot: the board without the devices of the PL
UBOOT_DEFCONFIG			:= xilinx_zynq_virt_defconfig
UBOOT_DEVICE_TREE		:= zynq-zybo-z7
UBOOT_DTS_FILES			:= dts/zynq-zybo-z7.dts
UBOOT_PATCHES			:=

# boot: FSBL from the XSA of the design, U-Boot from FLOW=uboot; the console of the board is UART1
BOOT_FSBL_UART			:= ps7_uart_1
BOOT_FIRMWARE			:= files
BOOT_DEFAULT_TOPLEVEL	:= zybo-z7-20_sgpu

# rootfs: the FAT partition of the card
ROOTFS_BOOT_DEV			:= /dev/mmcblk0p1
