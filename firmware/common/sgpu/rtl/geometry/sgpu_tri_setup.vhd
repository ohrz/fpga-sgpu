-------------------------------------------------------------------------------
-- Title      : Hardware triangle setup
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_tri_setup.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Triangle setup (option G_HW_SETUP, doc/ARCHITECTURE.md
--   sections 7.5 and 7.6). The unit is between the list fetcher (port i_*)
--   and the line walker (port o_*). Both ports have the handshake of the
--   list fetcher: valid and entry show the head, the reader sets rd in the
--   clock in which it takes the head.
--
--   A TRI entry (C_OP_TRI, list format v3, sgpu_list.h) becomes the entry
--   of sgpu_tri_setup_s() of libsgpu with width G_WIDTH and height
--   G_HEIGHT: a TRAP (2 units) or a TRAP with the switch unit (flag S,
--   3 units), bit-identical for all inputs. A TRI with the flag Z
--   (G_ZBUFFER) or G (G_GOURAUD) also gets the Z unit and the 3 G units
--   with the planes of sgpu_tri_planes() from its vertex values:
--   the result is sgpu_tri_hw() of libsgpu, bit-identical. A TRI is
--   dropped (counter drop_o) if it has the flag Z without G_ZBUFFER or G
--   without G_GOURAUD, if the flag CULL is set and sgpu_tri_cull() is true,
--   or if the setup gives no entry (vertex outside the range, area 0,
--   outside the screen). The other entries (RECT, TRAP with all flags,
--   unknown ops) pass unchanged. The output order is the input order. A
--   TRI result has zeros in the slots that it does not use.
--
--   Slots (sgpu_list_pkg, f_units): slot 0, slot 1, slot 2 (TRI unit 2,
--   TRAP switch unit), the Z slot (G_ZBUFFER: TRI z0, z1, z2 in words 1 to
--   3; TRAP p0, px, py), the 3 G slots (G_GOURAUD: TRI channel k of the 3
--   vertices in bits 7:0 of words 1 to 3; TRAP the plane of channel k).
--
--   END: the unit does not take an END entry from the input (the list
--   fetcher shows it again after each read). It writes one copy of it
--   after all entries before it and then reads no more entries until
--   frame_i. The END entry stays at the head of the output because the
--   walker does not take it. frame_i (the frame start of the walker) clears
--   all entries and the output: o_valid_o is 0 in the next clock.
--
--   Pipeline (one entry in each stage, an entry that is not a TRI takes
--   one clock in each stage):
--     F  (6 clocks for a TRI) range check, flags, x reject, sort of the
--        vertices by (y, x), the determinant A (cull rule and side of the
--        middle vertex), the line numbers nt, nm, nb, the case (TRAP with
--        S, upper part, lower part), the edge operands. A dropped TRI
--        leaves here.
--     D  (18 clocks for a TRI) three radix-4 dividers (sgpu_div_r4), one
--        for each edge: Q = floor(|dx| * 2^16 / dy) and the remainder.
--     P  (14 clocks for a TRI) for each edge in sequence: the signed Q and
--        R, dx = Q saturated to int32, the start value X(n0) =
--        xa * 4096 - 0x8000 + c with c = q + (M > 0) + (M > 16 dy),
--        k * Q = 16 q + f, M = f * dy + k * R. Then the start values of
--        the left and the right edge at line y0 (X(n0) + off * dx, 32-bit
--        wrap, off = max(0, -n0)) and the output entry.
--     Output FIFO (sgpu_bram_fifo, block RAM, G_DEPTH entries).
--   Rate: one TRI in 18 clocks (the dividers), a dropped TRI in 6 clocks,
--   one other entry in each clock.
--   G_SETUP_FAST (default false): the edge dividers skip their leading
--   quotient digits that are 0 (sgpu_div_r4 G_STEPS). F computes for each
--   edge the digits m = ceil((bitlen(|dx|) + 17 - bitlen(dy)) / 2) (17 for
--   dy = 0; at least C_M_MIN = 12; step 6) and the shifted numerator and
--   the start remainder (step 7); a TRI without Z and G leaves F after 8
--   clocks. D then takes max(m of the 3 edges, mz, mc) + 1 clocks (13 for
--   most triangles) instead of max(17, mz, mc) + 1. The rate is then
--   limited by F (14 clocks for a TRI with Z or G) and P (14 clocks for
--   each TRI), thus the least m of 12 costs no rate and keeps the shifters
--   of step 7 small (6 shift amounts). The results are the same (the
--   skipped digits are 0).
--
--   Planes (TRI with Z or G), in the same stages:
--     F  (13 clocks) for each plane in sequence (Z, R, G, B; one plane in
--        each clock): dv1 = v1 - v0, dv2 = v2 - v0, the 4 products with the
--        vertex differences of the list order (DSP), X = dv1 dy2 - dv2 dy1,
--        Y = dv2 dx1 - dv1 dx2 (operands swapped if the determinant A < 0),
--        N = X * 2^sh + (|A| >> 1) (sh = 4 for Z, 20 for a color: the
--        color value is c * 2^16 + 2^15), M = N or not N (N < 0). Then for
--        the Z group (2 numerators) and the color group (6 numerators) the
--        quotient digits m = max(0, ceil((bitlen(OR of M) - bitlen(|A|) +
--        1) / 2)) and the denominator |A| * 4^(m-1) (3 |A| * 4^(m-1) is
--        computed in sgpu_div_r4g).
--     D  two groups of radix-4 dividers (sgpu_div_r4g) with m steps:
--        q = floor(N / |A|) modulo 2^36: the divider divides M and inverts
--        the quotient digits if N < 0 (neg_i; floor(N / d) = not
--        floor(not N / d)). D takes max(17, mz, mc) + 1 clocks (18 for most
--        triangles, up to 29).
--     P  (in the 14 clocks) for each plane: px = q_x, py = q_y, p0 = v0 +
--        (px (8 - x0) + py (8 - y0) + 8)[35:4] (DSP, modulo 2^36).
--   The handshake flags of the stages (done) are registers, thus the
--   variable latency does not make the path to i_rd_o longer.
--
--   Edges: e0 from the top to the bottom vertex, e1 from the top to the
--   middle vertex, e2 from the middle to the bottom vertex. The vertices
--   are 18-bit signed values after the range check. k = (8 - ya) mod 16
--   is the distance from ya to the center of line n0 (28.4).
--
--   Counters (clear_i, rst_i): tri_o TRI entries, drop_o dropped TRI
--   entries, y0err_o results whose y0 is not the y0 field of the TRI entry
--   (the list is then not sorted correctly; the result is not changed).
--
--   An entry with the reserved op C_OP_POLY (the polygon setup is retired)
--   passes unchanged (unknown op).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_list_pkg.all;

entity sgpu_tri_setup is
  generic (
    G_UNITS  : positive := 3;      -- entry width in units of 128 bits, >= 3
    G_X_BITS : positive := 13;     -- coordinate bits (G_WIDTH and G_HEIGHT < 2**G_X_BITS)
    G_WIDTH  : positive := 1280;   -- video width (pixels)
    G_HEIGHT : positive := 720;    -- video height (lines)
    G_DEPTH  : positive := 256;    -- output FIFO entries, a power of 2
    -- TRI with Z (Z slot) and G (3 G slots), the slots of sgpu_core
    G_ZBUFFER : boolean := false;
    G_GOURAUD : boolean := false;
    -- the output FIFO stores only the bits that sgpu_line_walker reads
    -- (f_walk_mask, G_UNITS = f_units(true, G_ZBUFFER, G_GOURAUD)); the other
    -- bits of o_entry_o are 0 (sgpu_core). False: all bits (unit test).
    G_WALK_MASK : boolean := false;
    G_RECIP_PLANES : boolean := false;
    G_BLEND_FULL : boolean := false;
    G_ZFUNC : boolean := false;
    G_SETUP_FAST : boolean := false;    -- edge dividers with variable steps
    G_COLOR_MASK : boolean := false;
    G_LOGIC_OP : boolean := false;
    G_SCISSOR : boolean := false;
    G_STENCIL : boolean := false;
    G_TEXTURE : boolean := false;
    -- polygon offset (SGPU_CAPS3_POFS): word 0 of the Z unit, bits 7:0 factor (signed 4.4), 23:8 units
    -- (signed, Z16 steps); the bias goes into p0 of the Z plane (sgpu_tri_pofs of libsgpu)
    G_POLY_OFFSET : boolean := false
    );
  port (
    clk_i     : in  std_logic;
    rst_i     : in  std_logic;
    frame_i   : in  std_logic;
    -- input (list fetcher)
    i_valid_i : in  std_logic;
    i_entry_i : in  std_logic_vector(G_UNITS*C_UNIT_BITS-1 downto 0);
    i_rd_o    : out std_logic;
    -- output (line walker)
    o_valid_o : out std_logic;
    o_entry_o : out std_logic_vector(G_UNITS*C_UNIT_BITS-1 downto 0);
    o_rd_i    : in  std_logic;
    -- status and counters
    busy_o    : out std_logic;     -- an entry is in the pipeline (not in the FIFO)
    clear_i   : in  std_logic;
    tri_o     : out unsigned(31 downto 0);
    drop_o    : out unsigned(31 downto 0);
    y0err_o   : out unsigned(15 downto 0)
    );
end entity sgpu_tri_setup;

architecture rtl of sgpu_tri_setup is

  constant C_EW    : positive := G_UNITS * C_UNIT_BITS;
  constant C_XHI   : integer  := 16 * G_WIDTH + 8;   -- a vertex x > C_XHI is right of the screen
  constant C_H     : integer  := G_HEIGHT;
  constant C_F_LAT : natural  := 5;                  -- F: decision in the clock with f_cnt = 5
  constant C_D_LAT : natural  := 17;                 -- D: divider steps
  constant C_P_LAT : natural  := 13;                 -- P: result in the clock with p_cnt = 13
  constant C_F_LZ  : natural  := 13;                 -- F: decision of a TRI with Z or G at f_cnt = 13
  -- F: a TRI without Z and G is ready at f_cnt = C_F_RDY (G_SETUP_FAST: after the steps 6 and 7)
  constant C_F_RDY : natural  := C_F_LAT + 2 * boolean'pos(G_SETUP_FAST);
  constant C_Z     : boolean  := G_ZBUFFER;
  constant C_G     : boolean  := G_GOURAUD;
  constant C_PL    : boolean  := G_ZBUFFER or G_GOURAUD;
  -- the Z slot and the first G slot (clipped to the entry; not used without the option)
  constant C_SZ    : natural  := minimum(f_slot_z(true), G_UNITS - 1);
  constant C_SG    : natural  := minimum(f_slot_g(true, G_ZBUFFER), G_UNITS - 3);

  subtype ent_t is std_logic_vector(C_EW-1 downto 0);
  signal fifo_rd, fifo_valid : std_logic;
  signal fifo_entry, skid_q : ent_t;
  constant C_HK : natural := 64;                     -- head bits with a register output: units 0 (op, y0, order)
  signal head_k, spare_k : std_logic_vector(C_HK-1 downto 0);
  signal head_valid, spare_valid : std_logic := '0';

  function omask return ent_t is
    variable mask : ent_t := (others => '1');
  begin
    if G_WALK_MASK then
      mask := f_walk_mask(true, G_ZBUFFER, G_GOURAUD);
    end if;
    if G_BLEND_FULL then
      -- TRAP: factor code in the first continuation word (a TRI has none)
      mask(C_UNIT_BITS+11 downto C_UNIT_BITS+5) := (others => '1');
    end if;
    if G_ZFUNC then mask(23 downto 21) := "111"; end if;
    if G_COLOR_MASK then
      mask(63 downto 0) := mask(63 downto 0) or C_COLOR_META_MASK;
    end if;
    if G_LOGIC_OP then
      mask(C_UNIT_BITS+4 downto C_UNIT_BITS) := "11111";
    end if;
    if G_STENCIL then
      mask(C_UNIT_BITS+23 downto C_UNIT_BITS+13) := (others => '1');
    end if;
    if G_TEXTURE then
      mask(C_UNIT_BITS+12) := '1';   -- D3: textured TRAP
    end if;
    if G_SCISSOR then
      mask(C_SLOT_S*C_UNIT_BITS+118 downto C_SLOT_S*C_UNIT_BITS+96) := (others => '1');
    end if;
    return mask;
  end function omask;
  constant C_OMASK : ent_t := omask;
  subtype v18_t is signed(17 downto 0);              -- vertex coordinate (28.4)
  subtype d19_t is signed(18 downto 0);              -- difference of two coordinates
  subtype ln_t is signed(14 downto 0);               -- line number
  subtype y13_t is unsigned(C_COORD_BITS-1 downto 0);
  type v18_arr_t is array (0 to 2) of v18_t;
  type d19_arr_t is array (0 to 2) of d19_t;
  type u18_arr_t is array (0 to 2) of unsigned(17 downto 0);
  type u34_arr_t is array (0 to 2) of unsigned(33 downto 0);
  type u32_arr_t is array (0 to 2) of unsigned(31 downto 0);
  type u56_arr_t is array (0 to 7) of unsigned(55 downto 0);
  type u36_arr_t is array (0 to 7) of unsigned(35 downto 0);
  type p0_arr_t is array (0 to 3) of unsigned(31 downto 0);

  -- bit length of v (0 for v = 0)
  function bitlen(v : unsigned) return unsigned is
    variable r : natural := 0;
  begin
    for i in 0 to v'length - 1 loop
      if v(v'low + i) = '1' then
        r := i + 1;
      end if;
    end loop;
    return to_unsigned(r, 6);
  end function bitlen;

  -- quotient digits of a divider group: max(0, ceil((bn - bd + 1) / 2))
  function digits(bn, bd : unsigned(5 downto 0)) return unsigned is
    variable d : signed(7 downto 0);
  begin
    d := signed(resize(bn, 8)) - signed(resize(bd, 8)) + 2;
    if d <= 1 then
      return to_unsigned(0, 6);
    end if;
    return unsigned(d(6 downto 1));
  end function digits;

  -- word w (0..3) of unit u of an entry
  function word(e : std_logic_vector; u, w : natural) return std_logic_vector is
    variable r : std_logic_vector(31 downto 0);
  begin
    r := e(u*C_UNIT_BITS + w*32 + 31 downto u*C_UNIT_BITS + w*32);
    return r;
  end function word;

  -- a 32-bit vertex coordinate is in -65536 .. 131071 (SGPU_TRI_VMIN .. SGPU_TRI_VMAX)
  function in_range(v : std_logic_vector(31 downto 0)) return boolean is
  begin
    return unsigned(v(31 downto 17)) = 0 or v(31 downto 16) = x"FFFF";
  end function in_range;

  -- sort key: y, then x (36-bit signed compare)
  function key(x, y : v18_t) return signed is
    variable k : std_logic_vector(35 downto 0);
  begin
    k := std_logic_vector(y) & (not x(17)) & std_logic_vector(x(16 downto 0));
    return signed(k);
  end function key;

  -- ceil((y - 8) / 16): the first line whose center is at or below y
  function line_of(y : v18_t) return ln_t is
    variable s : signed(18 downto 0);
  begin
    s := resize(y, 19) + 7;
    return s(18 downto 4);
  end function line_of;

  function maxz(n : ln_t) return ln_t is    -- max(n, 0)
  begin
    if n < 0 then
      return (others => '0');
    end if;
    return n;
  end function maxz;

  function minh(n : ln_t) return ln_t is    -- min(n, height)
  begin
    if n > C_H then
      return to_signed(C_H, ln_t'length);
    end if;
    return n;
  end function minh;

  function negz(n : ln_t) return unsigned is   -- max(0, -n), at most 4096
    variable r : signed(14 downto 0);
  begin
    r := (others => '0');
    if n < 0 then
      r := -n;
    end if;
    return unsigned(r(12 downto 0));
  end function negz;

  -- input
  signal i_take    : std_logic;
  signal i_end     : std_logic;
  signal end_seen  : std_logic := '0';

  -- stage F
  signal f_v       : std_logic := '0';
  signal f_tri     : std_logic := '0';
  signal f_e       : std_logic_vector(C_EW-1 downto 0) := (others => '0');
  signal f_cnt     : natural range 0 to C_F_LZ := 0;
  signal f_zg      : std_logic := '0';    -- TRI with Z or G (planes)
  signal f_hz      : std_logic := '0';    -- TRI with Z and G_ZBUFFER
  signal f_hg      : std_logic := '0';    -- TRI with G and G_GOURAUD
  signal f_rdy     : std_logic := '0';    -- registered: not a TRI, or f_cnt is at the decision
  signal f_dec     : std_logic := '0';    -- registered: f_cnt >= C_F_LAT
  signal f_done    : std_logic;
  signal f_drop    : std_logic;
  signal f_mv      : std_logic;
  signal f_free    : std_logic;
  -- F step 1
  signal c1_inr    : std_logic := '0';
  signal c1_rsv    : std_logic := '0';
  signal c1_cull   : std_logic := '0';
  signal c1_x      : v18_arr_t := (others => (others => '0'));
  signal c1_y      : v18_arr_t := (others => (others => '0'));
  signal c1_xlo    : std_logic_vector(2 downto 0) := (others => '0');
  signal c1_xhi    : std_logic_vector(2 downto 0) := (others => '0');
  signal c1_ax     : d19_t := (others => '0');
  signal c1_ay     : d19_t := (others => '0');
  signal c1_bx     : d19_t := (others => '0');
  signal c1_by     : d19_t := (others => '0');
  signal c1_a      : std_logic := '0';    -- v1 < v0
  signal c1_b      : std_logic := '0';    -- v2 < v1
  signal c1_c      : std_logic := '0';    -- v2 < v0
  -- F step 2
  signal c2_p1     : signed(37 downto 0) := (others => '0');
  signal c2_p2     : signed(37 downto 0) := (others => '0');
  signal c2_x      : v18_arr_t := (others => (others => '0'));   -- sorted: 0 top, 1 middle, 2 bottom
  signal c2_y      : v18_arr_t := (others => (others => '0'));
  signal c2_odd    : std_logic := '0';
  signal c2_ok     : std_logic := '0';
  signal c2_cull   : std_logic := '0';
  -- F step 3
  signal c3_p1     : signed(37 downto 0) := (others => '0');
  signal c3_p2     : signed(37 downto 0) := (others => '0');
  signal c3_ddx    : d19_arr_t := (others => (others => '0'));
  signal c3_dy     : u18_arr_t := (others => (others => '0'));
  signal c3_nt     : ln_t := (others => '0');
  signal c3_nm     : ln_t := (others => '0');
  signal c3_nb     : ln_t := (others => '0');
  signal c3_kt     : unsigned(3 downto 0) := (others => '0');
  signal c3_km     : unsigned(3 downto 0) := (others => '0');
  signal c3_bt     : unsigned(31 downto 0) := (others => '0');
  signal c3_bm     : unsigned(31 downto 0) := (others => '0');
  signal c3_odd    : std_logic := '0';
  signal c3_ok     : std_logic := '0';
  signal c3_cull   : std_logic := '0';
  -- F step 4
  signal c4_a      : signed(38 downto 0) := (others => '0');
  signal c4_adx    : u18_arr_t := (others => (others => '0'));
  signal c4_neg    : std_logic_vector(2 downto 0) := (others => '0');
  signal c4_ok     : std_logic := '0';
  signal c4_odd    : std_logic := '0';
  signal c4_cull   : std_logic := '0';
  signal c4_merge  : std_logic := '0';
  signal c4_lower  : std_logic := '0';    -- the lower part only: edges e0 and e2
  signal c4_none   : std_logic := '0';
  signal c4_upper  : std_logic := '0';    -- the upper part only: edges e0 and e1
  signal c4_mt     : y13_t := (others => '0');   -- max(nt, 0)
  signal c4_mm     : y13_t := (others => '0');   -- max(nm, 0)
  signal c4_hm     : y13_t := (others => '0');   -- min(nm, height)
  signal c4_hb     : y13_t := (others => '0');   -- min(nb, height)
  signal c4_ym     : y13_t := (others => '0');
  signal c4_offt   : unsigned(12 downto 0) := (others => '0');
  signal c4_offm   : unsigned(12 downto 0) := (others => '0');
  -- F step 5
  signal c5_drop   : std_logic := '0';
  signal c5_mleft  : std_logic := '0';
  signal c5_y0     : y13_t := (others => '0');
  signal c5_y1     : y13_t := (others => '0');
  signal c5_ad     : unsigned(36 downto 0) := (others => '0');   -- |A|
  -- F steps 5 to 7 of G_SETUP_FAST: bit lengths, digits of each edge, shifted numerators
  type u5_arr_t is array (0 to 2) of unsigned(4 downto 0);
  type u6_arr_t is array (0 to 2) of unsigned(5 downto 0);
  signal c5_bn     : u5_arr_t := (others => (others => '0'));   -- bitlen(|dx|)
  signal c5_bd     : u5_arr_t := (others => (others => '0'));   -- bitlen(dy)
  signal c6_m      : u6_arr_t := (others => (others => '0'));   -- divider steps of each edge
  constant C_M_MIN  : natural := 12;                            -- the least steps of an edge divider
  type u3_arr_t is array (0 to 2) of unsigned(2 downto 0);
  signal c6_k      : u3_arr_t := (others => (others => '0'));   -- m - C_M_MIN
  signal c6_dl     : natural range 1 to 17 := C_D_LAT;          -- D clocks of the edges: max(1, m) (step 7)
  signal c7_num    : u34_arr_t := (others => (others => '0'));  -- |dx| * 2^16 * 4^(17 - m)
  signal c7_r      : u18_arr_t := (others => (others => '0'));  -- |dx| * 2^16 / 4^m
  signal div_num   : u34_arr_t;
  -- F planes: one plane in each clock (k = 0 Z, 1 .. 3 R, G, B)
  signal pa_dv1    : signed(32 downto 0) := (others => '0');
  signal pa_dv2    : signed(32 downto 0) := (others => '0');
  signal pb_p1     : signed(51 downto 0) := (others => '0');
  signal pb_p2     : signed(51 downto 0) := (others => '0');
  signal pb_p3     : signed(51 downto 0) := (others => '0');
  signal pb_p4     : signed(51 downto 0) := (others => '0');
  signal pc_p1     : signed(51 downto 0) := (others => '0');
  signal pc_p2     : signed(51 downto 0) := (others => '0');
  signal pc_p3     : signed(51 downto 0) := (others => '0');
  signal pc_p4     : signed(51 downto 0) := (others => '0');
  signal px_x      : signed(52 downto 0) := (others => '0');
  signal px_y      : signed(52 downto 0) := (others => '0');
  signal c_m       : u56_arr_t := (others => (others => '0'));   -- M of numerator 2 k (x) and 2 k + 1 (y)
  signal c_neg     : std_logic_vector(7 downto 0) := (others => '0');
  signal c_orz     : unsigned(55 downto 0) := (others => '0');
  signal c_orc     : unsigned(55 downto 0) := (others => '0');
  signal c_bnz     : unsigned(5 downto 0) := (others => '0');
  signal c_bnc     : unsigned(5 downto 0) := (others => '0');
  signal c_bd      : unsigned(5 downto 0) := (others => '0');
  signal c_mz      : unsigned(5 downto 0) := (others => '0');
  signal c_mc      : unsigned(5 downto 0) := (others => '0');
  signal c_dlat    : natural range 0 to 31 := C_D_LAT;
  signal c_d1z     : unsigned(55 downto 0) := (others => '0');
  signal c_d1c     : unsigned(47 downto 0) := (others => '0');

  -- stage D
  signal d_v       : std_logic := '0';
  signal d_tri     : std_logic := '0';
  signal d_cnt     : natural range 0 to 31 := 0;
  signal recip_busy : std_logic := '0';
  signal d_done    : std_logic := '0';    -- registered: not a TRI, or d_cnt = 0
  signal d_zg      : std_logic := '0';
  signal d_hz      : std_logic := '0';
  signal d_hg      : std_logic := '0';
  signal pdz_q     : std_logic_vector(2*36-1 downto 0) := (others => '0');
  signal pdc_q     : std_logic_vector(6*36-1 downto 0) := (others => '0');
  signal d_mv      : std_logic;
  signal d_free    : std_logic := '1';  -- registered: D is free in this clock (exact)
  signal d_start   : std_logic;
  -- the operands of P (from F) and the entry: shift registers of two words (push f_mv); the entry of P is the
  -- second word when D has an entry
  constant C_OPW   : natural := 3*18 + 3 + 2*4 + 2*32 + 3 + 5*13;
  signal f_ops, p_ops : std_logic_vector(C_OPW-1 downto 0);
  -- the two words are two slots of a distributed RAM (before, two flip flop entries and
  -- a 2:1 mux by d_v, about 1,850 FF and 1,000 LUT): F writes slot sk_w, D keeps the slot of its entry, P reads
  -- the slot of its entry (a register, copied for the fanout into the RAM read addresses)
  signal sk_w, sk_d : std_logic := '0';
  signal sk_p : std_logic := '0';
  attribute max_fanout : integer;
  attribute max_fanout of sk_p : signal is 24;
  signal div_q     : u34_arr_t;
  signal div_r     : u18_arr_t;

  -- stage P
  signal p_v       : std_logic := '0';
  signal p_tri     : std_logic := '0';
  signal p_e       : ent_t;               -- from the shift registers of the stages D and P
  signal p_leave   : std_logic;           -- the entry leaves P
  signal q_wr      : std_logic;
  signal p_cnt     : natural range 0 to C_P_LAT := 0;
  signal p_done    : std_logic := '0';    -- registered: not a TRI, or p_cnt = C_P_LAT
  signal p_zg      : std_logic := '0';
  signal p_hz      : std_logic := '0';
  signal p_hg      : std_logic := '0';
  signal p_q       : u36_arr_t := (others => (others => '0'));   -- px, py modulo 2^36 (signed)
  signal pp0_qx    : signed(35 downto 0) := (others => '0');
  signal pp0_qy    : signed(35 downto 0) := (others => '0');
  signal pp0_a     : signed(18 downto 0) := (others => '0');     -- 8 - x0
  signal pp0_b     : signed(18 downto 0) := (others => '0');     -- 8 - y0
  -- pp0_a, pp0_b are fabric registers, not the A registers of the DSPs (the
  -- path sk_p -> skid RAM read -> DSP A input had 81 % route)
  attribute keep : string;
  attribute keep of pp0_a, pp0_b : signal is "true";
  signal pp0_v0    : unsigned(31 downto 0) := (others => '0');
  signal pp1_ma    : unsigned(35 downto 0) := (others => '0');
  signal pp1_mb    : unsigned(35 downto 0) := (others => '0');
  signal pp1_v0    : unsigned(31 downto 0) := (others => '0');
  signal pp2_ma    : unsigned(35 downto 0) := (others => '0');
  signal pp2_mb    : unsigned(35 downto 0) := (others => '0');
  signal pp2_v0    : unsigned(31 downto 0) := (others => '0');
  signal pp3_t     : unsigned(35 downto 0) := (others => '0');
  signal pp3_v0    : unsigned(31 downto 0) := (others => '0');
  -- G_POLY_OFFSET (in P, from the Z plane and the Z unit of the entry; registers without enables, the bias is
  -- ready at p_cnt = 5 and goes into pl_p0(0) at p_cnt = 8): A |px|, |py| saturated to 2^24 - 1, the min and max
  -- of z0, z1; B m = max, zmin, zmax; C F m; D b = (F m) >> 4 + U 65536; E b clamped to [-zmin, 2^32 - 1 - zmax]
  signal po_ax, po_ay, po_m : unsigned(23 downto 0) := (others => '0');
  signal po_z01n, po_z01x, po_z2, po_zmin, po_zmax, po_zmin_c, po_zmax_c, po_zmin_d, po_zmax_d
                   : unsigned(31 downto 0) := (others => '0');
  signal po_prod   : signed(33 downto 0) := (others => '0');
  signal po_bias   : signed(34 downto 0) := (others => '0');
  signal po_b      : unsigned(31 downto 0) := (others => '0');
  signal pl_p0     : p0_arr_t := (others => (others => '0'));
  signal p_wr      : std_logic;
  signal p_free    : std_logic := '1';  -- registered: P is free in this clock (FIFO: afull)
  signal q_afull   : std_logic;
  signal p_qu      : u34_arr_t := (others => (others => '0'));
  signal p_ru      : u18_arr_t := (others => (others => '0'));
  signal p_dy      : u18_arr_t;
  signal p_neg     : std_logic_vector(2 downto 0);
  signal p_kt      : unsigned(3 downto 0);
  signal p_km      : unsigned(3 downto 0);
  signal p_bt      : unsigned(31 downto 0);
  signal p_bm      : unsigned(31 downto 0);
  signal p_mleft   : std_logic;
  signal p_merge   : std_logic;
  signal p_lower   : std_logic;
  signal p_y0      : y13_t;
  signal p_y1      : y13_t;
  signal p_ym      : y13_t;
  signal p_offt    : unsigned(12 downto 0);
  signal p_offm    : unsigned(12 downto 0);
  -- P edge pipeline (one edge in each clock, p_cnt = 0, 1, 2)
  signal s0_qu     : unsigned(33 downto 0) := (others => '0');
  signal s0_ru     : unsigned(17 downto 0) := (others => '0');
  signal s0_rz     : std_logic := '0';                           -- Ru = 0
  signal s0_neg    : std_logic := '0';
  signal s0_k      : unsigned(3 downto 0) := (others => '0');
  signal s0_dy     : unsigned(17 downto 0) := (others => '0');
  signal s0_b      : unsigned(31 downto 0) := (others => '0');
  signal s1_q      : unsigned(35 downto 0) := (others => '0');   -- Q, 36-bit two's complement
  signal s1_r      : unsigned(17 downto 0) := (others => '0');
  signal s1_k      : unsigned(3 downto 0) := (others => '0');
  signal s1_dy     : unsigned(17 downto 0) := (others => '0');
  signal s1_b      : unsigned(31 downto 0) := (others => '0');
  signal s2_kqa    : unsigned(35 downto 0) := (others => '0');   -- Q * k(1:0)
  signal s2_kqb    : unsigned(35 downto 0) := (others => '0');   -- Q * k(3:2)
  signal s2_kr     : unsigned(21 downto 0) := (others => '0');
  signal s2_dx     : unsigned(31 downto 0) := (others => '0');
  signal s2_dy     : unsigned(17 downto 0) := (others => '0');
  signal s2_b      : unsigned(31 downto 0) := (others => '0');
  signal s3_kq     : unsigned(35 downto 0) := (others => '0');   -- k * Q mod 2^36
  signal s3_kr     : unsigned(21 downto 0) := (others => '0');
  signal s3_dx     : unsigned(31 downto 0) := (others => '0');
  signal s3_dy     : unsigned(17 downto 0) := (others => '0');
  signal s3_b      : unsigned(31 downto 0) := (others => '0');
  signal s4_g      : unsigned(22 downto 0) := (others => '0');   -- (16 - f) * dy
  signal s4_f0     : std_logic := '0';                           -- f /= 0
  signal s4_kr     : unsigned(21 downto 0) := (others => '0');
  signal s4_q      : unsigned(31 downto 0) := (others => '0');
  signal s4_dx     : unsigned(31 downto 0) := (others => '0');
  signal s4_b      : unsigned(31 downto 0) := (others => '0');
  signal s5_inc    : unsigned(1 downto 0) := (others => '0');
  signal s5_bq     : unsigned(31 downto 0) := (others => '0');
  signal s5_dx     : unsigned(31 downto 0) := (others => '0');
  signal e_x0      : u32_arr_t := (others => (others => '0'));   -- X(n0) of each edge
  signal e_dx      : u32_arr_t := (others => (others => '0'));
  -- left and right edge
  signal m_offl    : unsigned(12 downto 0) := (others => '0');
  signal m_offr    : unsigned(12 downto 0) := (others => '0');
  signal m_dxl     : unsigned(31 downto 0) := (others => '0');
  signal m_dxr     : unsigned(31 downto 0) := (others => '0');
  signal m_x0l     : unsigned(31 downto 0) := (others => '0');
  signal m_x0r     : unsigned(31 downto 0) := (others => '0');
  signal mp1_l     : unsigned(31 downto 0) := (others => '0');
  signal mp1_r     : unsigned(31 downto 0) := (others => '0');
  signal mp2_l     : unsigned(31 downto 0) := (others => '0');
  signal mp2_r     : unsigned(31 downto 0) := (others => '0');
  signal t_xl      : unsigned(31 downto 0) := (others => '0');
  signal t_xr      : unsigned(31 downto 0) := (others => '0');
  signal t_ent     : ent_t;

  -- output
  signal q_full    : std_logic;
  signal q_d       : ent_t;

  -- counters
  signal tri_r     : unsigned(31 downto 0) := (others => '0');
  signal drop_r    : unsigned(31 downto 0) := (others => '0');
  signal tri_n     : std_logic := '0';
  signal y0err_r   : unsigned(15 downto 0) := (others => '0');
  signal y0err_n   : std_logic := '0';    -- a wrong y0 in the clock before (timing)

begin

  assert G_UNITS >= 3 report "sgpu_tri_setup: G_UNITS must be 3 or more" severity failure;
  assert G_WIDTH < 2**G_X_BITS and G_HEIGHT < 2**G_X_BITS and G_X_BITS <= C_COORD_BITS
    report "sgpu_tri_setup: G_WIDTH, G_HEIGHT or G_X_BITS too large" severity failure;
  assert G_UNITS >= f_units(true, G_ZBUFFER, G_GOURAUD)
    report "sgpu_tri_setup: G_UNITS is less than the slots of G_ZBUFFER and G_GOURAUD" severity failure;
  assert not G_WALK_MASK or G_UNITS = f_units(true, G_ZBUFFER, G_GOURAUD)
    report "sgpu_tri_setup: G_WALK_MASK needs G_UNITS = f_units(true, G_ZBUFFER, G_GOURAUD)" severity failure;
  assert not (G_SETUP_FAST and G_RECIP_PLANES)
    report "sgpu_tri_setup: G_SETUP_FAST is not tested with G_RECIP_PLANES" severity failure;

  -----------------------------------------------------------------------------
  -- handshake of the stages (from registered state only; the done flags are
  -- registers)
  -----------------------------------------------------------------------------
  p_wr    <= p_v and p_done and not q_full;
  p_leave <= p_wr;
  q_wr    <= p_wr;

  d_mv   <= d_v and d_done and p_free;

  f_drop <= f_v and f_tri and f_dec and c5_drop;
  f_done <= f_rdy and not (f_tri and c5_drop);
  f_mv   <= f_v and f_done and d_free;
  f_free <= not f_v or f_mv or f_drop;

  -- the input: an END entry is loaded (once) but not read
  i_end  <= '1' when i_entry_i(31 downto 24) = C_OP_END else '0';
  i_take <= i_valid_i and f_free and not end_seen and not frame_i;
  i_rd_o <= i_take and not i_end;

  d_start <= f_mv and f_tri;

  -----------------------------------------------------------------------------
  -- stage control
  -----------------------------------------------------------------------------
  ctrl_p : process(clk_i)
    variable tri, hz, hg : std_logic;
    variable pv_n, pd_n, pf_n, dv_n, dd_n : std_logic;
  begin
    if rising_edge(clk_i) then
      -- p_free and d_free of the next clock (registers, thus i_rd_o has only
      -- the F stage and these flags in its logic). P is free if it is empty or
      -- writes; with afull of the FIFO (G_DEPTH - 1 words) P waits one word
      -- early, thus p_free = 1 always gives a write.
      pv_n := '1' when d_mv = '1' else p_v and not p_leave;
      if d_mv = '1' then
        pd_n := not d_tri;
      elsif p_cnt = C_P_LAT - 1 then
        pd_n := '1';
      else
        pd_n := p_done;
      end if;
      pf_n := not pv_n or (pd_n and not q_afull);
      dv_n := '1' when f_mv = '1' else d_v and not d_mv;
      if f_mv = '1' then
        dd_n := not f_tri;
      elsif (not G_RECIP_PLANES and d_cnt = 1)
            or (G_RECIP_PLANES and d_cnt <= 1 and (d_zg = '0' or recip_busy = '0')) then
        dd_n := '1';
      else
        dd_n := d_done;
      end if;
      if frame_i = '1' or rst_i = '1' then
        p_free <= '1';
        d_free <= '1';
      else
        p_free <= pf_n;
        d_free <= not dv_n or (dd_n and pf_n);
      end if;
      -- F
      if i_take = '1' then
        tri   := '1' when i_entry_i(31 downto 24) = C_OP_TRI else '0';
        hz    := tri and i_entry_i(C_F_Z) when C_Z else '0';
        hg    := tri and i_entry_i(C_F_G) when C_G else '0';
        f_v   <= '1';
        f_e   <= i_entry_i;
        f_cnt <= 0;
        f_tri <= tri;
        f_hz  <= hz;
        f_hg  <= hg;
        f_zg  <= hz or hg;
        f_rdy <= not tri;
        f_dec <= '0';
        if i_end = '1' then
          end_seen <= '1';
        end if;
      else
        if f_mv = '1' or f_drop = '1' then
          f_v <= '0';
        end if;
        if f_cnt /= C_F_LZ then
          f_cnt <= f_cnt + 1;
        end if;
        -- the flags of the next clock (f_cnt + 1)
        if (f_zg = '0' and f_cnt >= C_F_RDY - 1) or f_cnt >= C_F_LZ - 1 then
          f_rdy <= '1';
        end if;
        if f_cnt >= C_F_LAT - 1 then
          f_dec <= '1';
        end if;
      end if;
      -- the slots of the words of D and P (op_skid, e_skid)
      if f_mv = '1' then
        sk_w <= not sk_w;
        sk_d <= sk_w;
      end if;
      if d_mv = '1' then
        sk_p <= sk_d;
      end if;
      -- D
      if f_mv = '1' then
        d_v    <= '1';
        d_tri  <= f_tri;
        d_zg   <= f_zg;
        d_hz   <= f_hz;
        d_hg   <= f_hg;
        if f_zg = '1' then
          d_cnt <= c_dlat;
        elsif G_SETUP_FAST then
          d_cnt <= c6_dl;
        else
          d_cnt <= C_D_LAT;
        end if;
        d_done <= not f_tri;
      else
        if d_mv = '1' then
          d_v <= '0';
        end if;
        if d_cnt /= 0 then
          d_cnt <= d_cnt - 1;
        end if;
        d_done <= dd_n;
      end if;
      -- P
      if d_mv = '1' then
        p_v    <= '1';
        p_tri  <= d_tri;
        p_zg   <= d_zg;
        p_hz   <= d_hz;
        p_hg   <= d_hg;
        p_cnt  <= 0;
        p_done <= not d_tri;
      else
        if p_leave = '1' then
          p_v <= '0';
        end if;
        if p_cnt /= C_P_LAT then
          p_cnt <= p_cnt + 1;
        end if;
        if p_cnt = C_P_LAT - 1 then
          p_done <= '1';
        end if;
      end if;
      -- counters
      -- the increment one clock later (the take of the list fetcher drives a register only)
      tri_n <= '0';
      if i_take = '1' and i_entry_i(31 downto 24) = C_OP_TRI then
        tri_n <= '1';
      end if;
      if tri_n = '1' then
        tri_r <= tri_r + 1;
      end if;
      if f_drop = '1' then
        drop_r <= drop_r + 1;
      end if;
      if p_wr = '1' and p_tri = '1' and p_y0 /= unsigned(p_e(C_COORD_BITS-1 downto 0)) then
        y0err_n <= '1';
      else
        y0err_n <= '0';
      end if;
      if y0err_n = '1' then
        y0err_r <= y0err_r + 1;
      end if;
      if clear_i = '1' or rst_i = '1' then
        tri_r   <= (others => '0');
        tri_n   <= '0';
        drop_r  <= (others => '0');
        y0err_r <= (others => '0');
        y0err_n <= '0';
      end if;
      if frame_i = '1' or rst_i = '1' then
        f_v      <= '0';
        d_v      <= '0';
        p_v      <= '0';
        end_seen <= '0';
      end if;
    end if;
  end process ctrl_p;

  -----------------------------------------------------------------------------
  -- stage F: step n (registers c<n>_*) computes once for each TRI, in the
  -- clock with f_cnt = n - 1, and holds its result; step n is valid when
  -- f_cnt >= n
  -----------------------------------------------------------------------------
  f_p : process(clk_i)
    variable x, y       : v18_arr_t;
    variable inr        : boolean;
    variable it, im, ib : natural range 0 to 2;
    variable odd        : std_logic;
    variable ddx        : d19_t;
    variable nt, nm, nb : ln_t;
    variable merge, upper, lower : boolean;
    variable ad         : signed(38 downto 0);
    variable me, dmx    : natural range 0 to 17;
    variable k          : natural range 0 to 17 - C_M_MIN;
  begin
    if rising_edge(clk_i) then
      if f_tri = '1' and f_cnt = 0 then
        -- step 1: range, flags, x reject, differences, sort compares
        inr := true;
        for i in 0 to 2 loop
          inr  := inr and in_range(word(f_e, 1 + (2*i) / 3, 1 + (2*i) mod 3))
                      and in_range(word(f_e, 1 + (2*i+1) / 3, 1 + (2*i+1) mod 3));
          x(i) := signed(word(f_e, 1 + (2*i) / 3, 1 + (2*i) mod 3)(17 downto 0));
          y(i) := signed(word(f_e, 1 + (2*i+1) / 3, 1 + (2*i+1) mod 3)(17 downto 0));
          c1_xlo(i) <= '1' when x(i) <= -8 else '0';
          c1_xhi(i) <= '1' when x(i) > C_XHI else '0';
        end loop;
        c1_inr  <= '1' when inr else '0';
        -- Z without G_ZBUFFER or G without G_GOURAUD: dropped
        c1_rsv  <= '0';
        if (f_e(C_F_Z) = '1' and not C_Z) or (f_e(C_F_G) = '1' and not C_G) then
          c1_rsv <= '1';
        end if;
        c1_cull <= f_e(C_F_CULL);
        c1_x    <= x;
        c1_y    <= y;
        c1_ax   <= resize(x(1), 19) - resize(x(0), 19);
        c1_ay   <= resize(y(1), 19) - resize(y(0), 19);
        c1_bx   <= resize(x(2), 19) - resize(x(0), 19);
        c1_by   <= resize(y(2), 19) - resize(y(0), 19);
        c1_a    <= '1' when key(x(1), y(1)) < key(x(0), y(0)) else '0';
        c1_b    <= '1' when key(x(2), y(2)) < key(x(1), y(1)) else '0';
        c1_c    <= '1' when key(x(2), y(2)) < key(x(0), y(0)) else '0';
      end if;

      if f_tri = '1' and f_cnt = 1 then
        -- step 2: products of the determinant, sort
        c2_p1 <= c1_ax * c1_by;
        c2_p2 <= c1_bx * c1_ay;
        case std_logic_vector'(c1_a & c1_b & c1_c) is
          when "010"  => it := 0; im := 2; ib := 1; odd := '1';
          when "100"  => it := 1; im := 0; ib := 2; odd := '1';
          when "101"  => it := 1; im := 2; ib := 0; odd := '0';
          when "011"  => it := 2; im := 0; ib := 1; odd := '0';
          when "111"  => it := 2; im := 1; ib := 0; odd := '1';
          when others => it := 0; im := 1; ib := 2; odd := '0';
        end case;
        c2_x    <= (c1_x(it), c1_x(im), c1_x(ib));
        c2_y    <= (c1_y(it), c1_y(im), c1_y(ib));
        c2_odd  <= odd;
        c2_ok   <= c1_inr and not c1_rsv and not (c1_xlo(0) and c1_xlo(1) and c1_xlo(2))
                   and not (c1_xhi(0) and c1_xhi(1) and c1_xhi(2));
        c2_cull <= c1_cull;
      end if;

      if f_tri = '1' and f_cnt = 2 then
        -- step 3: edge operands (e0 top-bottom, e1 top-middle, e2 middle-bottom), lines
        c3_p1     <= c2_p1;
        c3_p2     <= c2_p2;
        c3_ddx(0) <= resize(c2_x(2), 19) - resize(c2_x(0), 19);
        c3_ddx(1) <= resize(c2_x(1), 19) - resize(c2_x(0), 19);
        c3_ddx(2) <= resize(c2_x(2), 19) - resize(c2_x(1), 19);
        c3_dy(0)  <= unsigned(c2_y(2) - c2_y(0));   -- 0 .. 2^18-1 (sorted)
        c3_dy(1)  <= unsigned(c2_y(1) - c2_y(0));
        c3_dy(2)  <= unsigned(c2_y(2) - c2_y(1));
        c3_nt     <= line_of(c2_y(0));
        c3_nm     <= line_of(c2_y(1));
        c3_nb     <= line_of(c2_y(2));
        c3_kt     <= 8 - unsigned(c2_y(0)(3 downto 0));
        c3_km     <= 8 - unsigned(c2_y(1)(3 downto 0));
        c3_bt     <= unsigned(shift_left(resize(c2_x(0), 32), 12)) - 16#8000#;
        c3_bm     <= unsigned(shift_left(resize(c2_x(1), 32), 12)) - 16#8000#;
        c3_odd    <= c2_odd;
        c3_ok     <= c2_ok;
        c3_cull   <= c2_cull;
      end if;

      if f_tri = '1' and f_cnt = 3 then
        -- step 4: determinant, |dx|, line checks, the case and the lines of the TRAP
        c4_a <= resize(c3_p1, 39) - resize(c3_p2, 39);
        for e in 0 to 2 loop
          ddx := c3_ddx(e);
          if ddx < 0 then
            ddx := -ddx;
            c4_neg(e) <= '1';
          else
            c4_neg(e) <= '0';
          end if;
          c4_adx(e) <= unsigned(ddx(17 downto 0));
        end loop;
        nt := c3_nt;
        nm := c3_nm;
        nb := c3_nb;
        if nb <= nt or nb <= 0 or nt >= C_H then
          c4_ok <= '0';
        else
          c4_ok <= c3_ok;
        end if;
        merge    := nm > nt and nb > nm and nm > 0 and nm < C_H;
        upper    := nm > nt and maxz(nt) < minh(nm);
        lower    := nb > nm and maxz(nm) < minh(nb);
        c4_merge <= '1' when merge else '0';
        c4_upper <= '1' when not merge and upper else '0';
        c4_lower <= '1' when not merge and not upper and lower else '0';
        c4_none  <= '1' when not merge and not upper and not lower else '0';
        c4_mt    <= unsigned(maxz(nt)(C_COORD_BITS-1 downto 0));
        c4_mm    <= unsigned(maxz(nm)(C_COORD_BITS-1 downto 0));
        c4_hm    <= unsigned(minh(nm)(C_COORD_BITS-1 downto 0));
        c4_hb    <= unsigned(minh(nb)(C_COORD_BITS-1 downto 0));
        c4_ym   <= unsigned(nm(C_COORD_BITS-1 downto 0));
        c4_offt <= negz(nt);
        c4_offm <= negz(nm);
        c4_odd  <= c3_odd;
        c4_cull <= c3_cull;
      end if;

      if f_tri = '1' and f_cnt = 4 then
        -- step 5: drop decision, side of the middle vertex. The determinant
        -- of the sorted vertices is -A for an even sort permutation and A for
        -- an odd one; the middle vertex is left if it is > 0.
        if c4_ok = '0' or c4_none = '1' or c4_a = 0 or (c4_cull = '1' and c4_a >= 0) then
          c5_drop <= '1';
        else
          c5_drop <= '0';
        end if;
        if c4_odd = '1' then
          c5_mleft <= '1' when c4_a > 0 else '0';
        else
          c5_mleft <= '1' when c4_a < 0 else '0';
        end if;
        -- the lines of the TRAP: [max(nt, 0), min(nb, height)) with S,
        -- [max(nt, 0), min(nm, height)) upper part, [max(nm, 0), min(nb, height)) lower part
        c5_y0 <= c4_mm when c4_lower = '1' else c4_mt;
        c5_y1 <= c4_hm when c4_upper = '1' else c4_hb;
        -- |A| for the planes (|A| < 2^37)
        if c4_a < 0 then
          ad := -c4_a;
        else
          ad := c4_a;
        end if;
        c5_ad <= unsigned(ad(36 downto 0));
        if G_SETUP_FAST then
          for e in 0 to 2 loop
            c5_bn(e) <= resize(bitlen(c4_adx(e)), 5);
            c5_bd(e) <= resize(bitlen(c3_dy(e)), 5);
          end loop;
        end if;
      end if;

      if G_SETUP_FAST and f_tri = '1' and f_cnt = 5 then
        -- step 6: the quotient digits of each edge, m = ceil((bn + 16 - bd + 1) / 2) with bn = bitlen(|dx|),
        -- bd = bitlen(dy) (Q < 4^m, thus the first 17 - m digits are 0); 17 for dy = 0 (the edge is not used,
        -- the same result as without G_SETUP_FAST); at least C_M_MIN (smaller shifters, D stays below F and P)
        for e in 0 to 2 loop
          if c5_bd(e) = 0 then
            me := 17;
          elsif c5_bn(e) = 0 then
            me := 0;
          else
            me := to_integer(digits(resize(c5_bn(e), 6) + 16, resize(c5_bd(e), 6)));
          end if;
          -- at least C_M_MIN steps (D then takes at least C_M_MIN + 1 clocks, not more than F and P): fewer
          -- shift amounts in step 7
          if me < C_M_MIN then
            me := C_M_MIN;
          end if;
          c6_m(e) <= to_unsigned(me, 6);
          c6_k(e) <= to_unsigned(me - C_M_MIN, 3);
        end loop;
      end if;

      if G_SETUP_FAST and f_tri = '1' and f_cnt = 6 then
        -- step 7: the numerator without the leading digits and the remainder after them, the D clocks
        -- max(1, m) (used from f_cnt = 7)
        dmx := 1;
        for e in 0 to 2 loop
          if to_integer(c6_m(e)) > dmx then
            dmx := to_integer(c6_m(e));
          end if;
          k := to_integer(c6_k(e));
          c7_num(e) <= shift_left(c4_adx(e) & x"0000", 34 - 2 * C_M_MIN - 2 * k);
          c7_r(e)   <= resize(shift_right(c4_adx(e) & x"0000", 2 * C_M_MIN + 2 * k), 18);
        end loop;
        c6_dl <= dmx;
      end if;
    end if;
  end process f_p;

  -----------------------------------------------------------------------------
  -- stage D: the operands of P and the three dividers
  -----------------------------------------------------------------------------
  f_ops <= std_logic_vector(c3_dy(2)) & std_logic_vector(c3_dy(1)) & std_logic_vector(c3_dy(0)) & c4_neg
           & std_logic_vector(c3_kt) & std_logic_vector(c3_km) & std_logic_vector(c3_bt) & std_logic_vector(c3_bm)
           & c5_mleft & c4_merge & c4_lower & std_logic_vector(c5_y0) & std_logic_vector(c5_y1)
           & std_logic_vector(c4_ym) & std_logic_vector(c4_offt) & std_logic_vector(c4_offm);
  -- two slots of distributed RAM, the read slot is the register sk_p (before: flip flops, two_i = d_v; earlier
  -- SRLs, whose address pins on d_v were the worst path of the setup)
  op_skid : entity work.sgpu_skid
    generic map (G_WIDTH => C_OPW, G_RAM => true)
    port map (clk_i => clk_i, push_i => f_mv, d_i => f_ops, wsel_i => sk_w, rsel_i => sk_p, q_o => p_ops);
  e_skid : entity work.sgpu_skid
    generic map (G_WIDTH => C_EW, G_RAM => true)
    port map (clk_i => clk_i, push_i => f_mv, d_i => f_e, wsel_i => sk_w, rsel_i => sk_p, q_o => p_e);
  ops_p : process(all)
    variable v : std_logic_vector(C_OPW-1 downto 0);
  begin
    v := p_ops;
    p_offm  <= unsigned(v(12 downto 0));
    p_offt  <= unsigned(v(25 downto 13));
    p_ym    <= unsigned(v(38 downto 26));
    p_y1    <= unsigned(v(51 downto 39));
    p_y0    <= unsigned(v(64 downto 52));
    p_lower <= v(65);
    p_merge <= v(66);
    p_mleft <= v(67);
    p_bm    <= unsigned(v(99 downto 68));
    p_bt    <= unsigned(v(131 downto 100));
    p_km    <= unsigned(v(135 downto 132));
    p_kt    <= unsigned(v(139 downto 136));
    p_neg   <= v(142 downto 140);
    for e in 0 to 2 loop
      p_dy(e) <= unsigned(v(160 + 18*e downto 143 + 18*e));
    end loop;
  end process ops_p;

  div_g : for e in 0 to 2 generate
    div_num(e) <= c7_num(e) when G_SETUP_FAST else c4_adx(e) & x"0000";
    div : entity work.sgpu_div_r4
      generic map (G_NUM_BITS => 34, G_DEN_BITS => 18, G_STEPS => G_SETUP_FAST)
      port map (
        clk_i   => clk_i,
        start_i => d_start,
        num_i   => div_num(e),
        den_i   => c3_dy(e),
        steps_i => c6_m(e),
        r_i     => c7_r(e),
        busy_o  => open,
        q_o     => div_q(e),
        r_o     => div_r(e));
  end generate div_g;

  -----------------------------------------------------------------------------
  -- stage P: c and X(n0) for each edge (one edge in each clock), then the
  -- start values at y0
  -----------------------------------------------------------------------------
  p_p : process(clk_i)
    variable e    : natural range 0 to 2;
    variable q    : unsigned(35 downto 0);
    variable si   : natural range 1 to 2;
    variable l, r : natural range 0 to 2;
  begin
    if rising_edge(clk_i) then
      if d_mv = '1' then
        p_qu    <= div_q;
        p_ru    <= div_r;
      end if;

      -- Step s has edge e in the clock with p_cnt = e + s. The steps have no enable: the delays of the
      -- operands are shift registers.
      -- s0: the operands of edge p_cnt
      e := minimum(p_cnt, 2);
      s0_qu  <= p_qu(e);
      s0_ru  <= p_ru(e);
      s0_rz  <= '1' when p_ru(e) = 0 else '0';
      s0_neg <= p_neg(e);
      s0_dy  <= p_dy(e);
      if e = 2 then
        s0_k <= p_km;
        s0_b <= p_bm;
      else
        s0_k <= p_kt;
        s0_b <= p_bt;
      end if;

      -- s1: signed Q = floor(dx * 2^16 / dy) and R (0 <= R < dy)
      q := resize(s0_qu, 36);
      if s0_neg = '1' then
        -- -(Qu + (Ru /= 0)) = not Qu + (Ru = 0)
        if s0_rz = '1' then
          s1_q <= (not q) + 1;
        else
          s1_q <= not q;
        end if;
      else
        s1_q <= q;
      end if;
      if s0_neg = '1' and s0_rz = '0' then
        s1_r <= s0_dy - s0_ru;
      else
        s1_r <= s0_ru;
      end if;
      s1_k  <= s0_k;
      s1_b  <= s0_b;
      s1_dy <= s0_dy;

      -- s2: partial products of k * Q, k * R, dx = Q saturated to int32
      s2_kqa <= resize(s1_q * s1_k(1 downto 0), 36);
      s2_kqb <= resize(s1_q * s1_k(3 downto 2), 36);
      s2_kr  <= s1_k * s1_r;
      if s1_q(35 downto 31) = "00000" or s1_q(35 downto 31) = "11111" then
        s2_dx <= s1_q(31 downto 0);
      elsif s1_q(35) = '1' then
        s2_dx <= x"80000000";
      else
        s2_dx <= x"7FFFFFFF";
      end if;
      s2_dy <= s1_dy;
      s2_b  <= s1_b;

      -- s3: k * Q mod 2^36 = 16 q + f
      s3_kq <= s2_kqa + shift_left(s2_kqb, 2);
      s3_kr <= s2_kr;
      s3_dx <= s2_dx;
      s3_dy <= s2_dy;
      s3_b  <= s2_b;

      -- s4: M > 16 dy <=> k R > (16 - f) dy
      s4_g  <= resize((to_unsigned(16, 5) - resize(s3_kq(3 downto 0), 5)) * s3_dy, 23);
      s4_f0 <= '1' when s3_kq(3 downto 0) /= 0 else '0';
      s4_kr <= s3_kr;
      s4_q  <= s3_kq(35 downto 4);
      s4_dx <= s3_dx;
      s4_b  <= s3_b;

      -- s5: c = q + (M > 0) + (M > 16 dy) (M > 0 <=> f /= 0 or k R /= 0)
      if (s4_f0 = '1' or s4_kr /= 0) and resize(s4_kr, 23) > s4_g then
        s5_inc <= "10";
      elsif s4_f0 = '1' or s4_kr /= 0 then
        s5_inc <= "01";
      else
        s5_inc <= "00";
      end if;
      s5_bq <= s4_b + s4_q;
      s5_dx <= s4_dx;

      if p_tri = '1' and p_cnt >= 6 and p_cnt <= 8 then
        -- store: X(n0) = xa * 4096 - 0x8000 + c of edge p_cnt - 6
        e_x0(p_cnt - 6) <= s5_bq + s5_inc;
        e_dx(p_cnt - 6) <= s5_dx;
      end if;

      if p_tri = '1' and p_cnt = 9 then
        -- the left and the right edge
        if p_lower = '1' then
          si := 2;
        else
          si := 1;
        end if;
        if p_mleft = '1' then
          l := si;
          r := 0;
        else
          l := 0;
          r := si;
        end if;
        m_offl <= p_offm when l = 2 else p_offt;
        m_offr <= p_offm when r = 2 else p_offt;
        m_dxl  <= e_dx(l);
        m_dxr  <= e_dx(r);
        m_x0l  <= e_x0(l);
        m_x0r  <= e_x0(r);
      end if;

      -- off * dx (32-bit wrap) with two register stages, then the start
      -- values at y0 (valid in the clock with p_cnt = 13)
      if p_tri = '1' and p_cnt = 10 then
        mp1_l <= resize(m_offl * m_dxl, 32);
        mp1_r <= resize(m_offr * m_dxr, 32);
      end if;
      if p_tri = '1' and p_cnt = 11 then
        mp2_l <= mp1_l;
        mp2_r <= mp1_r;
      end if;
      if p_tri = '1' and p_cnt = 12 then
        t_xl <= m_x0l + mp2_l;
        t_xr <= m_x0r + mp2_r;
      end if;
    end if;
  end process p_p;

  -----------------------------------------------------------------------------
  -- planes (G_ZBUFFER or G_GOURAUD): numerators in F, divider groups
  -- in D, p0 in P. Each step computes once for each TRI with Z or G.
  -----------------------------------------------------------------------------
  pl_g : if C_PL generate
    signal st_z, st_c : std_logic;
    signal pn_x, pn_y : signed(57 downto 0);
    signal plane_mul_en : std_logic := '0';
    -- the operands of the plane products, one clock after c1_* (valid from
    -- f_cnt = 2, the first product is at the end of f_cnt = 2). Only the
    -- plane DSPs read them, so synthesis takes them into the A registers
    -- (c1_ax, c1_ay, c1_by also feed the
    -- determinant; the paths c1_* -> first DSP -> PCIN of the second DSP
    -- were -0.17 ns in an earlier build)
    signal pb_ax, pb_ay, pb_bx, pb_by : d19_t := (others => '0');
  begin

    -- F: plane k (0 Z, 1 .. 3 R, G, B) has its operands in the clock with
    -- f_cnt = k + 1, its products at k + 2 (and a pipeline register at
    -- k + 3), X and Y at k + 4, N at k + 5 and M at k + 6. Then the steps
    -- of the divider groups: bit lengths (10), digits (11), denominators and D clocks (12).
    pl_f_p : process(clk_i)
      variable k      : natural range 0 to 3;
      variable v0, v1, v2 : signed(32 downto 0);
      variable mx, my : unsigned(55 downto 0);
      variable sh     : natural range 4 to 20;
      variable mz, mc : unsigned(5 downto 0);
      variable dl     : natural range 0 to 31;
    begin
      if rising_edge(clk_i) then
        -- Decode the DSP clock enable one clock ahead of the multiply.
        plane_mul_en <= f_zg when i_take = '0' and f_cnt >= 1 and f_cnt <= 4 else '0';
        pb_ax <= c1_ax;
        pb_ay <= c1_ay;
        pb_bx <= c1_bx;
        pb_by <= c1_by;
        if plane_mul_en = '1' then
          pb_p1 <= pa_dv1 * pb_by;
          pb_p2 <= pa_dv2 * pb_ay;
          pb_p3 <= pa_dv2 * pb_ax;
          pb_p4 <= pa_dv1 * pb_bx;
        end if;
        if f_zg = '1' then
          if f_cnt >= 1 and f_cnt <= 4 then
            k  := f_cnt - 1;
            v0 := (others => '0');
            v1 := (others => '0');
            v2 := (others => '0');
            if k = 0 then
              if C_Z then
                v0 := signed(resize(unsigned(word(f_e, C_SZ, 1)), 33));
                v1 := signed(resize(unsigned(word(f_e, C_SZ, 2)), 33));
                v2 := signed(resize(unsigned(word(f_e, C_SZ, 3)), 33));
              end if;
            elsif C_G then
              v0 := signed(resize(unsigned(word(f_e, C_SG + k - 1, 1)(7 downto 0)), 33));
              v1 := signed(resize(unsigned(word(f_e, C_SG + k - 1, 2)(7 downto 0)), 33));
              v2 := signed(resize(unsigned(word(f_e, C_SG + k - 1, 3)(7 downto 0)), 33));
            end if;
            pa_dv1 <= v1 - v0;
            pa_dv2 <= v2 - v0;
          end if;
          if f_cnt >= 3 and f_cnt <= 6 then
            pc_p1 <= pb_p1;
            pc_p2 <= pb_p2;
            pc_p3 <= pb_p3;
            pc_p4 <= pb_p4;
          end if;
          if f_cnt >= 4 and f_cnt <= 7 then
            -- X and Y with the sign of A (c4_a is valid from f_cnt = 4)
            if c4_a(c4_a'high) = '1' then
              px_x <= resize(pc_p2, 53) - resize(pc_p1, 53);
              px_y <= resize(pc_p4, 53) - resize(pc_p3, 53);
            else
              px_x <= resize(pc_p1, 53) - resize(pc_p2, 53);
              px_y <= resize(pc_p3, 53) - resize(pc_p4, 53);
            end if;
          end if;
          if f_cnt >= 5 and f_cnt <= 8 then
            -- N = X * 2^sh + (|A| >> 1)
            sh := 4 when f_cnt = 5 else 20;
            pn_x <= shift_left(resize(px_x, 58), sh) + signed(resize(c5_ad(36 downto 1), 58));
            pn_y <= shift_left(resize(px_y, 58), sh) + signed(resize(c5_ad(36 downto 1), 58));
          end if;
          if f_cnt >= 6 and f_cnt <= 9 then
            -- M = N or not N, using the registered signed numerator.
            k  := f_cnt - 6;
            mx := unsigned(pn_x(55 downto 0)) when pn_x(57) = '0' else unsigned(not pn_x(55 downto 0));
            my := unsigned(pn_y(55 downto 0)) when pn_y(57) = '0' else unsigned(not pn_y(55 downto 0));
            c_m(2*k)       <= mx;
            c_m(2*k + 1)   <= my;
            c_neg(2*k)     <= pn_x(57);
            c_neg(2*k + 1) <= pn_y(57);
            if k = 0 then
              c_orz <= mx or my;
            elsif k = 1 then
              c_orc <= mx or my;
            else
              c_orc <= c_orc or mx or my;
            end if;
          end if;
          if f_cnt = 10 then
            c_bnz <= bitlen(c_orz);
            c_bnc <= bitlen(c_orc);
            c_bd  <= bitlen(c5_ad);
          end if;
          if f_cnt = 11 then
            mz := digits(c_bnz, c_bd) when f_hz = '1' else (others => '0');
            mc := digits(c_bnc, c_bd) when f_hg = '1' else (others => '0');
            c_mz <= mz;
            c_mc <= mc;
          end if;
          if f_cnt = 12 then
            -- D clocks max(17, mz, mc) (used from f_cnt = 13)
            dl := C_D_LAT;
            if G_SETUP_FAST then
              dl := c6_dl;
            end if;
            if to_integer(c_mz) > dl then
              dl := to_integer(c_mz);
            end if;
            if to_integer(c_mc) > dl then
              dl := to_integer(c_mc);
            end if;
            c_dlat <= dl;
            -- |A| * 4^(m-1) and 3 |A| * 4^(m-1) (not used for m = 0)
            c_d1z <= shift_left(resize(c5_ad, 56), 2 * maximum(1, to_integer(c_mz)) - 2);
            c_d1c <= shift_left(resize(c5_ad, 48), 2 * maximum(1, to_integer(c_mc)) - 2);
          end if;
        end if;
      end if;
    end process pl_f_p;

    -- D: the divider groups start with the edge dividers
    st_z <= d_start and f_hz;
    st_c <= d_start and f_hg;

    divz_g : if C_Z and not G_RECIP_PLANES generate
      divz : entity work.sgpu_div_r4g
        generic map (G_N => 2, G_W => 56, G_QBITS => 36)
        port map (
          clk_i   => clk_i,
          start_i => st_z,
          steps_i => c_mz,
          neg_i   => c_neg(1 downto 0),
          num_i   => std_logic_vector(c_m(1)) & std_logic_vector(c_m(0)),
          d1_i    => c_d1z,
          busy_o  => open,
          q_o     => pdz_q);
    end generate divz_g;

    divc_g : if C_G and not G_RECIP_PLANES generate
      divc : entity work.sgpu_div_r4g
        generic map (G_N => 6, G_W => 48, G_QBITS => 36)
        port map (
          clk_i   => clk_i,
          start_i => st_c,
          steps_i => c_mc,
          neg_i   => c_neg(7 downto 2),
          num_i   => std_logic_vector(c_m(7)(47 downto 0)) & std_logic_vector(c_m(6)(47 downto 0))
                     & std_logic_vector(c_m(5)(47 downto 0)) & std_logic_vector(c_m(4)(47 downto 0))
                     & std_logic_vector(c_m(3)(47 downto 0)) & std_logic_vector(c_m(2)(47 downto 0)),
          d1_i    => c_d1c,
          busy_o  => open,
          q_o     => pdc_q);
    end generate divc_g;

    reciprocal_g : if G_RECIP_PLANES generate
      signal start : std_logic;
      signal steps : unsigned(5 downto 0);
      signal d1    : unsigned(57 downto 0);
      signal nums  : std_logic_vector(8*56-1 downto 0);
      signal quot  : std_logic_vector(8*36-1 downto 0);
    begin
      start <= st_z or st_c;
      process(clk_i)
        variable m : unsigned(5 downto 0);
      begin
        if rising_edge(clk_i) then
          if f_zg = '1' and f_cnt = 12 then
            m := digits(to_unsigned(57, 6), c_bd);
            steps <= m;
            d1 <= shift_left(resize(c5_ad, 58), 2*maximum(1, to_integer(m))-2);
          end if;
        end if;
      end process;
      nums_g : for i in 0 to 7 generate
        nums(56*i+55 downto 56*i) <= std_logic_vector(c_m(i)) when i < 2 else
                                     x"00" & std_logic_vector(c_m(i)(47 downto 0));
      end generate nums_g;
      div : entity work.sgpu_div_recip_planes
        port map (clk_i => clk_i, start_i => start, den_i => c5_ad, steps_i => steps, d1_i => d1,
                  neg_i => c_neg, num_i => nums, busy_o => recip_busy, q_o => quot);
      z_g : if C_Z generate
        pdz_q <= quot(71 downto 0);
      end generate z_g;
      color_g : if C_G generate
        pdc_q <= quot(287 downto 72);
      end generate color_g;
    end generate reciprocal_g;

    -- P: px, py (36 bits) at d_mv, then for plane k: operands at p_cnt = k,
    -- products at k + 1 (pipeline register at k + 2), t at k + 3, p0 at k + 4
    pl_p_p : process(clk_i)
      variable k      : natural range 0 to 3;
      variable q      : unsigned(35 downto 0);
      variable pa, pb : signed(54 downto 0);
    begin
      if rising_edge(clk_i) then
        if d_mv = '1' then
          for i in 0 to 7 loop
            if i < 2 then
              q := unsigned(pdz_q(i*36+35 downto i*36));
            else
              q := unsigned(pdc_q((i-2)*36+35 downto (i-2)*36));
            end if;
            -- floor(N / d) = not floor(not N / d) for N < 0
            p_q(i) <= q;
          end loop;
        end if;
        -- no enables before the result: the delay of v0 is a shift register
        k      := minimum(p_cnt, 3);
        pp0_qx <= signed(p_q(2*k));
        pp0_qy <= signed(p_q(2*k + 1));
        pp0_a  <= 8 - resize(signed(word(p_e, 1, 1)(17 downto 0)), 19);
        pp0_b  <= 8 - resize(signed(word(p_e, 1, 2)(17 downto 0)), 19);
        pp0_v0 <= (others => '0');
        if k = 0 then
          if C_Z then
            pp0_v0 <= unsigned(word(p_e, C_SZ, 1));
          end if;
        elsif C_G then
          pp0_v0 <= x"00" & unsigned(word(p_e, C_SG + k - 1, 1)(7 downto 0)) & x"8000";
        end if;
        -- modulo 2^36
        pa     := pp0_qx * pp0_a;
        pb     := pp0_qy * pp0_b;
        pp1_ma <= unsigned(pa(35 downto 0));
        pp1_mb <= unsigned(pb(35 downto 0));
        pp1_v0 <= pp0_v0;
        pp2_ma <= pp1_ma;
        pp2_mb <= pp1_mb;
        pp2_v0 <= pp1_v0;
        pp3_t  <= pp2_ma + pp2_mb + 8;
        pp3_v0 <= pp2_v0;
        if p_zg = '1' and p_cnt >= 4 and p_cnt <= 7 then
          pl_p0(p_cnt - 4) <= pp3_v0 + pp3_t(35 downto 4);
        end if;
        -- G_POLY_OFFSET: the clamped bias (modulo 2^32) into p0 of the Z plane
        if G_POLY_OFFSET and C_Z and p_hz = '1' and p_cnt = 8 then
          pl_p0(0) <= pl_p0(0) + po_b;
        end if;
      end if;
    end process pl_p_p;

    po_g : if G_POLY_OFFSET and C_Z generate
      po_p : process(clk_i)
        constant C_MSAT : signed(32 downto 0) := to_signed(2**24 - 1, 33);
        variable a, b   : signed(32 downto 0);
        variable z0, z1 : unsigned(31 downto 0);
        variable f      : std_logic_vector(23 downto 0);
        variable s1, s2 : signed(35 downto 0);
      begin
        if rising_edge(clk_i) then
          -- A
          a := abs(resize(signed(p_q(0)(31 downto 0)), 33));
          b := abs(resize(signed(p_q(1)(31 downto 0)), 33));
          if a > C_MSAT then a := C_MSAT; end if;
          if b > C_MSAT then b := C_MSAT; end if;
          po_ax <= unsigned(a(23 downto 0));
          po_ay <= unsigned(b(23 downto 0));
          z0 := unsigned(word(p_e, C_SZ, 1));
          z1 := unsigned(word(p_e, C_SZ, 2));
          if z0 < z1 then
            po_z01n <= z0;
            po_z01x <= z1;
          else
            po_z01n <= z1;
            po_z01x <= z0;
          end if;
          po_z2 <= unsigned(word(p_e, C_SZ, 3));
          -- B
          if po_ax > po_ay then po_m <= po_ax; else po_m <= po_ay; end if;
          if po_z2 < po_z01n then po_zmin <= po_z2; else po_zmin <= po_z01n; end if;
          if po_z2 > po_z01x then po_zmax <= po_z2; else po_zmax <= po_z01x; end if;
          -- C
          f := word(p_e, C_SZ, 0)(23 downto 0);
          po_prod   <= resize(signed(f(7 downto 0)) * signed('0' & po_m), 34);
          po_zmin_c <= po_zmin;
          po_zmax_c <= po_zmax;
          -- D
          po_bias   <= resize(shift_right(po_prod, 4), 35) + shift_left(resize(signed(f(23 downto 8)), 35), 16);
          po_zmin_d <= po_zmin_c;
          po_zmax_d <= po_zmax_c;
          -- E: b + zmin < 0: b = -zmin; b + zmax > 2^32 - 1: b = 2^32 - 1 - zmax
          s1 := resize(po_bias, 36) + signed(resize(po_zmin_d, 36));
          s2 := resize(po_bias, 36) + signed(resize(po_zmax_d, 36));
          if s1 < 0 then
            po_b <= 0 - po_zmin_d;
          elsif s2(35 downto 32) /= "0000" then   -- s2 >= 2^32 (s1 >= 0, thus s2 >= 0)
            po_b <= not po_zmax_d;
          else
            po_b <= unsigned(po_bias(31 downto 0));
          end if;
        end if;
      end process po_p;
    end generate po_g;

  end generate pl_g;

  pl_n : if not C_PL generate
    c_neg  <= (others => '0');
    c_dlat <= C_D_LAT;
    p_q    <= (others => (others => '0'));
    pl_p0  <= (others => (others => '0'));
  end generate pl_n;
  divz_n : if not C_Z generate
    pdz_q <= (others => '0');
  end generate divz_n;
  divc_n : if not C_G generate
    pdc_q <= (others => '0');
  end generate divc_n;

  -- the TRAP of the TRI (unit 2 only with S, the Z and G slots only with the
  -- flags Z and G; with G_WALK_MASK the walker ignores the slots without their
  -- flag, thus they need no mask)
  res_p : process(all)
    variable t  : ent_t;
    variable fz : std_logic_vector(3 downto 0);   -- flags ZW, G, Z, S
    variable b  : natural;
    variable sc : std_logic;                      -- scissor field of the TRI (enable)
  begin
    t  := (others => '0');
    sc := p_e(96+22);
    fz := (p_hz and p_e(C_F_ZW)) & p_hg & p_hz & (p_merge or sc);
    t(31 downto 0)    := C_OP_TRAP & "0000" & fz & "000" & std_logic_vector(p_y0);
    if C_Z and (p_hz = '1' or G_WALK_MASK) then
      b := C_SZ * C_UNIT_BITS;
      t(b+31 downto b)     := C_OP_CONT & x"000000";
      t(b+63 downto b+32)  := std_logic_vector(pl_p0(0));
      t(b+95 downto b+64)  := std_logic_vector(p_q(0)(31 downto 0));
      t(b+127 downto b+96) := std_logic_vector(p_q(1)(31 downto 0));
    end if;
    if C_G and (p_hg = '1' or G_WALK_MASK) then
      for k in 0 to 2 loop
        b := (C_SG + k) * C_UNIT_BITS;
        t(b+31 downto b)     := C_OP_CONT & x"000000";
        t(b+63 downto b+32)  := std_logic_vector(pl_p0(k + 1));
        t(b+95 downto b+64)  := std_logic_vector(p_q(2 + 2*k)(31 downto 0));
        t(b+127 downto b+96) := std_logic_vector(p_q(3 + 2*k)(31 downto 0));
      end loop;
    end if;
    t(63 downto 32)   := p_e(63 downto 48) & "000" & std_logic_vector(p_y1);
    if G_ZFUNC and p_hz = '1' then
      t(23 downto 21) := p_e(23 downto 21);
    end if;
    t(95 downto 64)   := p_e(95 downto 64);
    t(127 downto 96)  := std_logic_vector(t_xl);
    t(159 downto 128) := C_OP_CONT & x"000000";
    -- raster fields (SGPU_CAPS3_RASTER): word 3 of unit 0 of the TRI (22:0 scissor, 26:23 protected
    -- bytes) and bits 23:0 of word 0 of unit 1 (without the texture bit 12); the output mask keeps
    -- only the fields of the options
    t(15 downto 13)   := p_e(96+25 downto 96+23);
    t(45)             := p_e(96+26);
    t(128+23 downto 128+13) := p_e(128+23 downto 128+13);
    t(128+11 downto 128)    := p_e(128+11 downto 128);
    t(191 downto 160) := std_logic_vector(m_dxl);
    t(223 downto 192) := std_logic_vector(t_xr);
    t(255 downto 224) := std_logic_vector(m_dxr);
    if p_merge = '1' or G_WALK_MASK then
      t(287 downto 256) := C_OP_CONT & "0000000" & (not p_mleft) & "000" & std_logic_vector(p_ym);
      t(319 downto 288) := std_logic_vector(e_x0(2));
      t(351 downto 320) := std_logic_vector(e_dx(2));
    end if;
    if sc = '1' then
      if p_merge = '0' then
        -- the switch unit of the scissor: no switch (ym 0x1FFF, side 0)
        t(351 downto 256) := (others => '0');
        t(287 downto 256) := C_OP_CONT & "000" & x"0" & "0" & "000" & "1111111111111";
      end if;
      t(352+22 downto 352) := p_e(96+22 downto 96);
    end if;
    t_ent <= t;
  end process res_p;

  q_d <= t_ent and C_OMASK when p_tri = '1' else
         p_e and C_OMASK;

  -----------------------------------------------------------------------------
  -- Output FIFO and two-entry register buffer. The buffer read from BRAM
  -- depends only on registered occupancy, not on the walker merge decision.
  -----------------------------------------------------------------------------
  fifo : entity work.sgpu_bram_fifo
    generic map (G_WIDTH => C_EW, G_DEPTH => G_DEPTH)
    port map (
      clk_i   => clk_i,
      rst_i   => rst_i,
      clr_i   => frame_i,
      wr_i    => q_wr,
      d_i     => q_d,
      full_o  => q_full,
      afull_o => q_afull,
      rd_i    => fifo_rd,
      valid_o => fifo_valid,
      q_o     => fifo_entry);

  fifo_rd   <= not spare_valid;
  o_valid_o <= head_valid;

  -- the data is in shift registers (sgpu_skid); the opcode, y0 and order of the head (the merge
  -- decision of the walker) are registers
  skid : entity work.sgpu_skid
    generic map (G_WIDTH => C_EW)
    port map (
      clk_i  => clk_i,
      push_i => fifo_valid and fifo_rd,
      d_i    => fifo_entry,
      two_i  => spare_valid,
      q_o    => skid_q);

  o_entry_p : process(all)
  begin
    o_entry_o <= skid_q;
    o_entry_o(C_HK-1 downto 0) <= head_k;
  end process o_entry_p;

  output_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      -- Speculatively copy every fetched word. Only a stalled head makes
      -- the copy valid; the walker decision need not enable the data flops.
      if fifo_valid = '1' and fifo_rd = '1' then
        spare_k <= fifo_entry(C_HK-1 downto 0);
      end if;
      if o_rd_i = '1' and spare_valid = '1' then
        head_k <= spare_k;
        spare_valid <= '0';
      elsif fifo_valid = '1' and fifo_rd = '1' then
        if head_valid = '0' or o_rd_i = '1' then
          head_k <= fifo_entry(C_HK-1 downto 0);
          head_valid <= '1';
        else
          spare_valid <= '1';
        end if;
      elsif o_rd_i = '1' then
        head_valid <= '0';
      end if;

      if frame_i = '1' or rst_i = '1' then
        head_valid <= '0';
        spare_valid <= '0';
      end if;
    end if;
  end process output_p;

  busy_o  <= f_v or d_v or p_v;
  tri_o   <= tri_r;
  drop_o  <= drop_r;
  y0err_o <= y0err_r;

end architecture rtl;
