# Hook after the post-route physical optimization of impl_1 (zybo-z7-20_sgpu).
# The SGPU design at 150 MHz ends close to zero slack (about -0.1 to +0.01 ns). If the setup slack is
# still negative, more phys_opt_design passes with other directives are run on the routed design (a few
# minutes each); the bitstream step then writes the improved design. A negative result is reported, the
# build goes on (the timing is then "with reservation").
proc sgpu_wns {} { return [get_property SLACK [get_timing_paths -setup -max_paths 1]] }
proc sgpu_whs {} { return [get_property SLACK [get_timing_paths -hold -max_paths 1]] }

set wns [sgpu_wns]
puts "SGPU post-route hook: WNS $wns ns after post_route_phys_opt_design"
foreach d {AggressiveExplore AlternateFlowWithRetiming AggressiveFanoutOpt AggressiveExplore} {
  if {$wns >= 0} { break }
  set before $wns
  phys_opt_design -directive $d
  set wns [sgpu_wns]
  puts "SGPU post-route hook: phys_opt_design -directive $d: WNS $wns ns, WHS [sgpu_whs] ns"
  # a pass without a gain: the next passes also gave no gain in earlier builds (45 s each)
  if {$wns <= $before} { break }
}
if {$wns < 0} {
  send_msg_id {SGPU 1-1} {CRITICAL WARNING} "SGPU post-route hook: setup not met, WNS $wns ns (bitstream with reservation)"
}
report_timing_summary -max_paths 10 -file sgpu_post_route_hook_timing.rpt

# 1080p60 (kClkRange 1): the reset path of the clock divider in rgb2dvi must have a delay in the range of
# constraints/zybo-z7-20_rgb2dvi_late.xdc. Outside of the good range the HDMI picture is black with
# a correct CRC, so the build stops here. The value is for the complete path from the register to the divider:
# Vivado can put a LUT into it for the minimum delay. The other formats have no rule (not measured).
set mmcm [get_cells -hier -filter {NAME =~ */hdmi_tx_dvi/*DVI_ClkGenerator}]
if {[get_property CLKOUT0_DIVIDE_F $mmcm] == 1} {
  set q   [get_pins -hier -filter {NAME =~ */hdmi_tx_dvi/*pLockGained_reg/Q}]
  set clr [get_pins -hier -filter {NAME =~ */hdmi_tx_dvi/*PixelClkBuffer/CLR}]
  set pmin [get_timing_paths -quiet -delay_type min -from $q -to $clr]
  set pmax [get_timing_paths -quiet -delay_type max -from $q -to $clr]
  if {[llength $pmin] != 1 || [llength $pmax] != 1 || [get_property SLACK $pmin] eq "" || [get_property SLACK $pmax] eq ""} {
    error "SGPU post-route hook: no delay rule on the reset path of the rgb2dvi clock divider"
  }
  set fast [get_property DATAPATH_DELAY $pmin]
  set slow [get_property DATAPATH_DELAY $pmax]
  puts "SGPU post-route hook: reset path of the rgb2dvi clock divider $fast ns (fast) to $slow ns (slow)"
  if {$fast < 1.3 || $slow > 5.1} {
    error "SGPU post-route hook: reset path of the rgb2dvi clock divider $fast to $slow ns, allowed 1.3 to 5.1 ns"
  }
}
