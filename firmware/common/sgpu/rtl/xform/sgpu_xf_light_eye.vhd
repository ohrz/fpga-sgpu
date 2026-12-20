-------------------------------------------------------------------------------
-- Prepare eye-space inputs for vertex lighting using affine ModelView.
-- Matrices are row-major Q16.16; normal matrix is the inverse transpose
-- prepared by the driver. ModelView is rounded once per row; the normal
-- matrix follows gl_light.c and rounds each product before summing.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_xf_pkg.all;

entity sgpu_xf_light_eye is
  port (
    clk_i, rst_i      : in std_logic;
    start_i          : in std_logic;
    normalize_i      : in std_logic;
    modelview_i      : in xf_s32_arr(0 to 11);
    normal_matrix_i  : in xf_s32_arr(0 to 8);
    vertex_i         : in xf_s32_arr(0 to 2);
    normal_i         : in xf_s32_arr(0 to 2);
    busy_o, done_o   : out std_logic;
    overflow_o      : out std_logic;
    vertex_o        : out std_logic_vector(95 downto 0);
    normal_o        : out std_logic_vector(140 downto 0)
  );
end entity sgpu_xf_light_eye;

architecture rtl of sgpu_xf_light_eye is
  type state_t is (S_IDLE, S_ISSUE, S_MULTIPLY, S_PRODUCT, S_ACCUM, S_ROW,
                   S_NORM_START, S_NORM_WAIT, S_DONE);
  constant C_MIN32 : signed(31 downto 0) := x"80000000";
  constant C_MAX32 : signed(31 downto 0) := x"7FFFFFFF";
  signal st : state_t := S_IDLE;
  signal normal_phase, normalize_r : boolean;
  signal row : natural range 0 to 2;
  signal col : natural range 0 to 3;
  signal sum : signed(65 downto 0);
  signal a, b : signed(31 downto 0);
  signal p : signed(63 downto 0);
  signal term : signed(65 downto 0);
  signal norm_in : std_logic_vector(140 downto 0);
  signal norm_unit : std_logic_vector(53 downto 0);
  signal norm_start, norm_done : std_logic;
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';
  norm_start <= '1' when st = S_NORM_START and normalize_r else '0';

  normalize : entity work.sgpu_xf_norm
    port map (clk_i, rst_i, norm_start, norm_in, open, norm_done, norm_unit, open);

  process(clk_i)
    variable rounded : signed(65 downto 0);
    variable p32 : signed(31 downto 0);
  begin
    if rising_edge(clk_i) then
      p <= a * b;
      case st is
        when S_IDLE =>
          if start_i = '1' then
            row <= 0;
            col <= 0;
            sum <= (others => '0');
            normal_phase <= false;
            normalize_r <= normalize_i = '1';
            overflow_o <= '0';
            st <= S_ISSUE;
          end if;
        when S_ISSUE =>
          if normal_phase then
            a <= normal_matrix_i(3*row+col);
            b <= normal_i(col);
          else
            a <= modelview_i(4*row+col);
            if col = 3 then
              b <= to_signed(65536, b'length);
            else
              b <= vertex_i(col);
            end if;
          end if;
          st <= S_MULTIPLY;
        when S_MULTIPLY =>
          st <= S_PRODUCT;
        when S_PRODUCT =>
          if normal_phase then
            term <= shift_right(resize(p, term'length) + 32768, 16);
          else
            term <= resize(p, term'length);
          end if;
          st <= S_ACCUM;
        when S_ACCUM =>
          sum <= sum + term;
          if col = 3 or (normal_phase and col = 2) then
            st <= S_ROW;
          else
            col <= col + 1;
            st <= S_ISSUE;
          end if;
        when S_ROW =>
          sum <= (others => '0');
          col <= 0;
          if normal_phase then
            if sum > resize(signed'(x"3FFFFFFFFFFF"), sum'length)
               or sum < -resize(signed'(x"3FFFFFFFFFFF"), sum'length) then
              overflow_o <= '1';
            end if;
            norm_in(47*row+46 downto 47*row) <= std_logic_vector(resize(sum, 47));
            if row = 2 then
              st <= S_NORM_START;
            else
              row <= row + 1;
              st <= S_ISSUE;
            end if;
          else
            rounded := shift_right(sum + 32768, 16);
            if rounded < C_MIN32 then
              p32 := C_MIN32;
            elsif rounded > C_MAX32 then
              p32 := C_MAX32;
            else
              p32 := resize(rounded, 32);
            end if;
            vertex_o(32*row+31 downto 32*row) <= std_logic_vector(p32);
            if row = 2 then
              row <= 0;
              normal_phase <= true;
            else
              row <= row + 1;
            end if;
            st <= S_ISSUE;
          end if;
        when S_NORM_START =>
          if normalize_r then
            st <= S_NORM_WAIT;
          else
            normal_o <= norm_in;
            st <= S_DONE;
          end if;
        when S_NORM_WAIT =>
          if norm_done = '1' then
            for k in 0 to 2 loop
              normal_o(47*k+46 downto 47*k) <= std_logic_vector(resize(signed(norm_unit(18*k+17 downto 18*k)), 47));
            end loop;
            st <= S_DONE;
          end if;
        when S_DONE =>
          st <= S_IDLE;
      end case;
      if rst_i = '1' then
        st <= S_IDLE;
      end if;
    end if;
  end process;
end architecture rtl;
