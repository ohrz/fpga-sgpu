-------------------------------------------------------------------------------
-- Title      : Video blend of one pixel
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_blend.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   out = C + V * (255 - A) / 255 for each color component, rounded
--   (doc/ARCHITECTURE.md section 14). C and A come from the premultiplied
--   overlay pixel, V from the video. The result saturates at 255 (only an
--   overlay pixel that is not premultiplied, C > A, can go above 255).
--   With A = 0 and C = 0, out = V. With A = 255, out = C.
--
--   Pipeline of 3 clocks:
--     1: 255 - A, register of C and V
--     2: product V * (255 - A) * 257 (DSP48, M register)
--     3: C * 2^16 + product + 128 * 257 (DSP48, P register): bits 24:16
--        are C + div255(V * (255 - A)) (div255 of sgpu_pkg, exact for all
--        products); then the saturation (LUTs after the P register)
--   before, the product was in LUTs and the division and the
--   addition were adders in the fabric.
--   The sideband (de, hs, vs and others) goes through the same 3 registers.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_blend is
  generic (
    G_SIDE_BITS : positive := 3
    );
  port (
    clk_i    : in  std_logic;
    ovl_i    : in  argb_t;
    vid_i    : in  rgb_t;
    side_i   : in  std_logic_vector(G_SIDE_BITS-1 downto 0);
    vid_o    : out rgb_t;
    side_o   : out std_logic_vector(G_SIDE_BITS-1 downto 0)
    );
end entity sgpu_blend;

architecture rtl of sgpu_blend is

  type u8x3_t is array (0 to 2) of unsigned(7 downto 0);
  type u24x3_t is array (0 to 2) of unsigned(23 downto 0);
  type u25x3_t is array (0 to 2) of unsigned(24 downto 0);
  type side_t is array (1 to 3) of std_logic_vector(G_SIDE_BITS-1 downto 0);

  signal inv_a_1 : unsigned(7 downto 0) := (others => '0');
  signal c_1     : u8x3_t := (others => (others => '0'));
  signal v_1     : u8x3_t := (others => (others => '0'));
  signal c_2     : u8x3_t := (others => (others => '0'));
  signal p_2     : u24x3_t := (others => (others => '0'));
  signal p_3     : u25x3_t := (others => (others => '0'));
  attribute use_dsp : string;
  attribute use_dsp of p_2 : signal is "yes";
  attribute use_dsp of p_3 : signal is "yes";
  signal o_3     : rgb_t;
  signal side    : side_t := (others => (others => '0'));

begin

  pipe : process(clk_i)
  begin
    if rising_edge(clk_i) then
      -- stage 1
      inv_a_1 <= 255 - unsigned(ovl_i(31 downto 24));
      for k in 0 to 2 loop
        c_1(k) <= unsigned(ovl_i(k*8+7 downto k*8));
        v_1(k) <= unsigned(vid_i(k*8+7 downto k*8));
      end loop;
      side(1) <= side_i;
      -- stage 2
      for k in 0 to 2 loop
        p_2(k) <= v_1(k) * (inv_a_1 & inv_a_1);
      end loop;
      c_2     <= c_1;
      side(2) <= side(1);
      -- stage 3
      for k in 0 to 2 loop
        p_3(k) <= resize(p_2(k), 25) + (c_2(k) & to_unsigned(32896, 16));
      end loop;
      side(3) <= side(2);
    end if;
  end process pipe;

  sat_g : for k in 0 to 2 generate
    o_3(k*8+7 downto k*8) <= (others => '1') when p_3(k)(24) = '1'
                             else std_logic_vector(p_3(k)(23 downto 16));
  end generate sat_g;

  vid_o  <= o_3;
  side_o <= side(3);

end architecture rtl;
