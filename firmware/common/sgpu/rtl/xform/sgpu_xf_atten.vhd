-------------------------------------------------------------------------------
-- Positional-light attenuation in Q16.16, matching sgl_light_full.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_atten is
  port (
    clk_i, rst_i  : in std_logic;
    start_i       : in std_logic;
    distance_i    : in unsigned(32 downto 0);
    k0_i, k1_i, k2_i : in unsigned(30 downto 0);
    busy_o, done_o : out std_logic;
    attenuation_o : out unsigned(24 downto 0)
  );
end entity sgpu_xf_atten;

architecture rtl of sgpu_xf_atten is
  type state_t is (S_IDLE, S_SQUARE, S_SQUARE_R, S_LINEAR, S_LINEAR_R, S_QUADRATIC,
                   S_QUADRATIC_R, S_DEN, S_DIV, S_WAIT, S_DONE);
  signal st : state_t := S_IDLE;
  signal distance : unsigned(32 downto 0);
  signal k0, k1, k2 : unsigned(30 downto 0);
  signal sq, a : unsigned(49 downto 0);
  signal b : unsigned(32 downto 0);
  signal p : unsigned(82 downto 0);
  signal lin, quad : unsigned(66 downto 0);
  signal den : unsigned(67 downto 0);
  signal num, q : unsigned(33 downto 0);
  signal div_busy, div_start : std_logic;
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';
  div_start <= '1' when st = S_DIV else '0';

  div : entity work.sgpu_div_r4
    generic map (G_NUM_BITS => 34, G_DEN_BITS => 34)
    port map (clk_i => clk_i, start_i => div_start, num_i => num, den_i => den(33 downto 0),
              busy_o => div_busy, q_o => q, r_o => open);

  atten_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      p <= a * b;
      case st is
        when S_IDLE =>
          if start_i = '1' then
            distance <= distance_i;
            k0 <= k0_i;
            k1 <= k1_i;
            k2 <= k2_i;
            a <= resize(distance_i, a'length);
            b <= distance_i;
            st <= S_SQUARE;
          end if;
        when S_SQUARE =>
          a <= resize(distance, a'length);
          b <= resize(k1, b'length);
          st <= S_SQUARE_R;
        when S_SQUARE_R =>
          sq <= resize(shift_right(p + 32768, 16), sq'length);
          st <= S_LINEAR;
        when S_LINEAR =>
          lin <= resize(shift_right(p + 32768, 16), lin'length);
          a <= sq;
          b <= resize(k2, b'length);
          st <= S_LINEAR_R;
        when S_LINEAR_R =>
          st <= S_QUADRATIC;
        when S_QUADRATIC =>
          quad <= resize(shift_right(p + 32768, 16), quad'length);
          st <= S_QUADRATIC_R;
        when S_QUADRATIC_R =>
          den <= resize(k0, den'length) + lin + quad;
          st <= S_DEN;
        when S_DEN =>
          if den <= 256 then
            attenuation_o <= to_unsigned(2**24, attenuation_o'length);
            st <= S_DONE;
          elsif den(den'high downto 33) /= 0 then
            -- Distance is out of fixed-point range except for the exact half tie.
            attenuation_o <= (0 => '1', others => '0') when den = shift_left(to_unsigned(1, den'length), 33)
                             else (others => '0');
            st <= S_DONE;
          else
            num <= shift_left(to_unsigned(1, num'length), 32) + resize(shift_right(den, 1), num'length);
            st <= S_DIV;
          end if;
        when S_DIV =>
          st <= S_WAIT;
        when S_WAIT =>
          if div_busy = '0' then
            attenuation_o <= q(attenuation_o'range);
            st <= S_DONE;
          end if;
        when S_DONE =>
          st <= S_IDLE;
      end case;
      if rst_i = '1' then
        st <= S_IDLE;
      end if;
    end if;
  end process atten_p;
end architecture rtl;
