#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=sgpu: the driver sgpuGL and the OpenGL scenes for the board, packed for the root file system.
# The simulation and the checks on the PC need no board: make -C firmware/common/sgpu help.
#-----------------------------------------------------------------------------
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk

STAGE			:= firmware/build/$(PLATFORM)
SGPU_OUT		:= $(STAGE)/sgpu
SGPU_ROOT		:= $(SGPU_OUT)/rootfs
SGPU_OVERLAYS	:= firmware/common/files/rootfs $(wildcard firmware/targets/$(PLATFORM)/files/rootfs)

.PHONY: help build package clean

help::
	@echo 'FLOW=sgpu: driver sgpuGL and OpenGL scenes for the board'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=sgpu make <action>'
	@echo '    build     libsgpugl.a and sgpu_gltest in firmware/build/<board>/sgpu'
	@echo '    package   firmware/build/<board>/sgpu-rootfs.tgz: the scenes, the scripts and the demo service'
	@echo '    clean     remove firmware/build/<board>/sgpu'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

build:
	G=$(SGPU_CROSS_COMPILE)gcc ARM_CPU="$(SGPU_ARM_CPU)" OUT=$(abspath $(SGPU_OUT)) firmware/common/sgpu/sw/build.sh $(if $(filter arm64,$(KERNEL_ARCH)),arm64,arm) lib gltest

package: build
	rm -rf $(SGPU_ROOT)
	mkdir -p $(SGPU_ROOT)/usr/local/bin
	for d in $(SGPU_OVERLAYS); do cp -r $$d/. $(SGPU_ROOT)/; done
	$(SGPU_CROSS_COMPILE)strip -o $(SGPU_ROOT)/usr/local/bin/sgpu_gltest $(SGPU_OUT)/sgpu_gltest
	tar -czf $(STAGE)/sgpu-rootfs.tgz --owner=0 --group=0 -C $(SGPU_ROOT) .

clean:
	rm -rf $(SGPU_OUT) $(STAGE)/sgpu-rootfs.tgz

# Makefile ends here
