-------------------------------------------------------------------------------
-- Title      : Z line buffer of one channel (scanline Z-buffer)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_zbuf.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent (inferred simple dual port block RAM)
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Two Z lines of 16 bits for each pixel (doc/ARCHITECTURE.md sections 8.1
--   and 13.8, option G_ZBUFFER of sgpu_core). G_FILL_W lanes, as the color
--   line buffer: pixel x is in lane x mod G_FILL_W, word x / G_FILL_W. The
--   bank is the address MSB. Optionally group four lanes into each simple
--   dual-port RAM at 512 addresses or less, with byte write enables.
--   Only the fill clock uses the Z lines (the pixel side does not read Z).
--
--   Read port: r_q_o has the Z values of word r_word_i of bank r_bank_i one
--   clock later (all lanes, lane 0 in the low bits). The port reads in each
--   clock (no enable).
--   Write port: w_en_i selects the lanes. A read and a write of the same
--   address in the same clock give the old value; the fill unit forwards
--   the lanes that commit a write when it allows a collision.
--   The RAM has no reset. The fill unit clears each bank after its line
--   (writes 0xFFFF), see sgpu_fill_unit.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_zbuf is
  generic (
    G_FILL_W    : positive := 4;
    G_MAX_WIDTH : positive := 1280;
    G_PACKED    : boolean  := false
    );
  port (
    clk_i    : in  std_logic;
    r_bank_i : in  std_logic;
    r_word_i : in  unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    r_q_o    : out std_logic_vector(G_FILL_W*16-1 downto 0);
    w_en_i   : in  std_logic_vector(G_FILL_W-1 downto 0);
    w_bank_i : in  std_logic;
    w_word_i : in  unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    w_d_i    : in  std_logic_vector(G_FILL_W*16-1 downto 0)
    );
end entity sgpu_zbuf;

architecture rtl of sgpu_zbuf is

  constant C_WORD_BITS : natural := f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W);
  constant C_PACKED : boolean := G_PACKED and C_WORD_BITS <= 8 and G_FILL_W mod 4 = 0;

  signal r_addr, w_addr : unsigned(C_WORD_BITS downto 0);

begin

  r_addr <= r_bank_i & r_word_i;
  w_addr <= w_bank_i & w_word_i;

  packed_g : if C_PACKED generate
    groups : for g in 0 to G_FILL_W/4-1 generate
      type ram_t is array (0 to 2**(C_WORD_BITS+1)-1) of std_logic_vector(63 downto 0);
      signal ram : ram_t := (others => (others => '1'));
      attribute ram_style : string;
      attribute ram_style of ram : signal is "block";
      signal q : std_logic_vector(63 downto 0) := (others => '1');
    begin
      process(clk_i)
      begin
        if rising_edge(clk_i) then
          for b in 0 to 7 loop
            if w_en_i(4*g + b/2) = '1' then
              ram(to_integer(w_addr))(8*b+7 downto 8*b) <= w_d_i(64*g+8*b+7 downto 64*g+8*b);
            end if;
          end loop;
          q <= ram(to_integer(r_addr));
        end if;
      end process;
      r_q_o(64*g+63 downto 64*g) <= q;
    end generate groups;
  else generate
    lanes : for l in 0 to G_FILL_W-1 generate
      type ram_t is array (0 to 2**(C_WORD_BITS+1)-1) of std_logic_vector(15 downto 0);
      signal ram : ram_t := (others => (others => '1'));
      attribute ram_style        : string;
      attribute ram_style of ram : signal is "block";
      signal q   : std_logic_vector(15 downto 0) := (others => '1');
    begin
      proc : process(clk_i)
      begin
        if rising_edge(clk_i) then
          if w_en_i(l) = '1' then
            ram(to_integer(w_addr)) <= w_d_i(l*16+15 downto l*16);
          end if;
          q <= ram(to_integer(r_addr));
        end if;
      end process proc;
      r_q_o(l*16+15 downto l*16) <= q;
    end generate lanes;
  end generate packed_g;

end architecture rtl;
