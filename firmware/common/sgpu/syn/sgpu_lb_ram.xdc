# OOC clocks of sgpu_lb_ram: fill clock 150 MHz, pixel clock 74.25 MHz (Zybo, 720p60)
create_clock -period 6.667 -name fill_clk [get_ports a_clk_i]
create_clock -period 13.468 -name pix_clk [get_ports b_clk_i]
set_clock_groups -asynchronous -group fill_clk -group pix_clk
