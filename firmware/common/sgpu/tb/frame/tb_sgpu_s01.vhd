-------------------------------------------------------------------------------
-- Title      : Frame test S01 of the SGPU core
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_s01.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Test S01 of doc/ARCHITECTURE.md section 21 on sgpu_core, with the first
--   additions (test rectangles, pattern, clock stop):
--     1  registers ID and VERSION
--     2  bypass: each output signal is the input of 7 clocks before (data,
--        de, hs, vs), measurement registers, CRC_IN = CRC_OUT = CRC of the
--        test bench
--     3  overlay without rectangles: the same, no line miss
--     4  overlay with 4 rectangles (opaque, translucent, overlap, clip,
--        partial words): each pixel = tb_blend(rectangle, input of 7 clocks
--        before), no line miss, no fill abort
--     5  pattern 0 to 3 without and with rectangles: CRC_OUT = CRC of the
--        test bench, CRC_IN = CRC_OUT without rectangles. A change of the
--        source (input to pattern and back) gives no line miss
--     6  (G_FORMAT 0 only) the pixel clock stops: AXI4-Lite still works,
--        STATUS.video goes to 0. Then the clock and the video come back.
--   G_FORMAT 0: 64 x 24 pixels (fast). G_FORMAT 1: 1280x720p60 of CEA-861
--   (the VTC preset "720p" of the Zybo design). Fill clock 150 MHz, pixel
--   clock 74.25 MHz. The test bench writes PPM images of some output frames
--   into G_OUT_DIR.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_tb_pkg.all;

entity tb_sgpu_s01 is
  generic (
    G_SEED    : integer := 7;
    G_OUT_DIR : string  := ".";
    G_FORMAT  : natural := 0;
    G_FILL_W  : positive := 4     -- pixels for each fill word
    );
end entity tb_sgpu_s01;

architecture sim of tb_sgpu_s01 is

  type tim_t is array (0 to 7) of positive;  -- HA HFP HS HBP VA VFP VS VBP
  function tim return tim_t is
  begin
    if G_FORMAT = 0 then
      return (64, 8, 8, 24, 24, 2, 2, 4);
    else
      return (1280, 110, 40, 220, 720, 5, 5, 20);
    end if;
  end function tim;

  constant T       : tim_t    := tim;
  constant C_HA    : positive := T(0);
  constant C_VA    : positive := T(4);
  constant C_HT    : positive := T(0) + T(1) + T(2) + T(3);
  constant C_VT    : positive := T(4) + T(5) + T(6) + T(7);
  constant C_SX    : positive := C_HA / 64;
  constant C_SY    : positive := C_VA / 24;
  constant C_LAT   : positive := 7;
  constant C_PRESENT : positive := C_HT * C_VT * 6;
  constant C_CORE_T  : time := 6.667 ns;
  constant C_PIX_T   : time := 13.468 ns;

  signal core_clk, vid_clk : std_logic := '0';
  signal core_rst, vid_rst : std_logic := '1';
  signal pclk_run : boolean := true;
  signal done     : boolean := false;

  signal awaddr, araddr : std_logic_vector(11 downto 0) := (others => '0');
  signal awvalid, wvalid, bready, arvalid, rready : std_logic := '0';
  signal awready, wready, bvalid, arready, rvalid : std_logic;
  signal wdata, rdata : std_logic_vector(31 downto 0) := (others => '0');
  signal bresp, rresp : std_logic_vector(1 downto 0);

  signal in_de, in_hs, in_vs : std_logic := '0';
  signal in_data  : std_logic_vector(23 downto 0) := (others => '0');
  signal out_de, out_hs, out_vs : std_logic;
  signal out_data : std_logic_vector(23 downto 0);

  type rect_t is record
    x0, x1, y0, y1 : natural;
    color          : std_logic_vector(31 downto 0);
    en             : boolean;
  end record;
  type rects_t is array (0 to 3) of rect_t;
  signal rects : rects_t := (others => (0, 0, 0, 0, x"00000000", false));

  -- 0 none, 1 output = input, 2 output = blend(rectangles, input)
  signal chk_mode    : natural := 0;
  signal checked     : natural := 0;
  signal out_frames  : natural := 0;
  signal tb_crc_last : unsigned(31 downto 0) := (others => '0');
  signal cap_req     : natural := 0;
  signal cap_done    : natural := 0;

begin

  core_clk <= not core_clk after C_CORE_T / 2 when not done;
  vid_clk  <= not vid_clk after C_PIX_T / 2 when not done and pclk_run;

  dut : entity work.sgpu_core
    generic map (
      G_PPC => 1, G_FILL_W => G_FILL_W, G_MAX_WIDTH => 1280, G_NUM_RECT => 4, G_DIAGNOSTICS => true,
      G_PRESENT_CLKS => C_PRESENT,
      G_H_ACTIVE => T(0), G_H_FP => T(1), G_H_SYNC => T(2), G_H_BP => T(3),
      G_V_ACTIVE => T(4), G_V_FP => T(5), G_V_SYNC => T(6), G_V_BP => T(7))
    port map (
      core_clk_i => core_clk, core_rst_i => core_rst,
      s_axi_awaddr => awaddr, s_axi_awvalid => awvalid, s_axi_awready => awready,
      s_axi_wdata => wdata, s_axi_wstrb => "1111", s_axi_wvalid => wvalid, s_axi_wready => wready,
      s_axi_bresp => bresp, s_axi_bvalid => bvalid, s_axi_bready => bready,
      s_axi_araddr => araddr, s_axi_arvalid => arvalid, s_axi_arready => arready,
      s_axi_rdata => rdata, s_axi_rresp => rresp, s_axi_rvalid => rvalid, s_axi_rready => rready,
      m_axi_araddr => open, m_axi_arlen => open, m_axi_arsize => open, m_axi_arburst => open,
      m_axi_arcache => open, m_axi_arprot => open, m_axi_arvalid => open, m_axi_arready => '0',
      m_axi_rdata => (others => '0'), m_axi_rresp => "00", m_axi_rlast => '0', m_axi_rvalid => '0',
      m_axi_rready => open, irq_o => open,
      vid_clk_i => vid_clk, vid_rst_i => vid_rst,
      in_de_i => in_de, in_hs_i => in_hs, in_vs_i => in_vs, in_data_i => in_data,
      out_de_o => out_de, out_hs_o => out_hs, out_vs_o => out_vs, out_data_o => out_data);

  -----------------------------------------------------------------------------
  -- video source: CEA-861 order (active, front porch, sync, back porch)
  -----------------------------------------------------------------------------
  -- The input starts C_VA / 3 + 1 lines after the pattern generator. On the
  -- Zybo, the DRM display and the pattern generator have such a fixed offset.
  -- A change of the source then starts a frame with a wrong line count.
  source : process(vid_clk)
    variable h, f : natural := 0;
    variable v    : natural := C_VA / 3 + 1;
    variable r, g, b : natural;
  begin
    if rising_edge(vid_clk) then
      if h < C_HA and v < C_VA then
        in_de <= '1';
        r := (h * 13 + v * 7 + f * 5 + G_SEED) mod 256;
        g := (h * 3 + v * 11 + f) mod 256;
        b := (h + v * h + f * 3) mod 256;
        in_data <= std_logic_vector(to_unsigned(r, 8) & to_unsigned(g, 8) & to_unsigned(b, 8));
      else
        in_de   <= '0';
        in_data <= (others => '0');
      end if;
      if h >= T(0) + T(1) and h < T(0) + T(1) + T(2) then in_hs <= '1'; else in_hs <= '0'; end if;
      if v >= T(4) + T(5) and v < T(4) + T(5) + T(6) then in_vs <= '1'; else in_vs <= '0'; end if;
      h := h + 1;
      if h = C_HT then
        h := 0;
        v := v + 1;
        if v = C_VT then
          v := 0;
          f := f + 1;
        end if;
      end if;
    end if;
  end process source;

  -----------------------------------------------------------------------------
  -- output check, CRC and capture
  -----------------------------------------------------------------------------
  check : process
    type hist_t is array (0 to C_LAT) of std_logic_vector(26 downto 0);
    variable hist   : hist_t := (others => (others => '0'));
    variable cur    : std_logic_vector(26 downto 0);
    variable exp    : std_logic_vector(26 downto 0);
    variable ox, oy : natural := 0;
    variable de_d, vs_d, vs_seen : std_logic := '0';
    variable crc    : unsigned(31 downto 0) := (others => '1');
    variable in_frame : boolean := false;
    variable argb   : std_logic_vector(31 downto 0);
    variable a, c, vv : natural;
    variable img    : image_t(0 to C_HA-1, 0 to C_VA-1);
    variable cap    : boolean := false;
    variable cap_id : natural := 0;
  begin
    wait until rising_edge(vid_clk);
    hist(1 to C_LAT) := hist(0 to C_LAT-1);
    hist(0) := in_de & in_hs & in_vs & in_data;
    cur  := out_de & out_hs & out_vs & out_data;
    exp  := hist(C_LAT);

    -- output position
    if out_vs /= vs_d then
      vs_seen := '1';
    end if;
    if out_de = '1' and de_d = '0' then
      ox := 0;
      if vs_seen = '1' then
        vs_seen := '0';
        if in_frame then
          tb_crc_last <= not crc;
          out_frames  <= out_frames + 1;
          if cap then
            ppm_write(G_OUT_DIR & "/s01_" & integer'image(cap_id) & ".ppm", img, C_HA, C_VA);
            cap_done <= cap_id;
            cap      := false;
          end if;
        end if;
        if cap_req /= cap_id then
          cap    := true;
          cap_id := cap_req;
        end if;
        in_frame := true;
        crc      := (others => '1');
        oy       := 0;
      else
        oy := oy + 1;
      end if;
    elsif out_de = '1' then
      ox := ox + 1;
    end if;
    de_d := out_de;
    vs_d := out_vs;

    if out_de = '1' and in_frame then
      for k in 2 downto 0 loop
        crc := tb_crc32_byte(crc, to_integer(unsigned(out_data(k*8+7 downto k*8))));
      end loop;
      if cap and ox < C_HA and oy < C_VA then
        img(ox, oy) := to_integer(unsigned(out_data));
      end if;
    end if;

    if chk_mode /= 0 then
      assert cur(26 downto 24) = exp(26 downto 24)
        report "sync signals are not the input of " & integer'image(C_LAT) & " clocks before"
        severity failure;
      if out_de = '1' then
        if chk_mode = 2 then
          argb := (others => '0');
          for k in 0 to 3 loop
            if rects(k).en and rects(k).y0 <= oy and oy < rects(k).y1
              and rects(k).x0 <= ox and ox < rects(k).x1 and ox < C_HA then
              argb := rects(k).color;
            end if;
          end loop;
          a := to_integer(unsigned(argb(31 downto 24)));
          for k in 0 to 2 loop
            c  := to_integer(unsigned(argb(k*8+7 downto k*8)));
            vv := to_integer(unsigned(exp(k*8+7 downto k*8)));
            exp(k*8+7 downto k*8) := std_logic_vector(to_unsigned(tb_blend(c, vv, a), 8));
          end loop;
        end if;
        assert cur(23 downto 0) = exp(23 downto 0)
          report "pixel (" & integer'image(ox) & "," & integer'image(oy) & ") mode "
                 & integer'image(chk_mode) & ": got " & to_hstring(cur(23 downto 0))
                 & ", expected " & to_hstring(exp(23 downto 0))
          severity failure;
        checked <= checked + 1;
      end if;
    end if;
  end process check;

  -----------------------------------------------------------------------------
  -- stimulus (AXI4-Lite in the fill clock domain)
  -----------------------------------------------------------------------------
  stim : process
    variable d, d2  : std_logic_vector(31 downto 0);
    variable miss0  : std_logic_vector(31 downto 0);
    variable n0     : natural;

    procedure axw(addr : natural; data : std_logic_vector(31 downto 0)) is
    begin
      wait until rising_edge(core_clk);
      awaddr  <= std_logic_vector(to_unsigned(addr, 12));
      wdata   <= data;
      awvalid <= '1';
      wvalid  <= '1';
      bready  <= '1';
      loop
        wait until rising_edge(core_clk);
        exit when awready = '1';
      end loop;
      awvalid <= '0';
      wvalid  <= '0';
      loop
        exit when bvalid = '1';
        wait until rising_edge(core_clk);
      end loop;
      wait until rising_edge(core_clk);
      bready <= '0';
    end procedure axw;

    procedure axr(addr : natural; data : out std_logic_vector(31 downto 0)) is
    begin
      wait until rising_edge(core_clk);
      araddr  <= std_logic_vector(to_unsigned(addr, 12));
      arvalid <= '1';
      rready  <= '1';
      loop
        wait until rising_edge(core_clk);
        exit when arready = '1';
      end loop;
      arvalid <= '0';
      loop
        exit when rvalid = '1';
        wait until rising_edge(core_clk);
      end loop;
      data := rdata;
      wait until rising_edge(core_clk);
      rready <= '0';
    end procedure axr;

    procedure frames(n : natural) is
      variable f0 : natural;
    begin
      f0 := out_frames;
      wait until out_frames >= f0 + n;
      -- the status of the last frame crosses to the fill clock
      for i in 0 to 199 loop
        wait until rising_edge(core_clk);
      end loop;
    end procedure frames;

    procedure check_crc(same : boolean; tag : string) is
      variable ci, co : std_logic_vector(31 downto 0);
    begin
      axr(16#020#, ci);
      axr(16#024#, co);
      assert unsigned(co) = tb_crc_last
        report tag & ": CRC_OUT " & to_hstring(co) & " /= test bench " & to_hstring(tb_crc_last)
        severity failure;
      report tag & ": CRC_IN " & to_hstring(ci) & ", CRC_OUT " & to_hstring(co);
      if same then
        assert ci = co report tag & ": CRC_IN " & to_hstring(ci) & " /= CRC_OUT " & to_hstring(co)
          severity failure;
      else
        assert ci /= co report tag & ": CRC_IN = CRC_OUT with overlay" severity failure;
      end if;
    end procedure check_crc;

    procedure capture(id : natural) is
    begin
      cap_req <= id;
      wait until cap_done = id;
    end procedure capture;

    procedure set_rect(k, x0, x1, y0, y1 : natural; color : std_logic_vector(31 downto 0)) is
    begin
      axw(16#100# + 16*k, std_logic_vector(to_unsigned(x1, 16) & to_unsigned(x0, 16)));
      axw(16#104# + 16*k, std_logic_vector(to_unsigned(y1, 16) & to_unsigned(y0, 16)));
      axw(16#108# + 16*k, color);
      axw(16#10C# + 16*k, x"00000001");
      rects(k) <= (x0, x1, y0, y1, color, true);
    end procedure set_rect;

    procedure rects_off is
    begin
      for k in 0 to 3 loop
        axw(16#10C# + 16*k, x"00000000");
        rects(k).en <= false;
      end loop;
    end procedure rects_off;

  begin
    for i in 0 to 9 loop
      wait until rising_edge(vid_clk);
    end loop;
    core_rst <= '0';
    vid_rst  <= '0';

    -- 1: identification
    axr(16#000#, d);
    assert d = x"53475055" report "ID " & to_hstring(d) severity failure;
    axr(16#004#, d);
    assert d = x"00060000" report "VERSION " & to_hstring(d) severity failure;

    -- 2: bypass
    frames(2);
    chk_mode <= 1;
    frames(2);
    axr(16#00C#, d);
    assert d(0) = '1' report "STATUS.video is 0 with video" severity failure;
    axr(16#010#, d);
    assert unsigned(d(12 downto 0)) = C_HA and unsigned(d(28 downto 16)) = C_VA
      report "VIDEO_SIZE " & to_hstring(d) severity failure;
    axr(16#014#, d);
    assert unsigned(d) = C_HT report "H_TOTAL " & to_hstring(d) severity failure;
    axr(16#018#, d);
    assert unsigned(d) = C_HT * C_VT report "FRAME_CLOCKS " & to_hstring(d) severity failure;
    check_crc(true, "bypass");
    report "S01 bypass: PASS";

    -- 3: overlay without rectangles
    chk_mode <= 0;
    axw(16#008#, x"00000001");
    frames(3);
    chk_mode <= 1;
    axr(16#028#, miss0);
    frames(2);
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments in overlay mode" severity failure;
    check_crc(true, "overlay, no rectangles");
    report "S01 overlay without rectangles: PASS";

    -- 4: overlay with rectangles
    chk_mode <= 0;
    set_rect(0, 4*C_SX, 40*C_SX, 2*C_SY, 20*C_SY, x"FFFF0000");             -- opaque red
    set_rect(1, 10*C_SX + 2, 30*C_SX + 1, 5*C_SY, 15*C_SY, x"80204080");    -- alpha 128
    set_rect(2, 25*C_SX + 3, 63*C_SX, 10*C_SY, 23*C_SY + 1, x"40400010");   -- alpha 64, over 1
    set_rect(3, 50*C_SX + 1, 2000, 0, 3*C_SY, x"FF00FF00");                 -- clipped at the width
    frames(2);
    n0 := checked;
    chk_mode <= 2;
    axr(16#028#, miss0);
    frames(2);
    capture(1);
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments with rectangles" severity failure;
    axr(16#02C#, d);
    assert unsigned(d) = 0 report "FILL_ABORT " & to_hstring(d) severity failure;
    axr(16#030#, d);
    report "S01 overlay with rectangles: PASS, FILL_MAX_CLOCKS " & integer'image(to_integer(unsigned(d)))
           & ", " & integer'image(checked - n0) & " pixels";
    assert checked - n0 >= 2 * C_HA * C_VA report "too few checked pixels" severity failure;

    -- 5: pattern
    chk_mode <= 0;
    rects_off;
    axr(16#028#, miss0);
    for p in 0 to 3 loop
      axw(16#008#, std_logic_vector(to_unsigned(p * 16 + 2, 32)));
      frames(3);
      check_crc(true, "pattern " & integer'image(p));
      if p = 0 then
        capture(2);
      end if;
    end loop;
    axw(16#008#, x"00000002");
    for k in 0 to 3 loop
      axw(16#10C# + 16*k, x"00000001");
      rects(k).en <= true;
    end loop;
    frames(3);
    check_crc(false, "pattern 0 with rectangles");
    capture(3);
    axw(16#008#, x"00000001");
    frames(3);
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments at a change of the source: "
                            & to_hstring(miss0) & " to " & to_hstring(d) severity failure;
    report "S01 pattern: PASS";

    -- 6: pixel clock stop
    if G_FORMAT = 0 then
      axw(16#008#, x"00000000");
      rects_off;
      pclk_run <= false;
      for i in 0 to C_PRESENT + 1000 loop
        wait until rising_edge(core_clk);
      end loop;
      axr(16#000#, d);
      assert d = x"53475055" report "ID with stopped pixel clock" severity failure;
      axr(16#00C#, d);
      assert d(0) = '0' report "STATUS.video is 1 without a pixel clock" severity failure;
      pclk_run <= true;
      vid_rst  <= '1';
      for i in 0 to 7 loop
        wait until rising_edge(vid_clk);
      end loop;
      vid_rst <= '0';
      frames(2);
      chk_mode <= 1;
      frames(2);
      axr(16#00C#, d);
      assert d(0) = '1' report "STATUS.video is 0 after the clock came back" severity failure;
      check_crc(true, "bypass after clock stop");
      report "S01 clock stop: PASS";
    end if;

    report "tb_sgpu_s01: PASS (format " & integer'image(G_FORMAT) & ", "
           & integer'image(checked) & " pixels checked)";
    done <= true;
    wait;
  end process stim;

end architecture sim;
