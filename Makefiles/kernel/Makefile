#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=kernel: linux-xlnx (tag xilinx-v<version>) as Debian packages, with the common patches
# (firmware/common/linux/patches), the options of firmware/common/linux/kernel.config and
# files/kernel.config of the board, and the device tree of the board.
# Needs: sudo apt install flex bison bc rsync libssl-dev libelf-dev debhelper
#-----------------------------------------------------------------------------
# Copyright (c) 2021-2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk

KERNEL_TOP		:= firmware/build/$(PLATFORM)/$(VIVADO_VER)
KERNEL_DIR		:= $(KERNEL_TOP)/linux-xlnx
KERNEL_OUT		:= $(KERNEL_TOP)/kernel
KERNEL_ENV		:= CROSS_COMPILE=$(KERNEL_CROSS_COMPILE) ARCH=$(KERNEL_ARCH) KBUILD_BUILD_USER=fpga-sgpu KBUILD_BUILD_HOST=build
KERNEL_BOOT		:= $(KERNEL_DIR)/arch/$(KERNEL_ARCH)/boot
KERNEL_IMAGE	:= $(if $(filter arm,$(KERNEL_ARCH)),zImage,Image)
KERNEL_FRAGMENTS := firmware/common/linux/kernel.config $(wildcard firmware/targets/$(PLATFORM)/files/kernel.config)
KERNEL_ALL_PATCHES := $(sort $(wildcard $(CURDIR)/firmware/common/linux/patches/*.patch)) \
				   $(addprefix $(CURDIR)/firmware/targets/$(PLATFORM)/,$(KERNEL_PATCHES))

.PHONY: help checkout patch build collect clean

help::
	@echo 'FLOW=kernel: linux-xlnx as Debian packages'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=kernel make <action>'
	@echo '    checkout   clone linux-xlnx to firmware/build/<board>/<version>/linux-xlnx'
	@echo '    patch      patches and device tree into the tree'
	@echo '    build      checkout, patch, configuration, packages, collect'
	@echo '    collect    kernel image, device tree and packages in firmware/build/<board>/<version>/kernel'
	@echo '    clean      remove the linux-xlnx tree (kernel/ stays)'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

checkout: $(KERNEL_DIR)/Makefile

$(KERNEL_DIR)/Makefile:
	mkdir -p $(KERNEL_TOP)
	git clone -b xilinx-v$(VIVADO_VER) --single-branch --depth 1 https://github.com/Xilinx/linux-xlnx.git $(KERNEL_DIR)

patch: $(KERNEL_DIR)/Makefile
	@$(call apply_patches_once,$(KERNEL_DIR),$(KERNEL_ALL_PATCHES))
	cp firmware/common/linux/sgpu-uio/sgpu_uio.c $(KERNEL_DIR)/drivers/uio/
	cp $(addprefix firmware/targets/$(PLATFORM)/,$(KERNEL_DTS_FILES)) $(KERNEL_BOOT)/dts/xilinx/

build: patch
	$(KERNEL_ENV) make $(KERNEL_XILINX_DEFCONFIG) -C $(KERNEL_DIR)
	$(call merge_fragment,$(KERNEL_DIR),$(KERNEL_ENV),$(KERNEL_FRAGMENTS))
	rm -f $(KERNEL_TOP)/*.deb
	$(KERNEL_ENV) KBUILD_DEBARCH=$(KERNEL_DEBARCH) KBUILD_DEB_FLAGS="-d" DPKG_FLAGS="-d" make -j$(shell nproc) bindeb-pkg -C $(KERNEL_DIR)
	$(KERNEL_ENV) make xilinx/$(KERNEL_DTB) -C $(KERNEL_DIR)
	$(MAKE) -f Makefiles/kernel/Makefile collect

# the boot files and the root file system take the kernel only from here: image and modules of one build
collect:
	rm -rf $(KERNEL_OUT)
	mkdir -p $(KERNEL_OUT)
	cp $(KERNEL_DIR)/include/config/kernel.release $(KERNEL_OUT)/
	cp $(KERNEL_TOP)/linux-image-$$(cat $(KERNEL_OUT)/kernel.release)_*.deb $(KERNEL_OUT)/
	cp $(KERNEL_BOOT)/$(KERNEL_IMAGE) $(KERNEL_BOOT)/dts/xilinx/$(KERNEL_DTB) $(KERNEL_OUT)/

clean:
	rm -rf $(KERNEL_DIR)

# Makefile ends here
