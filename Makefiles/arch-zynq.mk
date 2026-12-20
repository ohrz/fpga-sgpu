#-----------------------------------------------------------------------------
# File       : arch-zynq.mk
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-10-24
#-----------------------------------------------------------------------------
# Description:
# Defaults of the board profiles with PLATFORM_ARCH := zynq, included by
# Makefiles/common.mk after firmware/targets/<platform>/platform.mk. Every value
# is a ?= default: a board profile that sets the variable wins.
#-----------------------------------------------------------------------------
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------

KERNEL_ARCH				?= arm
KERNEL_CROSS_COMPILE	?= arm-linux-gnueabihf-
KERNEL_DEBARCH			?= armhf
KERNEL_XILINX_DEFCONFIG	?= xilinx_zynq_defconfig
UBOOT_ENV				?= CROSS_COMPILE=arm-linux-gnueabihf- ARCH=arm
BOOT_CMD_NAME			?= bootz
BOOT_KERNEL_FILES		?= Image:Image_kernel zImage:zImage_kernel zImage:zImage
# the FSBL comes from the XSA of the design (hw/<design>.xsa); BOOT_FSBL_UART is its console
BOOT_FSBL_UART			?= ps7_uart_0
ifndef BOOT_FSBL_CMDS
define BOOT_FSBL_CMDS
	xsct $(CURDIR)/firmware/common/scripts/build-zynq-fsbl.tcl $(CURDIR)/firmware/build/$(PLATFORM)/$(VIVADO_VER)/hw/$(BOOT_TOPLEVEL).xsa $(CURDIR)/firmware/build/$(PLATFORM)/$(VIVADO_VER)/fsbl $(BOOT_FSBL_UART)
	cp firmware/build/$(PLATFORM)/$(VIVADO_VER)/fsbl/zynq_fsbl/Debug/zynq_fsbl.elf firmware/build/$(PLATFORM)/$(VIVADO_VER)/fsbl/fsbl.elf
endef
endif
ROOTFS_ARCH				?= armhf
# driver and scenes (FLOW=sgpu): CPU options of the compiler
SGPU_CROSS_COMPILE		?= arm-linux-gnueabihf-
SGPU_ARM_CPU			?= -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
# more programs of the board (C files in firmware/targets/<board>)
SGPU_BOARD_PROGRAMS	?=

# every architecture: derived from the kernel settings of the profile
BOOT_KERNEL_DTB			?= $(KERNEL_DTB)
UBOOT_DEVICE_TREE		?= $(KERNEL_XILINX_DEVICE_TREE)
VIVADO_XSA_EXPORT_ARGS	?=
VIVADO_SETUP_CHECKOUTS ?=

# Makefile ends here
