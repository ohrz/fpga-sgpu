## zybo-z7-20_sgpu, implementation only (PROCESSING_ORDER LATE): limits of the paths between the clocks.
## Each crossing has a synchronizer, or the data is stable when the receiver takes it. The data path delay has a
## limit of 10 ns. set_clock_groups is not possible here: it overrides the set_max_delay limits of the IPs
## (XPM FIFOs and handshakes, VTC, methodology check TIMING-24).
set clk_axi [get_clocks -of_objects [get_pins -hier -filter {NAME =~ */processing_system7_0/FCLK_CLK0}]]
set clk_vid [get_clocks -of_objects [get_pins -hier -filter {NAME =~ */sys_clk/clk_out1}]]
set clk_tx [get_clocks -include_generated_clocks -of_objects [get_pins -hier -filter {NAME =~ */hdmi_tx_clk/clk_out1}]]
set_max_delay -datapath_only -from $clk_axi -to $clk_vid 10.0
set_max_delay -datapath_only -from $clk_axi -to $clk_tx 10.0
set_max_delay -datapath_only -from $clk_vid -to $clk_axi 10.0
set_max_delay -datapath_only -from $clk_vid -to $clk_tx 10.0
set_max_delay -datapath_only -from $clk_tx -to $clk_axi 10.0
set_max_delay -datapath_only -from $clk_tx -to $clk_vid 10.0
