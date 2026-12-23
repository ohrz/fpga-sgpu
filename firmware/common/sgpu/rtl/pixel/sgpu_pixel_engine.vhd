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
    G_FOUR_LINES  : boolean := false;
    G_WRITE_BACK  : boolean := false     -- see sgpu_write_back.vhd (needs G_FOUR_LINES, G_PPC = 1)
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
    crc_out_o    : out std_logic_vector(31 downto 0);
    -- write-back (G_WRITE_BACK). wb_en_i, wb_pend_i, wb_ack_i and wb_scan_i are levels of the core clock
    wb_en_i      : in  std_logic := '0';  -- write-back requested
    wb_pend_i    : in  std_logic := '0';  -- a new list waits for the frame start
    wb_ack_i     : in  std_logic := '0';  -- equal to wb_eof_o: the writer is free
    wb_scan_i    : in  std_logic := '0';  -- the frame buffer reader has the last written picture
    ev_ready_i   : in  std_logic := '1';  -- the crossing of ev_o is free
    wb_strip_i   : in  std_logic_vector(9 downto 0) := (others => '0');  -- (core clock) strips of the next picture:
                                          -- 9:6 number (0, 1: none), 5:0 width in units of 32 pixels
    wb_strip_o   : out std_logic_vector(9 downto 0);   -- of this picture, stable from its start to wb_ack_i (0: none)
    lb_pair_o    : out std_logic;         -- read the pixels x and x+1
    wb_we_o      : out std_logic;         -- a pair is at the output of the line buffer
    wb_room_i    : in  std_logic := '1';
    wb_eof_o     : out std_logic;         -- changes at the end of a picture
    wb_dir_o     : out std_logic          -- direct mode, a picture that waits for the display is too old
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

  -- write-back (constants of the direct mode without G_WRITE_BACK)
  --   W_DIRECT  the lines go to the video output
  --   W_TEE     as W_DIRECT, the frame also goes to the memory: the picture for the change
  --   W_SHOW    as W_DIRECT, until the frame buffer reader has this picture
  --   W_DRAIN   one frame without overlay and line events: the line buffer becomes empty
  --   W_RUN     write-back: the reader below requests and reads the lines at its own rate
  --   W_BACK    the line events of W_DIRECT start with the next line 0
  type wb_state_t is (W_DIRECT, W_TEE, W_SHOW, W_DRAIN, W_RUN, W_BACK);
  signal wst         : wb_state_t := W_DIRECT;
  signal show_en     : std_logic := '1';   -- register of show_ok
  signal show_ok     : std_logic;          -- the overlay of this frame is on
  signal events_on   : std_logic;          -- line events of the video position
  signal en_p, pend_p, ack_p, scan_p : std_logic;
  signal rd_hit, act_d : std_logic := '0';  -- W_RUN: the line rd_y is in its bank (one clock later), rd_act before
  signal tag_hit     : std_logic;
  signal rd_en, rd_act, rd_frame : std_logic := '0';
  signal rd_x, rd_y  : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal v_last, x_last : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  -- strips: bits G_X_BITS-1 .. G_X_BITS-2 of the line numbers (rd_y, ev_line_r, tag) are the code of the strip: 0 no
  -- strips, 1 the first strip, then 2 and 3 in turn (at most two strips are in the line buffer and in the queues)
  signal strip_m, strip_s, strip_r : std_logic_vector(9 downto 0) := (others => '0');
  signal ev_left, rd_left : unsigned(3 downto 0) := (others => '0');   -- strips of the picture that are left
  function f_strips(v : std_logic_vector(9 downto 0)) return std_logic is
  begin
    return v(9) or v(8) or v(7);        -- 2 or more
  end function f_strips;
  function f_next(c : unsigned(1 downto 0)) return unsigned is
  begin
    if c(1) = '1' then
      return '1' & not c(0);
    end if;
    return "10";
  end function f_next;
  signal x_end, x_nxt : unsigned(G_X_BITS-1 downto 0) := (others => '0');  -- last pair of the strip, first pixel of the next one
  signal x_beg       : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  attribute ASYNC_REG : string;
  attribute ASYNC_REG of strip_m, strip_s : signal is "TRUE";
  signal credit      : unsigned(1 downto 0) := (others => '0');   -- banks for new line requests
  signal ev_first, first : std_logic := '0';
  signal nxt_r       : unsigned(G_X_BITS-1 downto 0) := (others => '0');  -- line of the next request, and = 0
  signal nxt0_r      : std_logic := '0';
  signal clr_v       : std_logic := '0';
  signal clr_bank    : unsigned(1 downto 0) := (others => '0');
  signal rd_yl, rd_yf, ev_yl, ev_yf, rd_last : std_logic := '0';   -- last line of the strip, of the picture; last pair of the line
  signal x_pre       : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal stuck       : unsigned(1 downto 0) := (others => '0');
  signal eof_t       : std_logic := '0';
  signal clean       : std_logic := '0';   -- W_DIRECT: the writer is at the start of a picture
  signal eof_d       : std_logic_vector(2 downto 0) := (others => '0');
  signal we_1, we_2  : std_logic := '0';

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

  lb_en_o   <= rd_en when wst = W_RUN else de2 when wst /= W_BACK else '0';
  lb_bank_o <= bank(0);
  lb_bank_hi_o <= bank(1);
  lb_x_o    <= rd_x when wst = W_RUN else x2;
  lb_pair_o <= '1' when wst = W_RUN else '0';

  ovl_mode <= '1' when mode_i = C_MODE_OVERLAY or (G_DIAGNOSTICS and mode_i = C_MODE_PATTERN) else '0';
  tag_hit  <= '1' when tag(to_integer(bank)) = y2 else '0';
  show2    <= ovl_mode and show_ok when sol2 = '1' and tag_hit = '1' else
              '0' when sol2 = '1' else
              show_line;

  ctl : process(clk_i)
    variable nxt : unsigned(G_X_BITS downto 0);
    variable evt, got : boolean;
  begin
    if rising_edge(clk_i) then
      ev_r <= '0';
      if done_val_i = '1' then
        tag(to_integer(unsigned'(done_bank_hi_i & done_bank_i))) <= done_line_i;
      end if;
      if sol2 = '1' then
        show_line <= show2;
        if ovl_mode = '1' and show2 = '0' and armed = 3 and show_ok = '1' then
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
      nxt := resize(y2, G_X_BITS+1) + 2 + 2*boolean'pos(G_FOUR_LINES);
      if v_active /= 0 and nxt >= v_active then
        nxt := nxt - v_active;
      end if;
      nxt_r  <= nxt(G_X_BITS-1 downto 0);
      nxt0_r <= '1' when nxt = 0 else '0';
      -- G_WRITE_BACK: a bank becomes empty one clock after the last read of its line
      clr_v    <= '0';
      clr_bank <= bank;
      if clr_v = '1' then
        tag(to_integer(clr_bank)) <= (others => '1');
      end if;
      if eol2 = '1' then
        if G_WRITE_BACK then
          if wst /= W_RUN then
            ev_line_r <= nxt_r;         -- (y2 is stable from the start of the line)
          end if;
        else
          ev_line_r <= nxt(G_X_BITS-1 downto 0);
        end if;
        if events_on = '1' or (wst = W_BACK and nxt0_r = '1') then
          ev_r      <= '1';
          ev_bank_r <= bank(0);
          ev_bank_hi_r <= bank(1);
        end if;
        if G_WRITE_BACK then
          if not (wst = W_RUN or (wst = W_BACK and nxt0_r = '0')) then   -- the reader has the banks, or they are empty
            clr_v <= '1';
            bank  <= bank + 1;
          end if;
        elsif G_FOUR_LINES then
          tag(to_integer(bank)) <= (others => '1');
          bank <= bank + 1;
        else
          bank(0) <= not bank(0);
        end if;
      end if;
      if G_WRITE_BACK then
        -- state
        v_last  <= v_active - 1;
        x_last  <= h_active - 2;
        strip_m <= wb_strip_i;
        strip_s <= strip_m;
        rd_hit  <= '1' when tag(to_integer(bank)) = rd_y else '0';
        act_d   <= rd_act;
        -- compares one clock before their use: the lines change many clocks before
        rd_yl   <= '1' when rd_y(G_X_BITS-3 downto 0) = v_last(G_X_BITS-3 downto 0) else '0';
        rd_yf   <= '1' when rd_y(G_X_BITS-3 downto 0) = v_last(G_X_BITS-3 downto 0) and rd_left(3 downto 1) = 0 else '0';
        ev_yl   <= '1' when ev_line_r(G_X_BITS-3 downto 0) = v_last(G_X_BITS-3 downto 0) else '0';
        ev_yf   <= '1' when ev_line_r(G_X_BITS-3 downto 0) = v_last(G_X_BITS-3 downto 0) and ev_left(3 downto 1) = 0 else '0';
        x_pre   <= x_end - 2;
        x_nxt   <= x_end + 2;
        eof_d   <= eof_d(1 downto 0) & eof_t;
        if sof2 = '1' then
          show_en <= show_ok;
        end if;
        case wst is
          when W_DIRECT =>
            if ack_p = eof_t then
              strip_r <= (others => '0');  -- W_TEE has no strips
            end if;
            -- An empty picture before the first one: after a reset of one of the two clock domains the writer
            -- can have words of the FIFO and an address that is not the start of a picture
            if en_p = '0' then
              clean <= '0';
            elsif clean = '0' and ack_p = eof_t then
              clean <= '1';
              eof_t <= not eof_t;
            end if;
            if sof2 = '1' and show_ok = '1' and en_p = '1' and ack_p = eof_t and clean = '1' and f_strips(strip_r) = '0' then
              wst <= W_TEE;
            end if;
          when W_TEE =>
            if eol2 = '1' and y2 = v_last then
              eof_t <= not eof_t;
              wst   <= W_SHOW;
            end if;
          when W_SHOW =>
            if sof2 = '1' and scan_p = '1' then
              wst <= W_DRAIN;
            elsif sof2 = '1' and en_p = '0' then
              wst <= W_DIRECT;
            end if;
          when W_DRAIN =>
            if sof2 = '1' then
              wst   <= W_RUN;
              first <= '1';
            end if;
            stuck    <= (others => '0');
            rd_act   <= '0';
            rd_frame <= '0';
          when W_RUN =>
            evt := false;
            got := false;
            if rd_frame = '0' then
              rd_last  <= '0';
              credit   <= to_unsigned(3, 2);
              rd_x     <= (others => '0');
              x_beg    <= (others => '0');
              ev_first <= '1';
              -- the strips can change here: the writer is empty (ack_p = eof_t)
              if ack_p = eof_t then
                strip_r <= (others => '0');
                x_end   <= x_last;
                if f_strips(strip_s) = '1' then
                  strip_r <= strip_s;
                  x_end   <= resize(unsigned(strip_s(5 downto 0)) & "00000", G_X_BITS) - 2;
                end if;
              end if;
              rd_y <= (others => '0');
              rd_y(G_X_BITS-2) <= f_strips(strip_r);
              ev_left <= unsigned(strip_r(9 downto 6));
              rd_left <= unsigned(strip_r(9 downto 6));
              if en_p = '0' then
                wst <= W_BACK;
              elsif ack_p = eof_t and (pend_p = '1' or first = '1') and strip_m = strip_s and
                (strip_r = strip_s or (strip_r = (strip_r'range => '0') and f_strips(strip_s) = '0')) then
                rd_frame <= '1';
                first    <= '0';
              end if;
            else
              -- request of the next line: its bank is empty
              if credit /= 0 and ev_ready_i = '1' and ev_r = '0' and (ev_first = '1' or ev_yf = '0') then
                evt  := true;
                ev_r <= '1';
                ev_first <= '0';
                if ev_first = '1' then
                  ev_line_r <= (others => '0');
                  ev_line_r(G_X_BITS-2) <= f_strips(strip_r);
                  ev_bank_r <= bank(0);
                  ev_bank_hi_r <= bank(1);
                else
                  ev_line_r <= ev_line_r + 1;
                  if ev_yl = '1' then
                    ev_line_r <= (others => '0');
                    ev_line_r(G_X_BITS-1 downto G_X_BITS-2) <= f_next(ev_line_r(G_X_BITS-1 downto G_X_BITS-2));
                    ev_left <= ev_left - 1;
                  end if;
                  ev_bank_r <= not ev_bank_r;
                  ev_bank_hi_r <= ev_bank_hi_r xor ev_bank_r;
                end if;
              end if;
              -- read of a complete line. Its start gives the bank of the line before to a new line
              if rd_act = '0' then
                if rd_hit = '1' and act_d = '0' then
                  rd_act <= '1';
                  got    := true;
                end if;
              elsif rd_en = '1' then
                rd_x    <= rd_x + 2;
                rd_last <= '1' when rd_x = x_pre else '0';
                if rd_last = '1' then
                  rd_x    <= x_beg;
                  rd_last <= '0';
                  rd_act  <= '0';
                  rd_y   <= rd_y + 1;
                  if rd_yl = '1' then
                    -- the first line of the next strip
                    rd_y  <= (others => '0');
                    rd_y(G_X_BITS-1 downto G_X_BITS-2) <= f_next(rd_y(G_X_BITS-1 downto G_X_BITS-2));
                    rd_left <= rd_left - 1;
                    rd_x  <= x_nxt;
                    x_beg <= x_nxt;
                    x_end <= x_end + (unsigned(strip_r(5 downto 0)) & "00000");
                  end if;
                  stuck  <= (others => '0');
                  clr_v  <= '1';
                  bank   <= bank + 1;
                  if rd_yf = '1' then
                    rd_frame <= '0';
                    eof_t    <= not eof_t;
                  end if;
                end if;
              end if;
              if evt and not got then
                credit <= credit - 1;
              elsif got and not evt then
                credit <= credit + 1;
              end if;
              -- the end of the mode waits for the end of the picture, but not for lines that never come
              if sof2 = '1' and en_p = '0' then
                stuck <= stuck + 1;
                if stuck = 3 then
                  rd_frame <= '0';
                  rd_act   <= '0';
                  eof_t    <= not eof_t;
                end if;
              end if;
            end if;
          when W_BACK =>
            if eol2 = '1' and nxt0_r = '1' then
              wst   <= W_DIRECT;
              armed <= (others => '0');
            end if;
        end case;
        -- W_TEE: the pair is complete with the read of the odd pixel
        we_1 <= rd_en;
        if wst = W_TEE and de2 = '1' and x2(0) = '1' then
          we_1 <= '1';
        end if;
        we_2 <= we_1;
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
        clr_v     <= '0';
        bank      <= (others => '0');
        show_line <= '0';
        tag       <= (others => (others => '1'));
        armed     <= (others => '0');
        ev_r      <= '0';
        wst       <= W_DIRECT;
        show_en   <= '1';
        eof_t     <= '0';
        clean     <= '0';
        strip_r   <= (others => '0');
        rd_act    <= '0';
        rd_frame  <= '0';
        we_1      <= '0';
        we_2      <= '0';
      end if;
    end if;
  end process ctl;

  write_back_g : if G_WRITE_BACK generate
    signal lv_i, lv_m, lv_o : std_logic_vector(3 downto 0) := (others => '0');
    attribute ASYNC_REG of lv_m, lv_o : signal is "TRUE";
  begin
    assert G_FOUR_LINES and G_PPC = 1 and G_X_BITS >= 13
      report "sgpu_pixel_engine: G_WRITE_BACK requires G_FOUR_LINES, G_PPC = 1 and G_X_BITS >= 13" severity failure;
    lv_i <= wb_en_i & wb_pend_i & wb_ack_i & wb_scan_i;
    -- levels from the core clock, each bit alone: two registers
    level : process (clk_i)
    begin
      if rising_edge(clk_i) then
        lv_m <= lv_i;
        lv_o <= lv_m;
      end if;
    end process level;
    (en_p, pend_p, ack_p, scan_p) <= lv_o;
    show_ok   <= '0' when wst = W_DRAIN or wst = W_RUN or wst = W_BACK or (wst = W_SHOW and sof2 = '1' and scan_p = '1') else
                 '1' when sof2 = '1' else show_en;
    events_on <= '1' when wst = W_DIRECT or wst = W_TEE or wst = W_SHOW else '0';
    rd_en     <= rd_act and wb_room_i when wst = W_RUN else '0';
    wb_we_o   <= we_2;
    wb_eof_o  <= eof_d(2);                -- after the last word in the FIFO
    wb_dir_o  <= '1' when wst = W_DIRECT or wst = W_TEE else '0';
  else generate
    en_p      <= '0';
    pend_p    <= '0';
    ack_p     <= '0';
    scan_p    <= '0';
    show_ok   <= '1';
    events_on <= '1';
    rd_en     <= '0';
    wb_we_o   <= '0';
    wb_eof_o  <= '0';
    wb_dir_o  <= '1';
  end generate write_back_g;

  wb_strip_o <= strip_r;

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
