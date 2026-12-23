-- Streaming power approximation for directional specular and spot lighting.
-- Tables and rounding match sgpu_xf_pow in the B19 software model.
-- tag_i goes with valid_i to tag_o (with valid_o); unused without a tag.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_spec_pow is
  generic (G_TW : positive := 1);
  port (
    clk_i, rst_i, valid_i : in std_logic;
    q_i : in unsigned(16 downto 0);
    exponent_i : in unsigned(23 downto 0);
    valid_o : out std_logic;
    result_o : out unsigned(14 downto 0);
    tag_i : in std_logic_vector(G_TW-1 downto 0) := (others => '0');
    tag_o : out std_logic_vector(G_TW-1 downto 0)
  );
end entity;

architecture rtl of sgpu_xf_spec_pow is
  type table_t is array (natural range <>) of natural;
  constant LOG_TAB : table_t(0 to 64) := (
    0, 375270, 744810, 1108793, 1467383, 1820738, 2169009, 2512340,
    2850868, 3184728, 3514044, 3838941, 4159533, 4475935, 4788255, 5096595,
    5401057, 5701737, 5998727, 6292118, 6581994, 6868440, 7151536, 7431359,
    7707984, 7981483, 8251926, 8519380, 8783912, 9045584, 9304457, 9560591,
    9814042, 10064867, 10313120, 10558852, 10802114, 11042956, 11281425, 11517568,
    11751428, 11983051, 12212479, 12439752, 12664911, 12887994, 13109041, 13328087,
    13545168, 13760320, 13973576, 14184969, 14394532, 14602297, 14808293, 15012551,
    15215099, 15415967, 15615181, 15812769, 16008758, 16203172, 16396036, 16587377,
    16777216);
  constant EXP_TAB : table_t(0 to 16) := (
    4194304, 4380002, 4573921, 4776426, 4987896, 5208729, 5439339, 5680159,
    5931642, 6194258, 6468501, 6754886, 7053950, 7366255, 7692387, 8032959, 8388608);
  type exponent_pipe_t is array (0 to 5) of unsigned(23 downto 0);
  signal exponents : exponent_pipe_t;
  signal v, zero, one : std_logic_vector(0 to 11) := (others => '0');
  signal q0, q1 : unsigned(15 downto 0);
  signal k0 : natural range 0 to 15;
  signal k1, k2, k3 : natural range 0 to 15;
  signal x : unsigned(15 downto 0);
  signal log_base2, log_base3 : unsigned(23 downto 0);
  signal log_slope : unsigned(18 downto 0);
  signal log_fraction : unsigned(8 downto 0);
  signal log_product : unsigned(27 downto 0);
  signal lg : unsigned(28 downto 0);
  signal scaled : unsigned(52 downto 0);
  signal t : unsigned(32 downto 0);
  signal exp_base7, exp_base8 : unsigned(23 downto 0);
  signal exp_slope : unsigned(18 downto 0);
  signal exp_fraction : unsigned(15 downto 0);
  signal exp_product : unsigned(34 downto 0);
  signal ip7, ip8, ip9 : natural range 0 to 15;
  signal underflow, underflow8, underflow9 : boolean;
  signal y : unsigned(23 downto 0);
  type tag_pipe_t is array (0 to 11) of std_logic_vector(G_TW-1 downto 0);
  signal tags : tag_pipe_t := (others => (others => '0'));
begin
  valid_o <= v(11);
  tag_o   <= tags(11);
  tag_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      tags <= tag_i & tags(0 to 10);
    end if;
  end process tag_p;
  process(clk_i)
    variable k, i, j : natural;
    variable frac_low : unsigned(15 downto 0);
    variable sh : natural range 9 to 24;
  begin
    if rising_edge(clk_i) then
      v <= valid_i & v(0 to 10);
      if rst_i = '1' then v <= (others => '0'); end if;
      one(1 to 11) <= one(0 to 10);
      zero(1 to 11) <= zero(0 to 10);
      one(0) <= '1' when exponent_i = 0 or q_i >= 65536 else '0';
      zero(0) <= '1' when q_i = 0 else '0';
      q0 <= q_i(15 downto 0);
      exponents <= exponent_i & exponents(0 to 4);

      k := 0;
      for bit_idx in 15 downto 0 loop
        if q0(bit_idx) = '1' then
          k := 15-bit_idx;
          exit;
        end if;
      end loop;
      k0 <= k;
      q1 <= q0;
      k1 <= k0;
      x <= shift_left(q1, k0);

      i := to_integer(x(14 downto 9));
      log_base2 <= to_unsigned(LOG_TAB(i), 24);
      log_slope <= to_unsigned(LOG_TAB(i+1) - LOG_TAB(i), 19);
      log_fraction <= x(8 downto 0);
      k2 <= k1;
      log_product <= log_slope * log_fraction;
      log_base3 <= log_base2;
      k3 <= k2;
      lg <= shift_left(to_unsigned(k3+1, 29), 24) - resize(log_base3, 29)
            - resize(shift_right(log_product + 256, 9), 29);
      scaled <= lg * exponents(5);
      t <= resize(shift_right(scaled + 2**19, 20), t'length);

      ip7 <= to_integer(t(23 downto 20));
      underflow <= t(32 downto 24) /= 0;
      -- The table index is that of 1 - the fraction of t. With the low bits 0 it is not t + 1 (16 for the
      -- fraction 0: the endpoint exp2(1)), but then the interpolation is 0 with each slope: the slope needs no
      -- carry and no compare (timing round 2026-12-22).
      frac_low := to_unsigned(0, 16) - t(15 downto 0);
      j := to_integer(not t(19 downto 16));
      exp_slope <= to_unsigned(EXP_TAB(j+1) - EXP_TAB(j), 19);
      if t(15 downto 0) = 0 then exp_base7 <= to_unsigned(EXP_TAB(j+1), 24);
      else exp_base7 <= to_unsigned(EXP_TAB(j), 24); end if;
      exp_fraction <= frac_low;

      exp_product <= exp_slope * exp_fraction;
      exp_base8 <= exp_base7;
      ip8 <= ip7;
      underflow8 <= underflow;
      y <= exp_base8 + resize(shift_right(exp_product + 32768, 16), 24);
      ip9 <= ip8;
      underflow9 <= underflow8;

      sh := 9 + ip9;
      if one(10) = '1' then result_o <= to_unsigned(16384, 15);
      elsif zero(10) = '1' or underflow9 then result_o <= (others => '0');
      else
        result_o <= resize(shift_right(resize(y, 25) + shift_left(to_unsigned(1, 25), sh-1), sh), 15);
      end if;
    end if;
  end process;
end architecture;
