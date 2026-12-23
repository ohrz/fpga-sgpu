-------------------------------------------------------------------------------
-- Title      : One unit for att = round(2^40 / den), radix-4 SRT
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_recip.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-22
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   A division unit of sgpu_xf_light_full (G_LFAST): (2^40 + den / 2) / den with 25 bits, 2^24 for den <= 65536.
--   The caller normalizes den (once for all units, no register between): with the bit length b of den and s = 45 - b,
--   d_i = den * 2^s, and w_i = (2^40 + den / 2) * 2^s / 4^m. m = 1 .. 13 is the least number of steps with
--   abs(w_i) <= 2/3 d_i: 2 m = 42 - b or 43 - b. In these cases w_i has all bits of the numerator, thus the unit has no register
--   for lower bits. (den / 2 is without its fraction in the C model. This is the same: 2^40 + den / 2 is never a multiple of
--   an odd den > 1.)
--   sat_i (with w_i = 0, m = 1): the result is 2^24.
--
--   go_i loads the unit, then m steps (sgpu_srt_pkg), then we_o = 1 with the result q_o in one clock. free_o = 1: go_i
--   is possible in the next clock (also in the last step). A go_i in the clock of we_o is good.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_xf_recip_pkg is
  -- the inputs of sgpu_xf_recip for den with the bit length bl; sat = 1: den <= 65536
  procedure recip_in(den : in unsigned(44 downto 0); bl : in unsigned(5 downto 0); sat : in std_logic;
                     signal d : out unsigned(44 downto 0); signal w : out unsigned(43 downto 0);
                     signal m : out unsigned(3 downto 0));
end package sgpu_xf_recip_pkg;

package body sgpu_xf_recip_pkg is
  procedure recip_in(den : in unsigned(44 downto 0); bl : in unsigned(5 downto 0); sat : in std_logic;
                     signal d : out unsigned(44 downto 0); signal w : out unsigned(43 downto 0);
                     signal m : out unsigned(3 downto 0)) is
    variable t : unsigned(62 downto 0);
    variable v : unsigned(43 downto 0) := (others => '0');
  begin
    t := shift_left(resize(den, 63), to_integer(not bl));
    d <= t(62 downto 18);
    m <= to_unsigned(1, 4);
    if sat = '0' and bl <= 41 then
      m <= resize(shift_right(43 - bl, 1), 4);
      if bl(0) = '0' then
        v     := den(41 downto 0) & "00";
        v(43) := '1';
      else
        v     := den(42 downto 0) & '0';
        v(42) := '1';
      end if;
    elsif sat = '0' and bl = 42 then
      v(42)          := '1';                         -- den + 2^41 with den(41) = 1
      v(40 downto 0) := den(40 downto 0);
    end if;
    w <= v;                                          -- 0 for den >= 2^42: the result is 0
  end procedure recip_in;
end package body sgpu_xf_recip_pkg;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_srt_pkg.all;

entity sgpu_xf_recip is
  port (
    clk_i   : in  std_logic;
    rst_i   : in  std_logic;
    go_i    : in  std_logic;
    d_i     : in  unsigned(44 downto 0);             -- bit 44 = 1 (or w_i = 0)
    w_i     : in  unsigned(43 downto 0);
    m_i     : in  unsigned(3 downto 0);
    sat_i   : in  std_logic;
    free_o  : out std_logic;
    quiet_o : out std_logic;                         -- no division
    we_o    : out std_logic;
    q_o     : out std_logic_vector(24 downto 0)
    );
end entity sgpu_xf_recip;

architecture rtl of sgpu_xf_recip is
  signal run, we : std_logic := '0';
  signal cnt     : unsigned(3 downto 0) := (others => '0');
  signal d       : unsigned(44 downto 0) := (others => '0');
  signal w       : unsigned(45 downto 0) := (others => '0');         -- remainder with sign
  signal em      : unsigned(3 downto 0) := (others => '0');          -- srt_mag of w
  signal i1, c0  : std_logic := '0';                                 -- srt_i1 and srt_c0 of d
  signal l       : unsigned(24 downto 0) := (others => '0');         -- digits modulo 4
  signal n       : unsigned(11 downto 0) := (others => '0');         -- digits less than 0, weight 4 * 4^i
begin
  free_o  <= '1' when (run = '0' or cnt = 1) and go_i = '0' else '0';
  quiet_o <= not run and not we;
  we_o    <= we;

  -- q = l - 4 n, minus 1 for w < 0
  q_p : process(all)
    variable a, b : unsigned(25 downto 0);
  begin
    a := l & '1';
    b := (others => '1');
    for i in n'range loop
      if 2*i+3 <= 25 then
        b(2*i+3) := not n(i);
      end if;
    end loop;
    b(0) := not w(45);
    a   := a + b;
    q_o <= std_logic_vector(a(25 downto 1));
  end process q_p;

  step_p : process(clk_i)
    variable x       : unsigned(45 downto 0);
    variable a, b    : unsigned(46 downto 0);
    variable s1, s2  : std_logic;
    variable sl      : std_logic_vector(1 downto 0);
  begin
    if rising_edge(clk_i) then
      we <= '0';
      if go_i = '1' then
        assert run = '0' report "sgpu_xf_recip: division unit busy" severity failure;
        run   <= '1';
        cnt   <= m_i;
        d     <= d_i;
        i1    <= srt_i1(d_i(43 downto 41));
        c0    <= srt_c0(d_i(43 downto 41));
        w     <= "00" & w_i;
        em    <= srt_mag("00" & w_i(43 downto 40), srt_i1(d_i(43 downto 41)));
        l     <= (others => '0');
        l(22) <= sat_i;
        n     <= (others => '0');
      elsif run = '1' then
        sl := srt_sel(em, d(43), c0);
        s1 := sl(0);
        s2 := sl(1);
        -- 4 w - j * d: the operand is not (j * d) with a carry, or abs(j) * d
        a := w(43 downto 0) & "00" & '1';
        b := (others => '0');
        for i in 0 to 45 loop
          if s2 = '1' and i > 0 then
            b(i+1) := d(i-1);
          elsif s1 = '1' and i < 45 then
            b(i+1) := d(i);
          end if;
          b(i+1) := b(i+1) xor not w(45);
        end loop;
        b(0) := not w(45);
        a    := a + b;
        x    := a(46 downto 1);
        w    <= x;
        em   <= srt_mag(x(45 downto 40), i1);
        l    <= l(22 downto 0) & (s2 or (s1 and w(45))) & s1;
        n    <= n(10 downto 0) & ((s1 or s2) and w(45));
        cnt  <= cnt - 1;
        if cnt = 1 then
          run <= '0';
          we  <= '1';
        end if;
      end if;
      if rst_i = '1' then
        run <= '0';
        we  <= '0';
      end if;
    end if;
  end process step_p;

end architecture rtl;
