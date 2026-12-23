-------------------------------------------------------------------------------
-- Title      : Digit selection of a radix-4 SRT division
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_srt_pkg.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-22
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   One step: w = 4 w - j D with the digit j in -2 .. 2 and abs(w) <= 2/3 D before and after the step. D has its highest
--   bit at 1. The sign of j is the sign of w (for j = 0 it has no effect).
--
--   Selection (in units of 1/8 with D in 1/2 .. 1, i = the 3 bits of D): abs(j) >= 1 from 2 (i < 4) or 4, abs(j) = 2 from
--   6, 7, 8, 8, 10, 10, 10, 12. For w4 < 0 the bits are inverted (the magnitude minus one step of the grid at most). Each limit m is in
--   (k - 2/3) D .. (k - 1/3) D for all D of its interval, thus abs(w) <= 2/3 D also after the step.
--   One LUT6 selects: the magnitude bits are registers of their own (srt_mag), 4 bits (16 .. 21 counts as
--   12 .. 15). The lowest bit is only for the limit 7, for the other intervals it is 1. The class of the interval (limit
--   6 or 7, 8, 10, 12) has 2 bits: i(2) and srt_c0.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_srt_pkg is
  -- the bits of w for the selection, x = the sign and the 5 bits below: the magnitude of 4 w (2, 1, 1/2, 1/4, 1/8), 12 or
  -- more above 15; i1 = 0: bit 0 is 1
  function srt_mag(x : unsigned(5 downto 0); i1 : std_logic) return unsigned;
  -- the interval of D has the limit 7; the lower bit of its class (0: 6 or 7, 1: 8, 2: 10, 3: 12)
  function srt_i1(i : unsigned(2 downto 0)) return std_logic;
  function srt_c0(i : unsigned(2 downto 0)) return std_logic;
  -- bit 1: abs(j) = 2, bit 0: abs(j) = 1; e = srt_mag of w, i2 = i(2), c0 = srt_c0
  function srt_sel(e : unsigned(3 downto 0); i2, c0 : std_logic) return std_logic_vector;
end package sgpu_srt_pkg;

package body sgpu_srt_pkg is
  function srt_mag(x : unsigned(5 downto 0); i1 : std_logic) return unsigned is
    variable e : unsigned(4 downto 0);
  begin
    e := x(4 downto 0) xor (4 downto 0 => x(5));
    return (e(3) or e(4)) & (e(2) or e(4)) & e(1) & (e(0) or not i1);
  end function srt_mag;

  function srt_i1(i : unsigned(2 downto 0)) return std_logic is
  begin
    return not i(2) and not i(1) and i(0);
  end function srt_i1;

  function srt_c0(i : unsigned(2 downto 0)) return std_logic is
  begin
    return i(1) and (i(0) or not i(2));
  end function srt_c0;

  function srt_sel(e : unsigned(3 downto 0); i2, c0 : std_logic) return std_logic_vector is
    variable s1, s2 : std_logic;
  begin
    case std_logic_vector'(i2 & c0) is
      when "00"   => s2 := e(3) or (e(2) and e(1) and e(0));
      when "01"   => s2 := e(3);
      when "10"   => s2 := e(3) and (e(2) or e(1));
      when others => s2 := e(3) and e(2);
    end case;
    s1 := (e(3) or e(2) or (e(1) and not i2)) and not s2;
    return s2 & s1;
  end function srt_sel;
end package body sgpu_srt_pkg;
