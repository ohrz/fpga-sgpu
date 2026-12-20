-------------------------------------------------------------------------------
-- RGB contribution from one light. All material and light color inputs
-- use Q1.16 in [0, 1]; the output is unclamped Q16.16 for accumulation.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_light_rgb is
  port (
    clk_i, rst_i      : in std_logic;
    start_i          : in std_logic;
    ambient_material_i, diffuse_material_i : in std_logic_vector(50 downto 0);
    ambient_light_i, diffuse_light_i : in std_logic_vector(50 downto 0);
    specular_product_i : in std_logic_vector(50 downto 0);
    diffuse_i        : in unsigned(47 downto 0);
    specular_i, spot_i : in unsigned(16 downto 0);
    attenuation_i    : in unsigned(24 downto 0);
    busy_o, done_o   : out std_logic;
    rgb_o            : out std_logic_vector(3*60-1 downto 0)
  );
end entity sgpu_xf_light_rgb;

architecture rtl of sgpu_xf_light_rgb is
  type state_t is (S_IDLE, S_ISSUE, S_MULTIPLY, S_ROUND, S_RESULT, S_DONE);
  type term_t is (T_WEIGHT, T_AMBIENT, T_DIFFUSE_PRODUCT, T_DIFFUSE, T_SPECULAR, T_COLOR);
  signal st : state_t := S_IDLE;
  signal term : term_t;
  signal am, dm, al, dl, sp : std_logic_vector(50 downto 0);
  signal lambert : unsigned(47 downto 0);
  signal shine, spot : unsigned(16 downto 0);
  signal atten, weight : unsigned(24 downto 0);
  signal channel : natural range 0 to 2;
  signal a : unsigned(51 downto 0);
  signal b : unsigned(24 downto 0);
  signal p : unsigned(76 downto 0);
  signal scaled : unsigned(60 downto 0);
  signal sum : unsigned(51 downto 0);
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';

  rgb_p : process(clk_i)
    variable lo : natural;
  begin
    if rising_edge(clk_i) then
      p <= a * b;
      case st is
        when S_IDLE =>
          if start_i = '1' then
            am <= ambient_material_i;
            dm <= diffuse_material_i;
            al <= ambient_light_i;
            dl <= diffuse_light_i;
            sp <= specular_product_i;
            lambert <= diffuse_i;
            shine <= specular_i;
            spot <= spot_i;
            atten <= attenuation_i;
            channel <= 0;
            term <= T_WEIGHT;
            st <= S_ISSUE;
          end if;
        when S_ISSUE =>
          lo := 17*channel;
          case term is
            when T_WEIGHT =>
              a <= resize(spot, a'length);
              b <= atten;
            when T_AMBIENT =>
              a <= resize(unsigned(am(lo+16 downto lo)), a'length);
              b <= resize(unsigned(al(lo+16 downto lo)), b'length);
            when T_DIFFUSE_PRODUCT =>
              a <= resize(unsigned(dm(lo+16 downto lo)), a'length);
              b <= resize(unsigned(dl(lo+16 downto lo)), b'length);
            when T_DIFFUSE =>
              a <= resize(lambert, a'length);
              -- The preceding term supplies b = m16(material diffuse, light diffuse).
            when T_SPECULAR =>
              a <= resize(shine, a'length);
              b <= resize(unsigned(sp(lo+16 downto lo)), b'length);
            when T_COLOR =>
              a <= sum;
              b <= weight;
          end case;
          st <= S_MULTIPLY;
        when S_MULTIPLY =>
          st <= S_ROUND;
        when S_ROUND =>
          scaled <= p(76 downto 16);
          if p(15) = '1' then
            scaled <= p(76 downto 16) + 1;
          end if;
          st <= S_RESULT;
        when S_RESULT =>
          case term is
            when T_WEIGHT =>
              weight <= resize(scaled, weight'length);
            when T_AMBIENT =>
              sum <= resize(scaled, sum'length);
            when T_DIFFUSE_PRODUCT =>
              b <= resize(scaled, b'length);
            when T_DIFFUSE | T_SPECULAR =>
              sum <= sum + resize(scaled, sum'length);
            when T_COLOR =>
              rgb_o(60*channel+59 downto 60*channel) <= std_logic_vector(scaled(59 downto 0));
          end case;
          if term = T_COLOR then
            term <= T_AMBIENT;
            if channel = 2 then
              st <= S_DONE;
            else
              channel <= channel + 1;
              st <= S_ISSUE;
            end if;
          else
            term <= term_t'succ(term);
            st <= S_ISSUE;
          end if;
        when S_DONE =>
          st <= S_IDLE;
      end case;
      if rst_i = '1' then
        st <= S_IDLE;
      end if;
    end if;
  end process rgb_p;
end architecture rtl;
