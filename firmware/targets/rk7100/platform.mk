#-----------------------------------------------------------------------------
# File       : platform.mk
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Platform   : RK7100 (Zynq-7000 XC7Z100)
#-----------------------------------------------------------------------------
# Description:
# Board profile, included by Makefiles/common.mk for each flow. Makefiles/arch-zynq.mk has the
# defaults for the variables that are not here.
#-----------------------------------------------------------------------------

PLATFORM_FLOWS			:= vivado sgpu kernel uboot boot demo rootfs
PLATFORM_ARCH			:= zynq

# vivado: XSA without the bitstream, for the FSBL
VIVADO_XSA_EXPORT_ARGS	:= --fixed

# sgpu: the HDMI transmitter
SGPU_BOARD_PROGRAMS		:= sw/adv7511.c

# kernel and U-Boot: the device tree of the board with the SGPU
KERNEL_XILINX_DEVICE_TREE := zynq-rk7100-sgpu
KERNEL_DTB				:= zynq-rk7100-sgpu.dtb
KERNEL_DTS_FILES		:= dts/zynq-rk7100-sgpu.dts
KERNEL_PATCHES			:=
UBOOT_DEFCONFIG			:= xilinx_zynq_virt_defconfig
UBOOT_DEVICE_TREE		:= zynq-rk7100-sgpu
UBOOT_DTS_FILES			:= dts/zynq-rk7100-sgpu.dts
UBOOT_PATCHES			:=

# boot: FSBL from the XSA of the design, with the console on UART0
BOOT_FSBL_UART			:= ps7_uart_0
BOOT_FIRMWARE			:= files
BOOT_DEFAULT_TOPLEVEL	:= rk7100_sgpu

# rootfs: the FAT partition of the card
ROOTFS_BOOT_DEV			:= /dev/mmcblk0p1
