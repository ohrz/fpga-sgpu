-------------------------------------------------------------------------------
-- Title      : Group of radix-4 dividers with a shared denominator
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_div_r4g.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   G_N restoring dividers with 2 quotient bits in each clock and one
--   denominator d for all (the plane setup of sgpu_tri_setup):
--   q_k = floor(num_k / d), the low G_QBITS bits, inverted if neg_i(k) = 1
--   (the caller then has floor(N / d) = not floor(not N / d) without an
--   inverter after the divider).
--   The caller gives the number of quotient digits m (steps_i) and the
--   shifted denominator d1_i = d * 4^(m-1). The divider computes
--   d3 = 3 * d1_i at the start (an adder instead of a second shifter in the
--   caller). The numerators must be less than d * 4^m (then each digit
--   is 0 .. 3).
--   start_i (one clock) takes the inputs. Each of the m steps then does for
--   each divider: the digit j is the largest of 0 .. 3 with j * D <= r,
--   r = r - j * D, q = 4 q + j (D = d * 4^i in step i = m-1 .. 0). The
--   registers D (d1) and 3 D (d3) shift right by 2 bits after each step,
--   thus the numerator stays in place and m can be different for each
--   start (m = 0: q = 0). busy_o is 1 during the steps; q_o is valid when
--   busy_o is 0 after a start, and it stays until the next start.
--   (A non-restoring form with two adders in a chain and no multiplexer
--   needs about 1/3 fewer LUTs, but misses 150 MHz on the XC7Z020-1 by
--   about 1.3 ns at 58 bits: two carry chains in series.)
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_div_r4g is
  generic (
    G_N     : positive := 2;      -- dividers
    G_W     : positive := 56;     -- numerator bits, even
    G_QBITS : positive := 36      -- quotient bits (the low bits of q)
    );
  port (
    clk_i   : in  std_logic;
    start_i : in  std_logic;
    steps_i : in  unsigned(5 downto 0);                       -- m, 0 .. G_W / 2
    neg_i   : in  std_logic_vector(G_N-1 downto 0);           -- q_k inverted
    num_i   : in  std_logic_vector(G_N*G_W-1 downto 0);       -- divider k in bits (k+1)*G_W-1 .. k*G_W
    d1_i    : in  unsigned(G_W-1 downto 0);                   -- d * 4^(m-1)
    busy_o  : out std_logic;
    q_o     : out std_logic_vector(G_N*G_QBITS-1 downto 0)
    );
end entity sgpu_div_r4g;

architecture rtl of sgpu_div_r4g is
  constant C_T : positive := G_W + 3;     -- compare width (sign in bit G_W + 2)

  type r_arr_t is array (0 to G_N-1) of unsigned(G_W-1 downto 0);
  type q_arr_t is array (0 to G_N-1) of unsigned(G_QBITS-1 downto 0);

  signal r   : r_arr_t := (others => (others => '0'));
  signal q   : q_arr_t := (others => (others => '0'));
  signal ng  : std_logic_vector(G_N-1 downto 0) := (others => '0');
  signal d1  : unsigned(G_W-1 downto 0) := (others => '0');
  signal d3  : unsigned(G_W+1 downto 0) := (others => '0');
  signal cnt : unsigned(5 downto 0) := (others => '0');
begin

  assert G_W mod 2 = 0 and G_W / 2 < 64 and G_QBITS >= 2
    report "sgpu_div_r4g: G_W must be even and less than 128" severity failure;

  proc : process(clk_i)
    variable t1, t2, t3 : unsigned(C_T-1 downto 0);
    variable rr         : unsigned(C_T-1 downto 0);
    variable j          : std_logic_vector(1 downto 0);
  begin
    if rising_edge(clk_i) then
      if start_i = '1' then
        for k in 0 to G_N-1 loop
          r(k) <= unsigned(num_i((k+1)*G_W-1 downto k*G_W));
          q(k) <= (others => neg_i(k));
        end loop;
        ng  <= neg_i;
        d1  <= d1_i;
        d3  <= resize(d1_i, G_W+2) + shift_left(resize(d1_i, G_W+2), 1);
        cnt <= steps_i;
      elsif cnt /= 0 then
        for k in 0 to G_N-1 loop
          rr := resize(r(k), C_T);
          t1 := rr - resize(d1, C_T);
          t2 := rr - shift_left(resize(d1, C_T), 1);
          t3 := rr - resize(d3, C_T);
          if t3(C_T-1) = '0' then
            r(k) <= t3(G_W-1 downto 0);
            j    := "11";
          elsif t2(C_T-1) = '0' then
            r(k) <= t2(G_W-1 downto 0);
            j    := "10";
          elsif t1(C_T-1) = '0' then
            r(k) <= t1(G_W-1 downto 0);
            j    := "01";
          else
            j    := "00";
          end if;
          q(k) <= q(k)(G_QBITS-3 downto 0) & unsigned(j xor (ng(k), ng(k)));
        end loop;
        d1  <= shift_right(d1, 2);
        d3  <= shift_right(d3, 2);
        cnt <= cnt - 1;
      end if;
    end if;
  end process proc;

  busy_o <= '1' when cnt /= 0 else '0';
  out_g : for k in 0 to G_N-1 generate
    q_o((k+1)*G_QBITS-1 downto k*G_QBITS) <= std_logic_vector(q(k));
  end generate out_g;

end architecture rtl;
