-------------------------------------------------------------------------------
-- Title      : Pipelined signed multiplier with a tag (transform unit)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_mul.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   p = a * b (signed, G_A + G_B bits) with G_LAT >= 2 clocks of latency:
--   registers of the inputs, of the product and G_LAT - 2 more registers
--   after the product (the DSP48E1 MREG and PREG, and the registers of a
--   cascade that synthesis can move into the multiplier). v_i and tag_i go
--   through the same number of registers (v_o, tag_o). One product in each
--   clock.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_mul is
  generic (
    G_A   : positive := 32;
    G_B   : positive := 32;
    G_TAG : positive := 1;
    G_LAT : positive := 3
    );
  port (
    clk_i : in  std_logic;
    v_i   : in  std_logic;
    tag_i : in  std_logic_vector(G_TAG-1 downto 0);
    a_i   : in  signed(G_A-1 downto 0);
    b_i   : in  signed(G_B-1 downto 0);
    v_o   : out std_logic;
    tag_o : out std_logic_vector(G_TAG-1 downto 0);
    p_o   : out signed(G_A+G_B-1 downto 0)
    );
end entity sgpu_xf_mul;

architecture rtl of sgpu_xf_mul is
  type p_arr is array (natural range <>) of signed(G_A+G_B-1 downto 0);
  type t_arr is array (natural range <>) of std_logic_vector(G_TAG-1 downto 0);
  signal a_r : signed(G_A-1 downto 0) := (others => '0');
  signal b_r : signed(G_B-1 downto 0) := (others => '0');
  signal p_r : p_arr(1 to G_LAT-1) := (others => (others => '0'));
  signal v_r : std_logic_vector(0 to G_LAT-1) := (others => '0');
  signal t_r : t_arr(0 to G_LAT-1) := (others => (others => '0'));
begin

  assert G_LAT >= 2 report "sgpu_xf_mul: G_LAT must be at least 2" severity failure;

  proc : process(clk_i)
  begin
    if rising_edge(clk_i) then
      a_r    <= a_i;
      b_r    <= b_i;
      v_r(0) <= v_i;
      t_r(0) <= tag_i;
      p_r(1) <= a_r * b_r;
      for k in 1 to G_LAT-1 loop
        v_r(k) <= v_r(k-1);
        t_r(k) <= t_r(k-1);
      end loop;
      for k in 2 to G_LAT-1 loop
        p_r(k) <= p_r(k-1);
      end loop;
    end if;
  end process proc;

  v_o   <= v_r(G_LAT-1);
  tag_o <= t_r(G_LAT-1);
  p_o   <= p_r(G_LAT-1);

end architecture rtl;
