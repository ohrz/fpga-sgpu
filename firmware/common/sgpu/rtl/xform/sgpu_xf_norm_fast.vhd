-- Streaming approximate Q16 normalization. One vector per clock.
-- Normalize the squared length to [1,4), interpolate its inverse square
-- root, then use that same factor for the three coordinates and the length.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

entity sgpu_xf_norm_fast is
  port (
    clk_i, rst_i, valid_i : in std_logic;
    vector_i : in std_logic_vector(140 downto 0);
    valid_o : out std_logic;
    unit_o : out std_logic_vector(53 downto 0);
    length_o : out unsigned(46 downto 0)
  );
end entity;

architecture rtl of sgpu_xf_norm_fast is
  subtype mantissa_t is unsigned(15 downto 0);
  type components_t is array (0 to 2) of mantissa_t;
  type magnitude_t is array (0 to 2) of unsigned(46 downto 0);
  type squares_t is array (0 to 2) of unsigned(31 downto 0);
  type products_t is array (0 to 2) of unsigned(33 downto 0);
  type entry_t is record
    base : unsigned(17 downto 0);
    slope : unsigned(11 downto 0);
  end record;
  type rom_t is array (0 to 47) of entry_t;
  function make_rom return rom_t is
    variable rom : rom_t;
    variable a, b : natural;
  begin
    for i in rom'range loop
      a := natural(round(131072.0 / sqrt(1.0 + real(i) / 16.0)));
      b := natural(round(131072.0 / sqrt(1.0 + real(i+1) / 16.0)));
      rom(i) := (to_unsigned(a, 18), to_unsigned(a-b, 12));
    end loop;
    return rom;
  end function;
  constant C_ROM : rom_t := make_rom;
  type token_t is record
    m : components_t;
    sign : std_logic_vector(2 downto 0);
    exponent : integer range -15 to 31;
  end record;
  type tokens_t is array (1 to 7) of token_t;
  signal token : tokens_t;
  signal valid : std_logic_vector(0 to 10) := (others => '0');
  signal mag, align_mag : magnitude_t;
  signal signs, align_sign : std_logic_vector(2 downto 0);
  signal align_exp : integer range -15 to 31;
  signal squares : squares_t;
  signal sum3, sum4, sum5, sum6 : unsigned(33 downto 0);
  signal high4, high5, high6, high7 : natural range 0 to 1;
  signal sample : entry_t;
  signal fraction : unsigned(9 downto 0);
  signal delta : unsigned(21 downto 0);
  signal base, inverse : unsigned(17 downto 0);
  signal products : products_t;
  signal length_product : unsigned(51 downto 0);
  signal length_half : unsigned(51 downto 0);
  type half_units_t is array (0 to 2) of unsigned(18 downto 0);
  signal unit_half : half_units_t;
  signal sign8 : std_logic_vector(2 downto 0);
begin
  valid_o <= valid(10);

  process(clk_i)
    variable peak : unsigned(46 downto 0);
    variable exponent : integer range -15 to 31;
    variable mantissa : unsigned(33 downto 0);
    variable idx : natural range 0 to 47;
    variable unit_component : signed(17 downto 0);
    variable length : unsigned(51 downto 0);
    variable shift : natural range 1 to 48;
  begin
    if rising_edge(clk_i) then
      valid <= valid_i & valid(0 to 9);
      if rst_i = '1' then valid <= (others => '0'); end if;

      for i in mag'range loop
        mag(i) <= unsigned(abs(signed(vector_i(47*i+46 downto 47*i))));
        signs(i) <= vector_i(47*i+46);
      end loop;

      -- OR has the same leading set bit as max, without two wide comparators.
      peak := mag(0) or mag(1) or mag(2);
      exponent := -15;
      for i in peak'high downto 0 loop
        if peak(i) = '1' then
          exponent := i - 15;
          exit;
        end if;
      end loop;
      align_exp <= exponent;
      align_mag <= mag;
      align_sign <= signs;
      for i in align_mag'range loop
        if align_exp >= 0 then
          token(1).m(i) <= resize(shift_right(align_mag(i), align_exp), 16);
        else
          token(1).m(i) <= shift_left(resize(align_mag(i), 16), -align_exp);
        end if;
      end loop;
      token(1).exponent <= align_exp;
      token(1).sign <= align_sign;
      token(2 to 7) <= token(1 to 6);

      for i in squares'range loop
        squares(i) <= token(1).m(i) * token(1).m(i);
      end loop;
      sum3 <= resize(squares(0), 34) + resize(squares(1), 34) + resize(squares(2), 34);
      mantissa := sum3;
      high4 <= 0;
      if sum3(33 downto 32) /= 0 then
        mantissa := shift_right(sum3, 2);
        high4 <= 1;
      end if;
      idx := 0;
      if mantissa >= shift_left(to_unsigned(1, 34), 30) then
        idx := to_integer(mantissa(31 downto 26)) - 16;
      end if;
      sample <= C_ROM(idx);
      fraction <= mantissa(25 downto 16);
      sum4 <= sum3;

      delta <= sample.slope * fraction;
      base <= sample.base;
      high5 <= high4;
      sum5 <= sum4;

      inverse <= base - resize(shift_right(delta + 512, 10), inverse'length);
      high6 <= high5;
      sum6 <= sum5;

      for i in products'range loop
        products(i) <= token(6).m(i) * inverse;
      end loop;
      length_product <= sum6 * inverse;
      high7 <= high6;

      for i in products'range loop
        if high7 = 0 then
          unit_half(i) <= products(i)(33 downto 15);
        else
          unit_half(i) <= '0' & products(i)(33 downto 16);
        end if;
        unit_component := signed(unit_half(i)(18 downto 1));
        if sign8(i) = '1' then
          -- -floor((half + 1)/2) = not floor(half/2) for an odd half.
          unit_component := not unit_component;
          if unit_half(i)(0) = '0' then unit_component := unit_component + 1; end if;
        elsif unit_half(i)(0) = '1' then
          unit_component := unit_component + 1;
        end if;
        unit_o(18*i+17 downto 18*i) <= std_logic_vector(unit_component);
      end loop;
      sign8 <= token(7).sign;
      shift := 32 + high7 - token(7).exponent;
      length_half <= shift_right(length_product, shift-1);
      length := shift_right(length_half, 1);
      if length_half(0) = '1' then length := length + 1; end if;
      if length(51 downto 47) /= 0 then
        length_o <= (others => '1');
      else
        length_o <= length(46 downto 0);
      end if;
    end if;
  end process;
end architecture;
