-------------------------------------------------------------------------------
-- Title      : Position and measurement of a video stream
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_video_timing.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   One register stage for the video stream. The outputs have the position
--   of the active pixels (doc/ARCHITECTURE.md section 5):
--     x_o    pixel number of pixel 0 of the group (G_PPC pixels each clock)
--     y_o    line number in the frame
--     sol_o  first group of a line, sof_o first group of a frame
--     eol_o  one clock after the last group of a line (de_o is 0), y_o is
--            still the number of this line
--   The polarity of hs and vs is not important: a change of vs in either
--   direction marks the vertical blank, and the next line is line 0.
--
--   Measurements, updated at each line start or frame start:
--     h_active_o    pixels in the last line
--     h_total_o     clocks from line start to line start (two lines of the
--                   same frame)
--     v_active_o    lines in the last frame
--     frame_clks_o  clocks from frame start to frame start
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_video_timing is
  generic (
    G_PPC       : positive := 1;
    G_DATA_BITS : positive := 24;
    G_X_BITS    : positive := 13
    );
  port (
    clk_i        : in  std_logic;
    rst_i        : in  std_logic;
    de_i         : in  std_logic;
    hs_i         : in  std_logic;
    vs_i         : in  std_logic;
    data_i       : in  std_logic_vector(G_DATA_BITS-1 downto 0);
    de_o         : out std_logic;
    hs_o         : out std_logic;
    vs_o         : out std_logic;
    data_o       : out std_logic_vector(G_DATA_BITS-1 downto 0);
    x_o          : out unsigned(G_X_BITS-1 downto 0);
    y_o          : out unsigned(G_X_BITS-1 downto 0);
    sol_o        : out std_logic;
    sof_o        : out std_logic;
    eol_o        : out std_logic;
    h_active_o   : out unsigned(G_X_BITS-1 downto 0);
    h_total_o    : out unsigned(15 downto 0);
    v_active_o   : out unsigned(G_X_BITS-1 downto 0);
    frame_clks_o : out unsigned(23 downto 0)
    );
end entity sgpu_video_timing;

architecture rtl of sgpu_video_timing is
  signal de_d, vs_d   : std_logic := '0';
  signal vs_seen      : std_logic := '0';
  signal x_r, y_r     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal de_r, hs_r, vs_r, sol_r, sof_r, eol_r : std_logic := '0';
  signal data_r       : std_logic_vector(G_DATA_BITS-1 downto 0) := (others => '0');
  signal h_cnt        : unsigned(15 downto 0) := (others => '0');
  signal f_cnt        : unsigned(23 downto 0) := (others => '0');
  signal h_active_r   : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal h_total_r    : unsigned(15 downto 0) := (others => '0');
  signal v_active_r   : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal frame_clks_r : unsigned(23 downto 0) := (others => '0');
begin

  proc : process(clk_i)
  begin
    if rising_edge(clk_i) then
      de_d   <= de_i;
      vs_d   <= vs_i;
      de_r   <= de_i;
      hs_r   <= hs_i;
      vs_r   <= vs_i;
      data_r <= data_i;
      sol_r  <= '0';
      sof_r  <= '0';
      eol_r  <= de_d and not de_i;
      h_cnt  <= h_cnt + 1;
      f_cnt  <= f_cnt + 1;
      if vs_i /= vs_d then
        vs_seen <= '1';
      end if;
      if de_i = '1' then
        if de_d = '0' then              -- line start
          sol_r     <= '1';
          x_r   <= (others => '0');
          h_cnt <= (others => '0');
          if vs_seen = '0' then
            h_total_r <= h_cnt + 1;
          end if;
          if vs_seen = '1' then         -- frame start
            sof_r        <= '1';
            vs_seen      <= '0';
            y_r          <= (others => '0');
            v_active_r   <= y_r + 1;
            frame_clks_r <= f_cnt + 1;
            f_cnt        <= (others => '0');
          else
            y_r <= y_r + 1;
          end if;
        else
          x_r <= x_r + G_PPC;
        end if;
      elsif de_d = '1' then             -- line end
        h_active_r <= x_r + G_PPC;
      end if;
      if rst_i = '1' then
        vs_seen <= '0';
        de_r    <= '0';
        sol_r   <= '0';
        sof_r   <= '0';
        eol_r   <= '0';
      end if;
    end if;
  end process proc;

  de_o         <= de_r;
  hs_o         <= hs_r;
  vs_o         <= vs_r;
  data_o       <= data_r;
  x_o          <= x_r;
  y_o          <= y_r;
  sol_o        <= sol_r;
  sof_o        <= sof_r;
  eol_o        <= eol_r;
  h_active_o   <= h_active_r;
  h_total_o    <= h_total_r;
  v_active_o   <= v_active_r;
  frame_clks_o <= frame_clks_r;

end architecture rtl;
