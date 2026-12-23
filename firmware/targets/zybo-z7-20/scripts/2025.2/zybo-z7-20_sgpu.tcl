#-----------------------------------------------------------------------------
# Title      : Zybo Z7-20 design of the SGPU (zybo-z7-20_sgpu)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   The SGPU core (firmware/common/sgpu) between the Linux display and the HDMI output:
#
#     DDR -> frame buffer read -> video out + VTC --> sgpu_core --> rgb2dvi -> HDMI TX
#
#   The board has no HDMI transmitter: the PL makes TMDS with the Digilent IP rgb2dvi
#   (_Checkouts/vivado-library, FLOW=vivado make setup). The options of the SGPU are in
#   sgpu_config.tcl in this directory.
#
#   Clocks: FCLK0 of the PS (100 MHz) for AXI-Lite. A PLL makes the core clock (150 MHz). A
#   clocking wizard makes the pixel clock. Linux sets it for each display mode (patch 0003).
#
#   Memory ports: HP0 frame buffer read, HP2 transform unit and list fetcher, HP3 list sort.
#
#   Address map (M_AXI_GP0) and interrupts (IRQ_F2P[n] = SPI 29+n):
#     0x4300_0000 frame buffer read              IRQ 1 (30)
#     0x43C0_0000 VTC generator                  IRQ 0 (29)
#     0x43C1_0000 clocking wizard (pixel clock)
#     0x43C3_0000 SGPU registers                 IRQ 5 (34)
#     0x4120_0000 frame buffer reset GPIO
#     0x4122_0000 HDMI control GPIO: channel 2 bit 0 = hot plug detect of the monitor
#     0x4160_0000 AXI IIC on the DDC lines (EDID of the monitor)   IRQ 3 (32)
#
#   Usage: PLATFORM=zybo-z7-20 FLOW=vivado make create
#-----------------------------------------------------------------------------

set proj_name  zybo-z7-20_sgpu
set script_dir [file normalize [file dirname [info script]]]
set target_dir [file normalize [file join $script_dir .. ..]]
set root_dir   [file normalize [file join $target_dir .. .. ..]]
set video_lib  [file join $root_dir firmware common scripts hdmi_video.tcl]
set dgl_repo   [file join $root_dir _Checkouts vivado-library]
set sgpu_dir   [file join $root_dir firmware common sgpu]
set pix_hz     148500000
source [file join $script_dir sgpu_config.tcl]
# G_WRITE_BACK: the frame buffer read (HP0) goes through the SGPU, which writes its pictures through the write
# channels of the same port
set write_back [expr {[dict exists $sgpu_config G_WRITE_BACK] && [dict get $sgpu_config G_WRITE_BACK]}]
if { ![file isdirectory [file join $dgl_repo ip rgb2dvi]] } {
  error "Digilent vivado-library not found: $dgl_repo (FLOW=vivado make setup)"
}

create_project $proj_name ./$proj_name -part xc7z020clg400-1 -force
set_property board_part_repo_paths [list [file join $target_dir board_files]] [current_project]
set_property board_part digilentinc.com:zybo-z7-20:part0:1.1 [current_project]
set_property target_language VHDL [current_project]
set_property ip_repo_paths [list $dgl_repo] [current_project]
update_ip_catalog

# SGPU: the RTL stages in the order of their vhdl_analyze_order files (VHDL-2008),
# and the board wrapper (VHDL-93, module reference top)
foreach stage {rtl/lib rtl/pkg rtl/linebuf rtl/video rtl/pixel rtl/fill rtl/geometry rtl/list rtl/control rtl/top} {
  set fh [open [file join $sgpu_dir $stage vhdl_analyze_order] r]
  foreach line [split [read $fh] "\n"] {
    set line [string trim $line]
    if { $line eq "" || [string index $line 0] eq "#" } { continue }
    set f [file normalize [file join $sgpu_dir $stage $line]]
    add_files -norecurse $f
    set_property file_type {VHDL 2008} [get_files $f]
  }
  close $fh
}
add_files -norecurse [file join $target_dir hdl zybo_sgpu_video.vhd]
update_compile_order -fileset sources_1

add_files -fileset constrs_1 [file join $target_dir constraints zybo-z7-20_sgpu.xdc]
# for the implementation only: asynchronous clock groups, and the delay of the reset net of the clock divider
# in rgb2dvi (a wrong delay makes the HDMI picture black)
foreach f {zybo-z7-20_sgpu_late.xdc zybo-z7-20_rgb2dvi_late.xdc} {
  set late [file join $target_dir constraints $f]
  add_files -fileset constrs_1 $late
  set_property PROCESSING_ORDER LATE [get_files $late]
  set_property USED_IN_SYNTHESIS false [get_files $late]
}

source $video_lib
create_bd_design design_1

#---- PS: board preset, FCLK0 100 MHz only, GP0, HP0, HP2, HP3 (64 bit), PL interrupts
set ps [create_bd_cell -type ip -vlnv xilinx.com:ip:processing_system7:5.5 processing_system7_0]
apply_bd_automation -rule xilinx.com:bd_rule:processing_system7 \
  -config {make_external "FIXED_IO, DDR" apply_board_preset "1" Master "Disable" Slave "Disable"} $ps
set_property -dict [list CONFIG.PCW_FPGA0_PERIPHERAL_FREQMHZ {100} CONFIG.PCW_EN_CLK1_PORT {0} \
  CONFIG.PCW_EN_CLK2_PORT {0} CONFIG.PCW_EN_CLK3_PORT {0} CONFIG.PCW_USE_M_AXI_GP0 {1} \
  CONFIG.PCW_USE_S_AXI_HP0 {1} CONFIG.PCW_S_AXI_HP0_DATA_WIDTH {64} \
  CONFIG.PCW_USE_S_AXI_HP1 0 CONFIG.PCW_S_AXI_HP1_DATA_WIDTH {64} \
  CONFIG.PCW_USE_S_AXI_HP2 {1} CONFIG.PCW_S_AXI_HP2_DATA_WIDTH {64} \
  CONFIG.PCW_USE_S_AXI_HP3 {1} CONFIG.PCW_S_AXI_HP3_DATA_WIDTH {64} \
  CONFIG.PCW_USE_FABRIC_INTERRUPT {1} CONFIG.PCW_IRQ_F2P_INTR {1}] $ps
set clk0 [get_bd_pins processing_system7_0/FCLK_CLK0]

#---- clocks and resets
set sys [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 sys_clk]
set_property -dict [list CONFIG.PRIMITIVE {PLL} CONFIG.PRIM_IN_FREQ {100.000} CONFIG.PRIM_SOURCE {No_buffer} \
  CONFIG.NUM_OUT_CLKS {2} CONFIG.CLKOUT1_REQUESTED_OUT_FREQ {150.000} CONFIG.CLKOUT2_USED {true} \
  CONFIG.CLKOUT2_REQUESTED_OUT_FREQ {200.000} CONFIG.USE_RESET {true} CONFIG.RESET_TYPE {ACTIVE_LOW} \
  CONFIG.USE_LOCKED {true}] $sys
connect_bd_net $clk0 [get_bd_pins sys_clk/clk_in1]
connect_bd_net [get_bd_pins processing_system7_0/FCLK_RESET0_N] [get_bd_pins sys_clk/resetn]
set vclk [get_bd_pins sys_clk/clk_out1]

create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 rst_axi
create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 rst_video
connect_bd_net $clk0 [get_bd_pins rst_axi/slowest_sync_clk]
connect_bd_net $vclk [get_bd_pins rst_video/slowest_sync_clk]
connect_bd_net [get_bd_pins processing_system7_0/FCLK_RESET0_N] [get_bd_pins rst_axi/ext_reset_in] [get_bd_pins rst_video/ext_reset_in]
connect_bd_net [get_bd_pins sys_clk/locked] [get_bd_pins rst_video/dcm_locked]
set rst0 [get_bd_pins rst_axi/peripheral_aresetn]
set vrst [get_bd_pins rst_video/peripheral_aresetn]

#---- AXI-Lite: an AXI Interconnect with the area strategy (a SmartConnect needs 2.0k LUT and 3.8k FF). It adds
# clock converters for the ports on the core clock
set axil [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_interconnect:2.1 axil]
set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI 7 CONFIG.STRATEGY {1}] $axil
# A register slice between M_AXI_GP0 and the interconnect: the output pins of the PS have a clock to out of 1.4 ns
set gp0_rs [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_register_slice:2.1 gp0_rs]
set_property -dict [list CONFIG.REG_AW {1} CONFIG.REG_AR {1}] $gp0_rs
connect_bd_intf_net [get_bd_intf_pins processing_system7_0/M_AXI_GP0] [get_bd_intf_pins gp0_rs/S_AXI]
connect_bd_intf_net [get_bd_intf_pins gp0_rs/M_AXI] [get_bd_intf_pins axil/S00_AXI]
connect_bd_net $clk0 [get_bd_pins gp0_rs/aclk]
connect_bd_net $rst0 [get_bd_pins gp0_rs/aresetn]
connect_bd_net $clk0 [get_bd_pins axil/ACLK] [get_bd_pins axil/S00_ACLK] \
  [get_bd_pins processing_system7_0/M_AXI_GP0_ACLK]
connect_bd_net $rst0 [get_bd_pins axil/ARESETN] [get_bd_pins axil/S00_ARESETN]
# master interfaces in the order of the AXI-Lite connections below
set axil_slaves {hdmi_tx/S_AXI_FB hdmi_tx/S_AXI_VTC hdmi_tx/S_AXI_FB_GPIO hdmi_tx_clk/s_axi_lite hdmi_tx_iic/S_AXI
                 hdmi_ctrl_gpio/S_AXI sgpu/s_axi}
for {set n 0} {$n < [llength $axil_slaves]} {incr n} {
  set i [format %02d $n]
  if {[lindex $axil_slaves $n] in {hdmi_tx/S_AXI_FB sgpu/s_axi}} {
    connect_bd_net $vclk [get_bd_pins axil/M${i}_ACLK]
    connect_bd_net $vrst [get_bd_pins axil/M${i}_ARESETN]
  } else {
    connect_bd_net $clk0 [get_bd_pins axil/M${i}_ACLK]
    connect_bd_net $rst0 [get_bd_pins axil/M${i}_ARESETN]
  }
}

#---- memory ports on the core clock: one HP port for each master (the wrapper has AXI3 ports, bursts <= 16)
foreach hp {0 2 3} {
  connect_bd_net $vclk [get_bd_pins processing_system7_0/S_AXI_HP${hp}_ACLK]
}
foreach {pc hp} {hdmi_tx_pc 0} {
  create_bd_cell -type ip -vlnv xilinx.com:ip:axi_protocol_converter:2.1 $pc
  set_property -dict [list CONFIG.SI_PROTOCOL {AXI4} CONFIG.MI_PROTOCOL {AXI3}] [get_bd_cells $pc]
  connect_bd_net $vclk [get_bd_pins $pc/aclk]
  connect_bd_net $vrst [get_bd_pins $pc/aresetn]
  # (with G_WRITE_BACK the frame buffer read on HP0 goes through the SGPU, see below)
  if {$write_back && $hp == 0} { continue }
  connect_bd_intf_net [get_bd_intf_pins $pc/M_AXI] [get_bd_intf_pins processing_system7_0/S_AXI_HP${hp}]
}

#---- HDMI output: pixel clock (reprogrammed by Linux), pipeline, rgb2dvi
set pclk [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 hdmi_tx_clk]
set_property -dict [list CONFIG.PRIM_IN_FREQ {100.000} CONFIG.PRIM_SOURCE {No_buffer} \
  CONFIG.USE_DYN_RECONFIG {true} CONFIG.INTERFACE_SELECTION {Enable_AXI} \
  CONFIG.CLKOUT1_REQUESTED_OUT_FREQ {148.500} CONFIG.USE_RESET {false} \
  CONFIG.USE_LOCKED {true} CONFIG.USE_PHASE_ALIGNMENT {false}] $pclk
connect_bd_net $clk0 [get_bd_pins hdmi_tx_clk/clk_in1] [get_bd_pins hdmi_tx_clk/s_axi_aclk]
connect_bd_net $rst0 [get_bd_pins hdmi_tx_clk/s_axi_aresetn]

hdmi_video_tx hdmi_tx
connect_bd_net $clk0 [get_bd_pins hdmi_tx/s_axi_aclk]
connect_bd_net $rst0 [get_bd_pins hdmi_tx/s_axi_aresetn]
connect_bd_net $vclk [get_bd_pins hdmi_tx/video_aclk]
connect_bd_net $vrst [get_bd_pins hdmi_tx/video_aresetn]
connect_bd_net [get_bd_pins hdmi_tx_clk/clk_out1] [get_bd_pins hdmi_tx/pix_clk]
connect_bd_intf_net [get_bd_intf_pins hdmi_tx/M_AXI_MM] [get_bd_intf_pins hdmi_tx_pc/S_AXI]
# Linux sets the timing of each mode
set_property CONFIG.VIDEO_MODE 1080p [get_bd_cells hdmi_tx/vtc]

# serial clock (5x) from an MMCM inside rgb2dvi: kClkRange 1 = 120 MHz pixel clock and
# more; held in reset until the pixel clock MMCM has locked,
# i.e. after every mode change
set tx [create_bd_cell -type ip -vlnv digilentinc.com:ip:rgb2dvi:1.4 hdmi_tx_dvi]
set_property -dict [list CONFIG.kGenerateSerialClk {true} CONFIG.kClkPrimitive {MMCM} CONFIG.kClkRange 1 \
  CONFIG.kRstActiveHigh {false}] $tx
# the SGPU (hdl/zybo_sgpu_video.vhd) gives the pixel clock, its reset and the video to rgb2dvi
set sgpu [create_bd_cell -type module -reference zybo_sgpu_video sgpu]
set_property CONFIG.G_HDMI_IN false $sgpu
foreach {generic value} $sgpu_config {
  set_property CONFIG.$generic $value $sgpu
  puts "SGPU: $generic $value"
}
if {$write_back} {
  connect_bd_intf_net [get_bd_intf_pins hdmi_tx_pc/M_AXI] [get_bd_intf_pins sgpu/s_scan_axi]
  connect_bd_intf_net [get_bd_intf_pins sgpu/m_scan_axi] [get_bd_intf_pins processing_system7_0/S_AXI_HP0]
}
connect_bd_net $vclk [get_bd_pins sgpu/core_clk]
connect_bd_net $vrst [get_bd_pins sgpu/core_rstn]
connect_bd_net [get_bd_pins hdmi_tx_clk/clk_out1] [get_bd_pins sgpu/local_clk]
connect_bd_net [get_bd_pins hdmi_tx_clk/locked] [get_bd_pins sgpu/local_locked]
foreach {a b} {vid_data drm_data vid_active drm_active vid_hsync drm_hsync vid_vsync drm_vsync} {
  connect_bd_net [get_bd_pins hdmi_tx/$a] [get_bd_pins sgpu/$b]
}
set_property CONFIG.FREQ_HZ $pix_hz [get_bd_pins sgpu/pix_clk]
connect_bd_net [get_bd_pins sgpu/pix_clk] [get_bd_pins hdmi_tx_dvi/PixelClk]
connect_bd_net [get_bd_pins sgpu/out_rst_n] [get_bd_pins hdmi_tx_dvi/aRst_n]
foreach {a b} {out_data vid_pData out_active vid_pVDE out_hsync vid_pHSync out_vsync vid_pVSync} {
  connect_bd_net [get_bd_pins sgpu/$a] [get_bd_pins hdmi_tx_dvi/$b]
}
create_bd_intf_port -mode Master -vlnv digilentinc.com:interface:tmds_rtl:1.0 hdmi_out
connect_bd_intf_net [get_bd_intf_pins hdmi_tx_dvi/TMDS] [get_bd_intf_ports hdmi_out]

# DDC of the output (monitor EDID): AXI IIC
create_bd_cell -type ip -vlnv xilinx.com:ip:axi_iic:2.1 hdmi_tx_iic
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:iic_rtl:1.0 hdmi_out_ddc
connect_bd_intf_net [get_bd_intf_pins hdmi_tx_iic/IIC] [get_bd_intf_ports hdmi_out_ddc]
connect_bd_net $clk0 [get_bd_pins hdmi_tx_iic/s_axi_aclk]
connect_bd_net $rst0 [get_bd_pins hdmi_tx_iic/s_axi_aresetn]

# SGPU: the transform unit and the list fetcher share one port (G_XF_SHARE), the list sort has its own port
connect_bd_intf_net [get_bd_intf_pins sgpu/m_sort_axi] [get_bd_intf_pins processing_system7_0/S_AXI_HP3]
connect_bd_intf_net [get_bd_intf_pins sgpu/m_xf_axi] [get_bd_intf_pins processing_system7_0/S_AXI_HP2]
set zero [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:1.1 zero]
set_property -dict [list CONFIG.CONST_WIDTH {1} CONFIG.CONST_VAL {0}] $zero

# the video input of the wrapper is not used (G_HDMI_IN false)
set zero24 [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:1.1 zero24]
set_property -dict [list CONFIG.CONST_WIDTH {24} CONFIG.CONST_VAL {0}] $zero24
connect_bd_net [get_bd_pins zero24/dout] [get_bd_pins sgpu/rx_data]
foreach p {rx_clk rx_locked rx_active rx_hsync rx_vsync} {
  connect_bd_net [get_bd_pins zero/dout] [get_bd_pins sgpu/$p]
}

#---- HDMI control GPIO: channel 2 bit 0 = hot plug detect of the monitor (channel 1 and bit 1 are not used)
set ctl [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 hdmi_ctrl_gpio]
set_property -dict [list CONFIG.C_GPIO_WIDTH {1} CONFIG.C_ALL_OUTPUTS {1} CONFIG.C_DOUT_DEFAULT {0x00000001} \
  CONFIG.C_IS_DUAL {1} CONFIG.C_GPIO2_WIDTH {2} CONFIG.C_ALL_INPUTS_2 {1}] $ctl
connect_bd_net $clk0 [get_bd_pins hdmi_ctrl_gpio/s_axi_aclk]
connect_bd_net $rst0 [get_bd_pins hdmi_ctrl_gpio/s_axi_aresetn]
create_bd_port -dir I -from 0 -to 0 hdmi_out_hpd
set ctl_in [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat:2.1 hdmi_ctrl_in]
set_property CONFIG.NUM_PORTS {2} $ctl_in
connect_bd_net [get_bd_ports hdmi_out_hpd] [get_bd_pins hdmi_ctrl_in/In0]
connect_bd_net [get_bd_pins zero/dout] [get_bd_pins hdmi_ctrl_in/In1]
connect_bd_net [get_bd_pins hdmi_ctrl_in/dout] [get_bd_pins hdmi_ctrl_gpio/gpio2_io_i]

#---- AXI-Lite connections
for {set n 0} {$n < [llength $axil_slaves]} {incr n} {
  connect_bd_intf_net [get_bd_intf_pins axil/M[format %02d $n]_AXI] [get_bd_intf_pins [lindex $axil_slaves $n]]
}

#---- interrupts
set irq [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconcat:2.1 irq_concat]
set_property CONFIG.NUM_PORTS {6} $irq
foreach {i pin} {0 hdmi_tx/irq_vtc 1 hdmi_tx/irq_fb 2 zero/dout 3 hdmi_tx_iic/iic2intc_irpt 4 zero/dout
                 5 sgpu/irq} {
  connect_bd_net [get_bd_pins $pin] [get_bd_pins irq_concat/In$i]
}
connect_bd_net [get_bd_pins irq_concat/dout] [get_bd_pins processing_system7_0/IRQ_F2P]

#---- address map
set ps_space [get_bd_addr_spaces processing_system7_0/Data]
foreach {off rng seg} {
    0x43000000 0x10000 hdmi_tx/frmbuf_rd/s_axi_CTRL
    0x43C00000 0x10000 hdmi_tx/vtc/ctrl
    0x43C10000 0x10000 hdmi_tx_clk/s_axi_lite
    0x41200000 0x10000 hdmi_tx/frmbuf_rd_rst_gpio/S_AXI
    0x41220000 0x10000 hdmi_ctrl_gpio/S_AXI
    0x41600000 0x10000 hdmi_tx_iic/S_AXI
    0x43C30000 0x10000 sgpu/s_axi} {
  assign_bd_address -offset $off -range $rng -target_address_space $ps_space \
    [get_bd_addr_segs -of_objects [get_bd_intf_pins $seg]] -force
}
if {$write_back} {
  assign_bd_address -offset 0x00000000 -range 0x40000000 \
    -target_address_space [get_bd_addr_spaces hdmi_tx/frmbuf_rd/Data_m_axi_mm_video] \
    [get_bd_addr_segs -of_objects [get_bd_intf_pins sgpu/s_scan_axi]] -force
  assign_bd_address -offset 0x00000000 -range 0x40000000 -target_address_space [get_bd_addr_spaces sgpu/m_scan_axi] \
    [get_bd_addr_segs processing_system7_0/S_AXI_HP0/HP0_DDR_LOWOCM] -force
}
foreach {space hp} {hdmi_tx/frmbuf_rd/Data_m_axi_mm_video 0 sgpu/m_sort_axi 3 sgpu/m_xf_axi 2} {
  if {$write_back && [string match hdmi_tx* $space]} { continue }
  assign_bd_address -offset 0x00000000 -range 0x40000000 -target_address_space [get_bd_addr_spaces $space] \
    [get_bd_addr_segs processing_system7_0/S_AXI_HP${hp}/HP${hp}_DDR_LOWOCM] -force
}

validate_bd_design
save_bd_design
make_wrapper -files [get_files design_1.bd] -top
add_files -norecurse [file normalize ./$proj_name/$proj_name.gen/sources_1/bd/design_1/hdl/design_1_wrapper.vhd]
set_property top design_1_wrapper [current_fileset]
# timing at 150 MHz: optimization and placement with the directive Explore,
# physical optimization (after the placement and after the routing) and routing with AggressiveExplore
set_property strategy Performance_ExplorePostRoutePhysOpt [get_runs impl_1]
set_property STEPS.PHYS_OPT_DESIGN.ARGS.DIRECTIVE AggressiveExplore [get_runs impl_1]
set_property STEPS.ROUTE_DESIGN.ARGS.DIRECTIVE AggressiveExplore [get_runs impl_1]
set_property STEPS.POST_ROUTE_PHYS_OPT_DESIGN.ARGS.DIRECTIVE AggressiveExplore [get_runs impl_1]
# more phys_opt_design passes while the setup slack is negative (the routed design ends close to zero)
set post_route_hook [file join $script_dir zybo-z7-20_sgpu_post_route.tcl]
add_files -fileset utils_1 -norecurse $post_route_hook
set_property STEPS.POST_ROUTE_PHYS_OPT_DESIGN.TCL.POST [get_files $post_route_hook] [get_runs impl_1]
# fixed places for the block RAMs and the DSPs, for the implementation only. The design uses 99 % of the block RAMs
# and 95 % of the DSPs: a free placement can end with another floor plan and a much worse slack
if {$sgpu_macro_loc ne ""} {
  set macro_loc [file join $target_dir constraints $sgpu_macro_loc]
  add_files -fileset constrs_1 -norecurse $macro_loc
  set_property USED_IN_SYNTHESIS false [get_files $macro_loc]
  set_property PROCESSING_ORDER LATE [get_files $macro_loc]
}
update_compile_order -fileset sources_1
puts "project ./$proj_name/$proj_name.xpr created"
