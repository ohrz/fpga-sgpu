-------------------------------------------------------------------------------
-- Title      : Hardware list sort (AXI4 read and write master)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_list_sort.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The option G_HW_SORT of sgpu_core (doc/ARCHITECTURE.md section 7.7).
--   Linux writes the display list unsorted. This unit sorts it in memory by
--   (y0, order), stable, and then commits the sorted list to the list
--   fetcher (commit_o, commit_addr_o: as a write of LIST_NEXT and COMMIT).
--   The result is bit-identical to sgpu_list_sort_ref (sw/libsgpu/sgpu_tri.c),
--   which is sgpu_list_build of the kept entries.
--
--   Source: at most len units at src (16-byte units, sgpu_list.h). The
--   source ends at the first entry with op END or at len units. An entry
--   that len cuts is dropped and ends the source. The size of an entry comes
--   from its unit 0 (unit_count: RECT and others 1, TRAP 2..7, TRI 3..7, PTRI 2..4; ix_units: ITRI 1 + R);
--   the unit does not check the CONT units. An entry with y0 >= G_LINES is
--   dropped (no line shows it).
--
--   Method: counting sort (LSD radix) in units with three counter RAMs
--   (block RAM): Y (G_LINES bins of y0), OL (order bits 7:0), OH (order bits
--   15:8).
--     1  clear the counters
--     2  histogram pass: read the source, count the units of each bin in
--        Y, OL and OH, count the kept units K and the drops, and check that
--        the order fields of the kept entries do not decrease ("mono")
--     3  prefix sums: each counter becomes the start unit of its bin
--     4  scatter passes: read a list in sequence; for each entry, the
--        counter of its bin gives its unit in the destination, the counter
--        increments by the units of the entry; write the entry there.
--          mono:     one pass by y0, src -> dst
--          not mono: order bits 7:0 src -> dst, order bits 15:8 dst -> tmp,
--                    y0 tmp -> dst (stable passes, thus (y0, order, list
--                    position) as sgpu_list_build)
--        The first scatter pass drops the entries with y0 >= G_LINES.
--     5  one END unit at dst + K units, wait for all write responses, then
--        commit_o for one clock.
--   tmp can be src (the unit then overwrites the source). dst needs len + 1
--   units, tmp len units. The buffers must not overlap otherwise.
--
--   G_INDEX (option G_HW_INDEX of sgpu_core, doc/ARCHITECTURE.md section
--   7.9): the source can have indexed entries (ITRI 1 unit, ix_units; the
--   reserved op IPOLY is an unknown op of 1 unit). The histogram counts
--   the compact units (K: the order passes and tmp) and the expanded units
--   (KX, ix_xunits: the Y counter, the END unit and units_o). The last
--   scatter pass (the y0 pass) sends all beats through sgpu_list_expand: it
--   expands each ITRI with the records of the vertex buffers (vb_base_i, vb_limit_i: the registers
--   VB_BASE, VB_LIMIT) and requests line fills of its vertex cache through
--   the read engine (with priority before the list bursts; an owner ring
--   sends each read burst to the list or to the expander). Counters:
--   idx_in_o, idx_miss_o, idx_err_o, idx_wait_o. dst needs KX + 1 units.
--   G_INDEX false: no expander, the unit is the same as before.
--
--   Line table (G_LINE_SKIP of sgpu_core): during the prefix sums (step 3)
--   the unit writes the start unit of each line in the destination to the
--   port lt_* (one write for each line, a port of registers). The list
--   fetcher keeps the table in the bank that is not in use. lt_ok_o = 1 at
--   commit_o: each start fits into G_LT_BITS bits.
--
--   Control: start_i (one clock) requests a sort (pend_o). The unit starts
--   it when it is idle and hold_i = 0 (no commit pending in the list
--   fetcher: the destination of the last sort is then the active list).
--   It takes src_i, dst_i, tmp_i and len_i at the start. If dst_i is the
--   active list (active_i), it does not sort (refused_o = 1).
--   Status of the last sort: units_o (K), drop_o (dropped entries), err_o
--   (AXI responses other than OKAY, read and write, saturated), pass3_o,
--   clks_o (clocks from the start to the commit).
--
--   AXI4 master, 64 bits, one ID, all valid and data outputs are registers.
--   Read: INCR bursts of up to G_BURST beats that do not cross a boundary
--   of G_BURST * 8 bytes; at most G_MAX_OUT open bursts; rready is always 1
--   (a burst starts only if the data FIFO has space for it, as in
--   sgpu_list_fetch); the read data go into a register first.
--   Write: one burst for each entry, split at a 4 KiB boundary; an entry
--   that starts at the end address of the burst before it is added to that
--   burst (at most 16 beats, no 4 KiB boundary). W can start once its AW
--   is staged, without waiting for AWREADY. At most G_MAX_WR write bursts
--   wait for their response. bready is always 1.
--
--   Rate: one beat in each clock on the read and on the write channel. The
--   counter RAM read for an entry is at its first beat, the write in the
--   next clock; an entry has at least 2 beats, thus two entries of the same
--   bin need no bypass. The write data is (q and rmw) + addend: the clear
--   and prefix writes select the addend, not the output of the adder (timing
--   of the RAM output). The cut by len compares the entry size with the rest
--   of len (p_room), not a sum with len.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;
use work.sgpu_list_pkg.all;

entity sgpu_list_sort is
  generic (
    G_ADDR_W  : positive := 32;
    G_LINES   : positive := 720;      -- bins of y0 (sgpu_core: G_V_ACTIVE)
    G_BOUND_OUTPUT : boolean := false; -- destination is limited to len_i data units plus END
    G_BURST   : positive := 16;       -- read burst beats, a power of 2, 2 .. 16
    G_MAX_OUT : positive := 4;        -- open read bursts
    G_MAX_WR  : positive := 16;       -- write bursts without a response, at most 250
    G_FIFO    : positive := 64;       -- data FIFO beats, a power of 2, >= 2 * G_BURST
    G_INDEX   : boolean  := false;    -- indexed entries ITRI (sgpu_core G_HW_INDEX, sgpu_list_expand)
    G_VC_LINES : positive := 512;     -- G_INDEX: lines of the vertex cache (4 records each)
    G_LQ      : positive := 16;       -- G_INDEX: tokens of the expander
    G_FILLS   : positive := 8;        -- G_INDEX: open line fills (read bursts in addition to G_MAX_OUT)
    G_LT_BITS : positive := 20;       -- bits of a line start (lt_start_o)
    G_PACK_TRI : boolean := false;    -- G_INDEX: an ITRI becomes a packed triangle (C_OP_PTRI), not a TRI
    G_PACK_FLAT : boolean := false    -- with G_PACK_TRI: an IFLAT becomes a short packed triangle (C_OP_PFLAT)
    );
  port (
    clk_i         : in  std_logic;
    rst_i         : in  std_logic;
    -- control
    start_i       : in  std_logic;
    src_i         : in  unsigned(G_ADDR_W-1 downto 0);
    dst_i         : in  unsigned(G_ADDR_W-1 downto 0);
    tmp_i         : in  unsigned(G_ADDR_W-1 downto 0);
    len_i         : in  unsigned(23 downto 0);
    hold_i        : in  std_logic;
    active_i      : in  unsigned(G_ADDR_W-1 downto 0);
    busy_o        : out std_logic;
    pend_o        : out std_logic;
    commit_o      : out std_logic;
    commit_addr_o : out unsigned(G_ADDR_W-1 downto 0);
    -- line table: the start unit of each line
    lt_we_o       : out std_logic;
    lt_line_o     : out unsigned(C_COORD_BITS-1 downto 0);
    lt_start_o    : out unsigned(G_LT_BITS-1 downto 0);
    lt_ok_o       : out std_logic;
    -- status of the last sort
    units_o       : out unsigned(23 downto 0);
    drop_o        : out unsigned(23 downto 0);
    err_o         : out unsigned(7 downto 0);
    pass3_o       : out std_logic;
    refused_o     : out std_logic;
    clks_o        : out unsigned(31 downto 0);
    -- G_INDEX: bank registers (sgpu_list_expand) and counters of the last sort (0 without G_INDEX)
    vb_base_i     : in  std_logic_vector(8*32-1 downto 0) := (others => '0');
    vb_limit_i    : in  std_logic_vector(8*16-1 downto 0) := (others => '0');
    idx_in_o      : out unsigned(31 downto 0);
    idx_miss_o    : out unsigned(31 downto 0);
    idx_err_o     : out unsigned(31 downto 0);
    idx_wait_o    : out unsigned(31 downto 0);
    -- AXI4 master
    m_araddr_o    : out std_logic_vector(G_ADDR_W-1 downto 0);
    m_arlen_o     : out std_logic_vector(7 downto 0);
    m_arsize_o    : out std_logic_vector(2 downto 0);
    m_arburst_o   : out std_logic_vector(1 downto 0);
    m_arcache_o   : out std_logic_vector(3 downto 0);
    m_arprot_o    : out std_logic_vector(2 downto 0);
    m_arvalid_o   : out std_logic;
    m_arready_i   : in  std_logic;
    m_rdata_i     : in  std_logic_vector(63 downto 0);
    m_rresp_i     : in  std_logic_vector(1 downto 0);
    m_rlast_i     : in  std_logic;
    m_rvalid_i    : in  std_logic;
    m_rready_o    : out std_logic;
    m_awaddr_o    : out std_logic_vector(G_ADDR_W-1 downto 0);
    m_awlen_o     : out std_logic_vector(7 downto 0);
    m_awsize_o    : out std_logic_vector(2 downto 0);
    m_awburst_o   : out std_logic_vector(1 downto 0);
    m_awcache_o   : out std_logic_vector(3 downto 0);
    m_awprot_o    : out std_logic_vector(2 downto 0);
    m_awvalid_o   : out std_logic;
    m_awready_i   : in  std_logic;
    m_wdata_o     : out std_logic_vector(63 downto 0);
    m_wstrb_o     : out std_logic_vector(7 downto 0);
    m_wlast_o     : out std_logic;
    m_wvalid_o    : out std_logic;
    m_wready_i    : in  std_logic;
    m_bresp_i     : in  std_logic_vector(1 downto 0);
    m_bvalid_i    : in  std_logic;
    m_bready_o    : out std_logic
    );
end entity sgpu_list_sort;

architecture rtl of sgpu_list_sort is

  subtype addr_t is unsigned(G_ADDR_W-1 downto 0);
  subtype cnt_t is unsigned(23 downto 0);

  constant C_YB     : natural  := maximum(1, f_clog2(G_LINES));   -- address bits of Y
  constant C_N      : positive := maximum(G_LINES, 256);         -- counters to clear and to sum
  constant C_EPB    : positive := G_BURST / 2;                   -- units of a full read burst
  constant C_BOUND  : positive := G_BURST * 8;                   -- read burst boundary (bytes)
  constant C_BOUNDB : natural  := f_clog2(C_BOUND);
  constant C_SLACK  : natural  := 4;                             -- beats in the read pipeline

  -- control
  type st_t is (S_IDLE, S_CLR, S_HIST, S_HWAIT, S_PREFIX, S_SCAT, S_SWAIT, S_END, S_BWAIT, S_COMMIT);
  signal st        : st_t := S_IDLE;
  -- st = S_CLR and st = S_PREFIX as own flip flops (set and cleared with st), for the write port
  -- of the counter RAMs: the state register itself has a high fan-out far from the RAMs
  signal st_clr, st_pf : std_logic := '0';
  signal pend      : std_logic := '0';
  signal refused   : std_logic := '0';
  signal src_r, dst_r, tmp_r : addr_t := (others => '0');
  signal len_r     : cnt_t := (others => '0');
  signal cc        : natural range 0 to C_N + 1 := 0;             -- clear and prefix counter
  signal wt        : natural range 0 to 3 := 0;                   -- clocks to wait
  signal pass      : natural range 0 to 2 := 0;                   -- 0 y0, 1 order 7:0, 2 order 15:8
  signal p_first   : std_logic := '0';                            -- the pass reads the source (drops)
  signal p_last    : std_logic := '0';                            -- the last pass
  signal wbase     : addr_t := (others => '0');                   -- destination of the pass
  signal hist      : std_logic := '0';                            -- the histogram pass
  signal scat      : std_logic := '0';                            -- a scatter pass
  signal commit_r  : std_logic := '0';
  signal units_r   : cnt_t := (others => '0');                    -- K
  signal units_x_r : unsigned(26 downto 0) := (others => '0');    -- expanded K can exceed 24 bits
  signal units_k   : cnt_t;                                       -- the units of the destination
  signal m1_nk     : unsigned(2 downto 0);                        -- the units of the Y counter
  signal drop_r    : cnt_t := (others => '0');
  signal err_r     : unsigned(7 downto 0) := (others => '0');
  signal mono      : std_logic := '1';
  signal last_ord  : unsigned(15 downto 0) := (others => '0');
  signal any_kept  : std_logic := '0';
  signal pass3_r   : std_logic := '0';
  signal clks_r    : unsigned(31 downto 0) := (others => '0');

  -- read engine
  signal rd_go     : std_logic := '0';                            -- start a read of rd_n units at rd_base
  signal rd_base   : addr_t := (others => '0');
  signal rd_n      : cnt_t := (others => '0');
  signal rd_addr   : addr_t := (others => '0');
  signal rd_rem    : cnt_t := (others => '0');
  signal ar_v      : std_logic := '0';
  signal ar_addr   : addr_t := (others => '0');
  signal ar_len    : unsigned(7 downto 0) := (others => '0');
  signal cool      : std_logic := '0';
  signal cool2     : std_logic := '0';     -- cool in the next clock too
  signal fit_r     : std_logic := '0';     -- the next burst has a length and fits into the FIFO (one clock after ent_r, space_r)
  signal r_open    : natural range 0 to G_MAX_OUT := 0;
  signal inflight  : natural range 0 to G_FIFO + 2 * G_BURST := 0;   -- beats of open bursts
  signal ent_r     : natural range 0 to C_EPB := 0;
  signal space_r   : integer range -2 * G_FIFO to G_FIFO := 0;
  signal rd_done   : std_logic;

  -- parse (stage 0: read data register, stage 1: decode and counter read)
  signal r0_v      : std_logic := '0';
  signal r0_d      : std_logic_vector(63 downto 0) := (others => '0');
  signal r0_u, r0_ux : natural range 1 to 7 := 1;                   -- G_INDEX: units_of, xunits_of of r0_d (registered)
  signal r0_un, r0_uxn : natural range 1 to 7;                      -- units_of, xunits_of of r0_d
  signal r0_last   : std_logic := '0';
  signal r0_err    : std_logic := '0';
  signal p_rem     : natural range 0 to 13 := 0;                  -- beats left in the entry
  signal p_keep    : std_logic := '0';
  signal p_stop    : std_logic := '0';
  signal p_units   : cnt_t := (others => '0');
  signal p_room    : cnt_t := (others => '0');                    -- len - p_units
  signal p_cut     : std_logic;                                   -- the entry is cut by len

  -- counter RAMs
  type ram_y_t is array (0 to 2**C_YB - 1) of cnt_t;
  type ram_o_t is array (0 to 255) of cnt_t;
  signal ram_y     : ram_y_t := (others => (others => '0'));
  signal ram_ol    : ram_o_t := (others => (others => '0'));
  signal ram_oh    : ram_o_t := (others => (others => '0'));
  signal ra_y      : unsigned(C_YB-1 downto 0);
  signal ra_ol, ra_oh : unsigned(7 downto 0);
  signal q_y, q_ol, q_oh : cnt_t := (others => '0');
  signal we_y, we_ol, we_oh : std_logic;
  signal wa_y      : unsigned(C_YB-1 downto 0);
  signal wa_ol, wa_oh : unsigned(7 downto 0);
  signal wd_y, wd_ol, wd_oh : cnt_t;
  -- write data = (q and rmw) + addend: the select of the clear and prefix
  -- writes is in the addend (registers), not after the adder of q
  signal rmw       : std_logic;
  signal ad_y, ad_ol, ad_oh : cnt_t;
  -- stage 1: read-modify-write of the counters
  signal m1_y, m1_ol, m1_oh : std_logic := '0';                   -- counter updates
  signal m1_ay     : unsigned(C_YB-1 downto 0) := (others => '0');
  signal m1_aol, m1_aoh : unsigned(7 downto 0) := (others => '0');
  signal m1_n      : unsigned(2 downto 0) := (others => '0');
  signal m1_nx     : unsigned(2 downto 0) := (others => '0');      -- units after the expansion (Y counter)
  signal m1_e      : std_logic := '0';                            -- scatter: an entry starts
  signal m1_d      : std_logic_vector(63 downto 0) := (others => '0');
  signal m1_w      : std_logic := '0';                            -- scatter: a beat to write
  -- prefix
  signal pf_v      : std_logic := '0';
  signal pf_a      : natural range 0 to C_N := 0;
  signal s_y, s_ol, s_oh : cnt_t := (others => '0');
  signal lt_we     : std_logic := '0';
  signal lt_line   : unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
  signal lt_start  : unsigned(G_LT_BITS-1 downto 0) := (others => '0');
  signal lt_ok     : std_logic := '0';
  -- stage 2 and 3: destination of an entry
  signal e2_v      : std_logic := '0';
  signal e2_off    : cnt_t := (others => '0');
  signal e2_n      : unsigned(2 downto 0) := (others => '0');
  signal e3_v      : std_logic := '0';
  signal e3_a      : addr_t := (others => '0');
  signal e3_b      : unsigned(4 downto 0) := (others => '0');      -- beats of the entry (2 .. 14)
  signal e3_x      : std_logic := '0';                            -- the entry crosses a 4 KiB boundary
  signal e3_b1     : unsigned(4 downto 0) := (others => '0');      -- beats before the boundary
  -- write burst in work (merge)
  signal cur_v     : std_logic := '0';
  signal cur_a     : addr_t := (others => '0');
  signal e3_ax, e3_ae : addr_t;
  attribute keep : string;
  attribute keep of e3_ax, e3_ae : signal is "true";
  -- the addend and rmw come from registers only; kept as signals, the read data of the counter
  -- RAM then passes one LUT (a = q and rmw, a + d) before the carry chain, not two
  attribute keep of ad_y, ad_ol, ad_oh, rmw, st_clr, st_pf : signal is "true";
  signal cur_e     : addr_t := (others => '0');                   -- end address of cur
  signal cur_b     : unsigned(4 downto 0) := (others => '0');
  signal p2_v      : std_logic := '0';                            -- a second burst to push
  signal p2_a      : addr_t := (others => '0');
  signal p2_b      : unsigned(4 downto 0) := (others => '0');
  signal idle_c    : natural range 0 to 15 := 0;
  signal flush     : std_logic := '0';                            -- push cur when the stage is free
  -- push into the AW and length FIFOs
  signal push      : std_logic := '0';
  signal push_a    : addr_t := (others => '0');
  signal push_l    : unsigned(3 downto 0) := (others => '0');
  signal end_ph    : natural range 0 to 3 := 0;                   -- S_END: phase

  -- FIFOs
  signal df_wr, df_rd, df_valid : std_logic;
  signal df_d, df_q : std_logic_vector(63 downto 0);
  signal df_level  : natural range 0 to G_FIFO;
  signal af_rd, af_valid : std_logic;
  signal af_d, af_q : std_logic_vector(G_ADDR_W+3 downto 0);
  signal af_level  : natural range 0 to G_FIFO/2;
  signal lf_rd, lf_valid : std_logic;
  signal lf_q      : std_logic_vector(3 downto 0);
  signal lf_level  : natural range 0 to G_FIFO/2;

  -- AW and W outputs (two registers each: head and second)
  signal aw_v, aws_v : std_logic := '0';
  signal aw_d, aws_d : std_logic_vector(G_ADDR_W+3 downto 0) := (others => '0');
  signal w_v, ws_v : std_logic := '0';
  signal w_d, ws_d : std_logic_vector(64 downto 0) := (others => '0');   -- last & data
  signal w_left    : unsigned(3 downto 0) := (others => '0');      -- beats left in the W burst
  signal aw_credit : natural range 0 to G_MAX_WR := 0;            -- AW staged, W burst not started
  signal wo        : natural range 0 to 255 := 0;                 -- AW accepted, B not received
  signal b_v, b_e  : std_logic := '0';
  signal wr_idle   : std_logic;

  -- G_INDEX: the expanding pass (the last pass), read bursts of the line fills
  constant C_OWN   : positive := 16;                               -- owner ring of the read bursts
  type own_t is array (0 to C_OWN-1) of std_logic;
  signal xp        : std_logic;                                   -- the expanding pass
  signal r0_lv     : std_logic;                                   -- r0 has a beat of the list
  signal r0_fv     : std_logic;                                   -- r0 has a beat of a line fill
  signal own       : own_t := (others => '0');                    -- '1': a line fill
  signal own_wp, own_rp : natural range 0 to C_OWN-1 := 0;
  signal ar_fill   : std_logic := '0';
  signal x_start   : std_logic := '0';
  signal x_clr_busy, x_idle : std_logic;
  signal x_flat_err : std_logic := '0';
  signal x_level   : natural range 0 to G_FIFO;
  signal x_owr, x_oe : std_logic;
  signal x_od      : std_logic_vector(63 downto 0);
  signal x_ooff    : cnt_t;
  signal x_on      : unsigned(2 downto 0);
  signal f_req, f_ack : std_logic;
  signal f_addr    : unsigned(G_ADDR_W-1 downto 0);
  signal f_len     : unsigned(7 downto 0);

  function to_sl(b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function to_sl;

  function units_of(d : std_logic_vector(63 downto 0)) return natural is
    variable u : std_logic_vector(C_UNIT_BITS-1 downto 0) := (others => '0');
  begin
    u(63 downto 0) := d;
    -- an ITRI has 1 + R units also without G_INDEX (sgpu_units; the sort passes it unchanged)
    return ix_units(u, G_PACK_FLAT);
  end function units_of;

  -- units after the expansion (G_INDEX), else units_of
  function xunits_of(d : std_logic_vector(63 downto 0)) return natural is
    variable u : std_logic_vector(C_UNIT_BITS-1 downto 0) := (others => '0');
  begin
    u(63 downto 0) := d;
    if G_INDEX then
      return ix_xunits(u, G_PACK_TRI, G_PACK_FLAT);
    end if;
    return ix_units(u);
  end function xunits_of;

begin
  assert not G_PACK_FLAT or (G_PACK_TRI and G_INDEX) severity failure;

  assert G_BURST >= 2 and G_BURST <= 16 report "sgpu_list_sort: G_BURST is out of range" severity failure;
  assert G_FIFO >= 2 * G_BURST + C_SLACK report "sgpu_list_sort: G_FIFO is too small" severity failure;
  assert G_MAX_WR >= 2 and G_MAX_WR <= 250 report "sgpu_list_sort: G_MAX_WR is out of range" severity failure;
  assert G_LINES <= 8192 report "sgpu_list_sort: G_LINES is out of range" severity failure;
  -- the histogram pass has no space gate: all open read bursts fit into the range of inflight
  assert G_MAX_OUT * G_BURST <= G_FIFO + 2 * G_BURST report "sgpu_list_sort: G_MAX_OUT * G_BURST is too large"
    severity failure;
  assert not G_INDEX or G_MAX_OUT + G_FILLS < C_OWN report "sgpu_list_sort: G_MAX_OUT + G_FILLS is too large"
    severity failure;

  -- the entry does not fit into the rest of len (units <= 7: a short compare)
  p_cut <= '1' when p_room(p_room'high downto 3) = 0
                    and to_unsigned(r0_un, 3) > p_room(2 downto 0) else '0';

  -- the units of the beat in r0: G_INDEX from the read data (one register), else from r0_d
  r0_un  <= r0_u when G_INDEX else units_of(r0_d);
  r0_uxn <= r0_ux when G_INDEX else units_of(r0_d);

  -----------------------------------------------------------------------------
  -- control
  -----------------------------------------------------------------------------
  ctrl_p : process(clk_i)
    variable v_e : unsigned(8 downto 0);
  begin
    if rising_edge(clk_i) then
      commit_r <= '0';
      rd_go    <= '0';
      x_start  <= '0';
      if start_i = '1' then
        pend <= '1';
      end if;
      if st /= S_IDLE then
        clks_r <= clks_r + 1;
      end if;

      case st is
        when S_IDLE =>
          -- commit_r: hold_i (the pending commit of the fetcher) is 1 only one clock after commit_o
          if pend = '1' and hold_i = '0' and start_i = '0' and commit_r = '0' then
            pend <= '0';
            if dst_i = active_i then
              refused <= '1';
            else
              refused  <= '0';
              src_r    <= src_i(G_ADDR_W-1 downto 4) & "0000";
              dst_r    <= dst_i(G_ADDR_W-1 downto 4) & "0000";
              tmp_r    <= tmp_i(G_ADDR_W-1 downto 4) & "0000";
              len_r    <= len_i;
              clks_r   <= to_unsigned(1, 32);
              units_r  <= (others => '0');
              units_x_r <= (others => '0');
              x_start  <= '1';
              drop_r   <= (others => '0');
              err_r    <= (others => '0');
              pass3_r  <= '0';
              mono     <= '1';
              any_kept <= '0';
              cc       <= 0;
              st       <= S_CLR;
              st_clr   <= '1';
            end if;
          end if;

        when S_CLR =>
          if cc = C_N - 1 then
            -- G_INDEX: also the tags of the vertex cache
            if x_clr_busy = '0' then
              st      <= S_HIST;
              st_clr  <= '0';
              hist    <= '1';
              rd_go   <= '1';
              rd_base <= src_r;
              rd_n    <= len_r;
            end if;
          else
            cc <= cc + 1;
          end if;

        when S_HIST =>
          -- the read ends (all units or the end of the source), stage 0 is empty
          if rd_go = '0' and rd_done = '1' and r0_lv = '0' then
            st <= S_HWAIT;
            wt <= 2;
          end if;

        when S_HWAIT =>
          -- the last counter write
          if wt = 0 then
            hist <= '0';
            st   <= S_PREFIX;
            st_pf <= '1';
            cc   <= 0;
          else
            wt <= wt - 1;
          end if;

        when S_PREFIX =>
          if cc = C_N and pf_v = '0' then
            st_pf <= '0';                  -- all three branches leave S_PREFIX
            if err_r /= 0 or units_x_r(26 downto 24) /= 0 or (G_BOUND_OUTPUT and units_k > len_r) then
              -- The destination has len_r data units and one END slot.
              -- Do not start a scatter that could overwrite the next buffer.
              refused <= '1';
              st <= S_IDLE;
            elsif units_r = 0 then
              st <= S_END;
            else
              scat    <= '1';
              st      <= S_SCAT;
              rd_go   <= '1';
              rd_base <= src_r;
              rd_n    <= p_units;
              wbase   <= dst_r;
              p_first <= '1';
              if mono = '1' then
                pass   <= 0;
                p_last <= '1';
              else
                pass    <= 1;
                p_last  <= '0';
                pass3_r <= '1';
              end if;
            end if;
          elsif cc /= C_N then
            cc <= cc + 1;
          end if;

        when S_SCAT =>
          -- G_INDEX: and the expander is empty
          if rd_go = '0' and rd_done = '1' and r0_lv = '0' and x_idle = '1' then
            st <= S_SWAIT;
          end if;

        when S_SWAIT =>
          -- the stages are empty, cur is pushed, all writes have a response
          if m1_w = '0' and m1_e = '0' and e2_v = '0' and e3_v = '0' and cur_v = '0' and p2_v = '0'
             and push = '0' and wr_idle = '1' then
            p_first <= '0';
            if p_last = '1' then
              scat   <= '0';
              st     <= S_END;
            elsif pass = 1 then
              pass    <= 2;
              st      <= S_SCAT;
              rd_go   <= '1';
              rd_base <= dst_r;
              rd_n    <= units_r;
              wbase   <= tmp_r;
            else
              pass    <= 0;
              p_last  <= '1';
              st      <= S_SCAT;
              rd_go   <= '1';
              rd_base <= tmp_r;
              rd_n    <= units_r;
              wbase   <= dst_r;
            end if;
          end if;

        when S_END =>
          -- the END unit: one AW (2 beats) and two zero beats (end_proc)
          if end_ph = 2 then
            st <= S_BWAIT;
          end if;

        when S_BWAIT =>
          if push = '0' and wr_idle = '1' then
            st <= S_COMMIT;
          end if;

        when S_COMMIT =>
          if err_r = 0 then
            commit_r <= '1';
          else
            refused <= '1';
          end if;
          st       <= S_IDLE;
      end case;

      -- histogram pass: kept units, drops, order check (stage 0, first beat)
      if hist = '1' and r0_lv = '1' and p_rem = 0 and p_stop = '0' then
        if r0_d(31 downto 24) = C_OP_END then
          null;
        elsif p_cut = '1' then
          drop_r <= drop_r + 1;                -- cut by len
        elsif unsigned(r0_d(C_COORD_BITS-1 downto 0)) >= G_LINES then
          drop_r <= drop_r + 1;
        else
          units_r  <= units_r + r0_un;
          if G_INDEX then
            units_x_r <= units_x_r + r0_uxn;
          end if;
          any_kept <= '1';
          last_ord <= unsigned(r0_d(63 downto 48));
          if any_kept = '1' and unsigned(r0_d(63 downto 48)) < last_ord then
            mono <= '0';
          end if;
        end if;
      end if;

      -- Saturated error count: AXI responses and (G_PACK_FLAT) short tags
      -- that do not agree with the fetched vertex records.
      if st /= S_IDLE then
        v_e := resize(err_r, 9);
        if G_PACK_FLAT and x_flat_err = '1' then v_e := v_e + 1; end if;
        if r0_v = '1' and r0_err = '1' then
          v_e := v_e + 1;
        end if;
        if b_v = '1' and b_e = '1' then
          v_e := v_e + 1;
        end if;
        if v_e > 255 then
          err_r <= (others => '1');
        else
          err_r <= v_e(7 downto 0);
        end if;
      end if;

      if rst_i = '1' then
        st       <= S_IDLE;
        st_clr   <= '0';
        st_pf    <= '0';
        pend     <= '0';
        refused  <= '0';
        hist     <= '0';
        scat     <= '0';
        p_first  <= '0';
        commit_r <= '0';
      end if;
    end if;
  end process ctrl_p;

  -----------------------------------------------------------------------------
  -- read engine (bursts as sgpu_list_fetch) and stage 0 (read data register)
  -----------------------------------------------------------------------------
  rd_done <= '1' when (rd_rem = 0 or p_stop = '1') and ar_v = '0' and r_open = 0 and cool = '0' else '0';

  rd_p : process(clk_i)
    variable v_open : natural range 0 to G_MAX_OUT + 1;
    variable v_inf  : integer;
    variable room   : natural;
    variable ent    : natural;
  begin
    if rising_edge(clk_i) then
      v_open := r_open;
      v_inf  := inflight;
      cool   <= cool2;
      cool2  <= '0';
      fit_r  <= to_sl(ent_r > 0 and (scat = '0' or 2 * ent_r <= space_r));
      if ar_v = '1' and m_arready_i = '1' then
        ar_v   <= '0';
        if ar_fill = '0' then
          v_open := v_open + 1;
        end if;
      end if;
      -- stage 0 (rready = 1)
      r0_v    <= m_rvalid_i;
      r0_d    <= m_rdata_i;
      if G_INDEX then
        r0_u  <= units_of(m_rdata_i);
        r0_ux <= xunits_of(m_rdata_i);
      end if;
      r0_last <= m_rlast_i;
      r0_err  <= m_rresp_i(1) or m_rresp_i(0);
      if r0_lv = '1' then
        v_inf := v_inf - 1;
        if r0_last = '1' then
          v_open := v_open - 1;
        end if;
      end if;
      -- G_INDEX: the owner ring of the read bursts (line fill or list)
      if G_INDEX and r0_v = '1' and r0_last = '1' then
        own_rp <= (own_rp + 1) mod C_OWN;
      end if;
      -- next burst (registered space, length and compare, two clocks of rest after a start); a line fill first
      if f_ack = '1' then
        ar_v    <= '1';
        cool    <= '1';
        ar_addr <= f_addr;
        ar_len  <= f_len;
        ar_fill <= '1';
        own(own_wp) <= '1';
        own_wp  <= (own_wp + 1) mod C_OWN;
      elsif ar_v = '0' and cool = '0' and rd_go = '0' and p_stop = '0' and rd_rem /= 0
         and r_open < G_MAX_OUT and fit_r = '1' then
        ar_v    <= '1';
        cool    <= '1';
        cool2   <= '1';
        ar_fill <= '0';
        if G_INDEX then
          own(own_wp) <= '0';
          own_wp      <= (own_wp + 1) mod C_OWN;
        end if;
        ar_addr <= rd_addr;
        ar_len  <= to_unsigned(2 * ent_r - 1, 8);
        rd_addr <= rd_addr + to_unsigned(ent_r * 16, G_ADDR_W);
        rd_rem  <= rd_rem - ent_r;
        v_inf   := v_inf + 2 * ent_r;
      end if;
      if xp = '1' then
        space_r <= G_FIFO - C_SLACK - x_level - inflight;
      else
        space_r <= G_FIFO - C_SLACK - df_level - inflight;
      end if;
      room := (C_BOUND - to_integer(rd_addr(C_BOUNDB-1 downto 0))) / 16;
      ent  := room;
      if rd_rem < room then
        ent := to_integer(rd_rem(f_clog2(C_EPB+1)-1 downto 0));
      end if;
      ent_r <= ent;
      if rd_go = '1' then
        rd_addr <= rd_base;
        rd_rem  <= rd_n;
        cool    <= '1';
        cool2   <= '1';
      end if;
      r_open   <= v_open;
      inflight <= v_inf;
      if rst_i = '1' then
        ar_v     <= '0';
        r_open   <= 0;
        inflight <= 0;
        r0_v     <= '0';
        rd_rem   <= (others => '0');
        own_wp   <= 0;
        own_rp   <= 0;
        ar_fill  <= '0';
      end if;
    end if;
  end process rd_p;

  -----------------------------------------------------------------------------
  -- parse: entry starts in the read data, counter RAM addresses
  -----------------------------------------------------------------------------
  ra_y  <= to_unsigned(cc mod 2**C_YB, C_YB) when st = S_PREFIX else
           unsigned(r0_d(C_YB-1 downto 0));
  ra_ol <= to_unsigned(cc mod 256, 8) when st = S_PREFIX else unsigned(r0_d(55 downto 48));
  ra_oh <= to_unsigned(cc mod 256, 8) when st = S_PREFIX else unsigned(r0_d(63 downto 56));

  parse_p : process(clk_i)
    variable n    : natural range 1 to 7;
    variable inr  : boolean;
    variable keep : boolean;
  begin
    if rising_edge(clk_i) then
      m1_y  <= '0';
      m1_ol <= '0';
      m1_oh <= '0';
      m1_e  <= '0';
      m1_w  <= '0';
      m1_d  <= r0_d;
      m1_ay  <= unsigned(r0_d(C_YB-1 downto 0));
      m1_aol <= unsigned(r0_d(55 downto 48));
      m1_aoh <= unsigned(r0_d(63 downto 56));
      n   := r0_un;
      m1_n <= to_unsigned(n, 3);
      if G_INDEX then
        m1_nx <= to_unsigned(r0_uxn, 3);
      end if;
      inr := unsigned(r0_d(C_COORD_BITS-1 downto 0)) < G_LINES;
      if r0_lv = '1' and p_stop = '0' then
        if p_rem = 0 then
          -- unit 0, first beat: op, flags, y0 (word 0), order (word 1)
          if hist = '1' then
            if r0_d(31 downto 24) = C_OP_END or p_cut = '1' then
              p_stop <= '1';
            else
              p_units <= p_units + n;
              p_room  <= p_room - n;
              p_rem   <= 2 * n - 1;
              if inr then
                m1_y  <= '1';
                m1_ol <= '1';
                m1_oh <= '1';
              end if;
            end if;
          elsif scat = '1' then
            if p_cut = '1' then
              -- the entry has more units than the read has left (the source changed after the
              -- histogram): stop the pass, thus no write burst stays open
              p_stop <= '1';
            else
              keep   := inr or p_first = '0';
              p_room <= p_room - n;
              p_rem  <= 2 * n - 1;
              p_keep <= '1' when keep else '0';
              if keep then
                m1_e <= '1';
                m1_w <= '1';
                case pass is
                  when 0      => m1_y  <= '1';
                  when 1      => m1_ol <= '1';
                  when others => m1_oh <= '1';
                end case;
              end if;
            end if;
          end if;
        else
          p_rem <= p_rem - 1;
          m1_w  <= p_keep and scat;
        end if;
      end if;
      if rd_go = '1' then
        p_rem   <= 0;
        p_stop  <= '0';
        p_units <= (others => '0');
        p_room  <= rd_n;                       -- the units of this read (histogram: len)
      end if;
      if rst_i = '1' then
        p_rem  <= 0;
        p_stop <= '0';
      end if;
    end if;
  end process parse_p;

  -----------------------------------------------------------------------------
  -- counter RAMs: clear, read-modify-write (stage 1), prefix sums
  -----------------------------------------------------------------------------
  -- write port
  we_y  <= '1' when st_clr = '1' or (st_pf = '1' and pf_v = '1' and pf_a < G_LINES) or m1_y = '1' else '0';
  we_ol <= '1' when (st_clr = '1' and cc < 256) or (st_pf = '1' and pf_v = '1' and pf_a < 256) or m1_ol = '1'
           else '0';
  we_oh <= '1' when (st_clr = '1' and cc < 256) or (st_pf = '1' and pf_v = '1' and pf_a < 256) or m1_oh = '1'
           else '0';
  wa_y  <= to_unsigned(cc mod 2**C_YB, C_YB) when st_clr = '1' else
           to_unsigned(pf_a mod 2**C_YB, C_YB) when st_pf = '1' else m1_ay;
  wa_ol <= to_unsigned(cc mod 256, 8) when st_clr = '1' else
           to_unsigned(pf_a mod 256, 8) when st_pf = '1' else m1_aol;
  wa_oh <= to_unsigned(cc mod 256, 8) when st_clr = '1' else
           to_unsigned(pf_a mod 256, 8) when st_pf = '1' else m1_aoh;
  rmw   <= not (st_clr or st_pf);
  ad_y  <= (others => '0') when st_clr = '1' else s_y when st_pf = '1' else resize(m1_nk, cnt_t'length);
  ad_ol <= (others => '0') when st_clr = '1' else s_ol when st_pf = '1' else resize(m1_n, cnt_t'length);
  ad_oh <= (others => '0') when st_clr = '1' else s_oh when st_pf = '1' else resize(m1_n, cnt_t'length);
  -- pragma translate_off
  flags_chk : process(clk_i)
  begin
    if rising_edge(clk_i) then
      assert (st_clr = '1') = (st = S_CLR) and (st_pf = '1') = (st = S_PREFIX)
        report "sgpu_list_sort: st_clr/st_pf differ from st" severity failure;
    end if;
  end process flags_chk;
  -- pragma translate_on
  wd_y  <= (q_y and (q_y'range => rmw)) + ad_y;
  wd_ol <= (q_ol and (q_ol'range => rmw)) + ad_ol;
  wd_oh <= (q_oh and (q_oh'range => rmw)) + ad_oh;

  ram_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if we_y = '1' then
        ram_y(to_integer(wa_y)) <= wd_y;
      end if;
      if we_ol = '1' then
        ram_ol(to_integer(wa_ol)) <= wd_ol;
      end if;
      if we_oh = '1' then
        ram_oh(to_integer(wa_oh)) <= wd_oh;
      end if;
      q_y  <= ram_y(to_integer(ra_y));
      q_ol <= ram_ol(to_integer(ra_ol));
      q_oh <= ram_oh(to_integer(ra_oh));
    end if;
  end process ram_p;

  -- prefix: read address cc, one clock later the write of the sum at pf_a
  prefix_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      pf_v <= '0';
      -- line table: the same write as the prefix sum of the Y counter
      lt_we    <= st_pf and pf_v and to_sl(pf_a < G_LINES);
      lt_line  <= to_unsigned(pf_a mod 2**C_YB, lt_line'length);
      lt_start <= s_y(G_LT_BITS-1 downto 0);
      if st_clr = '1' then
        lt_ok <= '1';
      elsif shift_right(s_y, G_LT_BITS) /= 0 then
        lt_ok <= '0';
      end if;
      if st = S_PREFIX then
        if cc /= C_N then
          pf_v <= '1';
          pf_a <= cc;
        end if;
        if pf_v = '1' then
          if pf_a < G_LINES then
            s_y <= s_y + q_y;
          end if;
          if pf_a < 256 then
            s_ol <= s_ol + q_ol;
            s_oh <= s_oh + q_oh;
          end if;
        end if;
      else
        s_y  <= (others => '0');
        s_ol <= (others => '0');
        s_oh <= (others => '0');
      end if;
    end if;
  end process prefix_p;

  lt_we_o    <= lt_we;
  lt_line_o  <= lt_line;
  lt_start_o <= lt_start;
  lt_ok_o    <= lt_ok;

  -----------------------------------------------------------------------------
  -- stage 2 and 3: destination address of an entry, write bursts (merge)
  -----------------------------------------------------------------------------
  -- the two sums of stage 3 come straight from registers; the merge chooses between them and e3_a
  -- after the adders (keep: without it the synthesis puts the choice into an operand of the adder,
  -- behind the compare of the merge)
  e3_ax <= e3_a + resize(e3_b1 & "000", G_ADDR_W);   -- the start after the 4 KiB boundary
  e3_ae <= e3_a + resize(e3_b & "000", G_ADDR_W);    -- the end of the entry

  dst_p : process(clk_i)
    variable a    : addr_t;
    variable lo   : unsigned(12 downto 0);
    variable pb   : unsigned(4 downto 0);
    variable cont : boolean;
    variable ps   : boolean;
  begin
    if rising_edge(clk_i) then
      -- stage 2: the old counter value is the unit of the entry
      e2_v <= m1_e;
      e2_n <= m1_n;
      case pass is
        when 0      => e2_off <= q_y;
        when 1      => e2_off <= q_ol;
        when others => e2_off <= q_oh;
      end case;
      if xp = '1' then
        -- G_INDEX, the expanding pass: the entry starts of the expander
        e2_v   <= x_oe;
        e2_n   <= x_on;
        e2_off <= x_ooff;
      end if;
      -- stage 3: address, beats, 4 KiB boundary
      a     := wbase + shift_left(resize(e2_off, G_ADDR_W), 4);
      lo    := resize(a(11 downto 0), 13) + shift_left(resize(e2_n, 13), 4);
      e3_v  <= e2_v;
      e3_a  <= a;
      e3_b  <= shift_left(resize(e2_n, 5), 1);
      e3_x  <= '1' when lo > 4096 else '0';
      e3_b1 <= resize(shift_right(to_unsigned(4096, 13) - resize(a(11 downto 0), 13), 3), 5);

      -- merge and push (one push in each clock)
      push <= '0';
      ps   := false;
      if p2_v = '1' then
        push   <= '1';
        push_a <= p2_a;
        push_l <= resize(p2_b - 1, 4);
        p2_v   <= '0';
        ps     := true;
      elsif e3_v = '1' then
        idle_c <= 0;
        if e3_x = '1' then
          pb := e3_b1;
        else
          pb := e3_b;
        end if;
        cont := cur_v = '1' and e3_a = cur_e and e3_a(11 downto 0) /= 0 and cur_b + pb <= 16;
        if cont then
          if e3_x = '1' then
            -- cur with the part before the boundary is complete
            push   <= '1';
            push_a <= cur_a;
            push_l <= resize(cur_b + pb - 1, 4);
            cur_a  <= e3_ax;
            cur_e  <= e3_ae;
            cur_b  <= e3_b - e3_b1;
          else
            cur_b <= cur_b + pb;
            cur_e <= e3_ae;
          end if;
        else
          if cur_v = '1' then
            push   <= '1';
            push_a <= cur_a;
            push_l <= resize(cur_b - 1, 4);
            if e3_x = '1' then
              p2_v <= '1';                     -- the part before the boundary, next clock
              p2_a <= e3_a;
              p2_b <= e3_b1;
            end if;
          elsif e3_x = '1' then
            push   <= '1';
            push_a <= e3_a;
            push_l <= resize(e3_b1 - 1, 4);
          end if;
          cur_v <= '1';
          if e3_x = '1' then
            cur_a <= e3_ax;
            cur_b <= e3_b - e3_b1;
          else
            cur_a <= e3_a;
            cur_b <= e3_b;
          end if;
          cur_e <= e3_ae;
        end if;
      elsif cur_v = '1' then
        if idle_c /= 15 then
          idle_c <= idle_c + 1;
        end if;
        -- no entry for 15 clocks, or the end of the pass: push cur
        if idle_c = 15 or flush = '1' then
          push   <= '1';
          push_a <= cur_a;
          push_l <= resize(cur_b - 1, 4);
          cur_v  <= '0';
        end if;
      end if;
      -- S_END: the END unit (one burst of 2 beats)
      if st = S_END and end_ph = 0 then
        push   <= '1';
        push_a <= dst_r + shift_left(resize(units_k, G_ADDR_W), 4);
        push_l <= to_unsigned(1, 4);
      end if;
      if rst_i = '1' then
        cur_v <= '0';
        p2_v  <= '0';
        push  <= '0';
        e2_v  <= '0';
        e3_v  <= '0';
      end if;
    end if;
  end process dst_p;

  -- end of a scatter pass: no more entries come
  flush <= '1' when st = S_SWAIT and m1_e = '0' and e2_v = '0' and e3_v = '0' else '0';

  end_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if st = S_END then
        if end_ph /= 3 then
          end_ph <= end_ph + 1;
        end if;
      else
        end_ph <= 0;
      end if;
    end if;
  end process end_p;

  -----------------------------------------------------------------------------
  -- FIFOs: data beats, AW (address and length), W lengths
  -----------------------------------------------------------------------------
  df_wr <= '1' when (m1_w = '1' and xp = '0') or (x_owr = '1' and xp = '1') or (st = S_END and end_ph < 2) else '0';
  df_d  <= (others => '0') when st = S_END else x_od when xp = '1' else m1_d;

  data_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => 64, G_DEPTH => G_FIFO, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => df_wr, d_i => df_d, full_o => open,
              rd_i => df_rd, valid_o => df_valid, q_o => df_q, level_o => df_level);

  -- pragma translate_off
  af_chk_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      assert not (push = '1' and (af_level = G_FIFO/2 or lf_level = G_FIFO/2))
        report "sgpu_list_sort: AW FIFO overflow" severity failure;
    end if;
  end process af_chk_p;
  -- pragma translate_on

  af_d <= std_logic_vector(push_a) & std_logic_vector(push_l);

  -- depth of aw_fifo and len_fifo: a write burst in them has not started its W beats (the W beats wait for
  -- the AW, aw_credit), its at least 2 beats are in the data FIFO, thus at most G_FIFO / 2 bursts
  aw_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => G_ADDR_W + 4, G_DEPTH => G_FIFO/2, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => push, d_i => af_d, full_o => open,
              rd_i => af_rd, valid_o => af_valid, q_o => af_q, level_o => af_level);

  len_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => 4, G_DEPTH => G_FIFO/2, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => push, d_i => std_logic_vector(push_l),
              full_o => open, rd_i => lf_rd, valid_o => lf_valid, q_o => lf_q, level_o => lf_level);

  -----------------------------------------------------------------------------
  -- AW and W channels. The FIFO reads depend on registers only.
  -----------------------------------------------------------------------------
  af_rd <= '1' when af_valid = '1' and not (aw_v = '1' and aws_v = '1') and wo + 2 <= G_MAX_WR else '0';
  -- Bound the W lead by the two AW staging slots. Otherwise W can drain
  -- the data FIFO while AW is stalled and the address FIFO can overflow.
  df_rd <= '1' when df_valid = '1' and not (w_v = '1' and ws_v = '1')
                    and (w_left /= 0 or (lf_valid = '1' and aw_credit /= 0)) else '0';
  lf_rd <= '1' when df_rd = '1' and w_left = 0 else '0';

  wr_p : process(clk_i)
    variable vh, vs : std_logic;
    variable n_wo   : integer;
    variable beat   : std_logic_vector(64 downto 0);
  begin
    if rising_edge(clk_i) then
      n_wo := wo;
      -- AW: head and second register
      vh := aw_v;
      vs := aws_v;
      if aw_v = '1' and m_awready_i = '1' then
        n_wo := n_wo + 1;
        if aws_v = '1' then
          aw_d <= aws_d;
          vs   := '0';
        else
          vh := '0';
        end if;
      end if;
      if af_rd = '1' then
        if vh = '0' then
          vh   := '1';
          aw_d <= af_q;
        else
          vs    := '1';
          aws_d <= af_q;
        end if;
      end if;
      aw_v  <= vh;
      aws_v <= vs;

      if af_rd = '1' and lf_rd = '0' then
        aw_credit <= aw_credit + 1;
      elsif af_rd = '0' and lf_rd = '1' then
        aw_credit <= aw_credit - 1;
      end if;

      -- W: a beat from the data FIFO with its last flag
      if df_rd = '1' then
        if w_left = 0 then
          beat   := to_sl(lf_q = "0000") & df_q;
          w_left <= unsigned(lf_q);
        else
          beat   := to_sl(w_left = 1) & df_q;
          w_left <= w_left - 1;
        end if;
      end if;
      vh := w_v;
      vs := ws_v;
      if w_v = '1' and m_wready_i = '1' then
        if ws_v = '1' then
          w_d <= ws_d;
          vs  := '0';
        else
          vh := '0';
        end if;
      end if;
      if df_rd = '1' then
        if vh = '0' then
          vh  := '1';
          w_d <= beat;
        else
          vs   := '1';
          ws_d <= beat;
        end if;
      end if;
      w_v  <= vh;
      ws_v <= vs;

      -- B (bready = 1)
      b_v <= m_bvalid_i;
      b_e <= m_bresp_i(1) or m_bresp_i(0);
      if b_v = '1' then
        n_wo := n_wo - 1;
      end if;
      wo      <= n_wo;
      if rst_i = '1' then
        aw_v    <= '0';
        aws_v   <= '0';
        w_v     <= '0';
        ws_v    <= '0';
        w_left  <= (others => '0');
        aw_credit <= 0;
        wo      <= 0;
        b_v     <= '0';
      end if;
    end if;
  end process wr_p;

  wr_idle <= '1' when af_valid = '0' and aw_v = '0' and aws_v = '0' and df_valid = '0' and w_v = '0'
                      and ws_v = '0' and wo = 0 and b_v = '0' and lf_valid = '0' else '0';

  -----------------------------------------------------------------------------
  -- G_INDEX: the expander of the last pass (sgpu_list_expand)
  -----------------------------------------------------------------------------
  ix_g : if G_INDEX generate
    units_k <= resize(units_x_r, units_k'length);
    m1_nk   <= m1_nx;
    xp    <= scat and p_last;
    r0_fv <= r0_v and own(own_rp);
    r0_lv <= r0_v and not own(own_rp);
    f_ack <= '1' when ar_v = '0' and cool = '0' and f_req = '1' else '0';

    expand : entity work.sgpu_list_expand
      generic map (G_ADDR_W => G_ADDR_W, G_FIFO => G_FIFO, G_DF => G_FIFO, G_VC_LINES => G_VC_LINES,
                   G_LQ => G_LQ, G_FILLS => G_FILLS, G_VQ => 16, G_PACK_TRI => G_PACK_TRI,
                   G_PACK_FLAT => G_PACK_FLAT)
      port map (
        clk_i => clk_i, rst_i => rst_i, start_i => x_start, clr_busy_o => x_clr_busy, idle_o => x_idle,
        vb_base_i => vb_base_i, vb_limit_i => vb_limit_i,
        x_wr_i => m1_w and xp, x_d_i => m1_d, x_first_i => m1_e, x_off_i => q_y, x_nx_i => m1_nk,
        x_level_o => x_level,
        o_wr_o => x_owr, o_d_o => x_od, o_e_o => x_oe, o_off_o => x_ooff, o_n_o => x_on, df_level_i => df_level,
        f_req_o => f_req, f_addr_o => f_addr, f_len_o => f_len, f_ack_i => f_ack,
        fb_wr_i => r0_fv, fb_d_i => r0_d, fb_last_i => r0_last,
        in_o => idx_in_o, miss_o => idx_miss_o, err_o => idx_err_o, wait_o => idx_wait_o,
        flat_err_o => x_flat_err);
  end generate ix_g;

  nix_g : if not G_INDEX generate
    units_k    <= units_r;
    m1_nk      <= m1_n;
    xp         <= '0';
    r0_fv      <= '0';
    r0_lv      <= r0_v;
    f_ack      <= '0';
    f_req      <= '0';
    f_addr     <= (others => '0');
    f_len      <= (others => '0');
    x_clr_busy <= '0';
    x_idle     <= '1';
    x_level    <= 0;
    x_owr      <= '0';
    x_oe       <= '0';
    x_od       <= (others => '0');
    x_ooff     <= (others => '0');
    x_on       <= (others => '0');
    idx_in_o   <= (others => '0');
    idx_miss_o <= (others => '0');
    idx_err_o  <= (others => '0');
    idx_wait_o <= (others => '0');
  end generate nix_g;

  -----------------------------------------------------------------------------
  -- outputs
  -----------------------------------------------------------------------------
  m_araddr_o  <= std_logic_vector(ar_addr);
  m_arlen_o   <= std_logic_vector(ar_len);
  m_arsize_o  <= "011";
  m_arburst_o <= "01";
  m_arcache_o <= "0011";
  m_arprot_o  <= "000";
  m_arvalid_o <= ar_v;
  m_rready_o  <= '1';
  m_awaddr_o  <= aw_d(G_ADDR_W+3 downto 4);
  m_awlen_o   <= "0000" & aw_d(3 downto 0);
  m_awsize_o  <= "011";
  m_awburst_o <= "01";
  m_awcache_o <= "0011";
  m_awprot_o  <= "000";
  m_awvalid_o <= aw_v;
  m_wdata_o   <= w_d(63 downto 0);
  m_wstrb_o   <= (others => '1');
  m_wlast_o   <= w_d(64);
  m_wvalid_o  <= w_v;
  m_bready_o  <= '1';

  busy_o        <= '0' when st = S_IDLE else '1';
  pend_o        <= pend;
  commit_o      <= commit_r;
  commit_addr_o <= dst_r;
  units_o       <= units_k;
  drop_o        <= drop_r;
  err_o         <= err_r;
  pass3_o       <= pass3_r;
  refused_o     <= refused;
  clks_o        <= clks_r;

end architecture rtl;
