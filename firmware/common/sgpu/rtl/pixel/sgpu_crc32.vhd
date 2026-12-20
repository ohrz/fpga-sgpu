-------------------------------------------------------------------------------
-- Title      : Frame CRC-32 of a video stream
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_crc32.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   CRC-32 of zlib over the RGB bytes of all active pixels of a frame
--   (f_crc32_rgb in sgpu_pkg, doc/ARCHITECTURE.md section 5). sof_i marks the
--   first active pixel of a frame. At sof_i, crc_o gets the CRC of the
--   frame before, and the CRC starts again with this pixel. G_PPC pixels
--   come in each clock, pixel 0 in the low bits of data_i.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_crc32 is
  generic (
    G_PPC : positive := 1
    );
  port (
    clk_i  : in  std_logic;
    rst_i  : in  std_logic;
    de_i   : in  std_logic;
    sof_i  : in  std_logic;
    data_i : in  std_logic_vector(G_PPC*24-1 downto 0);
    crc_o  : out std_logic_vector(31 downto 0)
    );
end entity sgpu_crc32;

architecture rtl of sgpu_crc32 is
  signal crc_r : std_logic_vector(31 downto 0) := (others => '1');
  signal out_r : std_logic_vector(31 downto 0) := (others => '0');
begin

  calc : process(clk_i)
    variable c : std_logic_vector(31 downto 0);
  begin
    if rising_edge(clk_i) then
      if de_i = '1' then
        if sof_i = '1' then
          out_r <= not crc_r;
          c     := (others => '1');
        else
          c := crc_r;
        end if;
        for p in 0 to G_PPC-1 loop
          c := f_crc32_rgb(c, data_i(p*24+23 downto p*24));
        end loop;
        crc_r <= c;
      end if;
      if rst_i = '1' then
        crc_r <= (others => '1');
      end if;
    end if;
  end process calc;

  crc_o <= out_r;

end architecture rtl;
