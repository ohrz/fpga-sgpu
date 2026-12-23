-------------------------------------------------------------------------------
-- Title      : Zybo Z7-20 SGPU video path: source select and sgpu_core
-------------------------------------------------------------------------------
-- File       : zybo_sgpu_video.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'93 (block-design module reference top)
-------------------------------------------------------------------------------
-- Description:
--   Board part of the SGPU design zybo-z7-20_sgpu (firmware/common/sgpu,
--   doc/ARCHITECTURE.md section 3.1).
--
--   Source select (automatic):
--     - HDMI input (dvi2rgb, rx_*, G_HDMI_IN): if rx_locked was 1 for 2^20
--       clocks of local_clk (14 ms at 74.25 MHz, 7 ms at 148.5 MHz).
--     - else the Linux DRM display (frame buffer read and VTC, drm_*) on
--       local_clk. Mode Pattern of the SGPU replaces it with the internal
--       pattern.
--   A BUFGCTRL selects the pixel clock: I0 = local_clk, I1 = rx_clk. The
--   switch is asynchronous (IGNORE0 = IGNORE1 = 1), because the input clock can stop. The switch can
--   make a short pulse. For this reason, the pixel side of the SGPU and
--   rgb2dvi (out_rst_n) get a reset after each switch and while local_locked
--   is 0 with the local source: asynchronous set, release after 64 clocks of
--   the selected clock.
--
--   Colors: dvi2rgb and rgb2dvi use 23:16 red, 15:8 blue, 7:0 green (AXI4-
--   Stream video order). sgpu_core uses 23:16 red, 15:8 green, 7:0 blue.
--
--   The SGPU registers (AXI4-Lite, 4 KiB), the AXI4 read master of the list
--   fetcher (m_axi, 64 bits, read only, to HP2) and the interrupt irq (level,
--   IRQ_STATUS and IRQ_ENABLE of the SGPU) are on core_clk (the 150 MHz video
--   clock of the design).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library unisim;
use unisim.vcomponents.all;

entity zybo_sgpu_video is
  generic (
    -- The defaults below are 1280x720p60 (74.25 MHz pixel clock).  zybo-z7-20_sgpu.tcl sets the
    -- generics of the build.  1080p60 (148.5 MHz)
    -- gives 1920, 88, 44, 148, 1080, 4, 5, 36.  The options of the build are in sgpu_config.tcl
    -- (doc/OPTIONS.md).  The internal timing of the
    -- SGPU (pattern source) and the limits of the line buffers, the triangle setup and the sort
    -- use these values.
    G_FILL_W    : positive := 4;      -- pixels of a fill word (8: twice the fill rate, 1080p60)
    G_MAX_ACTIVE : positive := 512;   -- objects on one line (line walker)
    G_HW_INDEX   : boolean  := false;  -- indexed entries ITRI (expander in the list sort, CAPS bit 6)
    G_HW_XFORM   : boolean  := false;  -- transform and light unit (needs G_HW_INDEX, CAPS bit 7, CAPS2)
    G_HUD        : boolean := false;
    G_Z_FORWARD  : boolean := false;
    G_XF_PROFILE : boolean := false;
    G_Z_PACKED    : boolean := false;
    G_XF_SHARE_MUL : boolean := false;
    G_PLANE_POOL  : natural := 0;
    G_GOURAUD_POOL : natural := 0;
    G_RECIP_PLANES : boolean := false;
    G_SETUP_FAST   : boolean := false;  -- variable steps of the setup edge dividers
    G_BLEND_FULL   : boolean := false;
    G_XF_VALPHA    : boolean := false;
    G_XF_VPIPE     : boolean := false;
    G_XF_LPIPE     : boolean := false;  -- light unit on two vertices (needs G_XF_VPIPE)
    G_XF_DPIPE     : boolean := false;  -- V-pass of a descriptor overlaps the F-pass of the one before
    G_XF_ALPHA_TEST : boolean := false;
    G_XF_CLIP       : boolean := false;
    G_XF_LIGHT_SPEC : boolean := false;
    G_XF_LIGHT_FULL : boolean := false;
    G_Z_FORWARD_2  : boolean := false;
    G_ZFUNC        : boolean := false;
    G_SPLIT_COLOR  : boolean := false;
    G_FOUR_LINES   : boolean := false;
    G_COLOR_HOLD   : boolean := false;  -- hold register of a color write (needs G_SPLIT_COLOR)
    G_XF_LFAST     : boolean := false;  -- shorter schedule of the vertex light (needs G_XF_LPIPE)
    G_XF_LTAIL     : boolean := false;  -- the end stage of the vertex light overlaps the next vertex (needs G_XF_LPIPE)
    G_XF_COPY      : boolean := false;  -- copy descriptors of the transform unit (CAPS3 bit 27)
    G_XF_LQUEUE    : boolean := false;  -- up to 4 vertices in the vertex light unit (needs G_XF_LFAST, G_XF_LTAIL)
    G_XF_LAHEAD    : boolean := false;  -- the dot products of the next vertex overlap (needs G_XF_LQUEUE)
    G_XF_FCHASE    : boolean := false;  -- the F-pass follows the V-pass of its descriptor (needs G_XF_DPIPE)
    G_XF_TWO_SIDE : boolean := false;  -- M7 two-sided vertex light of the transform and light unit
    -- raster options 
    G_COLOR_MASK   : boolean  := false;  -- B3 partial glColorMask
    G_LOGIC_OP     : boolean  := false;  -- B4 glLogicOp
    G_SCISSOR      : boolean  := false;  -- C3 horizontal scissor in the walker
    G_STENCIL      : boolean  := false;  -- D1 stencil line
    G_STENCIL_BITS : positive := 1;      -- D1 stencil bits (1 to 8)
    G_TEXTURE      : boolean  := false;  -- D3 one-bit glyph texture (needs G_BLEND_FULL)
    G_TEX_A4       : boolean  := false;  -- D3 4-bit coverage (needs G_TEXTURE)
    G_PATTERN      : boolean  := false;  -- D2 procedural screen patterns
    G_XF_RASTER    : boolean  := false;  -- raster fields of the transform unit (needs a raster option)
    G_XF_FOG       : boolean  := false;  -- C1 GL_LINEAR fog in the transform unit (needs G_XF_LIGHT_SPEC)
    G_XF_FOG_EXP   : boolean  := false;  -- C1 GL_EXP and GL_EXP2 fog by a table (needs G_XF_FOG)
    G_POLY_OFFSET  : boolean  := false;  -- B2 polygon offset of the triangle setup (and of the transform unit)
    G_LINE_SKIP    : boolean  := false;  -- jump of the list fetcher when the active list is full (WALK_LIMIT bit 16)
    G_XF_PORT      : boolean  := false;  -- transform unit with its own AXI master m_xf_axi 
    G_XF_SHARE     : boolean  := false;  -- with G_XF_PORT: the list fetcher reads through m_xf_axi too, m_axi is not used
    G_XF_B_OPEN    : natural  := 1;      -- with G_XF_SHARE: open read bursts of the transform unit at the shared port
    G_XF_B_DYN     : boolean  := false;  -- with G_XF_B_OPEN > 1: only one open burst while the FIFO of the list fetcher is low
    G_XF_WMERGE    : boolean  := false;  -- write bursts of the transform unit of up to 64 bytes in place of 16 bytes
    G_LANE_HAZ     : boolean  := false;  -- fill unit: a word waits for an older word only if both write a common pixel
    G_FAST_CLEAR   : boolean  := false;  -- the clear of a complete line takes one clock of the fill unit
    G_LATE_LIMIT   : boolean  := false;  -- fewer active objects while the line walker is late (register WALK_LIMIT, needs G_FOUR_LINES)
    G_PACK_TRI     : boolean  := false;  -- packed triangles in the sorted list (needs G_HW_INDEX and G_HW_SETUP)
    G_PACK_FLAT    : boolean  := false;  -- shorter packed triangles for flat color with Z (needs G_PACK_TRI)
    G_WRITE_BACK   : boolean  := false;  -- complete pictures at overload (m_scan_axi, s_scan_axi; ARCHITECTURE.md section 23)
    G_SETUP_STREAM : natural  := 0;      -- streaming triangle setup: number of plane dividers (0: off)
    G_HDMI_IN     : boolean := true;   -- HDMI input as source (false: local clock only, rx_* unused)
    G_MAX_WIDTH : positive := 1280;
    G_H_ACTIVE  : positive := 1280;
    G_H_FP      : positive := 110;
    G_H_SYNC    : positive := 40;
    G_H_BP      : positive := 220;
    G_V_ACTIVE  : positive := 720;
    G_V_FP      : positive := 5;
    G_V_SYNC    : positive := 5;
    G_V_BP      : positive := 20);
  port (
    core_clk      : in  std_logic;
    core_rstn     : in  std_logic;
    s_axi_awaddr  : in  std_logic_vector(11 downto 0);
    s_axi_awprot  : in  std_logic_vector(2 downto 0);
    s_axi_awvalid : in  std_logic;
    s_axi_awready : out std_logic;
    s_axi_wdata   : in  std_logic_vector(31 downto 0);
    s_axi_wstrb   : in  std_logic_vector(3 downto 0);
    s_axi_wvalid  : in  std_logic;
    s_axi_wready  : out std_logic;
    s_axi_bresp   : out std_logic_vector(1 downto 0);
    s_axi_bvalid  : out std_logic;
    s_axi_bready  : in  std_logic;
    s_axi_araddr  : in  std_logic_vector(11 downto 0);
    s_axi_arprot  : in  std_logic_vector(2 downto 0);
    s_axi_arvalid : in  std_logic;
    s_axi_arready : out std_logic;
    s_axi_rdata   : out std_logic_vector(31 downto 0);
    s_axi_rresp   : out std_logic_vector(1 downto 0);
    s_axi_rvalid  : out std_logic;
    s_axi_rready  : in  std_logic;
    -- list fetcher (AXI4 read master) and interrupt
    m_axi_araddr  : out std_logic_vector(31 downto 0);
    m_axi_arlen   : out std_logic_vector(3 downto 0);
    m_axi_arsize  : out std_logic_vector(2 downto 0);
    m_axi_arburst : out std_logic_vector(1 downto 0);
    m_axi_arcache : out std_logic_vector(3 downto 0);
    m_axi_arprot  : out std_logic_vector(2 downto 0);
    m_axi_arvalid : out std_logic;
    m_axi_arready : in  std_logic := '0';   -- the defaults: the port is not connected with G_XF_SHARE
    m_axi_rdata   : in  std_logic_vector(63 downto 0) := (others => '0');
    m_axi_rresp   : in  std_logic_vector(1 downto 0) := (others => '0');
    m_axi_rlast   : in  std_logic := '0';
    m_axi_rvalid  : in  std_logic := '0';
    m_axi_rready  : out std_logic;
    -- AXI4 master of the hardware list sort (sgpu_core G_HW_SORT, F6): read and write, 64 bit, to HP2
    m_sort_axi_araddr  : out std_logic_vector(31 downto 0);
    m_sort_axi_arlen   : out std_logic_vector(3 downto 0);
    m_sort_axi_arsize  : out std_logic_vector(2 downto 0);
    m_sort_axi_arburst : out std_logic_vector(1 downto 0);
    m_sort_axi_arcache : out std_logic_vector(3 downto 0);
    m_sort_axi_arprot  : out std_logic_vector(2 downto 0);
    m_sort_axi_arvalid : out std_logic;
    m_sort_axi_arready : in  std_logic;
    m_sort_axi_rdata   : in  std_logic_vector(63 downto 0);
    m_sort_axi_rresp   : in  std_logic_vector(1 downto 0);
    m_sort_axi_rlast   : in  std_logic;
    m_sort_axi_rvalid  : in  std_logic;
    m_sort_axi_rready  : out std_logic;
    m_sort_axi_awaddr  : out std_logic_vector(31 downto 0);
    m_sort_axi_awlen   : out std_logic_vector(3 downto 0);
    m_sort_axi_awsize  : out std_logic_vector(2 downto 0);
    m_sort_axi_awburst : out std_logic_vector(1 downto 0);
    m_sort_axi_awcache : out std_logic_vector(3 downto 0);
    m_sort_axi_awprot  : out std_logic_vector(2 downto 0);
    m_sort_axi_awvalid : out std_logic;
    m_sort_axi_awready : in  std_logic;
    m_sort_axi_wdata   : out std_logic_vector(63 downto 0);
    m_sort_axi_wstrb   : out std_logic_vector(7 downto 0);
    m_sort_axi_wlast   : out std_logic;
    m_sort_axi_wvalid  : out std_logic;
    m_sort_axi_wready  : in  std_logic;
    m_sort_axi_bresp   : in  std_logic_vector(1 downto 0);
    m_sort_axi_bvalid  : in  std_logic;
    m_sort_axi_bready  : out std_logic;
    -- AXI master of the transform unit (G_XF_PORT; else no transaction)
    m_xf_axi_araddr  : out std_logic_vector(31 downto 0);
    m_xf_axi_arlen   : out std_logic_vector(3 downto 0);
    m_xf_axi_arsize  : out std_logic_vector(2 downto 0);
    m_xf_axi_arburst : out std_logic_vector(1 downto 0);
    m_xf_axi_arcache : out std_logic_vector(3 downto 0);
    m_xf_axi_arprot  : out std_logic_vector(2 downto 0);
    m_xf_axi_arvalid : out std_logic;
    m_xf_axi_arready : in  std_logic := '0';
    m_xf_axi_rdata   : in  std_logic_vector(63 downto 0) := (others => '0');
    m_xf_axi_rresp   : in  std_logic_vector(1 downto 0) := (others => '0');
    m_xf_axi_rlast   : in  std_logic := '0';
    m_xf_axi_rvalid  : in  std_logic := '0';
    m_xf_axi_rready  : out std_logic;
    m_xf_axi_awaddr  : out std_logic_vector(31 downto 0);
    m_xf_axi_awlen   : out std_logic_vector(3 downto 0);
    m_xf_axi_awsize  : out std_logic_vector(2 downto 0);
    m_xf_axi_awburst : out std_logic_vector(1 downto 0);
    m_xf_axi_awcache : out std_logic_vector(3 downto 0);
    m_xf_axi_awprot  : out std_logic_vector(2 downto 0);
    m_xf_axi_awvalid : out std_logic;
    m_xf_axi_awready : in  std_logic := '0';
    m_xf_axi_wdata   : out std_logic_vector(63 downto 0);
    m_xf_axi_wstrb   : out std_logic_vector(7 downto 0);
    m_xf_axi_wlast   : out std_logic;
    m_xf_axi_wvalid  : out std_logic;
    m_xf_axi_wready  : in  std_logic := '0';
    m_xf_axi_bresp   : in  std_logic_vector(1 downto 0) := (others => '0');
    m_xf_axi_bvalid  : in  std_logic := '0';
    m_xf_axi_bready  : out std_logic;
    -- write-back (G_WRITE_BACK): the frame buffer reader reads through s_scan_axi to m_scan_axi (the core
    -- changes the read address), the write channels of m_scan_axi write the pictures
    s_scan_axi_araddr  : in  std_logic_vector(31 downto 0) := (others => '0');
    s_scan_axi_arlen   : in  std_logic_vector(3 downto 0) := (others => '0');
    s_scan_axi_arsize  : in  std_logic_vector(2 downto 0) := (others => '0');
    s_scan_axi_arburst : in  std_logic_vector(1 downto 0) := (others => '0');
    s_scan_axi_arcache : in  std_logic_vector(3 downto 0) := (others => '0');
    s_scan_axi_arprot  : in  std_logic_vector(2 downto 0) := (others => '0');
    s_scan_axi_arvalid : in  std_logic := '0';
    s_scan_axi_arready : out std_logic;
    s_scan_axi_rdata   : out std_logic_vector(63 downto 0);
    s_scan_axi_rresp   : out std_logic_vector(1 downto 0);
    s_scan_axi_rlast   : out std_logic;
    s_scan_axi_rvalid  : out std_logic;
    s_scan_axi_rready  : in  std_logic := '0';
    m_scan_axi_araddr  : out std_logic_vector(31 downto 0);
    m_scan_axi_arlen   : out std_logic_vector(3 downto 0);
    m_scan_axi_arsize  : out std_logic_vector(2 downto 0);
    m_scan_axi_arburst : out std_logic_vector(1 downto 0);
    m_scan_axi_arcache : out std_logic_vector(3 downto 0);
    m_scan_axi_arprot  : out std_logic_vector(2 downto 0);
    m_scan_axi_arvalid : out std_logic;
    m_scan_axi_arready : in  std_logic := '0';
    m_scan_axi_rdata   : in  std_logic_vector(63 downto 0) := (others => '0');
    m_scan_axi_rresp   : in  std_logic_vector(1 downto 0) := (others => '0');
    m_scan_axi_rlast   : in  std_logic := '0';
    m_scan_axi_rvalid  : in  std_logic := '0';
    m_scan_axi_rready  : out std_logic;
    m_scan_axi_awaddr  : out std_logic_vector(31 downto 0);
    m_scan_axi_awlen   : out std_logic_vector(3 downto 0);
    m_scan_axi_awsize  : out std_logic_vector(2 downto 0);
    m_scan_axi_awburst : out std_logic_vector(1 downto 0);
    m_scan_axi_awcache : out std_logic_vector(3 downto 0);
    m_scan_axi_awprot  : out std_logic_vector(2 downto 0);
    m_scan_axi_awvalid : out std_logic;
    m_scan_axi_wdata   : out std_logic_vector(63 downto 0);
    m_scan_axi_wstrb   : out std_logic_vector(7 downto 0);
    m_scan_axi_wlast   : out std_logic;
    m_scan_axi_wvalid  : out std_logic;
    m_scan_axi_awready : in  std_logic := '0';
    m_scan_axi_wready  : in  std_logic := '0';
    m_scan_axi_bvalid  : in  std_logic := '0';
    m_scan_axi_bresp   : in  std_logic_vector(1 downto 0) := (others => '0');
    m_scan_axi_bready  : out std_logic;
    irq           : out std_logic;
    -- local pixel clock (clocking wizard of the output) and the DRM display
    local_clk     : in  std_logic;
    local_locked  : in  std_logic;
    drm_data      : in  std_logic_vector(23 downto 0);
    drm_active    : in  std_logic;
    drm_hsync     : in  std_logic;
    drm_vsync     : in  std_logic;
    -- HDMI input (zybo_hdmi_rx_phy)
    rx_clk        : in  std_logic;
    rx_locked     : in  std_logic;
    rx_data       : in  std_logic_vector(23 downto 0);
    rx_active     : in  std_logic;
    rx_hsync      : in  std_logic;
    rx_vsync      : in  std_logic;
    -- to rgb2dvi
    pix_clk       : out std_logic;
    out_rst_n     : out std_logic;
    out_data      : out std_logic_vector(23 downto 0);
    out_active    : out std_logic;
    out_hsync     : out std_logic;
    out_vsync     : out std_logic;
    src_rx        : out std_logic);     -- 1: the HDMI input is the source
end entity zybo_sgpu_video;

architecture rtl of zybo_sgpu_video is

  attribute X_INTERFACE_INFO      : string;
  attribute X_INTERFACE_PARAMETER : string;
  attribute X_INTERFACE_INFO of core_clk : signal is "xilinx.com:signal:clock:1.0 core_clk CLK";
  attribute X_INTERFACE_PARAMETER of core_clk : signal is "ASSOCIATED_BUSIF s_axi:m_axi:m_sort_axi:m_xf_axi:s_scan_axi:m_scan_axi, ASSOCIATED_RESET core_rstn";
  attribute X_INTERFACE_INFO of core_rstn : signal is "xilinx.com:signal:reset:1.0 core_rstn RST";
  attribute X_INTERFACE_PARAMETER of core_rstn : signal is "POLARITY ACTIVE_LOW";
  attribute X_INTERFACE_INFO of pix_clk : signal is "xilinx.com:signal:clock:1.0 pix_clk CLK";
  attribute X_INTERFACE_INFO of irq : signal is "xilinx.com:signal:interrupt:1.0 irq INTERRUPT";
  attribute X_INTERFACE_PARAMETER of irq : signal is "SENSITIVITY LEVEL_HIGH";
  attribute X_INTERFACE_INFO of m_axi_araddr  : signal is "xilinx.com:interface:aximm:1.0 m_axi ARADDR";
  attribute X_INTERFACE_PARAMETER of m_axi_araddr : signal is
    "XIL_INTERFACENAME m_axi, PROTOCOL AXI3, READ_WRITE_MODE READ_ONLY, DATA_WIDTH 64, ADDR_WIDTH 32, " &
    "ID_WIDTH 0, MAX_BURST_LENGTH 16, NUM_READ_OUTSTANDING 4, NUM_WRITE_OUTSTANDING 0";
  attribute X_INTERFACE_INFO of m_axi_arlen   : signal is "xilinx.com:interface:aximm:1.0 m_axi ARLEN";
  attribute X_INTERFACE_INFO of m_axi_arsize  : signal is "xilinx.com:interface:aximm:1.0 m_axi ARSIZE";
  attribute X_INTERFACE_INFO of m_axi_arburst : signal is "xilinx.com:interface:aximm:1.0 m_axi ARBURST";
  attribute X_INTERFACE_INFO of m_axi_arcache : signal is "xilinx.com:interface:aximm:1.0 m_axi ARCACHE";
  attribute X_INTERFACE_INFO of m_axi_arprot  : signal is "xilinx.com:interface:aximm:1.0 m_axi ARPROT";
  attribute X_INTERFACE_INFO of m_axi_arvalid : signal is "xilinx.com:interface:aximm:1.0 m_axi ARVALID";
  attribute X_INTERFACE_INFO of m_axi_arready : signal is "xilinx.com:interface:aximm:1.0 m_axi ARREADY";
  attribute X_INTERFACE_INFO of m_axi_rdata   : signal is "xilinx.com:interface:aximm:1.0 m_axi RDATA";
  attribute X_INTERFACE_INFO of m_axi_rresp   : signal is "xilinx.com:interface:aximm:1.0 m_axi RRESP";
  attribute X_INTERFACE_INFO of m_axi_rlast   : signal is "xilinx.com:interface:aximm:1.0 m_axi RLAST";
  attribute X_INTERFACE_INFO of m_axi_rvalid  : signal is "xilinx.com:interface:aximm:1.0 m_axi RVALID";
  attribute X_INTERFACE_INFO of m_axi_rready  : signal is "xilinx.com:interface:aximm:1.0 m_axi RREADY";
  attribute X_INTERFACE_INFO of m_sort_axi_araddr  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARADDR";
  attribute X_INTERFACE_INFO of m_sort_axi_arlen   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARLEN";
  attribute X_INTERFACE_INFO of m_sort_axi_arsize  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARSIZE";
  attribute X_INTERFACE_INFO of m_sort_axi_arburst : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARBURST";
  attribute X_INTERFACE_INFO of m_sort_axi_arcache : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARCACHE";
  attribute X_INTERFACE_INFO of m_sort_axi_arprot  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARPROT";
  attribute X_INTERFACE_INFO of m_sort_axi_arvalid : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARVALID";
  attribute X_INTERFACE_INFO of m_sort_axi_arready : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi ARREADY";
  attribute X_INTERFACE_INFO of m_sort_axi_rdata   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi RDATA";
  attribute X_INTERFACE_INFO of m_sort_axi_rresp   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi RRESP";
  attribute X_INTERFACE_INFO of m_sort_axi_rlast   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi RLAST";
  attribute X_INTERFACE_INFO of m_sort_axi_rvalid  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi RVALID";
  attribute X_INTERFACE_INFO of m_sort_axi_rready  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi RREADY";
  attribute X_INTERFACE_INFO of m_sort_axi_awaddr  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWADDR";
  attribute X_INTERFACE_INFO of m_sort_axi_awlen   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWLEN";
  attribute X_INTERFACE_INFO of m_sort_axi_awsize  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWSIZE";
  attribute X_INTERFACE_INFO of m_sort_axi_awburst : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWBURST";
  attribute X_INTERFACE_INFO of m_sort_axi_awcache : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWCACHE";
  attribute X_INTERFACE_INFO of m_sort_axi_awprot  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWPROT";
  attribute X_INTERFACE_INFO of m_sort_axi_awvalid : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWVALID";
  attribute X_INTERFACE_INFO of m_sort_axi_awready : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi AWREADY";
  attribute X_INTERFACE_INFO of m_sort_axi_wdata   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi WDATA";
  attribute X_INTERFACE_INFO of m_sort_axi_wstrb   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi WSTRB";
  attribute X_INTERFACE_INFO of m_sort_axi_wlast   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi WLAST";
  attribute X_INTERFACE_INFO of m_sort_axi_wvalid  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi WVALID";
  attribute X_INTERFACE_INFO of m_sort_axi_wready  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi WREADY";
  attribute X_INTERFACE_INFO of m_sort_axi_bresp   : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi BRESP";
  attribute X_INTERFACE_INFO of m_sort_axi_bvalid  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi BVALID";
  attribute X_INTERFACE_INFO of m_sort_axi_bready  : signal is "xilinx.com:interface:aximm:1.0 m_sort_axi BREADY";
  attribute X_INTERFACE_PARAMETER of m_sort_axi_araddr : signal is
    "XIL_INTERFACENAME m_sort_axi, PROTOCOL AXI3, READ_WRITE_MODE READ_WRITE, DATA_WIDTH 64, ADDR_WIDTH 32, " &
    "ID_WIDTH 0, MAX_BURST_LENGTH 16, NUM_READ_OUTSTANDING 4, NUM_WRITE_OUTSTANDING 16";
  attribute X_INTERFACE_INFO of m_xf_axi_araddr  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARADDR";
  attribute X_INTERFACE_INFO of m_xf_axi_arlen   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARLEN";
  attribute X_INTERFACE_INFO of m_xf_axi_arsize  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARSIZE";
  attribute X_INTERFACE_INFO of m_xf_axi_arburst : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARBURST";
  attribute X_INTERFACE_INFO of m_xf_axi_arcache : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARCACHE";
  attribute X_INTERFACE_INFO of m_xf_axi_arprot  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARPROT";
  attribute X_INTERFACE_INFO of m_xf_axi_arvalid : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARVALID";
  attribute X_INTERFACE_INFO of m_xf_axi_arready : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi ARREADY";
  attribute X_INTERFACE_INFO of m_xf_axi_rdata   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi RDATA";
  attribute X_INTERFACE_INFO of m_xf_axi_rresp   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi RRESP";
  attribute X_INTERFACE_INFO of m_xf_axi_rlast   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi RLAST";
  attribute X_INTERFACE_INFO of m_xf_axi_rvalid  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi RVALID";
  attribute X_INTERFACE_INFO of m_xf_axi_rready  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi RREADY";
  attribute X_INTERFACE_INFO of m_xf_axi_awaddr  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWADDR";
  attribute X_INTERFACE_INFO of m_xf_axi_awlen   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWLEN";
  attribute X_INTERFACE_INFO of m_xf_axi_awsize  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWSIZE";
  attribute X_INTERFACE_INFO of m_xf_axi_awburst : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWBURST";
  attribute X_INTERFACE_INFO of m_xf_axi_awcache : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWCACHE";
  attribute X_INTERFACE_INFO of m_xf_axi_awprot  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWPROT";
  attribute X_INTERFACE_INFO of m_xf_axi_awvalid : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWVALID";
  attribute X_INTERFACE_INFO of m_xf_axi_awready : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi AWREADY";
  attribute X_INTERFACE_INFO of m_xf_axi_wdata   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi WDATA";
  attribute X_INTERFACE_INFO of m_xf_axi_wstrb   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi WSTRB";
  attribute X_INTERFACE_INFO of m_xf_axi_wlast   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi WLAST";
  attribute X_INTERFACE_INFO of m_xf_axi_wvalid  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi WVALID";
  attribute X_INTERFACE_INFO of m_xf_axi_wready  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi WREADY";
  attribute X_INTERFACE_INFO of m_xf_axi_bresp   : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi BRESP";
  attribute X_INTERFACE_INFO of m_xf_axi_bvalid  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi BVALID";
  attribute X_INTERFACE_INFO of m_xf_axi_bready  : signal is "xilinx.com:interface:aximm:1.0 m_xf_axi BREADY";
  attribute X_INTERFACE_PARAMETER of m_xf_axi_araddr : signal is
    "XIL_INTERFACENAME m_xf_axi, PROTOCOL AXI3, READ_WRITE_MODE READ_WRITE, DATA_WIDTH 64, ADDR_WIDTH 32, " &
    "ID_WIDTH 0, MAX_BURST_LENGTH 16, NUM_READ_OUTSTANDING 16, NUM_WRITE_OUTSTANDING 16";
  attribute X_INTERFACE_INFO of s_scan_axi_araddr : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARADDR";
  attribute X_INTERFACE_INFO of s_scan_axi_arlen : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARLEN";
  attribute X_INTERFACE_INFO of s_scan_axi_arsize : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARSIZE";
  attribute X_INTERFACE_INFO of s_scan_axi_arburst : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARBURST";
  attribute X_INTERFACE_INFO of s_scan_axi_arcache : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARCACHE";
  attribute X_INTERFACE_INFO of s_scan_axi_arprot : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARPROT";
  attribute X_INTERFACE_INFO of s_scan_axi_arvalid : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARVALID";
  attribute X_INTERFACE_INFO of s_scan_axi_arready : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi ARREADY";
  attribute X_INTERFACE_INFO of s_scan_axi_rdata : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi RDATA";
  attribute X_INTERFACE_INFO of s_scan_axi_rresp : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi RRESP";
  attribute X_INTERFACE_INFO of s_scan_axi_rlast : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi RLAST";
  attribute X_INTERFACE_INFO of s_scan_axi_rvalid : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi RVALID";
  attribute X_INTERFACE_INFO of s_scan_axi_rready : signal is "xilinx.com:interface:aximm:1.0 s_scan_axi RREADY";
  attribute X_INTERFACE_INFO of m_scan_axi_araddr : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARADDR";
  attribute X_INTERFACE_INFO of m_scan_axi_arlen : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARLEN";
  attribute X_INTERFACE_INFO of m_scan_axi_arsize : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARSIZE";
  attribute X_INTERFACE_INFO of m_scan_axi_arburst : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARBURST";
  attribute X_INTERFACE_INFO of m_scan_axi_arcache : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARCACHE";
  attribute X_INTERFACE_INFO of m_scan_axi_arprot : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARPROT";
  attribute X_INTERFACE_INFO of m_scan_axi_arvalid : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARVALID";
  attribute X_INTERFACE_INFO of m_scan_axi_arready : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi ARREADY";
  attribute X_INTERFACE_INFO of m_scan_axi_rdata : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi RDATA";
  attribute X_INTERFACE_INFO of m_scan_axi_rresp : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi RRESP";
  attribute X_INTERFACE_INFO of m_scan_axi_rlast : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi RLAST";
  attribute X_INTERFACE_INFO of m_scan_axi_rvalid : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi RVALID";
  attribute X_INTERFACE_INFO of m_scan_axi_rready : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi RREADY";
  attribute X_INTERFACE_INFO of m_scan_axi_awaddr : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWADDR";
  attribute X_INTERFACE_INFO of m_scan_axi_awlen : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWLEN";
  attribute X_INTERFACE_INFO of m_scan_axi_awsize : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWSIZE";
  attribute X_INTERFACE_INFO of m_scan_axi_awburst : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWBURST";
  attribute X_INTERFACE_INFO of m_scan_axi_awcache : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWCACHE";
  attribute X_INTERFACE_INFO of m_scan_axi_awprot : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWPROT";
  attribute X_INTERFACE_INFO of m_scan_axi_awvalid : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWVALID";
  attribute X_INTERFACE_INFO of m_scan_axi_wdata : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi WDATA";
  attribute X_INTERFACE_INFO of m_scan_axi_wstrb : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi WSTRB";
  attribute X_INTERFACE_INFO of m_scan_axi_wlast : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi WLAST";
  attribute X_INTERFACE_INFO of m_scan_axi_wvalid : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi WVALID";
  attribute X_INTERFACE_INFO of m_scan_axi_awready : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi AWREADY";
  attribute X_INTERFACE_INFO of m_scan_axi_wready : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi WREADY";
  attribute X_INTERFACE_INFO of m_scan_axi_bvalid : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi BVALID";
  attribute X_INTERFACE_INFO of m_scan_axi_bresp : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi BRESP";
  attribute X_INTERFACE_INFO of m_scan_axi_bready : signal is "xilinx.com:interface:aximm:1.0 m_scan_axi BREADY";
  attribute X_INTERFACE_PARAMETER of s_scan_axi_araddr : signal is
    "XIL_INTERFACENAME s_scan_axi, PROTOCOL AXI3, READ_WRITE_MODE READ_ONLY, DATA_WIDTH 64, ADDR_WIDTH 32, " &
    "ID_WIDTH 0, MAX_BURST_LENGTH 16, NUM_READ_OUTSTANDING 8, NUM_WRITE_OUTSTANDING 0";
  attribute X_INTERFACE_PARAMETER of m_scan_axi_araddr : signal is
    "XIL_INTERFACENAME m_scan_axi, PROTOCOL AXI3, READ_WRITE_MODE READ_WRITE, DATA_WIDTH 64, ADDR_WIDTH 32, " &
    "ID_WIDTH 0, MAX_BURST_LENGTH 16, NUM_READ_OUTSTANDING 8, NUM_WRITE_OUTSTANDING 8";

  component sgpu_core is
    generic (
      G_PPC          : positive := 1;
      G_FILL_W       : positive := 4;
      G_MAX_WIDTH    : positive := 1280;
      G_X_BITS       : positive := 13;
      G_NUM_RECT     : positive := 4;
      G_LIST_DATA_W  : positive := 64;
      G_MAX_ACTIVE   : positive := 512;
      G_PRESENT_CLKS : positive := 2**24;
      G_H_ACTIVE     : positive := 1280;
      G_H_FP         : positive := 110;
      G_H_SYNC       : positive := 40;
      G_H_BP         : positive := 220;
      G_V_ACTIVE     : positive := 720;
      G_V_FP         : positive := 5;
      G_V_SYNC       : positive := 5;
      G_V_BP         : positive := 20;
      G_HW_SETUP     : boolean  := false;
      G_ZBUFFER      : boolean  := false;
      G_GOURAUD      : boolean  := false;
      G_HW_SORT      : boolean  := false;
      G_HW_INDEX     : boolean  := false;
      G_HW_XFORM     : boolean  := false;
      G_XF_TWO_SIDE  : boolean  := false;
      G_HUD          : boolean  := false;
      G_Z_FORWARD    : boolean  := false;
      G_XF_PROFILE   : boolean  := false;
      G_Z_PACKED     : boolean  := false;
      G_XF_SHARE_MUL : boolean  := false;
      G_PLANE_POOL   : natural  := 0;
      G_GOURAUD_POOL : natural  := 0;
      G_RECIP_PLANES : boolean  := false;
      G_SETUP_FAST   : boolean  := false;
      G_BLEND_FULL   : boolean  := false;
      G_XF_VALPHA    : boolean  := false;
      G_XF_VPIPE     : boolean  := false;
      G_XF_LPIPE     : boolean  := false;
      G_XF_DPIPE     : boolean  := false;
      G_XF_ALPHA_TEST : boolean := false;
      G_XF_CLIPLIST   : boolean := false;
      G_XF_CLIPX      : boolean := false;
      G_XF_LIGHT_SPEC : boolean := false;
      G_XF_LIGHT_FULL : boolean := false;
      G_Z_FORWARD_2  : boolean  := false;
      G_ZFUNC        : boolean  := false;
      G_SPLIT_COLOR  : boolean  := false;
      G_FOUR_LINES   : boolean  := false;
      G_COLOR_HOLD   : boolean  := false;
      G_XF_LFAST     : boolean  := false;
      G_XF_LTAIL     : boolean  := false;
      G_XF_COPY      : boolean  := false;
      G_XF_LQUEUE    : boolean  := false;
      G_XF_LAHEAD    : boolean  := false;
      G_XF_FCHASE    : boolean  := false;
      G_COLOR_MASK   : boolean  := false;
      G_LOGIC_OP     : boolean  := false;
      G_SCISSOR      : boolean  := false;
      G_STENCIL      : boolean  := false;
      G_TEXTURE      : boolean  := false;
      G_STENCIL_BITS : positive := 1;
      G_TEX_A4       : boolean  := false;
      G_PATTERN      : boolean  := false;
      G_XF_RASTER    : boolean  := false;
      G_XF_FOG       : boolean  := false;
      G_XF_FOG_EXP   : boolean  := false;
      G_POLY_OFFSET  : boolean  := false;
      G_LANE_HAZ     : boolean  := false;
      G_FAST_CLEAR   : boolean  := false;
      G_XF_PORT      : boolean  := false;
      G_XF_SHARE     : boolean  := false;
      G_XF_B_OPEN    : natural  := 1;
      G_XF_B_DYN     : boolean  := false;
      G_XF_WMERGE    : boolean  := false;
      G_LATE_LIMIT   : boolean  := false;
      G_LINE_SKIP    : boolean  := false;
      G_PACK_TRI     : boolean  := false;
      G_PACK_FLAT    : boolean  := false;
      G_WRITE_BACK   : boolean  := false;
      G_SETUP_STREAM : natural  := 0);
    port (
      core_clk_i    : in  std_logic;
      core_rst_i    : in  std_logic;
      s_axi_awaddr  : in  std_logic_vector(11 downto 0);
      s_axi_awvalid : in  std_logic;
      s_axi_awready : out std_logic;
      s_axi_wdata   : in  std_logic_vector(31 downto 0);
      s_axi_wstrb   : in  std_logic_vector(3 downto 0);
      s_axi_wvalid  : in  std_logic;
      s_axi_wready  : out std_logic;
      s_axi_bresp   : out std_logic_vector(1 downto 0);
      s_axi_bvalid  : out std_logic;
      s_axi_bready  : in  std_logic;
      s_axi_araddr  : in  std_logic_vector(11 downto 0);
      s_axi_arvalid : in  std_logic;
      s_axi_arready : out std_logic;
      s_axi_rdata   : out std_logic_vector(31 downto 0);
      s_axi_rresp   : out std_logic_vector(1 downto 0);
      s_axi_rvalid  : out std_logic;
      s_axi_rready  : in  std_logic;
      m_axi_araddr  : out std_logic_vector(31 downto 0);
      m_axi_arlen   : out std_logic_vector(7 downto 0);
      m_axi_arsize  : out std_logic_vector(2 downto 0);
      m_axi_arburst : out std_logic_vector(1 downto 0);
      m_axi_arcache : out std_logic_vector(3 downto 0);
      m_axi_arprot  : out std_logic_vector(2 downto 0);
      m_axi_arvalid : out std_logic;
      m_axi_arready : in  std_logic;
      m_axi_rdata   : in  std_logic_vector(63 downto 0);
      m_axi_rresp   : in  std_logic_vector(1 downto 0);
      m_axi_rlast   : in  std_logic;
      m_axi_rvalid  : in  std_logic;
      m_axi_rready  : out std_logic;
      m_sort_axi_araddr  : out std_logic_vector(31 downto 0);
      m_sort_axi_arlen   : out std_logic_vector(7 downto 0);
      m_sort_axi_arsize  : out std_logic_vector(2 downto 0);
      m_sort_axi_arburst : out std_logic_vector(1 downto 0);
      m_sort_axi_arcache : out std_logic_vector(3 downto 0);
      m_sort_axi_arprot  : out std_logic_vector(2 downto 0);
      m_sort_axi_arvalid : out std_logic;
      m_sort_axi_arready : in  std_logic;
      m_sort_axi_rdata   : in  std_logic_vector(63 downto 0);
      m_sort_axi_rresp   : in  std_logic_vector(1 downto 0);
      m_sort_axi_rlast   : in  std_logic;
      m_sort_axi_rvalid  : in  std_logic;
      m_sort_axi_rready  : out std_logic;
      m_sort_axi_awaddr  : out std_logic_vector(31 downto 0);
      m_sort_axi_awlen   : out std_logic_vector(7 downto 0);
      m_sort_axi_awsize  : out std_logic_vector(2 downto 0);
      m_sort_axi_awburst : out std_logic_vector(1 downto 0);
      m_sort_axi_awcache : out std_logic_vector(3 downto 0);
      m_sort_axi_awprot  : out std_logic_vector(2 downto 0);
      m_sort_axi_awvalid : out std_logic;
      m_sort_axi_awready : in  std_logic;
      m_sort_axi_wdata   : out std_logic_vector(63 downto 0);
      m_sort_axi_wstrb   : out std_logic_vector(7 downto 0);
      m_sort_axi_wlast   : out std_logic;
      m_sort_axi_wvalid  : out std_logic;
      m_sort_axi_wready  : in  std_logic;
      m_sort_axi_bresp   : in  std_logic_vector(1 downto 0);
      m_sort_axi_bvalid  : in  std_logic;
      m_sort_axi_bready  : out std_logic;
      m_xf_axi_araddr  : out std_logic_vector(31 downto 0);
      m_xf_axi_arlen   : out std_logic_vector(7 downto 0);
      m_xf_axi_arsize  : out std_logic_vector(2 downto 0);
      m_xf_axi_arburst : out std_logic_vector(1 downto 0);
      m_xf_axi_arcache : out std_logic_vector(3 downto 0);
      m_xf_axi_arprot  : out std_logic_vector(2 downto 0);
      m_xf_axi_arvalid : out std_logic;
      m_xf_axi_arready : in  std_logic;
      m_xf_axi_rdata   : in  std_logic_vector(63 downto 0);
      m_xf_axi_rresp   : in  std_logic_vector(1 downto 0);
      m_xf_axi_rlast   : in  std_logic;
      m_xf_axi_rvalid  : in  std_logic;
      m_xf_axi_rready  : out std_logic;
      m_xf_axi_awaddr  : out std_logic_vector(31 downto 0);
      m_xf_axi_awlen   : out std_logic_vector(7 downto 0);
      m_xf_axi_awsize  : out std_logic_vector(2 downto 0);
      m_xf_axi_awburst : out std_logic_vector(1 downto 0);
      m_xf_axi_awcache : out std_logic_vector(3 downto 0);
      m_xf_axi_awprot  : out std_logic_vector(2 downto 0);
      m_xf_axi_awvalid : out std_logic;
      m_xf_axi_awready : in  std_logic;
      m_xf_axi_wdata   : out std_logic_vector(63 downto 0);
      m_xf_axi_wstrb   : out std_logic_vector(7 downto 0);
      m_xf_axi_wlast   : out std_logic;
      m_xf_axi_wvalid  : out std_logic;
      m_xf_axi_wready  : in  std_logic;
      m_xf_axi_bresp   : in  std_logic_vector(1 downto 0);
      m_xf_axi_bvalid  : in  std_logic;
      m_xf_axi_bready  : out std_logic;
      m_wb_axi_awaddr  : out std_logic_vector(31 downto 0);
      m_wb_axi_awlen   : out std_logic_vector(7 downto 0);
      m_wb_axi_awsize  : out std_logic_vector(2 downto 0);
      m_wb_axi_awburst : out std_logic_vector(1 downto 0);
      m_wb_axi_awcache : out std_logic_vector(3 downto 0);
      m_wb_axi_awprot  : out std_logic_vector(2 downto 0);
      m_wb_axi_awvalid : out std_logic;
      m_wb_axi_awready : in  std_logic;
      m_wb_axi_wdata   : out std_logic_vector(63 downto 0);
      m_wb_axi_wstrb   : out std_logic_vector(7 downto 0);
      m_wb_axi_wlast   : out std_logic;
      m_wb_axi_wvalid  : out std_logic;
      m_wb_axi_wready  : in  std_logic;
      m_wb_axi_bresp   : in  std_logic_vector(1 downto 0);
      m_wb_axi_bvalid  : in  std_logic;
      m_wb_axi_bready  : out std_logic;
      scan_araddr_i    : in  std_logic_vector(31 downto 0);
      scan_arvalid_i   : in  std_logic;
      scan_arready_i   : in  std_logic;
      scan_araddr_o    : out std_logic_vector(31 downto 0);
      irq_o         : out std_logic;
      vid_clk_i     : in  std_logic;
      vid_rst_i     : in  std_logic;
      in_de_i       : in  std_logic;
      in_hs_i       : in  std_logic;
      in_vs_i       : in  std_logic;
      in_data_i     : in  std_logic_vector(23 downto 0);
      out_de_o      : out std_logic;
      out_hs_o      : out std_logic;
      out_vs_o      : out std_logic;
      out_data_o    : out std_logic_vector(23 downto 0));
  end component sgpu_core;

  -- local_clk domain
  signal lock_meta, lock_sync : std_logic := '0';
  signal stable_cnt : unsigned(19 downto 0) := (others => '0');
  signal sel        : std_logic := '0';
  signal sel_d      : std_logic := '0';
  signal req_cnt    : unsigned(4 downto 0) := (others => '1');
  signal rst_req    : std_logic := '1';
  -- selected clock domain
  signal pclk       : std_logic;
  signal sel_n      : std_logic;
  signal prst_cnt   : unsigned(6 downto 0) := (others => '0');
  signal prst       : std_logic := '1';
  signal in_de, in_hs, in_vs : std_logic;
  signal in_rgb     : std_logic_vector(23 downto 0);
  signal o_rgb      : std_logic_vector(23 downto 0);
  signal core_rst   : std_logic;
  signal m_scan_axi_awlen8 : std_logic_vector(7 downto 0);

  attribute ASYNC_REG : string;
  attribute ASYNC_REG of lock_meta : signal is "TRUE";
  attribute ASYNC_REG of lock_sync : signal is "TRUE";

  -- m7-area: the masters connect to the AXI3 HP ports directly (bursts <= 16 beats, AXI4 LEN
  -- 15 downto 4 are always 0)
  signal m_axi_arlen8, m_sort_axi_arlen8, m_sort_axi_awlen8, m_xf_axi_arlen8, m_xf_axi_awlen8 : std_logic_vector(7 downto 0);

begin
  m_axi_arlen      <= m_axi_arlen8(3 downto 0);
  m_sort_axi_arlen <= m_sort_axi_arlen8(3 downto 0);
  m_sort_axi_awlen <= m_sort_axi_awlen8(3 downto 0);
  m_xf_axi_arlen <= m_xf_axi_arlen8(3 downto 0);
  m_xf_axi_awlen <= m_xf_axi_awlen8(3 downto 0);


  -- source select in the local clock domain
  select_p : process(local_clk)
  begin
    if rising_edge(local_clk) then
      if G_HDMI_IN then
        lock_meta <= rx_locked;
      end if;
      lock_sync <= lock_meta;
      if lock_sync = '0' then
        stable_cnt <= (others => '0');
        sel        <= '0';
      elsif stable_cnt /= (stable_cnt'range => '1') then
        stable_cnt <= stable_cnt + 1;
      else
        sel <= '1';
      end if;
      -- reset request: 32 local clocks after each select change
      sel_d <= sel;
      if sel /= sel_d then
        req_cnt <= (others => '0');
      elsif req_cnt /= (req_cnt'range => '1') then
        req_cnt <= req_cnt + 1;
      end if;
      -- a register: the pixel reset is asynchronous and must not see a glitch
      if req_cnt /= (req_cnt'range => '1') or (sel = '0' and local_locked = '0') then
        rst_req <= '1';
      else
        rst_req <= '0';
      end if;
    end if;
  end process select_p;

  sel_n   <= not sel;

  hdmi_in_g : if G_HDMI_IN generate
    clk_mux : BUFGCTRL
      generic map (INIT_OUT => 0, PRESELECT_I0 => true, PRESELECT_I1 => false)
      port map (
        O       => pclk,
        I0      => local_clk,
        I1      => rx_clk,
        CE0     => '1',
        CE1     => '1',
        IGNORE0 => '1',
        IGNORE1 => '1',
        S0      => sel_n,
        S1      => sel);
  end generate hdmi_in_g;

  no_hdmi_in_g : if not G_HDMI_IN generate
    pclk <= local_clk;
  end generate no_hdmi_in_g;

  -- pixel reset: asynchronous set, release after 64 clocks of the selected clock
  prst_p : process(pclk, rst_req)
  begin
    if rst_req = '1' then
      prst_cnt <= (others => '0');
      prst     <= '1';
    elsif rising_edge(pclk) then
      if prst_cnt(6) = '0' then
        prst_cnt <= prst_cnt + 1;
      else
        prst <= '0';
      end if;
    end if;
  end process prst_p;

  -- source data (R, B, G order) to sgpu_core (R, G, B order)
  in_de  <= rx_active when sel = '1' else drm_active;
  in_hs  <= rx_hsync when sel = '1' else drm_hsync;
  in_vs  <= rx_vsync when sel = '1' else drm_vsync;
  in_rgb <= rx_data(23 downto 16) & rx_data(7 downto 0) & rx_data(15 downto 8) when sel = '1' else
            drm_data(23 downto 16) & drm_data(7 downto 0) & drm_data(15 downto 8);

  core_rst <= not core_rstn;

  -- all options of sgpu_core (triangle setup, Z-buffer, Gouraud)
  core : sgpu_core
    generic map (G_HW_SETUP => true, G_ZBUFFER => true, G_GOURAUD => true, G_HW_SORT => true, G_HW_INDEX => G_HW_INDEX,
                 G_HW_XFORM => G_HW_XFORM, G_XF_TWO_SIDE => G_XF_TWO_SIDE, G_HUD => G_HUD,
                 G_Z_FORWARD => G_Z_FORWARD, G_XF_PROFILE => G_XF_PROFILE,
                 G_Z_PACKED => G_Z_PACKED, G_XF_SHARE_MUL => G_XF_SHARE_MUL,
                 G_PLANE_POOL => G_PLANE_POOL, G_GOURAUD_POOL => G_GOURAUD_POOL,
                 G_RECIP_PLANES => G_RECIP_PLANES,
                 G_SETUP_FAST => G_SETUP_FAST,
                 G_BLEND_FULL => G_BLEND_FULL,
                 G_XF_VALPHA => G_XF_VALPHA,
                 G_XF_VPIPE => G_XF_VPIPE,
                 G_XF_LPIPE => G_XF_LPIPE, G_XF_DPIPE => G_XF_DPIPE,
                 G_XF_ALPHA_TEST => G_XF_ALPHA_TEST,
                 G_XF_CLIPLIST => G_XF_CLIP, G_XF_CLIPX => G_XF_CLIP,
                 G_XF_LIGHT_SPEC => G_XF_LIGHT_SPEC,
                 G_XF_LIGHT_FULL => G_XF_LIGHT_FULL,
                 G_Z_FORWARD_2 => G_Z_FORWARD_2, G_ZFUNC => G_ZFUNC,
                 G_SPLIT_COLOR => G_SPLIT_COLOR, G_FOUR_LINES => G_FOUR_LINES, G_COLOR_HOLD => G_COLOR_HOLD,
                 G_XF_LFAST => G_XF_LFAST, G_XF_LTAIL => G_XF_LTAIL, G_XF_COPY => G_XF_COPY,
                 G_XF_LQUEUE => G_XF_LQUEUE, G_XF_LAHEAD => G_XF_LAHEAD, G_XF_FCHASE => G_XF_FCHASE,
                 G_COLOR_MASK => G_COLOR_MASK, G_LOGIC_OP => G_LOGIC_OP, G_SCISSOR => G_SCISSOR,
                 G_STENCIL => G_STENCIL, G_STENCIL_BITS => G_STENCIL_BITS, G_TEXTURE => G_TEXTURE,
                 G_TEX_A4 => G_TEX_A4, G_PATTERN => G_PATTERN,
                 G_XF_RASTER => G_XF_RASTER, G_XF_FOG => G_XF_FOG, G_XF_FOG_EXP => G_XF_FOG_EXP,
                 G_POLY_OFFSET => G_POLY_OFFSET, G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT,
                 G_WRITE_BACK => G_WRITE_BACK,
                 G_LATE_LIMIT => G_LATE_LIMIT, G_LINE_SKIP => G_LINE_SKIP,
                 G_SETUP_STREAM => G_SETUP_STREAM, G_LANE_HAZ => G_LANE_HAZ, G_FAST_CLEAR => G_FAST_CLEAR, G_XF_PORT => G_XF_PORT, G_XF_SHARE => G_XF_SHARE, G_XF_B_OPEN => G_XF_B_OPEN, G_XF_B_DYN => G_XF_B_DYN, G_XF_WMERGE => G_XF_WMERGE,
                 G_FILL_W => G_FILL_W, G_MAX_ACTIVE => G_MAX_ACTIVE, G_MAX_WIDTH => G_MAX_WIDTH, G_H_ACTIVE => G_H_ACTIVE, G_H_FP => G_H_FP,
                 G_H_SYNC => G_H_SYNC, G_H_BP => G_H_BP, G_V_ACTIVE => G_V_ACTIVE, G_V_FP => G_V_FP,
                 G_V_SYNC => G_V_SYNC, G_V_BP => G_V_BP)
    port map (
      core_clk_i    => core_clk,
      core_rst_i    => core_rst,
      s_axi_awaddr  => s_axi_awaddr,
      s_axi_awvalid => s_axi_awvalid,
      s_axi_awready => s_axi_awready,
      s_axi_wdata   => s_axi_wdata,
      s_axi_wstrb   => s_axi_wstrb,
      s_axi_wvalid  => s_axi_wvalid,
      s_axi_wready  => s_axi_wready,
      s_axi_bresp   => s_axi_bresp,
      s_axi_bvalid  => s_axi_bvalid,
      s_axi_bready  => s_axi_bready,
      s_axi_araddr  => s_axi_araddr,
      s_axi_arvalid => s_axi_arvalid,
      s_axi_arready => s_axi_arready,
      s_axi_rdata   => s_axi_rdata,
      s_axi_rresp   => s_axi_rresp,
      s_axi_rvalid  => s_axi_rvalid,
      s_axi_rready  => s_axi_rready,
      m_axi_araddr  => m_axi_araddr,
      m_axi_arlen   => m_axi_arlen8,
      m_axi_arsize  => m_axi_arsize,
      m_axi_arburst => m_axi_arburst,
      m_axi_arcache => m_axi_arcache,
      m_axi_arprot  => m_axi_arprot,
      m_axi_arvalid => m_axi_arvalid,
      m_axi_arready => m_axi_arready,
      m_axi_rdata   => m_axi_rdata,
      m_axi_rresp   => m_axi_rresp,
      m_axi_rlast   => m_axi_rlast,
      m_axi_rvalid  => m_axi_rvalid,
      m_axi_rready  => m_axi_rready,
      m_sort_axi_araddr   => m_sort_axi_araddr,
      m_sort_axi_arlen    => m_sort_axi_arlen8,
      m_sort_axi_arsize   => m_sort_axi_arsize,
      m_sort_axi_arburst  => m_sort_axi_arburst,
      m_sort_axi_arcache  => m_sort_axi_arcache,
      m_sort_axi_arprot   => m_sort_axi_arprot,
      m_sort_axi_arvalid  => m_sort_axi_arvalid,
      m_sort_axi_arready  => m_sort_axi_arready,
      m_sort_axi_rdata    => m_sort_axi_rdata,
      m_sort_axi_rresp    => m_sort_axi_rresp,
      m_sort_axi_rlast    => m_sort_axi_rlast,
      m_sort_axi_rvalid   => m_sort_axi_rvalid,
      m_sort_axi_rready   => m_sort_axi_rready,
      m_sort_axi_awaddr   => m_sort_axi_awaddr,
      m_sort_axi_awlen    => m_sort_axi_awlen8,
      m_sort_axi_awsize   => m_sort_axi_awsize,
      m_sort_axi_awburst  => m_sort_axi_awburst,
      m_sort_axi_awcache  => m_sort_axi_awcache,
      m_sort_axi_awprot   => m_sort_axi_awprot,
      m_sort_axi_awvalid  => m_sort_axi_awvalid,
      m_sort_axi_awready  => m_sort_axi_awready,
      m_sort_axi_wdata    => m_sort_axi_wdata,
      m_sort_axi_wstrb    => m_sort_axi_wstrb,
      m_sort_axi_wlast    => m_sort_axi_wlast,
      m_sort_axi_wvalid   => m_sort_axi_wvalid,
      m_sort_axi_wready   => m_sort_axi_wready,
      m_sort_axi_bresp    => m_sort_axi_bresp,
      m_sort_axi_bvalid   => m_sort_axi_bvalid,
      m_sort_axi_bready   => m_sort_axi_bready,
      m_xf_axi_araddr   => m_xf_axi_araddr,
      m_xf_axi_arlen    => m_xf_axi_arlen8,
      m_xf_axi_arsize   => m_xf_axi_arsize,
      m_xf_axi_arburst  => m_xf_axi_arburst,
      m_xf_axi_arcache  => m_xf_axi_arcache,
      m_xf_axi_arprot   => m_xf_axi_arprot,
      m_xf_axi_arvalid  => m_xf_axi_arvalid,
      m_xf_axi_arready  => m_xf_axi_arready,
      m_xf_axi_rdata    => m_xf_axi_rdata,
      m_xf_axi_rresp    => m_xf_axi_rresp,
      m_xf_axi_rlast    => m_xf_axi_rlast,
      m_xf_axi_rvalid   => m_xf_axi_rvalid,
      m_xf_axi_rready   => m_xf_axi_rready,
      m_xf_axi_awaddr   => m_xf_axi_awaddr,
      m_xf_axi_awlen    => m_xf_axi_awlen8,
      m_xf_axi_awsize   => m_xf_axi_awsize,
      m_xf_axi_awburst  => m_xf_axi_awburst,
      m_xf_axi_awcache  => m_xf_axi_awcache,
      m_xf_axi_awprot   => m_xf_axi_awprot,
      m_xf_axi_awvalid  => m_xf_axi_awvalid,
      m_xf_axi_awready  => m_xf_axi_awready,
      m_xf_axi_wdata    => m_xf_axi_wdata,
      m_xf_axi_wstrb    => m_xf_axi_wstrb,
      m_xf_axi_wlast    => m_xf_axi_wlast,
      m_xf_axi_wvalid   => m_xf_axi_wvalid,
      m_xf_axi_wready   => m_xf_axi_wready,
      m_xf_axi_bresp    => m_xf_axi_bresp,
      m_xf_axi_bvalid   => m_xf_axi_bvalid,
      m_xf_axi_bready   => m_xf_axi_bready,
      m_wb_axi_awaddr   => m_scan_axi_awaddr,
      m_wb_axi_awlen    => m_scan_axi_awlen8,
      m_wb_axi_awsize   => m_scan_axi_awsize,
      m_wb_axi_awburst  => m_scan_axi_awburst,
      m_wb_axi_awcache  => m_scan_axi_awcache,
      m_wb_axi_awprot   => m_scan_axi_awprot,
      m_wb_axi_awvalid  => m_scan_axi_awvalid,
      m_wb_axi_awready  => m_scan_axi_awready,
      m_wb_axi_wdata    => m_scan_axi_wdata,
      m_wb_axi_wstrb    => m_scan_axi_wstrb,
      m_wb_axi_wlast    => m_scan_axi_wlast,
      m_wb_axi_wvalid   => m_scan_axi_wvalid,
      m_wb_axi_wready   => m_scan_axi_wready,
      m_wb_axi_bresp    => m_scan_axi_bresp,
      m_wb_axi_bvalid   => m_scan_axi_bvalid,
      m_wb_axi_bready   => m_scan_axi_bready,
      scan_araddr_i     => s_scan_axi_araddr,
      scan_arvalid_i    => s_scan_axi_arvalid,
      scan_arready_i    => m_scan_axi_arready,
      scan_araddr_o     => m_scan_axi_araddr,
      irq_o         => irq,
      vid_clk_i     => pclk,
      vid_rst_i     => prst,
      in_de_i       => in_de,
      in_hs_i       => in_hs,
      in_vs_i       => in_vs,
      in_data_i     => in_rgb,
      out_de_o      => out_active,
      out_hs_o      => out_hsync,
      out_vs_o      => out_vsync,
      out_data_o    => o_rgb);


  -- frame buffer reader: only the address goes through the core
  m_scan_axi_awlen <= m_scan_axi_awlen8(3 downto 0);
  m_scan_axi_arlen <= s_scan_axi_arlen;
  m_scan_axi_arsize <= s_scan_axi_arsize;
  m_scan_axi_arburst <= s_scan_axi_arburst;
  m_scan_axi_arcache <= s_scan_axi_arcache;
  m_scan_axi_arprot <= s_scan_axi_arprot;
  m_scan_axi_arvalid <= s_scan_axi_arvalid;
  m_scan_axi_rready <= s_scan_axi_rready;
  s_scan_axi_arready <= m_scan_axi_arready;
  s_scan_axi_rdata <= m_scan_axi_rdata;
  s_scan_axi_rresp <= m_scan_axi_rresp;
  s_scan_axi_rlast <= m_scan_axi_rlast;
  s_scan_axi_rvalid <= m_scan_axi_rvalid;

  out_data  <= o_rgb(23 downto 16) & o_rgb(7 downto 0) & o_rgb(15 downto 8);
  pix_clk   <= pclk;
  out_rst_n <= not prst;
  src_rx    <= sel;

end architecture rtl;
