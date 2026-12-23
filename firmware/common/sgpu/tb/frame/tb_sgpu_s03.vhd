-------------------------------------------------------------------------------
-- Title      : Frame test S03/S09 of the SGPU core (display list)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_s03.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Tests S03 (rectangles: overlap, clip, partial words, empty objects) and
--   S09 (change of the list at the frame start) of doc/ARCHITECTURE.md section
--   21 on sgpu_core, with the rectangles from a display list in memory. An AXI4 read slave model (64 bits, random
--   arready, latency and rvalid gaps) has list A at C_LIST_A and list B at
--   C_LIST_B (text, from sw/tools/sgpu_list_gen.py). G_REF_A and G_REF_B are
--   the overlays of the C reference renderer (sw/tools/sgpu_ref_render).
--     1  overlay, CTRL.list = 1, commit of list A: each output pixel =
--        tb_blend(reference A, input of 7 clocks before) for 2 frames, no
--        line miss, no fill abort, IRQ frame start and swap, SWAP_COUNT
--     2  commit of list B: the swap occurs at a frame start, then each pixel
--        = tb_blend(reference B, input) for 2 frames, irq_o with IRQ_ENABLE,
--        IRQ_STATUS clears with a write
--     3  without a commit, list B stays: 2 more frames
--     4  CTRL.list = 0 (test rectangles, all off): output = input
--     5  CTRL.list = 1 in the middle of a frame: the display list starts at
--        the next frame. The rest of the frame = input (test rectangles),
--        the next frames = tb_blend(reference B, input), no line miss
--   The source has the input offset of S01 (C_VA / 3 + 1 lines). G_FORMAT 0:
--   64 x 24 pixels, G_FORMAT 1: 1280x720p60, G_FORMAT 2: 64 x 24 pixels with
--   a line of 304 pixel clocks (about 610 fill clocks: the lists with options have up
--   to 7 units for each entry, the first lines of a frame then need more list
--   reads than the 210 fill clocks of format 0). The test bench writes PPM
--   images of an output frame of each list into G_OUT_DIR.
--   options: G_HW_SETUP, G_ZBUFFER and G_GOURAUD go to sgpu_core. The
--   references must come from sgpu_ref_render -c with the caps of the
--   options. The test bench checks CAPS (0x078). After list A, LIST_UNSUP
--   (0x07C) must be > 0 if G_UNSUP_A, else 0, and Z_FAIL (0x080) must be
--   > 0 if G_ZFAIL_A, else 0. G_MAXL is the size of a list in words (list B
--   is after list A in the memory if G_MAXL is larger than 0x4000).
--   G_FILL_W goes to sgpu_core. G_FAST_MEM: the slave model has no random
--   arready, latency and rvalid gaps (a rate test of the core without the
--   memory limit).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_tb_pkg.all;

entity tb_sgpu_s03 is
  generic (
    G_SEED    : integer := 7;
    G_OUT_DIR : string  := ".";
    G_FORMAT  : natural := 0;
    G_LIST_A  : string  := "a.hex";
    G_REF_A   : string  := "a_ovl.hex";
    G_LIST_B  : string  := "b.hex";
    G_REF_B   : string  := "b_ovl.hex";
    -- options
    G_HW_SETUP   : boolean  := false;
    G_ZBUFFER    : boolean  := false;
    G_GOURAUD    : boolean  := false;
    G_MAX_ACTIVE : positive := 128;
    G_MAXL       : positive := 16#4000#;
    G_UNSUP_A    : boolean  := false;
    G_ZFAIL_A    : boolean  := false;
    G_FILL_W     : positive := 4;      -- pixels for each fill word
    G_LIST_W     : positive := 64;     -- list port width (64 or 128), for rate tests
    G_FAST_MEM   : boolean  := false;  -- AXI slave model: arready 1, latency 3, no rvalid gaps
    G_Z_FORWARD  : boolean  := false;
    G_BENCH_FRAMES : natural := 0;    -- measure list A under its real line deadline
    G_BENCH_EXPECT_DROP : boolean := false;
    G_CHECK_LIST_A_ONLY : boolean := false;
    G_LINE_CLOCK_SCALE : positive := 1; -- slow scanout for a pixel check without overload
    G_Z_PACKED   : boolean := false;
    G_PLANE_PROFILE : boolean := false;
    G_PLANE_POOL : natural := 0;
    G_GOURAUD_POOL : natural := 0;
    G_RECIP_PLANES : boolean := false;
    G_BLEND_FULL : boolean := false;
    G_Z_FORWARD_2 : boolean := false;
    G_ZFUNC : boolean := false;
    G_SPLIT_COLOR : boolean := false;
    G_FOUR_LINES : boolean := false;
    G_COLOR_HOLD : boolean := false;
    G_SETUP_FAST : boolean := false;   -- sgpu_core G_SETUP_FAST
    G_SETUP_STREAM : natural := 0;    -- sgpu_core G_SETUP_STREAM: plane dividers of the streaming setup
    G_COLOR_MASK : boolean := false;
    G_LOGIC_OP : boolean := false;
    G_SCISSOR : boolean := false;
    G_STENCIL : boolean := false;
    G_TEXTURE : boolean := false;      -- D3: G_TEX is loaded through 0x0B0 / 0x0B4 (256 x 64 texels)
    G_TEX_A4 : boolean := false;       -- 4 bits per texel (2048 words)
    G_PACK_TRI : boolean := false;     -- lists with packed triangles (sgpu_sort_gen -p); also G_HW_SORT, G_HW_INDEX
    G_LANE_HAZ : boolean := false;     -- sgpu_core G_LANE_HAZ
    G_FAST_CLEAR : boolean := false;   -- sgpu_core G_FAST_CLEAR
    G_ABORT_A : boolean := false;      -- the lines of list A do not fit (their pixels must be correct)
    G_POLY_OFFSET : boolean := false;  -- sgpu_core G_POLY_OFFSET (lists of the board scene features need it)
    G_PATTERN : boolean := false;      -- D2: procedural patterns (mode word in G plane 2)
    G_TEX : string := "tex.hex";
    -- D1 n-bit stencil: the state tables of list A and B (32 words), written
    -- through 0x290 .. 0x298 before the commit of each list
    G_STENCIL_BITS : positive := 1;
    G_STAB_A : string := "stab_a.hex";
    G_STAB_B : string := "stab_b.hex";
    G_PACK_FLAT : boolean := false
    );
end entity tb_sgpu_s03;

architecture sim of tb_sgpu_s03 is

  type tim_t is array (0 to 7) of positive;  -- HA HFP HS HBP VA VFP VS VBP
  function tim return tim_t is
  begin
    if G_FORMAT = 0 then
      return (64, 8, 8, 24, 24, 2, 2, 4);
    elsif G_FORMAT = 2 then
      return (64, 8, 8, 224, 24, 2, 2, 4);      -- 64 x 24, long line (lists with options)
    elsif G_FORMAT = 3 then
      return (1920, 88, 44, 148 + 2200 * (G_LINE_CLOCK_SCALE - 1), 1080, 4, 5, 36);
    elsif G_FORMAT = 4 then
      return (320, 16, 32, 132 + 500 * (G_LINE_CLOCK_SCALE - 1), 240, 2, 2, 8);
    else
      return (1280, 110, 40, 220, 720, 5, 5, 20);
    end if;
  end function tim;

  constant T       : tim_t    := tim;
  constant C_HA    : positive := T(0);
  constant C_VA    : positive := T(4);
  constant C_HT    : positive := T(0) + T(1) + T(2) + T(3);
  constant C_VT    : positive := T(4) + T(5) + T(6) + T(7);
  constant C_LAT   : positive := 7;
  constant C_PRESENT : positive := C_HT * C_VT * 6;
  constant C_CORE_T  : time := 6.667 ns;
  constant C_PIX_T   : time := 13.468 ns / (1 + boolean'pos(G_FORMAT = 3));

  -- memory of the slave model: 256 KiB at C_MEM (more for G_MAXL > 0x4000)
  constant C_MEM    : natural := 16#1F000000#;
  constant C_LIST_A : natural := 16#0040#;
  constant C_MAXL   : natural := G_MAXL;            -- words of a list (4096 entries)
  constant C_LIST_B : natural := maximum(16#20000#, C_LIST_A + C_MAXL * 4);
  constant C_WORDS  : natural := maximum(65536, C_LIST_B / 4 + C_MAXL);
  constant C_OPT    : boolean := G_HW_SETUP or G_ZBUFFER or G_GOURAUD;
  constant C_CAPS   : natural := G_MAX_ACTIVE * 65536 + 16 * boolean'pos(G_HW_SETUP and (G_ZBUFFER or G_GOURAUD)) + 4 * boolean'pos(G_GOURAUD)
                                 + 2 * boolean'pos(G_ZBUFFER) + boolean'pos(G_HW_SETUP)
                                 + 16384 * boolean'pos(G_ZBUFFER and (G_Z_FORWARD or G_Z_FORWARD_2))
                                 + 72 * boolean'pos(G_PACK_TRI)   -- G_HW_SORT, G_HW_INDEX
                                 + 256 * G_FILL_W;   -- bits 11:8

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

  impure function load_tex return words_t is
  begin
    if G_TEXTURE then
      return load(G_TEX, 512 * (1 + 3 * boolean'pos(G_TEX_A4)));
    end if;
    return (0 to 0 => 0);
  end function load_tex;
  constant C_TEX : words_t := load_tex;
  impure function load_stab(name : string) return words_t is
  begin
    if G_STENCIL and G_STENCIL_BITS > 1 then
      return load(name, 32);
    end if;
    return (0 to 31 => 0);
  end function load_stab;
  constant C_STAB_A : words_t := load_stab(G_STAB_A);
  constant C_STAB_B : words_t := load_stab(G_STAB_B);
  signal core_clk, vid_clk : std_logic := '0';
  signal core_rst, vid_rst : std_logic := '1';
  signal pclk_run : boolean := true;
  signal done     : boolean := false;

  signal awaddr, araddr : std_logic_vector(11 downto 0) := (others => '0');
  signal awvalid, wvalid, bready, arvalid, rready : std_logic := '0';
  signal awready, wready, bvalid, arready, rvalid : std_logic;
  signal wdata, rdata : std_logic_vector(31 downto 0) := (others => '0');
  signal bresp, rresp : std_logic_vector(1 downto 0);

  signal m_araddr  : std_logic_vector(31 downto 0);
  signal m_arlen   : std_logic_vector(7 downto 0);
  signal m_arsize  : std_logic_vector(2 downto 0);
  signal m_arburst : std_logic_vector(1 downto 0);
  signal m_arvalid, m_rready : std_logic;
  signal m_arready : std_logic := '0';
  signal m_rdata   : std_logic_vector(G_LIST_W-1 downto 0) := (others => '0');
  signal m_rlast, m_rvalid : std_logic := '0';
  signal irq       : std_logic;

  signal in_de, in_hs, in_vs : std_logic := '0';
  signal in_data  : std_logic_vector(23 downto 0) := (others => '0');
  signal out_de, out_hs, out_vs : std_logic;
  signal out_data : std_logic_vector(23 downto 0);

  -- 0 none, 1 output = input, 2 output = blend(reference of ref_sel, input)
  signal chk_mode    : natural := 0;
  signal ref_sel     : natural := 1;
  signal checked     : natural := 0;
  signal out_frames  : natural := 0;
  signal tb_crc_last : unsigned(31 downto 0) := (others => '0');
  signal cap_req     : natural := 0;
  signal cap_done    : natural := 0;

  type q_t is record
    addr, len : natural;
    t         : time;
  end record q_t;
  type q_arr_t is array (0 to 15) of q_t;
  signal q : q_arr_t;
  signal ar_cnt, r_cnt : natural := 0;

begin

  core_clk <= not core_clk after C_CORE_T / 2 when not done;
  vid_clk  <= not vid_clk after C_PIX_T / 2 when not done and pclk_run;

  dut : entity work.sgpu_core
    generic map (
      G_PPC => 1, G_FILL_W => G_FILL_W, G_MAX_WIDTH => maximum(1280, C_HA), G_NUM_RECT => 4,
      G_LIST_DATA_W => G_LIST_W, G_MAX_ACTIVE => G_MAX_ACTIVE, G_PRESENT_CLKS => C_PRESENT,
      G_H_ACTIVE => T(0), G_H_FP => T(1), G_H_SYNC => T(2), G_H_BP => T(3),
      G_V_ACTIVE => T(4), G_V_FP => T(5), G_V_SYNC => T(6), G_V_BP => T(7),
      G_HW_SETUP => G_HW_SETUP, G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD,
      G_Z_FORWARD => G_Z_FORWARD, G_Z_PACKED => G_Z_PACKED,
      G_PLANE_POOL => G_PLANE_POOL, G_GOURAUD_POOL => G_GOURAUD_POOL,
      G_RECIP_PLANES => G_RECIP_PLANES, G_BLEND_FULL => G_BLEND_FULL,
      G_Z_FORWARD_2 => G_Z_FORWARD_2, G_ZFUNC => G_ZFUNC,
      G_COLOR_MASK => G_COLOR_MASK,
      G_LOGIC_OP => G_LOGIC_OP, G_SCISSOR => G_SCISSOR, G_STENCIL => G_STENCIL,
      G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT, G_HW_SORT => G_PACK_TRI, G_HW_INDEX => G_PACK_TRI,
      G_TEXTURE => G_TEXTURE, G_TEX_A4 => G_TEX_A4, G_PATTERN => G_PATTERN, G_STENCIL_BITS => G_STENCIL_BITS,
      G_SPLIT_COLOR => G_SPLIT_COLOR, G_FOUR_LINES => G_FOUR_LINES, G_COLOR_HOLD => G_COLOR_HOLD,
      G_SETUP_FAST => G_SETUP_FAST, G_SETUP_STREAM => G_SETUP_STREAM, G_LANE_HAZ => G_LANE_HAZ, G_FAST_CLEAR => G_FAST_CLEAR,
                 G_POLY_OFFSET => G_POLY_OFFSET)
    port map (
      core_clk_i => core_clk, core_rst_i => core_rst,
      s_axi_awaddr => awaddr, s_axi_awvalid => awvalid, s_axi_awready => awready,
      s_axi_wdata => wdata, s_axi_wstrb => "1111", s_axi_wvalid => wvalid, s_axi_wready => wready,
      s_axi_bresp => bresp, s_axi_bvalid => bvalid, s_axi_bready => bready,
      s_axi_araddr => araddr, s_axi_arvalid => arvalid, s_axi_arready => arready,
      s_axi_rdata => rdata, s_axi_rresp => rresp, s_axi_rvalid => rvalid, s_axi_rready => rready,
      m_axi_araddr => m_araddr, m_axi_arlen => m_arlen, m_axi_arsize => m_arsize,
      m_axi_arburst => m_arburst, m_axi_arcache => open, m_axi_arprot => open,
      m_axi_arvalid => m_arvalid, m_axi_arready => m_arready,
      m_axi_rdata => m_rdata, m_axi_rresp => "00", m_axi_rlast => m_rlast, m_axi_rvalid => m_rvalid,
      m_axi_rready => m_rready, irq_o => irq,
      vid_clk_i => vid_clk, vid_rst_i => vid_rst,
      in_de_i => in_de, in_hs_i => in_hs, in_vs_i => in_vs, in_data_i => in_data,
      out_de_o => out_de, out_hs_o => out_hs, out_vs_o => out_vs, out_data_o => out_data);

  -----------------------------------------------------------------------------
  -- AXI4 read slave model (the checks of the bursts are in tb_sgpu_list_fetch)
  -----------------------------------------------------------------------------
  ar_p : process
    variable s1, s2 : positive := 5;
    variable r      : real;
  begin
    s1 := G_SEED + 3;
    loop
      wait until rising_edge(core_clk);
      if m_arvalid = '1' and m_arready = '1' then
        assert m_arburst = "01" and 2**to_integer(unsigned(m_arsize)) = G_LIST_W / 8 report "burst is not INCR of the port width" severity failure;
        uniform(s1, s2, r);
        q(ar_cnt mod 16) <= (to_integer(unsigned(m_araddr)) - C_MEM, to_integer(unsigned(m_arlen)) + 1,
                             now + (3 + integer(r * 30.0) * boolean'pos(not G_FAST_MEM)) * C_CORE_T);
        ar_cnt <= ar_cnt + 1;
      end if;
      uniform(s1, s2, r);
      m_arready <= '1' when r < 0.6 or G_FAST_MEM else '0';
    end loop;
  end process ar_p;

  r_p : process
    variable mem    : words_t(0 to C_WORDS-1) := (others => integer'low);
    variable la, lb : words_t(0 to C_MAXL-1);
    variable s1, s2 : positive := 9;
    variable r      : real;
    variable b      : q_t;
    variable k      : natural;
  begin
    la := load(G_LIST_A, C_MAXL);
    lb := load(G_LIST_B, C_MAXL);
    mem(C_LIST_A / 4 to C_LIST_A / 4 + C_MAXL - 1) := la;
    mem(C_LIST_B / 4 to C_LIST_B / 4 + C_MAXL - 1) := lb;
    s1 := G_SEED + 17;
    loop
      wait until rising_edge(core_clk);
      assert m_rready = '1' report "rready is 0" severity failure;
      m_rvalid <= '0';
      m_rlast  <= '0';
      if r_cnt < ar_cnt then
        b := q(r_cnt mod 16);
        if now >= b.t then
          k := 0;
          while k < b.len loop
            uniform(s1, s2, r);
            if r < 0.8 or G_FAST_MEM then
              for j in 0 to G_LIST_W / 32 - 1 loop
                m_rdata(32*j+31 downto 32*j) <= to_word(mem(b.addr / 4 + (G_LIST_W / 32) * k + j));
              end loop;
              m_rvalid <= '1';
              m_rlast  <= '1' when k = b.len - 1 else '0';
              k := k + 1;
            else
              m_rvalid <= '0';
              m_rlast  <= '0';
            end if;
            wait until rising_edge(core_clk);
          end loop;
          m_rvalid <= '0';
          m_rlast  <= '0';
          r_cnt    <= r_cnt + 1;
        end if;
      end if;
    end loop;
  end process r_p;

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
    variable ref_a  : words_t(0 to C_HA * C_VA - 1) := load(G_REF_A, C_HA * C_VA);
    variable ref_b  : words_t(0 to C_HA * C_VA - 1) := load(G_REF_B, C_HA * C_VA);
    variable eff    : natural := 0;          -- the check mode of this pixel
    variable sw3    : boolean := false;      -- mode 3: the frame start was seen
  begin
    wait until rising_edge(vid_clk);
    hist(1 to C_LAT) := hist(0 to C_LAT-1);
    hist(0) := in_de & in_hs & in_vs & in_data;
    cur  := out_de & out_hs & out_vs & out_data;
    exp  := hist(C_LAT);

    -- check mode 3: mode 1 to the end of the frame, then mode 2
    if chk_mode /= 3 then
      eff := chk_mode;
      sw3 := false;
    elsif not sw3 then
      eff := 1;
    end if;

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
            ppm_write(G_OUT_DIR & "/s03_" & integer'image(cap_id) & ".ppm", img, C_HA, C_VA);
            cap_done <= cap_id;
            cap      := false;
          end if;
        end if;
        if cap_req /= cap_id then
          cap    := true;
          cap_id := cap_req;
        end if;
        in_frame := true;
        if chk_mode = 3 then
          sw3 := true;
          eff := 2;
        end if;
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

    if eff /= 0 then
      assert cur(26 downto 24) = exp(26 downto 24)
        report "sync signals are not the input of " & integer'image(C_LAT) & " clocks before"
        severity failure;
      if out_de = '1' then
        if eff = 2 then
          if ref_sel = 1 then
            argb := to_word(ref_a(oy * C_HA + ox));
          else
            argb := to_word(ref_b(oy * C_HA + ox));
          end if;
          a := to_integer(unsigned(argb(31 downto 24)));
          for k in 0 to 2 loop
            c  := to_integer(unsigned(argb(k*8+7 downto k*8)));
            vv := to_integer(unsigned(exp(k*8+7 downto k*8)));
            exp(k*8+7 downto k*8) := std_logic_vector(to_unsigned(tb_blend(c, vv, a), 8));
          end loop;
        end if;
        assert cur(23 downto 0) = exp(23 downto 0)
 report "pixel (" & integer'image(ox) & "," & integer'image(oy) & ") mode "
                 & integer'image(eff) & " list " & integer'image(ref_sel) & ": got " & to_hstring(cur(23 downto 0))
                 & ", expected " & to_hstring(exp(23 downto 0))
          severity failure;
        checked <= checked + 1;
      end if;
    end if;
  end process check;

  -----------------------------------------------------------------------------
  -- stimulus (AXI4-Lite in the fill clock domain)
  -----------------------------------------------------------------------------
  plane_profile_g : if G_PLANE_PROFILE generate
    alias active_write is << signal .tb_sgpu_s03.dut.walker.we : std_logic >>;
    alias active_index is << signal .tb_sgpu_s03.dut.walker.wr_cnt : natural >>;
    alias has_z is << signal .tb_sgpu_s03.dut.walker.q_fz : std_logic >>;
    alias has_g is << signal .tb_sgpu_s03.dut.walker.q_fg : std_logic >>;
  begin
    profile_p : process
      variable z_count, g_count, both, planes : natural := 0;
      variable max_z, max_g, max_both, max_planes : natural := 0;
    begin
      wait on core_clk, done;
      if rising_edge(core_clk) and active_write = '1' then
        if active_index = 0 then
          z_count := 0;
          g_count := 0;
          both := 0;
          planes := 0;
        end if;
        z_count := z_count + boolean'pos(has_z = '1');
        g_count := g_count + boolean'pos(has_g = '1');
        both := both + boolean'pos(has_z = '1' and has_g = '1');
        planes := planes + boolean'pos(has_z = '1' or has_g = '1');
        max_z := maximum(max_z, z_count);
        max_g := maximum(max_g, g_count);
        max_both := maximum(max_both, both);
        max_planes := maximum(max_planes, planes);
      end if;
      if done then
        report "active plane peaks: Z " & integer'image(max_z) & ", Gouraud " & integer'image(max_g)
               & ", both " & integer'image(max_both) & ", either " & integer'image(max_planes);
        wait;
      end if;
    end process;
  end generate plane_profile_g;

  stim : process
    variable d, d2  : std_logic_vector(31 downto 0);
    variable expected_caps2, expected_caps3 : std_logic_vector(31 downto 0);
    variable miss0  : std_logic_vector(31 downto 0);
    variable n0, sw0 : natural;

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

    procedure capture(id : natural) is
    begin
      cap_req <= id;
      wait until cap_done = id;
    end procedure capture;

    procedure counters(tag : string; expect_drop : boolean := false) is
      variable a, b2, c2, e, f : std_logic_vector(31 downto 0);
    begin
      axr(16#060#, a);
      axr(16#064#, b2);
      axr(16#068#, c2);
      axr(16#06C#, e);
      axr(16#030#, f);
      report tag & ": WALK_SPANS " & integer'image(to_integer(unsigned(a))) & ", WALK_DROP "
             & integer'image(to_integer(unsigned(b2))) & ", WALK_ACTIVE_MAX "
             & integer'image(to_integer(unsigned(c2))) & ", LIST_ENTRIES "
             & integer'image(to_integer(unsigned(e))) & ", FILL_MAX_CLOCKS "
             & integer'image(to_integer(unsigned(f)));
      assert (unsigned(b2) /= 0) = expect_drop
        report tag & ": unexpected WALK_DROP " & integer'image(to_integer(unsigned(b2))) severity failure;
      if C_OPT then
        axr(16#07C#, a);
        axr(16#080#, b2);
        axr(16#034#, c2);
        axr(16#038#, e);
        report tag & ": LIST_UNSUP " & integer'image(to_integer(unsigned(a))) & ", Z_FAIL "
               & integer'image(to_integer(unsigned(b2))) & ", FILL_OPAQUE "
               & integer'image(to_integer(unsigned(c2))) & ", FILL_BLEND "
               & integer'image(to_integer(unsigned(e)));
      end if;
    end procedure counters;

  begin
    for i in 0 to 9 loop
      wait until rising_edge(vid_clk);
    end loop;
    core_rst <= '0';
    vid_rst  <= '0';

    axr(16#004#, d);
    assert d = x"00060000" report "VERSION " & to_hstring(d) severity failure;
    axr(16#078#, d);
    assert unsigned(d) = to_unsigned(C_CAPS, 32) report "CAPS " & to_hstring(d) severity failure;
    expected_caps2 := (others => '0');
    if G_ZFUNC then expected_caps2(22) := '1'; end if;
    if G_COLOR_MASK then expected_caps2(30) := '1'; end if;
    if G_LOGIC_OP then expected_caps2(31) := '1'; end if;
    axr(16#0BC#, d);
    assert d = expected_caps2
      report "CAPS2 " & to_hstring(d) severity failure;
    expected_caps3 := (others => '0');
    if G_SCISSOR then expected_caps3(0) := '1'; end if;
    if G_STENCIL then expected_caps3(1) := '1'; end if;
    if G_BLEND_FULL then expected_caps3(2) := '1'; end if;
    if G_TEXTURE then expected_caps3(11 downto 3) := x"6" & x"8" & '1'; end if;
    if G_TEXTURE and G_TEX_A4 then expected_caps3(16) := '1'; end if;
    if G_PATTERN then expected_caps3(17) := '1'; end if;
    if G_PACK_TRI then expected_caps3(24) := '1'; end if;
    if G_HW_SETUP and G_ZBUFFER and G_POLY_OFFSET then expected_caps3(22) := '1'; end if;
    if G_HW_SETUP and (G_BLEND_FULL or G_COLOR_MASK or G_LOGIC_OP or G_SCISSOR or G_STENCIL) then
      expected_caps3(18) := '1';   -- SGPU_CAPS3_RASTER
    end if;
    if G_STENCIL and G_STENCIL_BITS > 1 then
      expected_caps3(15 downto 12) := std_logic_vector(to_unsigned(G_STENCIL_BITS, 4));
    end if;
    axr(16#0B8#, d);
    assert d = expected_caps3
      report "CAPS3 " & to_hstring(d) severity failure;
    if G_TEXTURE then
      axw(16#0B0#, x"00000000");
      for i in C_TEX'range loop
        axw(16#0B4#, to_word(C_TEX(i)));
      end loop;
    end if;

    -- 1: list A
    if G_STENCIL and G_STENCIL_BITS > 1 then
      axw(16#290#, x"00000000");
      for k in 0 to 15 loop
        axw(16#294#, to_word(C_STAB_A(2 * k)));
        axw(16#298#, to_word(C_STAB_A(2 * k + 1)));
      end loop;
    end if;
    axw(16#040#, std_logic_vector(to_unsigned(C_MEM + C_LIST_A, 32)));
    axr(16#040#, d);
    assert unsigned(d) = C_MEM + C_LIST_A report "LIST_NEXT " & to_hstring(d) severity failure;
    axw(16#04C#, x"00000001");
    axr(16#00C#, d);
    assert d(1) = '1' report "STATUS.pending is 0 after COMMIT" severity failure;
    axw(16#008#, x"00001001");                     -- overlay, display list
    frames(3);
    axr(16#044#, d);
    assert unsigned(d) = C_MEM + C_LIST_A report "LIST_ACTIVE " & to_hstring(d) severity failure;
    axr(16#04C#, d);
    assert d(0) = '0' report "COMMIT still pending" severity failure;
    axr(16#050#, d);
    assert d(1 downto 0) = "11" report "IRQ_STATUS " & to_hstring(d) severity failure;
    assert irq = '0' report "irq_o without IRQ_ENABLE" severity failure;
    axr(16#058#, d);
    assert unsigned(d) = 1 report "SWAP_COUNT " & to_hstring(d) severity failure;
    if G_BENCH_FRAMES > 0 then
      axr(16#028#, miss0);
      axw(16#008#, x"00001101");  -- clear counters, keep list enabled
      frames(G_BENCH_FRAMES);
      counters("benchmark list A", G_BENCH_EXPECT_DROP);
      axr(16#02C#, d);
      report "benchmark: " & integer'image(G_BENCH_FRAMES) & " frames, FILL_ABORT "
             & integer'image(to_integer(unsigned(d)));
      axr(16#028#, d2);          -- LINE_MISS has no clear: the difference
      report "benchmark: LINE_MISS " & integer'image(to_integer(unsigned(d2) - unsigned(miss0)));
      done <= true;
      wait;
    end if;
    axr(16#028#, miss0);
    axr(16#02C#, d);
    report "before the check of list A: LINE_MISS " & to_hstring(miss0) & ", FILL_ABORT " & to_hstring(d) severity note;
    n0 := checked;
    ref_sel  <= 1;
    chk_mode <= 2;
    frames(2);
    capture(1);
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments with list A" severity failure;
    counters("list A");
    axr(16#02C#, d);
    assert (unsigned(d) /= 0) = G_ABORT_A report "FILL_ABORT " & to_hstring(d) severity failure;
    axr(16#07C#, d);
    assert (unsigned(d) /= 0) = G_UNSUP_A report "LIST_UNSUP after list A " & to_hstring(d) severity failure;
    axr(16#080#, d);
    assert (unsigned(d) /= 0) = G_ZFAIL_A report "Z_FAIL after list A " & to_hstring(d) severity failure;
    assert checked - n0 >= 2 * C_HA * C_VA report "too few checked pixels" severity failure;
    report "S03 list A: PASS";
    if G_CHECK_LIST_A_ONLY then
      report "tb_sgpu_s03: PASS (list A, " & integer'image(checked - n0) & " pixels checked)";
      done <= true;
      wait;
    end if;

    -- 2: list B, swap interrupt
    axw(16#050#, x"00000003");                     -- clear
    axw(16#054#, x"00000002");                     -- enable: swap
    axr(16#050#, d);
    assert irq = '0' and d(1) = '0' report "IRQ_STATUS.swap without a swap" severity failure;
    axr(16#058#, d);
    sw0 := to_integer(unsigned(d));
    if G_STENCIL and G_STENCIL_BITS > 1 then
      -- the table of list B while list A is on the screen (active from the swap)
      axw(16#290#, x"00000000");
      for k in 0 to 15 loop
        axw(16#294#, to_word(C_STAB_B(2 * k)));
        axw(16#298#, to_word(C_STAB_B(2 * k + 1)));
      end loop;
    end if;
    axw(16#040#, std_logic_vector(to_unsigned(C_MEM + C_LIST_B, 32)));
    axw(16#04C#, x"00000001");
    -- the swap occurs at the frame start of the fill side (2 lines before
    -- the first output line), then the next output frame uses list B
    chk_mode <= 0;
    wait until irq = '1';
    axr(16#058#, d);
    assert to_integer(unsigned(d)) = sw0 + 1 report "SWAP_COUNT after the swap " & to_hstring(d) severity failure;
    axr(16#044#, d);
    assert unsigned(d) = C_MEM + C_LIST_B report "LIST_ACTIVE after the swap " & to_hstring(d) severity failure;
    axw(16#050#, x"00000002");
    axr(16#050#, d);
    assert irq = '0' and d(1) = '0' report "irq_o after the clear" severity failure;
    frames(1);
    axr(16#028#, miss0);
    n0 := checked;
    ref_sel  <= 2;
    chk_mode <= 2;
    frames(2);
    capture(2);
    -- 3: no commit, list B stays
    frames(2);
    axr(16#058#, d);
    assert to_integer(unsigned(d)) = sw0 + 1 report "SWAP_COUNT without a commit " & to_hstring(d) severity failure;
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments with list B" severity failure;
    counters("list B");
    assert checked - n0 >= 4 * C_HA * C_VA report "too few checked pixels" severity failure;
    report "S03 list B: PASS";

    -- 4: test rectangles (all off)
    chk_mode <= 0;
    axw(16#008#, x"00000001");
    frames(3);
    chk_mode <= 1;
    frames(2);
    report "S03 test rectangles: PASS";

    -- 5: CTRL.list = 1 in the middle of a frame (list B is active)
    axr(16#028#, miss0);
    n0 := checked;
    chk_mode <= 3;
    axw(16#008#, x"00001001");
    frames(3);
    chk_mode <= 0;
    axr(16#028#, d);
    assert d = miss0 report "LINE_MISS increments at the start of the list path" severity failure;
    -- the window starts in a frame and ends a short time after the start
    -- of the third frame: about 3 frames, a few pixels more or less
    assert checked - n0 >= 3 * C_HA * C_VA - C_HA
      report "too few checked pixels: " & integer'image(checked - n0) severity failure;
    report "S03 list start in a frame: PASS";

    report "tb_sgpu_s03: PASS (format " & integer'image(G_FORMAT) & ", "
           & integer'image(checked) & " pixels checked)";
    done <= true;
    wait;
  end process stim;

end architecture sim;
