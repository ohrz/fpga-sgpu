-------------------------------------------------------------------------------
-- Title      : Testbench of the write-back mode of sgpu_core (G_WRITE_BACK)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_write_back.vhd
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_core with a model of the video output of the board: a frame buffer
--   reader (bursts of 16 beats, starts in the vertical blank, a FIFO of four
--   lines) reads through the scan address of the core, its pixels are the
--   video input of the core. The memory has two frame buffers of the reader
--   (console), the three pictures of the write-back and the lists A and B.
--   All channels have random stalls.
--   The checker compares each output frame with all pictures that can be
--   correct: console, list A and B in direct mode (blend over the console),
--   list A and B from the memory. A frame with a part of two pictures is
--   wrong. The stimulus says which pictures are allowed at each time.
--   G_OVERLOAD: the pixel clock is so fast that the lines do not fit. A frame
--   of the direct mode is then not checked, a frame of the write-back mode
--   must be correct from the second picture (the first one is the last frame
--   of the direct mode).
--   Test steps: mode off, direct, on, new lists in the mode, off, random
--   changes of the mode with random commits, end of the program in the mode
--   (CTRL = 0 at a random time), core reset in the mode, pixel clock reset,
--   change of the frame buffer of the reader, stopped reader.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_tb_pkg.all;

entity tb_sgpu_write_back is
  generic (
    G_SEED     : integer := 7;
    G_OUT_DIR  : string  := ".";
    G_LIST_A   : string  := "a.hex";
    G_REF_A    : string  := "a_ovl.hex";
    G_LIST_B   : string  := "b.hex";
    G_REF_B    : string  := "b_ovl.hex";
    G_OVERLOAD : boolean := false;
    G_STALL    : real    := 0.3;        -- probability of a stall in each clock of the memory channels
    G_WIDTH    : positive := 64;      -- a multiple of 32
    G_STRIPS   : boolean := false;    -- strips of the picture change at random
    G_LOG      : boolean := false;
    G_FAST_CLEAR : boolean := false;
    G_ROUNDS   : natural := 40          -- random mode changes
    );
end entity tb_sgpu_write_back;

architecture sim of tb_sgpu_write_back is

  constant C_HA   : positive := G_WIDTH;
  constant C_VA   : positive := 24;
  constant C_HB   : positive := 240 - 200 * boolean'pos(G_OVERLOAD);    -- horizontal and vertical blank
  constant C_VB   : positive := 8;
  constant C_CORE_T : time := 6.667 ns;
  function pix_t return time is
  begin
    if G_OVERLOAD then
      return 5.3 ns;
    end if;
    return 13.468 ns;
  end function pix_t;
  constant C_PIX_T : time := pix_t;

  constant C_MAXL : natural := 16#4000#;
  constant C_LISTS : natural := 16#1F000000#;
  constant C_LIST_A : natural := 16#0040#;
  constant C_LIST_B : natural := 16#20000#;
  constant C_WB   : natural := 16#1C000000#;       -- 32 MiB
  constant C_FB   : natural := 16#10005000#;       -- the two frame buffers of the reader, 64 KiB apart
  constant C_PIX  : natural := C_HA * C_VA;

  type words_t is array (natural range <>) of integer;  -- 32-bit word xor 0x80000000

  impure function load(name : string; n : natural) return words_t is
    file f      : text;
    variable l  : line;
    variable v  : std_logic_vector(31 downto 0);
    variable p  : words_t(0 to n-1) := (others => integer'low);
    variable i  : natural := 0;
    variable st : file_open_status;
  begin
    file_open(st, f, name, read_mode);
    assert st = open_ok report "cannot open " & name severity failure;
    while not endfile(f) and i < n loop
      readline(f, l);
      hread(l, v);
      v(31) := not v(31);
      p(i) := to_integer(signed(v));
      i := i + 1;
    end loop;
    file_close(f);
    return p;
  end function load;

  function to_word(i : integer) return std_logic_vector is
    variable r : std_logic_vector(31 downto 0);
  begin
    r := std_logic_vector(to_signed(i, 32));
    r(31) := not r(31);
    return r;
  end function to_word;

  function fb_pix(b, i : natural) return std_logic_vector is
    variable x, y : natural;
  begin
    x := i mod C_HA;
    y := i / C_HA;
    return std_logic_vector(to_unsigned((x * 13 + y * 7 + b * 50) mod 256, 8) &
                            to_unsigned((x * 3 + y * 11 + b) mod 256, 8) & to_unsigned((x + y * x + b * 90) mod 256, 8));
  end function fb_pix;


  signal core_clk, vid_clk : std_logic := '0';
  signal core_rst, vid_rst : std_logic := '1';
  signal done     : boolean := false;

  signal awaddr, araddr : std_logic_vector(11 downto 0) := (others => '0');
  signal awvalid, wvalid, bready, arvalid, rready : std_logic := '0';
  signal awready, wready, bvalid, arready, rvalid : std_logic;
  signal wdata, rdata : std_logic_vector(31 downto 0) := (others => '0');

  signal m_araddr  : std_logic_vector(31 downto 0);
  signal m_arlen   : std_logic_vector(7 downto 0);
  signal m_arvalid, m_rready : std_logic;
  signal m_arready, m_rlast, m_rvalid : std_logic := '0';
  signal m_rdata   : std_logic_vector(63 downto 0) := (others => '0');

  signal w_awaddr  : std_logic_vector(31 downto 0);
  signal w_awlen   : std_logic_vector(7 downto 0);
  signal w_awvalid, w_wlast, w_wvalid : std_logic;
  signal w_awready, w_wready, w_bvalid : std_logic := '0';
  signal w_wdata   : std_logic_vector(63 downto 0);

  signal s_araddr, h_araddr : std_logic_vector(31 downto 0) := (others => '0');
  signal s_arvalid, s_arready : std_logic := '0';

  signal in_de, in_hs, in_vs : std_logic := '0';
  signal in_data  : std_logic_vector(23 downto 0) := (others => '0');
  signal out_de, out_hs, out_vs : std_logic;
  signal out_data : std_logic_vector(23 downto 0);

  -- frame buffer reader and video source
  signal rd_start  : natural := 0;      -- frames started by the video timing
  signal rd_run    : boolean := true;
  signal fb_sel    : natural range 0 to 1 := 0;
  type pf_t is array (0 to 1023) of std_logic_vector(23 downto 0);
  signal pf        : pf_t := (others => (others => '0'));
  signal pf_w, pf_r : natural := 0;
  signal over      : natural := 0;      -- after a reset of one clock domain: bytes behind the picture (a part of a picture, then a complete one)
  signal n_strip   : natural := 0;      -- list starts for a strip after the first one
  signal pics      : natural := 0;      -- complete pictures in the memory (count of the last burst)

  -- checker: 0 console, 1/2 direct A/B, 3/4 memory A/B, 5 none of these
  subtype allow_t is std_logic_vector(0 to 5);
  signal allow     : allow_t := (others => '1');
  signal last_kind : natural := 5;
  signal out_frames : natural := 0;
  type hist_t is array (0 to 5) of natural;
  signal hist      : hist_t := (others => 0);

begin

  core_clk <= not core_clk after C_CORE_T / 2 when not done;
  vid_clk  <= not vid_clk after C_PIX_T / 2 when not done;

  dut : entity work.sgpu_core
    generic map (
      G_FILL_W => 8, G_MAX_WIDTH => C_HA, G_MAX_ACTIVE => 128, G_PRESENT_CLKS => 200000,
      G_H_ACTIVE => C_HA, G_V_ACTIVE => C_VA,
      G_HW_SETUP => true, G_ZBUFFER => true, G_GOURAUD => true,
      G_SPLIT_COLOR => true, G_FOUR_LINES => true, G_COLOR_HOLD => true, G_LATE_LIMIT => true,
      G_SCISSOR => true, G_COLOR_MASK => true, G_BLEND_FULL => true, G_ZFUNC => true,
      G_SETUP_STREAM => 5 * boolean'pos(G_STRIPS), G_WRITE_BACK => true, G_FAST_CLEAR => G_FAST_CLEAR,
      G_LOGIC_OP => G_FAST_CLEAR, G_STENCIL => G_FAST_CLEAR)     -- (for the lists "clear" of sgpu_list_gen.py)
    port map (
      core_clk_i => core_clk, core_rst_i => core_rst,
      s_axi_awaddr => awaddr, s_axi_awvalid => awvalid, s_axi_awready => awready,
      s_axi_wdata => wdata, s_axi_wstrb => "1111", s_axi_wvalid => wvalid, s_axi_wready => wready,
      s_axi_bresp => open, s_axi_bvalid => bvalid, s_axi_bready => bready,
      s_axi_araddr => araddr, s_axi_arvalid => arvalid, s_axi_arready => arready,
      s_axi_rdata => rdata, s_axi_rresp => open, s_axi_rvalid => rvalid, s_axi_rready => rready,
      m_axi_araddr => m_araddr, m_axi_arlen => m_arlen, m_axi_arsize => open,
      m_axi_arburst => open, m_axi_arcache => open, m_axi_arprot => open,
      m_axi_arvalid => m_arvalid, m_axi_arready => m_arready,
      m_axi_rdata => m_rdata, m_axi_rresp => "00", m_axi_rlast => m_rlast, m_axi_rvalid => m_rvalid,
      m_axi_rready => m_rready, irq_o => open,
      m_wb_axi_awaddr => w_awaddr, m_wb_axi_awlen => w_awlen, m_wb_axi_awvalid => w_awvalid,
      m_wb_axi_awready => w_awready, m_wb_axi_wdata => w_wdata, m_wb_axi_wlast => w_wlast,
      m_wb_axi_wvalid => w_wvalid, m_wb_axi_wready => w_wready, m_wb_axi_bvalid => w_bvalid,
      scan_araddr_i => s_araddr, scan_arvalid_i => s_arvalid, scan_arready_i => s_arready, scan_araddr_o => h_araddr,
      vid_clk_i => vid_clk, vid_rst_i => vid_rst,
      in_de_i => in_de, in_hs_i => in_hs, in_vs_i => in_vs, in_data_i => in_data,
      out_de_o => out_de, out_hs_o => out_hs, out_vs_o => out_vs, out_data_o => out_data);

  -----------------------------------------------------------------------------
  -- lists: read slave
  -----------------------------------------------------------------------------
  list_p : process
    variable la : words_t(0 to C_MAXL-1) := load(G_LIST_A, C_MAXL);
    variable lb : words_t(0 to C_MAXL-1) := load(G_LIST_B, C_MAXL);
    type q_t is array (0 to 15) of natural;
    variable qa, ql : q_t;
    variable qw, qr, k, a, n : natural := 0;
    variable s1, s2 : positive := 11;
    variable r : real;

    impure function word(i : natural) return std_logic_vector is
    begin
      if i >= C_LIST_B / 4 then
        return to_word(lb(i - C_LIST_B / 4));
      elsif i >= C_LIST_A / 4 and i - C_LIST_A / 4 < C_MAXL then
        return to_word(la(i - C_LIST_A / 4));
      end if;
      return x"00000000";
    end function word;
  begin
    s1 := G_SEED + 3;
    loop
      wait until rising_edge(core_clk);
      if m_arvalid = '1' and m_arready = '1' then
        qa(qw mod 16) := to_integer(unsigned(m_araddr)) - C_LISTS;
        ql(qw mod 16) := to_integer(unsigned(m_arlen)) + 1;
        qw := qw + 1;
      end if;
      m_rvalid <= '0';
      m_rlast  <= '0';
      uniform(s1, s2, r);
      if qr < qw and r > G_STALL then
        a := qa(qr mod 16) / 4 + 2 * k;
        m_rdata  <= word(a + 1) & word(a);
        m_rvalid <= '1';
        k := k + 1;
        if k = ql(qr mod 16) then
          m_rlast <= '1';
          k  := 0;
          qr := qr + 1;
        end if;
      end if;
      uniform(s1, s2, r);
      m_arready <= '1' when r > G_STALL and qw - qr < 4 else '0';
      if core_rst = '1' then
        qw := 0; qr := 0; k := 0;
        m_rvalid <= '0';
      end if;
    end loop;
  end process list_p;

  -----------------------------------------------------------------------------
  -- memory of the pictures and of the console, frame buffer reader
  -----------------------------------------------------------------------------
  mem_p : process
    type pic_t is array (1 to 3, 0 to C_PIX-1) of std_logic_vector(31 downto 0);
    variable pic : pic_t := (others => (others => x"00C0FFEE"));
    type q_t is array (0 to 31) of natural;
    variable aq : q_t;
    variable aw, wr, wb, beat, a, b, i : natural := 0;
    -- reader
    variable rq : q_t;
    variable rw, rr, rb, frames, burst, base, fb : natural := 0;
    variable held : std_logic_vector(31 downto 0);
    variable hold_v : boolean := false;
    variable w_h  : std_logic_vector(32 downto 0) := (others => '0');
    variable s1, s2 : positive := 5;
    variable r   : real;
    variable w32 : std_logic_vector(31 downto 0);
    variable wrote : natural := 0;
  begin
    s1 := G_SEED + 29;
    loop
      wait until rising_edge(core_clk);
      ----- writes
      if w_h(32) = '1' and core_rst = '0' then
        assert w_awvalid = '1' and w_awaddr = w_h(31 downto 0) report "AW changed while it waits" severity failure;
      end if;
      w_h := (w_awvalid and not w_awready) & w_awaddr;
      if w_awvalid = '1' and w_awready = '1' then
        assert w_awlen = x"0F" and w_awaddr(6 downto 0) = "0000000" report "write burst" severity failure;
        a := to_integer(unsigned(w_awaddr));
        assert a >= C_WB + 2**23 and a < C_WB + 2**25 report "write outside of the pictures " & to_hstring(w_awaddr) severity failure;
        assert (a - C_WB) mod 2**23 < C_PIX * 4 + over report "write behind the picture " & to_hstring(w_awaddr) severity failure;
        -- the reader does not read the picture that is written
        if burst > 0 and base >= C_WB and over = 0 then
          assert (a - C_WB) / 2**23 /= (base - C_WB) / 2**23 report "write into the displayed picture" severity failure;
        end if;
        aq(aw mod 32) := a - C_WB;
        aw := aw + 1;
      end if;
      if w_wvalid = '1' and w_wready = '1' then
        -- the data can come before its address, but not before the address is valid
        assert wr < aw or (wr = aw and w_awvalid = '1') report "write data without an address" severity failure;
        a := to_integer(unsigned(w_awaddr)) - C_WB when wr = aw else aq(wr mod 32);
        i := (a mod 2**23) / 4 + 2 * beat;
        b := a / 2**23;
        if i + 1 < C_PIX then
          pic(b, i)     := w_wdata(31 downto 0);
          pic(b, i + 1) := w_wdata(63 downto 32);
        end if;
        assert (w_wlast = '1') = (beat = 15) report "wlast" severity failure;
        beat := beat + 1;
        if beat = 16 then
          beat := 0;
          wr := wr + 1;
          if i + 2 >= C_PIX then
            wrote := wrote + 1;
            pics <= wrote;
          end if;
        end if;
      end if;
      uniform(s1, s2, r);
      w_awready <= '1' when r > G_STALL else '0';
      uniform(s1, s2, r);
      w_wready  <= '1' when r > G_STALL else '0';
      uniform(s1, s2, r);
      w_bvalid  <= '0';
      if wb < wr and r > 0.7 then
        w_bvalid <= '1';
        wb := wb + 1;
      end if;
      if core_rst = '1' then
        aw := 0; wr := 0; wb := 0; beat := 0;
        w_bvalid <= '0';
      end if;

      ----- reader: data (in the order of the addresses)
      uniform(s1, s2, r);
      if rr < rw and r > G_STALL then
        a := rq(rr mod 32) + 8 * rb;
        for j in 0 to 1 loop
          if a >= C_WB and a < C_WB + 2**25 then
            assert ((a - C_WB) mod 2**23) / 4 + j < C_PIX report "read behind the picture" severity failure;
            w32 := pic((a - C_WB) / 2**23, ((a - C_WB) mod 2**23) / 4 + j);
          else
            assert a >= C_FB and (a - C_FB) / 65536 < 2 and ((a - C_FB) mod 65536) / 4 + j < C_PIX
              report "read outside of the console " & integer'image(a) severity failure;
            w32 := x"00" & fb_pix((a - C_FB) / 65536, ((a - C_FB) mod 65536) / 4 + j);
          end if;
          pf((pf_w + j) mod 1024) <= w32(23 downto 0);
        end loop;
        pf_w <= pf_w + 2;
        rb := rb + 1;
        if rb = 16 then
          rb := 0;
          rr := rr + 1;
        end if;
      end if;
      ----- reader: addresses
      if hold_v and core_rst = '0' then
        assert h_araddr = held report "AR of the reader changed while it waits" severity failure;
      end if;
      hold_v := s_arvalid = '1' and s_arready = '0' and core_rst = '0';
      held := h_araddr;
      if s_arvalid = '1' and s_arready = '1' then
        rq(rw mod 32) := to_integer(unsigned(h_araddr));
        rw := rw + 1;
        if burst = 0 then
          base := to_integer(unsigned(h_araddr));
        end if;
        burst := burst + 1;
        s_arvalid <= '0';
        if burst = C_PIX / 32 then
          burst := 0;
          frames := frames + 1;
        end if;
      end if;
      uniform(s1, s2, r);
      if (s_arvalid = '0' or s_arready = '1') and frames < rd_start and r > 0.3
         and (rw * 32 - pf_r) <= 4 * C_HA - 32 then
        s_arvalid <= '1';
        if burst = 0 then
          fb := C_FB + 65536 * fb_sel;
        end if;
        s_araddr <= std_logic_vector(to_unsigned(fb + 128 * burst, 32));
      end if;
      uniform(s1, s2, r);
      s_arready <= '1' when r > G_STALL else '0';
    end loop;
  end process mem_p;

  -----------------------------------------------------------------------------
  -- video timing: the reader starts a frame at the start of the vertical blank
  -----------------------------------------------------------------------------
  source : process(vid_clk)
    variable h : natural := 0;
    variable v : natural := C_VA;       -- starts with the blank
    variable live : boolean := false;
  begin
    if rising_edge(vid_clk) then
      if h = 0 and v = C_VA then
        live := rd_run;
        if live then
          rd_start <= rd_start + 1;
        end if;
      end if;
      in_de   <= '0';
      in_data <= (others => '0');
      if h < C_HA and v < C_VA then
        in_de <= '1';
        if live then
          assert pf_r < pf_w report "the frame buffer reader is late" severity failure;
          in_data <= pf(pf_r mod 1024);
          pf_r <= pf_r + 1;
        end if;
      end if;
      in_hs <= '1' when h >= C_HA + 8 and h < C_HA + 16 else '0';
      in_vs <= '1' when v >= C_VA + 2 and v < C_VA + 4 else '0';
      h := h + 1;
      if h = C_HA + C_HB then
        h := 0;
        v := (v + 1) mod (C_VA + C_VB);
      end if;
    end if;
  end process source;

  -----------------------------------------------------------------------------
  -- output frames
  -----------------------------------------------------------------------------
  check : process
    variable ref_a : words_t(0 to C_PIX-1) := load(G_REF_A, C_PIX);
    variable ref_b : words_t(0 to C_PIX-1) := load(G_REF_B, C_PIX);
    variable ok    : std_logic_vector(0 to 9);     -- 0 .. 4 with console 0, 5 .. 9 with console 1
    variable i     : natural := 0;
    variable vs_d  : std_logic := '0';
    variable kind  : natural;
    variable argb  : std_logic_vector(31 downto 0);
    variable bg, e : std_logic_vector(23 downto 0);
    type first_t is array (0 to 9) of natural;
    variable first, len : first_t := (others => 0);   -- longest correct part of the frame: start and length
    variable run   : first_t := (others => 0);
    variable same  : std_logic_vector(0 to 9);
    variable l1    : line;
  begin
    wait until rising_edge(vid_clk);
    if out_vs = '1' and vs_d = '0' then
      if i = C_PIX then
        kind := 5;
        for k in 4 downto 0 loop
          if (ok(k) or ok(k + 5)) = '1' then
            kind := k;
          end if;
        end loop;
        if allow(kind) = '0' and kind = 5 then
          for k in 0 to 9 loop
            write(l1, "  picture " & integer'image(k) & ": longest part from pixel " & integer'image(first(k)) & ", " & integer'image(len(k)));
            writeline(output, l1);
          end loop;
        end if;
        assert allow(kind) = '1'
          report "output frame " & integer'image(out_frames) & " is picture " & integer'image(kind) & ", allowed "
                 & to_string(allow) severity failure;
        last_kind  <= kind;
        hist(kind) <= hist(kind) + 1;
        out_frames <= out_frames + 1;
      end if;
      i  := 0;
      ok := (others => '1');
      run := (others => 0);
      len := (others => 0);
    end if;
    vs_d := out_vs;
    if out_de = '1' and i < C_PIX then
      same := (others => '1');
      for b in 0 to 1 loop
        bg := fb_pix(b, i);
        if out_data /= bg then
          same(5 * b) := '0';
        end if;
        for l in 0 to 1 loop
          argb := to_word(ref_a(i)) when l = 0 else to_word(ref_b(i));
          for c in 0 to 2 loop
            e(8*c+7 downto 8*c) := std_logic_vector(to_unsigned(tb_blend(to_integer(unsigned(argb(8*c+7 downto 8*c))),
                                     to_integer(unsigned(bg(8*c+7 downto 8*c))), to_integer(unsigned(argb(31 downto 24)))), 8));
          end loop;
          if out_data /= e then
            same(5 * b + 1 + l) := '0';
          end if;
          if out_data /= argb(23 downto 0) then
            same(5 * b + 3 + l) := '0';
          end if;
        end loop;
      end loop;
      ok := ok and same;
      i  := i + 1;
      for k in 0 to 9 loop
        run(k) := run(k) + 1 when same(k) = '1' else 0;
        if run(k) > len(k) then
          len(k)   := run(k);
          first(k) := i - run(k);
        end if;
      end loop;
    end if;
  end process check;

  -----------------------------------------------------------------------------
  -- stimulus
  -----------------------------------------------------------------------------
  stim : process
    variable s1, s2 : positive := 3;
    variable r   : real;
    variable d   : std_logic_vector(31 downto 0);
    variable cur : natural := 0;        -- 0 list A, 1 list B
    variable on_v : boolean := false;
    constant C_NONE : allow_t := "000000";
    constant C_ON  : std_logic_vector(31 downto 0) := x"00003001";    -- CTRL: overlay, list, write-back
    constant C_OFF : std_logic_vector(31 downto 0) := x"00001001";

    procedure axw(addr : natural; data : std_logic_vector(31 downto 0)) is
    begin
      wait until rising_edge(core_clk);
      awaddr  <= std_logic_vector(to_unsigned(addr, 12));
      wdata   <= data;
      awvalid <= '1';
      wvalid  <= '1';
      bready  <= '1';
      wait until rising_edge(core_clk) and awready = '1';
      awvalid <= '0';
      wvalid  <= '0';
      wait until rising_edge(core_clk) and bvalid = '1';
      bready <= '0';
    end procedure axw;

    procedure axr(addr : natural; data : out std_logic_vector(31 downto 0)) is
    begin
      wait until rising_edge(core_clk);
      araddr  <= std_logic_vector(to_unsigned(addr, 12));
      arvalid <= '1';
      rready  <= '1';
      wait until rising_edge(core_clk) and arready = '1';
      arvalid <= '0';
      wait until rising_edge(core_clk) and rvalid = '1';
      data := rdata;
      rready <= '0';
    end procedure axr;

    procedure frames(n : natural) is
      variable f0 : natural;
    begin
      f0 := out_frames;
      wait until out_frames >= f0 + n;
      wait for 1 us;
    end procedure frames;

    -- wait until the output is picture k for 5 frames (older pictures can wait for the display)
    procedure settle(k : natural; n : natural := 12) is
      variable same : natural := 0;
    begin
      for i in 1 to n + 5 loop
        frames(1);
        same := same + 1 when last_kind = k else 0;
        exit when same = 5;
      end loop;
      assert same = 5 report "the output is picture " & integer'image(last_kind) & ", expected " & integer'image(k)
        severity failure;
    end procedure settle;

    function only(a : natural; b : natural := 9; c : natural := 9; e : natural := 9) return allow_t is
      variable v : allow_t := C_NONE;
    begin
      for i in v'range loop
        if i = a or i = b or i = c or i = e then
          v(i) := '1';
        end if;
        if G_OVERLOAD and (i = 1 or i = 2 or i = 5) and (a = 1 or a = 2 or b = 1 or b = 2 or c = 1 or c = 2) then
          v(i) := '1';                  -- incomplete frames of the direct mode
        end if;
      end loop;
      return v;
    end function only;

    -- G_STRIPS: none or more strips, a random choice before each commit
    procedure strips is
      variable v : unsigned(31 downto 0) := to_unsigned(C_WB, 32);
      variable n : natural;
    begin
      if G_STRIPS then
        uniform(s1, s2, r);
        -- 2 to 6 strips, if the width permits it
        n := 1 + integer(r * 6.0);
        if n > 1 and n < 7 and C_HA mod (32 * n) = 0 then
          v := v + 64 * n + C_HA / (32 * n);
        end if;
        axw(16#2A0#, std_logic_vector(v));
      end if;
    end procedure strips;

    procedure commit(k : natural) is
    begin
      strips;
      -- as the driver: no commit while one is pending
      loop
        axr(16#04C#, d);
        exit when d(0) = '0';
      end loop;
      if k = 0 then
        axw(16#040#, std_logic_vector(to_unsigned(C_LISTS + C_LIST_A, 32)));
      else
        axw(16#040#, std_logic_vector(to_unsigned(C_LISTS + C_LIST_B, 32)));
      end if;
      axw(16#04C#, x"00000001");
    end procedure commit;

    procedure pause is
    begin
      uniform(s1, s2, r);
      wait for r * real(3 * (C_HA + C_HB) * (C_VA + C_VB)) * C_PIX_T;
    end procedure pause;

    procedure direct(k : natural) is   -- the end state of the direct mode
    begin
      if G_OVERLOAD then
        frames(6);
      else
        settle(1 + k);
        allow <= only(1 + k);
        frames(3);
      end if;
    end procedure direct;

    procedure start_on(k : natural) is
    begin
      axw(16#008#, x"00001001");
      commit(k);
      allow <= (others => '1');
      direct(k);
      allow <= only(1 + k, 3 + k);
      axw(16#008#, C_ON);
      settle(3 + k);
      if G_OVERLOAD then
        frames(3);
      end if;
      allow <= only(3 + k);
      frames(3);
    end procedure start_on;
  begin
    s1 := G_SEED + 41;
    wait for 200 ns;
    core_rst <= '0';
    vid_rst  <= '0';
    axr(16#0B8#, d);
    assert d(30) = '1' report "CAPS3 bit 30" severity failure;
    axr(16#2A0#, d);
    assert d = x"00000000" report "WB_BASE after the reset" severity failure;

    -- 1: console
    settle(0);
    allow <= only(0);
    frames(2);
    axw(16#2A0#, std_logic_vector(to_unsigned(C_WB, 32)));
    axr(16#2A0#, d);
    assert unsigned(d) = C_WB report "WB_BASE " & to_hstring(d) severity failure;
    axw(16#008#, x"00003000");          -- without the overlay: no effect
    frames(3);
    axr(16#2A4#, d);
    assert d(3 downto 0) = "0011" report "WB_STAT without the overlay " & to_hstring(d) severity failure;
    axw(16#008#, x"00000000");
    report "console: PASS";

    -- 2: direct, on, off
    start_on(0);
    axr(16#2A4#, d);
    assert d(2 downto 0) = "101" and d(7) = '0' report "WB_STAT in the mode " & to_hstring(d) severity failure;
    axr(16#008#, d);
    assert d = C_ON report "CTRL " & to_hstring(d) severity failure;
    report "on: PASS";
    allow <= only(3, 4);
    commit(1);
    settle(4);
    allow <= only(4);
    frames(3);
    -- as many commits as possible: no frame may be a mixture, the last one stays
    allow <= only(3, 4);
    for i in 1 to 12 loop
      cur := i mod 2;
      commit(cur);
    end loop;
    settle(3 + cur);
    allow <= only(3 + cur);
    frames(2);
    report "lists in the mode: PASS";
    allow <= only(3 + cur, 1 + cur);
    axw(16#008#, C_OFF);
    direct(cur);
    axr(16#2A4#, d);
    assert d(2 downto 1) = "01" report "WB_STAT after the mode " & to_hstring(d) severity failure;
    report "off: PASS";

    -- 3: random changes
    allow <= only(1, 2, 3, 4);
    for i in 1 to G_ROUNDS loop
      uniform(s1, s2, r);
      if r < 0.5 then
        on_v := not on_v;
        if on_v then
          axw(16#008#, C_ON);
        else
          axw(16#008#, C_OFF);
        end if;
      else
        uniform(s1, s2, r);
        cur := integer(r);
        commit(cur);
      end if;
      pause;
    end loop;
    axw(16#008#, C_OFF);
    direct(cur);
    report "random changes: PASS";

    -- 4: the program ends in the mode (the overlay goes off at a random time)
    for i in 0 to 3 loop
      start_on(i mod 2);
      allow <= only(3, 4);
      commit((i + 1) mod 2);
      pause;
      allow <= (others => '1');
      if i mod 2 = 0 then
        axw(16#008#, x"00002000");
      else
        axw(16#008#, x"00000000");
      end if;
      settle(0, 4);
      allow <= only(0);
      frames(4);
      axr(16#2A4#, d);
      assert d(2 downto 1) = "01" report "WB_STAT after the end " & to_hstring(d) severity failure;
    end loop;
    report "end in the mode: PASS";

    -- 5: core reset in the mode, at a random time
    over <= C_PIX * 4 + 512;
    for i in 0 to 2 loop
      start_on(i mod 2);
      allow <= only(3, 4);
      commit((i + 1) mod 2);
      pause;
      allow <= (others => '1');
      core_rst <= '1';
      wait for 100 ns;
      wait until rising_edge(core_clk);
      core_rst <= '0';
      axw(16#2A0#, std_logic_vector(to_unsigned(C_WB, 32)));
      settle(0, 4);
      allow <= only(0);
      frames(3);
    end loop;
    report "core reset in the mode: PASS";

    -- 6: pixel clock reset in the mode
    start_on(0);
    pause;
    allow <= (others => '1');
    vid_rst <= '1';
    wait for 200 ns;
    vid_rst <= '0';
    frames(6);
    if not G_OVERLOAD then
      settle(3);
    end if;
    frames(2);
    allow <= only(3);
    frames(3);
    over <= 0;
    report "pixel clock reset in the mode: PASS";

    -- 7: the reader gets another frame buffer, in the mode and after it
    fb_sel <= 1;
    frames(4);
    fb_sel <= 0;
    frames(4);
    allow <= only(3, 1);
    axw(16#008#, C_OFF);
    direct(0);
    axw(16#008#, x"00000000");
    allow <= (others => '1');
    settle(0);
    allow <= only(0);
    fb_sel <= 1;
    frames(4);
    report "new frame buffer: PASS";

    -- 8: no frame buffer reader (display off): the request stays without effect, the direct mode goes on
    fb_sel <= 0;
    frames(3);
    allow  <= (others => '1');
    axw(16#008#, x"00001001");
    commit(0);
    rd_run <= false;
    frames(3);
    axw(16#008#, C_ON);
    frames(6);
    axr(16#2A4#, d);
    assert d(2) = '0' report "WB_STAT without the reader " & to_hstring(d) severity failure;
    rd_run <= true;
    frames(4);
    settle(3);
    allow <= only(3);
    frames(3);
    report "display off and on: PASS";

    report "tb_sgpu_write_back: PASS (frames: console " & integer'image(hist(0)) & ", direct " & integer'image(hist(1) + hist(2))
           & ", memory " & integer'image(hist(3) + hist(4)) & ", other " & integer'image(hist(5)) & ", pictures "
           & integer'image(pics) & ", strips " & integer'image(n_strip) & ")";
    assert not G_STRIPS or n_strip > 2 report "no strips" severity failure;
    done <= true;
    wait;
  end process stim;

  strip_p : process(core_clk)
    alias keep is << signal .tb_sgpu_write_back.dut.frame_keep : std_logic >>;
    alias frm is << signal .tb_sgpu_write_back.dut.frame_w : std_logic >>;
  begin
    if rising_edge(core_clk) and keep = '1' and frm = '1' then
      n_strip <= n_strip + 1;
    end if;
  end process strip_p;

  state_log : process
    alias en is << signal .tb_sgpu_write_back.dut.wb_reg : std_logic >>;
    alias dir is << signal .tb_sgpu_write_back.dut.wb_dir_p : std_logic >>;
    alias scan is << signal .tb_sgpu_write_back.dut.wb_scan : std_logic >>;
  begin
    wait on en, dir, scan;
    if G_LOG then
      report "frame " & integer'image(out_frames) & ": on " & to_string(en) & ", direct " & to_string(dir) & ", scan " & to_string(scan);
    end if;
  end process state_log;

  wd : process
  begin
    wait until done for 400 ms;
    assert done report "timeout" severity failure;
    wait;
  end process wd;

end architecture sim;
