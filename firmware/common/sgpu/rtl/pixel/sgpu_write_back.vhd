-------------------------------------------------------------------------------
-- Title      : Write-back of finished pictures (G_WRITE_BACK)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_write_back.vhd
-- Platform   : Xilinx 7-series
-- Standard   : VHDL-2008
-------------------------------------------------------------------------------
-- Description:
-- Optional overload mode of sgpu_core (ARCHITECTURE.md section 23). In
-- this mode the pixel engine does not send the lines to the video output. It
-- reads two pixels in each clock from the line buffer and gives them to this
-- entity, which writes the picture to the memory. The frame buffer reader of
-- the video output (not a part of the SGPU) shows the picture: its read
-- addresses go through this entity (scan_araddr_i to scan_araddr_o).
--
--   FIFO     32 words of two RGB pixels, pixel clock to core clock. room_o
--            stops the reader of the pixel engine.
--   writer   bursts of 16 beats (128 bytes, XRGB8888), a burst starts when
--            its data is in the FIFO. No address depends on data: a wrong
--            picture size can not write outside of the three buffers.
--   buffers  three pictures of 8 MiB in 32 MiB (base_i = address 31:25), the
--            first 8 MiB are not used: picture k = 1 .. 3 at k * 8 MiB. One
--            is on the display, one can be complete and wait for the display,
--            the writer has the third one. eof_i changes at the end of a
--            picture, ack_o follows when all write responses came and the
--            picture is the waiting one. Then the next picture can start.
--   strips   strip_i(9:6) = 2 or more: the picture comes as vertical strips of
--            strip_i(5:0) * 32 pixels, each one with all its lines, from the
--            left to the right. One burst is 32 pixels, thus the writer has
--            to add the rest of the line to the address at the end of each
--            line of the strip.
--   scan     the frame buffer reader reads a frame in the order of the
--            addresses. An address that is not in the 4 KiB page of the last
--            one or in the next page is the start of a frame. Only there the source of the frame
--            changes: a waiting picture becomes the displayed one, or (mode
--            off) the own frame buffer of the reader comes back. Off, and
--            after a reset, the address passes without a change. An address
--            that waits for arready does not change.
--            Limits: a frame of the reader is at most 8 MiB, it starts at a
--            multiple of 4 KiB and has the line pitch of the picture.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_write_back is
  generic (
    G_MAX_OPEN : positive := 8            -- open write bursts, at most 15
    );
  port (
    clk_i         : in  std_logic;        -- core clock
    rst_i         : in  std_logic;
    en_i          : in  std_logic;        -- write-back requested
    show_i        : in  std_logic;        -- the overlay is on (0: give the reader its own frame buffer back)
    base_i        : in  std_logic_vector(6 downto 0);
    strip_i       : in  std_logic_vector(9 downto 0) := (others => '0');  -- pixel clock, stable for a picture
    strip_o       : out std_logic_vector(9 downto 0);                     -- in the core clock
    h_active_i    : in  unsigned(10 downto 0) := (others => '0');
    v_active_i    : in  unsigned(10 downto 0) := (others => '0');
    stat_o        : out std_logic_vector(15 downto 0);
    -- pixel engine (pixel clock)
    vid_clk_i     : in  std_logic;
    vid_rst_i     : in  std_logic;
    we_i          : in  std_logic;
    data_i        : in  std_logic_vector(47 downto 0);   -- pixel x+1 & pixel x, RGB
    room_o        : out std_logic;
    -- levels that change clock domain (the receiver has the flip flops)
    eof_i         : in  std_logic;        -- pixel clock: changes at the end of a picture
    dir_i         : in  std_logic;        -- pixel clock: direct mode
    ack_o         : out std_logic;        -- core clock: equal to eof_i when the writer is free
    scan_o        : out std_logic;        -- core clock: the reader has the last picture
    -- memory, write only
    m_awaddr_o    : out std_logic_vector(31 downto 0);
    m_awvalid_o   : out std_logic;
    m_awready_i   : in  std_logic;
    m_wdata_o     : out std_logic_vector(63 downto 0);
    m_wlast_o     : out std_logic;
    m_wvalid_o    : out std_logic;
    m_wready_i    : in  std_logic;
    m_bresp_i     : in  std_logic_vector(1 downto 0);
    m_bvalid_i    : in  std_logic;
    -- address of the frame buffer reader
    scan_araddr_i  : in  std_logic_vector(31 downto 0);
    scan_arvalid_i : in  std_logic;
    scan_arready_i : in  std_logic;
    scan_araddr_o  : out std_logic_vector(31 downto 0)
    );
end entity sgpu_write_back;

architecture rtl of sgpu_write_back is

  constant C_AB : positive := 5;

  type ram_t is array (0 to 2**C_AB-1) of std_logic_vector(47 downto 0);
  signal ram : ram_t := (others => (others => '0'));
  attribute ram_style : string;
  attribute ram_style of ram : signal is "distributed";

  subtype ptr_t is unsigned(C_AB downto 0);

  function f_gray(b : ptr_t) return std_logic_vector is
  begin
    return std_logic_vector(b xor ('0' & b(C_AB downto 1)));
  end function f_gray;

  function f_bin(g : std_logic_vector(C_AB downto 0)) return unsigned is
    variable b : ptr_t;
  begin
    b(C_AB) := g(C_AB);
    for i in C_AB-1 downto 0 loop
      b(i) := b(i+1) xor g(i);
    end loop;
    return b;
  end function f_bin;

  -- pixel clock
  signal wp       : ptr_t := (others => '0');
  signal wp_gray  : std_logic_vector(C_AB downto 0) := (others => '0');
  signal rg_meta, rg_sync : std_logic_vector(C_AB downto 0) := (others => '0');
  signal room     : std_logic := '0';
  -- core clock
  signal rp       : ptr_t := (others => '0');
  signal rp_gray  : std_logic_vector(C_AB downto 0) := (others => '0');
  signal wg_meta, wg_sync : std_logic_vector(C_AB downto 0) := (others => '0');
  signal wp_c     : ptr_t := (others => '0');
  signal eof_meta, eof_sync, eof_c : std_logic := '0';
  signal dir_meta, dir_c : std_logic := '0';

  signal aw_v, w_v : std_logic := '0';
  signal beat     : unsigned(3 downto 0) := (others => '0');
  signal cnt      : unsigned(15 downto 0) := (others => '0');
  signal strip_m, strip_c : std_logic_vector(9 downto 0) := (others => '0');
  signal col      : unsigned(5 downto 0) := (others => '0');    -- burst in the line of the strip
  signal row      : unsigned(10 downto 0) := (others => '0');
  signal org      : unsigned(5 downto 0) := (others => '0');    -- first burst of the next strip in line 0
  signal gap      : unsigned(5 downto 0) := (others => '0');    -- bursts of the other strips in a line, + 1
  signal row_end, col_end : std_logic := '0';
  signal open_b   : unsigned(3 downto 0) := (others => '0');
  signal ack      : std_logic := '0';
  signal err      : std_logic := '0';

  signal idx_wr, idx_disp, idx_rdy : unsigned(1 downto 0);
  signal ready    : std_logic := '0';
  signal scan     : std_logic := '0';
  signal flips    : unsigned(5 downto 0) := (others => '0');
  signal go_on, go_off : std_logic := '0';
  signal last_pg, next_pg : unsigned(19 downto 0) := (others => '0');
  signal base_pg  : unsigned(10 downto 0) := (others => '0');
  signal page     : unsigned(19 downto 0);
  signal start, sel : std_logic;
  signal sel_idx  : unsigned(1 downto 0);
  signal ofs      : unsigned(10 downto 0);

  attribute ASYNC_REG : string;
  attribute ASYNC_REG of rg_meta, rg_sync, wg_meta, wg_sync : signal is "TRUE";
  attribute ASYNC_REG of strip_m, strip_c : signal is "TRUE";
  attribute ASYNC_REG of eof_meta, eof_sync, dir_meta, dir_c : signal is "TRUE";

begin

  -----------------------------------------------------------------------------
  -- FIFO, pixel clock
  -----------------------------------------------------------------------------
  wr_p : process(vid_clk_i)
    variable n : ptr_t;
  begin
    if rising_edge(vid_clk_i) then
      rg_meta <= rp_gray;
      rg_sync <= rg_meta;
      n := wp;
      if we_i = '1' then
        ram(to_integer(wp(C_AB-1 downto 0))) <= data_i;
        n := wp + 1;
      end if;
      wp      <= n;
      wp_gray <= f_gray(n);
      -- the reader can send 5 more words after room_o = 0
      room <= '0';
      if wp - f_bin(rg_sync) < 2**C_AB - 8 then
        room <= '1';
      end if;
      if vid_rst_i = '1' then
        wp      <= (others => '0');
        wp_gray <= (others => '0');
        room    <= '0';
      end if;
    end if;
  end process wr_p;
  room_o <= room;

  -----------------------------------------------------------------------------
  -- writer and buffers, core clock
  -----------------------------------------------------------------------------
  core_p : process(clk_i)
    variable n    : ptr_t;
    variable full : boolean;
    variable flip : boolean;
  begin
    if rising_edge(clk_i) then
      wg_meta  <= wp_gray;
      wg_sync  <= wg_meta;
      wp_c     <= f_bin(wg_sync);
      eof_meta <= eof_i;
      eof_sync <= eof_meta;
      eof_c    <= eof_sync;               -- as wp_c
      dir_meta <= dir_i;
      dir_c    <= dir_meta;

      n    := rp;
      full := (wp_c - rp) >= 16;
      flip := false;

      if aw_v = '1' and m_awready_i = '1' then
        aw_v <= '0';
        cnt  <= cnt + 1;
        if strip_c(9 downto 6) /= "0000" then
          col <= col + 1;
          if col_end = '1' then
            col <= (others => '0');
            row <= row + 1;
            cnt <= cnt + gap;
            if row_end = '1' then
              row <= (others => '0');
              cnt <= resize(org, cnt'length);
              org <= org + unsigned(strip_c(5 downto 0));
            end if;
          end if;
        end if;
      end if;
      -- (a burst takes 16 clocks: the compares are valid at its end)
      strip_m <= strip_i;
      strip_c <= strip_m;
      col_end <= '1' when col + 1 = unsigned(strip_c(5 downto 0)) else '0';
      row_end <= '1' when row + 1 = v_active_i else '0';
      gap     <= h_active_i(10 downto 5) - unsigned(strip_c(5 downto 0)) + 1;
      if w_v = '1' and m_wready_i = '1' then
        n    := rp + 1;
        beat <= beat + 1;
        if beat = 15 then
          w_v <= '0';
        end if;
      end if;
      if aw_v = '0' and w_v = '0' then
        if full then
          if open_b /= G_MAX_OPEN then
            aw_v <= '1';
            w_v  <= '1';
          end if;
        elsif eof_c /= ack and open_b = 0 and ready = '0' then
          -- the picture is complete. A rest below one burst (only after a stopped picture) goes away
          ack    <= eof_c;
          n      := wp_c;
          cnt    <= (others => '0');
          col    <= (others => '0');
          row    <= (others => '0');
          ready  <= '1';
          idx_rdy <= idx_wr;
          idx_wr <= idx_wr xor idx_disp;   -- the third one
        end if;
      end if;
      rp      <= n;
      rp_gray <= f_gray(n);
      if aw_v = '0' and w_v = '0' and full and open_b /= G_MAX_OPEN then
        if m_bvalid_i = '0' then
          open_b <= open_b + 1;
        end if;
      elsif m_bvalid_i = '1' then
        open_b <= open_b - 1;
      end if;
      if m_bvalid_i = '1' and m_bresp_i(1) = '1' then
        err <= '1';
      end if;

      -- frame buffer reader
      if scan_arvalid_i = '1' and scan_arready_i = '1' then
        last_pg <= page;
        next_pg <= page + 1;
        if start = '1' then
          base_pg <= page(10 downto 0);
          scan    <= sel;
          if go_on = '1' then
            flip     := true;
            idx_disp <= idx_rdy;
            ready    <= '0';
            flips    <= flips + 1;
          end if;
        end if;
      end if;
      if scan_arvalid_i = '0' or scan_arready_i = '1' then
        go_on  <= '0';
        if en_i = '1' and dir_c = '0' and ready = '1' and not flip then
          go_on <= '1';
        end if;
        -- (the direct mode needs its own frame buffer below the overlay, also when en_i is 1 again)
        go_off <= dir_c or not show_i;
      end if;
      if dir_c = '1' and go_on = '0' then
        ready <= '0';                     -- a picture that came too late: the overlay is on
      end if;

      if row = 0 and col = 0 and cnt = 0 then
        org <= unsigned(strip_c(5 downto 0));   -- a new picture
      end if;

      if rst_i = '1' then
        rp       <= (others => '0');
        rp_gray  <= (others => '0');
        aw_v     <= '0';
        w_v      <= '0';
        beat     <= (others => '0');
        cnt      <= (others => '0');
        col      <= (others => '0');
        row      <= (others => '0');
        open_b   <= (others => '0');
        ack      <= '0';
        err      <= '0';
        ready    <= '0';
        scan     <= '0';
        go_on    <= '0';
        go_off   <= '0';
        flips    <= (others => '0');
        idx_wr   <= "01";
        idx_disp <= "10";
        idx_rdy  <= "11";
      end if;
    end if;
  end process core_p;

  m_awaddr_o  <= base_i & std_logic_vector(idx_wr) & std_logic_vector(cnt) & "0000000";
  m_awvalid_o <= aw_v;
  m_wvalid_o  <= w_v;
  m_wlast_o   <= '1' when beat = 15 else '0';
  data_g : for k in 0 to 1 generate
    m_wdata_o(32*k+31 downto 32*k) <= x"00" & ram(to_integer(rp(C_AB-1 downto 0)))(24*k+23 downto 24*k);
  end generate data_g;

  ack_o  <= ack;
  strip_o <= strip_c;
  scan_o <= scan and not ready;

  page    <= unsigned(scan_araddr_i(31 downto 12));
  start   <= '1' when page /= last_pg and page /= next_pg else '0';
  sel     <= (scan and not go_off) or go_on when start = '1' else scan;
  sel_idx <= idx_rdy when start = '1' and go_on = '1' else idx_disp;
  ofs     <= (others => '0') when start = '1' else page(10 downto 0) - base_pg;
  scan_araddr_o(11 downto 0)  <= scan_araddr_i(11 downto 0);
  scan_araddr_o(22 downto 12) <= std_logic_vector(ofs) when sel = '1' else scan_araddr_i(22 downto 12);
  scan_araddr_o(24 downto 23) <= std_logic_vector(sel_idx) when sel = '1' else scan_araddr_i(24 downto 23);
  scan_araddr_o(31 downto 25) <= base_i when sel = '1' else scan_araddr_i(31 downto 25);

  -- 13:8 pictures on the display (modulo 64), 7 write error, 6 write busy, 5:4 displayed buffer,
  -- 3 picture ready, 2 the reader shows a picture, 1 direct mode (0 from the end of the first picture), 0 the option is there
  stat_o <= "00" & std_logic_vector(flips) & err & (w_v or aw_v or (ack xor eof_c))
            & std_logic_vector(idx_disp) & ready & scan & dir_c & '1';

end architecture rtl;
