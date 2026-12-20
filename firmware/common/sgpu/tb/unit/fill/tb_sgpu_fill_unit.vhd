-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_fill_unit
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_fill_unit.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_fill_unit with the real sgpu_line_buffer. The test bench sends
--   random spans into the two banks: opaque, translucent, alpha 0, partial
--   words, and spans that touch the last word of the span before (the
--   pipeline hazard). After each group, it reads all words of the bank
--   through the fill port and compares them with a model (tb_blend, without
--   f_div255). It also measures the rate of a full opaque line (1 word in
--   each clock) and of a full translucent line (1 word in two clocks).
--   G_FILL_W (pixels for each word) and G_WIDTH (line width) select the
--   configuration.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

use work.sgpu_pkg.f_clog2;
use work.sgpu_tb_pkg.all;

entity tb_sgpu_fill_unit is
  generic (
    G_SEED    : integer  := 7;
    G_OUT_DIR : string   := ".";
    G_FILL_W  : positive := 4;        -- pixels for each fill word
    G_WIDTH   : positive := 1280;     -- line width, a multiple of G_FILL_W
    G_BLEND_FULL : boolean := false;
    G_SPLIT_COLOR : boolean := false;
    G_TEST_Z : boolean := false;
    G_Z_FORWARD_2 : boolean := false;
    G_COLOR_HOLD : boolean := false;
    G_PARITY_PORTS : boolean := false;  -- line buffer driven by the parity ports (needs G_COLOR_HOLD)
    G_COLOR_MASK : boolean := false
    );
end entity tb_sgpu_fill_unit;

architecture sim of tb_sgpu_fill_unit is

  constant C_W     : natural := G_FILL_W;
  constant C_WIDTH : natural := G_WIDTH;
  constant C_WORDS : natural := C_WIDTH / C_W;
  constant C_WB    : natural := f_clog2(C_WORDS);   -- bits of a word address
  constant C_T     : time := 6.667 ns;

  signal clk    : std_logic := '0';
  signal pclk   : std_logic := '0';
  signal done   : boolean := false;
  signal rst    : std_logic := '1';
  signal flush  : std_logic := '0';
  signal bank   : std_logic := '0';
  signal s_valid : std_logic := '0';
  signal s_ready : std_logic;
  signal s_x0, s_x1 : unsigned(12 downto 0) := (others => '0');
  signal s_color : std_logic_vector(31 downto 0) := (others => '0');
  signal s_full  : std_logic := '0';
  signal s_sf, s_df : unsigned(3 downto 0) := (others => '0');
  signal s_z, s_zw : std_logic := '0';
  signal s_zfunc : unsigned(2 downto 0) := (others => '0');
  signal preserve : std_logic_vector(3 downto 0) := "0000";
  signal s_p : std_logic_vector(127 downto 0) := (others => '0');
  signal zr_bank, zw_bank : std_logic;
  signal zr_word, zw_word : unsigned(C_WB-1 downto 0);
  signal zr_q, zw_d : std_logic_vector(C_W*16-1 downto 0);
  signal zw_en : std_logic_vector(C_W-1 downto 0);
  signal idle    : std_logic;
  signal opaque_cnt, blend_cnt : unsigned(31 downto 0);

  signal fu_en, fu_we, fu_bank : std_logic;
  signal fu_word : unsigned(C_WB-1 downto 0);
  signal fu_mask : std_logic_vector(C_W-1 downto 0);
  signal fu_data : std_logic_vector(C_W*32-1 downto 0);
  signal fu_read, fu_read_bank : std_logic;
  signal fu_read_word : unsigned(C_WB-1 downto 0);
  -- port of the test bench (read back)
  signal tb_own  : boolean := false;
  signal tb_en   : std_logic := '0';
  signal tb_bank : std_logic := '0';
  signal tb_word : unsigned(C_WB-1 downto 0) := (others => '0');
  signal lb_en, lb_we, lb_bank : std_logic;
  signal lb_word : unsigned(C_WB-1 downto 0);
  signal lb_mask : std_logic_vector(C_W-1 downto 0);
  signal lb_data, lb_q : std_logic_vector(C_W*32-1 downto 0);
  -- G_PARITY_PORTS
  signal fp_en, pp_en : std_logic_vector(2*C_W-1 downto 0);
  signal fp_we, fp_bank, fp_hi, pp_we, pp_bank : std_logic_vector(1 downto 0);
  signal fp_word, pp_word : unsigned(2*C_WB-1 downto 0);
  signal fp_data : std_logic_vector(2*C_W*32-1 downto 0);
  signal fp_rpar, pp_rpar : std_logic;

  subtype px_t is unsigned(31 downto 0);
  type line_t is array (0 to C_WIDTH-1) of px_t;
  type banks_t is array (0 to 1) of line_t;

  function over(src, dst : px_t) return px_t is
    variable a, s, d : natural;
    variable r : px_t;
  begin
    a := to_integer(src(31 downto 24));
    for k in 0 to 3 loop
      s := to_integer(src(8*k+7 downto 8*k));
      d := to_integer(dst(8*k+7 downto 8*k));
      r(8*k+7 downto 8*k) := to_unsigned(minimum(255, tb_blend(s, d, a)), 8);
    end loop;
    return r;
  end function over;

  function argb(a, r, g, b : natural) return px_t is
  begin
    return to_unsigned(a, 8) & to_unsigned(r, 8) & to_unsigned(g, 8) & to_unsigned(b, 8);
  end function argb;

begin

  clk  <= not clk after C_T / 2 when not done;
  pclk <= not pclk after 6.734 ns when not done;

  dut : entity work.sgpu_fill_unit
    generic map (G_FILL_W => C_W, G_MAX_WIDTH => C_WIDTH, G_X_BITS => 13,
                  G_BLEND_FULL => G_BLEND_FULL, G_SPLIT_COLOR => G_SPLIT_COLOR,
                  G_ZBUFFER => G_TEST_Z, G_ZFUNC => G_TEST_Z, G_Z_FORWARD => G_TEST_Z,
                  G_Z_FORWARD_2 => G_Z_FORWARD_2, G_COLOR_HOLD => G_COLOR_HOLD, G_COLOR_MASK => G_COLOR_MASK)
    port map (
      clk_i => clk, rst_i => rst, flush_i => flush, bank_i => bank,
      s_valid_i => s_valid, s_ready_o => s_ready, s_x0_i => s_x0, s_x1_i => s_x1,
      s_color_i => s_color, idle_o => idle, opaque_o => opaque_cnt, blend_o => blend_cnt,
      clear_i => '0',
      lb_en_o => fu_en, lb_we_o => fu_we, lb_bank_o => fu_bank, lb_word_o => fu_word,
      lb_mask_o => fu_mask, lb_data_o => fu_data, lb_q_i => lb_q,
      s_blend_full_i => s_full, s_src_factor_i => s_sf, s_dst_factor_i => s_df,
      s_z_i => s_z, s_zw_i => s_zw, s_zfunc_i => s_zfunc, s_p_i => s_p,
      s_preserve_i => preserve,
      zr_bank_o => zr_bank, zr_word_o => zr_word, zr_q_i => zr_q,
      zw_bank_o => zw_bank, zw_word_o => zw_word, zw_d_o => zw_d, zw_en_o => zw_en,
      lb_read_o => fu_read, lb_read_bank_o => fu_read_bank, lb_read_word_o => fu_read_word,
      pp_en_o => fp_en, pp_we_o => fp_we, pp_bank_o => fp_bank, pp_hi_o => fp_hi,
      pp_word_o => fp_word, pp_data_o => fp_data, pp_rpar_o => fp_rpar);

  assert not G_PARITY_PORTS or G_COLOR_HOLD report "G_PARITY_PORTS needs G_COLOR_HOLD" severity failure;
  -- the read back of the test bench through the parity ports: all lanes of the bank of the word
  pp_tb_g : for k in 0 to 1 generate
    pp_en(k*C_W+C_W-1 downto k*C_W) <= (others => tb_en) when tb_own and tb_word(0) = std_logic'val(k+2)
                                       else (others => '0') when tb_own else fp_en(k*C_W+C_W-1 downto k*C_W);
    pp_we(k)   <= '0' when tb_own else fp_we(k);
    pp_bank(k) <= tb_bank when tb_own else fp_bank(k);
    pp_word(k*C_WB+C_WB-1 downto k*C_WB) <= tb_word when tb_own else fp_word(k*C_WB+C_WB-1 downto k*C_WB);
  end generate pp_tb_g;
  pp_rpar <= tb_word(0) when tb_own else fp_rpar;

  z_g : if G_TEST_Z generate
    ram : entity work.sgpu_zbuf
      generic map (G_FILL_W => C_W, G_MAX_WIDTH => C_WIDTH)
      port map (clk_i => clk, r_bank_i => zr_bank, r_word_i => zr_word, r_q_o => zr_q,
                w_bank_i => zw_bank, w_word_i => zw_word, w_d_i => zw_d, w_en_i => zw_en);
  end generate z_g;

  lb_en   <= tb_en when tb_own else fu_en;
  lb_we   <= '0' when tb_own else fu_we;
  lb_bank <= tb_bank when tb_own else fu_bank;
  lb_word <= tb_word when tb_own else fu_word;
  lb_mask <= (others => '1') when tb_own else fu_mask;
  lb_data <= fu_data;

  lb : entity work.sgpu_line_buffer
    generic map (G_PPC => 1, G_FILL_W => C_W, G_MAX_WIDTH => C_WIDTH, G_X_BITS => 13,
                 G_SPLIT_COLOR => G_SPLIT_COLOR, G_PARITY_PORTS => G_PARITY_PORTS)
    port map (
      f_clk_i => clk, f_en_i => lb_en, f_we_i => lb_we, f_bank_i => lb_bank, f_word_i => lb_word,
      f_mask_i => lb_mask, f_data_i => lb_data, f_q_o => lb_q,
      p_clk_i => pclk, p_en_i => '0', p_bank_i => '0', p_x_i => (others => '0'), p_q_o => open,
      f_read_i => fu_read, f_read_bank_i => fu_read_bank, f_read_word_i => fu_read_word,
      pp_en_i => pp_en, pp_we_i => pp_we, pp_bank_i => pp_bank, pp_word_i => pp_word,
      pp_data_i => fp_data, pp_rpar_i => pp_rpar);

  stim : process
    variable s1, s2 : positive := 1;
    variable model  : banks_t := (others => (others => (others => '0')));
    variable spans  : natural := 0;
    variable words  : natural := 0;
    variable t0     : time;
    variable cyc    : natural;

    impure function rnd(n : positive) return natural is
      variable r : real;
    begin
      uniform(s1, s2, r);
      return integer(trunc(r * real(n))) mod n;
    end function rnd;

    procedure issue_span is
    begin
      s_valid <= '1';
      loop
        wait until rising_edge(clk);
        exit when s_ready = '1';
      end loop;
      s_valid <= '0';
    end procedure issue_span;

    procedure send_depth(x1, depth, fn : natural; c : px_t; write_depth : boolean := true) is
    begin
      s_x0 <= (others => '0');
      s_x1 <= to_unsigned(x1, s_x1'length);
      s_color <= std_logic_vector(c);
      s_z <= '1';
      s_zw <= '1' when write_depth else '0';
      s_zfunc <= to_unsigned(fn, s_zfunc'length);
      s_p(31 downto 16) <= std_logic_vector(to_unsigned(depth, 16));
      issue_span;
    end procedure send_depth;

    procedure send(x0, x1 : natural; c : px_t; dst_alpha : boolean := false; keep : natural := 0) is
      variable b, sa, da, cs, cd : natural;
      variable result : px_t;
    begin
      preserve <= std_logic_vector(to_unsigned(keep, 4));
      s_x0    <= to_unsigned(x0, 13);
      s_x1    <= to_unsigned(x1, 13);
      s_color <= std_logic_vector(c);
      s_full <= '1' when dst_alpha else '0';
      s_sf <= to_unsigned(6, s_sf'length); -- DST_ALPHA
      s_df <= to_unsigned(5, s_df'length); -- ONE_MINUS_SRC_ALPHA
      issue_span;
      b := to_integer(unsigned'('0' & bank));
      for x in x0 to x1 - 1 loop
        if dst_alpha then
          sa := to_integer(c(31 downto 24));
          da := to_integer(model(b)(x)(31 downto 24));
          for k in 0 to 3 loop
            cs := to_integer(c(8*k+7 downto 8*k));
            cd := to_integer(model(b)(x)(8*k+7 downto 8*k));
            model(b)(x)(8*k+7 downto 8*k) :=
              to_unsigned(minimum(255, (cs*da + cd*(255-sa) + 127)/255), 8);
          end loop;
        else
          result := over(c, model(b)(x));
          for k in 0 to 3 loop
            if (keep / 2**k) mod 2 = 0 then
              model(b)(x)(8*k+7 downto 8*k) := result(8*k+7 downto 8*k);
            end if;
          end loop;
        end if;
      end loop;
      spans := spans + 1;
    end procedure send;

    procedure wait_idle is
    begin
      wait until rising_edge(clk);
      while idle = '0' loop
        wait until rising_edge(clk);
      end loop;
    end procedure wait_idle;

    procedure check_bank(b : natural; what : string) is
      variable v : px_t;
    begin
      wait_idle;
      tb_own  <= true;
      tb_bank <= '1' when b = 1 else '0';
      for w in 0 to C_WORDS loop
        if w < C_WORDS then
          tb_en   <= '1';
          tb_word <= to_unsigned(w, C_WB);
        else
          tb_en <= '0';
        end if;
        wait until rising_edge(clk);
        if w > 0 then
          for l in 0 to C_W-1 loop
            v := unsigned(lb_q(l*32+31 downto l*32));
            assert v = model(b)((w-1)*C_W + l)
              report what & ": bank " & integer'image(b) & " pixel " & integer'image((w-1)*C_W + l)
                     & " is " & to_hstring(lb_q(l*32+31 downto l*32)) & ", model "
                     & to_hstring(model(b)((w-1)*C_W + l))
              severity failure;
          end loop;
          words := words + 1;
        end if;
      end loop;
      tb_en  <= '0';
      tb_own <= false;
      wait until rising_edge(clk);
    end procedure check_bank;

    variable x0, len, a : natural;
    variable c : px_t;
  begin
    s1 := G_SEED + 1;
    wait for 10 * C_T;
    wait until rising_edge(clk);
    rst <= '0';

    -- random groups, both banks
    for g in 0 to 59 loop
      bank <= '1' when g mod 2 = 1 else '0';
      wait until rising_edge(clk);
      for i in 0 to 40 loop
        if i > 0 and rnd(3) = 0 then
          -- touch the last word of the span before
          x0 := (to_integer(s_x1) - 1) - ((to_integer(s_x1) - 1) mod C_W) + rnd(C_W);
        else
          x0 := rnd(C_WIDTH);
        end if;
        case rnd(4) is
          when 0      => len := 1 + rnd(3);
          when 1      => len := 1 + rnd(12);
          when 2      => len := 1 + rnd(200);
          when others => len := 1 + rnd(C_WIDTH);
        end case;
        if x0 + len > C_WIDTH then
          len := C_WIDTH - x0;
        end if;
        case rnd(5) is
          when 0      => a := 255;
          when 1      => a := 0;
          when 2      => a := 128;
          when others => a := 1 + rnd(254);
        end case;
        -- premultiplied: each component <= a
        c := argb(a, rnd(a + 1), rnd(a + 1), rnd(a + 1));
        if rnd(16) = 0 then
          c := argb(a, 255, rnd(256), rnd(256));  -- not premultiplied: saturation
        end if;
        send(x0, x0 + len, c);
      end loop;
      if g mod 2 = 1 then
        check_bank(0, "group " & integer'image(g));
        check_bank(1, "group " & integer'image(g));
      end if;
    end loop;
    report "tb_sgpu_fill_unit: random spans PASS (" & integer'image(spans) & " spans, "
           & integer'image(words) & " words compared)";

    -- rate: full opaque line, then full translucent line
    bank <= '0';
    wait_idle;
    t0 := now;
    send(0, C_WIDTH, x"FF102030");
    wait_idle;
    cyc := (now - t0) / C_T;
    report "opaque line: " & integer'image(cyc) & " clocks for " & integer'image(C_WORDS) & " words";
    assert cyc <= C_WORDS + 8 report "opaque rate is too low" severity failure;
    t0 := now;
    send(0, C_WIDTH, x"80102030");
    wait_idle;
    cyc := (now - t0) / C_T;
    report "translucent line: " & integer'image(cyc) & " clocks for " & integer'image(C_WORDS) & " words";
    assert cyc <= (2-boolean'pos(G_SPLIT_COLOR)) * C_WORDS + 8
      report "translucent rate is too low" severity failure;
    check_bank(0, "rate");

    -- short translucent spans (1 to 3 words) at random positions: the read
    -- of a new span and the write of stage 5 often have the same parity
    -- (G_SPLIT_COLOR: one clock of wait; G_COLOR_HOLD: the hold register)
    bank <= '1';
    wait_idle;
    t0 := now;
    len := 0;
    for i in 0 to 299 loop
      x0 := rnd(C_WORDS - 3) * C_W + rnd(C_W);
      a := 1 + rnd(254);
      c := argb(a, rnd(a + 1), rnd(a + 1), rnd(a + 1));
      send(x0, x0 + 1 + rnd(2 * C_W), c);
      len := len + to_integer(s_x1 - 1) / C_W - to_integer(s_x0) / C_W + 1;
    end loop;
    wait_idle;
    cyc := (now - t0) / C_T;
    report "short translucent spans: " & integer'image(cyc) & " clocks for " & integer'image(len) & " words";
    check_bank(1, "short translucent spans");

    -- line abort (flush_i) while translucent words (and a held write) are in
    -- the pipeline: no write of the flushed words may occur after the flush,
    -- thus an opaque line after it must remain as written
    for k in 0 to 15 loop
      for i in 0 to 7 loop
        x0 := rnd(C_WORDS - 3) * C_W + rnd(C_W);
        send(x0, x0 + 1 + rnd(2 * C_W), argb(128, 10, 20, 30));
      end loop;
      for i in 1 to k mod 8 loop
        wait until rising_edge(clk);
      end loop;
      flush <= '1';
      wait until rising_edge(clk);
      flush <= '0';
      wait until rising_edge(clk);
      assert idle = '1' report "not idle after the flush" severity failure;
      send(0, C_WIDTH, argb(255, k, 2 * k, 3 * k));
      check_bank(1, "flush " & integer'image(k));
    end loop;
    bank <= '0';
    wait until rising_edge(clk);

    if G_TEST_Z and C_W > 1 then
      if G_COLOR_MASK then
        for m in 0 to 15 loop
          send(0, 3*C_W, x"80402010");
          send(1, 2*C_W+1, x"FF214365", keep => m);
          send(1, C_W+1, x"70201008", keep => 15-m);
          check_bank(0, "masked opaque and blend " & integer'image(m));
        end loop;
        preserve <= "1111";
        send_depth(C_W, 7500, 6, x"FFFFFFFF");
        check_bank(0, "all channels protected");
        preserve <= "0000";
        send_depth(C_W, 7500, 2, x"FF010203");
        model(0)(0 to C_W-1) := (others => x"FF010203");
        check_bank(0, "masked Z write");
      end if;
      send_depth(C_W,   5000, 0, x"FFFF0000");         -- LESS across the word
      send_depth(C_W/2, 6000, 6, x"FF00FF00");         -- ALWAYS, lower lanes only
      send_depth(C_W,   5000, 2, x"FF0000FF");         -- EQUAL, upper lanes only
      send_depth(C_W,   6000, 4, x"FFFFFF00", false);  -- GEQUAL with no Z write
      send_depth(C_W,   6000, 2, x"FFFF00FF");         -- EQUAL, lower lanes only
      for l in 0 to C_W-1 loop
        model(0)(l) := x"FFFF00FF" when l < C_W/2 else x"FFFFFF00";
      end loop;
      check_bank(0, "forwarded depth with mixed write masks");

      -- sgpuGL depth clear: a transparent ALWAYS span replaces only Z.
      -- The next GREATER must observe the clear only in the covered lanes.
      send_depth(C_W/2, 1, 6, x"00000000");
      check_bank(0, "depth clear preserves color");
      send_depth(C_W, 3000, 3, x"FF00FFFF");
      model(0)(0 to C_W/2-1) := (others => x"FF00FFFF");
      check_bank(0, "GREATER after scissored depth clear");

      t0 := now;
      for i in 0 to 63 loop
        send_depth(C_W, 7000+i, 6, x"FF010203");
      end loop;
      wait_idle;
      cyc := (now - t0) / C_T;
      report "same-word Z: " & integer'image(cyc) & " clocks for 64 words";
      assert not G_Z_FORWARD_2 or cyc <= 2 * 64 + 8
        report "same-word Z forwarding did not reach two clocks per word" severity failure;
      model(0)(0 to C_W-1) := (others => x"FF010203");
      check_bank(0, "same-word depth rate");
      s_z <= '0';
    end if;

    if G_BLEND_FULL then
      t0 := now;
      send(0, C_WIDTH, x"8050AA32", true);
      wait_idle;
      cyc := (now - t0) / C_T;
      report "explicit blend line: " & integer'image(cyc) & " clocks for " & integer'image(C_WORDS) & " words";
      assert cyc <= 2 * C_WORDS + 8 report "explicit blend rate is too low" severity failure;
      send(1, C_WIDTH, x"FF25C010", true);
      send(0, C_WIDTH-1, x"450B1825");
      send(1, C_WIDTH, x"0000FFFF", true);
      check_bank(0, "explicit blend factors");
    end if;

    report "tb_sgpu_fill_unit: PASS (G_FILL_W " & integer'image(C_W) & ", width " & integer'image(C_WIDTH) & ")";
    done <= true;
    wait;
  end process stim;

end architecture sim;
