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
	@echo '    build     libsgpugl.a, and the static programs in firmware/build/<board>/sgpu/bin'
	@echo '    package   firmware/build/<board>/sgpu-rootfs.tgz: the scenes, the scripts and the demo service'
	@echo '    clean     remove firmware/build/<board>/sgpu'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

build:
	G=$(SGPU_CROSS_COMPILE)gcc ARM_CPU="$(SGPU_ARM_CPU)" OUT=$(abspath $(SGPU_OUT)) STATIC=1 firmware/common/sgpu/sw/build.sh $(if $(filter arm64,$(KERNEL_ARCH)),arm64,arm) lib gltest perf
	for f in $(SGPU_BOARD_PROGRAMS); do $(SGPU_CROSS_COMPILE)gcc -O2 -Wall -Wextra $(SGPU_ARM_CPU) -static		\
		firmware/targets/$(PLATFORM)/$$f -o $(SGPU_OUT)/$$(basename $$f .c) || exit 1; done
	mkdir -p $(SGPU_OUT)/bin
	for f in sgpu_gltest sgpu_perf $(basename $(notdir $(SGPU_BOARD_PROGRAMS))); do	\
		$(SGPU_CROSS_COMPILE)strip -o $(SGPU_OUT)/bin/$$f $(SGPU_OUT)/$$f || exit 1; done

package: build
	rm -rf $(SGPU_ROOT)
	mkdir -p $(SGPU_ROOT)/usr/local/bin
	for d in $(SGPU_OVERLAYS); do cp -r $$d/. $(SGPU_ROOT)/; done
	cp $(SGPU_OUT)/bin/* $(SGPU_ROOT)/usr/local/bin/
	tar -czf $(STAGE)/sgpu-rootfs.tgz --owner=0 --group=0 -C $(SGPU_ROOT) .

clean:
	rm -rf $(SGPU_OUT) $(STAGE)/sgpu-rootfs.tgz

# Makefile ends here
