-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_xf_vpass (vectors of sgpu_xf_hwvec -m vpass)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_xf_vpass.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The V-pass with the light unit: each line of G_VEC has the descriptor,
--   one vertex record and the expected OUT16 record (x, y, z, front color),
--   the back color, the reason and the counters of sgpu_xf.c. Random wait
--   clocks of the output (out_ready).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

library work;
use work.sgpu_xf_pkg.all;

entity tb_sgpu_xf_vpass is
  generic (
    G_VEC      : string   := "vpass.txt";
    G_COORD_W  : positive := 32;
    G_MULS     : positive := 3;
    G_LIGHTS   : positive := 8;
    G_LMULS    : positive := 3;
    G_TWO_SIDE : boolean  := true;
    G_SEED     : natural  := 1;
    G_OUT_DIR  : string   := ".";
    G_VALPHA   : boolean  := false;
    G_VPIPE    : boolean  := false;
    G_CLIPX    : boolean  := false;
    G_RATE_TEST : boolean := false
    );
end entity tb_sgpu_xf_vpass;

architecture sim of tb_sgpu_xf_vpass is
  signal clk    : std_logic := '0';
  signal obj    : xf_obj_t := f_xf_obj_init;
  signal in_v, in_r : std_logic := '0';
  signal rec    : std_logic_vector(255 downto 0) := (others => '0');
  signal l_start, l_en, l_done, l_busy : std_logic;
  signal l_n    : std_logic_vector(47 downto 0);
  signal l_cv   : std_logic_vector(31 downto 0);
  signal l_f, l_b : std_logic_vector(23 downto 0);
  signal o_v, o_r, o_bad, o_far : std_logic := '0';
  signal o_x, o_y, o_z : std_logic_vector(31 downto 0);
  signal o_cf, o_cb : std_logic_vector(23 downto 0);
  signal o_ovf_in : unsigned(1 downto 0);
  signal o_ovf_mat : unsigned(2 downto 0);
  signal o_why  : unsigned(1 downto 0);
  signal stop   : boolean := false;
  signal mw_we : std_logic_vector(0 to 3) := (others => '0');
  signal dl_we : std_logic_vector(0 to 2) := (others => '0');
  signal mw_row : unsigned(1 downto 0) := (others => '0');
  signal dl_k   : xf_u4_arr(0 to 2) := (others => (others => '0'));
  signal mw_d   : xf_w32_arr(0 to 3) := (others => (others => '0'));
  signal dl_d   : xf_w32_arr(0 to 2) := (others => (others => '0'));
begin

  clk <= not clk after 5 ns when not stop;

  light : entity work.sgpu_xf_light
    generic map (G_LIGHTS => G_LIGHTS, G_LMULS => G_LMULS, G_TWO_SIDE => G_TWO_SIDE, G_VALPHA => G_VALPHA)
    port map (clk_i => clk, rst_i => '0', obj_i => obj, dl_we_i => dl_we, dl_k_i => dl_k, dl_d_i => dl_d, start_i => l_start, en_i => l_en, n_i => l_n, cv_i => l_cv,
              busy_o => l_busy, done_o => l_done, front_o => l_f, back_o => l_b);

  dut : entity work.sgpu_xf_vpass
    generic map (G_COORD_W => G_COORD_W, G_MULS => G_MULS, G_VPIPE => G_VPIPE,
                 G_VALPHA => G_VALPHA, G_CLIPX => G_CLIPX)
    port map (
      clk_i => clk, rst_i => '0', obj_i => obj, mw_we_i => mw_we, mw_row_i => mw_row, mw_d_i => mw_d,
      in_valid_i => in_v, in_rec_i => rec, in_ready_o => in_r,
      l_start_o => l_start, l_en_o => l_en, l_n_o => l_n, l_cv_o => l_cv, l_done_i => l_done, l_front_i => l_f,
      l_back_i => l_b, out_valid_o => o_v, out_ready_i => o_r, out_x_o => o_x, out_y_o => o_y, out_z_o => o_z,
      out_cf_o => o_cf, out_cb_o => o_cb, out_bad_o => o_bad, st_ovf_in_o => o_ovf_in, st_ovf_mat_o => o_ovf_mat,
      st_why_o => o_why, st_far_o => o_far);

  stim : process
    file f       : text open read_mode is G_VEC;
    variable l   : line;
    variable c   : character;
    variable w   : std_logic_vector(31 downto 0);
    variable h4  : std_logic_vector(3 downto 0);
    variable e_x, e_y, e_z : std_logic_vector(31 downto 0);
    variable e_cf, e_cb : std_logic_vector(23 downto 0);
    variable e_why, e_oi, e_om, e_far : std_logic_vector(3 downto 0);
    variable o   : xf_obj_t;
    variable words : xf_w32_arr(0 to 63);
    variable nv, errors, clocks, cmax, nbad : natural := 0;
    variable s1, s2 : positive := 1;
    variable r   : real;
    type rate_cases_t is array (0 to 2) of boolean;
    variable measured : rate_cases_t := (others => false);
    variable rate_case, sent, received : natural;
  begin
    s1 := G_SEED + 1;
    wait until rising_edge(clk);
    while not endfile(f) loop
      readline(f, l);
      if l'length = 0 or l(l'left) /= 'V' then
        next;
      end if;
      read(l, c);
      o := f_xf_obj_init;
      for i in 0 to 63 loop
        hread(l, w);
        o := f_xf_word(o, i, w);
        words(i) := w;
      end loop;
      for i in 0 to 7 loop
        hread(l, w);
        rec(32*i+31 downto 32*i) <= w;
      end loop;
      read(l, c);
      read(l, c);
      hread(l, e_x); hread(l, e_y); hread(l, e_z); hread(l, e_cf); hread(l, e_cb);
      hread(l, e_why); hread(l, e_oi); hread(l, e_om); hread(l, e_far);
      obj  <= o;
      -- the matrix (words 4 .. 19) and the lights (words 32 .. 55) as sgpu_xf_seq writes them
      for i in 4 to 55 loop
        mw_we <= "0000";
        dl_we <= "000";
        if i <= 19 then
          mw_we(i mod 4) <= '1';
          mw_row <= to_unsigned((i-4) / 4, 2);
          mw_d(i mod 4) <= words(i);
        elsif i >= 32 then
          dl_we((i-32) mod 3) <= '1';
          dl_k((i-32) mod 3)  <= to_unsigned((i-32) / 3, 4);
          dl_d((i-32) mod 3)  <= words(i);
        end if;
        if i <= 19 or i >= 32 then
          wait until rising_edge(clk);
        end if;
      end loop;
      mw_we <= "0000";
      dl_we <= "000";
      wait until rising_edge(clk);
      if G_RATE_TEST then
        if e_why /= x"0" or (G_TWO_SIDE and o.flags(C_XF_TWO) = '1') then
          next;
        end if;
        if o.rtype /= "00" or o.flags(C_XF_LIGHT_V) = '0' then
          rate_case := 0;
        elsif (o.nl = 1 or o.nl = 3) and o.flags(C_XF_CMAT) = '0' then
          rate_case := 1 + boolean'pos(o.nl = 3);
        else
          next;
        end if;
        if measured(rate_case) then
          next;
        end if;
        o_r <= '1';
        in_v <= '1';
        sent := 0;
        received := 0;
        clocks := 0;
        while received < 64 loop
          wait until rising_edge(clk);
          clocks := clocks + 1;
          if in_v = '1' and in_r = '1' then
            sent := sent + 1;
            if sent = 64 then
              in_v <= '0';
            end if;
          end if;
          if o_v = '1' then
            assert o_x = e_x and o_y = e_y and o_z = e_z and o_cf = e_cf and o_cb = e_cb
              report "wrong vertex during V-pass rate test" severity failure;
            if received = 0 then
              clocks := 0;
            end if;
            received := received + 1;
          end if;
        end loop;
        o_r <= '0';
        assert sent = received severity failure;
        report "V-pass rate case " & integer'image(rate_case) & ": " & integer'image(clocks)
          & " clocks between first and last of 64 vertices";
        measured(rate_case) := true;
        if measured = rate_cases_t'(others => true) then
          exit;
        end if;
        next;
      end if;
      wait until rising_edge(clk);
      in_v <= '1';
      wait until rising_edge(clk) and in_r = '1';
      in_v   <= '0';
      clocks := 0;
      loop
        uniform(s1, s2, r);
        if r < 0.3 then
          o_r <= '0';
        else
          o_r <= '1';
        end if;
        wait until rising_edge(clk);
        clocks := clocks + 1;
        exit when o_v = '1' and o_r = '1';
      end loop;
      o_r <= '0';
      if clocks > cmax then
        cmax := clocks;
      end if;
      if o_x /= e_x or o_y /= e_y or o_z /= e_z or o_cf /= e_cf or o_cb /= e_cb
         or o_why /= unsigned(e_why(1 downto 0)) or o_ovf_in /= unsigned(e_oi(1 downto 0))
         or o_ovf_mat /= unsigned(e_om(2 downto 0)) or o_far /= e_far(0) then
        errors := errors + 1;
        if errors <= 10 then
          report "vpass vector " & integer'image(nv) & ": " & to_hstring(o_x) & " " & to_hstring(o_y) & " "
            & to_hstring(o_z) & " " & to_hstring(o_cf) & " " & to_hstring(o_cb) & " why " & to_hstring(o_why)
            & " oi " & to_hstring(o_ovf_in) & " om " & to_hstring(o_ovf_mat) & " far " & std_logic'image(o_far)
            & " expected " & to_hstring(e_x) & " " & to_hstring(e_y) & " " & to_hstring(e_z) & " "
            & to_hstring(e_cf) & " " & to_hstring(e_cb) & " why " & to_hstring(e_why) & " oi " & to_hstring(e_oi)
            & " om " & to_hstring(e_om) & " far " & to_hstring(e_far) severity error;
        end if;
      end if;
      if e_why /= x"0" then
        nbad := nbad + 1;
      end if;
      nv := nv + 1;
    end loop;
    assert (G_RATE_TEST and measured = rate_cases_t'(others => true)) or nv > 0
      report "tb_sgpu_xf_vpass: missing vectors" severity failure;
    assert errors = 0 report "tb_sgpu_xf_vpass: " & integer'image(errors) & " errors" severity failure;
    report "tb_sgpu_xf_vpass: PASS (" & integer'image(nv) & " records, " & integer'image(nbad)
      & " invalid, at most " & integer'image(cmax) & " clocks with the output waits)";
    stop <= true;
    wait;
  end process stim;

end architecture sim;
