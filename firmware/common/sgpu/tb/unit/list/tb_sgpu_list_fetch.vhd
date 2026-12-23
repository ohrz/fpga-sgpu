-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_list_fetch
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_list_fetch.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_list_fetch with an AXI4 read slave model (memory of 128 KiB at
--   C_MEM). The model has a random arready, a random latency and random gaps
--   in rvalid. It checks the bursts: INCR, size of the data bus, at most 16
--   beats, no 4 KiB boundary, at most G_MAX_OUT open bursts, rready = 1.
--   The two lists (G_LIST_A, G_LIST_B, text, from sw/tools/sgpu_list_gen.py)
--   are in the memory at C_BASE_A (not aligned to a burst) and C_BASE_B.
--   A walker model takes the entries and compares them with the lists
--   (16-byte units, 2 units for C_OP_TRAP: format v2 of sgpu_list_pkg).
--   Cases:
--     1  list A, full list, the END entry stays at the head
--     2  frame again without commit: list A again
--     3  frame after 3 entries of list A (bursts are open): list A again
--     4  commit of list B, frame in list A: list B, swap
--     5  list_max_i = 49 on list B: the entries in 49 units and an END entry
--        (a 2-unit entry that the limit cuts is dropped)
--     6  rate of list B with a fast slave (entries for each clock)
--     7  40 frames at random times, random walker, random slave
--     8  one SLVERR response: rerr_o = 1
--     9  G_LINE_SKIP: list B with a line table. A walker model that goes
--        through the lines and raises skip_i at random times for a random
--        line. Each entry that is not of a skipped line comes one time, in
--        order and complete; entries of skipped lines can be missing.
--        Frames without and during a jump, fast and random slave; then a
--        commit without a table: no jump, no 2-unit entry of a skipped line
--    10  the slave gives no data while the walker model empties the FIFO:
--        low_o is 1 for the last 16 units (+- 3: registers, 2-unit entries)
--   low_o (the FIFO runs empty soon): 1 before the walker model waits for an
--   entry in the list, 0 at the END entry, without a list and after a pause
--   of the walker (the FIFO is full or has the end of the list).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_list_pkg.all;

entity tb_sgpu_list_fetch is
  generic (
    G_SEED    : integer := 7;
    G_OUT_DIR : string  := ".";
    G_LIST_A  : string  := "a.hex";
    G_LIST_B  : string  := "b.hex";
    G_DATA_W  : positive := 64;
    G_MAX_OUT : positive := 4;
    G_LINE_SKIP : boolean := true
    );
end entity tb_sgpu_list_fetch;

architecture sim of tb_sgpu_list_fetch is

  constant C_T      : time := 6.667 ns;
  constant C_BYTES  : natural := G_DATA_W / 8;
  constant C_WORDS  : natural := 32768;                 -- 128 KiB
  constant C_MEM    : unsigned(31 downto 0) := x"1F00_0000";
  constant C_BASE_A : natural := 16#0030#;              -- byte offsets in the memory
  constant C_BASE_B : natural := 16#1010#;
  constant C_MAXL   : natural := 4100 * 4;

  type words_t is array (natural range <>) of integer;  -- 32-bit word xor 0x80000000
  subtype list_t is words_t(0 to C_MAXL-1);

  impure function load(name : string; n : natural) return words_t is
    file f      : text;
    variable l  : line;
    variable v  : std_logic_vector(31 downto 0);
    variable p  : words_t(0 to n-1);
    variable i  : natural := 0;
    variable st : file_open_status;
  begin
    p := (others => integer'low);                       -- word 0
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

  function unit_of(p : words_t; u : natural) return unit_t is
  begin
    return to_word(p(u*4+3)) & to_word(p(u*4+2)) & to_word(p(u*4+1)) & to_word(p(u*4));
  end function unit_of;

  -- the entry that starts at unit u
  function entry_of(p : words_t; u : natural) return entry_t is
    variable e : unit_t := unit_of(p, u);
  begin
    if op_units(e(31 downto 24)) = 2 then
      return unit_of(p, u + 1) & e;
    end if;
    return (C_ENTRY_BITS-1 downto C_UNIT_BITS => '0') & e;
  end function entry_of;

  function units_of(p : words_t; u : natural) return natural is
  begin
    return op_units(to_word(p(u*4))(31 downto 24));
  end function units_of;

  -- the bits of the entry with a function (f_slot_mask, all options off);
  -- unit 1 of a 1-unit entry has no defined value
  constant C_MASK : entry_t := f_slot_mask(false, false, false);
  function def_of(p : words_t; u : natural) return entry_t is
  begin
    if units_of(p, u) = 2 then
      return C_MASK;
    end if;
    return (C_ENTRY_BITS-1 downto C_UNIT_BITS => '0') & C_MASK(C_UNIT_BITS-1 downto 0);
  end function def_of;

  signal clk   : std_logic := '0';
  signal done  : boolean := false;
  signal rst   : std_logic := '1';

  signal list_next : unsigned(31 downto 0) := (others => '0');
  signal commit    : std_logic := '0';
  signal list_max  : unsigned(23 downto 0) := (others => '0');
  signal list_act  : unsigned(31 downto 0);
  signal pending, swap : std_logic;
  signal frame     : std_logic := '0';
  signal n_valid   : std_logic;
  signal n_entry   : entry_t;
  signal n_rd      : std_logic := '0';
  signal low       : std_logic;
  signal n_low, n_full : natural := 0;                  -- checks of low_o
  constant C_LINES : positive := 1080;
  signal ctab, lt_we, skip : std_logic := '0';
  signal lt_line, skip_next : unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
  signal lt_start  : unsigned(19 downto 0) := (others => '0');
  signal entries_cnt, bursts_cnt : unsigned(31 downto 0);
  signal rerr_cnt  : unsigned(15 downto 0);

  signal araddr  : std_logic_vector(31 downto 0);
  signal arlen   : std_logic_vector(7 downto 0);
  signal arsize  : std_logic_vector(2 downto 0);
  signal arburst : std_logic_vector(1 downto 0);
  signal arcache : std_logic_vector(3 downto 0);
  signal arprot  : std_logic_vector(2 downto 0);
  signal arvalid, arready : std_logic := '0';
  signal rdata   : std_logic_vector(G_DATA_W-1 downto 0) := (others => '0');
  signal rresp   : std_logic_vector(1 downto 0) := "00";
  signal rlast, rvalid : std_logic := '0';
  signal rready  : std_logic;

  -- slave model control
  signal fast      : boolean := false;
  signal hold      : boolean := false;           -- no data
  signal err_req   : natural := 0;               -- SLVERR requests of the test
  signal open_cnt  : natural := 0;

  -- burst queue (accepted AR, with the clock of the first beat)
  type q_t is record
    addr : natural;
    len  : natural;
    t    : time;
  end record q_t;
  type q_arr_t is array (0 to 15) of q_t;
  signal ar_cnt, r_cnt : natural := 0;
  signal q : q_arr_t;

begin

  clk <= not clk after C_T / 2 when not done;

  dut : entity work.sgpu_list_fetch
    generic map (G_ADDR_W => 32, G_DATA_W => G_DATA_W, G_BURST => 16, G_MAX_OUT => G_MAX_OUT, G_DEPTH => 64,
                 G_LINE_SKIP => G_LINE_SKIP, G_LINES => C_LINES)
    port map (
      clk_i => clk, rst_i => rst,
      commit_tab_i => ctab, lt_we_i => lt_we, lt_line_i => lt_line, lt_start_i => lt_start,
      skip_i => skip, skip_next_i => skip_next,
      list_next_i => list_next, commit_i => commit, list_max_i => list_max,
      list_active_o => list_act, pending_o => pending, swap_o => swap,
      frame_i => frame, n_valid_o => n_valid, n_entry_o => n_entry, n_rd_i => n_rd, low_o => low,
      m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => arsize, m_arburst_o => arburst,
      m_arcache_o => arcache, m_arprot_o => arprot, m_arvalid_o => arvalid, m_arready_i => arready,
      m_rdata_i => rdata, m_rresp_i => rresp, m_rlast_i => rlast, m_rvalid_i => rvalid,
      m_rready_o => rready,
      clear_i => '0', entries_o => entries_cnt, bursts_o => bursts_cnt, rerr_o => rerr_cnt);

  -----------------------------------------------------------------------------
  -- AXI4 read slave: address channel
  -----------------------------------------------------------------------------
  ar_p : process
    variable s1, s2 : positive := 5;
    variable r      : real;
    variable a, n   : natural;
    variable held   : boolean := false;
    variable h_addr, h_len : std_logic_vector(31 downto 0);
  begin
    s1 := G_SEED + 3;
    loop
      wait until rising_edge(clk);
      -- AXI rule: arvalid stays 1 with stable address until arready
      if held then
        assert arvalid = '1' and araddr = h_addr(31 downto 0) and arlen = h_len(7 downto 0)
          report "arvalid or the address changed before arready" severity failure;
      end if;
      held := false;
      if arvalid = '1' and arready = '1' then
        a := to_integer(unsigned(araddr) - C_MEM);
        n := to_integer(unsigned(arlen)) + 1;
        assert arburst = "01" report "burst is not INCR" severity failure;
        assert to_integer(unsigned(arsize)) = integer(log2(real(C_BYTES))) report "wrong arsize" severity failure;
        assert n <= 16 report "burst longer than 16 beats" severity failure;
        assert a mod C_BYTES = 0 report "address not aligned to the bus" severity failure;
        assert (a mod 4096) + n * C_BYTES <= 4096 report "burst crosses 4 KiB" severity failure;
        assert a + n * C_BYTES <= C_WORDS * 4 report "burst outside the memory" severity failure;
        assert ar_cnt - r_cnt < G_MAX_OUT report "too many open bursts" severity failure;
        if fast then
          q(ar_cnt mod 16) <= (a, n, now + 2 * C_T);
        else
          uniform(s1, s2, r);
          q(ar_cnt mod 16) <= (a, n, now + (3 + integer(r * 40.0)) * C_T);
        end if;
        ar_cnt <= ar_cnt + 1;
      elsif arvalid = '1' then
        held  := true;
        h_addr := araddr;
        h_len  := x"000000" & arlen;
      end if;
      if fast then
        arready <= '1';
      else
        uniform(s1, s2, r);
        arready <= '1' when r < 0.6 else '0';
      end if;
    end loop;
  end process ar_p;

  -----------------------------------------------------------------------------
  -- AXI4 read slave: data channel
  -----------------------------------------------------------------------------
  r_p : process
    variable mem   : words_t(0 to C_WORDS-1);
    variable la, lb : list_t;
    variable s1, s2 : positive := 9;
    variable r     : real;
    variable b     : q_t;
    variable d     : std_logic_vector(G_DATA_W-1 downto 0);
    variable k     : natural;
    variable err_done : natural := 0;
    variable err_b : boolean;
  begin
    mem := (others => integer'low);
    la := load(G_LIST_A, C_MAXL);
    lb := load(G_LIST_B, C_MAXL);
    for i in 0 to C_MAXL-1 loop
      if C_BASE_A / 4 + i < C_BASE_B / 4 then
        mem(C_BASE_A / 4 + i) := la(i);
      end if;
      if C_BASE_B / 4 + i < C_WORDS then
        mem(C_BASE_B / 4 + i) := lb(i);
      end if;
    end loop;
    s1 := G_SEED + 17;
    loop
      wait until rising_edge(clk);
      assert rready = '1' report "rready is 0" severity failure;
      rvalid <= '0';
      rlast  <= '0';
      if r_cnt < ar_cnt then
        b := q(r_cnt mod 16);
        if now >= b.t then
          k := 0;
          err_b := err_req > err_done;
          if err_b then
            err_done := err_done + 1;
          end if;
          while k < b.len loop
            if not fast then
              uniform(s1, s2, r);
            else
              r := 0.0;
            end if;
            if r < 0.75 and not hold then
              for w in 0 to C_BYTES/4 - 1 loop
                d(w*32+31 downto w*32) := to_word(mem((b.addr + k * C_BYTES) / 4 + w));
              end loop;
              rdata  <= d;
              rvalid <= '1';
              rlast  <= '1' when k = b.len - 1 else '0';
              rresp  <= "00";
              if err_b and k = 0 then
                rresp <= "10";
              end if;
              k := k + 1;
            else
              rvalid <= '0';
              rlast  <= '0';
            end if;
            wait until rising_edge(clk);
          end loop;
          rvalid <= '0';
          rlast  <= '0';
          r_cnt  <= r_cnt + 1;
        end if;
      end if;
    end loop;
  end process r_p;

  -----------------------------------------------------------------------------
  -- walker model and cases
  -----------------------------------------------------------------------------
  stim : process
    variable la, lb : list_t;
    variable na, nb : natural := 0;
    variable s1, s2 : positive := 1;
    variable r      : real;
    variable t0     : time;
    variable cyc    : natural;
    variable u, k, z : natural := 0;                    -- case 10

    procedure do_frame is
    begin
      frame <= '1';
      wait until rising_edge(clk);
      frame <= '0';
      wait for 1 ps;
      assert n_valid = '0' report "n_valid is 1 in the clock after the frame" severity failure;
    end procedure do_frame;

    -- units before END
    function ucount(p : words_t) return natural is
    begin
      for u in 0 to p'length / 4 - 1 loop
        if to_word(p(u*4))(31 downto 24) = C_OP_END then
          return u;
        end if;
      end loop;
      return p'length / 4;
    end function ucount;

    -- take n entries of list p and compare them (a transfer is n_rd = 1 and
    -- n_valid = 1 at a clock edge); with chk_end, the END entry must then
    -- stay at the head for 50 clocks
    procedure take(p : words_t; n : natural; rnd : boolean; chk_end : boolean; what : string) is
      variable i  : natural := 0;
      variable u  : natural := 0;              -- unit of entry i
      variable k  : natural := 0;
      variable z  : natural := 0;              -- clocks without an entry
      variable go : boolean;
      variable l_end : natural := 0;           -- low_o must be 1 without an entry before this unit
    begin
      if list_max = 0 then                     -- (with a limit low_o falls with the address of the last burst)
        l_end := maximum(ucount(p), 8) - 8;
      end if;
      while i < n loop
        if i = 40 and z = 0 and k > 0 and rnd then
          n_rd <= '0';
          for c in 0 to 999 loop
            wait until rising_edge(clk);
          end loop;
          assert low = '0' report what & ": low_o is 1 after a pause" severity failure;
          n_full <= n_full + 1;
          k := 0;
        end if;
        if rnd then
          uniform(s1, s2, r);
          go := r < 0.5;
        else
          go := true;
        end if;
        n_rd <= '1' when go else '0';
        wait until rising_edge(clk);
        if n_rd = '1' and n_valid = '1' then
          assert (n_entry and def_of(p, u)) = (entry_of(p, u) and def_of(p, u))
                 and (n_entry and not C_MASK) = (C_ENTRY_BITS-1 downto 0 => '0')
            report what & ": entry " & integer'image(i) & " is " & to_hstring(n_entry)
                   & ", list " & to_hstring(entry_of(p, u)) & " in the bits " & to_hstring(def_of(p, u))
            severity failure;
          u := u + units_of(p, u);
          i := i + 1;
        end if;
        z := 0 when n_valid = '1' else z + 1;
        if z > 2 and u < l_end then              -- (an entry of 2 units can take 2 clocks)
          assert low = '1' report what & ": low_o is 0 without an entry after unit " & integer'image(u) severity failure;
          n_low <= n_low + 1;
        end if;
        k := k + 1;
        assert k < 400000 report what & ": no entry " & integer'image(i) severity failure;
      end loop;
      n_rd <= '0';
      if chk_end then
        -- the END entry can come later (slave latency); the values at an
        -- edge are the values of the clock before it, thus one edge first
        k := 0;
        wait until rising_edge(clk);
        while n_valid = '0' loop
          wait until rising_edge(clk);
          k := k + 1;
          assert k < 1000 report what & ": no END entry" severity failure;
        end loop;
        for c in 0 to 49 loop
          wait until rising_edge(clk);
          assert n_valid = '1' and e_op(n_entry) = C_OP_END
            report what & ": the END entry is not at the head (clock " & integer'image(c) & ", n_valid "
                   & std_logic'image(n_valid) & ", head " & to_hstring(n_entry) & ")" severity failure;
          assert c < 2 or low = '0' report what & ": low_o is 1 at the END entry" severity failure;
        end loop;
      end if;
    end procedure take;

    -- entries before END; a 2-unit entry without its second unit ends it too
    function count(p : words_t) return natural is
      variable u, i : natural := 0;
      variable op   : std_logic_vector(7 downto 0);
    begin
      while u < C_MAXL / 4 - 1 loop
        op := to_word(p(u*4))(31 downto 24);
        exit when op = C_OP_END;
        exit when op_units(op) = 2 and to_word(p(u*4+4))(31 downto 24) /= C_OP_CONT;
        u := u + op_units(op);
        i := i + 1;
      end loop;
      return i;
    end function count;

    variable lb50 : words_t(0 to 50 * 4 - 1);

    -- case 9 (G_LINE_SKIP)
    alias jgo_s is << signal .tb_sgpu_list_fetch.dut.jgo : std_logic >>;
    variable n_jump, n_skip, n_miss, n_cut : natural := 0;

    function y_of(p : words_t; u : natural) return natural is
    begin
      return to_integer(unsigned(to_word(p(u*4))(C_COORD_BITS-1 downto 0)));
    end function y_of;

    function is_end(p : words_t; u : natural) return boolean is
    begin
      -- (count: a 2-unit entry without its second unit ends the list too)
      return u >= C_MAXL / 4 - 1 or to_word(p(u*4))(31 downto 24) = C_OP_END
             or (units_of(p, u) = 2 and to_word(p(u*4+4))(31 downto 24) /= C_OP_CONT);
    end function is_end;

    procedure write_table(p : words_t) is
      variable u : natural := 0;
    begin
      for y in 0 to C_LINES-1 loop
        while not is_end(p, u) and y_of(p, u) < y loop
          u := u + units_of(p, u);
        end loop;
        lt_we    <= '1';
        lt_line  <= to_unsigned(y, lt_line'length);
        lt_start <= to_unsigned(u, lt_start'length);
        wait until rising_edge(clk);
      end loop;
      lt_we <= '0';
    end procedure write_table;

    -- one frame: u is the unit of the next entry, ln the line of the walker
    procedure skip_frame(p : words_t; p_skip, p_frame, p_rd : real; what : string) is
      variable u, v, ln, k : natural := 0;
      variable is_skip : boolean;
    begin
      do_frame;
      loop
        exit when is_end(p, u);
        ln := maximum(ln, y_of(p, u));
        uniform(s1, s2, r);
        if r < p_skip then
          uniform(s1, s2, r);
          skip_next <= to_unsigned(ln + 1 + integer(r * r * 80.0), skip_next'length);
          skip      <= '1';
          n_rd      <= '0';
          n_skip    := n_skip + 1;
          wait until rising_edge(clk);
          k := 0;
          loop
            wait for 1 ps;
            uniform(s1, s2, r);
            is_skip := n_valid = '1' and e_op(n_entry) /= C_OP_END and e_y0(n_entry) < skip_next;
            n_rd    <= '1' when is_skip and r < p_rd else '0';
            exit when n_valid = '1' and not is_skip;
            if is_skip and r < p_rd then
              -- this entry: the next one of the list or a later one
              v := u;
              while not is_end(p, v) and (n_entry and def_of(p, v)) /= (entry_of(p, v) and def_of(p, v)) loop
                v := v + units_of(p, v);
                n_miss := n_miss + 1;
              end loop;
              assert not is_end(p, v) and y_of(p, v) < to_integer(skip_next)
                report what & ": the entry " & to_hstring(n_entry) & " in a skip is not in the list" severity failure;
              u := v + units_of(p, v);
            end if;
            uniform(s1, s2, r);
            if r < p_frame then
              n_rd  <= '0';
              skip  <= '0';
              n_cut := n_cut + 1;
              return;
            end if;
            wait until rising_edge(clk);
            n_jump := n_jump + boolean'pos(jgo_s = '1');
            k := k + 1;
            assert k < 5000 report what & ": no entry after a skip" severity failure;
          end loop;
          skip <= '0';
          n_rd <= '0';
          while not is_end(p, u) and y_of(p, u) < to_integer(skip_next) loop
            u := u + units_of(p, u);
            n_miss := n_miss + 1;
          end loop;
          wait until rising_edge(clk);
        end if;
        exit when is_end(p, u);
        -- the next entry of the list, not of a skipped line
        uniform(s1, s2, r);
        n_rd <= '1' when r < p_rd else '0';
        wait until rising_edge(clk);
        k := 0;
        while n_rd = '0' or n_valid = '0' loop
          n_rd <= '1';
          wait until rising_edge(clk);
          k := k + 1;
          assert k < 5000 report what & ": no entry" severity failure;
        end loop;
        n_rd <= '0';
        assert (n_entry and def_of(p, u)) = (entry_of(p, u) and def_of(p, u))
          report what & ": unit " & integer'image(u) & " is " & to_hstring(n_entry) & ", list "
                 & to_hstring(entry_of(p, u)) severity failure;
        u := u + units_of(p, u);
      end loop;
      k := 0;
      for c in 0 to 49 loop
        wait until rising_edge(clk);
        while n_valid = '0' loop
          wait until rising_edge(clk);
          k := k + 1;
          assert k < 5000 report what & ": no END entry" severity failure;
        end loop;
        assert e_op(n_entry) = C_OP_END report what & ": entry after the list" severity failure;
      end loop;
    end procedure skip_frame;
  begin
    la := load(G_LIST_A, C_MAXL);
    lb := load(G_LIST_B, C_MAXL);
    na := count(la);
    nb := count(lb);
    report "list A " & integer'image(na) & " entries, list B " & integer'image(nb) & " entries";
    s1 := G_SEED + 1;
    wait for 10 * C_T;
    wait until rising_edge(clk);
    rst <= '0';
    for c in 0 to 9 loop
      wait until rising_edge(clk);
      assert low = '0' report "low_o is 1 without a list" severity failure;
    end loop;

    -- active list = A
    list_next <= C_MEM + C_BASE_A;
    commit    <= '1';
    wait until rising_edge(clk);
    commit    <= '0';
    wait for 1 ps;
    assert pending = '1' report "no pending after commit" severity failure;
    wait until rising_edge(clk);

    -- 1
    do_frame;
    assert list_act = C_MEM + C_BASE_A and pending = '0' report "case 1: no swap to A" severity failure;
    take(la, na, true, true, "case 1");
    -- 2
    do_frame;
    take(la, na, true, true, "case 2");
    -- 3
    do_frame;
    take(la, 3, false, false, "case 3a");
    do_frame;
    take(la, na, true, true, "case 3");
    report "cases 1-3: PASS";

    -- 4
    do_frame;
    take(la, 2, false, false, "case 4a");
    list_next <= C_MEM + C_BASE_B;
    commit    <= '1';
    wait until rising_edge(clk);
    commit    <= '0';
    for c in 0 to 20 loop
      wait until rising_edge(clk);
    end loop;
    assert list_act = C_MEM + C_BASE_A and pending = '1' report "case 4: swap before the frame" severity failure;
    do_frame;
    assert list_act = C_MEM + C_BASE_B and pending = '0' report "case 4: no swap to B" severity failure;
    take(lb, nb, true, true, "case 4");
    report "case 4: PASS";

    -- 5
    for i in 0 to 50 * 4 - 1 loop
      if i < 49 * 4 then
        lb50(i) := lb(i);
      else
        lb50(i) := integer'low;
      end if;
    end loop;
    list_max <= to_unsigned(49, 24);
    do_frame;
    take(lb50, count(lb50), true, true, "case 5");
    list_max <= (others => '0');
    report "case 5: PASS";

    -- 6
    fast <= true;
    wait for 200 * C_T;
    wait until rising_edge(clk);
    do_frame;
    t0 := now;
    take(lb, nb, false, true, "case 6");
    cyc := (now - t0) / C_T - 50;
    report "case 6: PASS, " & integer'image(nb) & " entries (" & integer'image(ucount(lb))
           & " units) in " & integer'image(cyc) & " clocks";
    assert real(cyc) <= real(ucount(lb)) * real(128 / G_DATA_W) * 1.1 + 50.0
      report "case 6: rate is too low" severity failure;
    fast <= false;
    wait for 200 * C_T;
    wait until rising_edge(clk);

    -- 7
    for f in 0 to 39 loop
      do_frame;
      uniform(s1, s2, r);
      if f mod 2 = 0 then
        take(lb, minimum(nb, integer(r * real(nb + 40))), true, false, "case 7 frame " & integer'image(f));
      else
        take(lb, integer(r * 40.0), false, false, "case 7 frame " & integer'image(f));
      end if;
      uniform(s1, s2, r);
      for c in 0 to integer(r * 30.0) loop
        wait until rising_edge(clk);
      end loop;
    end loop;
    do_frame;
    take(lb, nb, true, true, "case 7 end");
    report "case 7: PASS";

    -- 8
    assert rerr_cnt = 0 report "rerr before case 8" severity failure;
    err_req <= 1;
    do_frame;
    take(lb, 20, false, false, "case 8");
    wait for 500 * C_T;
    assert rerr_cnt = 1 report "case 8: rerr is " & integer'image(to_integer(rerr_cnt)) severity failure;
    report "case 8: PASS";

    -- 9
    if G_LINE_SKIP then
      for t in 0 to 2 loop                                  -- t = 2: a list without a table
        if t < 2 then
          write_table(lb);
        end if;
        ctab   <= '1' when t < 2 else '0';
        commit <= '1';
        wait until rising_edge(clk);
        commit <= '0';
        n_jump := 0;
        n_skip := 0;
        n_miss := 0;
        n_cut  := 0;
        for f in 0 to 23 loop
          fast <= f mod 4 = 3;
          skip_frame(lb, 0.02, 0.0005 * real(f mod 3), 0.5 + 0.5 * real(f mod 2), "case 9 frame " & integer'image(f));
        end loop;
        report "case 9 list " & integer'image(t) & ": " & integer'image(n_skip) & " skips, " & integer'image(n_jump)
          & " jumps, " & integer'image(n_miss) & " entries not read, " & integer'image(n_cut) & " frames in a skip";
        assert (t = 2 and n_jump = 0) or (t < 2 and n_jump > 20) report "case 9: number of jumps" severity failure;
      end loop;
      report "case 9: PASS";
    end if;

    -- 10
    fast <= false;
    do_frame;
    for c in 0 to 999 loop
      wait until rising_edge(clk);
    end loop;
    hold <= true;
    u    := 0;
    k    := 0;
    z    := 0;
    n_rd <= '1';
    while z < 6 loop
      wait until rising_edge(clk);
      z := 0 when n_valid = '1' else z + 1;
      if n_rd = '1' and n_valid = '1' then
        if low = '1' then
          k := k + units_of(lb, u);
        end if;
        u := u + units_of(lb, u);
      end if;
    end loop;
    n_rd <= '0';
    report "case 10: " & integer'image(u) & " units in the FIFO, low_o for the last " & integer'image(k);
    assert u > 45 and abs(k - 16) <= 3 report "case 10: level of low_o" severity failure;
    hold <= false;
    do_frame;
    take(lb, nb, true, true, "case 10");
    report "case 10: PASS";

    report "tb_sgpu_list_fetch: PASS (" & integer'image(to_integer(bursts_cnt)) & " bursts, "
           & integer'image(to_integer(entries_cnt)) & " entries), low_o: " & integer'image(n_low) & " clocks without an entry, "
           & integer'image(n_full) & " pauses";
    assert n_low > 0 and n_full > 0 report "low_o: a case is missing" severity failure;
    done <= true;
    wait;
  end process stim;

end architecture sim;
