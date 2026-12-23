-------------------------------------------------------------------------------
-- Title      : System test of the transform and light unit (sgpu_core, G_HW_XFORM)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_xf_sys.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_core with G_HW_XFORM = true (and G_HW_SETUP, G_ZBUFFER, G_GOURAUD,
--   G_HW_SORT, G_HW_INDEX). G_DUMP is a frame of the
--   sgpuGL back end hwsim (SGPU_XF_DUMP, sw/sgpugl/gl_backend_hw.c): the
--   memory before the job (the CPU part of the list, the descriptors, the
--   vertex records and indices), the words that the job writes, the sorted
--   list after the expansion and the counters of the job model
--   (sgpu_xf_job). hwsim has compared that sorted list with the sorted list
--   of the software path of sgpuGL (bit for bit). G_REF is the overlay of
--   the sorted list (sgpu_ref_render -c 0x1027 G_DUMP.bin).
--   One memory (16 MiB at 0x10000000) for two AXI4 slave models with random
--   ready, latency and gaps: the list fetcher (m_axi_*) and the shared
--   master of the sort and the unit (m_sort_axi_*).
--     1  VERSION, CAPS (bit 7), CAPS2 = the CAPS2 of the dump
--     2  bank 7 (VB_BASE, VB_LIMIT), SORT_SRC/DST/TMP/LEN, XF_JOB, XF_OUT
--        (after the CPU part), XF_OUT_LEN, XF_CTRL = start | chain (as the
--        back end: SORT_TMP = SORT_SRC)
--     3  XF_CTRL busy (never busy and done), then done without AXI
--        errors; the sort starts by the chain and commits; the counters
--        XF_* = the counters of the model; XF_VCLKS + XF_FCLKS <= XF_CLKS
--        (with G_XF_DPIPE each one <= XF_CLKS);
--        XF_CLKS, XF_VCLKS, XF_FCLKS reported
--     4  the OUT16 records in the bank = the words of the model
--     5  SORT_UNITS and the sorted list in the destination = the list of
--        the dump (with END), LIST_ACTIVE = destination
--     2b the job without chain, at once a sort start into D1: the sort
--        waits (hold) for the unit and sorts the complete list
--        (2b and 2c only without G_XF_PORT: with it a sort does not wait for
--        the unit, the program keeps the sequence)
--     2c a sort into D0, at once the same job: the unit gets the shared
--        port after the sort; both lists and the counters again
--     2d (G_XF_PORT) a start while a start waits and a sort into the active
--        list: the sticky bits. Then job A with chain, and job B with chain
--        while the sort of A runs: B has its own job, list, bank, buffer and
--        destination. At the commit of A the bench destroys all input of A,
--        thus a register of A that B still uses gives a wrong list
--     6  2 frames: each pixel = tb_blend(G_REF, input), no LINE_MISS. With
--        G_XF_PORT job B (without chain) runs again and again beside them
--   G_OVERLOAD: a frame with more objects in a line than the walker can do in
--   time. Without the steps 2b and 2c; step 6 has no limit, it reports the
--   lines without the overlay, the wrong pixels and the jumps of the list
--   fetcher (G_LINE_SKIP, WALK_LIMIT bits 16 and 17) for each frame.
--   mon_port runs during all steps: no gap in the pending flag between a
--   start and the commit (TC2), the valid signals of the shared port keep
--   their values until ready, no open burst when the port changes its owner.
--   G_FORMAT: 0 64 x 24, 1 1280 x 720 (the size of the dump). G_PIXELS false:
--   steps 1 to 5 only (a 64 x 24 frame of es1gears has more objects in a
--   line than the fill unit can draw in the short line of format 0).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_tb_pkg.all;

entity tb_sgpu_xf_sys is
  generic (
    G_SEED       : integer  := 7;
    G_FORMAT     : natural  := 0;
    G_DUMP       : string   := "gears64_10.txt";
    G_REF        : string   := "gears64_10_ovl.hex";
    G_MAX_ACTIVE : positive := 512;
    G_FILL_W     : positive := 4;
    G_GAP        : natural  := 40;       -- percent of the clocks without ready or valid of the sort port model
    G_PIXELS     : boolean  := true;     -- step 6 (false: the job and the list only, for short runs)
    -- the unit (must give the CAPS2 of the dump)
    G_XF_COORD_W  : positive := 32;
    G_XF_LIGHTS   : positive := 8;
    G_XF_LIGHT_V  : boolean  := true;
    G_XF_TWO_SIDE : boolean  := true;
    G_XF_MULS     : positive := 3;
    G_XF_LMULS    : positive := 3;
    G_XF_VSTORE   : positive := 2048;
    G_XF_PROFILE  : boolean := false;
    G_XF_SHARE_MUL : boolean := false;
    G_XF_VPIPE     : boolean := false;
    G_XF_LPIPE     : boolean := false;
    G_XF_LFAST     : boolean := false;
    G_XF_LTAIL     : boolean := false;
    G_XF_LQUEUE    : boolean := false;
    G_XF_LAHEAD    : boolean := false;
    G_XF_FCHASE    : boolean := false;
    G_XF_COPY      : boolean := false;
    G_XF_DPIPE     : boolean := false;
    G_XF_LIGHT_SPEC : boolean := false;
    G_XF_LIGHT_FULL : boolean := false;  -- positional lights (a dump with SGPU_CAPS2 bit 28, needs G_XF_LIGHT_SPEC)
    G_XF_RASTER    : boolean := false;   -- raster units of the ITRI (a dump with SGPU_CAPS3 bit 19)
    G_XF_FOG       : boolean := false;   -- fog (a dump with SGPU_CAPS3 bit 20, needs G_XF_LIGHT_SPEC)
    G_XF_FOG_EXP   : boolean := false;   -- GL_EXP and GL_EXP2 fog (a dump with SGPU_CAPS3 bit 21)
    G_POLY_OFFSET  : boolean := false;   -- polygon offset of the setup and the unit (a dump with SGPU_CAPS3 bits 22, 23)
    -- raster options of the fill unit (the CAPS2 and CAPS3 of the dump)
    G_ZFUNC        : boolean := false;
    G_COLOR_MASK   : boolean := false;
    G_LOGIC_OP     : boolean := false;
    G_STENCIL      : boolean := false;
    G_BLEND_FULL   : boolean := false;
    G_SORT_SLICE   : boolean := false;
    G_XF_PORT      : boolean := false;  -- own AXI port of the unit, step 2d (a job while the sort before runs)
    G_XF_SHARE     : boolean := false;  -- with G_XF_PORT: the list fetcher reads through the port of the unit
    G_XF_B_OPEN    : natural := 1;      -- with G_XF_SHARE: open bursts of the unit at the shared port
    G_XF_B_DYN     : boolean := false;  -- with G_XF_B_OPEN > 1: 1 burst while the list fetcher needs data
    G_XF_WMERGE    : boolean := false;  -- write bursts of the unit of up to 64 bytes
    G_PACK_TRI     : boolean := false;  -- packed triangles in the sorted list (a dump with SGPU_CAPS3 bit 24)
    G_FAST_FILL    : boolean := false;  -- four lines, split color RAM, color hold and Z forward (as the Zybo)
    G_LATE_LIMIT   : boolean := false;  -- WALK_LIMIT 1024 (needs G_FAST_FILL)
    G_LINE_SKIP    : boolean := false;  -- WALK_LIMIT bit 16
    G_LATE_SKIP    : boolean := false;  -- WALK_LIMIT bit 17 (needs G_LINE_SKIP)
    G_OVERLOAD     : boolean := false;
    G_SETUP_STREAM : natural := 0;      -- sgpu_core G_SETUP_STREAM: plane dividers of the streaming setup
    G_PACK_FLAT    : boolean := false;
    G_STARTS       : string := ""  -- optional oracle: expanded unit offset for each line
    );
end entity tb_sgpu_xf_sys;

architecture sim of tb_sgpu_xf_sys is

  type tim_t is array (0 to 7) of positive;  -- HA HFP HS HBP VA VFP VS VBP
  function tim return tim_t is
  begin
    if G_FORMAT = 0 then
      return (64, 8, 8, 24, 24, 2, 2, 4);
    elsif G_FORMAT = 1 then
      return (1280, 110, 40, 220, 720, 5, 5, 20);
    else
      return (1920, 88, 44, 148, 1080, 4, 5, 36);
    end if;
  end function tim;

  constant T         : tim_t    := tim;
  constant C_HA      : positive := T(0);
  constant C_VA      : positive := T(4);
  constant C_HT      : positive := T(0) + T(1) + T(2) + T(3);
  constant C_VT      : positive := T(4) + T(5) + T(6) + T(7);
  constant C_LAT     : positive := 7;
  constant C_PRESENT : positive := C_HT * C_VT * 6;
  constant C_CORE_T  : time     := 6.667 ns;
  constant C_PIX_T   : time     := 13.468 ns / (1 + boolean'pos(G_FORMAT = 2));

  constant C_MEM   : natural := 16#10000000#;
  constant C_WORDS0 : natural := (4 + 3 * boolean'pos(G_FORMAT = 2) + 33 * boolean'pos(G_OVERLOAD)) * 1024 * 1024;
  constant C_WORDS : natural := C_WORDS0 + 2048 * 1024 * boolean'pos(G_XF_PORT);   -- and 8 MiB for the job B of step 2d
  constant C_CAPS  : natural := G_MAX_ACTIVE * 65536 + 32768 * boolean'pos(G_XF_PROFILE)
                                + 16384 * boolean'pos(G_FAST_FILL) + 256 * G_FILL_W + 128 + 64 + 16 + 8 + 7;

  type words_t is array (natural range <>) of integer;  -- 32-bit word xor 0x80000000
  type hdr_t is array (0 to 13) of natural;

  function to_word(i : integer) return std_logic_vector is
    variable r : std_logic_vector(31 downto 0);
  begin
    r := std_logic_vector(to_signed(i, 32));
    r(31) := not r(31);
    return r;
  end function to_word;

  function to_int(v : std_logic_vector(31 downto 0)) return integer is
    variable w : std_logic_vector(31 downto 0) := v;
  begin
    w(31) := not w(31);
    return to_integer(signed(w));
  end function to_int;

  function to_nat(v : std_logic_vector(31 downto 0)) return natural is   -- the counters are below 2^31
  begin
    return to_integer(unsigned(v(30 downto 0)));
  end function to_nat;

  -- the F line of the dump: W H caps caps2 job src cpu dst len bank bank_recs nw nx units
  impure function header return hdr_t is
    file f      : text;
    variable l  : line;
    variable c  : character;
    variable v  : std_logic_vector(31 downto 0);
    variable h  : hdr_t;
    variable st : file_open_status;
  begin
    file_open(st, f, G_DUMP, read_mode);
    assert st = open_ok report "cannot open " & G_DUMP severity failure;
    readline(f, l);
    read(l, c);
    assert c = 'F' report "dump: no F line" severity failure;
    for i in 0 to 13 loop
      hread(l, v);
      h(i) := to_integer(unsigned(v(30 downto 0)));   -- all fields are below 2^31
    end loop;
    file_close(f);
    return h;
  end function header;

  constant H        : hdr_t   := header;
  constant C_JOB    : natural := H(4);
  constant C_SRC    : natural := H(5);
  constant C_CPU    : natural := H(6);
  constant C_DST    : natural := H(7);
  constant C_LEN    : natural := H(8);
  constant C_BANK   : natural := H(9);
  constant C_BRECS  : natural := H(10);
  constant C_NW     : natural := H(11);
  constant C_NX     : natural := H(12);
  constant C_UNITS  : natural := H(13);
  -- the test bench sorts with SORT_LEN C_LEN2 (the list is short; the lost rule of the job does not change), into
  -- C_DST (D0) or C_D1, with the buffer of the order passes U (as the back end) or C_TMP
  constant C_LEN2   : natural := 65535 * boolean'pos(G_FORMAT /= 2) + C_LEN * boolean'pos(G_FORMAT = 2);
  constant C_D1     : natural := C_DST + 16 * (C_LEN2 + 1) + 4096;
  function temp_addr return natural is
  begin
    if G_FORMAT = 2 then
      return C_D1 + 16 * (C_LEN2 + 1);
    end if;
    return C_SRC + 2 * 1024 * 1024;
  end function temp_addr;
  constant C_TMP    : natural := temp_addr;
  -- job B of step 2d: list U, buffer of the order passes, job region with the bank
  constant C_UB     : natural := C_MEM + 4 * C_WORDS0;
  constant C_TB     : natural := C_UB + 16#110000#;
  constant C_JB     : natural := C_TB + 16#110000# + C_JOB mod 4096;
  constant C_BB     : natural := C_JB + C_BANK - C_JOB;

  type mem_pt is protected
    procedure set(a : natural; v : integer);
    impure function get(a : natural) return integer;
  end protected mem_pt;

  type mem_pt is protected body
    variable m : words_t(0 to C_WORDS-1) := (others => 0);
    procedure set(a : natural; v : integer) is
    begin
      m(a) := v;
    end procedure set;
    impure function get(a : natural) return integer is
    begin
      return m(a);
    end function get;
  end protected body mem_pt;

  shared variable mem : mem_pt;

  type xw_t is record
    a : natural;   -- word index
    v : integer;
  end record xw_t;
  type xws_t is array (natural range <>) of xw_t;

  signal core_clk, vid_clk : std_logic := '0';
  signal core_rst, vid_rst : std_logic := '1';
  signal done     : boolean := false;
  signal loaded   : boolean := false;

  signal awaddr, araddr : std_logic_vector(11 downto 0) := (others => '0');
  signal awvalid, wvalid, bready, arvalid, rready : std_logic := '0';
  signal awready, wready, bvalid, arready, rvalid : std_logic;
  signal wdata, rdata : std_logic_vector(31 downto 0) := (others => '0');
  signal bresp, rresp : std_logic_vector(1 downto 0);

  signal m_araddr  : std_logic_vector(31 downto 0);
  signal m_arlen   : std_logic_vector(7 downto 0);
  signal m_arsize  : std_logic_vector(2 downto 0);
  signal m_arburst : std_logic_vector(1 downto 0);
  signal m_arvalid, m_rready : std_logic;
  signal m_arready : std_logic := '0';
  signal m_rdata   : std_logic_vector(63 downto 0) := (others => '0');
  signal m_rlast, m_rvalid : std_logic := '0';
  signal irq       : std_logic;

  -- the ports of the sort (0) and, with G_XF_PORT, of the unit (1); without it both use port 0
  type port_t is record
    araddr, awaddr   : std_logic_vector(31 downto 0);
    arlen, awlen     : std_logic_vector(7 downto 0);
    arsize, awsize   : std_logic_vector(2 downto 0);
    arburst, awburst : std_logic_vector(1 downto 0);
    arvalid, rready, awvalid, wvalid, wlast, bready : std_logic;
    wdata            : std_logic_vector(63 downto 0);
    wstrb            : std_logic_vector(7 downto 0);
    arready, awready, wready, rlast, rvalid, bvalid : std_logic;
    rdata            : std_logic_vector(63 downto 0);
  end record port_t;
  type ports_t is array (0 to 1) of port_t;
  signal sq : ports_t;
  type nat2_t is array (0 to 1) of natural;
  signal n_open   : nat2_t := (others => 0);    -- open read and write bursts of a port
  signal n_both   : natural := 0;               -- clocks with open bursts in both ports
  signal n_wd1    : nat2_t := (others => 0);    -- beats of the sort into D1
  signal trash_en : boolean := false;           -- step 2d: destroy the input of A at the next commit
  signal trashed  : boolean := false;

  signal in_de, in_hs, in_vs : std_logic := '0';
  signal in_data  : std_logic_vector(23 downto 0) := (others => '0');
  signal out_de, out_hs, out_vs : std_logic;
  signal out_data : std_logic_vector(23 downto 0);

  signal chk_mode   : natural := 0;
  signal mon_c      : boolean := false;   -- step 2c: no sort write into D0 after the first read of the job
  signal checked    : natural := 0;
  signal wrong, n_jump : natural := 0;
  signal out_frames : natural := 0;

  type q_t is record
    addr, len : natural;
    t         : time;
  end record q_t;
  type q_arr_t is array (0 to 15) of q_t;
  signal q : q_arr_t;
  signal ar_cnt, r_cnt : natural := 0;


  signal n_fetch : natural := 0;   -- beats that mon_fetch checked
  signal fetch_lat_max, fetch_lat_sum, fetch_lat_n : natural := 0;
begin

  assert C_SRC >= C_MEM and C_D1 + 16 * (C_LEN2 + 1) <= C_MEM + 4 * C_WORDS and C_UNITS <= C_LEN2
         and C_SRC + 16 * (C_LEN2 + 1) <= C_TMP and C_TMP + 16 * C_LEN2 <= C_MEM + 4 * C_WORDS
         and (C_TMP >= C_D1 + 16 * (C_LEN2 + 1) or C_TMP + 16 * C_LEN2 <= C_JOB)
    report "the dump does not fit the memory of the test bench" severity failure;

  core_clk <= not core_clk after C_CORE_T / 2 when not done;
  vid_clk  <= not vid_clk after C_PIX_T / 2 when not done;

  dut : entity work.sgpu_core
    generic map (
      G_PPC => 1, G_FILL_W => G_FILL_W, G_MAX_WIDTH => maximum(1280, C_HA), G_NUM_RECT => 4,
      G_LIST_DATA_W => 64, G_MAX_ACTIVE => G_MAX_ACTIVE, G_PRESENT_CLKS => C_PRESENT,
      G_H_ACTIVE => T(0), G_H_FP => T(1), G_H_SYNC => T(2), G_H_BP => T(3),
      G_V_ACTIVE => T(4), G_V_FP => T(5), G_V_SYNC => T(6), G_V_BP => T(7),
      G_HW_SETUP => true, G_ZBUFFER => true, G_GOURAUD => true, G_HW_SORT => true,
      G_HW_INDEX => true,
      G_HW_XFORM => true, G_XF_COORD_W => G_XF_COORD_W, G_XF_LIGHTS => G_XF_LIGHTS,
      G_XF_LIGHT_V => G_XF_LIGHT_V, G_XF_TWO_SIDE => G_XF_TWO_SIDE,
      G_XF_MULS => G_XF_MULS, G_XF_LMULS => G_XF_LMULS, G_XF_VSTORE => G_XF_VSTORE,
       G_XF_PROFILE => G_XF_PROFILE, G_XF_SHARE_MUL => G_XF_SHARE_MUL, G_XF_VPIPE => G_XF_VPIPE,
        G_XF_LPIPE => G_XF_LPIPE, G_XF_LFAST => G_XF_LFAST, G_XF_LTAIL => G_XF_LTAIL, G_XF_LQUEUE => G_XF_LQUEUE, G_XF_LAHEAD => G_XF_LAHEAD, G_XF_FCHASE => G_XF_FCHASE, G_XF_COPY => G_XF_COPY, G_XF_DPIPE => G_XF_DPIPE,
        G_XF_LIGHT_SPEC => G_XF_LIGHT_SPEC, G_XF_LIGHT_FULL => G_XF_LIGHT_FULL, G_XF_RASTER => G_XF_RASTER, G_XF_FOG => G_XF_FOG,
        G_XF_FOG_EXP => G_XF_FOG_EXP,
        G_POLY_OFFSET => G_POLY_OFFSET,
        G_ZFUNC => G_ZFUNC, G_COLOR_MASK => G_COLOR_MASK, G_LOGIC_OP => G_LOGIC_OP, G_STENCIL => G_STENCIL,
        G_BLEND_FULL => G_BLEND_FULL,
        G_SORT_SLICE => G_SORT_SLICE, G_XF_PORT => G_XF_PORT, G_XF_SHARE => G_XF_SHARE, G_XF_B_OPEN => G_XF_B_OPEN, G_XF_B_DYN => G_XF_B_DYN, G_XF_WMERGE => G_XF_WMERGE, G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT,
        G_FOUR_LINES => G_FAST_FILL, G_SPLIT_COLOR => G_FAST_FILL, G_COLOR_HOLD => G_FAST_FILL,
        G_Z_FORWARD => G_FAST_FILL, G_LATE_LIMIT => G_LATE_LIMIT, G_LINE_SKIP => G_LINE_SKIP,
        G_SETUP_STREAM => G_SETUP_STREAM)
    port map (
      core_clk_i => core_clk, core_rst_i => core_rst,
      s_axi_awaddr => awaddr, s_axi_awvalid => awvalid, s_axi_awready => awready,
      s_axi_wdata => wdata, s_axi_wstrb => "1111", s_axi_wvalid => wvalid, s_axi_wready => wready,
      s_axi_bresp => bresp, s_axi_bvalid => bvalid, s_axi_bready => bready,
      s_axi_araddr => araddr, s_axi_arvalid => arvalid, s_axi_arready => arready,
      s_axi_rdata => rdata, s_axi_rresp => rresp, s_axi_rvalid => rvalid, s_axi_rready => rready,
      m_axi_araddr => m_araddr, m_axi_arlen => m_arlen, m_axi_arsize => m_arsize,
      m_axi_arburst => m_arburst, m_axi_arcache => open, m_axi_arprot => open,
      m_axi_arvalid => m_arvalid, m_axi_arready => m_arready,
      m_axi_rdata => m_rdata, m_axi_rresp => "00", m_axi_rlast => m_rlast, m_axi_rvalid => m_rvalid,
      m_axi_rready => m_rready,
      m_sort_axi_araddr => sq(0).araddr, m_sort_axi_arlen => sq(0).arlen, m_sort_axi_arsize => sq(0).arsize,
      m_sort_axi_arburst => sq(0).arburst, m_sort_axi_arcache => open, m_sort_axi_arprot => open,
      m_sort_axi_arvalid => sq(0).arvalid, m_sort_axi_arready => sq(0).arready,
      m_sort_axi_rdata => sq(0).rdata, m_sort_axi_rresp => "00", m_sort_axi_rlast => sq(0).rlast,
      m_sort_axi_rvalid => sq(0).rvalid, m_sort_axi_rready => sq(0).rready,
      m_sort_axi_awaddr => sq(0).awaddr, m_sort_axi_awlen => sq(0).awlen, m_sort_axi_awsize => sq(0).awsize,
      m_sort_axi_awburst => sq(0).awburst, m_sort_axi_awcache => open, m_sort_axi_awprot => open,
      m_sort_axi_awvalid => sq(0).awvalid, m_sort_axi_awready => sq(0).awready,
      m_sort_axi_wdata => sq(0).wdata, m_sort_axi_wstrb => sq(0).wstrb, m_sort_axi_wlast => sq(0).wlast,
      m_sort_axi_wvalid => sq(0).wvalid, m_sort_axi_wready => sq(0).wready,
      m_sort_axi_bresp => "00", m_sort_axi_bvalid => sq(0).bvalid, m_sort_axi_bready => sq(0).bready,
      m_xf_axi_araddr => sq(1).araddr, m_xf_axi_arlen => sq(1).arlen, m_xf_axi_arsize => sq(1).arsize,
      m_xf_axi_arburst => sq(1).arburst, m_xf_axi_arcache => open, m_xf_axi_arprot => open,
      m_xf_axi_arvalid => sq(1).arvalid, m_xf_axi_arready => sq(1).arready,
      m_xf_axi_rdata => sq(1).rdata, m_xf_axi_rresp => "00", m_xf_axi_rlast => sq(1).rlast,
      m_xf_axi_rvalid => sq(1).rvalid, m_xf_axi_rready => sq(1).rready,
      m_xf_axi_awaddr => sq(1).awaddr, m_xf_axi_awlen => sq(1).awlen, m_xf_axi_awsize => sq(1).awsize,
      m_xf_axi_awburst => sq(1).awburst, m_xf_axi_awcache => open, m_xf_axi_awprot => open,
      m_xf_axi_awvalid => sq(1).awvalid, m_xf_axi_awready => sq(1).awready,
      m_xf_axi_wdata => sq(1).wdata, m_xf_axi_wstrb => sq(1).wstrb, m_xf_axi_wlast => sq(1).wlast,
      m_xf_axi_wvalid => sq(1).wvalid, m_xf_axi_wready => sq(1).wready,
      m_xf_axi_bresp => "00", m_xf_axi_bvalid => sq(1).bvalid, m_xf_axi_bready => sq(1).bready,
      irq_o => irq,
      vid_clk_i => vid_clk, vid_rst_i => vid_rst,
      in_de_i => in_de, in_hs_i => in_hs, in_vs_i => in_vs, in_data_i => in_data,
      out_de_o => out_de, out_hs_o => out_hs, out_vs_o => out_vs, out_data_o => out_data);

  -----------------------------------------------------------------------------
  -- memory: garbage, then the W words of the dump; the X, L and S lines
  -----------------------------------------------------------------------------
  load_p : process
    file f      : text;
    variable l  : line;
    variable c  : character;
    variable a, v : std_logic_vector(31 downto 0);
    variable nw : natural := 0;
    variable st : file_open_status;
  begin
    for i in 0 to C_WORDS - 1 loop
      mem.set(i, ((i mod 65536) * 7919 + 12345) mod 2**30 - 2**29);
    end loop;
    -- the job regions (after the list U, a descriptor can be before C_JOB) and the bank: 0 as in the model
    for i in (minimum(C_JOB, C_SRC + 16 * (C_LEN + 1)) - C_MEM) / 4 to (C_DST - C_MEM) / 4 - 1 loop
      mem.set(i, integer'low);
    end loop;
    -- the CPU part of the list: 0 as in the model (the dump has no W line for a word 0, e.g. the
    -- raster word 3 of a TRI or the empty words of a TRAP)
    for i in (C_SRC - C_MEM) / 4 to (C_SRC - C_MEM) / 4 + 4 * C_CPU - 1 loop
      mem.set(i, integer'low);
    end loop;
    file_open(st, f, G_DUMP, read_mode);
    readline(f, l);   -- F
    while not endfile(f) loop
      readline(f, l);
      read(l, c);
      if c = 'W' then
        hread(l, a);
        hread(l, v);
        mem.set((to_integer(unsigned(a)) - C_MEM) / 4, to_int(v));
        nw := nw + 1;
      end if;
    end loop;
    file_close(f);
    assert nw = C_NW report "dump: W line count" severity failure;
    -- the U region after the CPU part keeps the garbage (the unit writes the ITRI units and END)
    loaded <= true;
    wait;
  end process load_p;

  -----------------------------------------------------------------------------
  -- AXI4 read slave of the list fetcher
  -----------------------------------------------------------------------------
  ar_p : process
    variable s1, s2 : positive := 5;
    variable r      : real;
  begin
    s1 := G_SEED + 3;
    loop
      wait until rising_edge(core_clk);
      assert not (G_XF_SHARE and m_arvalid = '1') report "G_XF_SHARE: a read at the port of the list fetcher" severity failure;
      if m_arvalid = '1' and m_arready = '1' then
        assert m_arburst = "01" and m_arsize = "011" report "burst is not INCR of 8 bytes" severity failure;
        uniform(s1, s2, r);
        q(ar_cnt mod 16) <= (to_integer(unsigned(m_araddr)) - C_MEM, to_integer(unsigned(m_arlen)) + 1,
                             now + (3 + integer(r * 30.0)) * C_CORE_T);
        ar_cnt <= ar_cnt + 1;
      end if;
      uniform(s1, s2, r);
      m_arready <= '1' when r < 0.6 else '0';
    end loop;
  end process ar_p;

  r_p : process
    variable s1, s2 : positive := 9;
    variable r      : real;
    variable b      : q_t;
    variable k      : natural;
  begin
    s1 := G_SEED + 17;
    loop
      wait until rising_edge(core_clk);
      assert m_rready = '1' report "rready is 0" severity failure;
      m_rvalid <= '0';
      m_rlast  <= '0';
      if r_cnt < ar_cnt then
        b := q(r_cnt mod 16);
        if now >= b.t then
          k := 0;
          while k < b.len loop
            uniform(s1, s2, r);
            if r < 0.8 then
              m_rdata  <= to_word(mem.get(b.addr / 4 + 2*k + 1)) & to_word(mem.get(b.addr / 4 + 2*k));
              m_rvalid <= '1';
              m_rlast  <= '1' when k = b.len - 1 else '0';
              k := k + 1;
            else
              m_rvalid <= '0';
              m_rlast  <= '0';
            end if;
            wait until rising_edge(core_clk);
          end loop;
          m_rvalid <= '0';
          m_rlast  <= '0';
          r_cnt    <= r_cnt + 1;
        end if;
      end if;
    end loop;
  end process r_p;

  -----------------------------------------------------------------------------
  -- AXI4 read and write slave of the shared port (sort and unit)
  -----------------------------------------------------------------------------
  ports_g : for p in 0 to boolean'pos(G_XF_PORT) generate
  sort_slave : process
    type burst_t is record
      addr, len : natural;
      t         : time;
    end record burst_t;
    type bq_t is array (0 to 63) of burst_t;
    variable arq, awq, bq : bq_t;
    -- W beats before their AW (allowed by AXI4: the unit can send the data first)
    type wq_t is array (0 to 255) of std_logic_vector(64 downto 0);
    variable wq     : wq_t;
    variable wq_w, wq_r : natural := 0;
    variable wb     : std_logic_vector(64 downto 0);
    variable ar_w, ar_r, aw_w, aw_r, b_w, b_r : natural := 0;
    variable rk, wk : natural := 0;
    variable s1, s2 : positive := 3;
    variable r      : real;
    variable a      : natural;
    variable gap    : real := real(G_GAP) / 100.0;
    variable job_rd : boolean := false;
    variable n_d1v  : natural := 0;
  begin
    s1 := G_SEED + 29 + 100 * p;
    sq(p).arready <= '0';
    sq(p).awready <= '0';
    sq(p).wready  <= '0';
    sq(p).rvalid  <= '0';
    sq(p).rlast   <= '0';
    sq(p).bvalid  <= '0';
    sq(p).rdata   <= (others => '0');
    loop
      wait until rising_edge(core_clk);
      assert sq(p).rready = '1' and sq(p).bready = '1' report "sort port: rready or bready is 0" severity failure;
      if sq(p).arvalid = '1' and sq(p).arready = '1' then
        assert sq(p).arburst = "01" and sq(p).arsize = "011" report "sort port: AR is not INCR of 8 bytes" severity failure;
        a := to_integer(unsigned(sq(p).araddr));
        assert a >= C_MEM and a + 8 * (to_integer(unsigned(sq(p).arlen)) + 1) <= C_MEM + 4 * C_WORDS
          report "sort port: read outside the memory: " & to_hstring(sq(p).araddr) severity failure;
        assert a / 4096 = (a + 8 * to_integer(unsigned(sq(p).arlen))) / 4096
          report "sort port: read burst crosses 4 KiB" severity failure;
        if mon_c and a >= C_JOB and a < C_BANK then
          job_rd := true;   -- the unit reads its job (descriptors, records, indices; the expander reads the bank)
        end if;
        uniform(s1, s2, r);
        arq(ar_w mod 64) := (a - C_MEM, to_integer(unsigned(sq(p).arlen)) + 1, now + (3 + integer(r * 30.0)) * C_CORE_T);
        ar_w := ar_w + 1;
      end if;
      uniform(s1, s2, r);
      sq(p).arready <= '1' when r >= gap else '0';
      sq(p).rvalid <= '0';
      sq(p).rlast  <= '0';
      if ar_r < ar_w and now >= arq(ar_r mod 64).t then
        uniform(s1, s2, r);
        if r >= gap * 0.5 then
          a := arq(ar_r mod 64).addr / 4 + 2 * rk;
          sq(p).rdata  <= to_word(mem.get(a + 1)) & to_word(mem.get(a));
          sq(p).rvalid <= '1';
          if rk = arq(ar_r mod 64).len - 1 then
            sq(p).rlast <= '1';
            rk      := 0;
            ar_r    := ar_r + 1;
          else
            rk := rk + 1;
          end if;
        end if;
      end if;
      if sq(p).awvalid = '1' and sq(p).awready = '1' then
        assert sq(p).awburst = "01" and sq(p).awsize = "011" report "sort port: AW is not INCR of 8 bytes" severity failure;
        a := to_integer(unsigned(sq(p).awaddr));
        -- writes: the list U (ITRI units, the order passes), the bank, the destination
        assert (a >= C_SRC and a < C_SRC + 16 * (C_LEN2 + 1)) or (a >= C_TMP and a < C_TMP + 16 * C_LEN2)
               or (a >= C_BANK and a < C_BANK + 16 * C_BRECS)
               or (G_XF_PORT and ((a >= C_UB and a < C_UB + 16 * (C_LEN2 + 1)) or (a >= C_TB and a < C_TB + 16 * C_LEN2)
                                  or (a >= C_BB and a < C_BB + 16 * C_BRECS)))
               or (a >= C_DST and a < C_DST + 16 * (C_LEN2 + 1)) or (a >= C_D1 and a < C_D1 + 16 * (C_LEN2 + 1))
          report "sort port: write outside the buffers at " & to_hstring(sq(p).awaddr) severity failure;
        assert a / 4096 = (a + 8 * to_integer(unsigned(sq(p).awlen))) / 4096
          report "sort port: write burst crosses 4 KiB" severity failure;
        -- the bank only from the unit, the sorted lists only from the sort
        assert not G_XF_PORT or p = 1 or not ((a >= C_BANK and a < C_BANK + 16 * C_BRECS)
                                              or (a >= C_BB and a < C_BB + 16 * C_BRECS))
          report "port of the sort: write into the bank" severity failure;
        assert not G_XF_PORT or p = 0 or not (a >= C_DST and a < C_D1 + 16 * (C_LEN2 + 1))
          report "port of the unit: write into a sorted list" severity failure;
        if p = 0 and a >= C_D1 and a < C_D1 + 16 * (C_LEN2 + 1) then
          n_d1v := n_d1v + to_integer(unsigned(sq(p).awlen)) + 1;
        end if;
        assert not (mon_c and not G_XF_PORT and job_rd and a >= C_DST and a < C_DST + 16 * (C_LEN2 + 1))
          report "step 2c: a sort write after the unit started (the shared port interleaves)" severity failure;
        if not mon_c then
          job_rd := false;
        end if;
        awq(aw_w mod 64) := (a - C_MEM, to_integer(unsigned(sq(p).awlen)) + 1, 0 ns);
        aw_w := aw_w + 1;
      end if;
      uniform(s1, s2, r);
      sq(p).awready <= '1' when r >= gap else '0';
      if sq(p).wvalid = '1' and sq(p).wready = '1' then
        assert sq(p).wstrb = x"FF" report "sort port: wstrb" severity failure;
        assert wq_w - wq_r < 256 report "sort port: more than 256 W beats before their AW" severity failure;
        wq(wq_w mod 256) := sq(p).wlast & sq(p).wdata;
        wq_w := wq_w + 1;
      end if;
      while wq_r < wq_w and aw_r < aw_w loop
        wb   := wq(wq_r mod 256);
        wq_r := wq_r + 1;
        a := awq(aw_r mod 64).addr / 4 + 2 * wk;
        mem.set(a, to_int(wb(31 downto 0)));
        mem.set(a + 1, to_int(wb(63 downto 32)));
        if wk = awq(aw_r mod 64).len - 1 then
          assert wb(64) = '1' report "sort port: wlast is 0 at the last beat" severity failure;
          uniform(s1, s2, r);
          bq(b_w mod 64) := (0, 0, now + (1 + integer(r * 20.0)) * C_CORE_T);
          b_w  := b_w + 1;
          wk   := 0;
          aw_r := aw_r + 1;
        else
          assert wb(64) = '0' report "sort port: wlast is 1 before the last beat" severity failure;
          wk := wk + 1;
        end if;
      end loop;
      uniform(s1, s2, r);
      sq(p).wready <= '1' when aw_r < aw_w and r >= gap * 0.7 else '0';
      sq(p).bvalid <= '0';
      if b_r < b_w and now >= bq(b_r mod 64).t then
        sq(p).bvalid <= '1';
        b_r      := b_r + 1;
      end if;
      n_wd1(p) <= n_d1v;
      n_open(p) <= ar_w - ar_r + aw_w - b_r;
    end loop;
  end process sort_slave;
  end generate ports_g;
  no_port1_g : if not G_XF_PORT generate
    sq(1).arready <= '0';
    sq(1).awready <= '0';
    sq(1).wready  <= '0';
    sq(1).rvalid  <= '0';
    sq(1).rlast   <= '0';
    sq(1).bvalid  <= '0';
    sq(1).rdata   <= (others => '0');
  end generate no_port1_g;

  -----------------------------------------------------------------------------
  -- video source (as tb_sgpu_s03)
  -----------------------------------------------------------------------------
  source : process(vid_clk)
    variable hh, f : natural := 0;
    variable v     : natural := C_VA / 3 + 1;
    variable r, g, b : natural;
  begin
    if rising_edge(vid_clk) then
      if hh < C_HA and v < C_VA then
        in_de <= '1';
        r := (hh * 13 + v * 7 + f * 5 + G_SEED) mod 256;
        g := (hh * 3 + v * 11 + f) mod 256;
        b := (hh + v * hh + f * 3) mod 256;
        in_data <= std_logic_vector(to_unsigned(r, 8) & to_unsigned(g, 8) & to_unsigned(b, 8));
      else
        in_de   <= '0';
        in_data <= (others => '0');
      end if;
      if hh >= T(0) + T(1) and hh < T(0) + T(1) + T(2) then in_hs <= '1'; else in_hs <= '0'; end if;
      if v >= T(4) + T(5) and v < T(4) + T(5) + T(6) then in_vs <= '1'; else in_vs <= '0'; end if;
      hh := hh + 1;
      if hh = C_HT then
        hh := 0;
        v  := v + 1;
        if v = C_VT then
          v := 0;
          f := f + 1;
        end if;
      end if;
    end if;
  end process source;

  -----------------------------------------------------------------------------
  -- output check (mode 2: output = blend(reference, input))
  -----------------------------------------------------------------------------
  check : process
    type hist_t is array (0 to C_LAT) of std_logic_vector(26 downto 0);
    variable hist   : hist_t := (others => (others => '0'));
    variable cur    : std_logic_vector(26 downto 0);
    variable exp    : std_logic_vector(26 downto 0);
    variable ox, oy : natural := 0;
    variable de_d, vs_d, vs_seen : std_logic := '0';
    variable in_frame : boolean := false;
    variable argb   : std_logic_vector(31 downto 0);
    variable a, c, vv : natural;
    impure function load_ref return words_t is
      file f      : text;
      variable l  : line;
      variable v  : std_logic_vector(31 downto 0);
      variable p  : words_t(0 to C_HA * C_VA - 1) := (others => integer'low);
      variable st : file_open_status;
    begin
      file_open(st, f, G_REF, read_mode);
      assert st = open_ok report "cannot open " & G_REF severity failure;
      for i in p'range loop
        readline(f, l);
        hread(l, v);
        p(i) := to_int(v);
      end loop;
      file_close(f);
      return p;
    end function load_ref;
    variable ref : words_t(0 to C_HA * C_VA - 1) := load_ref;
  begin
    wait until rising_edge(vid_clk);
    hist(1 to C_LAT) := hist(0 to C_LAT-1);
    hist(0) := in_de & in_hs & in_vs & in_data;
    cur  := out_de & out_hs & out_vs & out_data;
    exp  := hist(C_LAT);
    if out_vs /= vs_d then
      vs_seen := '1';
    end if;
    if out_de = '1' and de_d = '0' then
      ox := 0;
      if vs_seen = '1' then
        vs_seen := '0';
        if in_frame then
          out_frames <= out_frames + 1;
        end if;
        in_frame := true;
        oy       := 0;
      else
        oy := oy + 1;
      end if;
    elsif out_de = '1' then
      ox := ox + 1;
    end if;
    de_d := out_de;
    vs_d := out_vs;
    if chk_mode = 2 and in_frame then
      assert cur(26 downto 24) = exp(26 downto 24) report "sync signals" severity failure;
      if out_de = '1' then
        argb := to_word(ref(oy * C_HA + ox));
        a := to_integer(unsigned(argb(31 downto 24)));
        for k in 0 to 2 loop
          c  := to_integer(unsigned(argb(k*8+7 downto k*8)));
          vv := to_integer(unsigned(exp(k*8+7 downto k*8)));
          exp(k*8+7 downto k*8) := std_logic_vector(to_unsigned(tb_blend(c, vv, a), 8));
        end loop;
        wrong <= wrong + boolean'pos(cur(23 downto 0) /= exp(23 downto 0));
        assert G_OVERLOAD or cur(23 downto 0) = exp(23 downto 0)
          report "pixel (" & integer'image(ox) & "," & integer'image(oy) & "): got " & to_hstring(cur(23 downto 0))
                 & ", expected " & to_hstring(exp(23 downto 0))
          severity failure;
        checked <= checked + 1;
      end if;
    end if;
  end process check;

  -----------------------------------------------------------------------------
  -- stimulus
  -----------------------------------------------------------------------------
  stim : process
    variable d, miss0 : std_logic_vector(31 downto 0);
    variable n0       : natural;
    variable t0       : time;

    procedure axw(addr : natural; data : std_logic_vector(31 downto 0)) is
    begin
      wait until rising_edge(core_clk);
      awaddr  <= std_logic_vector(to_unsigned(addr, 12));
      wdata   <= data;
      awvalid <= '1';
      wvalid  <= '1';
      bready  <= '1';
      loop
        wait until rising_edge(core_clk);
        exit when awready = '1';
      end loop;
      awvalid <= '0';
      wvalid  <= '0';
      loop
        exit when bvalid = '1';
        wait until rising_edge(core_clk);
      end loop;
      wait until rising_edge(core_clk);
      bready <= '0';
    end procedure axw;

    procedure axr(addr : natural; data : out std_logic_vector(31 downto 0)) is
    begin
      wait until rising_edge(core_clk);
      araddr  <= std_logic_vector(to_unsigned(addr, 12));
      arvalid <= '1';
      rready  <= '1';
      loop
        wait until rising_edge(core_clk);
        exit when arready = '1';
      end loop;
      arvalid <= '0';
      loop
        exit when rvalid = '1';
        wait until rising_edge(core_clk);
      end loop;
      data := rdata;
      wait until rising_edge(core_clk);
      rready <= '0';
    end procedure axr;

    procedure frames(n : natural) is
      variable f0 : natural;
    begin
      f0 := out_frames;
      wait until out_frames >= f0 + n;
      for i in 0 to 199 loop
        wait until rising_edge(core_clk);
      end loop;
    end procedure frames;

    -- LIST_ACTIVE becomes a after at most 20 frames (a long list in a small frame: the list fetcher needs
    -- several frames before the swap)
    procedure wait_active(a : natural) is
    begin
      for i in 1 to 20 loop
        frames(1);
        axr(16#044#, d);
        exit when unsigned(d) = a;
      end loop;
      assert unsigned(d) = a report "LIST_ACTIVE " & to_hstring(d) severity failure;
    end procedure wait_active;

    function u32(n : natural) return std_logic_vector is
    begin
      return std_logic_vector(to_unsigned(n, 32));
    end function u32;

    -- the expected data of the dump: X, L and S lines; the CPU part of U
    variable xs : xws_t(0 to C_NX);
    variable ls : words_t(0 to 4 * C_UNITS);
    variable ss : words_t(0 to 20);
    variable us : words_t(0 to 4 * C_CPU);
    -- the registers of the job and of the sort (destination dst, buffer of the order passes tmp)
    procedure regs(dst, tmp : natural) is
      variable lim : std_logic_vector(31 downto 0);
    begin
      axw(16#0C0# + 4 * 7, u32(C_BANK));   -- bank 7: 16-byte records (bit 0 = 0), type 0
      lim := (others => '0');
      lim(31 downto 16) := std_logic_vector(to_unsigned(C_BRECS, 16));
      axw(16#0E0# + 4 * 3, lim);
      axw(16#090#, u32(C_SRC));
      axw(16#094#, u32(dst));
      axw(16#098#, u32(tmp));
      axw(16#09C#, u32(C_LEN2));
      axw(16#204#, u32(C_JOB));
      axw(16#208#, u32(C_SRC + 16 * C_CPU));
      axw(16#20C#, u32(C_LEN2 - C_CPU));
    end procedure regs;

    -- the end of a job (and of its sort), the counters against the model
    variable clks6 : natural;             -- XF_CLKS of the last job
    procedure job_done(tag : string; rep : boolean) is
      variable busy_seen : boolean := false;
      variable clks, vclks, fclks : natural;
      variable inwait, calc, outwait, overlap : natural;
      variable t1 : time;
    begin
      t1 := now;
      loop
        axr(16#200#, d);
        assert not (d(0) = '1' and d(1) = '1') report tag & ": XF_CTRL busy and done" severity failure;
        busy_seen := busy_seen or d(0) = '1';
        exit when d(0) = '0' and d(1) = '1';
        assert now - t1 < 200 ms report tag & ": the job does not end" severity failure;
      end loop;
      assert busy_seen report tag & ": XF_CTRL.busy was never 1" severity failure;
      assert d(15 downto 8) = x"00" report tag & ": XF_CTRL AXI errors " & to_hstring(d) severity failure;
      loop
        axr(16#0A0#, d);
        exit when d(1 downto 0) = "00";
        assert now - t1 < 200 ms report tag & ": the sort does not end" severity failure;
      end loop;
      assert d(3) = '0' and d(15 downto 8) = x"00" report tag & ": SORT_CTRL " & to_hstring(d) severity failure;
      for k in 0 to 18 loop
        if k /= 2 then
          axr(16#214# + 4 * k, d);
          assert d = to_word(ss(k))
            report tag & ": XF counter " & integer'image(k) & ": " & to_hstring(d) & ", the model has "
                   & to_hstring(to_word(ss(k))) severity failure;
        end if;
      end loop;
      axr(16#21C#, d);
      clks := to_nat(d);
      axr(16#260#, d);
      vclks := to_nat(d);
      axr(16#264#, d);
      fclks := to_nat(d);
      clks6 := clks;
      -- G_XF_DPIPE: the V-pass of a descriptor overlaps the F-pass before, each count alone <= XF_CLKS
      assert vclks > 0 and fclks > 0
             and ((not G_XF_DPIPE and vclks + fclks <= clks) or (G_XF_DPIPE and vclks <= clks and fclks <= clks))
        report tag & ": XF_VCLKS " & integer'image(vclks) & " + XF_FCLKS " & integer'image(fclks) & " > XF_CLKS "
               & integer'image(clks) severity failure;
      if rep then
        report "job: " & integer'image(to_nat(to_word(ss(18)))) & " descriptors, "
               & integer'image(to_nat(to_word(ss(3)))) & " vertices, " & integer'image(to_nat(to_word(ss(10))))
               & " triangles, " & integer'image(to_nat(to_word(ss(0)))) & " ITRI units, XF_CLKS "
               & integer'image(clks) & ", XF_VCLKS " & integer'image(vclks) & ", XF_FCLKS " & integer'image(fclks);
        axr(16#268#, d); inwait := to_nat(d);
        axr(16#26C#, d); calc := to_nat(d);
        axr(16#270#, d); outwait := to_nat(d);
        axr(16#274#, d); overlap := to_nat(d);
        if G_XF_PROFILE then
          assert calc > 0 and inwait + calc + outwait <= vclks and overlap <= calc
            report "invalid XF V-pass profile counters" severity failure;
          report "XF V-pass: total " & integer'image(vclks) & ", inwait " & integer'image(inwait)
                 & ", calc " & integer'image(calc) & ", outwait " & integer'image(outwait)
                 & ", overlap " & integer'image(overlap);
        else
          assert inwait + calc + outwait + overlap = 0 report "XF profiling is disabled" severity failure;
        end if;
      end if;
    end procedure job_done;

    -- the sorted list in dst = the list of the dump
    procedure list_check(tag : string; dst : natural) is
    begin
      axr(16#0A4#, d);
      assert to_integer(unsigned(d)) = C_UNITS - 1
        report tag & ": SORT_UNITS " & integer'image(to_integer(unsigned(d))) & ", expected "
               & integer'image(C_UNITS - 1) severity failure;
      for i in 0 to 4 * C_UNITS - 1 loop
        assert mem.get((dst - C_MEM) / 4 + i) = ls(i)
          report tag & ": word " & integer'image(i) & " of the sorted list: got "
                 & to_hstring(to_word(mem.get((dst - C_MEM) / 4 + i))) & ", expected " & to_hstring(to_word(ls(i)))
          severity failure;
      end loop;
      report tag & ": sorted list, " & integer'image(C_UNITS) & " units equal (the software path of sgpuGL)";
    end procedure list_check;

    -- the CPU part of U again (the order passes of the first sort wrote U)
    procedure restore_u is
    begin
      for i in 0 to 4 * C_CPU - 1 loop
        mem.set((C_SRC - C_MEM) / 4 + i, us(i));
      end loop;
    end procedure restore_u;

    variable exp : std_logic_vector(31 downto 0);
    variable w0  : natural;
    variable act : natural := C_DST;
    file f      : text;
    variable l  : line;
    variable c  : character;
    variable a, v : std_logic_vector(31 downto 0);
    variable nx, nl : natural := 0;
    variable st : file_open_status;
  begin
    file_open(st, f, G_DUMP, read_mode);
    readline(f, l);   -- F
    while not endfile(f) loop
      readline(f, l);
      read(l, c);
      if c = 'X' then
        hread(l, a);
        hread(l, v);
        xs(nx) := ((to_integer(unsigned(a)) - C_MEM) / 4, to_int(v));
        nx := nx + 1;
      elsif c = 'L' then
        for k in 0 to 3 loop
          hread(l, v);
          ls(4 * nl + k) := to_int(v);
        end loop;
        nl := nl + 1;
      elsif c = 'S' then
        for k in 0 to 20 loop
          hread(l, v);
          ss(k) := to_int(v);
        end loop;
      end if;
    end loop;
    file_close(f);
    assert nx = C_NX and nl = C_UNITS report "dump: X or L line count" severity failure;
    report "dump " & G_DUMP & ": " & integer'image(C_NW) & " words, " & integer'image(nx) & " written words, "
           & integer'image(nl) & " sorted units, CPU part " & integer'image(C_CPU) & " units";
    wait until loaded;
    for i in 0 to 4 * C_CPU - 1 loop
      us(i) := mem.get((C_SRC - C_MEM) / 4 + i);
    end loop;
    for i in 0 to 9 loop
      wait until rising_edge(vid_clk);
    end loop;
    core_rst <= '0';
    vid_rst  <= '0';

    if G_LATE_LIMIT or G_LINE_SKIP then
      d := (others => '0');
      if G_LATE_LIMIT then
        d(10) := '1';
      end if;
      if G_LINE_SKIP then
        d(16) := '1';
        if G_LATE_SKIP then
          d(17) := '1';
        end if;
      end if;
      axw(16#03C#, d);
      exp := d;
      axr(16#03C#, d);
      assert d = exp report "WALK_LIMIT " & to_hstring(d) severity failure;
    end if;

    -- 1: registers
    axr(16#004#, d);
    assert d = x"00060000" report "VERSION " & to_hstring(d) severity failure;
    axr(16#078#, d);
    assert unsigned(d) = to_unsigned(C_CAPS, 32) report "CAPS " & to_hstring(d) & ", expected "
      & to_hstring(to_unsigned(C_CAPS, 32)) severity failure;
    axr(16#0BC#, d);
    -- bits 29:0 (the unit, G_ZFUNC) as the dump, 31:30 the fill options G_COLOR_MASK and G_LOGIC_OP
    assert unsigned(d(29 downto 0)) = to_unsigned(H(3), 32)(29 downto 0)
           and (d(30) = '1') = G_COLOR_MASK and (d(31) = '1') = G_LOGIC_OP
      report "CAPS2 " & to_hstring(d) & ", the dump has " & to_hstring(to_unsigned(H(3), 32)) severity failure;
    axw(16#008#, x"00001001");   -- overlay, display list

    -- 2: the job with chain (as the sgpuGL back end: tmp = source)
    regs(C_DST, C_SRC);
    t0 := now;
    axw(16#200#, x"00000003");
    -- 3: the end of the job and of the sort
    job_done("job with chain", true);
    axr(16#0AC#, d);
    report "sort: SORT_CLKS " & integer'image(to_nat(d)) & ", job start to sort end "
           & integer'image((now - t0) / C_CORE_T) & " clocks";
    -- 4: the words of the job outside U (the bank; U is also the buffer of the order passes)
    n0 := 0;
    for i in 0 to C_NX - 1 loop
      if xs(i).a * 4 + C_MEM >= C_JOB then
        assert mem.get(xs(i).a) = xs(i).v
          report "word at " & to_hstring(to_unsigned(C_MEM + 4 * xs(i).a, 32)) & ": got "
                 & to_hstring(to_word(mem.get(xs(i).a))) & ", the model has " & to_hstring(to_word(xs(i).v))
          severity failure;
        n0 := n0 + 1;
      end if;
    end loop;
    report "OUT16 records: " & integer'image(n0) & " words equal";
    -- 5: the sorted list
    list_check("job with chain", C_DST);
    wait_active(C_DST);

    if G_OVERLOAD then
      frames(2);
      chk_mode <= 2;
      for i in 0 to 1 loop
        axr(16#028#, miss0);
        w0 := wrong;
        n0 := n_jump;
        frames(1);
        axr(16#028#, d);
        report "overload: lines without the overlay " & integer'image(to_nat(d) - to_nat(miss0)) & ", wrong pixels "
          & integer'image(wrong - w0) & ", jumps " & integer'image(n_jump - n0);
      end loop;
      -- no jump: no line is full, or the rest of each full line is already in the fetcher
      if G_LINE_SKIP and G_STARTS /= "" then
        assert n_jump > 0 report "line skip coverage: no jump" severity failure;
      end if;
      assert not G_LINE_SKIP or n_jump > n0 report "overload: no jump in this frame" severity warning;
      report "tb_sgpu_xf_sys: PASS (" & G_DUMP & ", overload)";
      done <= true;
      wait;
    end if;

    -- 2b: the job without chain and at once a sort start: the sort waits for the unit (hold), then sorts the
    --     complete list into D1 (tmp outside the list)
    if not G_XF_PORT then   -- 2b and 2c: the shared port
    restore_u;
    regs(C_D1, C_TMP);
    axw(16#200#, x"00000001");
    axw(16#0A0#, x"00000001");
    axr(16#0A0#, d);
    assert d(0) = '0' report "the sort runs while the unit has the job" severity failure;
    job_done("job, then a sort", false);
    list_check("job, then a sort", C_D1);
    wait_active(C_D1);

    -- 2c: a sort into D0, and at once the same job (it writes the same ITRI units): the unit gets the bus after
    --     the sort
    regs(C_DST, C_TMP);
    mon_c <= true;
    axw(16#0A0#, x"00000001");
    axr(16#0A0#, d);
    assert d(0) = '1' report "step 2c: the sort does not run, SORT_CTRL " & to_hstring(d) severity failure;
    axw(16#200#, x"00000001");
    job_done("sort, then a job", false);
    mon_c <= false;
    list_check("sort, then a job", C_DST);
    report "sequences of the shared port: PASS";
    end if;

    -- 2d: a job while the sort of the job before runs
    if G_XF_PORT then
      axr(16#0A0#, d);
      assert d(5 downto 4) = "00" report "step 2d: sticky bits " & to_hstring(d) severity failure;
      -- three starts into D1: the first one runs, the second one waits, the third one is lost; the second one starts
      -- after the swap, D1 is then the active list: refused
      regs(C_D1, C_TMP);
      for i in 1 to 3 loop
        axw(16#0A0#, x"00000001");
      end loop;
      loop   -- a long list takes more frames than wait_active allows
        axr(16#0A0#, d);
        exit when d(1 downto 0) = "00";
      end loop;
      wait_active(C_D1);
      axr(16#0A0#, d);
      assert d(5 downto 3) = "111" report "step 2d: lost start and refused sort, SORT_CTRL " & to_hstring(d) severity failure;
      axw(16#008#, x"00001101");
      axw(16#008#, x"00001001");
      axr(16#0A0#, d);
      assert d(5 downto 4) = "00" report "step 2d: the sticky bits stay set " & to_hstring(d) severity failure;
      -- job B: copy of the job and of the CPU part, the addresses moved
      for i in 0 to (C_BANK - C_JOB) / 4 - 1 loop
        mem.set((C_JB - C_MEM) / 4 + i, mem.get((C_JOB - C_MEM) / 4 + i));
      end loop;
      -- the chain of descriptors: records (word 56), indices (58), OUT16 records (61), next descriptor (62)
      n0 := 0;
      w0 := C_JB;
      loop
        for k in 56 to 62 loop
          if k = 56 or k = 58 or k = 61 or k = 62 then
            v := to_word(mem.get((w0 - C_MEM) / 4 + k));
            if unsigned(v) >= C_JOB and unsigned(v) < C_BANK + 16 * C_BRECS then
              v := std_logic_vector(unsigned(v) + (C_JB - C_JOB));
            elsif unsigned(v) >= C_SRC and unsigned(v) < C_SRC + 16 * (C_LEN2 + 1) then
              v := std_logic_vector(unsigned(v) + (C_UB - C_SRC));   -- a copy descriptor: units of the CPU
            end if;
            mem.set((w0 - C_MEM) / 4 + k, to_int(v));
          end if;
        end loop;
        n0 := n0 + 1;
        exit when unsigned(v) = 0;
        w0 := to_integer(unsigned(v));
      end loop;
      assert n0 > 0 report "step 2d: no descriptor" severity failure;
      for i in 0 to 4 * C_CPU - 1 loop
        mem.set((C_UB - C_MEM) / 4 + i, us(i));
      end loop;
      restore_u;
      -- D1 is active: D0 has the same list from a step before, destroy it
      for i in 0 to 4 * C_UNITS - 1 loop
        mem.set((C_DST - C_MEM) / 4 + i, 16#2A5A5A5A#);
      end loop;
      -- A
      regs(C_DST, C_TMP);
      axw(16#200#, x"00000003");
      loop
        axr(16#200#, d);
        exit when d(1 downto 0) = "10";
      end loop;
      loop
        axr(16#0A0#, d);
        exit when d(1) = '0';
      end loop;
      assert d(0) = '1' report "step 2d: the sort of A does not run" severity failure;
      -- B, while the sort of A runs
      trash_en <= true;
      n0 := n_wd1(0);
      w0 := n_both;
      axw(16#0C0# + 4 * 7, u32(C_BB));
      axw(16#090#, u32(C_UB));
      axw(16#094#, u32(C_D1));
      axw(16#098#, u32(C_TB));
      axw(16#204#, u32(C_JB));
      axw(16#208#, u32(C_UB + 16 * C_CPU));
      axw(16#200#, x"00000003");
      job_done("job B during the sort of A", false);
      assert trashed report "step 2d: no commit of A" severity failure;
      assert n_both > w0 report "step 2d: the ports were never busy at the same time" severity failure;
      assert n_wd1(0) - n0 >= 2 * C_UNITS report "step 2d: the sort did not write the list of B" severity failure;
      axr(16#0A0#, d);
      assert d(5 downto 4) = "00" report "step 2d: sticky bits after the overlap " & to_hstring(d) severity failure;
      list_check("job B", C_D1);
      list_check("job A", C_DST);
      for i in 0 to C_NX - 1 loop
        if xs(i).a * 4 + C_MEM >= C_BANK and xs(i).a * 4 + C_MEM < C_BANK + 16 * C_BRECS then
          assert mem.get(xs(i).a + (C_BB - C_BANK) / 4) = xs(i).v report "step 2d: bank of B" severity failure;
        end if;
      end loop;
      act := C_D1;
      report "job during a sort: PASS, " & integer'image(n_both - w0) & " clocks with open bursts in both ports";
    end if;

    -- 6: the pixels
    if not G_PIXELS then
      assert n_fetch > 0 report "mon_fetch: no beat of the list fetcher was checked" severity failure;
      report "mon_fetch: PASS (" & integer'image(n_fetch) & " beats of the list fetcher; " & integer'image(fetch_lat_n)
        & " bursts, wait for the first beat " & integer'image(fetch_lat_sum) & " clocks in sum, max "
        & integer'image(fetch_lat_max) & ")";
      report "tb_sgpu_xf_sys: PASS (" & G_DUMP & ", job and list, no pixel check)";
      done <= true;
      wait;
    end if;
    wait_active(act);
    axr(16#028#, miss0);
    n0 := checked;
    chk_mode <= 2;
    if G_XF_PORT and not G_OVERLOAD then
      w0 := out_frames;
      nl := 0;
      while out_frames < w0 + 2 loop
        axw(16#200#, x"00000001");
        job_done("job B beside the pixels", false);
        nl := nl + 1;
      end loop;
      report "step 6: " & integer'image(nl) & " jobs in " & integer'image(out_frames - w0) & " frames, the last one "
        & integer'image(clks6) & " clocks";
    else
      frames(2);
    end if;
    chk_mode <= 0;
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments" severity failure;
    assert checked - n0 >= C_HA * C_VA report "too few checked pixels" severity failure;

    report "tb_sgpu_xf_sys: PASS (" & G_DUMP & ", format " & integer'image(G_FORMAT) & ", " & integer'image(checked)
           & " pixels checked)";
    done <= true;
    wait;
  end process stim;

  trash_p : process
    alias s_commit is <<signal .tb_sgpu_xf_sys.dut.s_commit : std_logic>>;
  begin
    wait until rising_edge(core_clk);
    n_both <= n_both + boolean'pos(n_open(0) > 0 and n_open(1) > 0);
    if trash_en and not trashed and s_commit = '1' then
      trashed <= true;
      for i in 0 to 4 * (C_UNITS + C_CPU) loop
        mem.set((C_SRC - C_MEM) / 4 + i, 16#2A5A5A5A#);
        mem.set((C_TMP - C_MEM) / 4 + i, 16#2A5A5A5A#);
      end loop;
      for i in (C_JOB - C_MEM) / 4 to (C_BANK + 16 * C_BRECS - C_MEM) / 4 - 1 loop
        mem.set(i, 16#2A5A5A5A#);
      end loop;
    end if;
  end process trash_p;

  jump_g : if G_LINE_SKIP generate
    jump_p : process(core_clk)
      alias jgo is <<signal .tb_sgpu_xf_sys.dut.fetch.jgo : std_logic>>;
    begin
      if rising_edge(core_clk) and jgo = '1' then
        n_jump <= n_jump + 1;
      end if;
    end process jump_p;
  end generate jump_g;

  -----------------------------------------------------------------------------
  -- Read data of the list fetcher (at m_axi_* or, with G_XF_SHARE, through
  -- the port of the unit): each beat is the memory word of its address, in
  -- the order of the addresses, and the last beat of a burst has rlast.
  -----------------------------------------------------------------------------
  mon_fetch : process
    alias f_araddr  is <<signal .tb_sgpu_xf_sys.dut.fa_araddr : std_logic_vector(31 downto 0)>>;
    alias f_arlen   is <<signal .tb_sgpu_xf_sys.dut.fa_arlen : std_logic_vector(7 downto 0)>>;
    alias f_arvalid is <<signal .tb_sgpu_xf_sys.dut.fa_arvalid : std_logic>>;
    alias f_arready is <<signal .tb_sgpu_xf_sys.dut.fa_arready : std_logic>>;
    alias f_rvalid  is <<signal .tb_sgpu_xf_sys.dut.fa_rvalid : std_logic>>;
    alias f_rlast   is <<signal .tb_sgpu_xf_sys.dut.fa_rlast : std_logic>>;
    alias f_rdata   is <<signal .tb_sgpu_xf_sys.dut.fa_rdata : std_logic_vector(63 downto 0)>>;
    type q_t is array (0 to 63) of natural;
    variable qa, ql : q_t;
    variable q_w, q_r, k, a : natural := 0;
    -- clocks from the first clock with arvalid to the first beat, for a burst that had no burst of the fetcher before it
    variable clk_n, t_req, t_last, lat, lat_max, lat_sum, lat_n : natural := 0;
    variable req : boolean := false;
    type qn_t is array (0 to 63) of natural;
    variable q_t0    : qn_t;
  begin
    loop
      wait until rising_edge(core_clk);
      clk_n := clk_n + 1;
      if f_arvalid = '1' and not req then
        req := true; t_req := clk_n;
      end if;
      -- wait of a burst: from its address handshake, or from the last beat of the burst before it, to its first beat
      if f_rvalid = '1' and k = 0 and q_r < q_w then
        lat := clk_n - maximum(q_t0(q_r mod 64), t_last);
        lat_max := maximum(lat_max, lat); lat_sum := lat_sum + lat; lat_n := lat_n + 1;
        fetch_lat_max <= lat_max; fetch_lat_sum <= lat_sum; fetch_lat_n <= lat_n;
      end if;
      if f_rvalid = '1' then
        assert q_r < q_w report "mon_fetch: read data without an address" severity failure;
        a := (qa(q_r mod 64) - C_MEM) / 4 + 2 * k;
        assert f_rdata = to_word(mem.get(a + 1)) & to_word(mem.get(a))
          report "mon_fetch: wrong read data for " & to_hstring(to_unsigned(qa(q_r mod 64) + 8 * k, 32)) severity failure;
        assert (f_rlast = '1') = (k = ql(q_r mod 64)) report "mon_fetch: rlast at the wrong beat" severity failure;
        n_fetch <= n_fetch + 1;
        if f_rlast = '1' then
          k := 0; q_r := q_r + 1; t_last := clk_n;
        else
          k := k + 1;
        end if;
      end if;
      if f_arvalid = '1' and f_arready = '1' then
        qa(q_w mod 64) := to_integer(unsigned(f_araddr));
        ql(q_w mod 64) := to_integer(unsigned(f_arlen));
        q_t0(q_w mod 64) := clk_n; req := false;
        q_w := q_w + 1;
        assert q_w - q_r <= 64 report "mon_fetch: more than 64 open bursts" severity failure;
      end if;
    end loop;
  end process mon_fetch;

  starts_g : if G_LINE_SKIP and G_STARTS /= "" generate
    type starts_t is array (0 to C_VA-1) of natural;
    impure function load_starts return starts_t is
      file f : text open read_mode is G_STARTS;
      variable l : line;
      variable v : std_logic_vector(31 downto 0);
      variable t : starts_t;
    begin
      for i in t'range loop
        readline(f, l);
        hread(l, v);
        t(i) := to_integer(unsigned(v));
      end loop;
      assert endfile(f) severity failure;
      return t;
    end function;
    constant starts : starts_t := load_starts;
  begin
    check_p : process(core_clk)
      alias we is <<signal .tb_sgpu_xf_sys.dut.lt_we : std_logic>>;
      alias y is <<signal .tb_sgpu_xf_sys.dut.lt_line : unsigned(12 downto 0)>>;
      alias off is <<signal .tb_sgpu_xf_sys.dut.lt_start : unsigned(20 downto 0)>>;
      alias jump is <<signal .tb_sgpu_xf_sys.dut.fetch.jgo : std_logic>>;
      alias line_n is <<signal .tb_sgpu_xf_sys.dut.fetch.sk_n : unsigned(12 downto 0)>>;
      alias target is <<signal .tb_sgpu_xf_sys.dut.fetch.tgt : unsigned(31 downto 0)>>;
      alias base is <<signal .tb_sgpu_xf_sys.dut.fetch.active : unsigned(31 downto 0)>>;
    begin
      if rising_edge(core_clk) then
        if we = '1' then
          assert off = starts(to_integer(y)) report "wrong expanded line prefix" severity failure;
        end if;
        if jump = '1' then
          assert target = base + 16 * starts(to_integer(line_n)) report "wrong jump address" severity failure;
        end if;
      end if;
    end process;
  end generate;

  mon_port : process
    alias pending      is <<signal .tb_sgpu_xf_sys.dut.pending : std_logic>>;
    alias xf_own       is <<signal .tb_sgpu_xf_sys.dut.xf_own : std_logic>>;
    alias xf_start     is <<signal .tb_sgpu_xf_sys.dut.xf_start : std_logic>>;
    alias xf_chain     is <<signal .tb_sgpu_xf_sys.dut.xf_chain : std_logic>>;
    alias xf_busy      is <<signal .tb_sgpu_xf_sys.dut.xf_busy : std_logic>>;
    alias s_commit     is <<signal .tb_sgpu_xf_sys.dut.s_commit : std_logic>>;
    alias s_refused    is <<signal .tb_sgpu_xf_sys.dut.s_refused : std_logic>>;
    alias s_pend       is <<signal .tb_sgpu_xf_sys.dut.s_pend : std_logic>>;
    alias s_busy       is <<signal .tb_sgpu_xf_sys.dut.s_busy : std_logic>>;
    alias r_sort_start is <<signal .tb_sgpu_xf_sys.dut.r_sort_start : std_logic>>;
    variable open_c   : integer := 0;      -- started sorts and chains, not committed
    variable arv, awv, wv, own_d, wl, ref_d : std_logic := '0';
    variable ara, awa : std_logic_vector(31 downto 0);
    variable wd       : std_logic_vector(63 downto 0);
    variable r_open, b_open, w_open : integer := 0;  -- open bursts: read, write response, write data
    variable n_own    : natural := 0;
  begin
    wait until rising_edge(core_clk) or done;
    if core_rst = '0' and not done then
      -- a refused sort has no commit (step 2d)
      if s_refused = '1' and ref_d = '0' and s_busy = '0' then
        open_c := open_c - 1;
      end if;
      ref_d := s_refused;
      assert open_c <= 0 or pending = '1'
        report "mon_port: pending is 0 between a start and the commit" severity failure;
      if s_commit = '1' then
        open_c := open_c - 1;
      end if;
      -- a start while a start waits is lost (step 2d)
      if (r_sort_start = '1' and s_pend = '0') or (xf_start = '1' and xf_chain = '1' and xf_busy = '0') then
        open_c := open_c + 1;
      end if;

      assert arv = '0' or (sq(0).arvalid = '1' and sq(0).araddr = ara)
        report "mon_port: AR dropped or changed" severity failure;
      assert awv = '0' or (sq(0).awvalid = '1' and sq(0).awaddr = awa)
        report "mon_port: AW dropped or changed" severity failure;
      assert wv = '0' or (sq(0).wvalid = '1' and sq(0).wdata = wd and sq(0).wlast = wl)
        report "mon_port: W dropped or changed" severity failure;
      arv := sq(0).arvalid and not sq(0).arready;
      ara := sq(0).araddr;
      awv := sq(0).awvalid and not sq(0).awready;
      awa := sq(0).awaddr;
      wv  := sq(0).wvalid and not sq(0).wready;
      wd  := sq(0).wdata;
      wl  := sq(0).wlast;

      if xf_own /= own_d then
        n_own := n_own + 1;
        assert G_XF_PORT or (r_open = 0 and b_open = 0 and w_open = 0 and sq(0).arvalid = '0' and sq(0).awvalid = '0' and sq(0).wvalid = '0')
          report "mon_port: the port changes its owner with an open burst" severity failure;
      end if;
      own_d := xf_own;
      if sq(0).arvalid = '1' and sq(0).arready = '1' then
        r_open := r_open + 1;
      end if;
      if sq(0).rvalid = '1' and sq(0).rready = '1' and sq(0).rlast = '1' then
        r_open := r_open - 1;
      end if;
      if sq(0).awvalid = '1' and sq(0).awready = '1' then
        b_open := b_open + 1;
        w_open := w_open + 1;
      end if;
      if sq(0).wvalid = '1' and sq(0).wready = '1' and sq(0).wlast = '1' then
        w_open := w_open - 1;
      end if;
      if sq(0).bvalid = '1' and sq(0).bready = '1' then
        b_open := b_open - 1;
      end if;
      assert r_open >= 0 and b_open >= 0 report "mon_port: a response without a burst" severity failure;
    end if;
    if done then
      assert n_own > 0 report "mon_port: the port did not change its owner" severity failure;
      report "mon_port: PASS (" & integer'image(n_own) & " owner changes)";
      wait;
    end if;
  end process mon_port;

end architecture sim;
