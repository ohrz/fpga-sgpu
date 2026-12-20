#-----------------------------------------------------------------------------
# Title      : RK7100 SGPU design (rk7100_sgpu): pins
#-----------------------------------------------------------------------------
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-20
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------
# Description:
#   HDMI output to the ADV7511 (bank 35, 1.8 V), its I2C on the PS I2C0, 50 MHz oscillator and fan. The pins come
#   from the pin list of the vendor (ZYNQ7100-F V1.0).
#-----------------------------------------------------------------------------
set_property BITSTREAM.GENERAL.COMPRESS TRUE [current_design]
set_property CFGBVS VCCO [current_design]
set_property CONFIG_VOLTAGE 3.3 [current_design]

#---- 50 MHz oscillator
set_property PACKAGE_PIN AD18 [get_ports clk_50]
set_property IOSTANDARD LVCMOS33 [get_ports clk_50]
create_clock -name clk_50 -period 20.000 [get_ports clk_50]

#---- fan PWM (rk7100_sgpu_status.vhd)
set_property PACKAGE_PIN W21 [get_ports fan_pwm]
set_property IOSTANDARD LVCMOS33 [get_ports fan_pwm]
set_false_path -to [get_ports fan_pwm]

#---- HDMI output: 24-bit RGB, DE, HS, VS, forwarded pixel clock
set_property PACKAGE_PIN F14 [get_ports hdmi_tx_clk]
set_property PACKAGE_PIN K13 [get_ports {hdmi_tx_d[0]}]
set_property PACKAGE_PIN E17 [get_ports {hdmi_tx_d[1]}]
set_property PACKAGE_PIN F17 [get_ports {hdmi_tx_d[2]}]
set_property PACKAGE_PIN D16 [get_ports {hdmi_tx_d[3]}]
set_property PACKAGE_PIN E16 [get_ports {hdmi_tx_d[4]}]
set_property PACKAGE_PIN E15 [get_ports {hdmi_tx_d[5]}]
set_property PACKAGE_PIN G14 [get_ports {hdmi_tx_d[6]}]
set_property PACKAGE_PIN D14 [get_ports {hdmi_tx_d[7]}]
set_property PACKAGE_PIN H13 [get_ports {hdmi_tx_d[8]}]
set_property PACKAGE_PIN J13 [get_ports {hdmi_tx_d[9]}]
set_property PACKAGE_PIN G15 [get_ports {hdmi_tx_d[10]}]
set_property PACKAGE_PIN F15 [get_ports {hdmi_tx_d[11]}]
set_property PACKAGE_PIN G16 [get_ports {hdmi_tx_d[12]}]
set_property PACKAGE_PIN C13 [get_ports {hdmi_tx_d[13]}]
set_property PACKAGE_PIN A15 [get_ports {hdmi_tx_d[14]}]
set_property PACKAGE_PIN J15 [get_ports {hdmi_tx_d[15]}]
set_property PACKAGE_PIN B15 [get_ports {hdmi_tx_d[16]}]
set_property PACKAGE_PIN D15 [get_ports {hdmi_tx_d[17]}]
set_property PACKAGE_PIN B16 [get_ports {hdmi_tx_d[18]}]
set_property PACKAGE_PIN A17 [get_ports {hdmi_tx_d[19]}]
set_property PACKAGE_PIN B17 [get_ports {hdmi_tx_d[20]}]
set_property PACKAGE_PIN C17 [get_ports {hdmi_tx_d[21]}]
set_property PACKAGE_PIN J16 [get_ports {hdmi_tx_d[22]}]
set_property PACKAGE_PIN H16 [get_ports {hdmi_tx_d[23]}]
set_property PACKAGE_PIN J14 [get_ports hdmi_tx_de]
set_property PACKAGE_PIN C14 [get_ports hdmi_tx_hs]
set_property PACKAGE_PIN C16 [get_ports hdmi_tx_vs]
set_property PACKAGE_PIN H14 [get_ports hdmi_out_i2c_scl_io]
set_property PACKAGE_PIN K15 [get_ports hdmi_out_i2c_sda_io]
set_property IOSTANDARD LVCMOS18 [get_ports {hdmi_tx_clk hdmi_tx_d[*] hdmi_tx_de hdmi_tx_hs hdmi_tx_vs hdmi_out_i2c_scl_io hdmi_out_i2c_sda_io}]
set_property SLEW FAST [get_ports {hdmi_tx_clk hdmi_tx_d[*] hdmi_tx_de hdmi_tx_hs hdmi_tx_vs}]
set_property DRIVE 8 [get_ports {hdmi_tx_d[*]}]
