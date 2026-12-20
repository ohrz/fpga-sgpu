#-----------------------------------------------------------------------------
# Title      : ZCU106 SGPU design (zcu106_sgpu): pins and clock groups
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   Pins from zcu106_rev1.0_20180210.xdc (UG1244). The PL runs on the
#   board oscillator CLK_125. HDMI output: three GTH lanes of quad 223 (the transceiver IP places them), the
#   reference clock from the Si5324, the clock lane LVDS into the DP159, sideband and HDMI_CTL I2C on bank 87.
#-----------------------------------------------------------------------------

#---- 125 MHz board oscillator (bank 68, VADJ 1.8 V). The clocking wizard makes the 8 ns clock
set_property PACKAGE_PIN H9 [get_ports clk_125_clk_p]
set_property PACKAGE_PIN G9 [get_ports clk_125_clk_n]
set_property IOSTANDARD LVDS [get_ports {clk_125_clk_p clk_125_clk_n}]

#---- HDMI output
set_property PACKAGE_PIN AD8 [get_ports hdmi_refclk_p]
set_property PACKAGE_PIN AD7 [get_ports hdmi_refclk_n]
create_clock -name hdmi_refclk -period 6.734 [get_ports hdmi_refclk_p]
set_property PACKAGE_PIN G21 [get_ports hdmi_tx_clk_p]
set_property PACKAGE_PIN F21 [get_ports hdmi_tx_clk_n]
set_property IOSTANDARD LVDS [get_ports {hdmi_tx_clk_p hdmi_tx_clk_n}]
set_property PACKAGE_PIN AN6 [get_ports {hdmi_tx_p[0]}]
set_property PACKAGE_PIN AM4 [get_ports {hdmi_tx_p[1]}]
set_property PACKAGE_PIN AL6 [get_ports {hdmi_tx_p[2]}]
set_property PACKAGE_PIN AP4 [get_ports {hdmi_rx_p[0]}]
set_property PACKAGE_PIN AN2 [get_ports {hdmi_rx_p[1]}]
set_property PACKAGE_PIN AL2 [get_ports {hdmi_rx_p[2]}]
set_property PACKAGE_PIN N11 [get_ports hdmi_tx_en]
set_property PACKAGE_PIN H8  [get_ports hdmi_si5324_rst_n]
set_property PACKAGE_PIN G8  [get_ports hdmi_si5324_lol]
set_property PACKAGE_PIN N12 [get_ports hdmi_ctl_scl]
set_property PACKAGE_PIN P12 [get_ports hdmi_ctl_sda]
set_property IOSTANDARD LVCMOS33 [get_ports {hdmi_tx_en hdmi_si5324_rst_n hdmi_si5324_lol hdmi_ctl_scl hdmi_ctl_sda}]
set_property PULLUP true [get_ports {hdmi_ctl_scl hdmi_ctl_sda}]

#---- LEDs 0 to 5: hdmi status (I2C done, I2C error, transceiver up, power good, FIFO reader runs, underflow)
set_property PACKAGE_PIN AL11 [get_ports {led[0]}]
set_property PACKAGE_PIN AL13 [get_ports {led[1]}]
set_property PACKAGE_PIN AK13 [get_ports {led[2]}]
set_property PACKAGE_PIN AE15 [get_ports {led[3]}]
set_property PACKAGE_PIN AM8  [get_ports {led[4]}]
set_property PACKAGE_PIN AM9  [get_ports {led[5]}]
set_property IOSTANDARD LVCMOS12 [get_ports {led[*]}]

# board I/O without a timing
set_false_path -from [get_ports {hdmi_si5324_lol}]
set_false_path -to [get_ports {led[*] hdmi_tx_en hdmi_si5324_rst_n}]
