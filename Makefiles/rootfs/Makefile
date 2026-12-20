#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=rootfs: the Ubuntu 24.04 root file system of the board (debootstrap and chroot, sudo) and the
# SD card image: a FAT32 partition with the boot files and an ext4 partition with the root file system.
#-----------------------------------------------------------------------------
# Copyright (c) 2021-2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk

STAGE			:= firmware/build/$(PLATFORM)
KERNEL_OUT		:= $(STAGE)/$(VIVADO_VER)/kernel
BOOT_DIR		:= $(STAGE)/$(VIVADO_VER)/boot
ROOTFS_DIR		:= $(STAGE)/ubuntu24.04-console-rootfs
IMAGE			:= $(STAGE)/fpga-sgpu-$(PLATFORM).img
IMAGE_FILES		:= $(addprefix $(BOOT_DIR)/,BOOT.bin boot.scr uEnv.txt $(if $(filter zynq,$(PLATFORM_ARCH)),zImage,Image) $(BOOT_KERNEL_DTB))
IMAGE_FAT_MB	?= 256
# password of the accounts root and fpga
ROOTFS_PASSWORD	?= fpga
export ROOTFS_PASSWORD
ROOTFS_HOSTNAME	?= sgpu-$(PLATFORM)
# more Ubuntu packages
ROOTFS_EXTRA_PACKAGES ?=

.PHONY: help build image write clean

help::
	@echo 'FLOW=rootfs: Ubuntu 24.04 root file system and SD card image (sudo)'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=rootfs make <action>'
	@echo '    build   root file system with SSH, DHCP, the kernel modules and the SGPU programs'
	@echo '            (needs kernel build and sgpu package)'
	@echo '    image   firmware/build/<board>/fpga-sgpu-<board>.img (needs boot copy)'
	@echo '    write   SDCARD=/dev/sdX: write the image to the card (erases the card)'
	@echo '    clean   remove the root file system'
	@echo ''
	@echo '  ROOTFS_PASSWORD         of root and fpga (default fpga)'
	@echo '  ROOTFS_HOSTNAME         (default sgpu-<board>)'
	@echo '  ROOTFS_EXTRA_PACKAGES   more Ubuntu packages'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

build:
	@test -f $(KERNEL_OUT)/kernel.release || { echo "ERROR: $(KERNEL_OUT) missing, run FLOW=kernel make build"; exit 1; }
	@test -f $(STAGE)/sgpu-rootfs.tgz || { echo "ERROR: $(STAGE)/sgpu-rootfs.tgz missing, run FLOW=sgpu make package"; exit 1; }
	cp firmware/common/scripts/create-ubuntu-rootfs.sh firmware/common/scripts/build-ubuntu24.04-console-rootfs.sh $(STAGE)/
	rm -rf $(STAGE)/debian
	mkdir -p $(STAGE)/debian
	cp $(KERNEL_OUT)/*.deb $(STAGE)/debian/
	echo "$(ROOTFS_HOSTNAME)" > $(STAGE)/hostname
	printf 'export PLATFORM=%s\nexport ROOTFS_ARCH=%s\nexport ROOTFS_BOOT_DEV=%s\nexport ROOTFS_EXTRA_PACKAGES="%s"\n' \
		"$(PLATFORM)" "$(ROOTFS_ARCH)" "$(ROOTFS_BOOT_DEV)" "$(ROOTFS_EXTRA_PACKAGES)" > $(STAGE)/platform.sh
	cd $(STAGE) && ./create-ubuntu-rootfs.sh

image:
	firmware/common/scripts/make-sd-image.sh $(IMAGE) $(ROOTFS_DIR) $(IMAGE_FAT_MB) $(IMAGE_FILES)

#-----------------------------------------------------------------------------
# write the image to a card
#
#   PLATFORM=<p> FLOW=rootfs SDCARD=/dev/sdX make write
#
#   SDCARD is the whole card (/dev/sdX or /dev/mmcblkN); it must be removable (or
#   USB/MMC) and must not be mounted. The whole card is overwritten after a confirmation.
#-----------------------------------------------------------------------------
write:
	@$(ECHO) "Write $(IMAGE) to the SD card"
	@set -e;																\
	dev="$(SDCARD)";														\
	if [ -z "$$dev" ]; then echo "ERROR: SDCARD is not set, e.g. SDCARD=/dev/sdX (see lsblk)"; exit 1; fi;	\
	if [ ! -f "$(IMAGE)" ]; then echo "ERROR: $(IMAGE) not found, run FLOW=rootfs make image first"; exit 1; fi;	\
	if [ ! -b "$$dev" ]; then echo "ERROR: $$dev is not a block device"; exit 1; fi;	\
	rm=$$(lsblk -dno RM "$$dev" | tr -d ' '); tran=$$(lsblk -dno TRAN "$$dev" | tr -d ' ');	\
	case "$$rm/$$tran/$$dev" in 1/*|*/usb/*|*/mmc/*|*/mmcblk*) ;;			\
		*) echo "ERROR: $$dev is neither removable nor USB/MMC (RM=$$rm TRAN=$$tran)"; exit 1 ;; esac;	\
	if lsblk -no MOUNTPOINT "$$dev" | grep -q .; then echo "ERROR: $$dev is mounted, unmount it first"; exit 1; fi;	\
	lsblk -o NAME,SIZE,TRAN,MODEL,FSTYPE,LABEL "$$dev";						\
	printf "Overwrite the whole card %s with the image of $(PLATFORM)? [y/N] " "$$dev"; read answer;	\
	[ "$$answer" = "y" ] || { echo "aborted"; exit 1; };					\
	sudo dd if="$(IMAGE)" of="$$dev" bs=4M conv=fsync status=progress;	\
	sync; echo "done, the card can be removed"

# remove the root file system (files of root), not while something is mounted in it
clean:
	@if findmnt -rno TARGET | grep -q "^$(CURDIR)/$(ROOTFS_DIR)/"; then echo "ERROR: something is mounted in $(ROOTFS_DIR)"; exit 1; fi
	sudo rm -rf $(ROOTFS_DIR)
	rm -f $(STAGE)/ubuntu24.04-console-dpkg-list.txt

# Makefile ends here
