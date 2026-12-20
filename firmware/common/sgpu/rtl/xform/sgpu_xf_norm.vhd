-------------------------------------------------------------------------------
-- Fixed-point vector length and normalization for the extended light path.
-- Matches the scaling, integer square root and half-away division of norm3.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_norm is
  port (
    clk_i, rst_i : in std_logic;
    start_i      : in std_logic;
    vector_i     : in std_logic_vector(3*47-1 downto 0); -- signed Q16.16 components
    busy_o       : out std_logic;
    done_o       : out std_logic;
    unit_o       : out std_logic_vector(3*18-1 downto 0);
    length_o     : out unsigned(46 downto 0)
  );
end entity sgpu_xf_norm;

architecture rtl of sgpu_xf_norm is
  type state_t is (S_IDLE, S_ABS, S_MAX, S_SHIFT, S_SCALE, S_SQUARE, S_MUL, S_ADD,
                   S_ROOT, S_NUM, S_DIV, S_WAIT, S_DONE);
  type input_t is array (0 to 2) of signed(46 downto 0);
  type abs_t is array (0 to 2) of unsigned(46 downto 0);
  type work_t is array (0 to 2) of signed(31 downto 0);
  signal st : state_t := S_IDLE;
  signal inputs : input_t;
  signal magnitude : abs_t;
  signal max_abs : unsigned(46 downto 0);
  signal shift : natural range 0 to 17;
  signal scaled : work_t;
  signal component_idx : natural range 0 to 2;
  signal square_operand : signed(31 downto 0);
  signal square : signed(63 downto 0);
  signal radicand : unsigned(63 downto 0);
  signal rem_root : unsigned(33 downto 0);
  signal root : unsigned(31 downto 0);
  signal steps : natural range 0 to 31;
  signal numerator, quotient : unsigned(47 downto 0);
  signal div_busy, div_start : std_logic;
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';
  div_start <= '1' when st = S_DIV else '0';

  div : entity work.sgpu_div_r4
    generic map (G_NUM_BITS => 48, G_DEN_BITS => 32)
    port map (clk_i => clk_i, start_i => div_start, num_i => numerator, den_i => root,
              busy_o => div_busy, q_o => quotient, r_o => open);

  norm_p : process(clk_i)
    variable n : natural range 0 to 17;
    variable remainder, trial : unsigned(33 downto 0);
    variable next_root : unsigned(31 downto 0);
    variable unit_component : signed(17 downto 0);
    variable operand : signed(31 downto 0);
  begin
    if rising_edge(clk_i) then
      operand := scaled(component_idx);
      square_operand <= operand;
      square <= square_operand * square_operand;
      case st is
        when S_IDLE =>
          if start_i = '1' then
            for i in inputs'range loop
              inputs(i) <= signed(vector_i(47*i+46 downto 47*i));
            end loop;
            st <= S_ABS;
          end if;
        when S_ABS =>
          for i in inputs'range loop
            magnitude(i) <= unsigned(abs(inputs(i)));
          end loop;
          st <= S_MAX;
        when S_MAX =>
          max_abs <= maximum(maximum(magnitude(0), magnitude(1)), magnitude(2));
          st <= S_SHIFT;
        when S_SHIFT =>
          n := 0;
          for i in 46 downto 31 loop
            if max_abs(i) = '1' then
              n := i-30;
              exit;
            end if;
          end loop;
          if shift_right(max_abs, n) > 2**30 then
            n := n + 1;
          end if;
          shift <= n;
          st <= S_SCALE;
        when S_SCALE =>
          for i in inputs'range loop
            scaled(i) <= resize(shift_right(inputs(i), shift), 32);
          end loop;
          component_idx <= 0;
          radicand <= (others => '0');
          st <= S_SQUARE;
        when S_SQUARE =>
          st <= S_MUL;
        when S_MUL =>
          st <= S_ADD;
        when S_ADD =>
          radicand <= radicand + unsigned(square);
          if component_idx = 2 then
            rem_root <= (others => '0');
            root <= (others => '0');
            steps <= 31;
            st <= S_ROOT;
          else
            component_idx <= component_idx + 1;
            st <= S_SQUARE;
          end if;
        when S_ROOT =>
          remainder := rem_root(31 downto 0) & radicand(63 downto 62);
          trial := root & "01";
          next_root := shift_left(root, 1);
          if remainder >= trial then
            remainder := remainder - trial;
            next_root(0) := '1';
          end if;
          rem_root <= remainder;
          root <= next_root;
          radicand <= shift_left(radicand, 2);
          if steps = 0 then
            length_o <= shift_left(resize(next_root, length_o'length), shift);
            component_idx <= 0;
            if next_root = 0 then
              unit_o <= (others => '0');
              st <= S_DONE;
            else
              st <= S_NUM;
            end if;
          else
            steps <= steps - 1;
          end if;
        when S_NUM =>
          numerator <= shift_left(resize(unsigned(abs(operand)), numerator'length), 16)
                       + resize(shift_right(root, 1), numerator'length);
          st <= S_DIV;
        when S_DIV =>
          st <= S_WAIT;
        when S_WAIT =>
          if div_busy = '0' then
            unit_component := signed(quotient(17 downto 0));
            if operand < 0 then
              unit_component := -unit_component;
            end if;
            unit_o(18*component_idx+17 downto 18*component_idx) <= std_logic_vector(unit_component);
            if component_idx = 2 then
              st <= S_DONE;
            else
              component_idx <= component_idx + 1;
              st <= S_NUM;
            end if;
          end if;
        when S_DONE =>
          st <= S_IDLE;
      end case;
      if rst_i = '1' then
        st <= S_IDLE;
      end if;
    end if;
  end process norm_p;
end architecture rtl;
