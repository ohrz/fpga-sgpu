#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# PLATFORM=<board> FLOW=<flow> make <action> starts <action> of Makefiles/<flow>/Makefile.
# Without FLOW: help, test, image, demo-image.
#-----------------------------------------------------------------------------
# Copyright (c) 2021-2026 by OHRZ
#-----------------------------------------------------------------------------
include Makefiles/common.mk

FLOWS			:= $(patsubst Makefiles/%/Makefile,%,$(wildcard Makefiles/*/Makefile))
FLOW_ACTIONS	:= create build xsa-export setup checkout patch collect copy package write clean

.PHONY: help test image demo-image $(FLOW_ACTIONS)

help::
ifneq ($(FLOW),)
	@$(MAKE) -s -f Makefiles/$(FLOW)/Makefile help
else
	@echo 'Usage: PLATFORM=<board> FLOW=<flow> make <action>'
	@echo '       FLOW=<flow> make help   actions and variables of one flow'
	@echo ''
	@echo '  vivado   setup create build xsa-export clean       bitstream'
	@echo '  sgpu     build package clean                       driver and OpenGL scenes'
	@echo '  uboot    checkout build clean'
	@echo '  kernel   checkout patch build collect clean'
	@echo '  boot     copy clean                                BOOT.bin, kernel, device tree'
	@echo '  demo     build image write clean                   small SD card image that starts the scenes'
	@echo '  rootfs   build image write clean                   Ubuntu root file system, SD card image'
	@echo ''
	@echo '  make test                          checks without a board and without Vivado'
	@echo '  PLATFORM=<board> make demo-image   all steps to the small SD card image with the scenes'
	@echo '  PLATFORM=<board> make image        all steps to the SD card image with Ubuntu'
	@echo ''
	@echo 'Boards: $(PLATFORMS)'
	@echo 'First: source <Xilinx>/2025.2/Vivado/settings64.sh'
endif

$(FLOW_ACTIONS):
	@test -n "$(FLOW)" -a -f Makefiles/$(FLOW)/Makefile || { echo "FLOW must be one of: $(FLOWS)"; exit 1; }
	$(MAKE) -f Makefiles/$(FLOW)/Makefile $@

test:
	firmware/common/scripts/selfcheck.sh

ifeq ($(FLOW),)
image:
	firmware/common/scripts/build-image.sh $(PLATFORM)
else
image:
	$(MAKE) -f Makefiles/$(FLOW)/Makefile $@
endif

demo-image:
	firmware/common/scripts/build-image.sh $(PLATFORM) demo

# Makefile ends here
