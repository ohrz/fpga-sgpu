#-----------------------------------------------------------------------------
# File       : Makefile
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
#-----------------------------------------------------------------------------
# Description:
# FLOW=vivado: the Vivado project of firmware/targets/<board>/scripts/<version>/<design>.tcl,
# the bitstream (.bit and .bit.bin) and the XSA for the FSBL.
#-----------------------------------------------------------------------------
# Copyright (c) 2021-2026 by OHRZ
#-----------------------------------------------------------------------------
include $(dir $(lastword $(MAKEFILE_LIST)))../common.mk
include firmware/common/checkouts.mk

# parallel runs of build (each one needs some GB of memory)
VIVADO_JOBS		?= 4

TOPLEVEL		?= $(BOOT_DEFAULT_TOPLEVEL)
HW_DIR			:= firmware/build/$(PLATFORM)/$(VIVADO_VER)/hw
DESIGN_TCL		:= firmware/targets/$(PLATFORM)/scripts/$(VIVADO_VER)/$(TOPLEVEL).tcl
COMMON_SCRIPTS	:= $(abspath firmware/common/scripts)

.PHONY: help setup create build xsa-export clean

help::
	@echo 'FLOW=vivado: bitstream of the board design'
	@echo ''
	@echo '  PLATFORM=<board> FLOW=vivado make <action>'
	@echo '    setup       clone the IP sources of the design (firmware/common/checkouts.txt)'
	@echo '    create      Vivado project in firmware/build/<board>/<version>/hw/<design> (removes the old one)'
	@echo '    build       synthesis and implementation: hw/bins/<design>.bit and .bit.bin'
	@echo '    xsa-export  hw/<design>.xsa'
	@echo '    clean       remove the project (the bitstream stays)'
	@echo ''
	@echo '  TOPLEVEL=<design>   (default: the SGPU design of the board)'
	@echo '  VIVADO_JOBS=<n>     parallel runs (default $(VIVADO_JOBS))'
	@echo '  boards: $(SUPPORTED_PLATFORMS)'

setup:
	$(foreach c,$(VIVADO_SETUP_CHECKOUTS),$(CHECKOUT_SH) $(c) &&) true

create:
	rm -rf $(HW_DIR)/$(TOPLEVEL)
	mkdir -p $(HW_DIR)
	cd $(HW_DIR); vivado -mode batch -notrace -source $(abspath $(DESIGN_TCL))

build:
	cd $(HW_DIR); vivado -mode batch -notrace -source $(COMMON_SCRIPTS)/build-vivado-project.tcl -tclargs --project_name $(TOPLEVEL) --jobs $(VIVADO_JOBS)
	mkdir -p $(HW_DIR)/bins
	cp $(HW_DIR)/$(TOPLEVEL)/$(TOPLEVEL).runs/impl_1/design_1_wrapper.bit $(HW_DIR)/bins/$(TOPLEVEL).bit
#	byte-swapped .bit.bin for "fpga load" and the fpga_manager (bootgen names it after the input)
	sed 's/design_1_wrapper\.bit/$(TOPLEVEL).bit/' firmware/common/scripts/convert_bit2bin_$(PLATFORM_ARCH).bif > $(HW_DIR)/bins/$(TOPLEVEL).bif
	cd $(HW_DIR)/bins; bootgen -w -arch $(PLATFORM_ARCH) -image $(TOPLEVEL).bif -process_bitstream bin
	rm -f $(HW_DIR)/bins/$(TOPLEVEL).bif

xsa-export:
	cd $(HW_DIR); vivado -mode batch -notrace -source $(COMMON_SCRIPTS)/export-xsa-from-vivado.tcl -tclargs --project_name $(TOPLEVEL) $(VIVADO_XSA_EXPORT_ARGS)

clean:
	rm -rf $(HW_DIR)/$(TOPLEVEL)

# Makefile ends here
