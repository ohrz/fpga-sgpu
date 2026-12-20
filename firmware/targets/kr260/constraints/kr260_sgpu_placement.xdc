#-----------------------------------------------------------------------------
# Title      : KR260 SGPU design (kr260_sgpu): slices that stay empty
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   These slices, and more in kr260_sgpu_late.xdc, stay empty, as in the tested bitstream. The function of the design does
#   not need these rules, but a build without them gives a different bitstream.
#-----------------------------------------------------------------------------
set_property PROHIBIT true [get_sites -regexp {SLICE_X([0-9]|1[0-2])Y(6[8-9]|7[0-9]|8[0-7])}]
set_property PROHIBIT true [get_sites -regexp {SLICE_X(4[0-9]|5[0-9]|60)Y(1[6-9][0-9]|2[0-3][0-9])}]
set_property PROHIBIT true [get_sites -regexp {SLICE_X(5[4-9]|60)Y(1[1-5][0-9])}]
set_property PROHIBIT true [get_sites -regexp {SLICE_X([0-9]|1[0-5])Y(8[8-9]|9[0-9]|1[0-5][0-9])}]
set_property PROHIBIT true [get_sites -regexp {SLICE_X(4[4-9]|5[0-9]|60)Y([0-9]|1[0-9])}]
