#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=demo: a small SD card image that starts the scenes at power-on. One FAT32 partition with the boot
# files and a system in memory (BusyBox, static programs). No sudo, no password, no network.
#-----------------------------------------------------------------------------
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk
include firmware/common/checkouts.mk

STAGE			:= firmware/build/$(PLATFORM)
BOOT_DIR		:= $(STAGE)/$(VIVADO_VER)/boot
DEMO_DIR		:= $(STAGE)/demo
GEN_INIT_CPIO	:= $(STAGE)/$(VIVADO_VER)/linux-xlnx/usr/gen_init_cpio
BUSYBOX			:= $(DEMO_DIR)/busybox
BUSYBOX_MAKE	:= $(MAKE) -C $(BUSYBOX) ARCH=$(KERNEL_ARCH) CROSS_COMPILE=$(KERNEL_CROSS_COMPILE)
IMAGE			:= $(STAGE)/fpga-sgpu-demo-$(PLATFORM).img
IMAGE_FILES		:= $(addprefix $(BOOT_DIR)/,BOOT.bin boot.scr uEnv.txt $(if $(filter zynq,$(PLATFORM_ARCH)),zImage,Image) $(BOOT_KERNEL_DTB)) \
				   $(DEMO_DIR)/initramfs.gz $(DEMO_DIR)/README.txt
IMAGE_FAT_MB	?= 64

.PHONY: help build image write clean

help::
	@echo 'FLOW=demo: small SD card image that starts the scenes at power-on (no sudo)'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=demo make <action>'
	@echo '    build   the system in memory: BusyBox and the programs (needs sgpu build, kernel build)'
	@echo '    image   firmware/build/<board>/fpga-sgpu-demo-<board>.img.xz (needs boot copy)'
	@echo '    write   SDCARD=/dev/sdX: write the image to the card (sudo, erases the card)'
	@echo '    clean   remove the files of this flow (the image stays)'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

$(BUSYBOX)/busybox.links: firmware/common/demo/busybox.config
	$(CHECKOUT_SH) busybox $(abspath $(BUSYBOX))
	$(BUSYBOX_MAKE) allnoconfig > /dev/null
	cat $< $(BUSYBOX)/.config > $(BUSYBOX)/.config.demo    # the first value of an option counts
	mv $(BUSYBOX)/.config.demo $(BUSYBOX)/.config
	yes '' 2> /dev/null | $(BUSYBOX_MAKE) oldconfig > /dev/null 2>&1
	@for o in $$(grep '^CONFIG' $<); do grep -qx "$$o" $(BUSYBOX)/.config || { echo "ERROR: BusyBox has no $$o"; exit 1; }; done
	$(BUSYBOX_MAKE) -j$(shell nproc) busybox busybox.links
	touch $@

build: $(BUSYBOX)/busybox.links
	@test -f $(STAGE)/sgpu/bin/sgpu_gltest || { echo "ERROR: $(STAGE)/sgpu/bin missing, run FLOW=sgpu make build"; exit 1; }
	@test -x $(GEN_INIT_CPIO) || { echo "ERROR: $(GEN_INIT_CPIO) missing, run FLOW=kernel make build"; exit 1; }
	firmware/common/scripts/list-demo-initramfs.sh $(PLATFORM) $(BUSYBOX) $(STAGE)/sgpu/bin > $(DEMO_DIR)/initramfs.list
	$(GEN_INIT_CPIO) -t 0 $(DEMO_DIR)/initramfs.list > $(DEMO_DIR)/initramfs.cpio
	gzip -9nc $(DEMO_DIR)/initramfs.cpio > $(DEMO_DIR)/initramfs.gz
	sed -e 's|@PLATFORM@|$(PLATFORM)|g' -e 's|@REVISION@|$(shell git describe --always --dirty)|g' firmware/common/demo/README.txt > $(DEMO_DIR)/README.txt

image: build
	firmware/common/scripts/make-demo-image.sh $(IMAGE) $(IMAGE_FAT_MB) $(IMAGE_FILES)
	xz -9e -T0 -c $(IMAGE) > $(IMAGE).xz
	cd $(STAGE) && sha256sum $(notdir $(IMAGE)).xz > $(notdir $(IMAGE)).xz.sha256
	@ls -l $(IMAGE).xz

write:
	firmware/common/scripts/write-sd-card.sh $(IMAGE) "$(SDCARD)"

clean:
	rm -rf $(DEMO_DIR)

# Makefile ends here
