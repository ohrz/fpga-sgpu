#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=uboot: u-boot-xlnx (tag xilinx-v<version>) for the Zynq-7000 boards, with the device tree of the
# board. Board profile: UBOOT_DEFCONFIG, UBOOT_DEVICE_TREE, UBOOT_DTS_FILES, UBOOT_PATCHES.
# Needs: sudo apt install libssl-dev libgnutls28-dev uuid-dev
#-----------------------------------------------------------------------------
# Copyright (c) 2021-2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk

UBOOT_DIR		:= firmware/build/$(PLATFORM)/$(VIVADO_VER)/u-boot-xlnx
UBOOT_FRAGMENT	:= $(wildcard firmware/targets/$(PLATFORM)/files/uboot.config)

.PHONY: help checkout build clean

help::
	@echo 'FLOW=uboot: u-boot-xlnx for the Zynq-7000 boards'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=uboot make <action>'
	@echo '    checkout   clone u-boot-xlnx to firmware/build/<board>/<version>/u-boot-xlnx'
	@echo '    build      checkout, defconfig, make'
	@echo '    clean      remove the u-boot-xlnx tree'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

checkout: $(UBOOT_DIR)/Makefile

$(UBOOT_DIR)/Makefile:
	mkdir -p $(dir $(UBOOT_DIR))
	git clone -b xilinx-v$(VIVADO_VER) --single-branch --depth 1 https://github.com/Xilinx/u-boot-xlnx.git $(UBOOT_DIR)

build: $(UBOOT_DIR)/Makefile
ifneq ($(UBOOT_PATCHES),)
	@$(call apply_patches_once,$(UBOOT_DIR),$(addprefix $(CURDIR)/firmware/targets/$(PLATFORM)/,$(UBOOT_PATCHES)))
endif
ifneq ($(UBOOT_DTS_FILES),)
	cp $(addprefix firmware/targets/$(PLATFORM)/,$(UBOOT_DTS_FILES)) $(UBOOT_DIR)/arch/arm/dts/
endif
	$(UBOOT_ENV) make $(UBOOT_DEFCONFIG) -C $(UBOOT_DIR)
ifneq ($(UBOOT_FRAGMENT),)
	$(call merge_fragment,$(UBOOT_DIR),$(UBOOT_ENV),$(UBOOT_FRAGMENT))
endif
	$(UBOOT_ENV) DEVICE_TREE="$(UBOOT_DEVICE_TREE)" make -j$(shell nproc) -C $(UBOOT_DIR)

clean:
	rm -rf $(UBOOT_DIR)

# Makefile ends here
