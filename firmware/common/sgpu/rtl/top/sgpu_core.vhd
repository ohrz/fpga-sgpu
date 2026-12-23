-------------------------------------------------------------------------------
-- Title      : SGPU core, one channel
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_core.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent (no vendor primitives)
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Top level of the SGPU (doc/ARCHITECTURE.md sections 4 and 18).
--
--   Fill clock domain (core_clk_i): AXI4-Lite registers (sgpu_axil_regs),
--   fill port of the line buffer, and two fill sources (CTRL.list):
--     0  test fill (sgpu_test_fill): the test rectangles of the registers
--     1  display list: sgpu_list_fetch (AXI4 read master m_axi_*, on
--        core_clk_i) -> sgpu_line_walker -> sgpu_fill_unit
--   Only the selected source gets the line events and the fill port. A
--   change of CTRL.list takes effect at a line event: 0 -> 1 only at the
--   event of line 0 (the frame start of the walker), thus the display list
--   path always starts with a complete frame; 1 -> 0 at the next event. A
--   change can stop one line (line miss), not more.
--   irq_o: IRQ_STATUS and IRQ_ENABLE (frame start and list swap of the
--   display list path), level, on core_clk_i.
--   Pixel clock domain (vid_clk_i): sgpu_pixel_engine, pixel port of the
--   line buffer.
--
--   Clock domain crossings (all with cc_vector, a toggle
--   handshake that copies a stable vector):
--     line events   pixel -> fill   one each line
--     done lines    fill -> pixel   one each line
--     status        pixel -> fill   one each frame
--     mode, pattern fill -> pixel   every 64 fill clocks
--   The line buffer RAM is the data crossing (dual clock block RAM).
--   A new line of the walker waits until the done crossing is free (one
--   round trip: 3 to 4 pixel and 2 to 3 fill clocks); otherwise no part of
--   the fill domain waits for the pixel clock, and without a pixel clock no
--   line events come. If the pixel clock stops, the registers stay
--   accessible and STATUS.video goes to 0.
--
--   options (doc/ARCHITECTURE.md section 7.5, all false by default; with
--   all false the core is the same as before):
--     G_HW_SETUP  TRAP entries with the switch unit (line walker) and TRI
--                 entries (triangle setup between the list fetcher and the
--                 line walker, see hw_setup_g)
--     G_ZBUFFER   scanline Z-buffer (sgpu_zbuf, Z test and Z write in the
--                 fill unit)
--     G_GOURAUD   color planes (R, G, B for each pixel)
--   The entries from the list fetcher have f_units(...) slots of 128 bits
--   (sgpu_list_pkg). Without an option, the list fetcher drops or skips the
--   units of that option (register LIST_UNSUP). CAPS (0x078) shows the
--   options (bit 0 G_HW_SETUP, bit 1 G_ZBUFFER, bit 2 G_GOURAUD, bit 4 TRI
--   entries with Z or G: G_HW_SETUP with G_ZBUFFER or G_GOURAUD),
--   G_FILL_W (bits 11:8, pixels for each fill word) and G_MAX_ACTIVE.
--
--   G_HW_SORT (doc/ARCHITECTURE.md section 7.7, false by default): the
--   hardware list sort sgpu_list_sort with its own AXI4 master m_sort_axi_*
--   (read and write, 64 bits, core_clk_i). Linux writes the list unsorted
--   and starts the sort (registers 0x090 to 0x0AC); the unit commits the
--   sorted list to the list fetcher (LIST_NEXT and COMMIT). Without the
--   option, m_sort_axi_* is constant (no valid, rready and bready 1) and the
--   inputs need no connection. CAPS bit 3 shows the option.
--
--   The hardware polygon setup (POLY, IPOLY, POLY with Z) and the face
--   light of the transform unit are retired (doc/ARCHITECTURE.md section
--   7.8). A POLY entry is an entry with an unknown op
--   (the line walker drops it). CAPS bits 5 and 12 and CAPS2 bits 13 and 17
--   are 0. The addresses 0x0B0 to 0x0B8 are reserved and read 0.
--
--   G_HW_INDEX (doc/ARCHITECTURE.md section 7.9, false by default; needs
--   G_HW_SORT and G_HW_SETUP): indexed entries ITRI. The last pass of the
--   list sort expands them (sgpu_list_expand with a vertex cache of 2048
--   records) into TRI entries with the vertices of up to 8 vertex buffers
--   (registers VB_BASE, VB_LIMIT 0x0C0 to 0x0EC; counters IDX_IN, IDX_MISS,
--   IDX_ERR, IDX_WAIT 0x0F0 to 0x0FC). The fetcher, the setup and the walker see only the expanded list. CAPS bit 6
--   shows the option. Without the option, the list fetcher and the list sort
--   take ITRI as an unknown entry of 1 unit (dropped). IPOLY is always an
--   unknown entry of 1 unit.
--
--   G_HW_XFORM (doc/ARCHITECTURE.md section 7.10, false by default;
--   needs G_HW_INDEX, G_HW_SORT and G_HW_SETUP): the transform and light
--   unit sgpu_xf_seq (V-pass, light, F-pass; generics G_XF_*). It reads a
--   chain of object descriptors and writes OUT16 records into a vertex
--   buffer bank and ITRI entries into the unsorted list; with chain it then
--   starts the list sort. It shares the AXI4 master m_sort_axi_* with the
--   list sort (bus switch in xf_g); with G_XF_PORT it has its own master
--   m_xf_axi_* (CAPS3 bit 28): a job can run while the sort before runs. A
--   start of the program then does not wait for the unit. With G_XF_SHARE
--   (CAPS3 bit 29) the list fetcher reads through m_xf_axi_* too
--   (sgpu_axi_rd_share), and m_axi_* has no transaction: the unit, the
--   fetcher and the sort then need two memory ports. CAPS bit 7 shows the option, CAPS2
--   (0x0BC) its generics; registers XF_* (0x200 to 0x264), IRQ bit 2.
--   Without the option, the unit, the switch and the registers are not in
--   the design (the same core as before).
--
--   Video: G_PPC pixels each clock, pixel 0 in the low bits, 24 bits each
--   (23:16 red, 15:8 green, 7:0 blue). The output has the latency of
--   sgpu_pixel_engine (7 clocks) in all modes.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;
use work.sgpu_list_pkg.all;
use work.sgpu_xf_pkg.all;

entity sgpu_core is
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
    -- options
    G_HW_SETUP     : boolean  := false;
    G_ZBUFFER      : boolean  := false;
    G_GOURAUD      : boolean  := false;
    -- hardware list sort
    G_HW_SORT      : boolean  := false;
    -- indexed entries in the list sort (needs G_HW_SORT and G_HW_SETUP)
    G_HW_INDEX     : boolean  := false;
    -- transform and light unit (needs G_HW_INDEX), doc/ARCHITECTURE.md section 7.10
    G_HW_XFORM       : boolean  := false;
    G_XF_COORD_W     : positive := 32;      -- input coordinates: 25 or 32 bits
    G_XF_LIGHTS      : positive := 8;       -- directional lights, 1 .. 8
    G_XF_LIGHT_V     : boolean  := true;    -- vertex light
    G_XF_TWO_SIDE    : boolean  := false;   -- two-sided vertex light (two banks)
    G_XF_CLIPLIST    : boolean  := false;
    G_XF_CLIPX       : boolean  := false;
    G_XF_LIGHT_SPEC  : boolean  := false;
    G_XF_LIGHT_FULL  : boolean  := false;   -- positional and spot lights (needs G_XF_LIGHT_SPEC)
    G_XF_MULS        : positive := 3;       -- matrix products in each clock: 1, 3, 12
    G_XF_LMULS       : positive := 3;       -- light products in each clock: 1, 3
    G_XF_VSTORE      : positive := 2048;    -- records of the vertex store
    G_DIAGNOSTICS    : boolean  := false;   -- register rectangles, internal video pattern and input CRC
    G_HUD            : boolean  := false;   -- independent video-output mask, one pixel per clock
    G_Z_FORWARD      : boolean  := false;
    G_XF_PROFILE     : boolean  := false;
    G_Z_PACKED       : boolean  := false;
    G_XF_SHARE_MUL   : boolean  := false;
    G_PLANE_POOL     : natural  := 0;
    G_GOURAUD_POOL   : natural  := 0;
    G_RECIP_PLANES   : boolean  := false;
    G_SETUP_FAST     : boolean  := false;       -- variable steps of the setup edge dividers (G_HW_SETUP)
    G_BLEND_FULL     : boolean  := false;
    G_XF_VALPHA      : boolean  := false;
    G_XF_VPIPE       : boolean  := false;
    G_XF_LPIPE       : boolean  := false;       -- the light unit works on two vertices (needs G_XF_VPIPE)
    G_XF_LFAST       : boolean  := false;       -- the shorter schedule of the light unit (needs G_XF_LPIPE)
    G_XF_LTAIL       : boolean  := false;       -- the end stage of the light overlaps the next vertex (needs G_XF_LPIPE)
    G_XF_LQUEUE      : boolean  := false;       -- up to 4 vertices in the light unit, shorter schedule (needs G_XF_LFAST, G_XF_LTAIL)
    G_XF_LAHEAD      : boolean  := false;       -- the dot products of the next vertex overlap (needs G_XF_LQUEUE)
    G_XF_FCHASE      : boolean  := false;       -- the F-pass follows the V-pass of the same descriptor (needs G_XF_DPIPE)
    G_XF_COPY        : boolean  := false;       -- copy descriptors of the transform unit (CAPS3 bit 27)
    G_XF_DPIPE       : boolean  := false;       -- the V-pass of a descriptor overlaps the F-pass of the one before
    G_SORT_SLICE     : boolean  := false;       -- register slices in R and W of m_sort_axi_* (one clock latency)
    G_XF_ALPHA_TEST  : boolean  := false;
    G_XF_RASTER      : boolean  := false;       -- raster fields of the T&L entries (SGPU_XF_D0_RASTER, CAPS3 bit 19)
    G_XF_FOG         : boolean  := false;       -- GL_LINEAR fog of the V-pass (SGPU_XF_D0_FOG, CAPS3 bit 20; needs
                                                -- G_XF_LIGHT_SPEC)
    G_XF_FOG_EXP     : boolean  := false;       -- GL_EXP and GL_EXP2 fog by a table of 1,024 x 18 bits (SGPU_XF_D0_FOGM,
                                                -- CAPS3 bit 21; needs G_XF_FOG)
    G_Z_FORWARD_2    : boolean  := false;
    G_ZFUNC          : boolean  := false;
    G_SPLIT_COLOR    : boolean  := false;
    G_FOUR_LINES     : boolean  := false;
    G_LATE_LIMIT     : boolean  := false;       -- register WALK_LIMIT: less active objects while the line walker is
                                                -- late (CAPS3 bit 25; needs G_FOUR_LINES)
    G_LINE_SKIP      : boolean  := false;       -- WALK_LIMIT bit 16: when the active list is full, the list fetcher
                                                -- jumps to the first entry of the next line (CAPS3 bit 26; needs G_HW_SORT)
                                                -- bit 17: also when a late line waits for the list
    G_WRITE_BACK     : boolean  := false;       -- overload mode: complete pictures through the memory (m_wb_axi_*, scan_*,
                                                -- sgpu_write_back; CAPS3 bit 30; needs G_FOUR_LINES, G_SCISSOR and G_PPC = 1)
    G_COLOR_HOLD     : boolean  := false;       -- hold register of a color write (needs G_SPLIT_COLOR)
    -- the read data of the fill port from the output registers of the line buffer RAMs (no
    -- register of 32 * G_FILL_W bits in the fill unit); same latency
    G_LB_QREG        : boolean  := true;
    G_COLOR_MASK     : boolean  := false;
    G_LOGIC_OP       : boolean  := false;
    G_SCISSOR        : boolean  := false;
    G_STENCIL        : boolean  := false;
    -- D3: one-bit glyph texture per fill lane, CAPS3 bit 3,
    -- upload with AXI writes 0x0B0 (word index) and 0x0B4 (32 texels)
    G_TEXTURE        : boolean  := false;
    -- D1 n-bit stencil (with G_STENCIL; CAPS3 bits 15:12): 16 GL states in
    -- a table, 0x290 index, 0x294 bits 31:0, 0x298 bits 35:32 (writes the
    -- entry, increments the index); active from the next list swap
    G_STENCIL_BITS   : positive := 1;
    G_TEX_A4         : boolean  := false;   -- D3: 4-bit coverage (needs G_BLEND_FULL), CAPS3 bit 16
    G_TEX_W_BITS     : positive := 8;
    G_TEX_H_BITS     : positive := 6;
    -- D2: procedural patterns of (u, v) on textured TRAPs
    -- with a mode word in G plane 2 (sgpu_pattern_pkg), CAPS3 bit 17;
    -- needs G_GOURAUD, works without G_TEXTURE
    G_PATTERN        : boolean  := false;
    -- polygon offset of the triangle setup, the field in word 0 of the Z unit of a TRI
    -- (SGPU_CAPS3_POFS bit 22; needs G_HW_SETUP and G_ZBUFFER); with G_HW_XFORM and G_XF_RASTER also the field of
    -- the transform and light unit (descriptor word 55, SGPU_CAPS3_XF_POFS bit 23)
    G_POLY_OFFSET    : boolean  := false;
    G_PACK_TRI       : boolean  := false;       -- packed triangles (C_OP_PTRI) in the sorted list, needs G_HW_INDEX
    -- sgpu_tri_setup_stream with this number of plane dividers (6: 7 clocks per TRI, 5: 8 clocks), 0: sgpu_tri_setup.
    -- Useful with G_PACK_TRI. G_SETUP_FAST has no effect, G_RECIP_PLANES is not possible.
    G_SETUP_STREAM   : natural  := 0;
    -- the fill unit waits for an older word of the same address only if both write a common pixel
    G_LANE_HAZ       : boolean  := false;
    -- the clear of a complete line (an opaque RECT, the first object of the line) takes one clock of the fill unit,
    -- not one for each word: the line buffer keeps the color of the clear (sgpu_line_buffer)
    G_FAST_CLEAR     : boolean  := false;
    -- the transform unit has its own AXI master m_xf_axi_* (needs G_HW_XFORM): a job can run while the sort of the
    -- frame before runs. Without it both share m_sort_axi_* and never run at the same time
    G_XF_PORT        : boolean  := false;
    -- with G_XF_PORT: the list fetcher reads through m_xf_axi_* too (sgpu_axi_rd_share, the fetcher has priority),
    -- and m_axi_* has no transaction. The unit, the fetcher and the sort then need two ports, not three
    G_XF_SHARE       : boolean  := false;
    -- with G_XF_SHARE: open read bursts of the transform unit at the shared port (0: no limit). More: a job beside a
    -- list fetch is faster, but the fetcher waits for more bursts
    G_XF_B_OPEN      : natural  := 1;
    -- with G_XF_B_OPEN > 1: only 1 open burst of the unit while the FIFO of the list fetcher has less than 16 units and
    -- the list has more
    G_XF_B_DYN       : boolean  := false;
    -- write bursts of the transform unit: up to 4 units (64 bytes) in one burst, false: one burst for each unit
    G_XF_WMERGE      : boolean  := false;
    -- small triangles with Z and one color as PFLAT (2 units, not 3) in the sorted list; needs G_PACK_TRI and
    -- G_ZBUFFER, no CAPS3 bit (the format is not visible to the CPU)
    G_PACK_FLAT      : boolean  := false
    );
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
    -- AXI4 read master of the list fetcher (core_clk_i)
    m_axi_araddr  : out std_logic_vector(31 downto 0);
    m_axi_arlen   : out std_logic_vector(7 downto 0);
    m_axi_arsize  : out std_logic_vector(2 downto 0);
    m_axi_arburst : out std_logic_vector(1 downto 0);
    m_axi_arcache : out std_logic_vector(3 downto 0);
    m_axi_arprot  : out std_logic_vector(2 downto 0);
    m_axi_arvalid : out std_logic;
    m_axi_arready : in  std_logic;
    m_axi_rdata   : in  std_logic_vector(G_LIST_DATA_W-1 downto 0);
    m_axi_rresp   : in  std_logic_vector(1 downto 0);
    m_axi_rlast   : in  std_logic;
    m_axi_rvalid  : in  std_logic;
    m_axi_rready  : out std_logic;
    -- AXI4 master of the list sort (G_HW_SORT, core_clk_i, read and write)
    m_sort_axi_araddr  : out std_logic_vector(31 downto 0);
    m_sort_axi_arlen   : out std_logic_vector(7 downto 0);
    m_sort_axi_arsize  : out std_logic_vector(2 downto 0);
    m_sort_axi_arburst : out std_logic_vector(1 downto 0);
    m_sort_axi_arcache : out std_logic_vector(3 downto 0);
    m_sort_axi_arprot  : out std_logic_vector(2 downto 0);
    m_sort_axi_arvalid : out std_logic;
    m_sort_axi_arready : in  std_logic := '0';
    m_sort_axi_rdata   : in  std_logic_vector(63 downto 0) := (others => '0');
    m_sort_axi_rresp   : in  std_logic_vector(1 downto 0) := "00";
    m_sort_axi_rlast   : in  std_logic := '0';
    m_sort_axi_rvalid  : in  std_logic := '0';
    m_sort_axi_rready  : out std_logic;
    m_sort_axi_awaddr  : out std_logic_vector(31 downto 0);
    m_sort_axi_awlen   : out std_logic_vector(7 downto 0);
    m_sort_axi_awsize  : out std_logic_vector(2 downto 0);
    m_sort_axi_awburst : out std_logic_vector(1 downto 0);
    m_sort_axi_awcache : out std_logic_vector(3 downto 0);
    m_sort_axi_awprot  : out std_logic_vector(2 downto 0);
    m_sort_axi_awvalid : out std_logic;
    m_sort_axi_awready : in  std_logic := '0';
    m_sort_axi_wdata   : out std_logic_vector(63 downto 0);
    m_sort_axi_wstrb   : out std_logic_vector(7 downto 0);
    m_sort_axi_wlast   : out std_logic;
    m_sort_axi_wvalid  : out std_logic;
    m_sort_axi_wready  : in  std_logic := '0';
    m_sort_axi_bresp   : in  std_logic_vector(1 downto 0) := "00";
    m_sort_axi_bvalid  : in  std_logic := '0';
    m_sort_axi_bready  : out std_logic;
    -- AXI4 master of the transform unit (G_XF_PORT; else constant, no valid)
    m_xf_axi_araddr  : out std_logic_vector(31 downto 0);
    m_xf_axi_arlen   : out std_logic_vector(7 downto 0);
    m_xf_axi_arsize  : out std_logic_vector(2 downto 0);
    m_xf_axi_arburst : out std_logic_vector(1 downto 0);
    m_xf_axi_arcache : out std_logic_vector(3 downto 0);
    m_xf_axi_arprot  : out std_logic_vector(2 downto 0);
    m_xf_axi_arvalid : out std_logic;
    m_xf_axi_arready : in  std_logic := '0';
    m_xf_axi_rdata   : in  std_logic_vector(63 downto 0) := (others => '0');
    m_xf_axi_rresp   : in  std_logic_vector(1 downto 0) := "00";
    m_xf_axi_rlast   : in  std_logic := '0';
    m_xf_axi_rvalid  : in  std_logic := '0';
    m_xf_axi_rready  : out std_logic;
    m_xf_axi_awaddr  : out std_logic_vector(31 downto 0);
    m_xf_axi_awlen   : out std_logic_vector(7 downto 0);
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
    m_xf_axi_bresp   : in  std_logic_vector(1 downto 0) := "00";
    m_xf_axi_bvalid  : in  std_logic := '0';
    m_xf_axi_bready  : out std_logic;
    -- write-back (G_WRITE_BACK): write master for the pictures (bursts of 16 beats, one core clock), and
    -- the read address of the frame buffer reader (on the same clock): scan_araddr_o goes to the memory,
    -- all other signals of the reader do not change. Without the generic scan_araddr_o = scan_araddr_i
    m_wb_axi_awaddr  : out std_logic_vector(31 downto 0);
    m_wb_axi_awlen   : out std_logic_vector(7 downto 0);
    m_wb_axi_awsize  : out std_logic_vector(2 downto 0);
    m_wb_axi_awburst : out std_logic_vector(1 downto 0);
    m_wb_axi_awcache : out std_logic_vector(3 downto 0);
    m_wb_axi_awprot  : out std_logic_vector(2 downto 0);
    m_wb_axi_awvalid : out std_logic;
    m_wb_axi_awready : in  std_logic := '0';
    m_wb_axi_wdata   : out std_logic_vector(63 downto 0);
    m_wb_axi_wstrb   : out std_logic_vector(7 downto 0);
    m_wb_axi_wlast   : out std_logic;
    m_wb_axi_wvalid  : out std_logic;
    m_wb_axi_wready  : in  std_logic := '0';
    m_wb_axi_bresp   : in  std_logic_vector(1 downto 0) := "00";
    m_wb_axi_bvalid  : in  std_logic := '0';
    m_wb_axi_bready  : out std_logic;
    scan_araddr_i    : in  std_logic_vector(31 downto 0) := (others => '0');
    scan_arvalid_i   : in  std_logic := '0';
    scan_arready_i   : in  std_logic := '0';
    scan_araddr_o    : out std_logic_vector(31 downto 0);
    irq_o         : out std_logic;

    vid_clk_i     : in  std_logic;
    vid_rst_i     : in  std_logic;
    in_de_i       : in  std_logic;
    in_hs_i       : in  std_logic;
    in_vs_i       : in  std_logic;
    in_data_i     : in  std_logic_vector(G_PPC*24-1 downto 0);
    out_de_o      : out std_logic;
    out_hs_o      : out std_logic;
    out_vs_o      : out std_logic;
    out_data_o    : out std_logic_vector(G_PPC*24-1 downto 0)
    );
end entity sgpu_core;

architecture rtl of sgpu_core is

  constant C_WORD_BITS : natural := f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W);
  constant C_ST_BITS   : natural := 2*G_X_BITS + 16 + 24 + 4*32;
  -- slots of an entry (list fetcher -> [triangle setup] -> line walker)
  constant C_UNITS     : positive := f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
  constant C_PL        : boolean  := G_ZBUFFER or G_GOURAUD;
  constant C_CAPS      : std_logic_vector(31 downto 0) :=
    std_logic_vector(to_unsigned(G_MAX_ACTIVE mod 2**16, 16))
    & std_logic_vector(to_unsigned(32768 * f_b2n(G_HW_XFORM and G_XF_PROFILE)
                                   + 16384 * f_b2n(G_ZBUFFER and (G_Z_FORWARD or G_Z_FORWARD_2))
                                   + 8192 * f_b2n(G_HUD) + 256 * G_FILL_W + 128 * f_b2n(G_HW_XFORM)
                                   + 64 * f_b2n(G_HW_INDEX)
                                   + 16 * f_b2n(G_HW_SETUP and C_PL) + 8 * f_b2n(G_HW_SORT) + 4 * f_b2n(G_GOURAUD)
                                   + 2 * f_b2n(G_ZBUFFER) + f_b2n(G_HW_SETUP), 16));

  -- G_HW_XFORM: CAPS2 (0x0BC)
  function f_caps2 return std_logic_vector is
    variable caps : std_logic_vector(31 downto 0) := (others => '0');
  begin
    if G_HW_XFORM then
      caps := f_xf_caps2(G_XF_COORD_W, G_XF_LIGHTS, G_XF_LIGHT_V, G_XF_TWO_SIDE,
                        G_XF_CLIPLIST, G_XF_MULS, G_XF_LMULS, f_clog2(G_XF_VSTORE), G_XF_VALPHA,
                        G_ZFUNC, G_XF_ALPHA_TEST);
      if G_XF_CLIPX then caps(23) := '1'; end if;
      if G_XF_LIGHT_SPEC then caps(14) := '1'; end if;
      if G_XF_LIGHT_FULL then caps(28) := '1'; end if;
    elsif G_ZFUNC then
      caps(22) := '1';
    end if;
    if G_COLOR_MASK then caps(30) := '1'; end if;
    if G_LOGIC_OP then caps(31) := '1'; end if;
    return caps;
  end function f_caps2;
  function f_caps3 return std_logic_vector is
    variable caps : std_logic_vector(31 downto 0) := (others => '0');
  begin
    if G_SCISSOR then caps(0) := '1'; end if;
    if G_STENCIL then caps(1) := '1'; end if;
    if G_BLEND_FULL then caps(2) := '1'; end if;
    if G_STENCIL and G_STENCIL_BITS > 1 then
      caps(15 downto 12) := std_logic_vector(to_unsigned(G_STENCIL_BITS, 4));
    end if;
    if G_TEXTURE then
      caps(3) := '1';
      caps(7 downto 4) := std_logic_vector(to_unsigned(G_TEX_W_BITS, 4));
      caps(11 downto 8) := std_logic_vector(to_unsigned(G_TEX_H_BITS, 4));
      if G_TEX_A4 then caps(16) := '1'; end if;
    end if;
    if G_PATTERN then caps(17) := '1'; end if;
    -- raster fields of TRI (setup) and ITRI (G_HW_INDEX: raster unit), SGPU_CAPS3_RASTER
    if G_HW_SETUP and (G_BLEND_FULL or G_COLOR_MASK or G_LOGIC_OP or G_SCISSOR or G_STENCIL) then
      caps(18) := '1';
    end if;
    if G_HW_XFORM and G_XF_RASTER then caps(19) := '1'; end if;
    if G_HW_XFORM and G_XF_FOG then caps(20) := '1'; end if;
    if G_HW_XFORM and G_XF_FOG and G_XF_FOG_EXP then caps(21) := '1'; end if;
    if G_HW_SETUP and G_ZBUFFER and G_POLY_OFFSET then caps(22) := '1'; end if;
    if G_HW_SETUP and G_ZBUFFER and G_POLY_OFFSET and G_HW_XFORM and G_XF_RASTER then caps(23) := '1'; end if;
    if G_PACK_TRI then caps(24) := '1'; end if;
    if G_LATE_LIMIT then caps(25) := '1'; end if;
    if G_LINE_SKIP then caps(26) := '1'; end if;
    if G_HW_XFORM and G_XF_COPY then caps(27) := '1'; end if;
    if G_HW_XFORM and G_XF_PORT then caps(28) := '1'; end if;
    if G_HW_XFORM and G_XF_PORT and G_XF_SHARE then caps(29) := '1'; end if;
    if G_WRITE_BACK then caps(30) := '1'; end if;
    return caps;
  end function f_caps3;
  constant C_CAPS2     : std_logic_vector(31 downto 0) := f_caps2;
  constant C_CAPS3     : std_logic_vector(31 downto 0) := f_caps3;

  -- fill domain
  signal mode_c, pattern_c : std_logic_vector(1 downto 0);
  signal clear_c           : std_logic;
  signal rect_x, rect_y, rect_color : std_logic_vector(G_NUM_RECT*32-1 downto 0);
  signal rect_en           : std_logic_vector(G_NUM_RECT-1 downto 0);
  signal cfg_tick          : unsigned(5 downto 0) := (others => '0');
  signal ev_c              : std_logic;
  constant C_LINE_EVENT_W : positive := G_X_BITS + 1 + f_b2n(G_FOUR_LINES);
  constant C_DONE_W : positive := C_LINE_EVENT_W + 25 * f_b2n(G_FAST_CLEAR);   -- with the clear color of the line
  signal ev_vec_c          : std_logic_vector(C_LINE_EVENT_W-1 downto 0);
  signal ev_payload_p      : std_logic_vector(C_LINE_EVENT_W-1 downto 0);
  signal done_payload_c    : std_logic_vector(C_DONE_W-1 downto 0);
  signal f_full            : std_logic;
  signal u_key, lb_p_key : std_logic_vector(24 downto 0);   -- G_FAST_CLEAR (0 without)
  signal lb_p_key_bank     : std_logic_vector(1 downto 0);
  signal ev_hi_p, ev_hi_c, done_hi_w, done_hi_p : std_logic;
  signal done_ready_c : std_logic;
  signal fill_hi, write_hi, pixel_hi : std_logic;
  signal color_read, color_read_bank, color_read_hi, color_read_en : std_logic;
  -- G_COLOR_HOLD: the fill unit drives each parity bank of the line buffer (G_PARITY_PORTS)
  signal pp_en, pp_en_c    : std_logic_vector(2*G_FILL_W-1 downto 0);
  signal pp_we, pp_bank, pp_hi : std_logic_vector(1 downto 0);
  signal pp_word           : unsigned(2*f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
  signal pp_data           : std_logic_vector(2*G_FILL_W*32-1 downto 0);
  signal pp_rpar           : std_logic;
  signal color_read_word : unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
  signal done_c            : std_logic;
  signal done_line_c       : unsigned(G_X_BITS-1 downto 0);
  signal done_bank_c       : std_logic;
  signal st_val_c          : std_logic;
  signal st_vec_c          : std_logic_vector(C_ST_BITS-1 downto 0);
  signal fill_abort        : unsigned(31 downto 0);
  signal fill_max          : unsigned(15 downto 0);
  signal lb_f_en, lb_f_we, lb_f_bank : std_logic;
  signal lb_f_word         : unsigned(C_WORD_BITS-1 downto 0);
  signal lb_f_mask         : std_logic_vector(G_FILL_W-1 downto 0);
  signal lb_f_data         : std_logic_vector(G_FILL_W*32-1 downto 0);
  signal lb_f_q            : std_logic_vector(G_FILL_W*32-1 downto 0);

  -- fill sources: t_* test fill, w_* line walker, u_* fill unit
  signal list_c            : std_logic;
  signal ev_t, ev_w        : std_logic;
  signal done_t, done_w    : std_logic;
  signal done_line_t, done_line_w : unsigned(G_X_BITS-1 downto 0);
  signal done_bank_t, done_bank_w : std_logic;
  signal abort_t, abort_w  : unsigned(31 downto 0);
  signal max_t, max_w      : unsigned(15 downto 0);
  signal t_en, t_we, t_bank, u_en, u_we, u_bank : std_logic;
  signal t_word, u_word    : unsigned(C_WORD_BITS-1 downto 0);
  signal t_mask, u_mask    : std_logic_vector(G_FILL_W-1 downto 0);
  signal t_data, u_data    : std_logic_vector(G_FILL_W*32-1 downto 0);
  signal list_next, list_active : unsigned(31 downto 0);
  signal list_max          : unsigned(23 downto 0);
  signal pending, swap, frame_w : std_logic;
  -- hardware list sort: r_* registers, s_* sort unit; f_* to the list fetcher
  signal r_commit, f_commit, f_pending : std_logic;
  signal f_next            : unsigned(31 downto 0);
  signal r_sort_src, r_sort_dst, r_sort_tmp : unsigned(31 downto 0);
  signal r_sort_len        : unsigned(23 downto 0);
  signal r_sort_start      : std_logic;
  signal s_busy, s_pend, s_commit, s_pass3, s_refused : std_logic := '0';
  signal s_stk     : std_logic_vector(1 downto 0) := "00";   -- G_XF_PORT: sticky refused, lost start
  signal s_ref_d   : std_logic := '0';
  signal s_units_r : unsigned(23 downto 0) := (others => '0');  -- SORT_UNITS; G_XF_PORT: of the last sort that ended
  signal s_busy_d  : std_logic := '0';
  signal s_addr            : unsigned(31 downto 0) := (others => '0');
  signal s_units, s_drop   : unsigned(23 downto 0) := (others => '0');
  signal s_err             : unsigned(7 downto 0) := (others => '0');
  signal s_clks            : unsigned(31 downto 0) := (others => '0');
  -- G_HW_INDEX: bank registers, counters of the expander
  signal vb_base           : std_logic_vector(8*32-1 downto 0);
  signal vb_limit          : std_logic_vector(8*16-1 downto 0);
  signal ix_in, ix_miss, ix_err, ix_wait : unsigned(31 downto 0) := (others => '0');
  signal s_stat            : std_logic_vector(15 downto 0);
  -- G_HW_XFORM: registers, unit, the shared AXI master of the sort
  signal xf_start, xf_chain, xf_busy, xf_done, xf_chain_o, xf_req, xf_own, xf_req_d : std_logic := '0';
  signal xf_clip_hold, xf_clip_held : std_logic := '0';
  constant C_XF_CLIP_ENABLE : std_logic := std_logic'val(2 + boolean'pos(G_HW_XFORM and G_XF_CLIPLIST));
  signal xf_clip_base, xf_clip_len : unsigned(31 downto 0);
  signal xf_job, xf_out, xf_len : unsigned(31 downto 0) := (others => '0');
  signal xf_err            : std_logic_vector(7 downto 0) := (others => '0');
  signal xf_cnt            : std_logic_vector(31 downto 0) := (others => '0');
  signal xf_cnt_rd         : std_logic;
  signal xf_cnt_a          : unsigned(4 downto 0);
  -- entries: fe_* list fetcher output, wk_* line walker input
  signal fe_valid, fe_rd   : std_logic;
  signal fe_low            : std_logic;                    -- the list fetcher needs data soon (G_XF_B_DYN)
  -- read channels of the list fetcher: to m_axi_*, or with G_XF_SHARE to the port of the transform unit
  signal fa_araddr : std_logic_vector(31 downto 0);
  signal fa_arlen  : std_logic_vector(7 downto 0);
  signal fa_arvalid, fa_arready, fa_rlast, fa_rvalid : std_logic;
  signal fa_rdata  : std_logic_vector(G_LIST_DATA_W-1 downto 0);
  signal fa_rresp  : std_logic_vector(1 downto 0);
  signal fe_entry          : std_logic_vector(C_UNIT_BITS*C_UNITS-1 downto 0);
  signal wk_valid, wk_rd   : std_logic;
  signal wk_entry          : std_logic_vector(C_UNIT_BITS*C_UNITS-1 downto 0);
  signal list_unsup        : unsigned(31 downto 0);
  -- plane fields of the spans, Z RAM
  signal f_z, f_zw, f_g, f_lend : std_logic;
  signal f_p, f_dp         : std_logic_vector(127 downto 0);
  signal z_fail            : unsigned(31 downto 0);
  signal tri_in, tri_drop  : unsigned(31 downto 0);
  signal tri_y0err         : unsigned(15 downto 0);
  signal zr_bank, zw_bank  : std_logic;
  signal zr_word, zw_word  : unsigned(C_WORD_BITS-1 downto 0);
  signal zr_q, zw_d        : std_logic_vector(G_FILL_W*16-1 downto 0);
  signal zw_en             : std_logic_vector(G_FILL_W-1 downto 0);
  signal list_run          : std_logic := '0';   -- the display list path has the events
  signal run_n             : std_logic;
  signal f_valid, f_ready, f_bank, f_flush, f_idle : std_logic;
  signal f_x0, f_x1        : unsigned(G_X_BITS-1 downto 0);
  signal f_fmask           : std_logic_vector(G_FILL_W-1 downto 0);
  signal f_color           : std_logic_vector(31 downto 0);
  signal f_blend_code      : blend_code_t;
  signal f_zfunc           : unsigned(2 downto 0);
  signal f_preserve        : std_logic_vector(3 downto 0);
  signal f_logic           : std_logic_vector(4 downto 0);
  signal f_stencil         : std_logic_vector(10 downto 0);
  signal f_tex             : std_logic;
  signal st_tab_we         : std_logic := '0';
  signal st_tab_idx        : unsigned(3 downto 0) := (others => '0');
  signal st_tab_lo         : std_logic_vector(31 downto 0) := (others => '0');
  signal st_tab_data       : std_logic_vector(35 downto 0);
  signal tex_we            : std_logic;
  signal tex_waddr         : unsigned(G_TEX_W_BITS+G_TEX_H_BITS-4 downto 0) := (others => '0');
  signal tex_wdata         : std_logic_vector(31 downto 0);
  signal f_blend_enabled   : std_logic;
  signal walk_spans, walk_drop : unsigned(31 downto 0);
  signal walk_limit : unsigned(15 downto 0);
  -- G_LINE_SKIP: enable, walker to fetcher, line table of the list sort
  constant C_LT_BITS : positive := 21;   -- lists up to 2,097,151 units (list buffer of 32 MiB)
  signal line_skip, late_skip, skip_w : std_logic;
  signal skip_next : unsigned(G_X_BITS-1 downto 0);
  signal lt_we, lt_ok : std_logic := '0';
  signal lt_line   : unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
  signal lt_start  : unsigned(C_LT_BITS-1 downto 0) := (others => '0');
  signal f_ctab    : std_logic;
  signal walk_amax         : unsigned(15 downto 0);
  signal fill_opaque, fill_blend : unsigned(31 downto 0);
  signal list_entries, list_bursts : unsigned(31 downto 0);
  signal list_rerr         : unsigned(15 downto 0);

  -- pixel domain
  signal cfg_p             : std_logic_vector(3 downto 0);
  signal ev_p, ev_bank_p   : std_logic;
  signal ev_line_p         : unsigned(G_X_BITS-1 downto 0);
  signal done_val_p        : std_logic;
  signal done_vec_p        : std_logic_vector(C_DONE_W-1 downto 0);
  signal st_val_p          : std_logic;
  signal h_active_p, v_active_p : unsigned(G_X_BITS-1 downto 0);
  signal h_total_p         : unsigned(15 downto 0);
  signal frame_clks_p      : unsigned(23 downto 0);
  signal frame_cnt_p, line_miss_p : unsigned(31 downto 0);
  signal crc_in_p, crc_out_p : std_logic_vector(31 downto 0);
  signal lb_p_en, lb_p_bank : std_logic;
  signal lb_p_x            : unsigned(G_X_BITS-1 downto 0);
  signal lb_p_q            : std_logic_vector(G_PPC*32-1 downto 0);
  signal lb_p_pair         : std_logic;
  signal lb_p_pair_q       : std_logic_vector(63 downto 0);
  constant C_STRIPS        : boolean := G_WRITE_BACK;   -- vertical strips of the write-back mode
  signal wb_reg, wb_en, wb_show : std_logic;
  signal wb_base           : std_logic_vector(6 downto 0);
  signal wb_strip, wb_strip_p, wb_strip_c : std_logic_vector(9 downto 0);
  signal win_lo, win_hi    : unsigned(10 downto 0);
  signal wb_line           : unsigned(12 downto 0);
  signal wb_late           : unsigned(15 downto 0);
  signal frame_keep, frame_1 : std_logic;            -- a strip after the first one; frame_w without them
  signal wb_stat           : std_logic_vector(15 downto 0);
  signal wb_ack, wb_scan, wb_nolim : std_logic;
  signal wb_we_p, wb_room_p, wb_eof_p, wb_dir_p, ev_ready_p : std_logic;
  signal pix_de, pix_hs, pix_vs, hud_busy : std_logic;
  signal pix_rgb : std_logic_vector(G_PPC*24-1 downto 0);

  -- status fields in st_vec (low to high)
  constant C_ST_HA : natural := 0;
  constant C_ST_VA : natural := C_ST_HA + G_X_BITS;
  constant C_ST_HT : natural := C_ST_VA + G_X_BITS;
  constant C_ST_FC : natural := C_ST_HT + 16;
  constant C_ST_FN : natural := C_ST_FC + 24;
  constant C_ST_LM : natural := C_ST_FN + 32;
  constant C_ST_CI : natural := C_ST_LM + 32;
  constant C_ST_CO : natural := C_ST_CI + 32;

begin

  assert not G_HUD or G_PPC = 1 report "sgpu_core: G_HUD requires G_PPC=1" severity failure;
  assert G_FILL_W < 16 report "sgpu_core: CAPS cannot encode G_FILL_W >= 16" severity failure;
  assert not G_HW_INDEX or (G_HW_SORT and G_HW_SETUP)
    report "sgpu_core: G_HW_INDEX needs G_HW_SORT and G_HW_SETUP" severity failure;
  assert not G_HW_XFORM or (G_HW_INDEX and G_HW_SORT)
    report "sgpu_core: G_HW_XFORM needs G_HW_INDEX and G_HW_SORT" severity failure;
  assert not G_HW_XFORM or 2**f_clog2(G_XF_VSTORE) = G_XF_VSTORE
    report "sgpu_core: G_XF_VSTORE must be a power of 2" severity failure;
  assert not G_HW_XFORM or G_XF_VSTORE < 2**16
    report "sgpu_core: CAPS2 cannot encode G_XF_VSTORE >= 65536" severity failure;

  -----------------------------------------------------------------------------
  -- fill clock domain
  -----------------------------------------------------------------------------
  regs : entity work.sgpu_axil_regs
    generic map (G_NUM_RECT => G_NUM_RECT, G_X_BITS => G_X_BITS, G_PRESENT_CLKS => G_PRESENT_CLKS,
                 G_DIAGNOSTICS => G_DIAGNOSTICS, G_HUD => G_HUD, G_LATE_LIMIT => G_LATE_LIMIT,
                 G_LINE_SKIP => G_LINE_SKIP, G_WRITE_BACK => G_WRITE_BACK,
                 G_SORT => G_HW_SORT, G_INDEX => G_HW_INDEX, G_XFORM => G_HW_XFORM)
    port map (
      clk_i         => core_clk_i,
      rst_i         => core_rst_i,
      hud_busy_i    => hud_busy,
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
      mode_o        => mode_c,
      pattern_o     => pattern_c,
      clear_o       => clear_c,
      walk_limit_o  => walk_limit,
      line_skip_o   => line_skip,
      late_skip_o   => late_skip,
      wb_en_o       => wb_reg,
      wb_base_o     => wb_base,
      wb_strip_o    => wb_strip,
      wb_line_o     => wb_line,
      wb_late_i     => wb_late,
      wb_stat_i     => wb_stat,
      rect_x_o      => rect_x,
      rect_y_o      => rect_y,
      rect_color_o  => rect_color,
      rect_en_o     => rect_en,
      status_val_i  => st_val_c,
      h_active_i    => unsigned(st_vec_c(C_ST_VA-1 downto C_ST_HA)),
      v_active_i    => unsigned(st_vec_c(C_ST_HT-1 downto C_ST_VA)),
      h_total_i     => unsigned(st_vec_c(C_ST_FC-1 downto C_ST_HT)),
      frame_clks_i  => unsigned(st_vec_c(C_ST_FN-1 downto C_ST_FC)),
      frame_cnt_i   => unsigned(st_vec_c(C_ST_LM-1 downto C_ST_FN)),
      line_miss_i   => unsigned(st_vec_c(C_ST_CI-1 downto C_ST_LM)),
      crc_in_i      => st_vec_c(C_ST_CO-1 downto C_ST_CI),
      crc_out_i     => st_vec_c(C_ST_BITS-1 downto C_ST_CO),
      fill_abort_i  => fill_abort,
      fill_max_i    => fill_max,
      list_o        => list_c,
      list_next_o   => list_next,
      list_max_o    => list_max,
      commit_o      => r_commit,
      pending_i     => pending,
      list_active_i => list_active,
      frame_i       => frame_1,
      swap_i        => swap,
      irq_o         => irq_o,
      fill_opaque_i => fill_opaque,
      fill_blend_i  => fill_blend,
      walk_spans_i  => walk_spans,
      walk_drop_i   => walk_drop,
      walk_amax_i   => walk_amax,
      list_entries_i => list_entries,
      list_bursts_i => list_bursts,
      list_rerr_i   => list_rerr,
      caps_i        => C_CAPS,
      list_unsup_i  => list_unsup,
      z_fail_i      => z_fail,
      tri_in_i      => tri_in,
      tri_drop_i    => tri_drop,
      tri_y0err_i   => tri_y0err,
      sort_src_o    => r_sort_src,
      sort_dst_o    => r_sort_dst,
      sort_tmp_o    => r_sort_tmp,
      sort_len_o    => r_sort_len,
      sort_start_o  => r_sort_start,
      sort_stat_i   => s_stat,
      sort_units_i  => s_units_r,
      sort_drop_i   => s_drop,
      sort_clks_i   => s_clks,
      vb_base_o     => vb_base,
      vb_limit_o    => vb_limit,
      idx_in_i      => ix_in,
      idx_miss_i    => ix_miss,
      idx_err_i     => ix_err,
      idx_wait_i    => ix_wait,
      caps2_i       => C_CAPS2,
      caps3_i       => C_CAPS3,
      xf_start_o    => xf_start,
       xf_chain_o    => xf_chain,
       xf_clip_hold_o => xf_clip_hold, xf_clip_held_i => xf_clip_held,
       xf_clip_enable_i => C_XF_CLIP_ENABLE,
       xf_clip_base_o => xf_clip_base, xf_clip_len_o => xf_clip_len,
      xf_job_o      => xf_job,
      xf_out_o      => xf_out,
      xf_len_o      => xf_len,
      xf_busy_i     => xf_busy,
      xf_done_i     => xf_done,
      xf_err_i      => xf_err,
      xf_cnt_rd_o   => xf_cnt_rd,
      xf_cnt_a_o    => xf_cnt_a,
      xf_cnt_i      => xf_cnt);

  -- source select
  run_n <= '1' when list_c = '1' and (list_run = '1'
                    or (ev_c = '1' and unsigned(ev_vec_c(G_X_BITS-1 downto 0)) = 0)) else '0';

  run_p : process(core_clk_i)
  begin
    if rising_edge(core_clk_i) then
      if ev_c = '1' then
        list_run <= run_n;
      end if;
      if core_rst_i = '1' then
        list_run <= '0';
      end if;
    end if;
  end process run_p;

  ev_t        <= ev_c and not run_n;
  frame_1     <= frame_w and not frame_keep;
  ev_w        <= ev_c and run_n;
  done_c      <= done_w when list_run = '1' else done_t;
  done_line_c <= done_line_w when list_run = '1' else done_line_t;
  done_bank_c <= done_bank_w when list_run = '1' else done_bank_t;
  fill_abort  <= abort_w when list_run = '1' else abort_t;
  fill_max    <= max_w when list_run = '1' else max_t;
  lb_f_en     <= u_en when list_run = '1' else t_en;
  lb_f_we     <= u_we when list_run = '1' else t_we;
  lb_f_bank   <= u_bank when list_run = '1' else t_bank;
  lb_f_word   <= u_word when list_run = '1' else t_word;
  lb_f_mask   <= u_mask when list_run = '1' else t_mask;
  lb_f_data   <= u_data when list_run = '1' else t_data;

  diagnostics_g : if G_DIAGNOSTICS generate
  fill : entity work.sgpu_test_fill
    generic map (G_FILL_W => G_FILL_W, G_MAX_WIDTH => G_MAX_WIDTH, G_X_BITS => G_X_BITS,
                 G_NUM_RECT => G_NUM_RECT)
    port map (
      clk_i        => core_clk_i,
      rst_i        => core_rst_i,
      ev_i         => ev_t,
      ev_line_i    => unsigned(ev_vec_c(G_X_BITS-1 downto 0)),
      ev_bank_i    => ev_vec_c(G_X_BITS),
      width_i      => unsigned(st_vec_c(C_ST_VA-1 downto C_ST_HA)),
      rect_x_i     => rect_x,
      rect_y_i     => rect_y,
      rect_color_i => rect_color,
      rect_en_i    => rect_en,
      done_o       => done_t,
      done_line_o  => done_line_t,
      done_bank_o  => done_bank_t,
      clear_i      => clear_c,
      abort_o      => abort_t,
      max_clks_o   => max_t,
      lb_en_o      => t_en,
      lb_we_o      => t_we,
      lb_bank_o    => t_bank,
      lb_word_o    => t_word,
      lb_mask_o    => t_mask,
      lb_data_o    => t_data);
  else generate
    done_t      <= ev_t;
    done_line_t <= unsigned(ev_vec_c(G_X_BITS-1 downto 0));
    done_bank_t <= ev_vec_c(G_X_BITS);
    abort_t     <= (others => '0');
    max_t       <= (others => '0');
    t_en        <= '0';
    t_we        <= '0';
    t_bank      <= '0';
    t_word      <= (others => '0');
    t_mask      <= (others => '0');
    t_data      <= (others => '0');
  end generate diagnostics_g;

  -----------------------------------------------------------------------------
  -- display list path
  -----------------------------------------------------------------------------
  assert not G_ZFUNC or G_ZBUFFER
    report "G_ZFUNC requires G_ZBUFFER" severity failure;
  assert not G_COLOR_MASK or G_ZFUNC
    report "G_COLOR_MASK requires G_ZFUNC" severity failure;
  assert not G_LOGIC_OP or G_COLOR_MASK
    report "G_LOGIC_OP requires G_COLOR_MASK" severity failure;
  assert not G_SCISSOR or (G_HW_SETUP and G_COLOR_MASK)
    report "G_SCISSOR requires G_HW_SETUP and G_COLOR_MASK" severity failure;
  assert not G_STENCIL or G_COLOR_MASK
    report "G_STENCIL requires G_COLOR_MASK" severity failure;

  assert not G_FOUR_LINES or (G_SPLIT_COLOR and not G_DIAGNOSTICS)
    report "four-line mode requires split color RAM and disables diagnostic rectangles" severity failure;

  assert not G_COLOR_HOLD or G_SPLIT_COLOR
    report "G_COLOR_HOLD requires G_SPLIT_COLOR" severity failure;

  assert not G_PACK_TRI or (G_HW_INDEX and G_HW_SETUP)
    report "G_PACK_TRI requires G_HW_INDEX and G_HW_SETUP" severity failure;
  assert not G_PACK_FLAT or (G_PACK_TRI and G_ZBUFFER)
    report "G_PACK_FLAT requires G_PACK_TRI and G_ZBUFFER" severity failure;
  assert not G_LINE_SKIP or G_HW_SORT
    report "G_LINE_SKIP requires G_HW_SORT" severity failure;
  assert G_SETUP_STREAM = 0 or (G_HW_SETUP and not G_RECIP_PLANES)
    report "G_SETUP_STREAM requires G_HW_SETUP and not G_RECIP_PLANES" severity failure;

  fetch : entity work.sgpu_list_fetch
    generic map (G_ADDR_W => 32, G_DATA_W => G_LIST_DATA_W, G_BURST => 16, G_MAX_OUT => 4, G_DEPTH => 64,
                 G_HW_SETUP => G_HW_SETUP, G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD,
      G_BLEND_FULL => G_BLEND_FULL, G_ZFUNC => G_ZFUNC, G_COLOR_MASK => G_COLOR_MASK,
                 G_LOGIC_OP => G_LOGIC_OP, G_STENCIL => G_STENCIL, G_SCISSOR => G_SCISSOR,
                 G_TEXTURE => G_TEXTURE or G_PATTERN, G_POLY_OFFSET => G_POLY_OFFSET,
                 G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT,
                 G_LINE_SKIP => G_LINE_SKIP, G_LINES => G_V_ACTIVE, G_LT_BITS => C_LT_BITS)
    port map (
      clk_i         => core_clk_i,
      rst_i         => core_rst_i,
      list_next_i   => f_next,
      commit_i      => f_commit,
      commit_tab_i  => f_ctab,
      lt_we_i       => lt_we,
      lt_line_i     => lt_line,
      lt_start_i    => lt_start,
      skip_i        => skip_w,
      skip_next_i   => resize(skip_next, C_COORD_BITS),
      list_max_i    => list_max,
      list_active_o => list_active,
      pending_o     => f_pending,
      swap_o        => swap,
      frame_i       => frame_w,
      keep_i        => frame_keep,
      n_valid_o     => fe_valid,
      n_entry_o     => fe_entry,
      n_rd_i        => fe_rd,
      low_o         => fe_low,
      m_araddr_o    => fa_araddr,
      m_arlen_o     => fa_arlen,
      m_arsize_o    => m_axi_arsize,
      m_arburst_o   => m_axi_arburst,
      m_arcache_o   => m_axi_arcache,
      m_arprot_o    => m_axi_arprot,
      m_arvalid_o   => fa_arvalid,
      m_arready_i   => fa_arready,
      m_rdata_i     => fa_rdata,
      m_rresp_i     => fa_rresp,
      m_rlast_i     => fa_rlast,
      m_rvalid_i    => fa_rvalid,
      m_rready_o    => m_axi_rready,
      clear_i       => clear_c,
      entries_o     => list_entries,
      bursts_o      => list_bursts,
      rerr_o        => list_rerr,
      unsup_o       => list_unsup);

  fetch_port_g : if not G_XF_SHARE generate
    m_axi_araddr  <= fa_araddr;
    m_axi_arlen   <= fa_arlen;
    m_axi_arvalid <= fa_arvalid;
    fa_arready    <= m_axi_arready;
    fa_rdata      <= m_axi_rdata;
    fa_rresp      <= m_axi_rresp;
    fa_rlast      <= m_axi_rlast;
    fa_rvalid     <= m_axi_rvalid;
  else generate
    m_axi_araddr  <= (others => '0');
    m_axi_arlen   <= (others => '0');
    m_axi_arvalid <= '0';
    fa_rdata      <= m_xf_axi_rdata;
    fa_rresp      <= m_xf_axi_rresp;
    fa_rlast      <= m_xf_axi_rlast;
  end generate fetch_port_g;
  assert not G_XF_SHARE or (G_XF_PORT and G_LIST_DATA_W = 64 and not G_SORT_SLICE)
    report "G_XF_SHARE requires G_XF_PORT, G_LIST_DATA_W = 64 and not G_SORT_SLICE" severity failure;
  assert not G_XF_B_DYN or (G_HW_SORT and G_HW_XFORM and G_XF_SHARE and G_XF_B_OPEN > 1)
    report "G_XF_B_DYN requires G_XF_SHARE and G_XF_B_OPEN > 1" severity failure;

  no_xport_g : if not G_XF_PORT generate
    m_xf_axi_araddr <= (others => '0');
    m_xf_axi_arlen <= (others => '0');
    m_xf_axi_arsize <= "011";
    m_xf_axi_arburst <= "01";
    m_xf_axi_arcache <= "0011";
    m_xf_axi_arprot <= "000";
    m_xf_axi_arvalid <= '0';
    m_xf_axi_rready <= '1';
    m_xf_axi_awaddr <= (others => '0');
    m_xf_axi_awlen <= (others => '0');
    m_xf_axi_awsize <= "011";
    m_xf_axi_awburst <= "01";
    m_xf_axi_awcache <= "0011";
    m_xf_axi_awprot <= "000";
    m_xf_axi_awvalid <= '0';
    m_xf_axi_wdata <= (others => '0');
    m_xf_axi_wstrb <= (others => '1');
    m_xf_axi_wlast <= '0';
    m_xf_axi_wvalid <= '0';
    m_xf_axi_bready <= '1';
  end generate no_xport_g;
  assert not G_XF_PORT or (G_HW_XFORM and G_HW_SORT)
    report "G_XF_PORT requires G_HW_XFORM and G_HW_SORT" severity failure;

  -----------------------------------------------------------------------------
  -- Hardware list sort (G_HW_SORT): sgpu_list_sort reads the unsorted list,
  -- writes the sorted list and then commits it to the list fetcher, as a
  -- write of LIST_NEXT and COMMIT. It starts only without a pending commit
  -- (hold_i), thus it never writes the list of a pending swap. While a sort
  -- is pending or busy, the registers show a pending commit.
  -----------------------------------------------------------------------------
  sort_g : if G_HW_SORT generate
    -- the AXI master of the sort (sm_*): to m_sort_axi_*, or with G_HW_XFORM through the bus switch below
    -- G_SORT_SLICE: the R and W channels of m_sort_axi_* go through a register slice each (sr_*,
    -- sw_*): the pins of the PS (HP port) then have only flip flops on the side of the SGPU. One clock
    -- more latency for each read beat and write beat, the same rate (the unit and the sort wait for
    -- read data: a job takes about 0.5 % more clocks). A master counts its responses itself, so the
    -- bus switch below sees the slices as a part of the port. Without the generic: wires.
    signal sr_rdata : std_logic_vector(63 downto 0);
    signal sr_rresp : std_logic_vector(1 downto 0);
    signal sr_rlast, sr_rvalid, sr_rready : std_logic;
    signal sw_wdata : std_logic_vector(63 downto 0);
    signal sw_wstrb : std_logic_vector(7 downto 0);
    signal sw_wlast, sw_wvalid, sw_wready : std_logic;
    signal sr_s, sr_m : std_logic_vector(66 downto 0);
    signal sw_s, sw_m : std_logic_vector(72 downto 0);
    signal sm_araddr, sm_awaddr : std_logic_vector(31 downto 0);
    signal sm_arlen, sm_awlen : std_logic_vector(7 downto 0);
    signal sm_arsize, sm_awsize, sm_arprot, sm_awprot : std_logic_vector(2 downto 0);
    signal sm_arburst, sm_awburst : std_logic_vector(1 downto 0);
    signal sm_arcache, sm_awcache : std_logic_vector(3 downto 0);
    signal sm_arvalid, sm_arready, sm_rvalid, sm_rready, sm_awvalid, sm_awready : std_logic;
    signal sm_wlast, sm_wvalid, sm_wready, sm_bvalid, sm_bready : std_logic;
    signal sm_wdata : std_logic_vector(63 downto 0);
    signal sm_wstrb : std_logic_vector(7 downto 0);
    signal s_start, s_hold : std_logic;
  begin
    sort : entity work.sgpu_list_sort
      generic map (G_ADDR_W => 32, G_LINES => G_V_ACTIVE, G_BURST => 16, G_MAX_OUT => 4, G_MAX_WR => 16,
                   G_FIFO => 64, G_INDEX => G_HW_INDEX, G_BOUND_OUTPUT => true,
                   G_VC_LINES => 512, G_LQ => 16, G_FILLS => 8, G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT,
                   G_LT_BITS => C_LT_BITS)
      port map (
        clk_i         => core_clk_i,
        rst_i         => core_rst_i,
        start_i       => s_start,
        src_i         => r_sort_src,
        dst_i         => r_sort_dst,
        tmp_i         => r_sort_tmp,
        len_i         => r_sort_len,
        hold_i        => s_hold,
        active_i      => list_active,
        busy_o        => s_busy,
        pend_o        => s_pend,
        commit_o      => s_commit,
        commit_addr_o => s_addr,
        lt_we_o       => lt_we,
        lt_line_o     => lt_line,
        lt_start_o    => lt_start,
        lt_ok_o       => lt_ok,
        units_o       => s_units,
        drop_o        => s_drop,
        err_o         => s_err,
        pass3_o       => s_pass3,
        refused_o     => s_refused,
        clks_o        => s_clks,
        vb_base_i     => vb_base,
        vb_limit_i    => vb_limit,
        idx_in_o      => ix_in,
        idx_miss_o    => ix_miss,
        idx_err_o     => ix_err,
        idx_wait_o    => ix_wait,
        m_araddr_o    => sm_araddr,
        m_arlen_o     => sm_arlen,
        m_arsize_o    => sm_arsize,
        m_arburst_o   => sm_arburst,
        m_arcache_o   => sm_arcache,
        m_arprot_o    => sm_arprot,
        m_arvalid_o   => sm_arvalid,
        m_arready_i   => sm_arready,
        m_rdata_i     => sr_rdata,
        m_rresp_i     => sr_rresp,
        m_rlast_i     => sr_rlast,
        m_rvalid_i    => sm_rvalid,
        m_rready_o    => sm_rready,
        m_awaddr_o    => sm_awaddr,
        m_awlen_o     => sm_awlen,
        m_awsize_o    => sm_awsize,
        m_awburst_o   => sm_awburst,
        m_awcache_o   => sm_awcache,
        m_awprot_o    => sm_awprot,
        m_awvalid_o   => sm_awvalid,
        m_awready_i   => sm_awready,
        m_wdata_o     => sm_wdata,
        m_wstrb_o     => sm_wstrb,
        m_wlast_o     => sm_wlast,
        m_wvalid_o    => sm_wvalid,
        m_wready_i    => sm_wready,
        m_bresp_i     => m_sort_axi_bresp,
        m_bvalid_i    => sm_bvalid,
        m_bready_o    => sm_bready);
    slice_g : if G_SORT_SLICE generate
      r_slice : entity work.sgpu_reg_slice
        generic map (G_WIDTH => 67)
        port map (clk_i => core_clk_i, rst_i => core_rst_i,
                  s_valid_i => m_sort_axi_rvalid, s_data_i => sr_s, s_ready_o => m_sort_axi_rready,
                  m_valid_o => sr_rvalid, m_data_o => sr_m, m_ready_i => sr_rready);
      sr_s     <= m_sort_axi_rlast & m_sort_axi_rresp & m_sort_axi_rdata;
      sr_rdata <= sr_m(63 downto 0);
      sr_rresp <= sr_m(65 downto 64);
      sr_rlast <= sr_m(66);
      w_slice : entity work.sgpu_reg_slice
        generic map (G_WIDTH => 73)
        port map (clk_i => core_clk_i, rst_i => core_rst_i,
                  s_valid_i => sw_wvalid, s_data_i => sw_s, s_ready_o => sw_wready,
                  m_valid_o => m_sort_axi_wvalid, m_data_o => sw_m, m_ready_i => m_sort_axi_wready);
      sw_s             <= sw_wlast & sw_wstrb & sw_wdata;
      m_sort_axi_wdata <= sw_m(63 downto 0);
      m_sort_axi_wstrb <= sw_m(71 downto 64);
      m_sort_axi_wlast <= sw_m(72);
    else generate
      sr_rdata          <= m_sort_axi_rdata;
      sr_rresp          <= m_sort_axi_rresp;
      sr_rlast          <= m_sort_axi_rlast;
      sr_rvalid         <= m_sort_axi_rvalid;
      m_sort_axi_rready <= sr_rready;
      m_sort_axi_wdata  <= sw_wdata;
      m_sort_axi_wstrb  <= sw_wstrb;
      m_sort_axi_wlast  <= sw_wlast;
      m_sort_axi_wvalid <= sw_wvalid;
      sw_wready         <= m_sort_axi_wready;
    end generate slice_g;
    f_commit <= r_commit or s_commit;
    f_next   <= s_addr when s_commit = '1' else list_next;
    f_ctab   <= s_commit and lt_ok;
    -- s_commit, xf_chain_o: the clock between busy and the pending flag of the next stage
    pending  <= f_pending or s_busy or s_pend or xf_busy or s_commit or xf_chain_o;

    no_xf_g : if not G_HW_XFORM generate
      s_units_r <= s_units;
      s_start <= r_sort_start;
      s_hold  <= f_pending;
      m_sort_axi_araddr  <= sm_araddr;
      m_sort_axi_arlen   <= sm_arlen;
      m_sort_axi_arsize  <= sm_arsize;
      m_sort_axi_arburst <= sm_arburst;
      m_sort_axi_arcache <= sm_arcache;
      m_sort_axi_arprot  <= sm_arprot;
      m_sort_axi_arvalid <= sm_arvalid;
      sm_arready         <= m_sort_axi_arready;
      sm_rvalid          <= sr_rvalid;
      sr_rready          <= sm_rready;
      m_sort_axi_awaddr  <= sm_awaddr;
      m_sort_axi_awlen   <= sm_awlen;
      m_sort_axi_awsize  <= sm_awsize;
      m_sort_axi_awburst <= sm_awburst;
      m_sort_axi_awcache <= sm_awcache;
      m_sort_axi_awprot  <= sm_awprot;
      m_sort_axi_awvalid <= sm_awvalid;
      sm_awready         <= m_sort_axi_awready;
      sw_wdata           <= sm_wdata;
      sw_wstrb           <= sm_wstrb;
      sw_wlast           <= sm_wlast;
      sw_wvalid          <= sm_wvalid;
      sm_wready          <= sw_wready;
      sm_bvalid          <= m_sort_axi_bvalid;
      m_sort_axi_bready  <= sm_bready;
    end generate no_xf_g;

    ---------------------------------------------------------------------------
    -- Transform and light unit (G_HW_XFORM, doc/ARCHITECTURE.md section
    -- 7.10): sgpu_xf_seq shares the AXI master of the sort. The unit asks
    -- for the bus (xf_req); the sort holds a pending start (hold_i) while
    -- the unit asks, and the switch gives the bus to the unit (xf_own) when
    -- the request is 2 clocks old and the sort is idle (the sort is idle
    -- only after its last write response). With G_XF_PORT: no switch, the
    -- unit always has its own port. The unit drops the request after
    -- its last response; then the bus goes back to the sort, and with chain
    -- the unit starts the sort (xf_chain_o, the SORT_* registers).
    ---------------------------------------------------------------------------
    xf_g : if G_HW_XFORM generate
      signal xm_araddr, xm_awaddr : std_logic_vector(31 downto 0);
      signal xm_arlen, xm_awlen : std_logic_vector(7 downto 0);
      signal xm_arsize, xm_awsize, xm_arprot, xm_awprot : std_logic_vector(2 downto 0);
      signal xm_arburst, xm_awburst : std_logic_vector(1 downto 0);
      signal xm_arcache, xm_awcache : std_logic_vector(3 downto 0);
      signal xm_arvalid, xm_arready, xm_rvalid, xm_rready, xm_awvalid, xm_awready : std_logic;
      signal xm_wlast, xm_wvalid, xm_wready, xm_bvalid, xm_bready : std_logic;
      signal xm_wdata : std_logic_vector(63 downto 0);
      signal xm_wstrb : std_logic_vector(7 downto 0);
      signal xs_rdata : std_logic_vector(63 downto 0);
      signal xs_rresp, xs_bresp : std_logic_vector(1 downto 0);
      signal xs_rlast : std_logic;
      signal xr_valid : std_logic;   -- read data of the unit at its own port (G_XF_PORT)
    begin
      xf : entity work.sgpu_xf_seq
        generic map (G_COORD_W => G_XF_COORD_W, G_LIGHTS => G_XF_LIGHTS, G_LIGHT_V => G_XF_LIGHT_V,
                     G_TWO_SIDE => G_XF_TWO_SIDE,
                     G_CLIPLIST => G_XF_CLIPLIST, G_MULS => G_XF_MULS, G_LMULS => G_XF_LMULS,
                     G_VSTORE_LOG2 => f_clog2(G_XF_VSTORE), G_PROFILE => G_XF_PROFILE,
                     G_SHARE_MUL => G_XF_SHARE_MUL, G_VALPHA => G_XF_VALPHA, G_VPIPE => G_XF_VPIPE, G_LPIPE => G_XF_LPIPE,
                     G_LFAST => G_XF_LFAST, G_LTAIL => G_XF_LTAIL, G_LQUEUE => G_XF_LQUEUE, G_LAHEAD => G_XF_LAHEAD, G_FCHASE => G_XF_FCHASE,
                     G_DPIPE => G_XF_DPIPE,
                     G_ZFUNC => G_ZFUNC, G_ALPHA_TEST => G_XF_ALPHA_TEST, G_CLIPX => G_XF_CLIPX,
                     G_LIGHT_SPEC => G_XF_LIGHT_SPEC, G_LIGHT_FULL => G_XF_LIGHT_FULL,
                     G_RASTER => G_XF_RASTER, G_FOG => G_XF_FOG, G_FOG_EXP => G_XF_FOG_EXP,
                     G_POFS => G_XF_RASTER and G_HW_SETUP and G_ZBUFFER and G_POLY_OFFSET, G_COPY => G_XF_COPY,
                     G_PACK_FLAT => G_PACK_FLAT, G_WMERGE => G_XF_WMERGE)
        port map (
          clk_i => core_clk_i, rst_i => core_rst_i, start_i => xf_start, chain_i => xf_chain, job_i => xf_job,
           out_i => xf_out, out_len_i => xf_len, busy_o => xf_busy, done_o => xf_done, chain_o => xf_chain_o,
           clip_base_i => xf_clip_base, clip_len_i => xf_clip_len,
           clip_hold_i => xf_clip_hold, clip_held_o => xf_clip_held,
          axi_err_o => xf_err, cnt_rd_i => xf_cnt_rd, cnt_a_i => xf_cnt_a, cnt_o => xf_cnt, req_o => xf_req, grant_i => xf_own,
          m_araddr_o => xm_araddr, m_arlen_o => xm_arlen, m_arsize_o => xm_arsize, m_arburst_o => xm_arburst,
          m_arcache_o => xm_arcache, m_arprot_o => xm_arprot, m_arvalid_o => xm_arvalid,
          m_arready_i => xm_arready, m_rdata_i => xs_rdata, m_rresp_i => xs_rresp,
          m_rlast_i => xs_rlast, m_rvalid_i => xm_rvalid, m_rready_o => xm_rready,
          m_awaddr_o => xm_awaddr, m_awlen_o => xm_awlen, m_awsize_o => xm_awsize, m_awburst_o => xm_awburst,
          m_awcache_o => xm_awcache, m_awprot_o => xm_awprot, m_awvalid_o => xm_awvalid,
          m_awready_i => xm_awready, m_wdata_o => xm_wdata, m_wstrb_o => xm_wstrb, m_wlast_o => xm_wlast,
          m_wvalid_o => xm_wvalid, m_wready_i => xm_wready, m_bresp_i => xs_bresp,
          m_bvalid_i => xm_bvalid, m_bready_o => xm_bready);

      bus_g : if not G_XF_PORT generate
      own_p : process(core_clk_i)
      begin
        if rising_edge(core_clk_i) then
          xf_req_d <= xf_req;
          if xf_own = '0' and xf_req = '1' and xf_req_d = '1' and s_busy = '0' then
            xf_own <= '1';
          elsif xf_own = '1' and xf_req = '0' then
            xf_own <= '0';
          end if;
          if core_rst_i = '1' then
            xf_own   <= '0';
            xf_req_d <= '0';
          end if;
        end if;
      end process own_p;

      s_hold  <= f_pending or xf_req or xf_own;
      s_units_r <= s_units;

      m_sort_axi_araddr  <= xm_araddr when xf_own = '1' else sm_araddr;
      m_sort_axi_arlen   <= xm_arlen when xf_own = '1' else sm_arlen;
      m_sort_axi_arsize  <= xm_arsize when xf_own = '1' else sm_arsize;
      m_sort_axi_arburst <= xm_arburst when xf_own = '1' else sm_arburst;
      m_sort_axi_arcache <= xm_arcache when xf_own = '1' else sm_arcache;
      m_sort_axi_arprot  <= xm_arprot when xf_own = '1' else sm_arprot;
      m_sort_axi_arvalid <= xm_arvalid when xf_own = '1' else sm_arvalid;
      sr_rready          <= xm_rready when xf_own = '1' else sm_rready;
      m_sort_axi_awaddr  <= xm_awaddr when xf_own = '1' else sm_awaddr;
      m_sort_axi_awlen   <= xm_awlen when xf_own = '1' else sm_awlen;
      m_sort_axi_awsize  <= xm_awsize when xf_own = '1' else sm_awsize;
      m_sort_axi_awburst <= xm_awburst when xf_own = '1' else sm_awburst;
      m_sort_axi_awcache <= xm_awcache when xf_own = '1' else sm_awcache;
      m_sort_axi_awprot  <= xm_awprot when xf_own = '1' else sm_awprot;
      m_sort_axi_awvalid <= xm_awvalid when xf_own = '1' else sm_awvalid;
      sw_wdata           <= xm_wdata when xf_own = '1' else sm_wdata;
      sw_wstrb           <= xm_wstrb when xf_own = '1' else sm_wstrb;
      sw_wlast           <= xm_wlast when xf_own = '1' else sm_wlast;
      sw_wvalid          <= xm_wvalid when xf_own = '1' else sm_wvalid;
      m_sort_axi_bready  <= xm_bready when xf_own = '1' else sm_bready;
      xm_arready <= m_sort_axi_arready and xf_own;
      xm_rvalid  <= sr_rvalid and xf_own;
      xm_awready <= m_sort_axi_awready and xf_own;
      xm_wready  <= sw_wready and xf_own;
      xm_bvalid  <= m_sort_axi_bvalid and xf_own;
      sm_arready <= m_sort_axi_arready and not xf_own;
      sm_rvalid  <= sr_rvalid and not xf_own;
      sm_awready <= m_sort_axi_awready and not xf_own;
      sm_wready  <= sw_wready and not xf_own;
      sm_bvalid  <= m_sort_axi_bvalid and not xf_own;
      xs_rdata   <= sr_rdata;
      xs_rresp   <= sr_rresp;
      xs_rlast   <= sr_rlast;
      xs_bresp   <= m_sort_axi_bresp;
      else generate
        -- own port of the unit: it has its bus always; the sort waits only for the fetcher. A chain while the sort
        -- still works on the frame before stays pending in the sort, which takes the SORT_* registers at its start
        own_p : process(core_clk_i)
        begin
          if rising_edge(core_clk_i) then
            xf_own <= xf_req and not core_rst_i;
          end if;
        end process own_p;
        s_hold <= f_pending;
        m_sort_axi_araddr <= sm_araddr;
        m_sort_axi_arlen <= sm_arlen;
        m_sort_axi_arsize <= sm_arsize;
        m_sort_axi_arburst <= sm_arburst;
        m_sort_axi_arcache <= sm_arcache;
        m_sort_axi_arprot <= sm_arprot;
        m_sort_axi_arvalid <= sm_arvalid;
        m_sort_axi_awaddr <= sm_awaddr;
        m_sort_axi_awlen <= sm_awlen;
        m_sort_axi_awsize <= sm_awsize;
        m_sort_axi_awburst <= sm_awburst;
        m_sort_axi_awcache <= sm_awcache;
        m_sort_axi_awprot <= sm_awprot;
        m_sort_axi_awvalid <= sm_awvalid;
        m_sort_axi_bready <= sm_bready;
        sr_rready  <= sm_rready;
        sw_wdata   <= sm_wdata;
        sw_wstrb   <= sm_wstrb;
        sw_wlast   <= sm_wlast;
        sw_wvalid  <= sm_wvalid;
        sm_arready <= m_sort_axi_arready;
        sm_rvalid  <= sr_rvalid;
        sm_awready <= m_sort_axi_awready;
        sm_wready  <= sw_wready;
        sm_bvalid  <= m_sort_axi_bvalid;
        m_xf_axi_arsize <= xm_arsize;
        m_xf_axi_arburst <= xm_arburst;
        m_xf_axi_arcache <= xm_arcache;
        m_xf_axi_arprot <= xm_arprot;
        m_xf_axi_awaddr <= xm_awaddr;
        m_xf_axi_awlen <= xm_awlen;
        m_xf_axi_awsize <= xm_awsize;
        m_xf_axi_awburst <= xm_awburst;
        m_xf_axi_awcache <= xm_awcache;
        m_xf_axi_awprot <= xm_awprot;
        m_xf_axi_awvalid <= xm_awvalid;
        m_xf_axi_bready <= xm_bready;
        xm_awready <= m_xf_axi_awready;
        xm_bvalid  <= m_xf_axi_bvalid;
        xs_bresp   <= m_xf_axi_bresp;
        -- the read address and valid of the read data: of the unit alone, or shared with the list fetcher (the
        -- size, burst, cache and prot values of both are the same constants)
        share_g : if G_XF_SHARE generate
          share : entity work.sgpu_axi_rd_share
            generic map (G_B_OPEN => G_XF_B_OPEN, G_B_DYN => G_XF_B_DYN)
            port map (
              clk_i => core_clk_i, rst_i => core_rst_i,
              a_araddr_i => fa_araddr, a_arlen_i => fa_arlen, a_arvalid_i => fa_arvalid,
              a_arready_o => fa_arready, a_rvalid_o => fa_rvalid, a_low_i => fe_low,
              b_araddr_i => xm_araddr, b_arlen_i => xm_arlen, b_arvalid_i => xm_arvalid,
              b_arready_o => xm_arready, b_rvalid_o => xr_valid,
              m_araddr_o => m_xf_axi_araddr, m_arlen_o => m_xf_axi_arlen, m_arvalid_o => m_xf_axi_arvalid,
              m_arready_i => m_xf_axi_arready, m_rlast_i => m_xf_axi_rlast, m_rvalid_i => m_xf_axi_rvalid);
        else generate
          m_xf_axi_araddr  <= xm_araddr;
          m_xf_axi_arlen   <= xm_arlen;
          m_xf_axi_arvalid <= xm_arvalid;
          xm_arready       <= m_xf_axi_arready;
          xr_valid         <= m_xf_axi_rvalid;
        end generate share_g;
        -- the same register slices as at the port of the sort (G_SORT_SLICE)
        xslice_g : if G_SORT_SLICE generate
          signal xr_s, xr_m : std_logic_vector(66 downto 0);
          signal xw_s, xw_m : std_logic_vector(72 downto 0);
        begin
          r_slice : entity work.sgpu_reg_slice
            generic map (G_WIDTH => 67)
            port map (clk_i => core_clk_i, rst_i => core_rst_i,
                      s_valid_i => xr_valid, s_data_i => xr_s, s_ready_o => m_xf_axi_rready,
                      m_valid_o => xm_rvalid, m_data_o => xr_m, m_ready_i => xm_rready);
          xr_s     <= m_xf_axi_rlast & m_xf_axi_rresp & m_xf_axi_rdata;
          xs_rdata <= xr_m(63 downto 0);
          xs_rresp <= xr_m(65 downto 64);
          xs_rlast <= xr_m(66);
          w_slice : entity work.sgpu_reg_slice
            generic map (G_WIDTH => 73)
            port map (clk_i => core_clk_i, rst_i => core_rst_i,
                      s_valid_i => xm_wvalid, s_data_i => xw_s, s_ready_o => xm_wready,
                      m_valid_o => m_xf_axi_wvalid, m_data_o => xw_m, m_ready_i => m_xf_axi_wready);
          xw_s           <= xm_wlast & xm_wstrb & xm_wdata;
          m_xf_axi_wdata <= xw_m(63 downto 0);
          m_xf_axi_wstrb <= xw_m(71 downto 64);
          m_xf_axi_wlast <= xw_m(72);
        else generate
          xs_rdata        <= m_xf_axi_rdata;
          xs_rresp        <= m_xf_axi_rresp;
          xs_rlast        <= m_xf_axi_rlast;
          xm_rvalid       <= xr_valid;
          m_xf_axi_rready <= xm_rready;
          m_xf_axi_wdata  <= xm_wdata;
          m_xf_axi_wstrb  <= xm_wstrb;
          m_xf_axi_wlast  <= xm_wlast;
          m_xf_axi_wvalid <= xm_wvalid;
          xm_wready       <= m_xf_axi_wready;
        end generate xslice_g;

        -- sticky status (SORT_CTRL bits 5:4, cleared with the counters): a sort of a frame before can end
        -- or be refused while the registers already show the next one
        sticky_p : process(core_clk_i)
        begin
          if rising_edge(core_clk_i) then
            s_ref_d <= s_refused;
            s_busy_d <= s_busy;
            if s_busy_d = '1' and s_busy = '0' then
              s_units_r <= s_units;                   -- the next sort can start at once
            end if;
            if s_refused = '1' and s_ref_d = '0' then
              s_stk(0) <= '1';                        -- a sort was refused
            end if;
            if s_start = '1' and s_pend = '1' then
              s_stk(1) <= '1';                        -- a start while a start was pending: one sort is lost
            end if;
            if core_rst_i = '1' or clear_c = '1' then
              s_stk <= "00";
            end if;
          end if;
        end process sticky_p;
      end generate bus_g;
      s_start <= r_sort_start or xf_chain_o;
    end generate xf_g;
  else generate
    f_commit <= r_commit;
    f_next   <= list_next;
    f_ctab   <= '0';
    pending  <= f_pending;
    m_sort_axi_araddr  <= (others => '0');
    m_sort_axi_arlen   <= (others => '0');
    m_sort_axi_arsize  <= "011";
    m_sort_axi_arburst <= "01";
    m_sort_axi_arcache <= "0011";
    m_sort_axi_arprot  <= "000";
    m_sort_axi_arvalid <= '0';
    m_sort_axi_rready  <= '1';
    m_sort_axi_awaddr  <= (others => '0');
    m_sort_axi_awlen   <= (others => '0');
    m_sort_axi_awsize  <= "011";
    m_sort_axi_awburst <= "01";
    m_sort_axi_awcache <= "0011";
    m_sort_axi_awprot  <= "000";
    m_sort_axi_awvalid <= '0';
    m_sort_axi_wdata   <= (others => '0');
    m_sort_axi_wstrb   <= (others => '1');
    m_sort_axi_wlast   <= '0';
    m_sort_axi_wvalid  <= '0';
    m_sort_axi_bready  <= '1';
  end generate sort_g;
  s_stat <= std_logic_vector(s_err) & "00" & s_stk & s_refused & s_pass3 & s_pend & s_busy;

  -----------------------------------------------------------------------------
  -- Triangle setup (G_HW_SETUP): the entries go from the list fetcher
  -- (fe_*) through sgpu_tri_setup to the line walker (wk_*), with the same
  -- handshake (valid, entry, rd). A TRI entry becomes a TRAP entry (with the
  -- switch unit if necessary, and with the Z and G planes of its Z and G
  -- units). Without the option, the entries go directly
  -- to the line walker; the list fetcher drops TRI entries (LIST_UNSUP).
  -----------------------------------------------------------------------------
  hw_setup_g : if G_HW_SETUP generate
    stream_g : if G_SETUP_STREAM > 0 generate
      setup : entity work.sgpu_tri_setup_stream
      generic map (G_UNITS => C_UNITS, G_X_BITS => G_X_BITS, G_WIDTH => G_H_ACTIVE,
                   G_HEIGHT => G_V_ACTIVE, G_DEPTH => 256, G_ZBUFFER => G_ZBUFFER,
                   G_GOURAUD => G_GOURAUD, G_WALK_MASK => true, G_BLEND_FULL => G_BLEND_FULL, G_ZFUNC => G_ZFUNC,
                   G_COLOR_MASK => G_COLOR_MASK, G_LOGIC_OP => G_LOGIC_OP,
                   G_SCISSOR => G_SCISSOR, G_STENCIL => G_STENCIL, G_TEXTURE => G_TEXTURE or G_PATTERN,
                   G_POLY_OFFSET => G_POLY_OFFSET, G_PLANE_DIV => G_SETUP_STREAM,
                   G_STRIPS => C_STRIPS)
      port map (
        clk_i     => core_clk_i,
        rst_i     => core_rst_i,
        win_lo_i  => win_lo,
        win_hi_i  => win_hi,
        frame_i   => frame_w,
        i_valid_i => fe_valid,
        i_entry_i => fe_entry,
        i_rd_o    => fe_rd,
        o_valid_o => wk_valid,
        o_entry_o => wk_entry,
        o_rd_i    => wk_rd,
        busy_o    => open,
        clear_i   => clear_c,
        tri_o     => tri_in,
        drop_o    => tri_drop,
        y0err_o   => tri_y0err);
    else generate
      setup : entity work.sgpu_tri_setup
      generic map (G_UNITS => C_UNITS, G_X_BITS => G_X_BITS, G_WIDTH => G_H_ACTIVE,
                   G_HEIGHT => G_V_ACTIVE, G_DEPTH => 256, G_ZBUFFER => G_ZBUFFER,
                   G_GOURAUD => G_GOURAUD, G_WALK_MASK => true,
                   G_RECIP_PLANES => G_RECIP_PLANES, G_BLEND_FULL => G_BLEND_FULL, G_ZFUNC => G_ZFUNC,
                   G_COLOR_MASK => G_COLOR_MASK, G_LOGIC_OP => G_LOGIC_OP,
                   G_SCISSOR => G_SCISSOR, G_STENCIL => G_STENCIL, G_TEXTURE => G_TEXTURE or G_PATTERN,
                   G_SETUP_FAST => G_SETUP_FAST, G_POLY_OFFSET => G_POLY_OFFSET)
      port map (
        clk_i     => core_clk_i,
        rst_i     => core_rst_i,
        frame_i   => frame_w,
        i_valid_i => fe_valid,
        i_entry_i => fe_entry,
        i_rd_o    => fe_rd,
        o_valid_o => wk_valid,
        o_entry_o => wk_entry,
        o_rd_i    => wk_rd,
        busy_o    => open,
        clear_i   => clear_c,
        tri_o     => tri_in,
        drop_o    => tri_drop,
        y0err_o   => tri_y0err);
    end generate stream_g;
  else generate
    tri_in    <= (others => '0');
    tri_drop  <= (others => '0');
    tri_y0err <= (others => '0');
    wk_valid <= fe_valid;
    wk_entry <= fe_entry;
    fe_rd    <= wk_rd;
  end generate hw_setup_g;

  walker : entity work.sgpu_line_walker
    generic map (G_MAX_WIDTH => G_MAX_WIDTH, G_X_BITS => G_X_BITS, G_MAX_ACTIVE => G_MAX_ACTIVE,
                 G_SPAN_DEPTH => 16 + 16 * f_b2n(C_PL), G_FILL_W => G_FILL_W,
                 G_HW_SETUP => G_HW_SETUP, G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD,
                 G_PLANE_POOL => G_PLANE_POOL, G_GOURAUD_POOL => G_GOURAUD_POOL,
                 G_BLEND_FULL => G_BLEND_FULL, G_ZFUNC => G_ZFUNC, G_FOUR_LINES => G_FOUR_LINES,
                 G_COLOR_MASK => G_COLOR_MASK, G_LOGIC_OP => G_LOGIC_OP,
                 G_SCISSOR => G_SCISSOR, G_STENCIL => G_STENCIL, G_TEXTURE => G_TEXTURE or G_PATTERN,
                 G_LATE_LIMIT => G_LATE_LIMIT, G_LINE_SKIP => G_LINE_SKIP, G_LANE_HAZ => G_LANE_HAZ,
                 G_FAST_CLEAR => G_FAST_CLEAR, G_STRIPS => C_STRIPS)
    port map (
      limit_i      => walk_limit,
      skip_en_i    => line_skip,
      late_skip_i  => late_skip,
      lim_off_i    => wb_nolim,
      skip_o       => skip_w,
      skip_next_o  => skip_next,
      clk_i        => core_clk_i,
      rst_i        => core_rst_i,
      ev_i         => ev_w,
      ev_line_i    => unsigned(ev_vec_c(G_X_BITS-1 downto 0)),
      ev_bank_i    => ev_vec_c(G_X_BITS),
      width_i      => unsigned(st_vec_c(C_ST_VA-1 downto C_ST_HA)),
      done_o       => done_w,
      done_line_o  => done_line_w,
      done_bank_o  => done_bank_w,
      frame_o      => frame_w,
      frame_keep_o => frame_keep,
      strip_w_i    => unsigned(wb_strip_c(5 downto 0)),
      line_clks_i  => wb_line,
      late_o       => wb_late,
      win_lo_o     => win_lo,
      win_hi_o     => win_hi,
      n_valid_i    => wk_valid,
      n_entry_i    => wk_entry,
      n_rd_o       => wk_rd,
      f_valid_o    => f_valid,
      f_ready_i    => f_ready,
      f_x0_o       => f_x0,
      f_x1_o       => f_x1,
      f_fmask_o    => f_fmask,
      f_full_o     => f_full,
      f_color_o    => f_color,
      f_bank_o     => f_bank,
      f_flush_o    => f_flush,
      f_idle_i     => f_idle,
      f_z_o        => f_z,
      f_zw_o       => f_zw,
      f_g_o        => f_g,
      f_p_o        => f_p,
      f_dp_o       => f_dp,
      f_lend_o     => f_lend,
      clear_i      => clear_c,
      abort_o      => abort_w,
      max_clks_o   => max_w,
      spans_o      => walk_spans,
      drop_o       => walk_drop,
      active_max_o => walk_amax,
      f_blend_code_o => f_blend_code, f_zfunc_o => f_zfunc,
      f_preserve_o => f_preserve,
      f_logic_o => f_logic,
      f_stencil_o => f_stencil,
      f_tex_o => f_tex,
      ev_bank_hi_i => ev_hi_c, done_bank_hi_o => done_hi_w, f_bank_hi_o => fill_hi,
      done_ready_i => done_ready_c);

  -- codes 1 .. 72 select the factors, 0 and 73 .. 127 the premultiplied operation
  f_blend_enabled <= '1' when G_BLEND_FULL and f_blend_code /= 0 and f_blend_code <= 72 else '0';

  fill_unit : entity work.sgpu_fill_unit
    generic map (G_FILL_W => G_FILL_W, G_MAX_WIDTH => G_MAX_WIDTH, G_X_BITS => G_X_BITS,
                 G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD, G_Z_FORWARD => G_Z_FORWARD,
                 G_BLEND_FULL => G_BLEND_FULL, G_ZFUNC => G_ZFUNC, G_Z_FORWARD_2 => G_Z_FORWARD_2,
                 G_COLOR_MASK => G_COLOR_MASK, G_LOGIC_OP => G_LOGIC_OP,
                 G_STENCIL => G_STENCIL, G_TEXTURE => G_TEXTURE, G_STENCIL_BITS => G_STENCIL_BITS,
                 G_LB_QREG => G_LB_QREG, G_LANE_HAZ => G_LANE_HAZ,
                 G_TEX_W_BITS => G_TEX_W_BITS, G_TEX_H_BITS => G_TEX_H_BITS, G_TEX_A4 => G_TEX_A4, G_PATTERN => G_PATTERN,
                 G_SPLIT_COLOR => G_SPLIT_COLOR, G_COLOR_HOLD => G_COLOR_HOLD, G_FAST_CLEAR => G_FAST_CLEAR)
    port map (
      clk_i     => core_clk_i,
      rst_i     => core_rst_i,
      flush_i   => f_flush,
      bank_i    => f_bank,
      s_valid_i => f_valid,
      s_ready_o => f_ready,
      s_x0_i    => f_x0,
      s_x1_i    => f_x1,
      s_fmask_i => f_fmask,
      s_full_i  => f_full,
      key_o     => u_key,
      s_color_i => f_color,
      s_z_i     => f_z,
      s_zw_i    => f_zw,
      s_g_i     => f_g,
      s_p_i     => f_p,
      s_dp_i    => f_dp,
      lend_i    => f_lend,
      idle_o    => f_idle,
      opaque_o  => fill_opaque,
      blend_o   => fill_blend,
      zfail_o   => z_fail,
      clear_i   => clear_c,
      lb_en_o   => u_en,
      lb_we_o   => u_we,
      lb_bank_o => u_bank,
      lb_word_o => u_word,
      lb_mask_o => u_mask,
      lb_data_o => u_data,
      lb_q_i    => lb_f_q,
      zr_bank_o => zr_bank,
      zr_word_o => zr_word,
      zr_q_i    => zr_q,
      zw_en_o   => zw_en,
      zw_bank_o => zw_bank,
      zw_word_o => zw_word,
      zw_d_o    => zw_d,
      s_blend_full_i => f_blend_enabled,
      s_src_factor_i => f_blend_src(f_blend_code),
      s_dst_factor_i => f_blend_dst(f_blend_code),
      s_zfunc_i => f_zfunc,
      s_preserve_i => f_preserve,
      s_logic_i => f_logic,
      s_stencil_i => f_stencil,
      s_tex_i => f_tex,
      tex_we_i => tex_we, tex_waddr_i => tex_waddr, tex_wdata_i => tex_wdata,
      st_tab_we_i => st_tab_we, st_tab_idx_i => st_tab_idx, st_tab_data_i => st_tab_data, st_tab_swap_i => swap,
      bank_hi_i => fill_hi, lb_bank_hi_o => write_hi,
      lb_read_o => color_read, lb_read_bank_o => color_read_bank,
      lb_read_bank_hi_o => color_read_hi, lb_read_word_o => color_read_word,
      pp_en_o => pp_en, pp_we_o => pp_we, pp_bank_o => pp_bank, pp_hi_o => pp_hi,
      pp_word_o => pp_word, pp_data_o => pp_data, pp_rpar_o => pp_rpar);

  -- Z lines (G_ZBUFFER)
  zbuf_g : if G_ZBUFFER generate
    zbuf : entity work.sgpu_zbuf
      generic map (G_FILL_W => G_FILL_W, G_MAX_WIDTH => G_MAX_WIDTH, G_PACKED => G_Z_PACKED)
      port map (
        clk_i    => core_clk_i,
        r_bank_i => zr_bank,
        r_word_i => zr_word,
        r_q_o    => zr_q,
        w_en_i   => zw_en,
        w_bank_i => zw_bank,
        w_word_i => zw_word,
        w_d_i    => zw_d);
  else generate
    zr_q <= (others => '1');
  end generate zbuf_g;

  tick : process(core_clk_i)
  begin
    if rising_edge(core_clk_i) then
      cfg_tick <= cfg_tick + 1;
    end if;
  end process tick;

  -----------------------------------------------------------------------------
  -- clock domain crossings
  -----------------------------------------------------------------------------
  cdc_cfg : entity work.cc_vector
    generic map (G_VEC_WIDTH => 4)
    port map (clkin_i => core_clk_i, clkout_i => vid_clk_i, vec_rdy_i => cfg_tick(5),
              vec_i => pattern_c & mode_c, vec_o => cfg_p, vec_val_o => open);

  ev_payload_p(G_X_BITS downto 0) <= ev_bank_p & std_logic_vector(ev_line_p);
  done_payload_c(G_X_BITS downto 0) <= done_bank_c & std_logic_vector(done_line_c);
  extended_line_id_g : if G_FOUR_LINES generate
    ev_payload_p(G_X_BITS+1) <= ev_hi_p;
    done_payload_c(G_X_BITS+1) <= done_hi_w when list_run = '1' else ev_hi_c;
    ev_hi_c <= ev_vec_c(G_X_BITS+1);
    done_hi_p <= done_vec_p(G_X_BITS+1);
  else generate
    ev_hi_c <= '0';
    done_hi_p <= '0';
  end generate extended_line_id_g;

  cdc_ev : entity work.cc_vector
    generic map (G_VEC_WIDTH => C_LINE_EVENT_W)
    port map (clkin_i => vid_clk_i, clkout_i => core_clk_i, vec_rdy_i => ev_p,
              vec_i => ev_payload_p, vec_o => ev_vec_c, vec_val_o => ev_c, src_ready_o => ev_ready_p);

  cdc_done : entity work.cc_vector
    generic map (G_VEC_WIDTH => C_DONE_W)
    port map (clkin_i => core_clk_i, clkout_i => vid_clk_i, vec_rdy_i => done_c,
              vec_i => done_payload_c, vec_o => done_vec_p,
              vec_val_o => done_val_p, src_ready_o => done_ready_c);

  cdc_status : entity work.cc_vector
    generic map (G_VEC_WIDTH => C_ST_BITS)
    port map (clkin_i => vid_clk_i, clkout_i => core_clk_i, vec_rdy_i => st_val_p,
              vec_i => crc_out_p & crc_in_p & std_logic_vector(line_miss_p)
                       & std_logic_vector(frame_cnt_p) & std_logic_vector(frame_clks_p)
                       & std_logic_vector(h_total_p) & std_logic_vector(v_active_p)
                       & std_logic_vector(h_active_p),
              vec_o => st_vec_c, vec_val_o => st_val_c);

  -----------------------------------------------------------------------------
  -- line buffer
  -----------------------------------------------------------------------------
  lb : entity work.sgpu_line_buffer
    generic map (G_PPC => G_PPC, G_FILL_W => G_FILL_W, G_MAX_WIDTH => G_MAX_WIDTH, G_X_BITS => G_X_BITS,
                 G_SPLIT_COLOR => G_SPLIT_COLOR, G_FOUR_LINES => G_FOUR_LINES,
                 G_PARITY_PORTS => G_COLOR_HOLD and not G_DIAGNOSTICS, G_F_REG => G_LB_QREG,
                 G_PAIR => G_WRITE_BACK, G_FAST_CLEAR => G_FAST_CLEAR)
    port map (
      f_clk_i  => core_clk_i,
      f_en_i   => lb_f_en,
      f_we_i   => lb_f_we,
      f_bank_i => lb_f_bank,
      f_word_i => lb_f_word,
      f_mask_i => lb_f_mask,
      f_data_i => lb_f_data,
      f_q_o    => lb_f_q,
      p_clk_i  => vid_clk_i,
      p_en_i   => lb_p_en,
      p_bank_i => lb_p_bank,
      p_x_i    => lb_p_x,
      p_q_o    => lb_p_q,
      p_pair_i => lb_p_pair, p_pair_o => lb_p_pair_q,
      f_bank_hi_i => write_hi, p_bank_hi_i => pixel_hi,
      f_read_i => color_read_en, f_read_bank_i => color_read_bank,
      f_read_bank_hi_i => color_read_hi, f_read_word_i => color_read_word,
      pp_en_i => pp_en_c, pp_we_i => pp_we, pp_bank_i => pp_bank, pp_hi_i => pp_hi,
      pp_word_i => pp_word, pp_data_i => pp_data, pp_rpar_i => pp_rpar,
      p_key_we_i => done_val_p, p_key_bank_i => lb_p_key_bank, p_key_i => lb_p_key);
  -- the clear color of a line goes to the pixel side with its done event
  key_g : if G_FAST_CLEAR generate
    done_payload_c(C_DONE_W-1 downto C_LINE_EVENT_W) <= u_key when list_run = '1' else (others => '0');
    lb_p_key <= done_vec_p(C_DONE_W-1 downto C_LINE_EVENT_W);
  else generate
    lb_p_key <= (others => '0');
  end generate key_g;
  lb_p_key_bank <= done_hi_p & done_vec_p(G_X_BITS);
  color_read_en <= color_read and list_run;
  -- the enables of the fill unit only while the list runs (as lb_f_en); with G_COLOR_HOLD there is
  -- no test fill (G_DIAGNOSTICS off), else the f_* port is used
  pp_en_c <= pp_en when list_run = '1' else (others => '0');

  -----------------------------------------------------------------------------
  -- pixel clock domain
  -----------------------------------------------------------------------------
  pixel : entity work.sgpu_pixel_engine
    generic map (
      G_PPC => G_PPC, G_X_BITS => G_X_BITS, G_DIAGNOSTICS => G_DIAGNOSTICS,
      G_H_ACTIVE => G_H_ACTIVE, G_H_FP => G_H_FP, G_H_SYNC => G_H_SYNC, G_H_BP => G_H_BP,
      G_V_ACTIVE => G_V_ACTIVE, G_V_FP => G_V_FP, G_V_SYNC => G_V_SYNC, G_V_BP => G_V_BP,
      G_FOUR_LINES => G_FOUR_LINES, G_WRITE_BACK => G_WRITE_BACK)
    port map (
      clk_i        => vid_clk_i,
      rst_i        => vid_rst_i,
      mode_i       => cfg_p(1 downto 0),
      pattern_i    => cfg_p(3 downto 2),
      in_de_i      => in_de_i,
      in_hs_i      => in_hs_i,
      in_vs_i      => in_vs_i,
      in_data_i    => in_data_i,
      out_de_o     => pix_de,
      out_hs_o     => pix_hs,
      out_vs_o     => pix_vs,
      out_data_o   => pix_rgb,
      lb_en_o      => lb_p_en,
      lb_bank_o    => lb_p_bank,
      lb_x_o       => lb_p_x,
      lb_q_i       => lb_p_q,
      ev_o         => ev_p,
      ev_line_o    => ev_line_p,
      ev_bank_o    => ev_bank_p,
      done_val_i   => done_val_p,
      done_line_i  => unsigned(done_vec_p(G_X_BITS-1 downto 0)),
      done_bank_i  => done_vec_p(G_X_BITS),
      done_bank_hi_i => done_hi_p, ev_bank_hi_o => ev_hi_p, lb_bank_hi_o => pixel_hi,
      status_val_o => st_val_p,
      h_active_o   => h_active_p,
      h_total_o    => h_total_p,
      v_active_o   => v_active_p,
      frame_clks_o => frame_clks_p,
      frame_cnt_o  => frame_cnt_p,
      line_miss_o  => line_miss_p,
      crc_in_o     => crc_in_p,
      crc_out_o    => crc_out_p,
      wb_en_i      => wb_en,
      wb_pend_i    => f_pending,                 -- (pending is also 1 while the unit or the sort makes the list)
      wb_ack_i     => wb_ack,
      wb_scan_i    => wb_scan,
      ev_ready_i   => ev_ready_p,
      wb_strip_i   => wb_strip,
      wb_strip_o   => wb_strip_p,
      lb_pair_o    => lb_p_pair,
      wb_we_o      => wb_we_p,
      wb_room_i    => wb_room_p,
      wb_eof_o     => wb_eof_p,
      wb_dir_o     => wb_dir_p);

  -----------------------------------------------------------------------------
  -- write-back of the pictures (G_WRITE_BACK)
  -----------------------------------------------------------------------------
  m_wb_axi_awlen   <= x"0F";
  m_wb_axi_awsize  <= "011";
  m_wb_axi_awburst <= "01";
  m_wb_axi_awcache <= "0011";
  m_wb_axi_awprot  <= "000";
  m_wb_axi_wstrb   <= (others => '1');
  m_wb_axi_bready  <= '1';
  write_back_g : if G_WRITE_BACK generate
  begin
    wb_show  <= '1' when mode_c = C_MODE_OVERLAY and list_c = '1' else '0';
    wb_en    <= wb_reg and wb_show when rising_edge(core_clk_i);
    wb_nolim <= wb_stat(2) and not wb_stat(1);   -- the pictures come from the memory: no line has a deadline
    write_back : entity work.sgpu_write_back
      port map (
        clk_i => core_clk_i, rst_i => core_rst_i, en_i => wb_en, show_i => wb_show,
        base_i => wb_base, stat_o => wb_stat,
        strip_i => wb_strip_p, strip_o => wb_strip_c, h_active_i => unsigned(st_vec_c(C_ST_HA+10 downto C_ST_HA)), v_active_i => unsigned(st_vec_c(C_ST_VA+10 downto C_ST_VA)),
        vid_clk_i => vid_clk_i, vid_rst_i => vid_rst_i,
        we_i => wb_we_p, data_i => lb_p_pair_q(55 downto 32) & lb_p_pair_q(23 downto 0), room_o => wb_room_p,
        eof_i => wb_eof_p, dir_i => wb_dir_p, ack_o => wb_ack, scan_o => wb_scan,
        m_awaddr_o => m_wb_axi_awaddr, m_awvalid_o => m_wb_axi_awvalid, m_awready_i => m_wb_axi_awready,
        m_wdata_o => m_wb_axi_wdata, m_wlast_o => m_wb_axi_wlast, m_wvalid_o => m_wb_axi_wvalid,
        m_wready_i => m_wb_axi_wready, m_bresp_i => m_wb_axi_bresp, m_bvalid_i => m_wb_axi_bvalid,
        scan_araddr_i => scan_araddr_i, scan_arvalid_i => scan_arvalid_i, scan_arready_i => scan_arready_i,
        scan_araddr_o => scan_araddr_o);
  else generate
    wb_show          <= '0';
    wb_en            <= '0';
    wb_nolim         <= '0';
    wb_stat          <= (others => '0');
    wb_ack           <= '0';
    wb_scan          <= '0';
    wb_strip_c       <= (others => '0');
    wb_room_p        <= '0';
    m_wb_axi_awaddr  <= (others => '0');
    m_wb_axi_awvalid <= '0';
    m_wb_axi_wdata   <= (others => '0');
    m_wb_axi_wlast   <= '0';
    m_wb_axi_wvalid  <= '0';
    scan_araddr_o    <= scan_araddr_i;
  end generate write_back_g;

  -- D3: texture upload from the AXI-Lite writes (as the HUD): 0x0B0 sets
  -- the word index, 0x0B4 writes 32 texels and increments the index
  texture_w_g : if G_TEXTURE generate
    signal wr : std_logic;
  begin
    wr <= s_axi_wready and s_axi_awready when s_axi_wstrb = "1111" else '0';
    tex_we <= wr when s_axi_awaddr = x"0B4" else '0';
    tex_wdata <= s_axi_wdata;
    process(core_clk_i)
    begin
      if rising_edge(core_clk_i) then
        if core_rst_i = '1' then
          tex_waddr <= (others => '0');
        elsif wr = '1' and s_axi_awaddr = x"0B0" then
          tex_waddr <= resize(unsigned(s_axi_wdata), tex_waddr'length);
        elsif tex_we = '1' then
          tex_waddr <= tex_waddr + 1;
        end if;
      end if;
    end process;
  else generate
    tex_we <= '0';
    tex_wdata <= (others => '0');
  end generate texture_w_g;

  -- D1 n-bit stencil: the state table from the AXI-Lite writes 0x290 .. 0x298
  st_tab_g : if G_STENCIL and G_STENCIL_BITS > 1 generate
    signal wr : std_logic;
    signal st_tab_hi : std_logic_vector(3 downto 0) := (others => '0');
  begin
    assert G_STENCIL_BITS <= 8 report "G_STENCIL_BITS above 8" severity failure;
    wr <= s_axi_wready and s_axi_awready when s_axi_wstrb = "1111" else '0';
    st_tab_data <= st_tab_hi & st_tab_lo;
    process(core_clk_i)
    begin
      if rising_edge(core_clk_i) then
        st_tab_we <= '0';
        if core_rst_i = '1' then
          st_tab_idx <= (others => '0');
        elsif wr = '1' and s_axi_awaddr = x"290" then
          st_tab_idx <= unsigned(s_axi_wdata(3 downto 0));
        elsif wr = '1' and s_axi_awaddr = x"294" then
          st_tab_lo <= s_axi_wdata;
        elsif st_tab_we = '1' then
          st_tab_idx <= st_tab_idx + 1;
        end if;
        if core_rst_i = '0' and wr = '1' and s_axi_awaddr = x"298" then
          st_tab_we <= '1';
          st_tab_hi <= s_axi_wdata(3 downto 0);
        end if;
      end if;
    end process;
  else generate
    st_tab_data <= (others => '0');
  end generate st_tab_g;

  hud : if G_HUD and G_PPC = 1 generate
    signal write_hud : std_logic;
  begin
    write_hud <= s_axi_wready and s_axi_awready when s_axi_wstrb = "1111" else '0';
    overlay : entity work.sgpu_hud_overlay
      port map (
        core_clk_i => core_clk_i, core_rst_i => core_rst_i,
        wr_i => write_hud,
        addr_i => s_axi_awaddr, data_i => s_axi_wdata, busy_o => hud_busy,
        vid_clk_i => vid_clk_i, vid_rst_i => vid_rst_i,
        de_i => pix_de, hs_i => pix_hs, vs_i => pix_vs, rgb_i => pix_rgb,
        de_o => out_de_o, hs_o => out_hs_o, vs_o => out_vs_o, rgb_o => out_data_o);
  else generate
    hud_busy <= '0';
    out_de_o <= pix_de;
    out_hs_o <= pix_hs;
    out_vs_o <= pix_vs;
    out_data_o <= pix_rgb;
  end generate hud;

end architecture rtl;
