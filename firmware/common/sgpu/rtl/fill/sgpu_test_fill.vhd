-------------------------------------------------------------------------------
-- Title      : Test fill (register rectangles)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_test_fill.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The fill side (doc/ARCHITECTURE.md section 5). It writes
--   up to G_NUM_RECT rectangles from registers into the line buffer. Display lists
--   use the list fetcher, the line walker and the fill unit in its place.
--   The line buffer port is the same.
--
--   For each line event (line n, bank b), the entity writes each enabled
--   rectangle k with y0(k) <= n < y1(k) in the order k = 0, 1, ... into bank
--   b: the pixels x0(k) <= x < x1(k), clipped at width_i (0: G_MAX_WIDTH).
--   It writes one word (G_FILL_W pixels) in each clock, with a lane mask at
--   the two ends. The write replaces the old pixel (no blend). Thus a
--   rectangle with a higher number is on top. Then the entity sends done_o
--   with done_line_o = n and done_bank_o = b.
--
--   Frame synchronous update: the entity copies the rectangle inputs into
--   shadow registers at the first line event of a frame: line 0, or a line
--   number less than the line number of the last event (after a change of
--   the source, the pixel side can skip line 0 for one or two frames). All
--   lines of a frame use the same rectangles, also if the CPU writes the
--   registers during the frame (no tearing).
--
--   If a new line event comes before the end of a line, the entity stops
--   the line (no done_o), increments abort_o and starts the new line.
--   max_clks_o is the maximum number of clocks from a line event to done_o.
--   clear_i sets abort_o and max_clks_o to zero.
--
--   Rectangle k in the vectors: x0 = rect_x_i(k*32+12 .. k*32),
--   x1 = rect_x_i(k*32+28 .. k*32+16), y0 and y1 in rect_y_i in the same way,
--   color (ARGB8888 premultiplied) = rect_color_i(k*32+31 .. k*32),
--   enable = rect_en_i(k).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_test_fill is
  generic (
    G_FILL_W    : positive := 4;
    G_MAX_WIDTH : positive := 1280;
    G_X_BITS    : positive := 13;
    G_NUM_RECT  : positive := 4
    );
  port (
    clk_i        : in  std_logic;
    rst_i        : in  std_logic;
    ev_i         : in  std_logic;
    ev_line_i    : in  unsigned(G_X_BITS-1 downto 0);
    ev_bank_i    : in  std_logic;
    width_i      : in  unsigned(G_X_BITS-1 downto 0);
    rect_x_i     : in  std_logic_vector(G_NUM_RECT*32-1 downto 0);
    rect_y_i     : in  std_logic_vector(G_NUM_RECT*32-1 downto 0);
    rect_color_i : in  std_logic_vector(G_NUM_RECT*32-1 downto 0);
    rect_en_i    : in  std_logic_vector(G_NUM_RECT-1 downto 0);
    done_o       : out std_logic;
    done_line_o  : out unsigned(G_X_BITS-1 downto 0);
    done_bank_o  : out std_logic;
    clear_i      : in  std_logic;
    abort_o      : out unsigned(31 downto 0);
    max_clks_o   : out unsigned(15 downto 0);
    -- line buffer, fill port
    lb_en_o      : out std_logic;
    lb_we_o      : out std_logic;
    lb_bank_o    : out std_logic;
    lb_word_o    : out unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    lb_mask_o    : out std_logic_vector(G_FILL_W-1 downto 0);
    lb_data_o    : out std_logic_vector(G_FILL_W*32-1 downto 0)
    );
end entity sgpu_test_fill;

architecture rtl of sgpu_test_fill is

  constant C_WORD_BITS : natural := f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W);

  type state_t is (S_IDLE, S_SELECT, S_CLIP, S_TEST, S_WRITE, S_DONE);
  signal state    : state_t := S_IDLE;
  signal line     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal bank     : std_logic := '0';
  signal k        : natural range 0 to G_NUM_RECT := 0;
  signal x0, x1   : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal word     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal last     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal color    : argb_t := (others => '0');
  signal lim      : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal sx0, sx1, sy0, sy1 : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal scolor   : argb_t := (others => '0');
  signal sen      : std_logic := '0';
  -- shadow registers, copied at the line event of line 0
  signal sh_x, sh_y, sh_color : std_logic_vector(G_NUM_RECT*32-1 downto 0) := (others => '0');
  signal sh_en    : std_logic_vector(G_NUM_RECT-1 downto 0) := (others => '0');
  signal ev_last  : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal xe_r     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal hit_r    : std_logic := '0';
  signal clks     : unsigned(15 downto 0) := (others => '0');
  signal abort_r  : unsigned(31 downto 0) := (others => '0');
  signal max_r    : unsigned(15 downto 0) := (others => '0');
  signal done_r   : std_logic := '0';
  signal dline_r  : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal bank_r   : std_logic := '0';
  signal dbank_r  : std_logic := '0';
  signal en_r     : std_logic := '0';
  signal mask_r   : std_logic_vector(G_FILL_W-1 downto 0) := (others => '0');
  signal word_r   : unsigned(C_WORD_BITS-1 downto 0) := (others => '0');
  signal data_r   : std_logic_vector(G_FILL_W*32-1 downto 0) := (others => '0');

  function fld(v : std_logic_vector; k, lo : natural) return unsigned is
  begin
    return unsigned(v(k*32+lo+G_X_BITS-1 downto k*32+lo));
  end function fld;

begin

  proc : process(clk_i)
    variable px  : unsigned(G_X_BITS-1 downto 0);
  begin
    if rising_edge(clk_i) then
      done_r <= '0';
      en_r   <= '0';
      if state /= S_IDLE then
        clks <= clks + 1;
      end if;

      case state is
        when S_IDLE =>
          null;

        -- three clocks for each rectangle: select its fields, clip, test
        when S_SELECT =>
          if k = G_NUM_RECT then
            state <= S_DONE;
          else
            sx0    <= fld(sh_x, k, 0);
            sx1    <= fld(sh_x, k, 16);
            sy0    <= fld(sh_y, k, 0);
            sy1    <= fld(sh_y, k, 16);
            scolor <= sh_color(k*32+31 downto k*32);
            sen    <= sh_en(k);
            k      <= k + 1;
            state  <= S_CLIP;
          end if;

        when S_CLIP =>
          if sx1 > lim then
            xe_r <= lim;
          else
            xe_r <= sx1;
          end if;
          if sen = '1' and sy0 <= line and line < sy1 then
            hit_r <= '1';
          else
            hit_r <= '0';
          end if;
          state <= S_TEST;

        when S_TEST =>
          state <= S_SELECT;
          if hit_r = '1' and sx0 < xe_r then
            x0    <= sx0;
            x1    <= xe_r;
            word  <= sx0 / G_FILL_W;
            last  <= (xe_r - 1) / G_FILL_W;
            color <= scolor;
            state <= S_WRITE;
          end if;

        when S_WRITE =>
          en_r   <= '1';
          bank_r <= bank;
          word_r <= resize(word, C_WORD_BITS);
          for l in 0 to G_FILL_W-1 loop
            px := resize(word * G_FILL_W + l, G_X_BITS);
            if px >= x0 and px < x1 then
              mask_r(l) <= '1';
            else
              mask_r(l) <= '0';
            end if;
            data_r(l*32+31 downto l*32) <= color;
          end loop;
          if word = last then
            state <= S_SELECT;
          end if;
          word <= word + 1;

        when S_DONE =>
          done_r  <= '1';
          dline_r <= line;
          dbank_r <= bank;
          if clks > max_r then
            max_r <= clks;
          end if;
          state <= S_IDLE;
      end case;

      if ev_i = '1' then
        if state /= S_IDLE and state /= S_DONE then
          abort_r <= abort_r + 1;
        end if;
        line  <= ev_line_i;
        bank  <= ev_bank_i;
        ev_last <= ev_line_i;
        if ev_line_i = 0 or ev_line_i < ev_last then
          sh_x     <= rect_x_i;
          sh_y     <= rect_y_i;
          sh_color <= rect_color_i;
          sh_en    <= rect_en_i;
        end if;
        k     <= 0;
        clks  <= to_unsigned(1, clks'length);
        state <= S_SELECT;
        if width_i = 0 or width_i > G_MAX_WIDTH then
          lim <= to_unsigned(G_MAX_WIDTH, G_X_BITS);
        else
          lim <= width_i;
        end if;
      end if;

      if clear_i = '1' then
        abort_r <= (others => '0');
        max_r   <= (others => '0');
      end if;
      if rst_i = '1' then
        state  <= S_IDLE;
        done_r <= '0';
        en_r   <= '0';
        sh_en  <= (others => '0');
      end if;
    end if;
  end process proc;

  done_o      <= done_r;
  done_line_o <= dline_r;
  done_bank_o <= dbank_r;
  abort_o     <= abort_r;
  max_clks_o  <= max_r;
  lb_en_o     <= en_r;
  lb_we_o     <= '1';
  lb_bank_o   <= bank_r;
  lb_word_o   <= word_r;
  lb_mask_o   <= mask_r;
  lb_data_o   <= data_r;

end architecture rtl;
