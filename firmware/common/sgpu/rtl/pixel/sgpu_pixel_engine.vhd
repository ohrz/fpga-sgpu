-------------------------------------------------------------------------------
-- Title      : Pixel engine of one channel
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_pixel_engine.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The pixel clock part of one channel (doc/ARCHITECTURE.md sections 5, 8.1
--   and 9). All signals are in the pixel clock domain.
--
--   Pipeline (latency 7 clocks in all modes, the sync signals have the same
--   delay as the data):
--     1  source select: input video, or the pattern generator in mode Pattern
--     2  sgpu_video_timing: x, y, line and frame start. Line buffer read
--     3  (output register of the line buffer RAM)
--     4  line buffer data (premultiplied ARGB), zero if the line is not shown
--     5-7  sgpu_blend, one lane for each pixel of the group
--
--   Line buffer banks: the bank changes at each line end, also across frames.
--   At the end of line y (eol), this engine reads and clears the bank of
--   line y completely. Then it sends a line event to the fill side:
--   ev_line_o = y + 2 (wraps at the line count of the last frame) and
--   ev_bank_o = the free bank. The fill side renders line y + 2 into this bank
--   and returns done_line_i with done_bank_i. Each bank has a tag: the last
--   done line of this bank. At the start of line y, the engine shows the
--   bank only if its tag = y and the mode is Overlay or Pattern. Else the
--   line has no overlay, and line_miss_o increments (Overlay and Pattern only,
--   from the third frame start). A change of the source (input video or
--   pattern generator) starts this count of frame starts again: the frame
--   after the change has a line count that does not agree with the line
--   events, and the next frame uses this wrong count for the events of its
--   last two lines(hardware test: 48 lines at each change).
--   The engine reads and clears each bank in all modes. Thus no bank keeps
--   old graphics.
--
--   The fill side stops a late line when the next line event comes. The line
--   starts one horizontal blank after this event. Thus the horizontal blank
--   must be longer than the line event crossing (cc_vector, 3 to 4 clocks of
--   the destination and 2 to 3 of the source domain): at least 16 pixel
--   clocks.
--
--   Status: at the start of each output frame, the engine gives one status
--   set with status_val_o: the measurements of sgpu_video_timing, the frame
--   counter, the line miss counter, and the CRC of the input and of the
--   output of the frame before.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_pixel_engine is
  generic (
    G_PPC      : positive := 1;
    G_X_BITS   : positive := 13;
    G_H_ACTIVE : positive := 1280;
    G_H_FP     : positive := 110;
    G_H_SYNC   : positive := 40;
    G_H_BP     : positive := 220;
    G_V_ACTIVE : positive := 720;
    G_V_FP     : positive := 5;
    G_V_SYNC   : positive := 5;
    G_V_BP     : positive := 20;
    G_DIAGNOSTICS : boolean := false;
    G_FOUR_LINES  : boolean := false
    );
  port (
    clk_i        : in  std_logic;
    rst_i        : in  std_logic;
    mode_i       : in  std_logic_vector(1 downto 0);
    pattern_i    : in  std_logic_vector(1 downto 0);
    -- video input and output
    in_de_i      : in  std_logic;
    in_hs_i      : in  std_logic;
    in_vs_i      : in  std_logic;
    in_data_i    : in  std_logic_vector(G_PPC*24-1 downto 0);
    out_de_o     : out std_logic;
    out_hs_o     : out std_logic;
    out_vs_o     : out std_logic;
    out_data_o   : out std_logic_vector(G_PPC*24-1 downto 0);
    -- line buffer, pixel port
    lb_en_o      : out std_logic;
    lb_bank_o    : out std_logic;
    lb_x_o       : out unsigned(G_X_BITS-1 downto 0);
    lb_q_i       : in  std_logic_vector(G_PPC*32-1 downto 0);
    -- line events to the fill side, done lines from the fill side
    ev_o         : out std_logic;
    ev_line_o    : out unsigned(G_X_BITS-1 downto 0);
    ev_bank_o    : out std_logic;
    done_val_i   : in  std_logic;
    done_line_i  : in  unsigned(G_X_BITS-1 downto 0);
    done_bank_i  : in  std_logic;
    done_bank_hi_i : in std_logic := '0';
    lb_bank_hi_o, ev_bank_hi_o : out std_logic := '0';
    -- status
    status_val_o : out std_logic;
    h_active_o   : out unsigned(G_X_BITS-1 downto 0);
    h_total_o    : out unsigned(15 downto 0);
    v_active_o   : out unsigned(G_X_BITS-1 downto 0);
    frame_clks_o : out unsigned(23 downto 0);
    frame_cnt_o  : out unsigned(31 downto 0);
    line_miss_o  : out unsigned(31 downto 0);
    crc_in_o     : out std_logic_vector(31 downto 0);
    crc_out_o    : out std_logic_vector(31 downto 0)
    );
end entity sgpu_pixel_engine;

architecture rtl of sgpu_pixel_engine is

  constant C_SIDE : positive := 4;      -- de, hs, vs, sof

  -- stage 1
  signal pg_de, pg_hs, pg_vs : std_logic;
  signal pg_data             : std_logic_vector(G_PPC*24-1 downto 0);
  signal de1, hs1, vs1       : std_logic := '0';
  signal data1               : std_logic_vector(G_PPC*24-1 downto 0) := (others => '0');
  -- stage 2
  signal de2, hs2, vs2, sol2, sof2, eol2 : std_logic;
  signal data2               : std_logic_vector(G_PPC*24-1 downto 0);
  signal x2, y2              : unsigned(G_X_BITS-1 downto 0);
  signal h_active, v_active  : unsigned(G_X_BITS-1 downto 0);
  signal h_total             : unsigned(15 downto 0);
  signal frame_clks          : unsigned(23 downto 0);
  -- stage 3
  signal de3, hs3, vs3, sof3, show3 : std_logic := '0';
  signal data3               : std_logic_vector(G_PPC*24-1 downto 0) := (others => '0');
  signal de4, hs4, vs4, sof4, show4 : std_logic := '0';
  signal data4               : std_logic_vector(G_PPC*24-1 downto 0) := (others => '0');
  -- output
  signal side_out            : std_logic_vector(C_SIDE-1 downto 0);
  signal data_out            : std_logic_vector(G_PPC*24-1 downto 0);
  signal sof_out_d           : std_logic := '0';

  signal bank        : unsigned(1 downto 0) := (others => '0');
  signal show_line   : std_logic := '0';
  signal show2       : std_logic;
  signal ovl_mode    : std_logic;
  type tag_t is array (0 to 3) of unsigned(G_X_BITS-1 downto 0);
  signal tag         : tag_t := (others => (others => '1'));
  signal armed       : unsigned(1 downto 0) := (others => '0');
  signal src_pat1    : std_logic := '0';  -- stage 1: the source is the pattern generator
  signal src_pat2    : std_logic := '0';
  signal miss_cnt    : unsigned(31 downto 0) := (others => '0');
  signal frame_cnt   : unsigned(31 downto 0) := (others => '0');
  signal ev_r        : std_logic := '0';
  signal ev_line_r   : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal ev_bank_r   : std_logic := '0';
  signal ev_bank_hi_r : std_logic := '0';
  signal crc_in, crc_out : std_logic_vector(31 downto 0);

begin

  -----------------------------------------------------------------------------
  -- stage 1: source select
  -----------------------------------------------------------------------------
  diagnostics_g : if G_DIAGNOSTICS generate
  pattern : entity work.sgpu_pattern_gen
    generic map (
      G_PPC      => G_PPC,
      G_H_ACTIVE => G_H_ACTIVE, G_H_FP => G_H_FP, G_H_SYNC => G_H_SYNC, G_H_BP => G_H_BP,
      G_V_ACTIVE => G_V_ACTIVE, G_V_FP => G_V_FP, G_V_SYNC => G_V_SYNC, G_V_BP => G_V_BP)
    port map (
      clk_i     => clk_i,
      rst_i     => rst_i,
      pattern_i => pattern_i,
      de_o      => pg_de,
      hs_o      => pg_hs,
      vs_o      => pg_vs,
      data_o    => pg_data);
  end generate diagnostics_g;

  src : process(clk_i)
  begin
    if rising_edge(clk_i) then
      src_pat1 <= '0';
      if G_DIAGNOSTICS and mode_i = C_MODE_PATTERN then
        src_pat1 <= '1';
        de1   <= pg_de;
        hs1   <= pg_hs;
        vs1   <= pg_vs;
        data1 <= pg_data;
      else
        de1   <= in_de_i;
        hs1   <= in_hs_i;
        vs1   <= in_vs_i;
        data1 <= in_data_i;
      end if;
    end if;
  end process src;

  -----------------------------------------------------------------------------
  -- stage 2: position, line buffer read, line events
  -----------------------------------------------------------------------------
  timing : entity work.sgpu_video_timing
    generic map (G_PPC => G_PPC, G_DATA_BITS => G_PPC*24, G_X_BITS => G_X_BITS)
    port map (
      clk_i        => clk_i,
      rst_i        => rst_i,
      de_i         => de1,
      hs_i         => hs1,
      vs_i         => vs1,
      data_i       => data1,
      de_o         => de2,
      hs_o         => hs2,
      vs_o         => vs2,
      data_o       => data2,
      x_o          => x2,
      y_o          => y2,
      sol_o        => sol2,
      sof_o        => sof2,
      eol_o        => eol2,
      h_active_o   => h_active,
      h_total_o    => h_total,
      v_active_o   => v_active,
      frame_clks_o => frame_clks);

  lb_en_o   <= de2;
  lb_bank_o <= bank(0);
  lb_bank_hi_o <= bank(1);
  lb_x_o    <= x2;

  ovl_mode <= '1' when mode_i = C_MODE_OVERLAY or (G_DIAGNOSTICS and mode_i = C_MODE_PATTERN) else '0';
  show2    <= ovl_mode when sol2 = '1' and tag(to_integer(bank)) = y2 else
              '0' when sol2 = '1' else
              show_line;

  ctl : process(clk_i)
    variable nxt : unsigned(G_X_BITS downto 0);
  begin
    if rising_edge(clk_i) then
      ev_r <= '0';
      if done_val_i = '1' then
        tag(to_integer(unsigned'(done_bank_hi_i & done_bank_i))) <= done_line_i;
      end if;
      if sol2 = '1' then
        show_line <= show2;
        if ovl_mode = '1' and show2 = '0' and armed = 3 then
          miss_cnt <= miss_cnt + 1;
        end if;
      end if;
      if sof2 = '1' then
        frame_cnt <= frame_cnt + 1;
        if armed /= 3 then
          armed <= armed + 1;
        end if;
      end if;
      src_pat2 <= src_pat1;
      if src_pat2 /= src_pat1 then
        armed <= (others => '0');
      end if;
      if eol2 = '1' then
        nxt := resize(y2, G_X_BITS+1) + 2 + 2*boolean'pos(G_FOUR_LINES);
        if v_active /= 0 and nxt >= v_active then
          nxt := nxt - v_active;
        end if;
        ev_r      <= '1';
        ev_line_r <= nxt(G_X_BITS-1 downto 0);
        ev_bank_r <= bank(0);
        ev_bank_hi_r <= bank(1);
        if G_FOUR_LINES then
          tag(to_integer(bank)) <= (others => '1');
          bank <= bank + 1;
        else
          bank(0) <= not bank(0);
        end if;
      end if;
      -- stage 3 registers
      de3   <= de2;
      hs3   <= hs2;
      vs3   <= vs2;
      sof3  <= sof2;
      data3 <= data2;
      show3 <= show2;
      -- stage 4 registers (the line buffer data comes two clocks after the read)
      de4   <= de3;
      hs4   <= hs3;
      vs4   <= vs3;
      sof4  <= sof3;
      data4 <= data3;
      show4 <= show3;
      if rst_i = '1' then
        bank      <= (others => '0');
        show_line <= '0';
        tag       <= (others => (others => '1'));
        armed     <= (others => '0');
        ev_r      <= '0';
      end if;
    end if;
  end process ctl;

  ev_o      <= ev_r;
  ev_line_o <= ev_line_r;
  ev_bank_o <= ev_bank_r;
  ev_bank_hi_o <= ev_bank_hi_r;

  -----------------------------------------------------------------------------
  -- stages 5 to 7: blend
  -----------------------------------------------------------------------------
  lanes : for j in 0 to G_PPC-1 generate
    signal ovl : argb_t;
  begin
    ovl <= lb_q_i(j*32+31 downto j*32) when show4 = '1' else (others => '0');

    lane0 : if j = 0 generate
      blend : entity work.sgpu_blend
        generic map (G_SIDE_BITS => C_SIDE)
        port map (
          clk_i  => clk_i,
          ovl_i  => ovl,
          vid_i  => data4(23 downto 0),
          side_i => sof4 & vs4 & hs4 & de4,
          vid_o  => data_out(23 downto 0),
          side_o => side_out);
    else generate
      blend : entity work.sgpu_blend
        generic map (G_SIDE_BITS => 1)
        port map (
          clk_i  => clk_i,
          ovl_i  => ovl,
          vid_i  => data4(j*24+23 downto j*24),
          side_i => "0",
          vid_o  => data_out(j*24+23 downto j*24),
          side_o => open);
    end generate lane0;
  end generate lanes;

  out_de_o   <= side_out(0);
  out_hs_o   <= side_out(1);
  out_vs_o   <= side_out(2);
  out_data_o <= data_out;

  -----------------------------------------------------------------------------
  -- CRC and status
  -----------------------------------------------------------------------------
  crc_in_g : if G_DIAGNOSTICS generate
  crc_i : entity work.sgpu_crc32
    generic map (G_PPC => G_PPC)
    port map (clk_i => clk_i, rst_i => rst_i, de_i => de2, sof_i => sof2,
              data_i => data2, crc_o => crc_in);
  else generate
    crc_in <= (others => '0');
  end generate crc_in_g;

  crc_o : entity work.sgpu_crc32
    generic map (G_PPC => G_PPC)
    port map (clk_i => clk_i, rst_i => rst_i, de_i => side_out(0), sof_i => side_out(3),
              data_i => data_out, crc_o => crc_out);

  stat : process(clk_i)
  begin
    if rising_edge(clk_i) then
      sof_out_d <= side_out(0) and side_out(3);
    end if;
  end process stat;

  status_val_o <= sof_out_d;
  h_active_o   <= h_active;
  h_total_o    <= h_total;
  v_active_o   <= v_active;
  frame_clks_o <= frame_clks;
  frame_cnt_o  <= frame_cnt;
  line_miss_o  <= miss_cnt;
  crc_in_o     <= crc_in;
  crc_out_o    <= crc_out;

end architecture rtl;
