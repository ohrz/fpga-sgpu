-------------------------------------------------------------------------------
-- Title      : System test of the hardware list sort (sgpu_core, G_HW_SORT)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_sort_sys.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_core with G_HW_SORT = true. One memory for two AXI4 slave models:
--   the read port of the list fetcher (m_axi_*) and the read and write port
--   of the sort (m_sort_axi_*), both with random ready, latency and gaps.
--   G_LIST_A and G_LIST_B are unsorted copies of test lists (sw/tools/
--   sgpu_sort_gen -u): A in a random order (3 passes), B with orders in
--   sequence (1 pass). G_LIST_x & "_exp.hex" is the sorted list of the
--   hardware (C model sgpu_list_sort_ref), G_REF_A and G_REF_B the overlays
--   of the sorted test lists (sgpu_ref_render).
--     1  VERSION, CAPS (bit 3), SORT_* registers read back
--     2  sort of A into D0 (tmp = U), commit by the sort: STATUS.pending
--        while the sort runs, SORT_UNITS, SORT_CTRL (3 passes, no AXI
--        error), D0 = the sorted list with END, LIST_ACTIVE = D0, 2 frames
--        each pixel = tb_blend(reference A, input), no LINE_MISS
--     3  sort of B into D1 (tmp = source of B, 1 pass): as 2 with
--        reference B
--     4  SORT_DST = D1 (active list): SORT_CTRL.refused, no swap
--     5  COMMIT of D1 by register, then at once a sort of A into D0: the
--        sort waits for the swap (SORT_CTRL.pending, not busy), then sorts
--        and commits D0; 2 frames with reference A
--   Video formats and options as tb_sgpu_s03.
--   G_HW_INDEX: the lists are indexed copies (sgpu_sort_gen -u -x) with
--   the vertex buffers G_LIST_x & "_vb.hex" (without the file: a list
--   without indexed entries, the counters are 0) (IDX_IN, IDX_MISS, IDX_ERR, VB
--   words, 8 x (word offset, limit, 8-byte records), VB words); each sort
--   first writes the VB registers of its list (the banks of A and B are in
--   different areas), sort_done also checks the IDX counters.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_tb_pkg.all;

entity tb_sgpu_sort_sys is
  generic (
    G_SEED    : integer := 7;
    G_OUT_DIR : string  := ".";
    G_FORMAT  : natural := 0;
    G_LIST_A  : string  := "a-shuf";
    G_REF_A   : string  := "a_ovl.hex";
    G_LIST_B  : string  := "b-mono";
    G_REF_B   : string  := "b_ovl.hex";
    G_PASS3_A : boolean := true;
    -- options
    G_HW_SETUP   : boolean  := false;
    G_ZBUFFER    : boolean  := false;
    G_GOURAUD    : boolean  := false;
    G_MAX_ACTIVE : positive := 128;
    G_MAXL       : positive := 16#4000#;
    G_FILL_W     : positive := 4;      -- pixels for each fill word
    G_HW_INDEX   : boolean  := false;  -- sgpu_core G_HW_INDEX (CAPS bit 6), indexed lists
    G_SETUP_FAST : boolean  := false;  -- sgpu_core G_SETUP_FAST
    G_PACK_TRI   : boolean := false;
    G_PACK_FLAT  : boolean := false
    );
end entity tb_sgpu_sort_sys;

architecture sim of tb_sgpu_sort_sys is

  type tim_t is array (0 to 7) of positive;  -- HA HFP HS HBP VA VFP VS VBP
  function tim return tim_t is
  begin
    if G_FORMAT = 0 then
      return (64, 8, 8, 24, 24, 2, 2, 4);
    elsif G_FORMAT = 2 then
      return (64, 8, 8, 224, 24, 2, 2, 4);
    else
      return (1280, 110, 40, 220, 720, 5, 5, 20);
    end if;
  end function tim;

  constant T       : tim_t    := tim;
  constant C_HA    : positive := T(0);
  constant C_VA    : positive := T(4);
  constant C_HT    : positive := T(0) + T(1) + T(2) + T(3);
  constant C_VT    : positive := T(4) + T(5) + T(6) + T(7);
  constant C_LAT   : positive := 7;
  constant C_PRESENT : positive := C_HT * C_VT * 6;
  constant C_CORE_T  : time := 6.667 ns;
  constant C_PIX_T   : time := 13.468 ns;

  -- the number of lines of a file (0 without G_HW_INDEX)
  impure function count_ix(name : string) return natural is
    file f      : text;
    variable l  : line;
    variable i  : natural := 0;
    variable st : file_open_status;
  begin
    if not G_HW_INDEX then
      return 0;
    end if;
    file_open(st, f, name, read_mode);
    if st /= open_ok then
      return 0;   -- a list without indexed entries: no vertex buffer (the IDX counters are 0)
    end if;
    while not endfile(f) loop
      readline(f, l);
      i := i + 1;
    end loop;
    file_close(f);
    return i;
  end function count_ix;

  -- G_HW_INDEX: the vertex buffer files (28 header words, then the VB words)
  constant C_VNA    : natural := count_ix(G_LIST_A & "_vb.hex");
  constant C_VNB    : natural := count_ix(G_LIST_B & "_vb.hex");

  -- memory: regions of C_R words (list + END + 64 words of guard), then the VB areas of A and B
  constant C_MEM    : natural := 16#1F000000#;
  constant C_R      : natural := G_MAXL + 256;
  constant C_VBA    : natural := 5 * C_R + 64;
  constant C_VBB    : natural := C_VBA + (C_VNA + 15) / 16 * 16;
  constant C_WORDS  : natural := C_VBB + (C_VNB + 15) / 16 * 16 + 64;
  constant C_SRC_A  : natural := 0 * C_R + 64;          -- word offsets
  constant C_SRC_B  : natural := 1 * C_R + 64;
  constant C_D0     : natural := 2 * C_R + 64;
  constant C_D1     : natural := 3 * C_R + 64;
  constant C_U      : natural := 4 * C_R + 64;
  constant C_LEN    : natural := G_MAXL / 4;              -- SORT_LEN in units
  constant C_CAPS   : natural := G_MAX_ACTIVE * 65536 + 8 + 16 * boolean'pos(G_HW_SETUP and (G_ZBUFFER or G_GOURAUD)) + 4 * boolean'pos(G_GOURAUD)
                                 + 2 * boolean'pos(G_ZBUFFER) + boolean'pos(G_HW_SETUP)
                                 + 64 * boolean'pos(G_HW_INDEX)
                                 + 256 * G_FILL_W;   -- bits 11:8

  type words_t is array (natural range <>) of integer;  -- 32-bit word xor 0x80000000

  -- the number of words in a file
  impure function count(name : string) return natural is
    file f      : text;
    variable l  : line;
    variable i  : natural := 0;
    variable st : file_open_status;
  begin
    file_open(st, f, name, read_mode);
    assert st = open_ok report "cannot open " & name severity failure;
    while not endfile(f) loop
      readline(f, l);
      i := i + 1;
    end loop;
    file_close(f);
    return i;
  end function count;

  impure function load(name : string; n : natural) return words_t is
    file f      : text;
    variable l  : line;
    variable v  : std_logic_vector(31 downto 0);
    variable p  : words_t(0 to n-1) := (others => integer'low);
    variable i  : natural := 0;
    variable st : file_open_status;
  begin
    file_open(st, f, name, read_mode);
    assert st = open_ok report "cannot open " & name severity failure;
    while not endfile(f) and i < n loop
      readline(f, l);
      hread(l, v);
      v(31) := not v(31);
      p(i) := to_integer(signed(v));
      i := i + 1;
    end loop;
    file_close(f);
    return p;
  end function load;

  function to_word(i : integer) return std_logic_vector is
    variable r : std_logic_vector(31 downto 0);
  begin
    r := std_logic_vector(to_signed(i, 32));
    r(31) := not r(31);
    return r;
  end function to_word;

  type mem_pt is protected
    procedure set(a : natural; v : integer);
    impure function get(a : natural) return integer;
  end protected mem_pt;

  type mem_pt is protected body
    variable m : words_t(0 to C_WORDS-1) := (others => integer'low);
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

  constant C_NA  : natural := count(G_LIST_A & ".hex");
  constant C_NB  : natural := count(G_LIST_B & ".hex");
  constant C_EA  : natural := count(G_LIST_A & "_exp.hex");
  constant C_EB  : natural := count(G_LIST_B & "_exp.hex");

  signal core_clk, vid_clk : std_logic := '0';
  signal core_rst, vid_rst : std_logic := '1';
  signal done     : boolean := false;
  signal loaded   : boolean := false;

  signal awaddr, araddr : std_logic_vector(11 downto 0) := (others => '0');
  signal awvalid, wvalid, bready, arvalid, rready : std_logic := '0';
  signal awready, wready, bvalid, arready, rvalid : std_logic;
  signal wdata, rdata : std_logic_vector(31 downto 0) := (others => '0');
  signal bresp, rresp : std_logic_vector(1 downto 0);

  -- list fetcher port
  signal m_araddr  : std_logic_vector(31 downto 0);
  signal m_arlen   : std_logic_vector(7 downto 0);
  signal m_arsize  : std_logic_vector(2 downto 0);
  signal m_arburst : std_logic_vector(1 downto 0);
  signal m_arvalid, m_rready : std_logic;
  signal m_arready : std_logic := '0';
  signal m_rdata   : std_logic_vector(63 downto 0) := (others => '0');
  signal m_rlast, m_rvalid : std_logic := '0';
  signal irq       : std_logic;

  -- sort port
  signal s_araddr, s_awaddr   : std_logic_vector(31 downto 0);
  signal s_arlen, s_awlen     : std_logic_vector(7 downto 0);
  signal s_arsize, s_awsize   : std_logic_vector(2 downto 0);
  signal s_arburst, s_awburst : std_logic_vector(1 downto 0);
  signal s_arvalid, s_rready, s_awvalid, s_wvalid, s_wlast, s_bready : std_logic;
  signal s_arready, s_awready, s_wready : std_logic := '0';
  signal s_rdata   : std_logic_vector(63 downto 0) := (others => '0');
  signal s_rlast, s_rvalid, s_bvalid : std_logic := '0';
  signal s_wdata   : std_logic_vector(63 downto 0);
  signal s_wstrb   : std_logic_vector(7 downto 0);

  signal in_de, in_hs, in_vs : std_logic := '0';
  signal in_data  : std_logic_vector(23 downto 0) := (others => '0');
  signal out_de, out_hs, out_vs : std_logic;
  signal out_data : std_logic_vector(23 downto 0);

  signal chk_mode    : natural := 0;
  signal ref_sel     : natural := 1;
  signal checked     : natural := 0;
  signal out_frames  : natural := 0;

  type q_t is record
    addr, len : natural;
    t         : time;
  end record q_t;
  type q_arr_t is array (0 to 15) of q_t;
  signal q : q_arr_t;
  signal ar_cnt, r_cnt : natural := 0;

begin

  core_clk <= not core_clk after C_CORE_T / 2 when not done;
  vid_clk  <= not vid_clk after C_PIX_T / 2 when not done;

  dut : entity work.sgpu_core
    generic map (
      G_PPC => 1, G_FILL_W => G_FILL_W, G_MAX_WIDTH => 1280, G_NUM_RECT => 4,
      G_LIST_DATA_W => 64, G_MAX_ACTIVE => G_MAX_ACTIVE, G_PRESENT_CLKS => C_PRESENT,
      G_H_ACTIVE => T(0), G_H_FP => T(1), G_H_SYNC => T(2), G_H_BP => T(3),
      G_V_ACTIVE => T(4), G_V_FP => T(5), G_V_SYNC => T(6), G_V_BP => T(7),
      G_HW_SETUP => G_HW_SETUP, G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD, G_HW_SORT => true,
      G_HW_INDEX => G_HW_INDEX, G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT,
      G_SETUP_FAST => G_SETUP_FAST)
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
      m_sort_axi_araddr => s_araddr, m_sort_axi_arlen => s_arlen, m_sort_axi_arsize => s_arsize,
      m_sort_axi_arburst => s_arburst, m_sort_axi_arcache => open, m_sort_axi_arprot => open,
      m_sort_axi_arvalid => s_arvalid, m_sort_axi_arready => s_arready,
      m_sort_axi_rdata => s_rdata, m_sort_axi_rresp => "00", m_sort_axi_rlast => s_rlast,
      m_sort_axi_rvalid => s_rvalid, m_sort_axi_rready => s_rready,
      m_sort_axi_awaddr => s_awaddr, m_sort_axi_awlen => s_awlen, m_sort_axi_awsize => s_awsize,
      m_sort_axi_awburst => s_awburst, m_sort_axi_awcache => open, m_sort_axi_awprot => open,
      m_sort_axi_awvalid => s_awvalid, m_sort_axi_awready => s_awready,
      m_sort_axi_wdata => s_wdata, m_sort_axi_wstrb => s_wstrb, m_sort_axi_wlast => s_wlast,
      m_sort_axi_wvalid => s_wvalid, m_sort_axi_wready => s_wready,
      m_sort_axi_bresp => "00", m_sort_axi_bvalid => s_bvalid, m_sort_axi_bready => s_bready,
      irq_o => irq,
      vid_clk_i => vid_clk, vid_rst_i => vid_rst,
      in_de_i => in_de, in_hs_i => in_hs, in_vs_i => in_vs, in_data_i => in_data,
      out_de_o => out_de, out_hs_o => out_hs, out_vs_o => out_vs, out_data_o => out_data);

  -----------------------------------------------------------------------------
  -- memory: the unsorted lists A and B, garbage in the other regions
  -----------------------------------------------------------------------------
  load_p : process
    variable la : words_t(0 to C_NA-1);
    variable lb : words_t(0 to C_NB-1);
    procedure vload(name : string; n, area : natural) is
      variable w : words_t(0 to n-1);
    begin
      w := load(name, n);
      for i in 28 to n - 1 loop
        mem.set(area + i - 28, w(i));
      end loop;
    end procedure vload;
  begin
    la := load(G_LIST_A & ".hex", C_NA);
    lb := load(G_LIST_B & ".hex", C_NB);
    assert C_NA <= G_MAXL and C_NB <= G_MAXL report "list larger than G_MAXL" severity failure;
    for i in 0 to C_WORDS - 1 loop
      mem.set(i, ((i mod 65536) * 7919 + 12345) mod 2**30 - 2**29);
    end loop;
    for i in 0 to C_NA - 1 loop
      mem.set(C_SRC_A + i, la(i));
    end loop;
    for i in 0 to C_NB - 1 loop
      mem.set(C_SRC_B + i, lb(i));
    end loop;
    if G_HW_INDEX then
      -- the VB words after the 28 header words
      if C_VNA > 0 then
        vload(G_LIST_A & "_vb.hex", C_VNA, C_VBA);
      end if;
      if C_VNB > 0 then
        vload(G_LIST_B & "_vb.hex", C_VNB, C_VBB);
      end if;
    end if;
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
  -- AXI4 read and write slave of the sort (the protocol checks are in
  -- tb_sgpu_list_sort)
  -----------------------------------------------------------------------------
  sort_slave : process
    type burst_t is record
      addr, len : natural;
      t         : time;
    end record burst_t;
    type bq_t is array (0 to 63) of burst_t;
    variable arq, awq, bq : bq_t;
    variable ar_w, ar_r, aw_w, aw_r, b_w, b_r : natural := 0;
    variable rk, wk : natural := 0;
    variable s1, s2 : positive := 3;
    variable r      : real;
    variable a      : natural;
  begin
    s1 := G_SEED + 29;
    loop
      wait until rising_edge(core_clk);
      assert s_rready = '1' and s_bready = '1' report "sort: rready or bready is 0" severity failure;
      if s_arvalid = '1' and s_arready = '1' then
        assert s_arburst = "01" and s_arsize = "011" report "sort: AR is not INCR of 8 bytes" severity failure;
        uniform(s1, s2, r);
        arq(ar_w mod 64) := (to_integer(unsigned(s_araddr)) - C_MEM, to_integer(unsigned(s_arlen)) + 1,
                             now + (3 + integer(r * 30.0)) * C_CORE_T);
        ar_w := ar_w + 1;
      end if;
      uniform(s1, s2, r);
      s_arready <= '1' when r < 0.6 else '0';
      s_rvalid <= '0';
      s_rlast  <= '0';
      if ar_r < ar_w and now >= arq(ar_r mod 64).t then
        uniform(s1, s2, r);
        if r < 0.85 then
          a := arq(ar_r mod 64).addr / 4 + 2 * rk;
          s_rdata  <= to_word(mem.get(a + 1)) & to_word(mem.get(a));
          s_rvalid <= '1';
          if rk = arq(ar_r mod 64).len - 1 then
            s_rlast <= '1';
            rk      := 0;
            ar_r    := ar_r + 1;
          else
            rk := rk + 1;
          end if;
        end if;
      end if;
      if s_awvalid = '1' and s_awready = '1' then
        assert s_awburst = "01" and s_awsize = "011" report "sort: AW is not INCR of 8 bytes" severity failure;
        a := to_integer(unsigned(s_awaddr)) - C_MEM;
        assert (a >= 4 * C_D0 and a < 4 * C_U + 4 * C_R) or (a >= 4 * C_SRC_A and a < 4 * C_SRC_B + 4 * C_R)
          report "sort: write outside the buffers" severity failure;
        awq(aw_w mod 64) := (a, to_integer(unsigned(s_awlen)) + 1, 0 ns);
        aw_w := aw_w + 1;
      end if;
      uniform(s1, s2, r);
      s_awready <= '1' when r < 0.5 else '0';
      if s_wvalid = '1' and s_wready = '1' then
        assert aw_r < aw_w report "sort: W beat before its AW" severity failure;
        assert s_wstrb = x"FF" report "sort: wstrb" severity failure;
        a := awq(aw_r mod 64).addr / 4 + 2 * wk;
        mem.set(a, to_integer(signed(to_word(to_integer(signed(s_wdata(31 downto 0)))))));
        mem.set(a + 1, to_integer(signed(to_word(to_integer(signed(s_wdata(63 downto 32)))))));
        if wk = awq(aw_r mod 64).len - 1 then
          assert s_wlast = '1' report "sort: wlast is 0 at the last beat" severity failure;
          uniform(s1, s2, r);
          bq(b_w mod 64) := (0, 0, now + (1 + integer(r * 20.0)) * C_CORE_T);
          b_w  := b_w + 1;
          wk   := 0;
          aw_r := aw_r + 1;
        else
          assert s_wlast = '0' report "sort: wlast is 1 before the last beat" severity failure;
          wk := wk + 1;
        end if;
      end if;
      uniform(s1, s2, r);
      s_wready <= '1' when aw_r < aw_w and r < 0.7 else '0';
      s_bvalid <= '0';
      if b_r < b_w and now >= bq(b_r mod 64).t then
        s_bvalid <= '1';
        b_r      := b_r + 1;
      end if;
    end loop;
  end process sort_slave;

  -----------------------------------------------------------------------------
  -- video source (as tb_sgpu_s03)
  -----------------------------------------------------------------------------
  source : process(vid_clk)
    variable h, f : natural := 0;
    variable v    : natural := C_VA / 3 + 1;
    variable r, g, b : natural;
  begin
    if rising_edge(vid_clk) then
      if h < C_HA and v < C_VA then
        in_de <= '1';
        r := (h * 13 + v * 7 + f * 5 + G_SEED) mod 256;
        g := (h * 3 + v * 11 + f) mod 256;
        b := (h + v * h + f * 3) mod 256;
        in_data <= std_logic_vector(to_unsigned(r, 8) & to_unsigned(g, 8) & to_unsigned(b, 8));
      else
        in_de   <= '0';
        in_data <= (others => '0');
      end if;
      if h >= T(0) + T(1) and h < T(0) + T(1) + T(2) then in_hs <= '1'; else in_hs <= '0'; end if;
      if v >= T(4) + T(5) and v < T(4) + T(5) + T(6) then in_vs <= '1'; else in_vs <= '0'; end if;
      h := h + 1;
      if h = C_HT then
        h := 0;
        v := v + 1;
        if v = C_VT then
          v := 0;
          f := f + 1;
        end if;
      end if;
    end if;
  end process source;

  -----------------------------------------------------------------------------
  -- output check (mode 0 none, 2 output = blend(reference, input))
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
    variable ref_a  : words_t(0 to C_HA * C_VA - 1) := load(G_REF_A, C_HA * C_VA);
    variable ref_b  : words_t(0 to C_HA * C_VA - 1) := load(G_REF_B, C_HA * C_VA);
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
        if ref_sel = 1 then
          argb := to_word(ref_a(oy * C_HA + ox));
        else
          argb := to_word(ref_b(oy * C_HA + ox));
        end if;
        a := to_integer(unsigned(argb(31 downto 24)));
        for k in 0 to 2 loop
          c  := to_integer(unsigned(argb(k*8+7 downto k*8)));
          vv := to_integer(unsigned(exp(k*8+7 downto k*8)));
          exp(k*8+7 downto k*8) := std_logic_vector(to_unsigned(tb_blend(c, vv, a), 8));
        end loop;
        assert cur(23 downto 0) = exp(23 downto 0)
          report "pixel (" & integer'image(ox) & "," & integer'image(oy) & ") list " & integer'image(ref_sel)
                 & ": got " & to_hstring(cur(23 downto 0)) & ", expected " & to_hstring(exp(23 downto 0))
          severity failure;
        checked <= checked + 1;
      end if;
    end if;
  end process check;

  -----------------------------------------------------------------------------
  -- stimulus
  -----------------------------------------------------------------------------
  stim : process
    variable d      : std_logic_vector(31 downto 0);
    variable miss0  : std_logic_vector(31 downto 0);
    variable n0, sw0 : natural;
    variable ea     : words_t(0 to C_EA-1);
    variable eb     : words_t(0 to C_EB-1);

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

    -- G_HW_INDEX: the VB registers of a list (header of its VB file)
    procedure vb_regs(name : string; n, area : natural) is
      variable w   : words_t(0 to 27);
      variable lim : std_logic_vector(31 downto 0);
      variable bw  : std_logic_vector(31 downto 0);
    begin
      if n = 0 then   -- no vertex buffer: all banks with limit 0
        for k in 0 to 3 loop
          axw(16#0E0# + 4 * k, x"00000000");
        end loop;
        return;
      end if;
      w := load(name, 28);
      for k in 0 to 7 loop
        bw := std_logic_vector(to_unsigned(C_MEM + 4 * (area + to_integer(signed(to_word(w(4 + 3 * k))))), 32));
        bw(5 downto 0) := to_word(w(6 + 3 * k))(5 downto 0);   -- rec8, record type
        axw(16#0C0# + 4 * k, bw);
        if k mod 2 = 0 then
          lim(15 downto 0) := to_word(w(5 + 3 * k))(15 downto 0);
        else
          lim(31 downto 16) := to_word(w(5 + 3 * k))(15 downto 0);
          axw(16#0E0# + 4 * (k / 2), lim);
        end if;
      end loop;
    end procedure vb_regs;

    procedure sort(src, dst, tmp : natural) is
    begin
      if G_HW_INDEX and src = C_SRC_A then
        vb_regs(G_LIST_A & "_vb.hex", C_VNA, C_VBA);
      elsif G_HW_INDEX then
        vb_regs(G_LIST_B & "_vb.hex", C_VNB, C_VBB);
      end if;
      axw(16#090#, std_logic_vector(to_unsigned(C_MEM + 4 * src, 32)));
      axw(16#094#, std_logic_vector(to_unsigned(C_MEM + 4 * dst, 32)));
      axw(16#098#, std_logic_vector(to_unsigned(C_MEM + 4 * tmp, 32)));
      axw(16#09C#, std_logic_vector(to_unsigned(C_LEN, 32)));
      axw(16#0A0#, x"00000001");
    end procedure sort;

    -- wait for the end of the sort, check the counts and the list in memory
    procedure sort_done(tag : string; dst : natural; e : words_t; pass3 : boolean) is
      variable dd : std_logic_vector(31 downto 0);
      variable xw : words_t(0 to 3);
    begin
      loop
        axr(16#0A0#, dd);
        exit when dd(1 downto 0) = "00";
      end loop;
      assert dd(3) = '0' report tag & ": SORT_CTRL.refused" severity failure;
      assert (dd(2) = '1') = pass3 report tag & ": SORT_CTRL.3 passes " & to_hstring(dd) severity failure;
      assert dd(15 downto 8) = x"00" report tag & ": SORT_CTRL AXI errors" severity failure;
      axr(16#0A4#, dd);
      assert to_integer(unsigned(dd)) = e'length / 4 - 1
        report tag & ": SORT_UNITS " & integer'image(to_integer(unsigned(dd))) & ", expected "
               & integer'image(e'length / 4 - 1) severity failure;
      axr(16#0AC#, dd);
      report tag & ": " & integer'image(e'length / 4 - 1) & " units sorted in "
             & integer'image(to_integer(unsigned(dd))) & " clocks";
      if G_HW_INDEX then
        xw := (others => integer'low);   -- word 0
        if dst = C_D0 and C_VNA > 0 then
          xw := load(G_LIST_A & "_vb.hex", 4);
        elsif dst /= C_D0 and C_VNB > 0 then
          xw := load(G_LIST_B & "_vb.hex", 4);
        end if;
        for k in 0 to 2 loop
          axr(16#0F0# + 4 * k, dd);
          assert dd = to_word(xw(k))
            report tag & ": IDX register " & integer'image(k) & " " & to_hstring(dd) & ", expected "
                   & to_hstring(to_word(xw(k))) severity failure;
        end loop;
        axr(16#0FC#, dd);
        report tag & ": IDX_IN " & integer'image(to_integer(unsigned(to_word(xw(0))))) & ", IDX_MISS "
               & integer'image(to_integer(unsigned(to_word(xw(1))))) & ", IDX_WAIT "
               & integer'image(to_integer(unsigned(dd)));
      end if;
      for i in 0 to e'length - 1 loop
        assert mem.get(dst + i) = e(i)
          report tag & ": word " & integer'image(i) & " of the sorted list: got " & to_hstring(to_word(mem.get(dst + i)))
                 & ", expected " & to_hstring(to_word(e(i))) severity failure;
      end loop;
    end procedure sort_done;

    procedure show(tag : string; sel : natural; dst : natural) is
      variable dd : std_logic_vector(31 downto 0);
    begin
      chk_mode <= 0;
      frames(2);
      axr(16#044#, dd);
      assert unsigned(dd) = C_MEM + 4 * dst report tag & ": LIST_ACTIVE " & to_hstring(dd) severity failure;
      axr(16#00C#, dd);
      assert dd(1) = '0' report tag & ": STATUS.pending" severity failure;
      axr(16#028#, miss0);
      n0 := checked;
      ref_sel  <= sel;
      chk_mode <= 2;
      frames(3);
      chk_mode <= 0;
      axr(16#028#, dd);
      assert dd = miss0 report tag & ": LINE_MISS increments" severity failure;
      assert checked - n0 >= 2 * C_HA * C_VA report tag & ": too few checked pixels" severity failure;
      report tag & ": PASS";
    end procedure show;

  begin
    ea := load(G_LIST_A & "_exp.hex", C_EA);
    eb := load(G_LIST_B & "_exp.hex", C_EB);
    wait until loaded;
    for i in 0 to 9 loop
      wait until rising_edge(vid_clk);
    end loop;
    core_rst <= '0';
    vid_rst  <= '0';

    -- 1: registers
    axr(16#004#, d);
    assert d = x"00060000" report "VERSION " & to_hstring(d) severity failure;
    axr(16#078#, d);
    assert unsigned(d) = to_unsigned(C_CAPS, 32) report "CAPS " & to_hstring(d) severity failure;
    axw(16#090#, x"12345678");
    axr(16#090#, d);
    assert d = x"12345670" report "SORT_SRC " & to_hstring(d) severity failure;
    axw(16#09C#, x"FFFFFFFF");
    axr(16#09C#, d);
    assert d = x"00FFFFFF" report "SORT_LEN " & to_hstring(d) severity failure;
    axw(16#008#, x"00001001");                     -- overlay, display list

    -- 2: A (3 passes) into D0, tmp U
    sort(C_SRC_A, C_D0, C_U);
    axr(16#00C#, d);
    assert d(1) = '1' report "STATUS.pending is 0 while the sort runs" severity failure;
    axr(16#04C#, d);
    assert d(0) = '1' report "COMMIT.pending is 0 while the sort runs" severity failure;
    sort_done("list A", C_D0, ea, G_PASS3_A);
    show("sort list A", 1, C_D0);

    -- 3: B (1 pass) into D1, tmp = source
    sort(C_SRC_B, C_D1, C_SRC_B);
    sort_done("list B", C_D1, eb, false);
    show("sort list B", 2, C_D1);

    -- 4: destination = active list
    axr(16#058#, d);
    sw0 := to_integer(unsigned(d));
    sort(C_SRC_A, C_D1, C_U);
    for i in 0 to 20 loop
      wait until rising_edge(core_clk);
    end loop;
    axr(16#0A0#, d);
    assert d(3 downto 0) = "1000" report "SORT_CTRL after a sort into the active list " & to_hstring(d)
      severity failure;
    frames(1);
    axr(16#058#, d);
    assert to_integer(unsigned(d)) = sw0 report "swap after a refused sort" severity failure;
    axr(16#044#, d);
    assert unsigned(d) = C_MEM + 4 * C_D1 report "LIST_ACTIVE after a refused sort" severity failure;
    report "refused sort: PASS";

    -- 5: register commit (D1 again), then at once a sort of A into D0: the sort waits for the swap
    for i in 0 to C_R - 1 loop
      mem.set(C_D0 + i, 0);
    end loop;
    axw(16#040#, std_logic_vector(to_unsigned(C_MEM + 4 * C_D1, 32)));
    axw(16#04C#, x"00000001");
    sort(C_SRC_A, C_D0, C_U);
    axr(16#0A0#, d);
    assert d(1 downto 0) = "10" report "SORT_CTRL with a pending commit " & to_hstring(d) severity failure;
    sort_done("list A after a commit", C_D0, ea, G_PASS3_A);
    axr(16#058#, d);
    assert to_integer(unsigned(d)) >= sw0 + 1 report "no swap of the register commit" severity failure;
    show("sort after a commit", 1, C_D0);

    -- 6: a start that is queued while a sort is busy waits for the swap of that sort. Active = D0.
    -- Sort 1: A -> D1. While it is busy: SORT_* for B -> D0 and a second start. After the swap of
    -- D1, D0 is not the active list, so the second sort runs: 2 swaps, active = D0, not refused.
    axr(16#058#, d);
    sw0 := to_integer(unsigned(d));
    sort(C_SRC_A, C_D1, C_U);
    sort(C_SRC_B, C_D0, C_SRC_B);
    axr(16#0A0#, d);
    assert d(1 downto 0) = "11" report "step 6: the second start is not queued" severity failure;
    loop
      axr(16#0A0#, d);
      exit when d(1 downto 0) = "00";
    end loop;
    frames(3);
    axr(16#0A0#, d);
    assert d(3) = '0' report "step 6: the queued sort was refused (it started before the swap)" severity failure;
    axr(16#058#, d);
    assert to_integer(unsigned(d)) - sw0 = 2 report "step 6: swaps " & integer'image(to_integer(unsigned(d)) - sw0)
      severity failure;
    axr(16#044#, d);
    assert d = std_logic_vector(to_unsigned(C_MEM + 4 * C_D0, 32)) report "step 6: active list" severity failure;

    report "tb_sgpu_sort_sys: PASS (format " & integer'image(G_FORMAT) & ", " & integer'image(checked)
           & " pixels checked)";
    done <= true;
    wait;
  end process stim;


  -- the registers show a pending commit without a gap: also in the clock of the commit of the sort
  -- (the sort is idle, the fetcher sets its pending flag one clock later)
  pend_p : process(core_clk)
    alias a_pending is <<signal .tb_sgpu_sort_sys.dut.pending : std_logic>>;
    alias a_commit  is <<signal .tb_sgpu_sort_sys.dut.s_commit : std_logic>>;
  begin
    if rising_edge(core_clk) then
      assert not (a_commit = '1' and a_pending /= '1')
        report "pending is 0 in the clock of the commit of the sort" severity failure;
    end if;
  end process pend_p;
end architecture sim;
