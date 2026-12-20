#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=boot: the files of the FAT partition in firmware/build/<board>/<version>/boot:
# BOOT.bin (FSBL, bitstream, U-Boot), boot.scr, uEnv.txt, the kernel and the device tree. Boards with the boot
# firmware in a QSPI flash (BOOT_FIRMWARE := qspi) have no BOOT.bin: boot.scr loads the bitstream.
#-----------------------------------------------------------------------------
# Copyright (c) 2021-2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk
include firmware/common/checkouts.mk

BUILD			:= firmware/build/$(PLATFORM)/$(VIVADO_VER)
BOOT_DIR		:= $(BUILD)/boot
KERNEL_OUT		:= $(BUILD)/kernel
BOOT_TOPLEVEL	:= $(or $(TOPLEVEL),$(BOOT_DEFAULT_TOPLEVEL))
BOOT_BIT		:= $(BUILD)/hw/bins/$(BOOT_TOPLEVEL).bit
BOOT_XSA		:= $(BUILD)/hw/$(BOOT_TOPLEVEL).xsa
BOOT_BIF		:= firmware/common/files/boot-bin_$(PLATFORM_ARCH).bif
# ZynqMP: FSBL, PMU firmware, TF-A and U-Boot of soc-prebuilt-firmware (BOOT_FIRMWARE := soc-prebuilt)
SOC_PREBUILT	:= $(call checkout_dir,soc-prebuilt-firmware)/$(BOOT_SOC_PREBUILT_PATH)

need = test -f $(1) || { echo "ERROR: $(1) missing, run $(2)"; exit 1; }

.PHONY: help copy fsbl clean

help::
	@echo 'FLOW=boot: files of the FAT partition'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=boot make <action>'
	@echo '    copy    BOOT.bin, boot.scr, uEnv.txt, kernel and device tree in firmware/build/<board>/<version>/boot'
	@echo '            (needs vivado build, kernel build; Zynq-7000 also vivado xsa-export, uboot build)'
	@echo '    clean   remove boot/ and fsbl/'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

copy: $(if $(filter files,$(BOOT_FIRMWARE)),fsbl)
	@$(call need,$(BOOT_BIT),FLOW=vivado make build)
	@$(call need,$(KERNEL_OUT)/$(BOOT_KERNEL_DTB),FLOW=kernel make build)
	rm -rf $(BOOT_DIR)
	mkdir -p $(BOOT_DIR)/fsbl $(BOOT_DIR)/uboot $(BOOT_DIR)/firmware $(BOOT_DIR)/pl
ifeq ($(BOOT_FIRMWARE),soc-prebuilt)
	VIVADO_VER=$(VIVADO_VER) $(CHECKOUT_SH) soc-prebuilt-firmware
	cp $(SOC_PREBUILT)/fsbl.elf $(BOOT_DIR)/fsbl/zynqmp_fsbl.elf
	cp $(SOC_PREBUILT)/arm-trusted-firmware.elf $(BOOT_DIR)/firmware/bl31.elf
	cp $(SOC_PREBUILT)/pmufw.elf $(BOOT_DIR)/firmware/
	cp $(SOC_PREBUILT)/u-boot.elf $(SOC_PREBUILT)/cortexa53-linux.dtb $(BOOT_DIR)/uboot/
else ifeq ($(BOOT_FIRMWARE),files)
	@$(call need,$(BUILD)/u-boot-xlnx/u-boot.elf,FLOW=uboot make build)
	cp $(BUILD)/fsbl/fsbl.elf $(BOOT_DIR)/fsbl/
	cp $(BUILD)/u-boot-xlnx/u-boot.elf $(BOOT_DIR)/uboot/
endif
	cp $(KERNEL_OUT)/$(BOOT_KERNEL) $(KERNEL_OUT)/$(BOOT_KERNEL_DTB) $(BOOT_DIR)/
ifeq ($(BOOT_FIRMWARE),qspi)
	cp $(BOOT_BIT).bin $(BOOT_DIR)/
else
	cp $(BOOT_BIT) $(BOOT_DIR)/pl/
	sed -e 's|@TOPLEVEL@|$(BOOT_TOPLEVEL)|g' $(BOOT_BIF) > $(BOOT_DIR)/boot.bif
	cd $(BOOT_DIR); bootgen -image boot.bif -arch $(PLATFORM_ARCH) -o BOOT.bin -w
endif
	sed -e 's|@BOOTCMD@|$(BOOT_CMD_NAME)|g' -e 's|@KERNEL@|$(BOOT_KERNEL)|g' -e 's|@DTB@|$(BOOT_KERNEL_DTB)|g' -e 's|@TOPLEVEL@|$(BOOT_TOPLEVEL)|g'	\
		firmware/common/files/boot.cmd > $(BOOT_DIR)/boot.cmd
	mkimage -c none -A $(if $(filter zynq,$(PLATFORM_ARCH)),arm,arm64) -T script -d $(BOOT_DIR)/boot.cmd $(BOOT_DIR)/boot.scr
	cp firmware/targets/$(PLATFORM)/files/uEnv.txt $(BOOT_DIR)/

# FSBL of the design (xsct), again only for a new XSA
fsbl: $(BUILD)/fsbl/fsbl.elf

$(BUILD)/fsbl/fsbl.elf: $(BOOT_XSA)
	$(BOOT_FSBL_CMDS)

$(BOOT_XSA):
	@echo "ERROR: $@ missing, run FLOW=vivado make xsa-export"; exit 1

clean:
	rm -rf $(BOOT_DIR) $(BUILD)/fsbl

# Makefile ends here
