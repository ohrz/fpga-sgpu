# Board-neutral HDMI video pipelines for Vivado block designs (up to 1920x1200, RGB 8 bit
# per component, 1 pixel per clock).  A board design sources this file and connects the
# pipelines to its PHY (firmware/targets/<board>/hdl: parallel RGB to an HDMI chip, TMDS
# serializer, ...), its clocks, AXI interconnects and interrupts.
#
#   hdmi_video_tx <name>   frame buffer read -> AXI4-Stream -> video out + timing generator
#   hdmi_video_rx <name>   video in -> AXI4-Stream -> frame buffer write
#
# Linux: tx = Xilinx DRM "xlnx,pl-disp" (dma0 = frame buffer read, xlnx,bridge = VTC) with
# the board's HDMI encoder as the next bridge (console through DRM fbdev emulation);
# rx = V4L2 "xlnx,video" (dma = frame buffer write) behind the board's HDMI receiver subdev.
# The xilinx_frmbuf driver needs a reset GPIO per frame buffer (reset-gpios): each pipeline
# has its own 1-bit AXI GPIO, ANDed with the video reset.
#
# Clocks of each pipeline (hierarchy pins):
#   s_axi_aclk / s_axi_aresetn   AXI-Lite control (frame buffer GPIO, VTC registers)
#   video_aclk / video_aresetn   frame buffer, AXI4-Stream and AXI-MM side; >= pixel clock
#                                (the frame buffer control port runs on this clock too)
#   pix_clk                      pixel clock (148.5 MHz for 1080p60, 154 MHz for 1920x1200
#                                with reduced blanking), tx: from an MMCM, rx: from the
#                                HDMI receiver

namespace eval hdmi_video {
  # frame buffer memory formats (Linux DRM/V4L2 fourcc in brackets)
  variable fb_formats {HAS_RGBX8 1 HAS_BGRX8 1 HAS_RGB8 1 HAS_BGR8 1}
}

proc hdmi_video::frmbuf_common {cell} {
  variable fb_formats
  set cfg [list CONFIG.MAX_COLS {1920} CONFIG.MAX_ROWS {1200} CONFIG.SAMPLES_PER_CLOCK {1} \
             CONFIG.MAX_DATA_WIDTH {8} CONFIG.AXIMM_DATA_WIDTH {64} CONFIG.AXIMM_ADDR_WIDTH {32} \
             CONFIG.HAS_INTERLACED {0}]
  foreach {k v} $fb_formats { lappend cfg CONFIG.$k $v }
  set_property -dict $cfg $cell
}

# Reset of a frame buffer: video_aresetn or a 1-bit GPIO output (Linux reset-gpios, active low, held in reset
# until the driver probes). The GPIO is on s_axi_aclk. proc_sys_reset makes the reset synchronous to video_aclk.
proc hdmi_video::frmbuf_reset {prefix} {
  set gpio [create_bd_cell -type ip -vlnv xilinx.com:ip:axi_gpio:2.0 ${prefix}_rst_gpio]
  set_property -dict [list CONFIG.C_GPIO_WIDTH {1} CONFIG.C_ALL_OUTPUTS {1} CONFIG.C_DOUT_DEFAULT {0x00000000}] $gpio
  set rst [create_bd_cell -type ip -vlnv xilinx.com:ip:proc_sys_reset:5.0 ${prefix}_rst]
  set_property CONFIG.C_AUX_RESET_HIGH {0} $rst
  connect_bd_net [get_bd_pins video_aclk] [get_bd_pins ${prefix}_rst/slowest_sync_clk]
  connect_bd_net [get_bd_pins video_aresetn] [get_bd_pins ${prefix}_rst/ext_reset_in]
  connect_bd_net [get_bd_pins ${prefix}_rst_gpio/gpio_io_o] [get_bd_pins ${prefix}_rst/aux_reset_in]
  connect_bd_net [get_bd_pins s_axi_aclk] [get_bd_pins ${prefix}_rst_gpio/s_axi_aclk]
  connect_bd_net [get_bd_pins s_axi_aresetn] [get_bd_pins ${prefix}_rst_gpio/s_axi_aresetn]
}

# HDMI output pipeline.  Hierarchy interfaces: S_AXI_FB (frame buffer read control),
# S_AXI_FB_GPIO (its reset GPIO), S_AXI_VTC (timing generator), M_AXI_MM (frame reads).
# Pins: vid_data[23:0] (AXI4-Stream video RGB order 23:16 R, 15:8 B, 7:0 G), vid_hsync,
# vid_vsync, vid_active (DE), all on pix_clk; irq_fb, irq_vtc.
proc hdmi_video_tx {name} {
  set parent [current_bd_instance .]
  set hier [create_bd_cell -type hier $name]
  current_bd_instance $hier

  create_bd_intf_pin -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 S_AXI_FB
  create_bd_intf_pin -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 S_AXI_FB_GPIO
  create_bd_intf_pin -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 S_AXI_VTC
  create_bd_intf_pin -mode Master -vlnv xilinx.com:interface:aximm_rtl:1.0 M_AXI_MM
  foreach {p d} {s_axi_aclk I s_axi_aresetn I video_aclk I video_aresetn I pix_clk I
                 vid_hsync O vid_vsync O vid_active O irq_fb O irq_vtc O} {
    create_bd_pin -dir $d $p
  }
  create_bd_pin -dir O -from 23 -to 0 vid_data

  set fb [create_bd_cell -type ip -vlnv xilinx.com:ip:v_frmbuf_rd:3.0 frmbuf_rd]
  hdmi_video::frmbuf_common $fb
  hdmi_video::frmbuf_reset frmbuf_rd

  set vtc [create_bd_cell -type ip -vlnv xilinx.com:ip:v_tc:6.2 vtc]
  set_property -dict [list CONFIG.enable_detection {false} CONFIG.VIDEO_MODE {1080p} CONFIG.VID_PPC {1} \
                        CONFIG.max_clocks_per_line {4096} CONFIG.max_lines_per_frame {4096}] $vtc

  set vo [create_bd_cell -type ip -vlnv xilinx.com:ip:v_axi4s_vid_out:4.0 vid_out]
  set_property -dict [list CONFIG.C_HAS_ASYNC_CLK {1} CONFIG.C_VTG_MASTER_SLAVE {1} CONFIG.C_ADDR_WIDTH {12} \
                        CONFIG.C_PIXELS_PER_CLOCK {1} CONFIG.C_S_AXIS_VIDEO_DATA_WIDTH {8} \
                        CONFIG.C_NATIVE_COMPONENT_WIDTH {8}] $vo

  connect_bd_intf_net [get_bd_intf_pins S_AXI_FB] [get_bd_intf_pins frmbuf_rd/s_axi_CTRL]
  connect_bd_intf_net [get_bd_intf_pins S_AXI_FB_GPIO] [get_bd_intf_pins frmbuf_rd_rst_gpio/S_AXI]
  connect_bd_intf_net [get_bd_intf_pins S_AXI_VTC] [get_bd_intf_pins vtc/ctrl]
  connect_bd_intf_net [get_bd_intf_pins M_AXI_MM] [get_bd_intf_pins frmbuf_rd/m_axi_mm_video]
  connect_bd_intf_net [get_bd_intf_pins frmbuf_rd/m_axis_video] [get_bd_intf_pins vid_out/video_in]
  connect_bd_intf_net [get_bd_intf_pins vtc/vtiming_out] [get_bd_intf_pins vid_out/vtiming_in]

  connect_bd_net [get_bd_pins video_aclk] [get_bd_pins frmbuf_rd/ap_clk] [get_bd_pins vid_out/aclk]
  connect_bd_net [get_bd_pins frmbuf_rd_rst/peripheral_aresetn] [get_bd_pins frmbuf_rd/ap_rst_n]
  connect_bd_net [get_bd_pins video_aresetn] [get_bd_pins vid_out/aresetn]
  connect_bd_net [get_bd_pins s_axi_aclk] [get_bd_pins vtc/s_axi_aclk]
  connect_bd_net [get_bd_pins s_axi_aresetn] [get_bd_pins vtc/s_axi_aresetn]
  connect_bd_net [get_bd_pins pix_clk] [get_bd_pins vtc/clk] [get_bd_pins vid_out/vid_io_out_clk]
  connect_bd_net [get_bd_pins vid_out/vtg_ce] [get_bd_pins vtc/gen_clken]
  connect_bd_net [get_bd_pins vid_out/vid_data] [get_bd_pins vid_data]
  connect_bd_net [get_bd_pins vid_out/vid_hsync] [get_bd_pins vid_hsync]
  connect_bd_net [get_bd_pins vid_out/vid_vsync] [get_bd_pins vid_vsync]
  connect_bd_net [get_bd_pins vid_out/vid_active_video] [get_bd_pins vid_active]
  connect_bd_net [get_bd_pins frmbuf_rd/interrupt] [get_bd_pins irq_fb]
  connect_bd_net [get_bd_pins vtc/irq] [get_bd_pins irq_vtc]

  current_bd_instance $parent
  return $hier
}

# HDMI input pipeline.  Hierarchy interfaces: S_AXI_FB (frame buffer write control),
# S_AXI_FB_GPIO (its reset GPIO), M_AXI_MM (frame writes).  Pins from the board PHY on
# pix_clk: vid_data[23:0] (AXI4-Stream video RGB order), vid_hsync, vid_vsync, vid_active,
# vid_hblank, vid_vblank; irq_fb.
proc hdmi_video_rx {name} {
  set parent [current_bd_instance .]
  set hier [create_bd_cell -type hier $name]
  current_bd_instance $hier

  create_bd_intf_pin -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 S_AXI_FB
  create_bd_intf_pin -mode Slave -vlnv xilinx.com:interface:aximm_rtl:1.0 S_AXI_FB_GPIO
  create_bd_intf_pin -mode Master -vlnv xilinx.com:interface:aximm_rtl:1.0 M_AXI_MM
  foreach {p d} {s_axi_aclk I s_axi_aresetn I video_aclk I video_aresetn I pix_clk I
                 vid_hsync I vid_vsync I vid_active I vid_hblank I vid_vblank I irq_fb O} {
    create_bd_pin -dir $d $p
  }
  create_bd_pin -dir I -from 23 -to 0 vid_data

  set vi [create_bd_cell -type ip -vlnv xilinx.com:ip:v_vid_in_axi4s:5.0 vid_in]
  set_property -dict [list CONFIG.C_HAS_ASYNC_CLK {1} CONFIG.C_ADDR_WIDTH {12} CONFIG.C_PIXELS_PER_CLOCK {1} \
                        CONFIG.C_M_AXIS_VIDEO_DATA_WIDTH {8} CONFIG.C_NATIVE_COMPONENT_WIDTH {8}] $vi

  set fb [create_bd_cell -type ip -vlnv xilinx.com:ip:v_frmbuf_wr:3.0 frmbuf_wr]
  hdmi_video::frmbuf_common $fb
  hdmi_video::frmbuf_reset frmbuf_wr

  set one [create_bd_cell -type ip -vlnv xilinx.com:ip:xlconstant:1.1 vid_in_const]
  set_property -dict [list CONFIG.CONST_WIDTH {1} CONFIG.CONST_VAL {1}] $one

  connect_bd_intf_net [get_bd_intf_pins S_AXI_FB] [get_bd_intf_pins frmbuf_wr/s_axi_CTRL]
  connect_bd_intf_net [get_bd_intf_pins S_AXI_FB_GPIO] [get_bd_intf_pins frmbuf_wr_rst_gpio/S_AXI]
  connect_bd_intf_net [get_bd_intf_pins M_AXI_MM] [get_bd_intf_pins frmbuf_wr/m_axi_mm_video]
  connect_bd_intf_net [get_bd_intf_pins vid_in/video_out] [get_bd_intf_pins frmbuf_wr/s_axis_video]

  connect_bd_net [get_bd_pins video_aclk] [get_bd_pins frmbuf_wr/ap_clk] [get_bd_pins vid_in/aclk]
  connect_bd_net [get_bd_pins frmbuf_wr_rst/peripheral_aresetn] [get_bd_pins frmbuf_wr/ap_rst_n]
  connect_bd_net [get_bd_pins video_aresetn] [get_bd_pins vid_in/aresetn]
  connect_bd_net [get_bd_pins pix_clk] [get_bd_pins vid_in/vid_io_in_clk]
  connect_bd_net [get_bd_pins vid_in_const/dout] [get_bd_pins vid_in/vid_io_in_ce] [get_bd_pins vid_in/aclken] [get_bd_pins vid_in/axis_enable]
  foreach {src dst} {vid_data vid_data vid_hsync vid_hsync vid_vsync vid_vsync vid_active vid_active_video
                     vid_hblank vid_hblank vid_vblank vid_vblank} {
    connect_bd_net [get_bd_pins $src] [get_bd_pins vid_in/$dst]
  }
  connect_bd_net [get_bd_pins frmbuf_wr/interrupt] [get_bd_pins irq_fb]

  current_bd_instance $parent
  return $hier
}
