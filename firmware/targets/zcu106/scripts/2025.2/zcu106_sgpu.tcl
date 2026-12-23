#-----------------------------------------------------------------------------
# Title      : ZCU106 design of the Simple GPU (zcu106_sgpu)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   The SGPU (firmware/common/sgpu) on the ZCU106 with the options of the Zybo Z7-20 and HDMI output 1920x1080p60.
#
#     M_AXI_HPM0_FPD (128) -> SmartConnect -> sgpu/s_axi          0xA000_0000 (64 KB)
#                                          -> hdmi_status (GPIO)  0xA001_0000 (64 KB), diagnosis word of the HDMI block
#     sgpu/m_xf_axi   (AXI4 64) -> S_AXI_HP1_FPD   transform unit and list fetcher (SGPU_XF_SHARE=1)
#     sgpu/m_sort_axi (AXI4 64) -> S_AXI_HP3_FPD   list sort
#     sgpu/m_axi      (AXI4 64) -> S_AXI_HP2_FPD   list fetcher, only with SGPU_XF_SHARE=0
#     sgpu/out_*  -> zcu106_hdmi_tx: TMDS over GTH quad 223
#     sgpu/irq    -> pl_ps_irq0[0] (SPI 89)
#
#   AFI widths: the HP ports have 64 bits. The reset value of the PS is 128 bits. The device
#   tree (dts/zynqmp-zcu106-sgpu.dts, node afi) sets the widths at the boot of Linux. Without this step, the masters read
#   wrong lanes.
#
#   Clocks: CLK_125 (board oscillator) -> sys_clk: core clock (SGPU_CORE_MHZ), 100 MHz (registers, I2C), 25 MHz (free-running
#   clock of the transceiver). Pixel clock 148.5 MHz from the Si5324 (zcu106_hdmi_tx). No PS clock and no PS
#   reset, thus the design does not depend on the FSBL.
#
#   No frame buffer and no DRM display: the source below the overlay is black (sgpu_axi_video.vhd).
#
#   Environment of make create:
#     SGPU_CORE_MHZ   core clock, default 333 (limit of the HP ports with speed grade -2), the Zybo has 150
#     SGPU_<option>   1 or 0 for each option of the list "options" below, default 1
#     SGPU_FILL_W 8, SGPU_MAX_ACTIVE 2048, SGPU_STENCIL_BITS 8, SGPU_SETUP_STREAM 5, SGPU_XF_B_OPEN 1
#-----------------------------------------------------------------------------

set proj_name  zcu106_sgpu
set script_dir [file normalize [file dirname [info script]]]
set target_dir [file normalize [file join $script_dir .. ..]]
set root_dir   [file normalize [file join $target_dir .. .. ..]]
proc envdef {name def} { return [expr {[info exists ::env($name)] && $::env($name) ne "" ? $::env($name) : $def}] }
set core_mhz [envdef SGPU_CORE_MHZ 333]
set sgpu_dir [file join $root_dir firmware common sgpu]

create_project $proj_name ./$proj_name -part xczu7ev-ffvc1156-2-e -force
set_property board_part xilinx.com:zcu106:part0:2.6 [current_project]
set_property target_language VHDL [current_project]

#---- sources: SGPU stages in the order of their vhdl_analyze_order files (VHDL-2008), the wrapper (VHDL-93, top of
#     a module reference), the HDMI block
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
set hdmi_src [file join $root_dir firmware common hdl hdmi-tx]
foreach f {hdmi_pkg hdmi_audio tmds_enc hdmi_tx} { add_files -norecurse [file join $hdmi_src $f.vhd] }
foreach f {i2c_bit_engine async_word_fifo zcu106_hdmi_ctl zcu106_hdmi_tx} {
  add_files -norecurse [file join $target_dir hdl $f.vhd]
}
add_files -fileset constrs_1 -norecurse [file join $target_dir constraints zcu106_sgpu.xdc]
set late [file join $target_dir constraints zcu106_sgpu_late.xdc]
add_files -fileset constrs_1 -norecurse $late
set_property PROCESSING_ORDER LATE [get_files $late]
set_property USED_IN_SYNTHESIS false [get_files $late]

#---- transceiver of the HDMI output: three channels of quad 223 (X0Y0..X0Y2 = HDMI_TX0..2), CPLL from the Si5324
#     (148.5 MHz), 1.485 Gb/s, raw 20 bit. The wizard does not offer TX only, RX stays idle
create_ip -name gtwizard_ultrascale -vendor xilinx.com -library ip -module_name zcu106_gth_tx
set_property -dict [list CONFIG.GT_DIRECTION BOTH CONFIG.CHANNEL_ENABLE {X0Y2 X0Y1 X0Y0} \
  CONFIG.TX_MASTER_CHANNEL X0Y0 CONFIG.RX_MASTER_CHANNEL X0Y0 \
  CONFIG.TX_LINE_RATE 1.485 CONFIG.TX_PLL_TYPE CPLL CONFIG.TX_REFCLK_FREQUENCY 148.5 \
  CONFIG.TX_DATA_ENCODING RAW CONFIG.TX_USER_DATA_WIDTH 20 CONFIG.TX_INT_DATA_WIDTH 20 CONFIG.TX_BUFFER_MODE 1 \
  CONFIG.TX_OUTCLK_SOURCE TXOUTCLKPMA \
  CONFIG.RX_LINE_RATE 1.485 CONFIG.RX_PLL_TYPE CPLL CONFIG.RX_REFCLK_FREQUENCY 148.5 \
  CONFIG.RX_DATA_DECODING RAW CONFIG.RX_USER_DATA_WIDTH 20 CONFIG.RX_INT_DATA_WIDTH 20 \
  CONFIG.FREERUN_FREQUENCY 25 CONFIG.LOCATE_TX_USER_CLOCKING CORE CONFIG.LOCATE_RX_USER_CLOCKING CORE \
  CONFIG.LOCATE_RESET_CONTROLLER CORE CONFIG.LOCATE_COMMON CORE \
  CONFIG.ENABLE_OPTIONAL_PORTS {txpolarity_in}] [get_ips zcu106_gth_tx]
generate_target all [get_ips zcu106_gth_tx]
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
set share [expr {[envdef SGPU_XF_PORT 1] eq "1" && [envdef SGPU_XF_SHARE 1] eq "1"}]
puts "SGPU core clock $core_mhz MHz, list fetcher [expr {$share ? "through m_xf_axi" : "on HP2"}]"

#---- PS: board preset, HPM0_FPD at 128 bit (reset value), HP1, HP2 and HP3 at 64 bit
set ps [create_bd_cell -type ip -vlnv xilinx.com:ip:zynq_ultra_ps_e:3.5 zynq_ultra_ps_e_0]
apply_bd_automation -rule xilinx.com:bd_rule:zynq_ultra_ps_e -config {apply_board_preset "1"} $ps
set_property -dict [list CONFIG.PSU__USE__M_AXI_GP0 {1} CONFIG.PSU__MAXIGP0__DATA_WIDTH {128} \
  CONFIG.PSU__USE__M_AXI_GP1 {0} CONFIG.PSU__USE__M_AXI_GP2 {0} \
  CONFIG.PSU__USE__S_AXI_GP2 {0} \
  CONFIG.PSU__USE__S_AXI_GP3 {1} CONFIG.PSU__SAXIGP3__DATA_WIDTH {64} \
  CONFIG.PSU__USE__S_AXI_GP4 [expr {!$share}] CONFIG.PSU__SAXIGP4__DATA_WIDTH {64} \
  CONFIG.PSU__USE__S_AXI_GP5 {1} CONFIG.PSU__SAXIGP5__DATA_WIDTH {64} \
  CONFIG.PSU__USE__IRQ0 {1} \
  CONFIG.PSU__FPGA_PL1_ENABLE {0} CONFIG.PSU__FPGA_PL2_ENABLE {0} CONFIG.PSU__FPGA_PL3_ENABLE {0}] $ps

#---- clocks and resets. Safe clock startup: no short pulse reaches the PS ports before the lock
create_bd_intf_port -mode Slave -vlnv xilinx.com:interface:diff_clock_rtl:1.0 clk_125
set_property CONFIG.FREQ_HZ 125000000 [get_bd_intf_ports clk_125]
set cw [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 sys_clk]
set_property -dict [list CONFIG.PRIMITIVE {MMCM} CONFIG.PRIM_IN_FREQ {125.000} \
  CONFIG.PRIM_SOURCE {Differential_clock_capable_pin} CONFIG.NUM_OUT_CLKS {3} \
  CONFIG.CLKOUT1_REQUESTED_OUT_FREQ $core_mhz CONFIG.CLKOUT2_USED {true} CONFIG.CLKOUT2_REQUESTED_OUT_FREQ {100.000} \
  CONFIG.CLKOUT3_USED {true} CONFIG.CLKOUT3_REQUESTED_OUT_FREQ {25.000} \
  CONFIG.USE_RESET {false} CONFIG.USE_LOCKED {true} CONFIG.USE_SAFE_CLOCK_STARTUP {true}] $cw
connect_bd_intf_net [get_bd_intf_ports clk_125] [get_bd_intf_pins sys_clk/CLK_IN1_D]
set cclk [get_bd_pins sys_clk/clk_out1]
set c100 [get_bd_pins sys_clk/clk_out2]
set one [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:1.1 one]
set_property -dict [list CONFIG.CONST_WIDTH {1} CONFIG.CONST_VAL {1}] $one
foreach {r c} [list rst_core $cclk rst_100 $c100] {
  create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 $r
  connect_bd_net $c [get_bd_pins $r/slowest_sync_clk]
  connect_bd_net [get_bd_pins one/dout] [get_bd_pins $r/ext_reset_in]
  connect_bd_net [get_bd_pins sys_clk/locked] [get_bd_pins $r/dcm_locked]
}
set crst [get_bd_pins rst_core/peripheral_aresetn]
connect_bd_net $cclk [get_bd_pins sgpu/core_clk]
connect_bd_net $crst [get_bd_pins sgpu/core_rstn]

#---- HDMI output
create_bd_cell -type module -reference zcu106_hdmi_tx hdmi
connect_bd_net $c100 [get_bd_pins hdmi/clk_100]
connect_bd_net [get_bd_pins sys_clk/clk_out3] [get_bd_pins hdmi/clk_free]
connect_bd_net [get_bd_pins rst_100/peripheral_reset] [get_bd_pins hdmi/rst_100]
connect_bd_net [get_bd_pins hdmi/clk_pix] [get_bd_pins sgpu/pix_clk]
connect_bd_net [get_bd_pins hdmi/pix_ready] [get_bd_pins sgpu/pix_rstn]
foreach {a b} {out_data vid_data out_active vid_de out_hsync vid_hs out_vsync vid_vs} {
  connect_bd_net [get_bd_pins sgpu/$a] [get_bd_pins hdmi/$b]
}
foreach {port pin dir w} {hdmi_refclk_p gt_refclk_p I 1 hdmi_refclk_n gt_refclk_n I 1 \
    hdmi_rx_p gt_rx_p I 3 hdmi_rx_n gt_rx_n I 3 hdmi_tx_p gt_tx_p O 3 hdmi_tx_n gt_tx_n O 3 \
    hdmi_tx_clk_p tx_lvds_p O 1 hdmi_tx_clk_n tx_lvds_n O 1 hdmi_ctl_scl ctl_scl IO 1 hdmi_ctl_sda ctl_sda IO 1 \
    hdmi_si5324_rst_n si5324_rst_n O 1 hdmi_si5324_lol si5324_lol I 1 hdmi_tx_en tx_en O 1 led status O 6} {
  if {$w == 1} { create_bd_port -dir $dir $port } else { create_bd_port -dir $dir -from [expr {$w - 1}] -to 0 $port }
  connect_bd_net [get_bd_pins hdmi/$pin] [get_bd_ports $port]
}

#---- registers: SGPU and the diagnosis word of the HDMI block. Only the port to the SGPU has the core clock: the
#     SmartConnect and the PS port fail at 333 MHz before the SGPU does
set gpio [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 hdmi_status]
set_property -dict [list CONFIG.C_GPIO_WIDTH {32} CONFIG.C_ALL_INPUTS {1}] $gpio
connect_bd_net [get_bd_pins hdmi/dbg] [get_bd_pins hdmi_status/gpio_io_i]
set axil [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:1.0 axil]
set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI {2} CONFIG.NUM_CLKS {2}] $axil
connect_bd_intf_net [get_bd_intf_pins zynq_ultra_ps_e_0/M_AXI_HPM0_FPD] [get_bd_intf_pins axil/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins axil/M00_AXI] [get_bd_intf_pins sgpu/s_axi]
connect_bd_intf_net [get_bd_intf_pins axil/M01_AXI] [get_bd_intf_pins hdmi_status/S_AXI]
connect_bd_net $c100 [get_bd_pins axil/aclk] [get_bd_pins hdmi_status/s_axi_aclk] [get_bd_pins zynq_ultra_ps_e_0/maxihpm0_fpd_aclk]
connect_bd_net $cclk [get_bd_pins axil/aclk1]
connect_bd_net [get_bd_pins rst_100/peripheral_aresetn] [get_bd_pins axil/aresetn] [get_bd_pins hdmi_status/s_axi_aresetn]

#---- memory ports, without an interconnect
set ports {m_xf_axi 1 m_sort_axi 3}
if {!$share} { lappend ports m_axi 2 }
foreach {m n} $ports {
  connect_bd_intf_net [get_bd_intf_pins sgpu/$m] [get_bd_intf_pins zynq_ultra_ps_e_0/S_AXI_HP${n}_FPD]
  connect_bd_net $cclk [get_bd_pins zynq_ultra_ps_e_0/saxihp${n}_fpd_aclk]
}
connect_bd_net [get_bd_pins sgpu/irq] [get_bd_pins zynq_ultra_ps_e_0/pl_ps_irq0]

#---- address map
foreach {off seg} {0xA0000000 sgpu/s_axi 0xA0010000 hdmi_status/S_AXI} {
  assign_bd_address -offset $off -range 0x10000 -target_address_space [get_bd_addr_spaces zynq_ultra_ps_e_0/Data] \
    [get_bd_addr_segs -of_objects [get_bd_intf_pins $seg]] -force
}
foreach {m n} $ports {
  assign_bd_address -offset 0x00000000 -range 0x80000000 -target_address_space [get_bd_addr_spaces sgpu/$m] \
    [get_bd_addr_segs zynq_ultra_ps_e_0/SAXIGP[expr {$n + 2}]/HP${n}_DDR_LOW] -force
}

validate_bd_design
save_bd_design
make_wrapper -files [get_files design_1.bd] -top
add_files -norecurse [file normalize ./$proj_name/$proj_name.gen/sources_1/bd/design_1/hdl/design_1_wrapper.vhd]
set_property top design_1_wrapper [current_fileset]
set_property strategy Performance_ExplorePostRoutePhysOpt [get_runs impl_1]
update_compile_order -fileset sources_1
puts "project ./$proj_name/$proj_name.xpr created"
