#-----------------------------------------------------------------------------
# Title      : KR260 design of the Simple GPU (kr260_sgpu)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   The SGPU (firmware/common/sgpu) on the KR260 with the options of the Zybo Z7-20 and DisplayPort output
#   1920x1080p60. The same structure as zcu106_sgpu.tcl.
#
#     M_AXI_HPM0_FPD (32) -> SmartConnect -> sgpu/s_axi   0xA000_0000 (64 KB)
#                                         -> scratch      0xA001_0000 (64 KB), AXI GPIO: word 0 (write) comes back
#                                                         at word 2 (read). Test of the register path
#                                         -> dp_status    0xA002_0000 (64 KB), AXI GPIO: kr260_sgpu_status.vhd
#     sgpu/m_xf_axi   (AXI4 64) -> S_AXI_HP2_FPD   transform unit and list fetcher (SGPU_XF_SHARE=1)
#     sgpu/m_sort_axi (AXI4 64) -> S_AXI_HP3_FPD   list sort
#     sgpu/out_*  -> kr260_dp_live -> live video input of the DisplayPort of the PS (dp_live_video_in_*)
#     sgpu/irq    -> pl_ps_irq0[0] (SPI 89)
#
#   PS ports: HP2 and HP3 with 64 bits, HPM0_FPD with 32 bits. The device tree (dts/zynqmp-kr260-sgpu.dtso, node
#   afi) sets the widths at the boot of Linux. HP1 is not used.
#
#   Clocks: 25 MHz oscillator of the carrier -> sys_clk: core clock (SGPU_CORE_MHZ), half of the core clock (registers)
#   and 25 MHz -> pix_clk: 148.5 MHz exactly (M 37.125, D 1, O 6.25). Only the register port of the SGPU has the core
#   clock. The PS port, the SmartConnect and the GPIOs have the half clock: on the ZCU106, they failed before the SGPU.
#   The PL gives the pixel clock and the timing to the DisplayPort. Thus the SGPU also runs without a display. No PS
#   clock and no PS reset.
#
#   Linux trains the DisplayPort link with a 1080p60 frame buffer. Then sw/dp-live.c switches the video source to the
#   live input.
#
#   Environment of make create:
#     SGPU_CORE_MHZ   core clock, default 275 (the highest one that closes), the Zybo has 150
#     SGPU_IMPL       implementation strategy, default Performance_ExplorePostRoutePhysOpt
#     SGPU_<option>   1 or 0 for each option of the list "options" below, default 1 (XF_SHARE=0 is not supported here)
#     SGPU_FILL_W 8, SGPU_MAX_ACTIVE 2048, SGPU_STENCIL_BITS 8, SGPU_SETUP_STREAM 5, SGPU_XF_B_OPEN 1
#-----------------------------------------------------------------------------

set proj_name  kr260_sgpu
set script_dir [file normalize [file dirname [info script]]]
set target_dir [file normalize [file join $script_dir .. ..]]
set root_dir   [file normalize [file join $target_dir .. .. ..]]
proc envdef {name def} { return [expr {[info exists ::env($name)] && $::env($name) ne "" ? $::env($name) : $def}] }
set core_mhz [envdef SGPU_CORE_MHZ 275]
set sgpu_dir [file join $root_dir firmware common sgpu]

create_project $proj_name ./$proj_name -part xck26-sfvc784-2LV-c -force
set_property board_part xilinx.com:kr260_som:part0:1.0 [current_project]
set_property board_connections {som240_2_connector xilinx.com:kr260_carrier:som240_2_connector:1.0 som240_1_connector xilinx.com:kr260_carrier:som240_1_connector:1.0} [current_project]
set_property target_language VHDL [current_project]

#---- sources: SGPU stages in the order of their vhdl_analyze_order files (VHDL-2008), the wrapper (VHDL-93, top of
#     a module reference)
foreach stage {rtl/lib rtl/pkg rtl/linebuf rtl/video rtl/pixel rtl/fill rtl/geometry rtl/list rtl/control rtl/top} {
  set fh [open [file join $sgpu_dir $stage vhdl_analyze_order] r]
  foreach line [split [read $fh] "\n"] {
    set line [string trim $line]
    if {$line eq "" || [string index $line 0] eq "#"} { continue }
    set f [file normalize [file join $sgpu_dir $stage $line]]
    add_files -norecurse $f
    set_property file_type {VHDL 2008} [get_files $f]
  }
  close $fh
}
add_files -norecurse [file join $root_dir firmware common hdl sgpu_axi_video.vhd]
foreach f {kr260_dp_live kr260_sgpu_status} { add_files -norecurse [file join $target_dir hdl $f.vhd] }
add_files -fileset constrs_1 -norecurse [file join $target_dir constraints kr260_sgpu.xdc]
foreach f {kr260_sgpu_placement kr260_sgpu_late} {
  set f [file join $target_dir constraints $f.xdc]
  add_files -fileset constrs_1 -norecurse $f
  set_property USED_IN_SYNTHESIS false [get_files $f]
}
set_property PROCESSING_ORDER LATE [get_files kr260_sgpu_late.xdc]
update_compile_order -fileset sources_1

create_bd_design design_1

#---- SGPU: the same options as on the Zybo Z7-20 (doc/OPTIONS.md)
set options {HW_INDEX HW_XFORM HUD Z_FORWARD XF_PROFILE Z_PACKED XF_SHARE_MUL XF_VALPHA XF_VPIPE XF_LPIPE
  XF_DPIPE Z_FORWARD_2 ZFUNC SPLIT_COLOR FOUR_LINES COLOR_HOLD XF_ALPHA_TEST XF_CLIP XF_LIGHT_SPEC XF_LIGHT_FULL
  XF_TWO_SIDE SETUP_FAST XF_LFAST XF_LTAIL XF_COPY XF_LQUEUE XF_LAHEAD XF_FCHASE BLEND_FULL COLOR_MASK LOGIC_OP
  SCISSOR STENCIL PATTERN XF_RASTER XF_FOG XF_FOG_EXP POLY_OFFSET PACK_TRI PACK_FLAT LATE_LIMIT LINE_SKIP LANE_HAZ
  XF_PORT XF_SHARE}
set sgpu [create_bd_cell -type module -reference sgpu_axi_video sgpu]
set cfg [list CONFIG.G_FILL_W [envdef SGPU_FILL_W 8] CONFIG.G_MAX_ACTIVE [envdef SGPU_MAX_ACTIVE 2048] \
  CONFIG.G_STENCIL_BITS [envdef SGPU_STENCIL_BITS 8] CONFIG.G_SETUP_STREAM [envdef SGPU_SETUP_STREAM 5] \
  CONFIG.G_XF_B_OPEN [envdef SGPU_XF_B_OPEN 1] \
  CONFIG.G_MAX_WIDTH 1920 CONFIG.G_H_ACTIVE 1920 CONFIG.G_H_FP 88 CONFIG.G_H_SYNC 44 CONFIG.G_H_BP 148 \
  CONFIG.G_V_ACTIVE 1080 CONFIG.G_V_FP 4 CONFIG.G_V_SYNC 5 CONFIG.G_V_BP 36]
foreach o $options { lappend cfg CONFIG.G_$o [expr {[envdef SGPU_$o 1] eq "1" ? "true" : "false"}] }
set_property -dict $cfg $sgpu
if {[envdef SGPU_XF_PORT 1] ne "1" || [envdef SGPU_XF_SHARE 1] ne "1"} {
  error "kr260_sgpu: SGPU_XF_PORT=1 and SGPU_XF_SHARE=1 are necessary (two memory ports, HP1 is not usable)"
}
puts "SGPU core clock $core_mhz MHz"

#---- PS: board preset, HPM0_FPD with 32 bits, HP2 and HP3 with 64 bits, live video input of the DisplayPort, TTC0
#     channel 2 for the fan
set ps [create_bd_cell -type ip -vlnv xilinx.com:ip:zynq_ultra_ps_e:3.5 zynq_ultra_ps_e_0]
apply_bd_automation -rule xilinx.com:bd_rule:zynq_ultra_ps_e -config {apply_board_preset "1"} $ps
set_property -dict [list CONFIG.PSU__USE__M_AXI_GP0 {1} CONFIG.PSU__MAXIGP0__DATA_WIDTH {32} \
  CONFIG.PSU__USE__M_AXI_GP1 {0} CONFIG.PSU__USE__M_AXI_GP2 {0} \
  CONFIG.PSU__USE__S_AXI_GP0 {0} CONFIG.PSU__USE__S_AXI_GP1 {0} \
  CONFIG.PSU__USE__S_AXI_GP2 {0} CONFIG.PSU__USE__S_AXI_GP3 {0} \
  CONFIG.PSU__USE__S_AXI_GP4 {1} CONFIG.PSU__SAXIGP4__DATA_WIDTH {64} \
  CONFIG.PSU__USE__S_AXI_GP5 {1} CONFIG.PSU__SAXIGP5__DATA_WIDTH {64} \
  CONFIG.PSU__USE__IRQ0 {1} CONFIG.PSU__USE__VIDEO {1} \
  CONFIG.PSU__TTC0__PERIPHERAL__ENABLE {1} CONFIG.PSU__TTC0__WAVEOUT__ENABLE {1} CONFIG.PSU__TTC0__WAVEOUT__IO {EMIO} \
  CONFIG.PSU__FPGA_PL1_ENABLE {0} CONFIG.PSU__FPGA_PL2_ENABLE {0} CONFIG.PSU__FPGA_PL3_ENABLE {0}] $ps

#---- clocks and resets. Safe clock startup: no short pulse reaches the PS ports before the lock
create_bd_port -dir I -type clk -freq_hz 25000000 clk_25
set cw [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 sys_clk]
set_property -dict [list CONFIG.PRIMITIVE {MMCM} CONFIG.PRIM_IN_FREQ {25.000} \
  CONFIG.PRIM_SOURCE {Single_ended_clock_capable_pin} CONFIG.NUM_OUT_CLKS {3} \
  CONFIG.CLKOUT1_REQUESTED_OUT_FREQ $core_mhz CONFIG.CLKOUT2_USED {true} CONFIG.CLKOUT2_REQUESTED_OUT_FREQ {25.000} \
  CONFIG.CLKOUT3_USED {true} CONFIG.CLKOUT3_REQUESTED_OUT_FREQ [format %.4f [expr {$core_mhz / 2.0}]] \
  CONFIG.USE_RESET {false} CONFIG.USE_LOCKED {true} CONFIG.USE_SAFE_CLOCK_STARTUP {true}] $cw
connect_bd_net [get_bd_ports clk_25] [get_bd_pins sys_clk/clk_in1]
set cp [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 pix_clk]
set_property -dict [list CONFIG.PRIMITIVE {MMCM} CONFIG.PRIM_IN_FREQ {25.000} CONFIG.PRIM_SOURCE {No_buffer} \
  CONFIG.NUM_OUT_CLKS {1} CONFIG.CLKOUT1_REQUESTED_OUT_FREQ {148.500} \
  CONFIG.USE_RESET {true} CONFIG.RESET_TYPE {ACTIVE_LOW} CONFIG.USE_LOCKED {true}] $cp
connect_bd_net [get_bd_pins sys_clk/clk_out2] [get_bd_pins pix_clk/clk_in1]
connect_bd_net [get_bd_pins sys_clk/locked] [get_bd_pins pix_clk/resetn]
set cclk [get_bd_pins sys_clk/clk_out1]
set rclk [get_bd_pins sys_clk/clk_out3]
set pclk [get_bd_pins pix_clk/clk_out1]
set one [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:1.1 one]
set_property -dict [list CONFIG.CONST_WIDTH {1} CONFIG.CONST_VAL {1}] $one
foreach {r c l} [list rst_core $cclk sys_clk/locked rst_reg $rclk sys_clk/locked rst_pix $pclk pix_clk/locked] {
  create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 $r
  connect_bd_net $c [get_bd_pins $r/slowest_sync_clk]
  connect_bd_net [get_bd_pins one/dout] [get_bd_pins $r/ext_reset_in]
  connect_bd_net [get_bd_pins $l] [get_bd_pins $r/dcm_locked]
}
set crst [get_bd_pins rst_core/peripheral_aresetn]
connect_bd_net $cclk [get_bd_pins sgpu/core_clk]
connect_bd_net $crst [get_bd_pins sgpu/core_rstn]
connect_bd_net $pclk [get_bd_pins sgpu/pix_clk]
connect_bd_net [get_bd_pins rst_pix/peripheral_aresetn] [get_bd_pins sgpu/pix_rstn]

#---- DisplayPort: live video input of the PS, clock and timing from the PL
create_bd_cell -type module -reference kr260_dp_live dp_live
connect_bd_net $pclk [get_bd_pins dp_live/clk_pix] [get_bd_pins zynq_ultra_ps_e_0/dp_video_in_clk]
foreach {a b} {out_data vid_data out_active vid_de out_hsync vid_hs out_vsync vid_vs} {
  connect_bd_net [get_bd_pins sgpu/$a] [get_bd_pins dp_live/$b]
}
foreach {a b} {dp_pixel dp_live_video_in_pixel1 dp_de dp_live_video_in_de \
    dp_hs dp_live_video_in_hsync dp_vs dp_live_video_in_vsync} {
  connect_bd_net [get_bd_pins dp_live/$a] [get_bd_pins zynq_ultra_ps_e_0/$b]
}

#---- status word and fan
create_bd_cell -type module -reference kr260_sgpu_status board
connect_bd_net $rclk [get_bd_pins board/reg_clk]
connect_bd_net $pclk [get_bd_pins board/pix_clk]
connect_bd_net [get_bd_pins pix_clk/locked] [get_bd_pins board/pix_locked]
connect_bd_net [get_bd_pins sgpu/out_vsync] [get_bd_pins board/vsync]
connect_bd_net [get_bd_pins zynq_ultra_ps_e_0/emio_ttc0_wave_o] [get_bd_pins board/ttc0_wave]
create_bd_port -dir O fan_en
connect_bd_net [get_bd_pins board/fan_en] [get_bd_ports fan_en]

#---- registers: the SmartConnect has two clocks
set g [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 scratch]
set_property -dict [list CONFIG.C_IS_DUAL {1} CONFIG.C_GPIO_WIDTH {32} CONFIG.C_ALL_OUTPUTS {1} \
  CONFIG.C_GPIO2_WIDTH {32} CONFIG.C_ALL_INPUTS_2 {1}] $g
connect_bd_net [get_bd_pins scratch/gpio_io_o] [get_bd_pins scratch/gpio2_io_i]
set g [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 dp_status]
set_property -dict [list CONFIG.C_GPIO_WIDTH {32} CONFIG.C_ALL_INPUTS {1}] $g
connect_bd_net [get_bd_pins board/status] [get_bd_pins dp_status/gpio_io_i]
set axil [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:1.0 axil]
set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI {3} CONFIG.NUM_CLKS {2}] $axil
connect_bd_intf_net [get_bd_intf_pins zynq_ultra_ps_e_0/M_AXI_HPM0_FPD] [get_bd_intf_pins axil/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins axil/M00_AXI] [get_bd_intf_pins sgpu/s_axi]
connect_bd_intf_net [get_bd_intf_pins axil/M01_AXI] [get_bd_intf_pins scratch/S_AXI]
connect_bd_intf_net [get_bd_intf_pins axil/M02_AXI] [get_bd_intf_pins dp_status/S_AXI]
connect_bd_net $cclk [get_bd_pins axil/aclk1]
connect_bd_net $rclk [get_bd_pins axil/aclk] [get_bd_pins scratch/s_axi_aclk] [get_bd_pins dp_status/s_axi_aclk] \
  [get_bd_pins zynq_ultra_ps_e_0/maxihpm0_fpd_aclk]
connect_bd_net [get_bd_pins rst_reg/peripheral_aresetn] [get_bd_pins axil/aresetn] \
  [get_bd_pins scratch/s_axi_aresetn] [get_bd_pins dp_status/s_axi_aresetn]

#---- memory ports, without an interconnect
set ports {m_xf_axi 2 m_sort_axi 3}
foreach {m n} $ports {
  connect_bd_intf_net [get_bd_intf_pins sgpu/$m] [get_bd_intf_pins zynq_ultra_ps_e_0/S_AXI_HP${n}_FPD]
  connect_bd_net $cclk [get_bd_pins zynq_ultra_ps_e_0/saxihp${n}_fpd_aclk]
}
connect_bd_net [get_bd_pins sgpu/irq] [get_bd_pins zynq_ultra_ps_e_0/pl_ps_irq0]

#---- address map
foreach {off seg} {0xA0000000 sgpu/s_axi 0xA0010000 scratch/S_AXI 0xA0020000 dp_status/S_AXI} {
  assign_bd_address -offset $off -range 0x10000 -target_address_space [get_bd_addr_spaces zynq_ultra_ps_e_0/Data] \
    [get_bd_addr_segs -of_objects [get_bd_intf_pins $seg]] -force
}
foreach {m n} $ports {
  assign_bd_address -offset 0x00000000 -range 0x80000000 -target_address_space [get_bd_addr_spaces sgpu/$m] \
    [get_bd_addr_segs zynq_ultra_ps_e_0/SAXIGP[expr {$n + 2}]/HP${n}_DDR_LOW] -force
}

validate_bd_design
save_bd_design

# the DisplayPort mode of Linux is 148.5 MHz. The wizard must find the exact value
set fpix [expr {25.0 * [get_property CONFIG.MMCM_CLKFBOUT_MULT_F $cp] / [get_property CONFIG.MMCM_DIVCLK_DIVIDE $cp] \
  / [get_property CONFIG.MMCM_CLKOUT0_DIVIDE_F $cp]}]
if {abs($fpix - 148.5) > 0.0001} { error "pix_clk: [format %.5f $fpix] MHz in place of 148.5 MHz" }
set f25 [expr {25.0 * [get_property CONFIG.MMCM_CLKFBOUT_MULT_F $cw] / [get_property CONFIG.MMCM_DIVCLK_DIVIDE $cw] \
  / [get_property CONFIG.MMCM_CLKOUT1_DIVIDE $cw]}]
if {abs($f25 - 25.0) > 0.00001} { error "sys_clk/clk_out2: $f25 MHz in place of 25 MHz (input of pix_clk), use another SGPU_CORE_MHZ" }
puts [format "INFO: pixel clock %.4f MHz, core clock %.4f MHz" $fpix [expr {25.0 * \
  [get_property CONFIG.MMCM_CLKFBOUT_MULT_F $cw] / [get_property CONFIG.MMCM_DIVCLK_DIVIDE $cw] \
  / [get_property CONFIG.MMCM_CLKOUT0_DIVIDE_F $cw]}]]

make_wrapper -files [get_files design_1.bd] -top
add_files -norecurse [file normalize ./$proj_name/$proj_name.gen/sources_1/bd/design_1/hdl/design_1_wrapper.vhd]
set_property top design_1_wrapper [current_fileset]
set_property strategy [envdef SGPU_IMPL Performance_ExplorePostRoutePhysOpt] [get_runs impl_1]
update_compile_order -fileset sources_1
puts "project ./$proj_name/$proj_name.xpr created"
