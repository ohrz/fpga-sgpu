#-----------------------------------------------------------------------------
# Title      : RK7100 SGPU design (rk7100_sgpu): clock groups (processed late, implementation only)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   The crossings between the core clock and the pixel clock are toggle handshakes and the dual clock line buffer RAMs of
#   the SGPU, and the synchronizers of rk7100_sgpu_status. The core clock and the register clock (the half of it) stay in
#   one group: the SmartConnect has a synchronous converter between them.
#-----------------------------------------------------------------------------
set_clock_groups -asynchronous \
  -group [get_clocks -of_objects [get_pins {design_1_i/sgpu/core_clk design_1_i/board/reg_clk}]] \
  -group [get_clocks -of_objects [get_pins design_1_i/sgpu/pix_clk]]
