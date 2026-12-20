## zybo-z7-20_sgpu and zybo-z7-20_hdmi, 148.5 MHz pixel clock (rgb2dvi with kClkRange 1), implementation
## only (PROCESSING_ORDER LATE):
## delay of the reset net of the clock divider BUFR (divide by 5) in rgb2dvi, pLockGained -> PixelClkBuffer/CLR.
## The end of this reset sets the start of the divider. Without a rule the delay changes with the placement,
## and no timing check covers it. Measured on one Zybo Z7-20 with two netlists and only this net changed (slow
## corner of Vivado): no HDMI picture with 0.98 ns and 1.46 ns and with 8.2 to 11.2 ns, good
## picture with 2.1 to 5.0 ns in both. The lower limit is not the same in each build (one is good with 1.36 ns).
## The limits here are inside the good range of both. Other pixel clocks are not measured, so this file is only for 1080p60.
## The rule starts at the pin Q, because a path from the clock pin C is a false path (no clock at CLR). Vivado
## reports this with the critical warnings [Constraints 18-514] and [Constraints 18-515]: they are expected.
## For the SGPU design zybo-z7-20_sgpu_post_route.tcl checks the result.
set_max_delay -from [get_pins -hier -filter {NAME =~ */hdmi_tx_dvi/*pLockGained_reg/Q}] \
  -to [get_pins -hier -filter {NAME =~ */hdmi_tx_dvi/*PixelClkBuffer/CLR}] 5.000
set_min_delay -from [get_pins -hier -filter {NAME =~ */hdmi_tx_dvi/*pLockGained_reg/Q}] \
  -to [get_pins -hier -filter {NAME =~ */hdmi_tx_dvi/*PixelClkBuffer/CLR}] 1.400
