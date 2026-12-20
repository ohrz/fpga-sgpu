-------------------------------------------------------------------------------
-- Title      : Radix-4 unsigned divider
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_div_r4.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Iterative restoring division with 2 quotient bits in each clock:
--   q_o = floor(num / den), r_o = num - q_o * den (0 <= r_o < den).
--   start_i (one clock) takes num_i and den_i. The divider then does
--   G_NUM_BITS / 2 steps, one step in each clock. busy_o is 1 during the
--   steps; q_o and r_o are valid when busy_o is 0 after a start, and they
--   stay until the next start. A start during the steps starts again.
--   A step: t = 4 r + (2 next bits of num); the digit j is the largest of
--   0 .. 3 with j * den <= t; r = t - j * den. The three compares use the
--   registers den, 2 den and 3 den (3 den is made at the start).
--   den = 0 gives a wrong result (no error flag).
--   G_STEPS (default false): the caller skips the leading quotient
--   digits that are 0. start_i then takes the number of steps m (steps_i,
--   0 .. G_NUM_BITS / 2), the numerator shifted left by 2 (G_NUM_BITS / 2
--   - m) bits (num_i) and the remainder after the skipped digits (r_i =
--   the numerator shifted right by 2 m bits, less than den). The result is
--   the same as with all steps; busy_o is 1 for m clocks.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_div_r4 is
  generic (
    G_NUM_BITS : positive := 34;    -- an even number
    G_DEN_BITS : positive := 18;
    G_STEPS    : boolean  := false  -- steps_i and r_i at the start
    );
  port (
    clk_i   : in  std_logic;
    start_i : in  std_logic;
    num_i   : in  unsigned(G_NUM_BITS-1 downto 0);
    den_i   : in  unsigned(G_DEN_BITS-1 downto 0);
    steps_i : in  unsigned(5 downto 0) := (others => '0');
    r_i     : in  unsigned(G_DEN_BITS-1 downto 0) := (others => '0');
    busy_o  : out std_logic;
    q_o     : out unsigned(G_NUM_BITS-1 downto 0);
    r_o     : out unsigned(G_DEN_BITS-1 downto 0)
    );
end entity sgpu_div_r4;

architecture rtl of sgpu_div_r4 is
  constant C_STEPS : positive := G_NUM_BITS / 2;
  constant C_T     : positive := G_DEN_BITS + 2;   -- width of t and of 3 den

  signal num : unsigned(G_NUM_BITS-1 downto 0) := (others => '0');
  signal q   : unsigned(G_NUM_BITS-1 downto 0) := (others => '0');
  signal r   : unsigned(G_DEN_BITS-1 downto 0) := (others => '0');
  signal d1  : unsigned(C_T-1 downto 0) := (others => '0');
  signal d2  : unsigned(C_T-1 downto 0) := (others => '0');
  signal d3  : unsigned(C_T-1 downto 0) := (others => '0');
  signal cnt : natural range 0 to C_STEPS := 0;
begin

  assert G_NUM_BITS mod 2 = 0 report "sgpu_div_r4: G_NUM_BITS must be even" severity failure;

  proc : process(clk_i)
    variable t          : unsigned(C_T-1 downto 0);
    variable t1, t2, t3 : signed(C_T downto 0);
  begin
    if rising_edge(clk_i) then
      if start_i = '1' then
        num <= num_i;
        q   <= (others => '0');
        r   <= (others => '0');
        if G_STEPS then
          r <= r_i;
        end if;
        d1  <= resize(den_i, C_T);
        d2  <= shift_left(resize(den_i, C_T), 1);
        d3  <= resize(den_i, C_T) + shift_left(resize(den_i, C_T), 1);
        cnt <= C_STEPS;
        if G_STEPS then
          cnt <= to_integer(steps_i);
        end if;
      elsif cnt /= 0 then
        t  := r & num(G_NUM_BITS-1 downto G_NUM_BITS-2);
        t1 := signed('0' & t) - signed('0' & d1);
        t2 := signed('0' & t) - signed('0' & d2);
        t3 := signed('0' & t) - signed('0' & d3);
        if t3(C_T) = '0' then
          r <= unsigned(t3(G_DEN_BITS-1 downto 0));
          q <= q(G_NUM_BITS-3 downto 0) & "11";
        elsif t2(C_T) = '0' then
          r <= unsigned(t2(G_DEN_BITS-1 downto 0));
          q <= q(G_NUM_BITS-3 downto 0) & "10";
        elsif t1(C_T) = '0' then
          r <= unsigned(t1(G_DEN_BITS-1 downto 0));
          q <= q(G_NUM_BITS-3 downto 0) & "01";
        else
          r <= t(G_DEN_BITS-1 downto 0);
          q <= q(G_NUM_BITS-3 downto 0) & "00";
        end if;
        num <= num(G_NUM_BITS-3 downto 0) & "00";
        cnt <= cnt - 1;
      end if;
    end if;
  end process proc;

  busy_o <= '1' when cnt /= 0 else '0';
  q_o    <= q;
  r_o    <= r;

end architecture rtl;
