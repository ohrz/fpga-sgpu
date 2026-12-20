#-----------------------------------------------------------------------------
# Title      : KR260 SGPU design (kr260_sgpu): pins and clock sites
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   Two pins: the 25 MHz oscillator of the carrier (SOM pin C3, the clock constraint comes from the clocking wizard
#   sys_clk) and the fan enable (SOM pin A12). The video goes to the DisplayPort of the PS without PL pins.
#   The XCK26 has four MMCMs in one column. C3 is in clock region X1Y3, thus sys_clk is at MMCM_X0Y3. pix_clk gets its
#   25 MHz from a BUFGCE of sys_clk and must be in the next region (MMCM_X0Y2).
#-----------------------------------------------------------------------------
set_property -dict {PACKAGE_PIN C3 IOSTANDARD LVCMOS18} [get_ports clk_25]
set_property -dict {PACKAGE_PIN A12 IOSTANDARD LVCMOS33} [get_ports fan_en]
set_false_path -to [get_ports fan_en]

set_property LOC MMCM_X0Y3 [get_cells design_1_i/sys_clk/inst/mmcme4_adv_inst]
set_property LOC MMCM_X0Y2 [get_cells design_1_i/pix_clk/inst/mmcme4_adv_inst]
