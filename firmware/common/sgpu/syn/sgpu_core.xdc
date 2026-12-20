# OOC clocks of sgpu_core (Zybo Z7-20): fill clock 150 MHz, pixel clock 74.25 MHz (720p60)
create_clock -period 6.667 -name core_clk [get_ports core_clk_i]
create_clock -period 13.468 -name vid_clk [get_ports vid_clk_i]
# The crossings are cc_vector toggle handshakes and the dual clock line buffer RAM.
set_clock_groups -asynchronous -group core_clk -group vid_clk
