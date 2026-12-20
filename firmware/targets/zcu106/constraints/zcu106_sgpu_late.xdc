#-----------------------------------------------------------------------------
# Title      : ZCU106 SGPU design (zcu106_sgpu): clock groups (processed late, implementation only)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   The crossings are: toggle handshakes and the dual clock line buffer RAMs of the SGPU (core and pixel clock),
#   the symbol FIFO (pixel clock and TXUSRCLK2), two-stage status registers (100 MHz, 25 MHz).
#   The core clock and the 100 MHz clock stay in one group: the SmartConnect can use a synchronous converter between
#   them.
#-----------------------------------------------------------------------------
set_clock_groups -asynchronous \
  -group [get_clocks -of_objects [get_pins {design_1_i/sgpu/core_clk design_1_i/hdmi/clk_100}]] \
  -group [get_clocks -of_objects [get_pins design_1_i/sgpu/pix_clk]] \
  -group [get_clocks -of_objects [get_pins design_1_i/hdmi/clk_free]] \
  -group [get_clocks -of_objects [get_pins -hier -filter {NAME =~ design_1_i/hdmi/*gth*/*TXOUTCLK}]]

# Gray pointers of the symbol FIFO: the clock groups cut the paths, the bits of a pointer stay within one pixel
# period of each other
set_bus_skew -from [get_cells -hier -filter {NAME =~ design_1_i/hdmi/*fifo/wr_gray_reg[*]}] \
  -to [get_cells -hier -filter {NAME =~ design_1_i/hdmi/*fifo/wr_gray_r1_reg[*]}] 6.700
set_bus_skew -from [get_cells -hier -filter {NAME =~ design_1_i/hdmi/*fifo/rd_gray_reg[*]}] \
  -to [get_cells -hier -filter {NAME =~ design_1_i/hdmi/*fifo/rd_gray_w1_reg[*]}] 6.700

# Clock gate of the clocking wizard (safe clock startup): the register of the gate signal has its own clock buffer, and its
# clock takes the root of the core clock in the middle of the device. The skew to the gate is then almost one period at
# 300 MHz. With the root beside the gate, the path has the normal setup and hold checks. Vivado reports Place 30-823
# for this net (the roots of the two related clocks are different): this is the purpose
set_property USER_CLOCK_ROOT X2Y5 [get_nets design_1_i/sys_clk/inst/clk_out1_design_1_sys_clk_0_en_clk]
