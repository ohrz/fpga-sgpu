-------------------------------------------------------------------------------
-- Fixed-point light exponent, matching pow16 in sw/sgpugl/gl_light.c.
-- One multiplier is reused for the logarithm, exponent scaling and exp2.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_pow is
  port (
    clk_i, rst_i : in std_logic;
    start_i      : in std_logic;               -- accepted when busy_o is low
    base_i       : in signed(31 downto 0);      -- Q16.16, clamped to [0, 1]
    exponent_i   : in unsigned(23 downto 0);    -- Q8.16
    busy_o       : out std_logic;
    done_o       : out std_logic;
    result_o     : out unsigned(16 downto 0)    -- Q1.16, including 1.0
  );
end entity sgpu_xf_pow;

architecture rtl of sgpu_xf_pow is
  type table_t is array (0 to 15) of natural;
  constant C_EXP2 : table_t := (
    1518500250, 1276901417, 1170923762, 1121280436,
    1097253708, 1085434106, 1079572136, 1076653033,
    1075196443, 1074468888, 1074105294, 1073923544,
    1073832680, 1073787251, 1073764537, 1073753181);
  type state_t is (S_IDLE, S_NORMALIZE, S_LOG, S_LOG_MUL, S_LOG_RESULT, S_SCALE,
                   S_SCALE_MUL, S_SCALE_RESULT, S_EXP_INIT, S_EXP, S_EXP_MUL, S_EXP_RESULT, S_SHIFT, S_ROUND, S_DONE);
  signal st : state_t := S_IDLE;
  signal raw_base : unsigned(15 downto 0);
  signal exponent : unsigned(23 downto 0);
  signal integer_log : natural range 1 to 16;
  signal index : natural range 0 to 15;
  signal log_frac, exp_frac : unsigned(15 downto 0);
  signal scale_shift : natural range 14 to 45;
  signal y, a, b : unsigned(30 downto 0);
  signal a_r, b_r : unsigned(30 downto 0);
  signal product : unsigned(61 downto 0);
  signal exp_arg : signed(22 downto 0);
  signal result_shifted : unsigned(17 downto 0);
  signal normalized_shift : natural range 1 to 16;
  constant C_ONE : unsigned(16 downto 0) := to_unsigned(65536, 17);
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';

  normalize_p : process(all)
  begin
    normalized_shift <= 16;
    for i in raw_base'range loop
      if raw_base(i) = '1' then
        normalized_shift <= 16-i;
        exit;
      end if;
    end loop;
  end process normalize_p;

  a <= resize(exponent, a'length) when st = S_SCALE else y;
  b <= (to_unsigned(integer_log, 15) & x"0000") - resize(log_frac, b'length) when st = S_SCALE else
       to_unsigned(C_EXP2(index), b'length) when st = S_EXP else y;

  pow_p : process(clk_i)
    variable log_square : unsigned(31 downto 0);
  begin
    if rising_edge(clk_i) then
      a_r <= a;
      b_r <= b;
      product <= a_r * b_r;
      case st is
        when S_IDLE =>
          if start_i = '1' then
            if exponent_i = 0 or base_i >= 65536 then
              result_o <= C_ONE;
              st <= S_DONE;
            elsif base_i <= 0 then
              result_o <= (others => '0');
              st <= S_DONE;
            else
              raw_base <= unsigned(base_i(15 downto 0));
              exponent <= exponent_i;
              st <= S_NORMALIZE;
            end if;
          end if;
        when S_NORMALIZE =>
          y <= shift_left(resize(raw_base, y'length), 14 + normalized_shift);
          integer_log <= normalized_shift;
          index <= 15;
          st <= S_LOG;
        when S_LOG =>
          st <= S_LOG_MUL;
        when S_LOG_MUL =>
          st <= S_LOG_RESULT;
        when S_LOG_RESULT =>
          log_square := product(61 downto 30);
          log_frac(index) <= log_square(31);
          if log_square(31) = '1' then
            y <= log_square(31 downto 1);
          else
            y <= log_square(30 downto 0);
          end if;
          if index = 0 then
            st <= S_SCALE;
          else
            index <= index - 1;
            st <= S_LOG;
          end if;
        when S_SCALE =>
          st <= S_SCALE_MUL;
        when S_SCALE_MUL =>
          st <= S_SCALE_RESULT;
        when S_SCALE_RESULT =>
          -- Floor of a negative product equals minus the ceiling of its magnitude.
          if product > shift_left(to_unsigned(31*65536, product'length), 16) then
            result_o <= (others => '0');
            st <= S_DONE;
          else
            st <= S_EXP_INIT;
          end if;
          if product(15 downto 0) /= 0 then
            exp_arg <= not signed(product(38 downto 16));
          else
            exp_arg <= -signed(product(38 downto 16));
          end if;
        when S_EXP_INIT =>
          exp_frac <= unsigned(exp_arg(15 downto 0));
          scale_shift <= 14 - to_integer(shift_right(exp_arg, 16));
          y <= to_unsigned(2**30, y'length);
          index <= 0;
          st <= S_EXP;
        when S_EXP =>
          if exp_frac(15-index) = '1' then
            st <= S_EXP_MUL;
          elsif index = 15 then
            st <= S_SHIFT;
          else
            index <= index + 1;
          end if;
        when S_EXP_MUL =>
          st <= S_EXP_RESULT;
        when S_EXP_RESULT =>
          y <= resize(shift_right(product + 2**29, 30), y'length);
          if index = 15 then
            st <= S_SHIFT;
          else
            index <= index + 1;
            st <= S_EXP;
          end if;
        when S_SHIFT =>
          result_shifted <= resize(shift_right(y, scale_shift-1), result_shifted'length);
          st <= S_ROUND;
        when S_ROUND =>
          result_o <= result_shifted(17 downto 1) + unsigned'("0" & result_shifted(0));
          st <= S_DONE;
        when S_DONE =>
          st <= S_IDLE;
      end case;
      if rst_i = '1' then
        st <= S_IDLE;
        result_o <= (others => '0');
      end if;
    end if;
  end process pow_p;
end architecture rtl;
