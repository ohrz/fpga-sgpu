-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_list_fetch with the options
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_list_fetch_m5.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The entry slots of sgpu_list_fetch (format v3, doc/ARCHITECTURE.md
--   section 7.5, sgpu_list_pkg) in all 8 configurations of G_HW_SETUP,
--   G_ZBUFFER and G_GOURAUD. One fetcher for each configuration, each with
--   an AXI4 read slave model (random arready, latency and rvalid gaps) and
--   a walker model (random n_rd). All read the same random list of C_N
--   entries:
--     RECT, TRAP, TRAP with S, Z, G and all combinations (2 to 7 units),
--     TRI (3 units) with and without the Z and G flags (up to 7 units),
--     bad entries (a unit after unit 0 that is not C_OP_CONT: the fetcher
--     drops the entry and reads that unit as unit 0 of a new entry),
--     random flags (ZW, CULL, reserved) and random reserved bits in word 0
--     of the units after unit 0.
--   An independent model (the rules of sgpu_ref.c entry_at, written as a
--   walk over the units) gives the expected entries of each configuration:
--   the slots, the skipped units, the dropped entries (counter unsup_o) and
--   the flags of the options that are off (0). The test compares the bits
--   of f_slot_mask in the slots with a unit; all other bits of
--   f_slot_mask have no defined value, the bits outside it must be 0.
--   Cases of each configuration:
--     1  the full list, then the END entry stays at the head
--     2  list_max at 24 positions, also in the middle of entries of 3 to 7
--        units: the fetcher drops the cut entry, then END
--   G_PTRI: the list also has packed triangles (C_OP_PTRI, 2 to 4 units);
--   G_PACK_TRI goes to the fetcher, which gives the slots of the TRI (without
--   it a PTRI is an unknown entry). G_RASTER: the raster and offset options
--   of the fetcher (their bits of word 0 of the slots 1 and Z).
--   unsup_o must count each dropped entry (TRI or TRAP with S without
--   G_HW_SETUP, TRI with the Z or G flag) of the full list once.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

use work.sgpu_list_pkg.all;

entity tb_sgpu_list_fetch_m5 is
  generic (
    G_SEED    : integer := 7;
    G_OUT_DIR : string  := ".";
    G_PTRI     : boolean := false;
    G_PACK_TRI : boolean := false;
    G_RASTER   : boolean := false;
    G_PACK_FLAT : boolean := false
    );
end entity tb_sgpu_list_fetch_m5;

architecture sim of tb_sgpu_list_fetch_m5 is

  constant C_T     : time := 6.667 ns;
  constant C_N     : natural := 600;                    -- entries of the list
  constant C_MAXU  : natural := C_N * 7 + 1;            -- units of the list
  constant C_MEM   : unsigned(31 downto 0) := x"1F00_0000";
  constant C_BASE  : natural := 16#0050#;               -- byte offset of the list
  constant C_MAXW  : natural := 7 * 128;                -- bits of the largest entry

  type units_t is array (natural range <>) of unit_t;
  type list_t is record
    u : units_t(0 to C_MAXU-1);
    n : natural;                                        -- units without END
  end record list_t;
  type list_ptr is access list_t;

  -- random 32-bit word
  procedure rnd32(variable s1, s2 : inout positive; variable w : out std_logic_vector(31 downto 0)) is
    variable r : real;
  begin
    uniform(s1, s2, r);
    w(15 downto 0) := std_logic_vector(to_unsigned(integer(trunc(r * 65536.0)) mod 65536, 16));
    uniform(s1, s2, r);
    w(31 downto 16) := std_logic_vector(to_unsigned(integer(trunc(r * 65536.0)) mod 65536, 16));
  end procedure rnd32;

  -- the random list (the same for each configuration)
  impure function make_list(seed : integer) return list_ptr is
    variable p      : list_ptr := new list_t;
    variable s1, s2 : positive := 3;
    variable r      : real;
    variable w      : std_logic_vector(31 downto 0);
    variable u      : unit_t;
    variable kind   : natural;
    variable op     : std_logic_vector(7 downto 0);
    variable fl     : std_logic_vector(7 downto 0);
    variable n, bad : natural;
  begin
    s1 := seed + 101;
    p.n := 0;
    for e in 0 to C_N-1 loop
      uniform(s1, s2, r);
      kind := integer(trunc(r * real(5 + 2 * f_b2n(G_PTRI))));
      uniform(s1, s2, r);
      fl := std_logic_vector(to_unsigned(integer(trunc(r * 256.0)) mod 256, 8));
      case kind is
        when 0 => op := C_OP_RECT;
        when 1 | 2 | 3 => op := C_OP_TRAP;
        when 4 => op := C_OP_TRI;
        when others => op := C_OP_PTRI;
      end case;
      if G_PACK_FLAT and kind = 5 then
        op := C_OP_PFLAT;
        fl(C_F_Z-16) := '1';
        fl(C_F_G-16) := '0';
      end if;
      rnd32(s1, s2, w);
      u := (others => '0');
      u(31 downto 24) := op;
      u(23 downto 16) := fl;
      u(15 downto 0)  := w(15 downto 0);
      for k in 1 to 3 loop
        rnd32(s1, s2, w);
        u(k*32+31 downto k*32) := w;
      end loop;
      p.u(p.n) := u;
      n := unit_count(u);
      if op = C_OP_PFLAT then n := 2 + f_b2n(u(C_F_R) = '1'); end if;
      -- a bad entry: one unit after unit 0 is not C_OP_CONT (about 4 %)
      bad := 0;
      uniform(s1, s2, r);
      if n > 1 and r < 0.04 then
        uniform(s1, s2, r);
        bad := 1 + integer(trunc(r * real(n - 1)));
      end if;
      for k in 1 to n-1 loop
        rnd32(s1, s2, w);
        u(31 downto 0) := C_OP_CONT & w(23 downto 0);
        if k = bad then
          u(31 downto 24) := C_OP_RECT;   -- read as unit 0 of a RECT entry
        end if;
        for j in 1 to 3 loop
          rnd32(s1, s2, w);
          u(j*32+31 downto j*32) := w;
        end loop;
        if k = 1 and (op = C_OP_PTRI or op = C_OP_PFLAT) and fl(C_F_R - 16) = '1' then
          u(95 downto 64) := p.u(p.n)(95 downto 64);    -- the raster unit repeats the color (sgpu_list.h)
        end if;
        p.u(p.n + k) := u;
      end loop;
      p.n := p.n + n;
    end loop;
    p.u(p.n) := (others => '0');                        -- END
    return p;
  end function make_list;

  -- expected entries of a configuration for the first m units (m = 0: all)
  type exp_t is record
    e     : std_logic_vector(C_MAXW-1 downto 0);
    d     : std_logic_vector(C_MAXW-1 downto 0);        -- the slots with a defined value
    is_end : boolean;
  end record exp_t;
  type exps_t is array (0 to C_N + C_MAXU) of exp_t;
  type exps_ptr is access exps_t;

  -- a PTRI (units 0 .. 3 in u) as the slots of its TRI: the format of sgpu_list.h, written out
  type u4_t is array (0 to 3) of unit_t;
  procedure unpack(u : u4_t; zb, gr : boolean; e, d : inout std_logic_vector) is
    variable r, v, l : unit_t := (others => '0');
    variable n  : natural := 1;
    variable c  : unsigned(71 downto 0);                 -- colors of the vertices 0, 1, 2
    variable si : natural;

    function s18(a : std_logic_vector(17 downto 0)) return std_logic_vector is
      variable w : std_logic_vector(31 downto 0) := (others => a(17));
    begin
      w(17 downto 0) := a;
      return w;
    end function s18;
    -- Independent integer oracle: nearest representative, tie goes down.
    function near(a : std_logic_vector(15 downto 0); lo : std_logic_vector(9 downto 0)) return std_logic_vector is
      constant x : integer := to_integer(signed(a));
      constant y : integer := to_integer(unsigned(lo));
    begin
      return std_logic_vector(to_signed(x + ((y - x + 512) mod 1024) - 512, 32));
    end function;
  begin
    if u(0)(C_F_R) = '1' then
      r := u(1);
      n := 2;
    end if;
    v := u(n);
    if n < 3 then
      l := u(n + 1);
    end if;
    e(31 downto 24)  := C_OP_TRI;
    e(C_F_R)         := '0';
    e(127 downto 96) := r(127 downto 96);
    e(128+31 downto 128)  := x"FF" & r(23 downto 0);
    e(128+63 downto 160)  := s18(u(0)(96+17 downto 96));
    e(128+95 downto 192)  := s18(v(21 downto 18) & u(0)(127 downto 114));
    e(128+127 downto 224) := s18(v(17 downto 0));
    d(255 downto 128)     := (others => '1');
    e(256+63 downto 256+32)  := s18(v(49 downto 32));
    e(256+95 downto 256+64)  := s18(v(81 downto 64));
    e(256+127 downto 256+96) := s18(v(113 downto 96));
    d(256+127 downto 256+32) := (others => '1');         -- word 0 has no function in a TRI
    if u(0)(31 downto 24) = C_OP_PFLAT then
      e(47 downto 32) := x"0000";
      e(191 downto 160) := std_logic_vector(resize(signed(u(0)(47 downto 32)),32));
      e(223 downto 192) := std_logic_vector(resize(signed(u(0)(111 downto 96)),32));
      e(255 downto 224) := near(u(0)(47 downto 32),u(0)(121 downto 112));
      e(319 downto 288) := near(u(0)(111 downto 96),v(3 downto 0) & u(0)(127 downto 122));
      e(351 downto 320) := near(u(0)(47 downto 32),v(13 downto 4));
      e(383 downto 352) := near(u(0)(111 downto 96),v(23 downto 14));
      l := v;
    end if;
    if u(0)(C_F_Z) = '1' then
      si := f_slot_z(true) * 128;
      e(si+127 downto si) := l(127 downto 32) & x"FF" & r(55 downto 32);
      d(si+127 downto si) := (others => '1');
    end if;
    if u(0)(C_F_G) = '1' then
      c := unsigned(l(23 downto 0)) & unsigned(v(91 downto 82)) & unsigned(v(63 downto 50)) & unsigned(u(0)(87 downto 64));
      for k in 0 to 2 loop                               -- channel R, G, B; bits 31:8 have no function
        si := (f_slot_g(true, zb) + k) * 128;
        for j in 0 to 2 loop
          e(si+32*(j+1)+7 downto si+32*(j+1)) := std_logic_vector(c(24*j+23-8*k downto 24*j+16-8*k));
          d(si+32*(j+1)+7 downto si+32*(j+1)) := x"FF";
        end loop;
      end loop;
    end if;
  end procedure unpack;

  -- the model: a walk over the units (sgpu_ref.c entry_at)
  procedure model(variable p : inout list_ptr; m : natural; hw, zb, gr : boolean; variable x : inout exps_ptr;
                  variable cnt : out natural; variable unsup : out natural) is
    variable i, k, n, s, c, us : natural;
    variable avail : natural;
    variable u0, uk : unit_t;
    variable op   : std_logic_vector(7 downto 0);
    variable bad  : boolean;
    variable e    : std_logic_vector(C_MAXW-1 downto 0);
    variable fm   : std_logic_vector(7 downto 0);
    variable si   : integer;
    variable tri  : boolean;
    variable u4   : u4_t;
    variable pe, pd : std_logic_vector(C_MAXW-1 downto 0);

    impure function unit_at(j : natural) return unit_t is
    begin
      if j >= avail then
        return (others => '0');                         -- END after list_max units
      end if;
      return p.u(j);
    end function unit_at;
  begin
    avail := p.n + 1;
    if m /= 0 and m < avail then
      avail := m;
    end if;
    fm := (others => '0');
    if hw then
      fm(C_F_S - 16) := '1';
      fm(C_F_CULL - 16) := '1';
    end if;
    if zb then
      fm(C_F_Z - 16) := '1';
      fm(C_F_ZW - 16) := '1';
    end if;
    if gr then
      fm(C_F_G - 16) := '1';
    end if;
    if G_RASTER then
      fm(7 downto 5) := "111";
    end if;
    i := 0;
    c := 0;
    us := 0;
    loop
      u0 := unit_at(i);
      op := u0(31 downto 24);
      if op = C_OP_END then
        x(c).is_end := true;
        x(c).e := (others => '0');
        x(c).d := (others => '0');
        x(c).d(31 downto 24) := (others => '1');
        c := c + 1;
        exit;
      end if;
      n := unit_count(u0);
      if op = C_OP_PFLAT and G_PACK_FLAT then n := 2 + f_b2n(u0(C_F_R) = '1'); end if;
      if op = C_OP_PTRI and not G_PACK_TRI then
        n := 1;                                         -- an unknown entry
      end if;
      tri := op = C_OP_TRI or (op = C_OP_PTRI and G_PACK_TRI) or (op = C_OP_PFLAT and G_PACK_FLAT);
      bad := false;
      k := 1;
      while k < n loop
        if unit_at(i + k)(31 downto 24) /= C_OP_CONT then
          bad := true;
          exit;
        end if;
        k := k + 1;
      end loop;
      if bad then
        i := i + k;                                     -- unit k is the next unit 0
      elsif (op = C_OP_TRAP and u0(C_F_S) = '1' and not hw)
            or (tri and (not hw or (u0(C_F_Z) = '1' and not zb) or (u0(C_F_G) = '1' and not gr))) then
        us := us + 1;
        i := i + n;
      else
        e := (others => '0');
        e(127 downto 0) := u0;
        e(23 downto 16) := u0(23 downto 16) and fm;
        x(c).d := (others => '0');
        x(c).d(127 downto 0) := (others => '1');
        if (op = C_OP_PTRI and G_PACK_TRI) or (op = C_OP_PFLAT and G_PACK_FLAT) then
          for j in 0 to n-1 loop
            u4(j) := unit_at(i + j);
          end loop;
          pe := e;
          pd := x(c).d;
          unpack(u4, zb, gr, pe, pd);
          e := pe;
          x(c).d := pd;
        end if;
        for j in 1 to n-1 loop
          exit when op = C_OP_PTRI or op = C_OP_PFLAT;
          si := f_unit_slot(u0, j, hw, zb, gr);
          if si >= 1 then
            uk := unit_at(i + j);
            if not G_RASTER then
              uk(31 downto 0) := C_OP_CONT & x"000000";
            end if;
            if hw and si = C_SLOT_S then
              uk(16) := unit_at(i + j)(16);
              uk(12 downto 0) := unit_at(i + j)(12 downto 0);
            end if;
            e(si*128+127 downto si*128) := uk;
            x(c).d(si*128+127 downto si*128) := (others => '1');
          end if;
        end loop;
        x(c).is_end := false;
        x(c).e := e;
        c := c + 1;
        i := i + n;
      end if;
    end loop;
    cnt := c;
    unsup := us;
  end procedure model;

  function b(i, k : natural) return boolean is
  begin
    return (i / 2**k) mod 2 = 1;
  end function b;

  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal done : std_logic_vector(0 to 7) := (others => '0');

begin

  clk <= not clk after C_T / 2 when done /= x"FF";
  rst <= '0' after 10 * C_T;

  cfg : for c in 0 to 7 generate
    constant C_HW : boolean := b(c, 0);
    constant C_ZB : boolean := b(c, 1);
    constant C_GR : boolean := b(c, 2);
    constant C_EW : positive := C_UNIT_BITS * f_units(C_HW, C_ZB, C_GR);
    -- the mask of the fetcher (its function slot_mask)
    function mask return std_logic_vector is
      variable m : std_logic_vector(C_EW-1 downto 0) := f_slot_mask(C_HW, C_ZB, C_GR);
    begin
      if G_RASTER then
        m(23 downto 21) := "111";
        m(63 downto 0)  := m(63 downto 0) or C_COLOR_META_MASK;
        m(128+11 downto 128)    := (others => '1');
        m(128+23 downto 128+13) := (others => '1');
        if C_HW and C_ZB then
          m(f_slot_z(true)*128+23 downto f_slot_z(true)*128) := (others => '1');
        end if;
      end if;
      return m;
    end function mask;
    constant C_MASK : std_logic_vector(C_EW-1 downto 0) := mask;

    signal list_next : unsigned(31 downto 0) := (others => '0');
    signal commit    : std_logic := '0';
    signal list_max  : unsigned(23 downto 0) := (others => '0');
    signal frame     : std_logic := '0';
    signal n_valid   : std_logic;
    signal n_entry   : std_logic_vector(C_EW-1 downto 0);
    signal n_rd      : std_logic := '0';
    signal unsup     : unsigned(31 downto 0);
    signal araddr    : std_logic_vector(31 downto 0);
    signal arlen     : std_logic_vector(7 downto 0);
    signal arvalid   : std_logic;
    signal arready   : std_logic := '0';
    signal rdata     : std_logic_vector(63 downto 0) := (others => '0');
    signal rlast, rvalid : std_logic := '0';
    signal rready    : std_logic;

    type q_t is record
      addr, len : natural;
      t         : time;
    end record q_t;
    type q_arr_t is array (0 to 15) of q_t;
    signal q : q_arr_t;
    signal ar_cnt, r_cnt : natural := 0;
  begin

    dut : entity work.sgpu_list_fetch
      generic map (G_ADDR_W => 32, G_DATA_W => 64, G_BURST => 16, G_MAX_OUT => 4, G_DEPTH => 64,
                   G_HW_SETUP => C_HW, G_ZBUFFER => C_ZB, G_GOURAUD => C_GR,
                   G_BLEND_FULL => G_RASTER, G_ZFUNC => G_RASTER, G_COLOR_MASK => G_RASTER, G_LOGIC_OP => G_RASTER,
                   G_STENCIL => G_RASTER, G_POLY_OFFSET => G_RASTER, G_PACK_TRI => G_PACK_TRI,
                   G_PACK_FLAT => G_PACK_FLAT)
      port map (
        clk_i => clk, rst_i => rst,
        list_next_i => list_next, commit_i => commit, list_max_i => list_max,
        list_active_o => open, pending_o => open, swap_o => open,
        frame_i => frame, n_valid_o => n_valid, n_entry_o => n_entry, n_rd_i => n_rd,
        m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => open, m_arburst_o => open,
        m_arcache_o => open, m_arprot_o => open, m_arvalid_o => arvalid, m_arready_i => arready,
        m_rdata_i => rdata, m_rresp_i => "00", m_rlast_i => rlast, m_rvalid_i => rvalid,
        m_rready_o => rready,
        clear_i => '0', entries_o => open, bursts_o => open, rerr_o => open, unsup_o => unsup);

    -- AXI4 read slave: address channel
    ar_p : process
      variable s1, s2 : positive := 5;
      variable r      : real;
    begin
      s1 := G_SEED + 3 + c;
      loop
        wait until rising_edge(clk);
        if arvalid = '1' and arready = '1' then
          uniform(s1, s2, r);
          q(ar_cnt mod 16) <= (to_integer(unsigned(araddr) - C_MEM), to_integer(unsigned(arlen)) + 1,
                               now + (2 + integer(r * 20.0)) * C_T);
          ar_cnt <= ar_cnt + 1;
        end if;
        uniform(s1, s2, r);
        arready <= '1' when r < 0.6 else '0';
      end loop;
    end process ar_p;

    -- AXI4 read slave: data channel (the list as 32-bit words from C_BASE)
    r_p : process
      variable p      : list_ptr := make_list(G_SEED);
      variable s1, s2 : positive := 9;
      variable r      : real;
      variable bq     : q_t;
      variable k, wa  : natural;
      variable d      : std_logic_vector(63 downto 0);

      impure function word(a : natural) return std_logic_vector is
        variable wi : integer;
      begin
        if a < C_BASE / 4 then
          return x"00000000";
        end if;
        wi := a - C_BASE / 4;
        if wi / 4 > p.n then
          return x"00000000";
        end if;
        return p.u(wi / 4)((wi mod 4)*32+31 downto (wi mod 4)*32);
      end function word;
    begin
      s1 := G_SEED + 17 + c;
      loop
        wait until rising_edge(clk);
        assert rready = '1' report "rready is 0" severity failure;
        rvalid <= '0';
        rlast  <= '0';
        if r_cnt < ar_cnt then
          bq := q(r_cnt mod 16);
          if now >= bq.t then
            k := 0;
            while k < bq.len loop
              uniform(s1, s2, r);
              if r < 0.8 then
                wa := bq.addr / 4 + 2 * k;
                d  := word(wa + 1) & word(wa);
                rdata  <= d;
                rvalid <= '1';
                rlast  <= '1' when k = bq.len - 1 else '0';
                k := k + 1;
              else
                rvalid <= '0';
                rlast  <= '0';
              end if;
              wait until rising_edge(clk);
            end loop;
            rvalid <= '0';
            rlast  <= '0';
            r_cnt  <= r_cnt + 1;
          end if;
        end if;
      end loop;
    end process r_p;

    -- walker model and cases
    stim : process
      variable p      : list_ptr := make_list(G_SEED);
      variable x      : exps_ptr := new exps_t;
      variable cnt, us, us_full : natural;
      variable s1, s2 : positive := 1;
      variable r      : real;
      variable cuts   : natural := 0;
      variable m      : natural;

      procedure do_frame is
      begin
        frame <= '1';
        wait until rising_edge(clk);
        frame <= '0';
      end procedure do_frame;

      -- take the expected entries (the last is END), then the END entry must
      -- stay at the head (a transfer is n_rd = 1 and n_valid = 1 at an edge)
      procedure take(what : string) is
        variable i, k : natural := 0;
      begin
        while i < cnt - 1 loop
          uniform(s1, s2, r);
          n_rd <= '1' when r < 0.6 else '0';
          wait until rising_edge(clk);
          if n_rd = '1' and n_valid = '1' then
            -- the slots of the entry, only the bits of f_slot_mask (the other
            -- bits are 0, slots without a unit have no defined value)
            assert (n_entry and C_MASK and x(i).d(C_EW-1 downto 0))
                   = (x(i).e(C_EW-1 downto 0) and C_MASK and x(i).d(C_EW-1 downto 0))
                   and (n_entry and not C_MASK) = (C_EW-1 downto 0 => '0')
              report what & " config " & integer'image(c) & ": entry " & integer'image(i) & " is "
                     & to_hstring(n_entry) & ", expected " & to_hstring(x(i).e(C_EW-1 downto 0))
                     & " in the bits " & to_hstring(C_MASK and x(i).d(C_EW-1 downto 0))
              severity failure;
            i := i + 1;
          end if;
          k := k + 1;
          assert k < 200000 report what & " config " & integer'image(c) & ": no entry "
                                   & integer'image(i) severity failure;
        end loop;
        n_rd <= '0';
        k := 0;
        wait until rising_edge(clk);
        while n_valid = '0' loop
          wait until rising_edge(clk);
          k := k + 1;
          assert k < 1000 report what & " config " & integer'image(c) & ": no END entry" severity failure;
        end loop;
        for j in 0 to 19 loop
          wait until rising_edge(clk);
          assert n_valid = '1' and n_entry(31 downto 24) = C_OP_END
            report what & " config " & integer'image(c) & ": END is not at the head, head "
                   & to_hstring(n_entry) severity failure;
        end loop;
      end procedure take;
    begin
      s1 := G_SEED + 31 + c;
      wait until rst = '0';
      wait until rising_edge(clk);
      list_next <= C_MEM + C_BASE;
      commit    <= '1';
      wait until rising_edge(clk);
      commit    <= '0';
      wait until rising_edge(clk);

      -- 1: full list
      model(p, 0, C_HW, C_ZB, C_GR, x, cnt, us_full);
      do_frame;
      take("case 1");
      assert to_integer(unsup) = us_full
        report "config " & integer'image(c) & ": unsup " & integer'image(to_integer(unsup))
               & ", expected " & integer'image(us_full) severity failure;

      -- 2: list_max in the middle of entries and at random positions
      for t in 0 to 23 loop
        if t < 12 then
          -- a unit after unit 0 of a multi-unit entry
          m := 0;
          for j in 0 to p.n-1 loop
            uniform(s1, s2, r);
            if p.u(j)(31 downto 24) = C_OP_CONT and r < 0.05 then
              m := j;
              exit;
            end if;
          end loop;
          if m = 0 then
            m := 5;
          end if;
        else
          uniform(s1, s2, r);
          m := 1 + integer(trunc(r * real(p.n)));
        end if;
        model(p, m, C_HW, C_ZB, C_GR, x, cnt, us);
        list_max <= to_unsigned(m, 24);
        wait until rising_edge(clk);
        do_frame;
        take("case 2 (list_max " & integer'image(m) & ")");
        cuts := cuts + 1;
      end loop;
      list_max <= (others => '0');

      report "config " & integer'image(c) & " (G_HW_SETUP " & boolean'image(C_HW) & ", G_ZBUFFER "
             & boolean'image(C_ZB) & ", G_GOURAUD " & boolean'image(C_GR) & "): PASS, "
             & integer'image(p.n) & " units, unsup " & integer'image(us_full) & ", "
             & integer'image(cuts) & " list_max cuts";
      done(c) <= '1';
      wait;
    end process stim;

  end generate cfg;

  final : process
  begin
    wait until done = x"FF";
    report "tb_sgpu_list_fetch_m5: PASS (8 configurations)";
    wait;
  end process final;

end architecture sim;
