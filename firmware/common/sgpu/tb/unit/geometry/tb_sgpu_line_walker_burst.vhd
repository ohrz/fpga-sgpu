-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_line_walker
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_line_walker_burst.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_line_walker with sgpu_fill_unit and the real sgpu_line_buffer. A
--   model of the list fetcher gives the entries of G_LIST (text, one 32-bit
--   word for each line, from sw/tools/sgpu_list_gen.py; 16-byte units, an
--   entry of 2 units for C_OP_TRAP). It starts the list
--   again at frame_o and has random gaps (n_valid = 0). The test bench
--   sends the line events of G_FRAMES frames. After each done, it reads the
--   bank through the fill port, compares each pixel with the overlay of the
--   reference renderer (G_REF, from sw/tools/sgpu_ref_render) and clears the
--   bank. From the second frame, each 7th line gets the event of the next
--   line after a few clocks (line abort): the walker must send done for the
--   late line (partial line) and then for the next line, which must be
--   correct.
--   G_BURST > 0 sends bursts of G_BURST line
--   events with short gaps, thus the walker drops line requests. The lines
--   after a burst must be correct. G_FOUR_LINES, G_RDY (busy time of the
--   done crossing), tail RAM and plane pool generics as sgpu_core. Make
--   targets: run-walker-burst*, run-walker-skip0*.
--   G_SKIP0 > 0: from the second frame, the events of the first 1 to G_SKIP0
--   lines are missing. The walker must start the list again at line 0 and
--   walk the missing lines without done; the lines after them must be correct.
--   options (G_HW_SETUP, G_ZBUFFER, G_GOURAUD, sgpu_core): the model of
--   the list fetcher reads format v3 (unit_count) and makes the slots of
--   sgpu_list_pkg (f_unit_slot). Without G_HW_SETUP, it drops TRI entries
--   and TRAP entries with the switch unit; it always drops TRI entries with
--   the Z or G flag (the rules of sgpu_list_fetch). With G_ZBUFFER, the
--   test bench has the Z lines (sgpu_zbuf). G_REF must come from
--   sgpu_ref_render -c with the caps of the options. With an option on, the
--   report has the words of the fill unit, the Z test fails and the clocks
--   in which the fill unit is not idle.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_pkg.f_clog2;
use work.sgpu_list_pkg.all;

entity tb_sgpu_line_walker_burst is
  generic (
    G_SEED    : integer := 7;
    G_OUT_DIR : string  := ".";
    G_LIST    : string  := "list.hex";
    G_REF     : string  := "ref.hex";
    G_W       : positive := 64;
    G_H       : positive := 24;
    G_FRAMES  : positive := 3;
    G_GAPS    : boolean := true;
    -- options
    G_HW_SETUP : boolean := false;
    G_ZBUFFER  : boolean := false;
    G_GOURAUD  : boolean := false;
    -- pixels for each fill word and line buffer length (sgpu_core G_FILL_W, G_MAX_WIDTH)
    G_FILL_W   : positive := 4;
    G_MAXW     : positive := 1280;
    G_MAX_ACTIVE : positive := 512;
    G_Z_FORWARD  : boolean := false;
    G_FOUR_LINES : boolean := false;
    G_PLANE_POOL : natural := 0;
    G_GOURAUD_POOL : natural := 0;
    G_BURST : natural := 0;
    G_SKIP0 : natural := 0;
    G_RDY : natural := 0;
    G_MON : boolean := false;
    G_DUMP : boolean := false;
    G_ZFUNC : boolean := false
    );
end entity tb_sgpu_line_walker_burst;

architecture sim of tb_sgpu_line_walker_burst is

  constant C_W     : natural := G_FILL_W;
  constant C_MAXW  : natural := G_MAXW;
  constant C_WORDS : natural := (G_W + C_W - 1) / C_W;
  constant C_WB    : natural := f_clog2((C_MAXW + C_W - 1) / C_W);   -- bits of a word address
  constant C_T     : time := 6.667 ns;
  constant C_MAXL  : natural := 262144;  -- words of the list (65536 units)
  constant C_UNITS : positive := f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
  constant C_BUS   : positive := C_UNIT_BITS * C_UNITS;
  constant C_PL    : boolean  := G_ZBUFFER or G_GOURAUD;
  constant C_OPT   : boolean  := C_PL or G_HW_SETUP;

  -- 32-bit words as integer - 2**31 (an ARGB word does not fit into natural)
  type words_t is array (natural range <>) of integer;
  type words_ptr is access words_t;

  impure function load(name : string; n : natural) return words_ptr is
    file f     : text;
    variable l : line;
    variable v : std_logic_vector(31 downto 0);
    variable p : words_ptr := new words_t(0 to n-1);
    variable i : natural := 0;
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

  signal clk    : std_logic := '0';
  signal pclk   : std_logic := '0';
  signal done   : boolean := false;
  signal rst    : std_logic := '1';

  signal ev       : std_logic := '0';
  signal ev_line  : unsigned(12 downto 0) := (others => '0');
  signal ev_bank  : std_logic := '0';
  signal w_done   : std_logic;
  signal w_dline  : unsigned(12 downto 0);
  signal w_dbank  : std_logic;
  signal frame    : std_logic;
  signal n_valid  : std_logic := '0';
  signal n_entry  : std_logic_vector(C_BUS-1 downto 0) := (others => '0');
  signal n_rd     : std_logic;
  signal f_valid, f_ready, f_bank, f_flush, f_idle : std_logic;
  signal f_x0, f_x1 : unsigned(12 downto 0);
  signal f_color    : std_logic_vector(31 downto 0);
  signal abort_cnt, spans_cnt, drop_cnt : unsigned(31 downto 0);
  signal max_clks, amax : unsigned(15 downto 0);
  -- options
  signal f_z, f_zw, f_g, f_lend : std_logic;
  signal f_p, f_dp  : std_logic_vector(127 downto 0);
  signal opaque_cnt, blend_cnt, zfail_cnt : unsigned(31 downto 0);
  signal zr_bank, zw_bank : std_logic;
  signal zr_word, zw_word : unsigned(C_WB-1 downto 0);
  signal zr_q, zw_d : std_logic_vector(C_W*16-1 downto 0);
  signal zw_en      : std_logic_vector(C_W-1 downto 0);
  signal busy_clks  : natural := 0;

  signal fu_en, fu_we, fu_bank : std_logic;
  signal fu_word : unsigned(C_WB-1 downto 0);
  signal fu_mask : std_logic_vector(C_W-1 downto 0);
  signal fu_data : std_logic_vector(C_W*32-1 downto 0);
  signal tb_own  : boolean := false;
  signal tb_en, tb_we : std_logic := '0';
  signal tb_bank : std_logic := '0';
  signal tb_word : unsigned(C_WB-1 downto 0) := (others => '0');
  signal lb_en, lb_we, lb_bank : std_logic;
  signal lb_word : unsigned(C_WB-1 downto 0);
  signal lb_mask : std_logic_vector(C_W-1 downto 0);
  signal lb_data, lb_q : std_logic_vector(C_W*32-1 downto 0);

  signal frames_seen : natural := 0;
  signal d_ready : std_logic := '1';
  signal zfunc : unsigned(2 downto 0);
  signal done_cnt : natural := 0;

begin

  clk  <= not clk after C_T / 2 when not done;
  pclk <= not pclk after 6.734 ns when not done;

  dut : entity work.sgpu_line_walker
    generic map (G_MAX_WIDTH => C_MAXW, G_X_BITS => 13, G_MAX_ACTIVE => G_MAX_ACTIVE,
                 G_SPAN_DEPTH => 16 + 16 * f_b2n(C_PL), G_FILL_W => C_W,
                 G_HW_SETUP => G_HW_SETUP, G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD,
                 G_PLANE_POOL => G_PLANE_POOL, G_GOURAUD_POOL => G_GOURAUD_POOL, G_FOUR_LINES => G_FOUR_LINES, G_ZFUNC => G_ZFUNC)
    port map (
      clk_i => clk, rst_i => rst, done_ready_i => d_ready, f_zfunc_o => zfunc,
      ev_i => ev, ev_line_i => ev_line, ev_bank_i => ev_bank, width_i => to_unsigned(G_W, 13),
      done_o => w_done, done_line_o => w_dline, done_bank_o => w_dbank,
      frame_o => frame, n_valid_i => n_valid, n_entry_i => n_entry, n_rd_o => n_rd,
      f_valid_o => f_valid, f_ready_i => f_ready, f_x0_o => f_x0, f_x1_o => f_x1,
      f_color_o => f_color, f_bank_o => f_bank, f_flush_o => f_flush, f_idle_i => f_idle,
      f_z_o => f_z, f_zw_o => f_zw, f_g_o => f_g, f_p_o => f_p, f_dp_o => f_dp, f_lend_o => f_lend,
      clear_i => '0', abort_o => abort_cnt, max_clks_o => max_clks, spans_o => spans_cnt,
      drop_o => drop_cnt, active_max_o => amax);

  fill : entity work.sgpu_fill_unit
    generic map (G_FILL_W => C_W, G_MAX_WIDTH => C_MAXW, G_X_BITS => 13,
                 G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD, G_Z_FORWARD => G_Z_FORWARD, G_ZFUNC => G_ZFUNC)
    port map (
      s_zfunc_i => zfunc,
      clk_i => clk, rst_i => rst, flush_i => f_flush, bank_i => f_bank,
      s_valid_i => f_valid, s_ready_o => f_ready, s_x0_i => f_x0, s_x1_i => f_x1,
      s_color_i => f_color, s_z_i => f_z, s_zw_i => f_zw, s_g_i => f_g, s_p_i => f_p,
      s_dp_i => f_dp, lend_i => f_lend, idle_o => f_idle, opaque_o => opaque_cnt,
      blend_o => blend_cnt, zfail_o => zfail_cnt, clear_i => '0',
      lb_en_o => fu_en, lb_we_o => fu_we, lb_bank_o => fu_bank, lb_word_o => fu_word,
      lb_mask_o => fu_mask, lb_data_o => fu_data, lb_q_i => lb_q,
      zr_bank_o => zr_bank, zr_word_o => zr_word, zr_q_i => zr_q, zw_en_o => zw_en,
      zw_bank_o => zw_bank, zw_word_o => zw_word, zw_d_o => zw_d);

  zbuf_g : if G_ZBUFFER generate
    zbuf : entity work.sgpu_zbuf
      generic map (G_FILL_W => C_W, G_MAX_WIDTH => C_MAXW)
      port map (clk_i => clk, r_bank_i => zr_bank, r_word_i => zr_word, r_q_o => zr_q,
                w_en_i => zw_en, w_bank_i => zw_bank, w_word_i => zw_word, w_d_i => zw_d);
  else generate
    zr_q <= (others => '1');
  end generate zbuf_g;

  -- clocks in which the fill unit is not idle
  busy_p : process(clk)
  begin
    if rising_edge(clk) then
      if f_idle = '0' then
        busy_clks <= busy_clks + 1;
      end if;
    end if;
  end process busy_p;

  lb_en   <= tb_en when tb_own else fu_en;
  lb_we   <= tb_we when tb_own else fu_we;
  lb_bank <= tb_bank when tb_own else fu_bank;
  lb_word <= tb_word when tb_own else fu_word;
  lb_mask <= (others => '1') when tb_own else fu_mask;
  lb_data <= (others => '0') when tb_own else fu_data;

  lb : entity work.sgpu_line_buffer
    generic map (G_PPC => 1, G_FILL_W => C_W, G_MAX_WIDTH => C_MAXW, G_X_BITS => 13)
    port map (
      f_clk_i => clk, f_en_i => lb_en, f_we_i => lb_we, f_bank_i => lb_bank, f_word_i => lb_word,
      f_mask_i => lb_mask, f_data_i => lb_data, f_q_o => lb_q,
      p_clk_i => pclk, p_en_i => '0', p_bank_i => '0', p_x_i => (others => '0'), p_q_o => open);

  mon_p : process(clk)
    alias st is << signal .tb_sgpu_line_walker_burst.dut.frame_r : std_logic >>;
    alias ln is << signal .tb_sgpu_line_walker_burst.dut.line_r : unsigned(12 downto 0) >>;
    alias sk is << signal .tb_sgpu_line_walker_burst.dut.skip_r : std_logic >>;
    alias lend is << signal .tb_sgpu_line_walker_burst.dut.lend_r : std_logic >>;
  begin
    if rising_edge(clk) then
      if G_MON and lend = '1' then
        report "MON " & integer'image(frames_seen) & " line " & integer'image(to_integer(ln)) & " skip " & std_logic'image(sk);
      end if;
    end if;
  end process mon_p;

  cross_p : process(clk)
    variable k : natural := 0;
    variable s1 : positive := 77; variable s2 : positive := 5; variable r : real;
  begin
    if rising_edge(clk) then
      if w_done = '1' then
        done_cnt <= done_cnt + 1;
        assert d_ready = '1' report "done while the crossing is busy" severity failure;
        if G_RDY > 0 then
          uniform(s1, s2, r);
          k := 2 + integer(r * real(G_RDY));
          d_ready <= '0';
        end if;
      elsif k > 0 then
        k := k - 1;
        if k = 0 then d_ready <= '1'; end if;
      end if;
    end if;
  end process cross_p;

  -----------------------------------------------------------------------------
  -- model of the list fetcher
  -----------------------------------------------------------------------------
  fetch : process
    variable list : words_ptr := load(G_LIST, C_MAXL);
    variable ptr  : natural := 0;
    variable gap  : natural := 0;
    variable s1, s2 : positive := 3;
    variable r    : real;
    variable e    : std_logic_vector(C_BUS-1 downto 0);
    variable u0   : unit_t;
    variable sl   : integer;

    impure function unit_at(u : natural) return unit_t is
    begin
      return to_word(list(u*4+3)) & to_word(list(u*4+2)) & to_word(list(u*4+1)) & to_word(list(u*4));
    end function unit_at;

    -- the rules of sgpu_list_fetch for the options that are off
    function dropped(u : unit_t) return boolean is
    begin
      if u(31 downto 24) = C_OP_TRAP then
        return u(C_F_S) = '1' and not G_HW_SETUP;
      elsif u(31 downto 24) = C_OP_TRI then
        return not G_HW_SETUP or u(C_F_Z) = '1' or u(C_F_G) = '1';
      end if;
      return false;
    end function dropped;

    procedure skip is
    begin
      while dropped(unit_at(ptr)) loop
        ptr := ptr + unit_count(unit_at(ptr));
      end loop;
    end procedure skip;
  begin
    s1 := G_SEED + 11;
    loop
      wait until rising_edge(clk);
      if frame = '1' then
        ptr := 0;
        skip;
        gap := 40;                 -- latency of the first read of the list
        frames_seen <= frames_seen + 1;
      elsif n_rd = '1' and n_valid = '1' then
        assert unsigned(to_word(list(ptr*4))(31 downto 24)) /= 0
          report "the walker removes the END entry" severity failure;
        ptr := ptr + unit_count(unit_at(ptr));
        skip;
      end if;
      if gap > 0 then
        gap := gap - 1;
      elsif G_GAPS then
        uniform(s1, s2, r);
        if r < 0.05 then
          gap := 1 + integer(r * 200.0);
        end if;
      end if;
      if gap > 0 then
        n_valid <= '0';
      else
        n_valid <= '1';
        -- the slots of the entry (format v3)
        u0 := unit_at(ptr);
        e  := (others => '0');
        e(C_UNIT_BITS-1 downto 0) := u0;
        for k in 1 to unit_count(u0) - 1 loop
          sl := f_unit_slot(u0, k, G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
          if sl >= 1 then
            e(sl*C_UNIT_BITS+C_UNIT_BITS-1 downto sl*C_UNIT_BITS) := unit_at(ptr + k);
          end if;
        end loop;
        n_entry <= e;
      end if;
    end loop;
  end process fetch;

  -----------------------------------------------------------------------------
  -- line events and check
  -----------------------------------------------------------------------------
  stim : process
    variable ref    : words_ptr := load(G_REF, G_W * G_H);
    variable bank   : std_logic := '0';
    variable t0     : time;
    variable cyc, worst, checked, aborted : natural := 0;
    variable abort_ln : boolean;
    variable bursts : natural := 0;
    variable n        : natural;

    procedure event(n : natural; b : std_logic) is
    begin
      ev_line <= to_unsigned(n, 13);
      ev_bank <= b;
      ev      <= '1';
      wait until rising_edge(clk);
      ev      <= '0';
    end procedure event;

    procedure wait_done(n : natural; b : std_logic) is
      variable k : natural := 0;
    begin
      loop
        wait until rising_edge(clk);
        exit when w_done = '1';
        k := k + 1;
        assert k < 200000 report "no done for line " & integer'image(n) severity failure;
      end loop;
      assert w_dline = n and w_dbank = b
        report "done for line " & integer'image(to_integer(w_dline)) & ", expected " & integer'image(n)
        severity failure;
    end procedure wait_done;

    -- compare (if chk) and clear bank b
    procedure read_clear(n : natural; b : std_logic; chk : boolean) is
      variable v, e : std_logic_vector(31 downto 0);
    begin
      wait until rising_edge(clk);
      while f_idle = '0' loop
        wait until rising_edge(clk);
      end loop;
      tb_own  <= true;
      tb_bank <= b;
      for w in 0 to C_WORDS loop
        if w < C_WORDS then
          tb_en   <= '1';
          tb_we   <= '0';
          tb_word <= to_unsigned(w, C_WB);
        else
          tb_en <= '0';
        end if;
        wait until rising_edge(clk);
        if w > 0 and chk then
          for l in 0 to C_W-1 loop
            if (w-1)*C_W + l < G_W then
              v := lb_q(l*32+31 downto l*32);
              e := to_word(ref(n * G_W + (w-1)*C_W + l));
              if G_DUMP then
                report "DUMP " & integer'image(frames_seen) & " " & integer'image(n) & " " & integer'image((w-1)*C_W + l) & " " & to_hstring(v) severity note;
              else
              assert v = e
                report "line " & integer'image(n) & " pixel " & integer'image((w-1)*C_W + l)
                       & ": " & to_hstring(v) & ", reference " & to_hstring(e)
                severity failure;
              end if;
            end if;
          end loop;
        end if;
      end loop;
      -- clear
      for w in 0 to C_WORDS-1 loop
        tb_en   <= '1';
        tb_we   <= '1';
        tb_word <= to_unsigned(w, C_WB);
        wait until rising_edge(clk);
      end loop;
      tb_en  <= '0';
      tb_we  <= '0';
      tb_own <= false;
      wait until rising_edge(clk);
    end procedure read_clear;

  begin
    wait for 10 * C_T;
    wait until rising_edge(clk);
    rst <= '0';
    wait for 10 * C_T;
    wait until rising_edge(clk);

    for f in 0 to G_FRAMES-1 loop
      n := 0;
      if G_SKIP0 > 0 and f > 0 then
        n := 1 + (f - 1) mod G_SKIP0;       -- no events for the lines before n
      end if;
      while n < G_H loop
        if G_BURST > 0 and f > 0 and n mod 7 = 5 and n + G_BURST <= G_H then
          -- burst of G_BURST events with short gaps; no content check, the lines after it must be correct
          for b in 0 to G_BURST-1 loop
            event(n + b, bank);
            bank := not bank;
            for k in 0 to (n + 3*b + f) mod 9 loop
              wait until rising_edge(clk);
            end loop;
          end loop;
          for k in 0 to 6000 loop
            wait until rising_edge(clk);
          end loop;
          read_clear(n, '0', false);
          read_clear(n, '1', false);
          n := n + G_BURST;
          bursts := bursts + 1;
          next;
        end if;
        abort_ln := f > 0 and n mod 7 = 3 and n + 1 < G_H;
        if G_SKIP0 > 0 and f > 0 and n = 1 + (f - 1) mod G_SKIP0 then
          -- the walker is busy with the missing lines: without G_FOUR_LINES, the event of line
          -- n + 1 would replace the pending event of line n (no done for line n)
          abort_ln := false;
        end if;
        t0 := now;
        event(n, bank);
        if abort_ln then
          -- the event of line n + 1 comes before done: line n is lost
          for k in 0 to 4 loop
            wait until rising_edge(clk);
          end loop;
          event(n + 1, not bank);
          wait_done(n, bank);              -- the partial line
          wait_done(n + 1, not bank);
          read_clear(n, bank, G_FOUR_LINES);
          read_clear(n + 1, not bank, true);
          if not G_FOUR_LINES then aborted := aborted + 1; end if;
          checked := checked + 1;
          n := n + 2;
        else
          wait_done(n, bank);
          cyc := (now - t0) / C_T;
          if cyc > worst then
            worst := cyc;
          end if;
          read_clear(n, bank, true);
          checked := checked + 1;
          n := n + 1;
          bank := not bank;
          next;
        end if;
        -- two banks were used: the bank does not change
      end loop;
    end loop;

    assert to_integer(abort_cnt) = aborted or G_BURST > 0
      report "abort counter " & integer'image(to_integer(abort_cnt)) severity failure;
    assert frames_seen = G_FRAMES report "frame_o count " & integer'image(frames_seen) severity failure;
    report "bursts " & integer'image(bursts) & ", abort counter " & integer'image(to_integer(abort_cnt)) & ", dones " & integer'image(done_cnt);
    report "tb_sgpu_line_walker_burst: PASS (G_FILL_W " & integer'image(C_W) & ", " & integer'image(checked) & " lines checked, "
           & integer'image(aborted) & " lines aborted, " & integer'image(to_integer(spans_cnt))
           & " spans, max " & integer'image(worst) & " clocks for each line, max active "
           & integer'image(to_integer(amax)) & ", dropped " & integer'image(to_integer(drop_cnt)) & ")";
    if C_OPT then
      report "M5: " & integer'image(to_integer(opaque_cnt)) & " opaque words, "
             & integer'image(to_integer(blend_cnt)) & " blended words, "
             & integer'image(to_integer(zfail_cnt)) & " Z test fails (pixels), fill unit not idle "
             & integer'image(busy_clks) & " clocks, average "
             & integer'image(busy_clks / (checked + aborted)) & " clocks for each line";
    end if;
    done <= true;
    wait;
  end process stim;

end architecture sim;
