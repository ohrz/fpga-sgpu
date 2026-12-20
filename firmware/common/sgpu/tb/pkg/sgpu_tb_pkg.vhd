-------------------------------------------------------------------------------
-- Title      : Test bench package of the SGPU
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_tb_pkg.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Reference functions of the test benches. They do not use sgpu_pkg, so a
--   test does not compare the RTL with itself.
--     tb_crc32_byte  CRC-32 of zlib, one byte (start 16#FFFFFFFF#, the frame
--                    value is the bit inverse)
--     tb_blend       c + round(v * (255 - a) / 255), saturated
--     ppm_write      writes an image as binary PPM (P6)
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_tb_pkg is

  -- pixel value 16#RRGGBB# (an integer needs less memory than a vector)
  type image_t is array (natural range <>, natural range <>) of natural;

  function tb_crc32_byte(crc : unsigned(31 downto 0); b : natural) return unsigned;
  function tb_blend(c, v, a : natural) return natural;
  procedure ppm_write(name : string; img : image_t; w, h : natural);

end package sgpu_tb_pkg;

package body sgpu_tb_pkg is

  function tb_crc32_byte(crc : unsigned(31 downto 0); b : natural) return unsigned is
    variable c : unsigned(31 downto 0) := crc xor to_unsigned(b, 32);
  begin
    for i in 0 to 7 loop
      if c(0) = '1' then
        c := shift_right(c, 1) xor x"EDB88320";
      else
        c := shift_right(c, 1);
      end if;
    end loop;
    return c;
  end function tb_crc32_byte;

  function tb_blend(c, v, a : natural) return natural is
    variable r : natural;
  begin
    r := c + (2 * v * (255 - a) + 255) / 510;
    if r > 255 then
      return 255;
    end if;
    return r;
  end function tb_blend;

  procedure ppm_write(name : string; img : image_t; w, h : natural) is
    type char_file_t is file of character;
    file f : char_file_t;
    constant hdr : string := "P6" & LF & integer'image(w) & " " & integer'image(h) & LF & "255" & LF;
  begin
    file_open(f, name, write_mode);
    for i in hdr'range loop
      write(f, hdr(i));
    end loop;
    for y in 0 to h-1 loop
      for x in 0 to w-1 loop
        for k in 2 downto 0 loop
          write(f, character'val((img(x, y) / 2**(k*8)) mod 256));
        end loop;
      end loop;
    end loop;
    file_close(f);
  end procedure ppm_write;

end package body sgpu_tb_pkg;
