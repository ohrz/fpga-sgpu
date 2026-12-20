## zybo-z7-20_sgpu without the HDMI input (SGPU_HDMI_IN=0), implementation only (PROCESSING_ORDER LATE):
## the asynchronous clock groups of zybo-z7-20_hdmi_late.xdc without the input pixel clock.
set_clock_groups -asynchronous \
  -group [get_clocks -of_objects [get_pins -hier -filter {NAME =~ */processing_system7_0/FCLK_CLK0}]] \
  -group [get_clocks -of_objects [get_pins -hier -filter {NAME =~ */sys_clk/clk_out1}]] \
  -group [get_clocks -of_objects [get_pins -hier -filter {NAME =~ */sys_clk/clk_out2}]] \
  -group [get_clocks -include_generated_clocks -of_objects [get_pins -hier -filter {NAME =~ */hdmi_tx_clk/clk_out1}]]
