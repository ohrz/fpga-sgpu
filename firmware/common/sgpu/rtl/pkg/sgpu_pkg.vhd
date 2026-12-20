-------------------------------------------------------------------------------
-- Title      : SGPU package
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_pkg.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Constants, the overlay pixel format and the arithmetic functions of the
--   SGPU (doc/ARCHITECTURE.md sections 5, 14 and 18).
--
--   Overlay pixel (line buffer word, register value): 32 bits, ARGB8888,
--   premultiplied. Bits 31:24 alpha, 23:16 red, 15:8 green, 7:0 blue.
--   Video pixel: 24 bits, bits 23:16 red, 15:8 green, 7:0 blue.
--
--   f_div255: (x / 255) rounded to the nearest integer, for x = a * b with
--   a, b in 0 .. 255. t = x + 128, result (t + (t >> 8)) >> 8. The result is
--   exact for all 65536 products (the check is in doc/ARCHITECTURE.md and in
--   tb_sgpu_blend).
--
--   f_crc32_rgb: CRC-32 of zlib (reflected polynomial 16#EDB88320#) over the
--   bytes red, green, blue of one pixel, in this order. The frame CRC starts
--   at 16#FFFFFFFF# and the register value is the bit inverse. Thus the
--   register value is zlib.crc32() of the RGB bytes of the active pixels in
--   PPM (P6) order.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_pkg is

  constant C_SGPU_ID      : std_logic_vector(31 downto 0) := x"53475055";  -- "SGPU"
  constant C_SGPU_VERSION : std_logic_vector(31 downto 0) := x"00060000";  -- triangle profile

  -- CTRL.MODE (doc/ARCHITECTURE.md section 5)
  constant C_MODE_BYPASS  : std_logic_vector(1 downto 0) := "00";
  constant C_MODE_OVERLAY : std_logic_vector(1 downto 0) := "01";
  constant C_MODE_PATTERN : std_logic_vector(1 downto 0) := "10";

  subtype argb_t is std_logic_vector(31 downto 0);
  subtype rgb_t is std_logic_vector(23 downto 0);

  function f_div255(x : unsigned(15 downto 0)) return unsigned;
  function f_crc32_rgb(crc : std_logic_vector(31 downto 0); rgb : rgb_t) return std_logic_vector;
  function f_clog2(n : positive) return natural;

end package sgpu_pkg;

package body sgpu_pkg is

  function f_div255(x : unsigned(15 downto 0)) return unsigned is
    variable t : unsigned(16 downto 0);
    variable s : unsigned(16 downto 0);
  begin
    t := resize(x, 17) + 128;
    s := t + shift_right(t, 8);
    return s(15 downto 8);
  end function f_div255;

  function f_crc32_rgb(crc : std_logic_vector(31 downto 0); rgb : rgb_t) return std_logic_vector is
    variable c : std_logic_vector(31 downto 0) := crc;
    variable b : std_logic_vector(7 downto 0);
  begin
    for byte in 2 downto 0 loop        -- red, green, blue
      b := rgb(byte*8+7 downto byte*8);
      for i in 0 to 7 loop
        if (c(0) xor b(i)) = '1' then
          c := ('0' & c(31 downto 1)) xor x"EDB88320";
        else
          c := '0' & c(31 downto 1);
        end if;
      end loop;
    end loop;
    return c;
  end function f_crc32_rgb;

  function f_clog2(n : positive) return natural is
    variable r : natural := 0;
  begin
    while 2**r < n loop
      r := r + 1;
    end loop;
    return r;
  end function f_clog2;

end package body sgpu_pkg;
