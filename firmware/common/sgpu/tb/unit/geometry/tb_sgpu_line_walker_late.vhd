-------------------------------------------------------------------------------
-- Title      : Overload test bench of sgpu_line_walker (G_LATE_LIMIT)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_line_walker_late.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-18
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_line_walker with G_FOUR_LINES and periodic line events (one in
--   G_LINE_CLKS clocks, G_V_TOTAL events in a frame) and more active objects
--   than the array has. A model of the list path gives one entry in
--   G_SETUP_CLKS clocks through a FIFO of 256 entries. A model of the fill
--   unit needs one clock for each word of G_FILL_W pixels.
--   The list is G_LIST (text, one 32-bit word for each line, RECT and TRAP
--   entries of format v3), or without a name a list of random trapezoids:
--   most of them are in the lines G_H/4 to G_H/2.
--   A reference model calculates each walk again: the merge by the order,
--   the edge walk, the late state, the limit and the array. Checks:
--     - each span (x0, x1, color) and its sequence; a line without an abort
--       has all spans, an aborted line the first ones, a skipped line none,
--     - the objects in the array and the drops after each walk,
--     - the limit works only after an abort and a drop in the same frame,
--     - the number of lines without done is in G_MIN_MISS .. G_MAX_MISS.
--   G_LINE_SKIP: the walker and the list path skip the new entries of a line
--   after the first drop. The model takes the number of new entries of a walk
--   from the walker and does the walk at its end. A walk without a skip must
--   take all entries of the line. After a skip because of a drop, the array
--   must be the same as without the skip.
--   G_LATE_SKIP: a walk without spans can also skip its new entries, but not
--   in line 0. The model loses the same objects as the walker.
--   With G_RAW, the model of the list path is replaced by sgpu_list_fetch
--   (with the line table) and sgpu_tri_setup_stream and a memory. G_RAW has
--   the units of the sorted list (TRI or PTRI), G_LIST the same list after
--   sgpu_tri_hw. The report has the clocks from skip_o to the first entry of
--   the next line at the walker.
--   The report has the lines without done, the aborts and the drops of each
--   frame (compare with LINE_MISS, FILL_ABORT and WALK_DROP of the board).
--   Run it with and without a limit.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_list_pkg.all;

entity tb_sgpu_line_walker_late is
  generic (
    G_SEED       : integer  := 7;
    G_OUT_DIR    : string   := ".";
    G_LIST       : string   := "";
    G_W          : positive := 1920;
    G_H          : positive := 240;
    G_V_TOTAL    : positive := 270;
    G_FRAMES     : positive := 2;
    G_MAX_ACTIVE : positive := 2048;
    G_LATE_LIMIT : boolean  := true;
    G_LIMIT      : natural  := 1024;
    G_OBJECTS    : positive := 9000;      -- trapezoids of the random list
    G_LINE_CLKS  : positive := 2222;
    G_SETUP_CLKS : positive := 8;
    G_FILL_W     : positive := 8;
    G_LINE_SKIP   : boolean := false;
    G_LATE_SKIP   : boolean := false;     -- late_skip_i (needs G_LINE_SKIP)
    G_PACK_FLAT   : boolean := false;     -- real list path: short flat triangles in the list
    G_JUMP       : natural  := 200;       -- model of the list path: clocks of a jump; 0: no jump
    G_RAW        : string   := "";        -- the sorted list of G_LIST as the board has it: the real list path
    G_LAT        : positive := 40;        -- real list path: clocks from the address to the first beat
    G_STALL      : natural  := 0;         -- real list path: percent of the clocks without a beat
    G_MIN_SKIPS  : natural  := 0;         -- jumps of the real list path in the run
    G_MIN_LATE_SKIPS : natural := 0;      -- late skips in the run
    G_MIN_MISS   : natural  := 0;         -- for each frame
    G_MAX_MISS   : natural  := 100000
    );
end entity tb_sgpu_line_walker_late;

architecture sim of tb_sgpu_line_walker_late is

  constant C_UNITS : positive := f_units(true, true, true);
  constant C_BUS   : positive := C_UNIT_BITS * C_UNITS;
  constant C_T     : time := 6.667 ns;

  -- one object: the entry of the walker port and the edge state of the reference model
  type obj_t is record
    y0, y1, order : integer;
    sw    : boolean;
    side  : std_logic;
    ym    : integer;
    l, r, dl, dr, x3, dx3 : signed(31 downto 0);
    color : std_logic_vector(31 downto 0);
    e     : std_logic_vector(C_BUS-1 downto 0);
  end record;
  type objs_t is array (natural range <>) of obj_t;
  type objs_ptr is access objs_t;
  type nats_t is array (natural range <>) of natural;

  function f_sl (b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function f_sl;
  type nats_ptr is access nats_t;

  function f_entry (o : obj_t) return std_logic_vector is
    variable e : std_logic_vector(C_BUS-1 downto 0) := (others => '0');
  begin
    e(31 downto 24) := C_OP_TRAP;
    e(12 downto 0)  := std_logic_vector(to_unsigned(o.y0, 13));
    e(44 downto 32) := std_logic_vector(to_unsigned(o.y1, 13));
    e(63 downto 48) := std_logic_vector(to_unsigned(o.order, 16));
    e(95 downto 64) := o.color;
    e(127 downto 96) := std_logic_vector(o.l);
    e(128+31 downto 128+24) := C_OP_CONT;
    e(128+63 downto 128+32) := std_logic_vector(o.dl);
    e(128+95 downto 128+64) := std_logic_vector(o.r);
    e(128+127 downto 128+96) := std_logic_vector(o.dr);
    return e;
  end function f_entry;

  type list_t is protected
    procedure load;
    impure function count return natural;
    impure function get (i : natural) return obj_t;
  end protected list_t;

  type list_t is protected body
    variable p : objs_ptr;
    variable n : natural := 0;

    procedure add (o : obj_t) is
      variable q : objs_ptr;
    begin
      if p = null then
        p := new objs_t(0 to 1023);
      elsif n = p'length then
        q := new objs_t(0 to 2*n-1);
        q(0 to n-1) := p.all;
        deallocate(p);
        p := q;
      end if;
      p(n) := o;
      n := n + 1;
    end procedure add;

    procedure load_file is
      file f     : text;
      variable l : line;
      variable u : unit_t;
      variable o : obj_t;
      variable e : std_logic_vector(C_BUS-1 downto 0);
      variable sl : integer;
      impure function rd return unit_t is
        variable v : std_logic_vector(31 downto 0);
        variable r : unit_t;
      begin
        for k in 0 to 3 loop
          readline(f, l);
          hread(l, v);
          r(32*k+31 downto 32*k) := v;
        end loop;
        return r;
      end function rd;
      variable u0 : unit_t;
    begin
      file_open(f, G_LIST, read_mode);
      while not endfile(f) loop
        u0 := rd;
        exit when u0(31 downto 24) = C_OP_END;
        e := (others => '0');
        e(C_UNIT_BITS-1 downto 0) := u0;
        for k in 1 to unit_count(u0) - 1 loop
          u  := rd;
          sl := f_unit_slot(u0, k, true, true, true);
          if sl >= 1 then
            e(sl*C_UNIT_BITS+C_UNIT_BITS-1 downto sl*C_UNIT_BITS) := u;
          end if;
        end loop;
        o.e := e;
        o.y0 := to_integer(unsigned(e(12 downto 0)));
        o.y1 := to_integer(unsigned(e(44 downto 32)));
        o.order := to_integer(unsigned(e(63 downto 48)));
        o.sw := false;
        o.side := '0';
        o.ym := 0;
        o.x3 := (others => '0');
        o.dx3 := (others => '0');
        if u0(31 downto 24) = C_OP_RECT then
          o.l := signed(std_logic_vector'("000" & e(76 downto 64) & x"0000"));
          o.r := signed(std_logic_vector'("000" & e(92 downto 80) & x"0000"));
          o.dl := (others => '0');
          o.dr := (others => '0');
          o.color := e(127 downto 96);
        else
          assert u0(31 downto 24) = C_OP_TRAP report "entry with another op" severity failure;
          o.color := e(95 downto 64);
          o.l  := signed(e(127 downto 96));
          o.dl := signed(e(191 downto 160));
          o.r  := signed(e(223 downto 192));
          o.dr := signed(e(255 downto 224));
          if e(C_F_S) = '1' then
            o.sw  := true;
            o.ym  := to_integer(unsigned(e(256+12 downto 256)));
            o.side := e(256+16);
            o.x3  := signed(e(256+63 downto 256+32));
            o.dx3 := signed(e(256+95 downto 256+64));
          end if;
        end if;
        add(o);
      end loop;
      file_close(f);
    end procedure load_file;

    procedure load_random is
      variable s1 : positive := G_SEED + 100;
      variable s2 : positive := 55;
      variable r  : real;
      variable o  : obj_t;
      variable at : nats_t(0 to G_H);
      variable k  : natural := 0;
      impure function rnd (a, b : integer) return integer is
      begin
        uniform(s1, s2, r);
        return a + integer(floor(r * real(b - a + 1)));
      end function rnd;
    begin
      -- the start lines first (the list has the order of y0, then order)
      at := (others => 0);
      for i in 1 to G_OBJECTS loop
        if rnd(0, 9) = 0 then
          k := rnd(0, G_H-1);
        else
          k := rnd(G_H/4, G_H/2);
        end if;
        at(k) := at(k) + 1;
      end loop;
      for y in 0 to G_H-1 loop
        k := 0;
        for i in 1 to at(y) loop
          k := k + rnd(0, 60000 / at(y));
          o.y0 := y;
          o.y1 := y + rnd(1, 60);
          o.order := k;
          o.sw := false;
          o.side := '0';
          o.ym := 0;
          o.x3 := (others => '0');
          o.dx3 := (others => '0');
          o.l := to_signed(rnd(-20, G_W) * 65536 + rnd(0, 65535), 32);
          o.r := o.l + rnd(0, 12 * 65536);
          o.dl := to_signed(rnd(-40000, 40000), 32);
          o.dr := o.dl + rnd(-3000, 3000);
          o.color := x"FF" & std_logic_vector(to_unsigned(n mod 2**24, 24));
          o.e := f_entry(o);
          add(o);
        end loop;
      end loop;
    end procedure load_random;

    procedure load is
    begin
      if G_LIST'length > 0 then
        load_file;
      else
        load_random;
      end if;
    end procedure load;

    impure function count return natural is
    begin
      return n;
    end function count;

    impure function get (i : natural) return obj_t is
    begin
      return p(i);
    end function get;
  end protected body list_t;

  shared variable list : list_t;

  signal clk   : std_logic := '0';
  signal rst   : std_logic := '1';
  signal fin   : boolean := false;
  signal ready : boolean := false;

  signal ev      : std_logic := '0';
  signal ev_line : unsigned(12 downto 0) := (others => '0');
  signal ev_bank : unsigned(1 downto 0) := "00";
  signal w_done  : std_logic;
  signal w_dline : unsigned(12 downto 0);
  signal frame, n_valid, n_rd : std_logic := '0';
  signal n_entry : std_logic_vector(C_BUS-1 downto 0) := (others => '0');
  signal f_valid, f_ready, f_flush, f_idle : std_logic;
  signal f_x0, f_x1 : unsigned(12 downto 0);
  signal f_color    : std_logic_vector(31 downto 0);
  signal abort_cnt, drop_cnt : unsigned(31 downto 0);
  signal lend    : std_logic;
  signal limit   : unsigned(15 downto 0);

  signal fill_left : natural := 0;
  signal skip : std_logic;
  signal skip_next : unsigned(12 downto 0);
  signal m_valid, r_valid : std_logic := '0';
  signal m_entry, r_entry : std_logic_vector(C_BUS-1 downto 0) := (others => '0');
  signal raw_ready : boolean := false;

begin

  clk   <= not clk after C_T / 2 when not fin;
  limit <= to_unsigned(G_LIMIT, 16);

  dut : entity work.sgpu_line_walker
    generic map (G_MAX_WIDTH => G_W, G_X_BITS => 13, G_MAX_ACTIVE => G_MAX_ACTIVE, G_SPAN_DEPTH => 32,
                 G_FILL_W => G_FILL_W, G_HW_SETUP => true, G_ZBUFFER => true, G_GOURAUD => true,
                 G_FOUR_LINES => true, G_LATE_LIMIT => G_LATE_LIMIT, G_LINE_SKIP => G_LINE_SKIP)
    port map (
      clk_i => clk, rst_i => rst,
      ev_i => ev, ev_line_i => ev_line, ev_bank_i => ev_bank(0), ev_bank_hi_i => ev_bank(1),
      width_i => to_unsigned(G_W, 13),
      done_o => w_done, done_line_o => w_dline, done_bank_o => open,
      frame_o => frame, n_valid_i => n_valid, n_entry_i => n_entry, n_rd_o => n_rd,
      f_valid_o => f_valid, f_ready_i => f_ready, f_x0_o => f_x0, f_x1_o => f_x1,
      f_color_o => f_color, f_bank_o => open, f_flush_o => f_flush, f_idle_i => f_idle,
      f_z_o => open, f_zw_o => open, f_g_o => open, f_p_o => open, f_dp_o => open, f_lend_o => lend,
      clear_i => '0', abort_o => abort_cnt, max_clks_o => open, spans_o => open,
      drop_o => drop_cnt, active_max_o => open, limit_i => limit, skip_en_i => '1', late_skip_i => f_sl(G_LATE_SKIP), skip_o => skip, skip_next_o => skip_next);

  load_p : process
  begin
    list.load;
    report "objects " & integer'image(list.count);
    ready <= true;
    wait;
  end process load_p;

  -----------------------------------------------------------------------------
  -- model of the fill unit: one clock for each word
  -----------------------------------------------------------------------------
  f_ready <= '1' when fill_left <= 1 else '0';
  f_idle  <= '1' when fill_left = 0 else '0';
  fill_p : process(clk)
  begin
    if rising_edge(clk) then
      if f_flush = '1' or rst = '1' then
        fill_left <= 0;
      elsif f_valid = '1' and f_ready = '1' then
        fill_left <= to_integer((f_x1 - 1) / G_FILL_W) - to_integer(f_x0 / G_FILL_W) + 1;
      elsif fill_left > 0 then
        fill_left <= fill_left - 1;
      end if;
    end if;
  end process fill_p;

  -----------------------------------------------------------------------------
  -- model of the list path: one entry in G_SETUP_CLKS clocks, FIFO of 256
  -----------------------------------------------------------------------------
  list_p : process(clk, fin)
    type fifo_t is array (0 to 255) of natural;
    variable q : fifo_t;
    variable rp, wp, level, made, t, jl, jumps, jumped : natural := 0;
    variable skipped : boolean := false;
  begin
    if G_RAW'length = 0 and rising_edge(clk) and ready then
      if frame = '1' then
        level := 0;
        rp := wp;
        made := 0;
        t := 60;
        skipped := false;
      else
        if n_rd = '1' then
          assert m_valid = '1' report "read without an entry" severity failure;
          assert q(rp) < list.count report "the walker removes the END entry" severity failure;
          rp := (rp + 1) mod 256;
          level := level - 1;
        end if;
        if skip = '0' then
          skipped := false;
        elsif not skipped and G_JUMP > 0 then
          -- the list path jumps to the first entry after the line; the entries before it are not made
          skipped := true;
          jl := made;
          while made < list.count and list.get(made).y0 < to_integer(skip_next) loop
            made := made + 1;
          end loop;
          if made > jl then
            jumps := jumps + 1;
            jumped := jumped + made - jl;
            -- a short rest is read as before
            if (made - jl) * 6 < G_JUMP then
              t := (made - jl) * 6 + G_SETUP_CLKS - 1;
            else
              t := G_JUMP;
            end if;
          end if;
        end if;
        if t > 0 then
          t := t - 1;
        elsif made <= list.count and level < 256 then    -- entry count: the END entry
          q(wp) := made;
          wp := (wp + 1) mod 256;
          level := level + 1;
          made := made + 1;
          t := G_SETUP_CLKS - 1;
        end if;
      end if;
      m_valid <= '0';
      if level > 0 then
        m_valid <= '1';
        if q(rp) < list.count then
          m_entry <= list.get(q(rp)).e;
        else
          m_entry <= (others => '0');
        end if;
      end if;
    end if;
    if fin and jumps > 0 then
      report "jumps " & integer'image(jumps) & ", entries not made " & integer'image(jumped);
      jumps := 0;
    end if;
  end process list_p;

  n_valid <= m_valid when G_RAW'length = 0 else r_valid;
  n_entry <= m_entry when G_RAW'length = 0 else r_entry;

  -----------------------------------------------------------------------------
  -- the real list path: memory, sgpu_list_fetch, sgpu_tri_setup_stream
  -----------------------------------------------------------------------------
  raw_g : if G_RAW'length > 0 generate
    type ints_t is array (natural range <>) of integer;
    type ints_ptr is access ints_t;
    type lens_t is array (0 to 7) of natural;
    signal araddr  : std_logic_vector(31 downto 0);
    signal arlen   : std_logic_vector(7 downto 0);
    signal arvalid : std_logic;
    signal rdata   : std_logic_vector(63 downto 0) := (others => '0');
    signal rlast, rvalid : std_logic := '0';
    signal commit  : std_logic := '0';
    signal lt_we   : std_logic := '0';
    signal lt_line : unsigned(12 downto 0) := (others => '0');
    signal lt_start : unsigned(19 downto 0) := (others => '0');
    signal fe_valid, fe_rd : std_logic;
    signal fe_entry : std_logic_vector(C_BUS-1 downto 0);
    constant C_MEM : natural := 16#0100_0000#;
  begin
    fetch : entity work.sgpu_list_fetch
      generic map (G_HW_SETUP => true, G_ZBUFFER => true, G_GOURAUD => true, G_PACK_TRI => true, G_PACK_FLAT => G_PACK_FLAT,
                   G_LINE_SKIP => G_LINE_SKIP, G_LINES => G_H)
      port map (
        clk_i => clk, rst_i => rst, list_next_i => to_unsigned(C_MEM, 32), commit_i => commit, commit_tab_i => '1',
        list_max_i => (others => '0'), list_active_o => open, pending_o => open, swap_o => open,
        frame_i => frame, n_valid_o => fe_valid, n_entry_o => fe_entry, n_rd_i => fe_rd,
        lt_we_i => lt_we, lt_line_i => lt_line, lt_start_i => lt_start, skip_i => skip, skip_next_i => skip_next,
        m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => open, m_arburst_o => open, m_arcache_o => open,
        m_arprot_o => open, m_arvalid_o => arvalid, m_arready_i => '1', m_rdata_i => rdata, m_rresp_i => "00",
        m_rlast_i => rlast, m_rvalid_i => rvalid, m_rready_o => open,
        clear_i => '0', entries_o => open, bursts_o => open, rerr_o => open, unsup_o => open);

    setup : entity work.sgpu_tri_setup_stream
      generic map (G_UNITS => C_UNITS, G_X_BITS => 13, G_WIDTH => G_W, G_HEIGHT => G_H, G_DEPTH => 256,
                   G_ZBUFFER => true, G_GOURAUD => true, G_WALK_MASK => true, G_PLANE_DIV => 5)
      port map (
        clk_i => clk, rst_i => rst, frame_i => frame,
        i_valid_i => fe_valid, i_entry_i => fe_entry, i_rd_o => fe_rd,
        o_valid_o => r_valid, o_entry_o => r_entry, o_rd_i => n_rd,
        busy_o => open, clear_i => '0', tri_o => open, drop_o => open, y0err_o => open);

    mem_p : process
      file f : text;
      variable l  : line;
      variable v  : std_logic_vector(31 downto 0);
      variable p, np : ints_ptr;
      variable n, u, y, un : natural := 0;
      variable u0 : unit_t;
      variable aq, lq, tq : lens_t;
      variable aw, ar, k, cyc : natural := 0;
      variable s1 : positive := G_SEED + 11;
      variable s2 : positive := 77;
      variable rr : real;
      function to_slv(i : integer) return std_logic_vector is
      begin
        return std_logic_vector(to_signed(i, 32));
      end function to_slv;
    begin
      p := new ints_t(0 to 2**20-1);
      file_open(f, G_RAW, read_mode);
      while not endfile(f) loop
        readline(f, l);
        hread(l, v);
        if n = p'length then
          np := new ints_t(0 to 2*n-1);
          np(0 to n-1) := p.all;
          deallocate(p);
          p := np;
        end if;
        p(n) := to_integer(signed(v));
        n := n + 1;
      end loop;
      file_close(f);
      -- the line table: the first unit of each line, as sgpu_list_sort writes it
      wait until rst = '0';
      wait until rising_edge(clk);
      y := 0;
      loop
        u0 := to_slv(p(4*u+3)) & to_slv(p(4*u+2)) & to_slv(p(4*u+1)) & to_slv(p(4*u));
        while y < G_H and (u0(31 downto 24) = C_OP_END or to_integer(unsigned(u0(12 downto 0))) >= y) loop
          lt_we    <= '1';
          lt_line  <= to_unsigned(y, 13);
          lt_start <= to_unsigned(u, 20);
          wait until rising_edge(clk);
          y := y + 1;
        end loop;
        exit when u0(31 downto 24) = C_OP_END;
        if G_PACK_FLAT and flat_tag(u0(31 downto 0), C_OP_PFLAT) then
          u := u + 2 + boolean'pos(u0(C_F_R) = '1');
        else
          u := u + unit_count(u0);
        end if;
      end loop;
      lt_we  <= '0';
      commit <= '1';
      wait until rising_edge(clk);
      commit <= '0';
      raw_ready <= true;
      loop
        wait until rising_edge(clk);
        cyc := cyc + 1;
        if arvalid = '1' then
          aq(aw mod 8) := (to_integer(unsigned(araddr)) - C_MEM) / 4;
          lq(aw mod 8) := to_integer(unsigned(arlen)) + 1;
          tq(aw mod 8) := cyc + G_LAT;
          assert aq(aw mod 8) + 2 * lq(aw mod 8) <= n + 1024 report "read after the list" severity failure;
          aw := aw + 1;
        end if;
        rvalid <= '0';
        rlast  <= '0';
        rr := 1.0;
        if G_STALL > 0 then
          uniform(s1, s2, rr);
          rr := rr * 100.0;
        else
          rr := 100.0;
        end if;
        if ar < aw and cyc >= tq(ar mod 8) and rr >= real(G_STALL) then
          rvalid <= '1';
          for w in 0 to 1 loop
            if aq(ar mod 8) + 2 * k + w < n then
              rdata(32*w+31 downto 32*w) <= to_slv(p(aq(ar mod 8) + 2 * k + w));
            else
              rdata(32*w+31 downto 32*w) <= (others => '0');
            end if;
          end loop;
          k := k + 1;
          if k = lq(ar mod 8) then
            rlast <= '1';
            k  := 0;
            ar := ar + 1;
          end if;
        end if;
      end loop;
    end process mem_p;

    -- clocks from skip_o to the first entry of the next line
    lat_p : process(clk, fin)
      alias jgo_s is << signal .tb_sgpu_line_walker_late.raw_g.fetch.jgo : std_logic >>;
      variable on_j, jumped : boolean := false;
      variable t, nj, ns, sj, ss, mj, ms : natural := 0;
    begin
      if rising_edge(clk) then
        if skip = '1' then
          if not on_j then
            jumped := false;
            t := 0;
          end if;
          on_j := true;
          t := t + 1;
        elsif on_j then
          on_j := false;
          if jumped then
            nj := nj + 1;
            sj := sj + t;
            mj := maximum(mj, t);
          else
            ns := ns + 1;
            ss := ss + t;
            ms := maximum(ms, t);
          end if;
        end if;
        if jgo_s = '1' then
          jumped := true;
        end if;
      end if;
      if fin'event and fin then
        report "skips with a jump " & integer'image(nj) & ", clocks " & integer'image(sj / maximum(nj, 1)) & " (max "
          & integer'image(mj) & "), without a jump " & integer'image(ns) & ", clocks "
          & integer'image(ss / maximum(ns, 1)) & " (max " & integer'image(ms) & ")";
        assert nj >= G_MIN_SKIPS report "not enough jumps" severity failure;
      end if;
    end process lat_p;
  else generate
    raw_ready <= true;
  end generate raw_g;

  -----------------------------------------------------------------------------
  -- line events
  -----------------------------------------------------------------------------
  ev_p : process
  begin
    wait until ready;
    wait for 20 * C_T;
    wait until rising_edge(clk);
    rst <= '0';
    if not raw_ready then
      wait until raw_ready;
    end if;
    for k in 0 to 99 loop
      wait until rising_edge(clk);
    end loop;
    for f in 0 to G_FRAMES-1 loop
      for y in 0 to G_V_TOTAL-1 loop
        if y < G_H then
          ev <= '1';
          ev_line <= to_unsigned(y, 13);
          ev_bank <= to_unsigned(y mod 4, 2);
        end if;
        wait until rising_edge(clk);
        ev <= '0';
        for k in 1 to G_LINE_CLKS-1 loop
          wait until rising_edge(clk);
        end loop;
      end loop;
    end loop;
    fin <= true;
    wait;
  end process ev_p;

  stat_p : process
    variable dones : natural := 0;
    variable a0, d0 : natural := 0;
    variable miss  : natural;
    variable f     : natural := 0;
  begin
    wait until rising_edge(clk) or fin;
    if w_done = '1' and not fin then
      dones := dones + 1;
    end if;
    if fin or (ev = '1' and ev_line = 0) then
      if dones > 0 then
        miss := G_H - dones;
        report "frame " & integer'image(f) & ": lines without done " & integer'image(miss) & ", aborts "
          & integer'image(to_integer(abort_cnt) - a0) & ", drops " & integer'image(to_integer(drop_cnt) - d0);
        assert miss >= G_MIN_MISS and miss <= G_MAX_MISS
          report "lines without done out of the range" severity failure;
        f := f + 1;
      end if;
      dones := 0;
      a0 := to_integer(abort_cnt);
      d0 := to_integer(drop_cnt);
      if fin then
        assert f = G_FRAMES report "frames" severity failure;
        wait;
      end if;
    end if;
  end process stat_p;

  -----------------------------------------------------------------------------
  -- reference model: it stores the start values and the spans of a walk, calculates the walk at its end and compares
  -----------------------------------------------------------------------------
  ref_p : process(clk)
    alias start_s is << signal .tb_sgpu_line_walker_late.dut.pf_clr : std_logic >>;
    alias line_s is << signal .tb_sgpu_line_walker_late.dut.line_r : unsigned(12 downto 0) >>;
    alias skip_s is << signal .tb_sgpu_line_walker_late.dut.skip_r : std_logic >>;
    alias left_s is << signal .tb_sgpu_line_walker_late.dut.deadline : natural range 0 to 3 >>;
    alias cnt_s is << signal .tb_sgpu_line_walker_late.dut.cnt_a : natural range 0 to G_MAX_ACTIVE >>;
    type ids_t is array (0 to G_MAX_ACTIVE-1) of natural;
    variable act, nxt : ids_t;
    variable na, nb, nx, ia, k, y, lim, last : natural := 0;
    variable late, full : boolean := false;
    variable st : objs_ptr;
    variable o  : obj_t;
    variable x0, x1 : integer;
    variable ns, got : natural := 0;                  -- spans of the model, spans seen
    variable gx0, gx1 : nats_ptr;
    type cols_t is array (natural range <>) of std_logic_vector(31 downto 0);
    type cols_ptr is access cols_t;
    variable gcol : cols_ptr;
    variable d0, drops, taken : natural := 0;
    variable skip0, walk, skipped, drop_seen, late_sk : boolean := false;
    variable chk_cnt : boolean := false;
    variable n_lim, n_walk, n_chk, n_spans, n_dskip, n_lskip, n_lost : natural := 0;
    variable shown : boolean := false;

    function f_ceil (v : signed(31 downto 0)) return integer is
    begin
      return to_integer(shift_right(resize(v, 33) + 65535, 16));
    end function f_ceil;
  begin
    if rising_edge(clk) and ready then
      if st = null then
        st := new objs_t(0 to list.count-1);
        gx0 := new nats_t(0 to list.count);
        gx1 := new nats_t(0 to list.count);
        gcol := new cols_t(0 to list.count);
      end if;
      if chk_cnt then
        assert cnt_s = nb report "line " & integer'image(y) & ": " & integer'image(cnt_s)
          & " objects in the array, expected " & integer'image(nb) severity failure;
        chk_cnt := false;
        n_chk := n_chk + 1;
      end if;
      -- spans to the fill unit
      if f_valid = '1' and f_ready = '1' and f_flush = '0' then
        assert walk report "a span without a walk" severity failure;
        assert not skip0 report "spans of a skipped line" severity failure;
        gx0(got)  := to_integer(f_x0);
        gx1(got)  := to_integer(f_x1);
        gcol(got) := f_color;
        got := got + 1;
      end if;
      -- new entries of the walk
      if walk and skip = '1' and not skipped then
        skipped := true;
        drop_seen := to_integer(drop_cnt) /= d0;
        late_sk := not drop_seen;
        assert G_LINE_SKIP report "skip without the option" severity failure;
        assert drop_seen or (G_LATE_SKIP and skip_s = '1' and y > 0)
          report "line " & integer'image(y) & ": skip without a cause" severity failure;
      end if;
      if n_rd = '1' and skip = '0' then
        assert walk report "entry without a walk" severity failure;
        taken := taken + 1;
      end if;
      if lend = '1' then
        assert walk report "end without a start" severity failure;
        for i in nx to nx + taken - 1 loop
          assert st(i).y0 <= y report "line " & integer'image(y) & ": an entry of a later line" severity failure;
        end loop;
        last := nx + taken;
        nb := 0;
        ns := 0;
        ia := 0;
        drops := 0;
        loop
          if ia < na and (nx = last or st(act(ia)).order <= st(nx).order) then
            k := act(ia);
            ia := ia + 1;
          elsif nx < last then
            k := nx;
            nx := nx + 1;
          else
            exit;
          end if;
          o := st(k);
          if o.sw and o.ym = y then
            if o.side = '1' then
              o.r := o.x3;
              o.dr := o.dx3;
            else
              o.l := o.x3;
              o.dl := o.dx3;
            end if;
          end if;
          if o.y1 > y then
            x0 := maximum(f_ceil(o.l), 0);
            x1 := minimum(f_ceil(o.r), G_W);
            if x1 > x0 then
              if ns < got then
                assert gx0(ns) = x0 and gx1(ns) = x1 and gcol(ns) = o.color
                  report "line " & integer'image(y) & " span " & integer'image(ns) & ": wrong span, " & integer'image(gx0(ns))
                  & " .. " & integer'image(gx1(ns)) & " " & to_hstring(gcol(ns)) & ", expected " & integer'image(x0)
                  & " .. " & integer'image(x1) & " " & to_hstring(o.color) severity failure;
              end if;
              ns := ns + 1;
            end if;
          end if;
          o.l := o.l + o.dl;
          o.r := o.r + o.dr;
          st(k) := o;
          if o.y1 > y + 1 then
            if nb < lim then
              nxt(nb) := k;
              nb := nb + 1;
            else
              drops := drops + 1;
            end if;
          end if;
        end loop;
        n_spans := n_spans + got;
        if skip0 then
          assert got = 0 report "spans of a skipped line" severity failure;
        elsif skip_s = '0' then
          assert got = ns report "line " & integer'image(y) & ": " & integer'image(got) & " spans, expected "
            & integer'image(ns) severity failure;
        else
          assert got <= ns report "too many spans" severity failure;
          late := true;                               -- a line abort in this walk
        end if;
        assert to_integer(drop_cnt) - d0 = drops report "line " & integer'image(y) & ": drops "
          & integer'image(to_integer(drop_cnt) - d0) & ", expected " & integer'image(drops) severity failure;
        full := full or drops > 0;
        if skipped then
          k := nx;
          while nx < st'length and st(nx).y0 <= y loop
            nx := nx + 1;
          end loop;
          if late_sk then
            n_lskip := n_lskip + 1;
            n_lost := n_lost + nx - k;
          else
            -- the array is full, and the entries that are left are after its last object
            assert drops > 0 and nb = lim report "skip, the array is not full" severity failure;
            for i in k to nx - 1 loop
              assert st(i).order >= st(nxt(nb-1)).order or st(i).y1 <= y + 1
                report "line " & integer'image(y) & ": the skip lost an object of the array" severity failure;
            end loop;
            n_dskip := n_dskip + 1;
          end if;
        else
          assert nx = st'length or st(nx).y0 > y report "line " & integer'image(y) & ": new entries are missing" severity failure;
        end if;
        walk := false;
        chk_cnt := true;
      end if;
      if start_s = '1' then
        assert not walk report "start in a walk" severity failure;
        walk  := true;
        skip0 := skip_s = '1';
        y     := to_integer(line_s);
        d0    := to_integer(drop_cnt);
        got   := 0;
        taken := 0;
        skipped := false;
        act   := nxt;
        na    := nb;
        if frame = '1' then
          na := 0;
          nx := 0;
          full := false;
          for i in st'range loop
            st(i) := list.get(i);
          end loop;
        end if;
        if skip0 then
          late := true;
        elsif left_s = 3 then
          late := false;
        end if;
        lim := G_MAX_ACTIVE;
        if G_LATE_LIMIT and G_LIMIT > 0 and G_LIMIT < G_MAX_ACTIVE and late and full then
          lim := G_LIMIT;
          n_lim := n_lim + 1;
        end if;
        n_walk := n_walk + 1;
      end if;
    end if;
    if fin and not shown then
      shown := true;
      report "walks " & integer'image(n_walk) & ", with the limit " & integer'image(n_lim) & ", array checks "
        & integer'image(n_chk) & ", spans " & integer'image(n_spans) & ", skips after a drop " & integer'image(n_dskip)
        & ", late skips " & integer'image(n_lskip) & " (" & integer'image(n_lost) & " objects)";
      assert n_lskip >= G_MIN_LATE_SKIPS report "not enough late skips" severity failure;
    end if;
  end process ref_p;

end architecture sim;
