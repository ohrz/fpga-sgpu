#-----------------------------------------------------------------------------
# File       : sgpu_list_sort.xdc
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-11-28
#-----------------------------------------------------------------------------
# Description:
# Out-of-context clock of sgpu_list_sort (core clock, 150 MHz).
#-----------------------------------------------------------------------------
create_clock -period 6.667 -name core_clk [get_ports clk_i]
