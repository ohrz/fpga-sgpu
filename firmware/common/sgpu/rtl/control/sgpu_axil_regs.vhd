-------------------------------------------------------------------------------
-- Title      : AXI4-Lite registers of the SGPU
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_axil_regs.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   AXI4-Lite slave, 32 bits, in the fill clock domain (doc/ARCHITECTURE.md
--   sections 15 and 19). Only full 32-bit writes are supported (WSTRB is
--   not used). The response is always OKAY. An address without a register
--   reads as zero. No access waits for the pixel clock: the status values
--   come from a copy in this clock domain.
--
--   Register map (byte address):
--     0x000  ID            ro  0x53475055 ("SGPU")
--     0x004  VERSION       ro  C_SGPU_VERSION of sgpu_pkg (0x00060000)
--     0x008  CTRL          rw  1:0 mode (0 bypass, 1 overlay, 2 pattern),
--                              5:4 pattern, 8 clear (write 1: all counters
--                              of the fill side go to zero, reads 0),
--                              12 list (0 test rectangles, 1 display list),
--                              13 write-back on (G_WRITE_BACK, else it
--                              reads 0; only with overlay and list). Each
--                              write of CTRL sets it: a program that does
--                              not know the bit switches the mode off
--     0x00C  STATUS        ro  0 video: a frame came in the last
--                              G_PRESENT_CLKS clocks, 1 commit pending
--     0x010  VIDEO_SIZE    ro  12:0 active pixels of a line, 28:16 lines
--     0x014  H_TOTAL       ro  pixel clocks of a line
--     0x018  FRAME_CLOCKS  ro  pixel clocks of a frame
--     0x01C  FRAME_COUNT   ro  frames since reset
--     0x020  CRC_IN        ro  CRC-32 of the source of the last frame
--     0x024  CRC_OUT       ro  CRC-32 of the output of the last frame
--     0x028  LINE_MISS     ro  lines without overlay (deadline miss)
--     0x02C  FILL_ABORT    ro  lines that the fill side stopped
--     0x030  FILL_MAX_CLOCKS ro maximum fill clocks for each line
--            (FILL_ABORT and FILL_MAX_CLOCKS: of the selected source)
--     0x034  FILL_OPAQUE   ro  opaque words of the fill unit (display list)
--     0x038  FILL_BLEND    ro  blended words of the fill unit
--     0x03C  WALK_LIMIT    rw  15:0 objects in the active list while the line
--                              walker is late (G_LATE_LIMIT of sgpu_core,
--                              else it reads 0), 0 (reset): no limit
--                              16 line skip on (G_LINE_SKIP of sgpu_core,
--                              else it reads 0), 0 after a reset
--                              17 late skip on (G_LINE_SKIP): also skip the
--                              rest of a line without spans that waits for
--                              the list, 0 after a reset
--     0x040  LIST_NEXT     rw  31:4 address of the next display list
--     0x044  LIST_ACTIVE   ro  address of the active display list
--     0x048  LIST_MAX      rw  23:0 maximum entries of a list (0: no limit)
--     0x04C  COMMIT        rw  write 1: LIST_NEXT is the list from the next
--                              frame start; reads 0 pending
--     0x050  IRQ_STATUS    rw  0 frame start, 1 list swap; write 1 clears
--     0x054  IRQ_ENABLE    rw  1:0 (irq_o = 1 if a bit is 1 in both)
--     0x058  SWAP_COUNT    ro  list swaps since reset
--     0x05C  FRAME_STARTS  ro  frame starts of the display list path
--     0x060  WALK_SPANS    ro  spans of the line walker
--     0x064  WALK_DROP     ro  objects dropped (active list full)
--     0x068  WALK_ACTIVE_MAX ro maximum active objects of a line
--     0x06C  LIST_ENTRIES  ro  entries that the list fetcher read
--     0x070  LIST_BURSTS   ro  read bursts of the list fetcher
--     0x074  LIST_RERR     ro  read responses other than OKAY
--   Options of sgpu_core (doc/ARCHITECTURE.md section 7.5):
--     0x078  CAPS          ro  C_CAPS of sgpu_core: 0 G_HW_SETUP (TRI
--                              entries, TRAP with the switch unit),
--                              1 G_ZBUFFER (Z test and Z write),
--                              2 G_GOURAUD (color planes), 3 G_HW_SORT,
--                              4 TRI entries with Z or G (G_HW_SETUP and
--                              G_ZBUFFER or G_GOURAUD), 6 G_HW_INDEX,
--                              7 G_HW_XFORM, 11:8 G_FILL_W (pixels for
--                              each fill word, 0: an older core with 4),
--                              13 G_HUD, 14 Z forward (G_ZBUFFER and
--                              G_Z_FORWARD or G_Z_FORWARD_2),
--                              15 G_XF_PROFILE (with G_HW_XFORM),
--                              31:16 G_MAX_ACTIVE. Bits 5 and 12 (the
--                              retired POLY options) are 0
--     0x07C  LIST_UNSUP    ro  entries that the list fetcher dropped because
--                              the configuration does not support them (TRI
--                              or TRAP with the switch unit without
--                              G_HW_SETUP, TRI with the Z or G flag)
--     0x080  Z_FAIL        ro  pixels that failed the Z test (G_ZBUFFER,
--                              else 0)
--     0x084  TRI_IN        ro  TRI entries into the triangle setup
--                              (G_HW_SETUP, else 0)
--     0x088  TRI_DROP      ro  TRI entries that the triangle setup dropped
--                              (cull, invisible, invalid, flag Z or G)
--     0x08C  TRI_Y0ERR     ro  triangle setup results with a y0 other than
--                              the y0 field of the TRI entry (list order)
--     CTRL.clear sets LIST_UNSUP, Z_FAIL and the TRI counters to zero.
--   Hardware list sort (G_SORT = sgpu_core G_HW_SORT, doc/ARCHITECTURE.md
--   section 7.7; without it the addresses read 0 and writes have no effect):
--     0x090  SORT_SRC      rw  31:4 address of the unsorted list
--     0x094  SORT_DST      rw  31:4 address of the sorted list
--                              (SORT_LEN + 1 units)
--     0x098  SORT_TMP      rw  31:4 buffer of the order passes (SORT_LEN
--                              units, SORT_SRC is possible)
--     0x09C  SORT_LEN      rw  23:0 maximum units of the unsorted list
--     0x0A0  SORT_CTRL     w   0 start: sort SORT_SRC into SORT_DST, then
--                              commit SORT_DST (as LIST_NEXT and COMMIT);
--                              the sort waits for the swap of a pending
--                              commit
--                          r   0 busy, 1 start pending, 2 the last sort had
--                              3 passes (orders not in sequence), 3 refused
--                              (SORT_DST was the active list, or the list
--                              is longer than SORT_LEN), with G_XF_PORT
--                              4 a sort was refused, 5 a start was lost
--                              (it came while a start was pending), both
--                              until CTRL.clear, 15:8 AXI
--                              responses other than OKAY in the last sort
--     0x0A4  SORT_UNITS    ro  units of the last sorted list (without END);
--                              with G_XF_PORT it changes when a sort ends
--     0x0A8  SORT_DROP     ro  entries that the last sort dropped (y0 >=
--                              lines, an entry cut by SORT_LEN)
--     0x0AC  SORT_CLKS     ro  fill clocks of the last sort (start to commit)
--     With G_SORT, STATUS.1 and COMMIT.0 (pending) are also 1 while a sort
--     is pending or busy.
--   Reserved (the retired polygon setup, doc/ARCHITECTURE.md section 7.8):
--     0x0B0 .. 0x0B4       wo  G_TEXTURE upload (decoded in sgpu_core), read 0
--     0x0B8  CAPS3         ro  bit 0 horizontal scissor, bit 1 stencil,
--                              2 full blend, 3 texture (7:4, 11:8 log2
--                              size), 15:12 stencil bits, 16 4-bit
--                              texture, 17 patterns, 24 packed
--                              triangles (all bits: sgpu_list.h)
--   Indexed entries (G_INDEX = sgpu_core G_HW_INDEX, doc/ARCHITECTURE.md
--   section 7.9; without it the addresses read 0 and writes have no
--   effect; the sort reads the bank registers at its start):
--     0x0C0 + 4 * k, k = 0 .. 7  VB_BASE  rw  31:6 address of record 0 of
--                              bank k, 5:1 record type (must be 0, else
--                              the bank has no valid record), 0: 8-byte
--                              records (x, y), else 16
--     0x0E0 + 4 * j, j = 0 .. 3  VB_LIMIT rw  15:0 records of bank 2 j,
--                              31:16 records of bank 2 j + 1 (0: no bank)
--     0x0F0  IDX_IN        ro  indexed entries of the last sort
--     0x0F4  IDX_MISS      ro  line fills of the vertex cache, last sort
--     0x0F8  IDX_ERR       ro  invalid vertex references, last sort
--     0x0FC  IDX_WAIT      ro  clocks without a vertex for the expander
--   Transform and light (G_XFORM = sgpu_core G_HW_XFORM, doc/ARCHITECTURE.md
--   section 7.10, doc/GL_PROFILE.md section 5; without it the addresses
--   read 0, writes have no effect and IRQ bit 2 stays 0):
--     0x0BC  CAPS2         ro  the options of the unit (sgpu_xf_caps2;
--                              without G_XFORM bits 22 G_ZFUNC and 30 G_COLOR_MASK)
--     0x200  XF_CTRL       w   0 start, 1 chain (start the list sort with the
--                              SORT_* registers after the job), 2 hold (no
--                              chain if the job has clip cases, with the
--                              clip list)
--                          r   0 busy, 1 done (set at the end of a job, 0 at
--                              the start), 2 held, 15:8 AXI errors (8 read,
--                              9 write)
--     0x204  XF_JOB        rw  31:6 address of the first descriptor
--     0x208  XF_OUT        rw  31:4 address of the output list (ITRI units)
--     0x20C  XF_OUT_LEN    rw  units of the output list with the END unit
--     0x210  XF_CLIPL      rw  31:4 address of the clip list (with the clip
--                              list: xf_clip_enable_i = 1, sgpu_core
--                              G_XF_CLIPLIST; else it reads 0)
--     0x214  XF_UNITS      ro  ITRI units of the last job (without END)
--     0x218  XF_CLIP_UNITS ro  clip cases of the last job
--     0x21C  XF_CLKS       ro  clocks of the last job
--     0x220 .. 0x24C       ro  counters of the last job (struct sgpu_xf_stat):
--                              VERTICES, OVF_IN, OVF_MAT, BAD_W, BAD_NEAR,
--                              BAD_GUARD, FAR_CLAMP, FACES, CULLED, OUTSIDE,
--                              CLIP, ORDER_OVF
--     0x250  XF_ERR        ro  descriptors with an error (skipped)
--     0x254  XF_IDX_BAD    ro  triangles with an invalid index
--     0x258  XF_LOST       ro  ITRI units that did not fit into XF_OUT_LEN
--     0x25C  XF_OBJECTS    ro  descriptors read
--     0x260  XF_VCLKS      ro  clocks of the V-passes
--     0x264  XF_FCLKS      ro  clocks of the F-passes
--     0x268  XF_V_INWAIT   ro  V-pass clocks waiting for read data
--     0x26C  XF_V_CALC     ro  V-pass clocks in the compute pipeline
--     0x270  XF_V_OUTWAIT  ro  V-pass clocks stalled on the write FIFO
--     0x274  XF_V_OVERLAP  ro  compute clocks with concurrent AXI R or W transfers
--     0x278  XF_CLIP_LEN   rw  records of the clip list (as XF_CLIPL)
--     (0x214 .. 0x274 read a copy of the counters, one clock old.)
--     IRQ_STATUS / IRQ_ENABLE bit 2: the end of a job.
--   HUD (G_HUD, doc/ARCHITECTURE.md section 9.1): 0x280 reads bit 0 busy;
--     the writes of 0x280 to 0x28C go to sgpu_hud_overlay.
--   n-bit stencil (G_STENCIL_BITS > 1, decoded in sgpu_core): 0x290 index,
--     0x294 bits 31:0, 0x298 bits 35:32 of a state (stores it, index + 1),
--     write only, read 0; the fill unit takes the table at the list swap.
--   Write-back (G_WRITE_BACK, CAPS3 bit 30, sgpu_write_back, ARCHITECTURE.md section 23; without it the
--   addresses read 0 and writes have no effect):
--     0x2A0  WB_BASE       rw  31:25 address of 32 MiB, picture k = 1 .. 3
--                              is at k * 8 MiB (the first 8 MiB: not used),
--                              9:6 vertical strips (0 or 1: none), 5:0 width
--                              of a strip in units of 32 pixels
--     0x2A4  WB_STAT       ro  0 the option is there, 1 direct mode, 2 the
--                              frame buffer reader shows a picture, 3 a
--                              picture waits for the display, 5:4 the
--                              displayed picture, 6 busy, 7 write error,
--                              13:8 pictures on the display (modulo 64)
--     0x2A8  WB_LINE       rw  12:0 core clocks between two display lines,
--                              31:16 (ro) lines that would be late in the
--                              direct mode (CTRL.clear)
--   Test rectangles (G_DIAGNOSTICS, sgpu_test_fill):
--     0x100 + 16 * k, k = 0 .. G_NUM_RECT-1:
--       +0x0 RECT_X     rw  12:0 x0, 28:16 x1 (x1 is not in the rectangle)
--       +0x4 RECT_Y     rw  12:0 y0, 28:16 y1
--       +0x8 RECT_COLOR rw  ARGB8888, premultiplied
--       +0xC RECT_CTRL  rw  0 enable
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_axil_regs is
  generic (
    G_NUM_RECT     : positive := 4;
    G_X_BITS       : positive := 13;
    G_PRESENT_CLKS : positive := 2**24;
    G_SORT         : boolean  := false;
    G_INDEX        : boolean  := false;
    G_XFORM        : boolean  := false;
    G_DIAGNOSTICS  : boolean  := false;
    G_HUD          : boolean  := false;
    G_LATE_LIMIT   : boolean  := false;
    G_LINE_SKIP    : boolean  := false;
    G_WRITE_BACK   : boolean  := false
    );
  port (
    clk_i           : in  std_logic;
    rst_i           : in  std_logic;
    hud_busy_i      : in  std_logic := '0';
    -- AXI4-Lite slave
    s_axi_awaddr    : in  std_logic_vector(11 downto 0);
    s_axi_awvalid   : in  std_logic;
    s_axi_awready   : out std_logic;
    s_axi_wdata     : in  std_logic_vector(31 downto 0);
    s_axi_wstrb     : in  std_logic_vector(3 downto 0);
    s_axi_wvalid    : in  std_logic;
    s_axi_wready    : out std_logic;
    s_axi_bresp     : out std_logic_vector(1 downto 0);
    s_axi_bvalid    : out std_logic;
    s_axi_bready    : in  std_logic;
    s_axi_araddr    : in  std_logic_vector(11 downto 0);
    s_axi_arvalid   : in  std_logic;
    s_axi_arready   : out std_logic;
    s_axi_rdata     : out std_logic_vector(31 downto 0);
    s_axi_rresp     : out std_logic_vector(1 downto 0);
    s_axi_rvalid    : out std_logic;
    s_axi_rready    : in  std_logic;
    -- control
    mode_o          : out std_logic_vector(1 downto 0);
    pattern_o       : out std_logic_vector(1 downto 0);
    clear_o         : out std_logic;
    walk_limit_o    : out unsigned(15 downto 0);
    line_skip_o     : out std_logic;
    late_skip_o     : out std_logic;
    wb_en_o         : out std_logic;
    wb_base_o       : out std_logic_vector(6 downto 0);
    wb_strip_o      : out std_logic_vector(9 downto 0);
    wb_line_o       : out unsigned(12 downto 0);
    wb_late_i       : in  unsigned(15 downto 0) := (others => '0');
    wb_stat_i       : in  std_logic_vector(15 downto 0) := (others => '0');
    rect_x_o        : out std_logic_vector(G_NUM_RECT*32-1 downto 0);
    rect_y_o        : out std_logic_vector(G_NUM_RECT*32-1 downto 0);
    rect_color_o    : out std_logic_vector(G_NUM_RECT*32-1 downto 0);
    rect_en_o       : out std_logic_vector(G_NUM_RECT-1 downto 0);
    -- status (copy of the pixel clock values, status_val_i at each update)
    status_val_i    : in  std_logic;
    h_active_i      : in  unsigned(G_X_BITS-1 downto 0);
    v_active_i      : in  unsigned(G_X_BITS-1 downto 0);
    h_total_i       : in  unsigned(15 downto 0);
    frame_clks_i    : in  unsigned(23 downto 0);
    frame_cnt_i     : in  unsigned(31 downto 0);
    crc_in_i        : in  std_logic_vector(31 downto 0);
    crc_out_i       : in  std_logic_vector(31 downto 0);
    line_miss_i     : in  unsigned(31 downto 0);
    fill_abort_i    : in  unsigned(31 downto 0);
    fill_max_i      : in  unsigned(15 downto 0);
    -- display list
    list_o          : out std_logic;
    list_next_o     : out unsigned(31 downto 0);
    list_max_o      : out unsigned(23 downto 0);
    commit_o        : out std_logic;
    pending_i       : in  std_logic;
    list_active_i   : in  unsigned(31 downto 0);
    frame_i         : in  std_logic;
    swap_i          : in  std_logic;
    irq_o           : out std_logic;
    fill_opaque_i   : in  unsigned(31 downto 0);
    fill_blend_i    : in  unsigned(31 downto 0);
    walk_spans_i    : in  unsigned(31 downto 0);
    walk_drop_i     : in  unsigned(31 downto 0);
    walk_amax_i     : in  unsigned(15 downto 0);
    list_entries_i  : in  unsigned(31 downto 0);
    list_bursts_i   : in  unsigned(31 downto 0);
    list_rerr_i     : in  unsigned(15 downto 0);
    -- options of the core
    caps_i          : in  std_logic_vector(31 downto 0) := (others => '0');
    list_unsup_i    : in  unsigned(31 downto 0) := (others => '0');
    z_fail_i        : in  unsigned(31 downto 0) := (others => '0');
    tri_in_i        : in  unsigned(31 downto 0) := (others => '0');
    tri_drop_i      : in  unsigned(31 downto 0) := (others => '0');
    tri_y0err_i     : in  unsigned(15 downto 0) := (others => '0');
    -- hardware list sort (G_SORT)
    sort_src_o      : out unsigned(31 downto 0);
    sort_dst_o      : out unsigned(31 downto 0);
    sort_tmp_o      : out unsigned(31 downto 0);
    sort_len_o      : out unsigned(23 downto 0);
    sort_start_o    : out std_logic;
    sort_stat_i     : in  std_logic_vector(15 downto 0) := (others => '0');
    sort_units_i    : in  unsigned(23 downto 0) := (others => '0');
    sort_drop_i     : in  unsigned(23 downto 0) := (others => '0');
    sort_clks_i     : in  unsigned(31 downto 0) := (others => '0');
    -- indexed entries (G_INDEX)
    vb_base_o       : out std_logic_vector(8*32-1 downto 0);
    vb_limit_o      : out std_logic_vector(8*16-1 downto 0);
    idx_in_i        : in  unsigned(31 downto 0) := (others => '0');
    idx_miss_i      : in  unsigned(31 downto 0) := (others => '0');
    idx_err_i       : in  unsigned(31 downto 0) := (others => '0');
    idx_wait_i      : in  unsigned(31 downto 0) := (others => '0');
    -- transform and light (G_XFORM)
    caps2_i         : in  std_logic_vector(31 downto 0) := (others => '0');
    caps3_i         : in  std_logic_vector(31 downto 0) := (others => '0');
    xf_start_o      : out std_logic;
    xf_chain_o      : out std_logic;
    xf_clip_hold_o  : out std_logic := '0';
    xf_clip_held_i  : in std_logic := '0';
    xf_clip_enable_i : in std_logic := '0';
    xf_clip_base_o, xf_clip_len_o : out unsigned(31 downto 0) := (others => '0');
    xf_job_o        : out unsigned(31 downto 0);
    xf_out_o        : out unsigned(31 downto 0);
    xf_len_o        : out unsigned(31 downto 0);
    xf_busy_i       : in  std_logic := '0';
    xf_done_i       : in  std_logic := '0';
    xf_err_i        : in  std_logic_vector(7 downto 0) := (others => '0');
    -- the counters of the unit: word j (0x214 + 4 j, 21 .. 24 the V-pass profile) with xf_cnt_a_o = 5 + j, one clock
    -- after xf_cnt_rd_o
    xf_cnt_rd_o     : out std_logic;
    xf_cnt_a_o      : out unsigned(4 downto 0);
    xf_cnt_i        : in  std_logic_vector(31 downto 0) := (others => '0')
    );
end entity sgpu_axil_regs;

architecture rtl of sgpu_axil_regs is

  signal mode_r    : std_logic_vector(1 downto 0) := C_MODE_BYPASS;
  signal pattern_r : std_logic_vector(1 downto 0) := "00";
  signal clear_r   : std_logic := '0';
  signal rx, ry, rc : std_logic_vector(G_NUM_RECT*32-1 downto 0) := (others => '0');
  signal ren       : std_logic_vector(G_NUM_RECT-1 downto 0) := (others => '0');
  signal present   : std_logic := '0';
  signal list_r    : std_logic := '0';
  signal limit_r   : unsigned(15 downto 0) := (others => '0');
  signal skip_r    : std_logic := '0';
  signal lskip_r   : std_logic := '0';
  signal wb_en     : std_logic := '0';
  signal wb_base   : std_logic_vector(6 downto 0) := (others => '0');
  signal wb_strip  : std_logic_vector(9 downto 0) := (others => '0');
  signal wb_line   : unsigned(12 downto 0) := (others => '0');
  signal next_r    : unsigned(31 downto 0) := (others => '0');
  signal max_r     : unsigned(23 downto 0) := (others => '0');
  signal commit_r  : std_logic := '0';
  signal irq_st    : std_logic_vector(1 downto 0) := "00";
  signal irq_en    : std_logic_vector(1 downto 0) := "00";
  signal swaps     : unsigned(31 downto 0) := (others => '0');
  signal starts    : unsigned(31 downto 0) := (others => '0');
  signal age       : natural range 0 to G_PRESENT_CLKS := G_PRESENT_CLKS;
  signal s_src, s_dst, s_tmp : unsigned(31 downto 0) := (others => '0');
  signal s_len     : unsigned(23 downto 0) := (others => '0');
  signal s_start   : std_logic := '0';
  signal vb_base   : std_logic_vector(8*32-1 downto 0) := (others => '0');
  signal vb_limit  : std_logic_vector(8*16-1 downto 0) := (others => '0');
  signal x_start, x_chain, x_done, x_ist, x_ien : std_logic := '0';
  signal x_job, x_out, x_len : unsigned(31 downto 0) := (others => '0');
  signal x_clip_base, x_clip_len : unsigned(31 downto 0) := (others => '0');
  signal x_clip_hold : std_logic := '0';
  -- G_XFORM: word j of the XF counters is at index (0x214 / 4 + j) mod 32 = 5 + j: the read selects with
  -- araddr(6:2), no subtraction

  signal wr_go     : std_logic;
  signal wr_go_r   : std_logic := '0';
  signal aw_r      : std_logic_vector(11 downto 2) := (others => '0');
  signal wd_r      : std_logic_vector(31 downto 0) := (others => '0');
  signal bvalid_r  : std_logic := '0';
  signal ar_pending : std_logic := '0';
  signal ar_word    : unsigned(9 downto 0) := (others => '0');
  signal rd_pending : std_logic := '0';
  signal rd_main, rd_xf, rd_cnt, rd_sh : std_logic_vector(31 downto 0) := (others => '0');
  signal rd_cnt_v : std_logic := '0';                          -- rd_cnt is the value of the address
  signal rvalid_r  : std_logic := '0';
  signal rdata_r   : std_logic_vector(31 downto 0) := (others => '0');

  -- shadow RAM (LUTRAM) of the registers that the read returns as written: word address mod 64 (no two of
  -- them have the same), the read needs no mux of the registers
  type sh_t is array (0 to 63) of std_logic_vector(31 downto 0);
  signal sh_ram    : sh_t := (others => (others => '0'));
  attribute ram_style : string;
  attribute ram_style of sh_ram : signal is "distributed";
  signal sh_d, sh_q : std_logic_vector(31 downto 0);
  signal sh_we     : std_logic;

  -- the word address is a register in the shadow RAM
  function sh_hit(w : unsigned(9 downto 0); clip : std_logic) return boolean is
    variable a : natural;
  begin
    a := to_integer(w) * 4;
    case a is
      when 16#040# | 16#048# => return true;
      when 16#090# | 16#094# | 16#098# | 16#09C# => return G_SORT;
      when 16#204# | 16#208# | 16#20C# => return G_XFORM;
      when 16#210# | 16#278# => return G_XFORM and clip = '1';
      when 16#0C0# | 16#0C4# | 16#0C8# | 16#0CC# | 16#0D0# | 16#0D4# | 16#0D8# | 16#0DC#
         | 16#0E0# | 16#0E4# | 16#0E8# | 16#0EC# => return G_INDEX;
      when others => return false;
    end case;
  end function sh_hit;

  function u32(u : unsigned) return std_logic_vector is
  begin
    return std_logic_vector(resize(u, 32));
  end function u32;

begin
  -- the test rectangles (from 0x100) must not reach the XF registers at 0x200
  assert G_NUM_RECT <= 16 report "sgpu_axil_regs: G_NUM_RECT is larger than 16" severity failure;

  wr_go         <= s_axi_awvalid and s_axi_wvalid and not bvalid_r;
  s_axi_awready <= wr_go;
  s_axi_wready  <= wr_go;
  s_axi_bvalid  <= bvalid_r;
  s_axi_bresp   <= "00";
  s_axi_arready <= not (ar_pending or rd_pending or rvalid_r);
  s_axi_rvalid  <= rvalid_r;
  s_axi_rdata   <= rdata_r;
  s_axi_rresp   <= "00";

  write : process(clk_i)
    variable a : natural;
    variable k : natural;
  begin
    if rising_edge(clk_i) then
      clear_r  <= '0';
      commit_r <= '0';
      s_start  <= '0';
      x_start  <= '0';
      if G_XFORM and xf_done_i = '1' then
        x_ist  <= '1';
        x_done <= '1';
      end if;
      if frame_i = '1' then
        irq_st(0) <= '1';
        starts    <= starts + 1;
      end if;
      if swap_i = '1' then
        irq_st(1) <= '1';
        swaps     <= swaps + 1;
      end if;
      if bvalid_r = '1' and s_axi_bready = '1' then
        bvalid_r <= '0';
      end if;
      if wr_go = '1' then
        bvalid_r <= '1';
      end if;
      -- the write takes effect one clock after its handshake (aw_r, wd_r: the decode starts at registers, not at
      -- the clock converter of the interconnect); the next write comes after bvalid_r at the earliest
      wr_go_r <= wr_go;
      aw_r    <= s_axi_awaddr(11 downto 2);
      wd_r    <= s_axi_wdata;
      if wr_go_r = '1' then
        a := to_integer(unsigned(aw_r)) * 4;
        if a = 16#008# then
          if G_DIAGNOSTICS then
            mode_r    <= wd_r(1 downto 0);
            pattern_r <= wd_r(5 downto 4);
          else
            mode_r    <= '0' & wd_r(0);
          end if;
          clear_r   <= wd_r(8);
          list_r    <= wd_r(12);
          if G_WRITE_BACK then
            wb_en <= wd_r(13);
          end if;
        elsif (G_LATE_LIMIT or G_LINE_SKIP) and a = 16#03C# then
          if G_LATE_LIMIT then
            limit_r <= unsigned(wd_r(15 downto 0));
          end if;
          if G_LINE_SKIP then
            skip_r  <= wd_r(16);
            lskip_r <= wd_r(17);
          end if;
        elsif G_WRITE_BACK and a = 16#2A8# then
          wb_line <= unsigned(wd_r(12 downto 0));
        elsif G_WRITE_BACK and a = 16#2A0# then
          wb_base  <= wd_r(31 downto 25);
          wb_strip <= wd_r(9 downto 0);
        elsif a = 16#040# then
          next_r <= unsigned(wd_r(31 downto 4)) & "0000";
        elsif a = 16#048# then
          max_r <= unsigned(wd_r(23 downto 0));
        elsif a = 16#04C# then
          commit_r <= wd_r(0);
        elsif a = 16#050# then
          -- write 1 clears; a new event in the same clock wins
          for i in 0 to 1 loop
            if wd_r(i) = '1' and not ((i = 0 and frame_i = '1') or (i = 1 and swap_i = '1')) then
              irq_st(i) <= '0';
            end if;
          end loop;
          if G_XFORM and wd_r(2) = '1' and xf_done_i = '0' then
            x_ist <= '0';
          end if;
        elsif a = 16#054# then
          irq_en <= wd_r(1 downto 0);
          if G_XFORM then
            x_ien <= wd_r(2);
          end if;
        elsif G_XFORM and a = 16#200# then
          if wd_r(0) = '1' then
            x_start <= '1';
            x_chain <= wd_r(1);
            x_clip_hold <= wd_r(2) and xf_clip_enable_i;
            x_done  <= '0';
          end if;
        elsif G_XFORM and a = 16#204# then
          x_job <= unsigned(wd_r(31 downto 6)) & "000000";
        elsif G_XFORM and a = 16#208# then
          x_out <= unsigned(wd_r(31 downto 4)) & "0000";
        elsif G_XFORM and a = 16#20C# then
          x_len <= unsigned(wd_r);
        elsif G_XFORM and xf_clip_enable_i = '1' and a = 16#210# then
          x_clip_base <= unsigned(wd_r(31 downto 4)) & "0000";
        elsif G_XFORM and xf_clip_enable_i = '1' and a = 16#278# then
          x_clip_len <= unsigned(wd_r);
        elsif G_SORT and a = 16#090# then
          s_src <= unsigned(wd_r(31 downto 4)) & "0000";
        elsif G_SORT and a = 16#094# then
          s_dst <= unsigned(wd_r(31 downto 4)) & "0000";
        elsif G_SORT and a = 16#098# then
          s_tmp <= unsigned(wd_r(31 downto 4)) & "0000";
        elsif G_SORT and a = 16#09C# then
          s_len <= unsigned(wd_r(23 downto 0));
        elsif G_SORT and a = 16#0A0# then
          s_start <= wd_r(0);
        elsif G_DIAGNOSTICS and a >= 16#100# and a < 16#100# + 16 * G_NUM_RECT then
          k := (a - 16#100#) / 16;
          case (a mod 16) is
            when 0      => rx(k*32+31 downto k*32) <= wd_r;
            when 4      => ry(k*32+31 downto k*32) <= wd_r;
            when 8      => rc(k*32+31 downto k*32) <= wd_r;
            when others => ren(k) <= wd_r(0);
          end case;
        end if;
        -- the index bases 0x0C0 to 0x0DC and limits 0x0E0 to 0x0EC by the address bits, outside the chain of the
        -- other registers (no other address there; timing round 2026-12-17: the range compares behind the chain
        -- had 3 carry chains to the enables of vb_base)
        if G_INDEX and aw_r(11 downto 5) = "0000110" then
          k := to_integer(unsigned(aw_r(4 downto 2)));
          vb_base(32*k+31 downto 32*k) <= wd_r;
        end if;
        if G_INDEX and aw_r(11 downto 4) = "00001110" then
          k := to_integer(unsigned(aw_r(3 downto 2)));
          vb_limit(32*k+31 downto 32*k) <= wd_r;
        end if;
      end if;
      if rst_i = '1' then
        bvalid_r  <= '0';
        wr_go_r   <= '0';
        mode_r    <= C_MODE_BYPASS;
        pattern_r <= "00";
        ren       <= (others => '0');
        list_r    <= '0';
        limit_r   <= (others => '0');
        skip_r    <= '0';
        lskip_r   <= '0';
        wb_en     <= '0';
        wb_strip  <= (others => '0');
        commit_r  <= '0';
        s_start   <= '0';
        irq_st    <= "00";
        irq_en    <= "00";
        x_start   <= '0';
        x_done    <= '0';
        x_ist     <= '0';
        x_ien     <= '0';
        swaps     <= (others => '0');
        starts    <= (others => '0');
      end if;
    end if;
  end process write;

  -- shadow RAM: the write data with the bits that the register has
  sh_we <= '1' when wr_go = '1' and sh_hit(unsigned(s_axi_awaddr(11 downto 2)), xf_clip_enable_i) else '0';

  shd_p : process(all)
    variable w : unsigned(5 downto 0);
  begin
    w    := unsigned(s_axi_awaddr(7 downto 2));
    sh_d <= s_axi_wdata;
    case to_integer(w) is
      when 1 => sh_d(5 downto 0) <= (others => '0');                        -- XF_JOB
      when 2 | 4 | 16 | 36 | 37 | 38 => sh_d(3 downto 0) <= (others => '0'); -- XF_OUT, XF_CLIP_BASE, LIST_NEXT, SORT_*
      when 18 | 39 => sh_d(31 downto 24) <= (others => '0');                -- LIST_MAX, SORT_LEN
      when others => null;
    end case;
  end process shd_p;

  sh_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if sh_we = '1' then
        sh_ram(to_integer(unsigned(s_axi_awaddr(7 downto 2)))) <= sh_d;
      end if;
    end if;
  end process sh_p;
  sh_q <= sh_ram(to_integer(ar_word(5 downto 0)));

  read : process(clk_i)
    variable a : natural;
    variable k : natural;
    variable d : std_logic_vector(31 downto 0);
  begin
    if rising_edge(clk_i) then
      if rvalid_r = '1' and s_axi_rready = '1' then
        rvalid_r <= '0';
      end if;
      -- Register the request before the wide data mux. The address and
      -- response each remain owned until their respective handshake.
      if s_axi_arvalid = '1' and s_axi_arready = '1' then
        ar_word    <= unsigned(s_axi_araddr(11 downto 2));
        ar_pending <= '1';
      end if;
      -- two stages: each group of registers into its own register (0 for another address), then the OR
      rd_pending <= ar_pending;
      rd_main    <= (others => '0');
      rd_xf      <= (others => '0');
      rd_cnt     <= xf_cnt_i;   -- without a condition: a path from the counter bank with a long route
      rd_cnt_v   <= '0';
      rd_sh      <= (others => '0');
      if rd_pending = '1' then
        rvalid_r <= '1';
        rdata_r  <= rd_main or rd_xf or (rd_cnt and rd_cnt_v) or rd_sh;
      end if;
      if ar_pending = '1' then
        ar_pending <= '0';
        a := to_integer(ar_word) * 4;
        d := (others => '0');
        case a is
          when 16#000# => d := C_SGPU_ID;
          when 16#004# => d := C_SGPU_VERSION;
          when 16#280# => if G_HUD then d(0) := hud_busy_i; end if;
          when 16#008# => d(1 downto 0) := mode_r; d(5 downto 4) := pattern_r; d(12) := list_r; d(13) := wb_en;
          when 16#00C# => d(0) := present; d(1) := pending_i;
          when 16#010# => d(G_X_BITS-1 downto 0) := std_logic_vector(h_active_i);
                          d(16+G_X_BITS-1 downto 16) := std_logic_vector(v_active_i);
          when 16#014# => d := u32(h_total_i);
          when 16#018# => d := u32(frame_clks_i);
          when 16#01C# => d := u32(frame_cnt_i);
          when 16#020# => d := crc_in_i;
          when 16#024# => d := crc_out_i;
          when 16#028# => d := u32(line_miss_i);
          when 16#02C# => d := u32(fill_abort_i);
          when 16#030# => d := u32(fill_max_i);
          when 16#034# => d := u32(fill_opaque_i);
          when 16#038# => d := u32(fill_blend_i);
          when 16#03C# => d(15 downto 0) := std_logic_vector(limit_r); d(16) := skip_r; d(17) := lskip_r;
          when 16#044# => d := std_logic_vector(list_active_i);
          when 16#04C# => d(0) := pending_i;
          when 16#050# => d(1 downto 0) := irq_st; if G_XFORM then d(2) := x_ist; end if;
          when 16#054# => d(1 downto 0) := irq_en; if G_XFORM then d(2) := x_ien; end if;
          when 16#058# => d := u32(swaps);
          when 16#05C# => d := u32(starts);
          when 16#060# => d := u32(walk_spans_i);
          when 16#064# => d := u32(walk_drop_i);
          when 16#068# => d := u32(walk_amax_i);
          when 16#06C# => d := u32(list_entries_i);
          when 16#070# => d := u32(list_bursts_i);
          when 16#074# => d := u32(list_rerr_i);
          when 16#078# => d := caps_i;
          when 16#07C# => d := std_logic_vector(list_unsup_i);
          when 16#080# => d := std_logic_vector(z_fail_i);
          when 16#084# => d := std_logic_vector(tri_in_i);
          when 16#088# => d := std_logic_vector(tri_drop_i);
          when 16#08C# => d(15 downto 0) := std_logic_vector(tri_y0err_i);
          when 16#0A0# => if G_SORT then d(15 downto 0) := sort_stat_i; end if;
          when 16#0A4# => if G_SORT then d := u32(sort_units_i); end if;
          when 16#0A8# => if G_SORT then d := u32(sort_drop_i); end if;
          when 16#0AC# => if G_SORT then d := u32(sort_clks_i); end if;
          when 16#0B8# => d := caps3_i;
          when 16#2A0# => if G_WRITE_BACK then d(31 downto 25) := wb_base; d(9 downto 0) := wb_strip; end if;
          when 16#2A8# => if G_WRITE_BACK then d(12 downto 0) := std_logic_vector(wb_line); d(31 downto 16) := std_logic_vector(wb_late_i); end if;
          when 16#2A4# => if G_WRITE_BACK then d(15 downto 0) := wb_stat_i; end if;
          when others =>
            -- G_INDEX: IDX_* (without G_INDEX there is no decoder for them)
            if G_INDEX and a = 16#0F0# then
              d := std_logic_vector(idx_in_i);
            elsif G_INDEX and a = 16#0F4# then
              d := std_logic_vector(idx_miss_i);
            elsif G_INDEX and a = 16#0F8# then
              d := std_logic_vector(idx_err_i);
            elsif G_INDEX and a = 16#0FC# then
              d := std_logic_vector(idx_wait_i);
            end if;
            -- G_XFORM: CAPS2, XF_* after the case (below)
            if G_DIAGNOSTICS and a >= 16#100# and a < 16#100# + 16 * G_NUM_RECT then
              k := (a - 16#100#) / 16;
              case (a mod 16) is
                when 0      => d := rx(k*32+31 downto k*32);
                when 4      => d := ry(k*32+31 downto k*32);
                when 8      => d := rc(k*32+31 downto k*32);
                when others => d(0) := ren(k);
              end case;
            end if;
        end case;
        rd_main <= d;
        -- G_XFORM: CAPS2, XF_* (the test rectangles have priority as before)
        d := (others => '0');
        if a = 16#0BC# then
          d := caps2_i;
        elsif G_XFORM and not (a >= 16#100# and a < 16#100# + 16 * G_NUM_RECT) then
          if a = 16#200# then
            d(0) := xf_busy_i;
            d(1) := x_done or xf_done_i;   -- x_done is one clock after the end of busy
            d(2) := xf_clip_held_i and xf_clip_enable_i;
            d(15 downto 8) := xf_err_i;
          elsif a >= 16#214# and a < 16#278# then
            rd_cnt_v <= '1';
          end if;
        end if;
        rd_xf <= d;
        -- the registers in the shadow RAM (f_sh, the same condition as the write)
        if sh_hit(ar_word, xf_clip_enable_i) and not (a >= 16#100# and a < 16#100# + 16 * G_NUM_RECT) then
          rd_sh <= sh_q;
        end if;
      end if;
      if rst_i = '1' then
        ar_pending <= '0';
        rd_pending <= '0';
        rvalid_r   <= '0';
      end if;
    end if;
  end process read;

  xf_cnt_rd_o <= s_axi_arvalid and s_axi_arready;
  xf_cnt_a_o  <= unsigned(s_axi_araddr(6 downto 2));

  pres : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if status_val_i = '1' then
        age <= 0;
      elsif age /= G_PRESENT_CLKS then
        age <= age + 1;
      end if;
      if age /= G_PRESENT_CLKS then
        present <= '1';
      else
        present <= '0';
      end if;
    end if;
  end process pres;

  mode_o       <= mode_r;
  pattern_o    <= pattern_r;
  clear_o      <= clear_r;
  walk_limit_o <= limit_r;
  line_skip_o  <= skip_r;
  late_skip_o  <= lskip_r;
  wb_en_o      <= wb_en;
  wb_base_o    <= wb_base;
  wb_strip_o   <= wb_strip;
  wb_line_o    <= wb_line;
  rect_x_o     <= rx;
  rect_y_o     <= ry;
  rect_color_o <= rc;
  rect_en_o    <= ren;
  list_o       <= list_r;
  list_next_o  <= next_r;
  list_max_o   <= max_r;
  commit_o     <= commit_r;
  sort_src_o   <= s_src;
  sort_dst_o   <= s_dst;
  sort_tmp_o   <= s_tmp;
  sort_len_o   <= s_len;
  sort_start_o <= s_start;
  vb_base_o    <= vb_base;
  vb_limit_o   <= vb_limit;
  xf_start_o   <= x_start;
  xf_chain_o   <= x_chain;
  xf_clip_hold_o <= x_clip_hold;
  xf_clip_base_o <= x_clip_base;
  xf_clip_len_o  <= x_clip_len;
  xf_job_o     <= x_job;
  xf_out_o     <= x_out;
  xf_len_o     <= x_len;
  irq_o        <= '1' when (irq_st and irq_en) /= "00" or (x_ist = '1' and x_ien = '1') else '0';

end architecture rtl;
