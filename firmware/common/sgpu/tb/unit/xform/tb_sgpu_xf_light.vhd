-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_xf_light (vectors of sgpu_xf_hwvec -m light)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_xf_light.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Each line of G_VEC: the descriptor, en, the normal, the color and the
--   expected premultiplied front and back colors of sgpu_xf.c. The test
--   bench compares bit by bit and stops with a failure on an error.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;

library work;
use work.sgpu_xf_pkg.all;

entity tb_sgpu_xf_light is
  generic (
    G_VEC      : string   := "light.txt";
    G_LIGHTS   : positive := 8;
    G_LMULS    : positive := 3;
    G_TWO_SIDE : boolean  := true;
    G_SEED     : natural  := 1;
    G_OUT_DIR  : string   := ".";
    G_VALPHA   : boolean  := false;
    G_LIGHT_SPEC : boolean := false;   -- vectors with the EXT block (hwvec -E 1)
    G_LIGHT_FULL : boolean := false;   -- and with the EXT2 block and the position (hwvec -E 1 -F 1)
    G_LPIPE    : boolean  := false;    -- one vector at a time in both cases
    G_LFAST    : boolean  := false
    );
end entity tb_sgpu_xf_light;

architecture sim of tb_sgpu_xf_light is
  signal clk   : std_logic := '0';
  signal obj   : xf_obj_t := f_xf_obj_init;
  signal start, en, busy, done : std_logic := '0';
  signal n     : std_logic_vector(47 downto 0) := (others => '0');
  signal cv    : std_logic_vector(31 downto 0) := (others => '0');
  signal front, back : std_logic_vector(23 downto 0);
  signal stop  : boolean := false;
  signal dl_we   : std_logic_vector(0 to 2) := (others => '0');
  signal dl_k    : xf_u4_arr(0 to 2) := (others => (others => '0'));
  signal dl_d    : xf_w32_arr(0 to 2) := (others => (others => '0'));
  signal ext2_we : std_logic := '0';
  signal ext2_k, ext2_w : unsigned(2 downto 0) := (others => '0');
  signal ext2_d  : std_logic_vector(63 downto 0) := (others => '0');
  signal p       : std_logic_vector(95 downto 0) := (others => '0');
begin

  clk <= not clk after 5 ns when not stop;

  dut : entity work.sgpu_xf_light
    generic map (G_LIGHTS => G_LIGHTS, G_LMULS => G_LMULS, G_TWO_SIDE => G_TWO_SIDE, G_VALPHA => G_VALPHA,
                 G_LIGHT_SPEC => G_LIGHT_SPEC, G_LIGHT_FULL => G_LIGHT_FULL, G_LPIPE => G_LPIPE, G_LFAST => G_LFAST)
    port map (clk_i => clk, rst_i => '0', obj_i => obj, start_i => start, en_i => en, n_i => n, cv_i => cv,
              dl_we_i => dl_we, dl_k_i => dl_k, dl_d_i => dl_d,
              p_i => p,
              ext2_we_i => ext2_we, ext2_k_i => ext2_k, ext2_w_i => ext2_w, ext2_d_i => ext2_d,
              busy_o => busy, done_o => done, front_o => front, back_o => back);

  stim : process
    file f      : text open read_mode is G_VEC;
    variable l  : line;
    variable c  : character;
    variable w  : std_logic_vector(31 downto 0);
    variable h4 : std_logic_vector(3 downto 0);
    variable h16 : std_logic_vector(15 downto 0);
    variable h24 : std_logic_vector(23 downto 0);
    variable ef, eb : std_logic_vector(23 downto 0);
    variable o  : xf_obj_t;
    variable nv, errors, clocks, cmax : natural := 0;
  begin
    wait until rising_edge(clk);
    while not endfile(f) loop
      readline(f, l);
      if l'length = 0 or l(l'left) /= 'L' then
        next;
      end if;
      read(l, c);
      o := f_xf_obj_init;
      for i in 0 to 63 loop
        hread(l, w);
        o := f_xf_word(o, i, w);
        if i >= 32 and i <= 55 then
          dl_we((i-32) mod 3) <= '1';
          dl_k((i-32) mod 3)  <= to_unsigned((i-32) / 3, 4);
          dl_d((i-32) mod 3)  <= w;
          wait until rising_edge(clk);
          dl_we <= (others => '0');
        end if;
      end loop;
      if G_LIGHT_SPEC then
        for i in 0 to 63 loop
          hread(l, w);
          o := f_xf_spec_word(o, i, w);
          if i >= 8 and i <= 31 then
            dl_we((i-8) mod 3) <= '1';
            dl_k((i-8) mod 3)  <= to_unsigned(8 + (i-8) / 3, 4);
            dl_d((i-8) mod 3)  <= w;
            wait until rising_edge(clk);
            dl_we <= (others => '0');
          end if;
        end loop;
      end if;
      if G_LIGHT_FULL then
        for k in 0 to 7 loop
          for b in 0 to 7 loop
            hread(l, w);
            ext2_d(31 downto 0) <= w;
            hread(l, w);
            ext2_d(63 downto 32) <= w;
            ext2_we <= '1';
            ext2_k  <= to_unsigned(k, 3);
            ext2_w  <= to_unsigned(b, 3);
            if b = 4 then
              o.full_mask(k) := w(0);
              o.spot_mask(k) := w(1);
            end if;
            wait until rising_edge(clk);
            ext2_we <= '0';
          end loop;
        end loop;
        for i in 0 to 2 loop
          hread(l, w);
          p(32*i+31 downto 32*i) <= w;
        end loop;
      end if;
      hread(l, h4);
      en <= h4(0);
      for i in 0 to 2 loop
        hread(l, h16);
        n(16*i+15 downto 16*i) <= h16;
      end loop;
      hread(l, w);
      cv <= w;
      read(l, c);
      read(l, c);   -- " ="
      hread(l, ef);
      hread(l, eb);
      obj   <= o;
      start <= '1';
      wait until rising_edge(clk);
      start  <= '0';
      clocks := 0;
      while done = '0' loop
        wait until rising_edge(clk);
        clocks := clocks + 1;
      end loop;
      if clocks > cmax then
        cmax := clocks;
      end if;
      if front /= ef or back /= eb then
        errors := errors + 1;
        if errors <= 10 then
          report "light vector " & integer'image(nv) & ": front " & to_hstring(front) & " expected " & to_hstring(ef)
            & ", back " & to_hstring(back) & " expected " & to_hstring(eb) severity error;
        end if;
      end if;
      nv := nv + 1;
      wait until rising_edge(clk);
    end loop;
    assert nv > 0 report "tb_sgpu_xf_light: no vectors" severity failure;
    assert errors = 0 report "tb_sgpu_xf_light: " & integer'image(errors) & " errors" severity failure;
    report "tb_sgpu_xf_light: PASS (" & integer'image(nv) & " vectors, at most " & integer'image(cmax)
      & " clocks)";
    stop <= true;
    wait;
  end process stim;

end architecture sim;
