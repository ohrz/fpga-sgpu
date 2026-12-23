#-----------------------------------------------------------------------------
# Title      : RK7100 design of the Simple GPU (rk7100_sgpu)
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   The SGPU (firmware/common/sgpu) on the RK7100 with the options of the Zybo Z7-20 and HDMI output 1920x1080p60
#   through the ADV7511.
#
#     M_AXI_GP0 -> SmartConnect -> sgpu/s_axi          0x43C3_0000 (64 KB), the address of the Zybo
#                               -> status (AXI GPIO)   0x43C4_0000 (64 KB), rk7100_sgpu_status.vhd
#     sgpu/m_xf_axi   (AXI3 64) -> S_AXI_HP2   transform unit and list fetcher
#     sgpu/m_sort_axi (AXI3 64) -> S_AXI_HP3   list sort
#     sgpu/out_*  -> rk7100_hdmi_tx_phy -> ADV7511 (24 bits RGB). sw/adv7511.c starts the chip through
#                    the PS I2C0
#     sgpu/irq    -> IRQ_F2P[0] (SPI 29)
#
#   Clocks: 50 MHz oscillator of the board -> sys_clk: core clock (SGPU_CORE_MHZ) and the half of it (registers);
#   -> pix_clk: 148.5 MHz exactly (M 37.125, D 2, O 6.25). No PS clock and no PS reset.
#
#   PS: the FSBL comes from this design (make xsa-export). Thus the PS has all values of the board: DDR memory, UART,
#   SD card, eMMC, QSPI flash, Ethernet and USB.
#
#   No frame buffer and no DRM display: the source below the overlay is black (sgpu_axi_video.vhd).
#
#   Environment of make create:
#     SGPU_CORE_MHZ   core clock, default 240 (the highest one that closes), the Zybo has 150
#     SGPU_IMPL       implementation strategy, default Performance_ExplorePostRoutePhysOpt
#     SGPU_<option>   1 or 0 for each option of the list "options" below, default 1 (XF_SHARE=0 is not supported here)
#     SGPU_FILL_W 8, SGPU_MAX_ACTIVE 2048, SGPU_STENCIL_BITS 8, SGPU_SETUP_STREAM 5, SGPU_XF_B_OPEN 1
#-----------------------------------------------------------------------------

set proj_name  rk7100_sgpu
set script_dir [file normalize [file dirname [info script]]]
set target_dir [file normalize [file join $script_dir .. ..]]
set root_dir   [file normalize [file join $target_dir .. .. ..]]
proc envdef {name def} { return [expr {[info exists ::env($name)] && $::env($name) ne "" ? $::env($name) : $def}] }
set core_mhz [envdef SGPU_CORE_MHZ 240]
set sgpu_dir [file join $root_dir firmware common sgpu]

create_project $proj_name ./$proj_name -part xc7z100ffg900-2 -force
set_property target_language VHDL [current_project]

#---- sources: SGPU stages in the order of their vhdl_analyze_order files (VHDL-2008), the wrappers (VHDL-93, top of
#     a module reference), the output block to the ADV7511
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
foreach f {sgpu_axi_video sgpu_axi3_video} {
  add_files -norecurse [file join $root_dir firmware common hdl $f.vhd]
}
foreach f {rk7100_hdmi_tx_phy rk7100_sgpu_status} { add_files -norecurse [file join $target_dir hdl $f.vhd] }
add_files -fileset constrs_1 -norecurse [file join $target_dir constraints rk7100_sgpu.xdc]
set late [file join $target_dir constraints rk7100_sgpu_late.xdc]
add_files -fileset constrs_1 -norecurse $late
set_property PROCESSING_ORDER LATE [get_files $late]
set_property USED_IN_SYNTHESIS false [get_files $late]
update_compile_order -fileset sources_1

create_bd_design design_1

#---- SGPU: the same options as on the Zybo Z7-20 (doc/OPTIONS.md)
set options {HW_INDEX HW_XFORM HUD Z_FORWARD XF_PROFILE Z_PACKED XF_SHARE_MUL XF_VALPHA XF_VPIPE XF_LPIPE
  XF_DPIPE Z_FORWARD_2 ZFUNC SPLIT_COLOR FOUR_LINES COLOR_HOLD XF_ALPHA_TEST XF_CLIP XF_LIGHT_SPEC XF_LIGHT_FULL
  XF_TWO_SIDE SETUP_FAST XF_LFAST XF_LTAIL XF_COPY XF_LQUEUE XF_LAHEAD XF_FCHASE BLEND_FULL COLOR_MASK LOGIC_OP
  SCISSOR STENCIL PATTERN XF_RASTER XF_FOG XF_FOG_EXP POLY_OFFSET PACK_TRI PACK_FLAT LATE_LIMIT LINE_SKIP LANE_HAZ
  XF_PORT XF_SHARE}
if {[envdef SGPU_XF_PORT 1] ne "1" || [envdef SGPU_XF_SHARE 1] ne "1"} {
  error "rk7100_sgpu: SGPU_XF_PORT=1 and SGPU_XF_SHARE=1 are necessary (two memory ports)"
}
set sgpu [create_bd_cell -type module -reference sgpu_axi3_video sgpu]
set cfg [list CONFIG.G_FILL_W [envdef SGPU_FILL_W 8] CONFIG.G_MAX_ACTIVE [envdef SGPU_MAX_ACTIVE 2048] \
  CONFIG.G_STENCIL_BITS [envdef SGPU_STENCIL_BITS 8] CONFIG.G_SETUP_STREAM [envdef SGPU_SETUP_STREAM 5] \
  CONFIG.G_XF_B_OPEN [envdef SGPU_XF_B_OPEN 1] \
  CONFIG.G_MAX_WIDTH 1920 CONFIG.G_H_ACTIVE 1920 CONFIG.G_H_FP 88 CONFIG.G_H_SYNC 44 CONFIG.G_H_BP 148 \
  CONFIG.G_V_ACTIVE 1080 CONFIG.G_V_FP 4 CONFIG.G_V_SYNC 5 CONFIG.G_V_BP 36]
foreach o $options { lappend cfg CONFIG.G_$o [expr {[envdef SGPU_$o 1] eq "1" ? "true" : "false"}] }
set_property -dict $cfg $sgpu
puts "SGPU core clock $core_mhz MHz"

#---- PS: GP0 master, HP2 and HP3 with 64 bits, I2C0 on EMIO, one PL interrupt
set ps [create_bd_cell -type ip -vlnv xilinx.com:ip:processing_system7:5.5 processing_system7_0]
set_property -dict [list CONFIG.PCW_CRYSTAL_PERIPHERAL_FREQMHZ {33.333333} CONFIG.PCW_APU_PERIPHERAL_FREQMHZ {800} \
  CONFIG.PCW_UIPARAM_DDR_PARTNO {MT41J256M16 RE-125} CONFIG.PCW_DDR_RAM_HIGHADDR {0x3FFFFFFF} \
  CONFIG.PCW_USE_M_AXI_GP0 {1} CONFIG.PCW_USE_M_AXI_GP1 {0} \
  CONFIG.PCW_USE_S_AXI_HP0 {0} CONFIG.PCW_USE_S_AXI_HP1 {0} \
  CONFIG.PCW_USE_S_AXI_HP2 {1} CONFIG.PCW_S_AXI_HP2_DATA_WIDTH {64} \
  CONFIG.PCW_USE_S_AXI_HP3 {1} CONFIG.PCW_S_AXI_HP3_DATA_WIDTH {64} \
  CONFIG.PCW_USE_FABRIC_INTERRUPT {1} CONFIG.PCW_IRQ_F2P_INTR {1} \
  CONFIG.PCW_I2C0_PERIPHERAL_ENABLE {1} CONFIG.PCW_I2C0_I2C0_IO {EMIO}] $ps
# devices of the board on the PS pins (MIO). Bank 1 has 1.8 V. 187.5 MHz for the QSPI flash give an IO PLL of 1500 MHz
set_property -dict [list CONFIG.PCW_PRESET_BANK1_VOLTAGE {LVCMOS 1.8V} \
  CONFIG.PCW_UART0_PERIPHERAL_ENABLE {1} CONFIG.PCW_UART0_UART0_IO {MIO 14 .. 15} \
  CONFIG.PCW_SD0_PERIPHERAL_ENABLE {1} CONFIG.PCW_SD0_SD0_IO {MIO 40 .. 45} \
  CONFIG.PCW_SD1_PERIPHERAL_ENABLE {1} CONFIG.PCW_SD1_SD1_IO {MIO 46 .. 51} CONFIG.PCW_SDIO_PERIPHERAL_FREQMHZ {100} \
  CONFIG.PCW_QSPI_PERIPHERAL_ENABLE {1} CONFIG.PCW_QSPI_QSPI_IO {MIO 1 .. 6} CONFIG.PCW_QSPI_PERIPHERAL_FREQMHZ {187.5} \
  CONFIG.PCW_QSPI_GRP_SINGLE_SS_ENABLE {0} CONFIG.PCW_QSPI_GRP_IO1_ENABLE {1} CONFIG.PCW_QSPI_GRP_IO1_IO {MIO 0 9 .. 13} \
  CONFIG.PCW_QSPI_GRP_FBCLK_ENABLE {1} \
  CONFIG.PCW_ENET0_PERIPHERAL_ENABLE {1} CONFIG.PCW_ENET0_ENET0_IO {MIO 16 .. 27} \
  CONFIG.PCW_ENET0_GRP_MDIO_ENABLE {1} CONFIG.PCW_ENET0_GRP_MDIO_IO {MIO 52 .. 53} CONFIG.PCW_ENET_RESET_ENABLE {0} \
  CONFIG.PCW_USB0_PERIPHERAL_ENABLE {1} CONFIG.PCW_USB0_USB0_IO {MIO 28 .. 39} \
  CONFIG.PCW_USB0_RESET_ENABLE {1} CONFIG.PCW_USB0_RESET_IO {MIO 7} CONFIG.PCW_I2C_RESET_ENABLE {0} \
  CONFIG.PCW_GPIO_MIO_GPIO_ENABLE {1}] $ps
apply_bd_automation -rule xilinx.com:bd_rule:processing_system7 \
  -config {make_external "FIXED_IO, DDR" Master "Disable" Slave "Disable"} $ps
set i2c [create_bd_intf_port -mode Master -vlnv xilinx.com:interface:iic_rtl:1.0 hdmi_out_i2c]
connect_bd_intf_net [get_bd_intf_pins processing_system7_0/IIC_0] $i2c

#---- clocks and resets. Safe clock startup: no short pulse reaches the PS ports before the lock
create_bd_port -dir I -type clk -freq_hz 50000000 clk_50
set b [create_bd_cell -type ip -vlnv xilinx.com:ip:util_ds_buf:2.2 clk_in]
set_property CONFIG.C_BUF_TYPE {BUFG} $b
connect_bd_net [get_bd_ports clk_50] [get_bd_pins clk_in/BUFG_I]
set c50 [get_bd_pins clk_in/BUFG_O]
set cw [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 sys_clk]
set_property -dict [list CONFIG.PRIMITIVE {MMCM} CONFIG.PRIM_IN_FREQ {50.000} CONFIG.PRIM_SOURCE {No_buffer} \
  CONFIG.NUM_OUT_CLKS {2} CONFIG.CLKOUT1_REQUESTED_OUT_FREQ $core_mhz \
  CONFIG.CLKOUT2_USED {true} CONFIG.CLKOUT2_REQUESTED_OUT_FREQ [format %.4f [expr {$core_mhz / 2.0}]] \
  CONFIG.USE_RESET {false} CONFIG.USE_LOCKED {true} CONFIG.USE_SAFE_CLOCK_STARTUP {true}] $cw
set cp [create_bd_cell -type ip -vlnv xilinx.com:ip:clk_wiz:6.0 pix_clk]
set_property -dict [list CONFIG.PRIMITIVE {MMCM} CONFIG.PRIM_IN_FREQ {50.000} CONFIG.PRIM_SOURCE {No_buffer} \
  CONFIG.NUM_OUT_CLKS {1} CONFIG.CLKOUT1_REQUESTED_OUT_FREQ {148.500} \
  CONFIG.USE_RESET {false} CONFIG.USE_LOCKED {true}] $cp
connect_bd_net $c50 [get_bd_pins sys_clk/clk_in1] [get_bd_pins pix_clk/clk_in1]
set cclk [get_bd_pins sys_clk/clk_out1]
set rclk [get_bd_pins sys_clk/clk_out2]
set pclk [get_bd_pins pix_clk/clk_out1]
set one [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:1.1 one]
set_property -dict [list CONFIG.CONST_WIDTH {1} CONFIG.CONST_VAL {1}] $one
foreach {r c l} [list rst_core $cclk sys_clk/locked rst_reg $rclk sys_clk/locked rst_pix $pclk pix_clk/locked] {
  create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 $r
  connect_bd_net $c [get_bd_pins $r/slowest_sync_clk]
  connect_bd_net [get_bd_pins one/dout] [get_bd_pins $r/ext_reset_in]
  connect_bd_net [get_bd_pins $l] [get_bd_pins $r/dcm_locked]
}
connect_bd_net $cclk [get_bd_pins sgpu/core_clk]
connect_bd_net [get_bd_pins rst_core/peripheral_aresetn] [get_bd_pins sgpu/core_rstn]
connect_bd_net $pclk [get_bd_pins sgpu/pix_clk]
connect_bd_net [get_bd_pins rst_pix/peripheral_aresetn] [get_bd_pins sgpu/pix_rstn]

#---- HDMI output
create_bd_cell -type module -reference rk7100_hdmi_tx_phy hdmi
connect_bd_net $pclk [get_bd_pins hdmi/pix_clk]
foreach {a b} {out_data vid_data out_active vid_active out_hsync vid_hsync out_vsync vid_vsync} {
  connect_bd_net [get_bd_pins sgpu/$a] [get_bd_pins hdmi/$b]
}
create_bd_port -dir O -from 23 -to 0 hdmi_tx_d
foreach p {hdmi_tx_clk hdmi_tx_hs hdmi_tx_vs hdmi_tx_de} { create_bd_port -dir O $p }
foreach p {hdmi_tx_clk hdmi_tx_d hdmi_tx_hs hdmi_tx_vs hdmi_tx_de} {
  connect_bd_net [get_bd_pins hdmi/$p] [get_bd_ports $p]
}

#---- status word and fan
create_bd_cell -type module -reference rk7100_sgpu_status board
connect_bd_net $c50 [get_bd_pins board/clk_50]
connect_bd_net $rclk [get_bd_pins board/reg_clk]
connect_bd_net $pclk [get_bd_pins board/pix_clk]
connect_bd_net [get_bd_pins pix_clk/locked] [get_bd_pins board/pix_locked]
connect_bd_net [get_bd_pins sgpu/out_vsync] [get_bd_pins board/vsync]
create_bd_port -dir O fan_pwm
connect_bd_net [get_bd_pins board/fan_pwm] [get_bd_ports fan_pwm]

#---- registers: only the port to the SGPU has the core clock
set g [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 status]
set_property -dict [list CONFIG.C_GPIO_WIDTH {32} CONFIG.C_ALL_INPUTS {1}] $g
connect_bd_net [get_bd_pins board/status] [get_bd_pins status/gpio_io_i]
set axil [create_bd_cell -type ip -vlnv xilinx.com:ip:smartconnect:1.0 axil]
set_property -dict [list CONFIG.NUM_SI {1} CONFIG.NUM_MI {2} CONFIG.NUM_CLKS {2}] $axil
connect_bd_intf_net [get_bd_intf_pins processing_system7_0/M_AXI_GP0] [get_bd_intf_pins axil/S00_AXI]
connect_bd_intf_net [get_bd_intf_pins axil/M00_AXI] [get_bd_intf_pins sgpu/s_axi]
connect_bd_intf_net [get_bd_intf_pins axil/M01_AXI] [get_bd_intf_pins status/S_AXI]
connect_bd_net $rclk [get_bd_pins axil/aclk] [get_bd_pins status/s_axi_aclk] \
  [get_bd_pins processing_system7_0/M_AXI_GP0_ACLK]
connect_bd_net $cclk [get_bd_pins axil/aclk1]
connect_bd_net [get_bd_pins rst_reg/peripheral_aresetn] [get_bd_pins axil/aresetn] [get_bd_pins status/s_axi_aresetn]

#---- memory ports, without an interconnect
set ports {m_xf_axi 2 m_sort_axi 3}
foreach {m n} $ports {
  connect_bd_intf_net [get_bd_intf_pins sgpu/$m] [get_bd_intf_pins processing_system7_0/S_AXI_HP$n]
  connect_bd_net $cclk [get_bd_pins processing_system7_0/S_AXI_HP${n}_ACLK]
}
connect_bd_net [get_bd_pins sgpu/irq] [get_bd_pins processing_system7_0/IRQ_F2P]

#---- address map
foreach {off seg} {0x43C30000 sgpu/s_axi 0x43C40000 status/S_AXI} {
  assign_bd_address -offset $off -range 0x10000 -target_address_space [get_bd_addr_spaces processing_system7_0/Data] \
    [get_bd_addr_segs -of_objects [get_bd_intf_pins $seg]] -force
}
foreach {m n} $ports {
  assign_bd_address -offset 0x00000000 -range 0x40000000 -target_address_space [get_bd_addr_spaces sgpu/$m] \
    [get_bd_addr_segs processing_system7_0/S_AXI_HP$n/HP${n}_DDR_LOWOCM] -force
}

validate_bd_design

foreach {cell name want} [list $cp "pixel clock" 148.5 $cw "core clock" $core_mhz] {
  set f [expr {50.0 * [get_property CONFIG.MMCM_CLKFBOUT_MULT_F $cell] / [get_property CONFIG.MMCM_DIVCLK_DIVIDE $cell] \
    / [get_property CONFIG.MMCM_CLKOUT0_DIVIDE_F $cell]}]
  puts [format "INFO: %s %.4f MHz" $name $f]
  if {abs($f - $want) > 0.0001 * $want / 100} { error "$name: [format %.5f $f] MHz in place of $want MHz" }
}

save_bd_design
make_wrapper -files [get_files design_1.bd] -top
add_files -norecurse [file normalize ./$proj_name/$proj_name.gen/sources_1/bd/design_1/hdl/design_1_wrapper.vhd]
set_property top design_1_wrapper [current_fileset]
set_property strategy [envdef SGPU_IMPL Performance_ExplorePostRoutePhysOpt] [get_runs impl_1]
update_compile_order -fileset sources_1
puts "project ./$proj_name/$proj_name.xpr created"
