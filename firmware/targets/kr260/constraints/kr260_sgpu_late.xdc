#-----------------------------------------------------------------------------
# Title      : KR260 SGPU design (kr260_sgpu): clock groups and placement (processed late, implementation only)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   Clock groups: the crossings between the core clock and the pixel clock are toggle handshakes and the dual clock
#   line buffer RAMs of the SGPU, and the synchronizers of kr260_sgpu_status. The core clock and the register clock
#   (the half of it) stay in one group: the SmartConnect has a synchronous converter between them.
#
#   Placement: the slices below stay empty, as those in kr260_sgpu_placement.xdc. The registers to the
#   DisplayPort and the register interconnect are above row 164, near the PS pins.
#-----------------------------------------------------------------------------
set_clock_groups -asynchronous \
  -group [get_clocks -of_objects [get_pins {design_1_i/sgpu/core_clk design_1_i/board/reg_clk}]] \
  -group [get_clocks -of_objects [get_pins design_1_i/sgpu/pix_clk]]

# The clock gates of the clocking wizard (safe clock startup) have no exception. The check in one period is correct up to
# 275 MHz (slack 0.46 ns at 250 MHz). A setup multicycle of 2 needs a delay of more than one period (hold check at
# edge 1), and that is not possible for the slow clocks

set_property PROHIBIT true [get_sites SLICE_X28Y75]
set_property PROHIBIT true [get_sites -regexp {SLICE_X([0-9]|1[0-9])Y(5[4-9]|[6-9][0-9]|1[0-5][0-9])}]

create_pblock pb_dp_live
resize_pblock [get_pblocks pb_dp_live] -add {SLICE_X8Y165:SLICE_X20Y184}
add_cells_to_pblock [get_pblocks pb_dp_live] [get_cells design_1_i/dp_live]
set_property IS_SOFT false [get_pblocks pb_dp_live]
create_pblock pb_axil
resize_pblock [get_pblocks pb_axil] -add {SLICE_X0Y185:SLICE_X39Y239}
add_cells_to_pblock [get_pblocks pb_axil] [get_cells design_1_i/axil]
set_property IS_SOFT false [get_pblocks pb_axil]
