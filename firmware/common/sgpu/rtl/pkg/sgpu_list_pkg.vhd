-------------------------------------------------------------------------------
-- Title      : Display list format
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_list_pkg.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The display list format v2 (doc/ARCHITECTURE.md
--   sections 7.2 and 7.4). The same format is in sw/libsgpu/sgpu_list.h.
--   The list is a sequence of units of 4 words of 32 bits (128 bits, word 0
--   in bits 31:0). An entry has 1 unit (END, RECT) or 2 units (TRAP). The op
--   field of the second unit is C_OP_CONT, thus it is never END.
--   In the hardware, an entry has 256 bits (entry_t): unit 0 in bits
--   127:0, unit 1 in bits 255:128 (no defined value for 1-unit entries).
--     word 0  31:24 op         12:0  y0 (first line)
--     word 1  31:16 order      12:0  y1 (end line, not included)
--   RECT:
--     word 2  28:16 x1 (end)   12:0  x0 (first pixel)
--     word 3  color ARGB8888, premultiplied
--   TRAP (trapezoid with a flat color, Linux splits each triangle):
--     word 2  color ARGB8888, premultiplied
--     word 3  xl   left edge, signed 16.16: x at the center of line y0 - 0.5
--     word 4  31:24 C_OP_CONT, 23:0 reserved (0)
--     word 5  dxl  change of xl for each line, signed 16.16
--     word 6  xr   right edge, as xl
--     word 7  dxr  change of xr for each line
--     Line y0 + k: L = xl + k * dxl, R = xr + k * dxr (32-bit wrap). The
--     span is [ceil(L / 2^16), ceil(R / 2^16)), clipped to the line.
--   Format v3 (doc/ARCHITECTURE.md section 7.5, sw/libsgpu/sgpu_list.h):
--     word 0  23:16 flags. Each unit after unit 0 has op C_OP_CONT.
--     TRAP: unit 0, unit 1, [switch unit (C_F_S)], [Z unit (C_F_Z)],
--           [3 G units (C_F_G)]. TRI: 3 units (C_F_CULL), [Z unit (C_F_Z)],
--           [3 G units (C_F_G)], see sgpu_list.h.
--     unit_count() gives the number of units from unit 0.
--   Entry slots in the hardware (sgpu_core generics G_HW_SETUP,
--   G_ZBUFFER, G_GOURAUD): the list fetcher gives an entry of
--   f_units(...) slots of 128 bits (slot k in bits 128k+127 downto 128k):
--     slot 0  unit 0                  slot 1  unit 1
--     slot 2  switch unit (S)         if G_HW_SETUP (TRI: unit 2)
--     f_slot_z  Z unit                if G_ZBUFFER (TRI: Z unit, G_HW_SETUP)
--     f_slot_g  3 G units (R, G, B)   if G_GOURAUD (TRI: G units, G_HW_SETUP)
--   The fetcher puts each unit of a list entry into its slot and skips the
--   units that the configuration does not store. A slot without a unit has
--   no defined value (its flag is 0, thus it is not used); the slots after
--   unit 0 of a 1-unit entry also have no defined value.
--   f_slot_mask gives the bits of the slots that have a function. The
--   fetcher gives 0 in all other bits:
--     slot 0  word 0: op, the flags of the options that are on (S and
--             CULL: G_HW_SETUP, Z and ZW: G_ZBUFFER, G: G_GOURAUD), 12:0;
--             word 1: 31:16, 12:0; words 2 and 3
--     slot k  words 1 to 3; word 0 only in the switch slot: bits 16 (side)
--             and 12:0 (ym)
--   Thus the units after unit 0 have no C_OP_CONT in the slots. With all
--   generics false, an entry has 2 slots (256 bits, entry_t, as format
--   v2).
--   The op codes C_OP_POLY (0x04) and C_OP_IPOLY (0x06) are reserved. The
--   hardware polygon setup is retired. An entry with
--   one of these op codes has 1 unit (an unknown op).
--   C_OP_PTRI (0x07, option G_PACK_TRI of sgpu_core) is a packed triangle of
--   2 to 4 units (2 + raster unit C_F_R + 1 with C_F_Z or C_F_G), see
--   sgpu_list.h. The last pass of the list sort makes it from an ITRI; the
--   list fetcher unpacks it into the slots of the TRI (op C_OP_TRI).
--   The list is sorted by y0, then by order. op = C_OP_END ends the list.
--   A lower order is drawn first. For the same order, the entry that is
--   earlier in the list is drawn first.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_list_pkg is

  constant C_UNIT_BITS  : positive := 128;
  constant C_ENTRY_BITS : positive := 256;
  constant C_COORD_BITS : positive := 13;
  constant C_ORDER_BITS : positive := 16;

  constant C_OP_END  : std_logic_vector(7 downto 0) := x"00";
  constant C_OP_RECT : std_logic_vector(7 downto 0) := x"01";
  constant C_OP_TRAP : std_logic_vector(7 downto 0) := x"02";
  constant C_OP_TRI  : std_logic_vector(7 downto 0) := x"03";
  constant C_OP_POLY : std_logic_vector(7 downto 0) := x"04";   -- reserved (retired POLY)
  constant C_OP_ITRI : std_logic_vector(7 downto 0) := x"05";   -- G_HW_INDEX: indexed TRI (list sort)
  constant C_OP_IPOLY : std_logic_vector(7 downto 0) := x"06";  -- reserved (retired indexed POLY)
  constant C_OP_PTRI : std_logic_vector(7 downto 0) := x"07";   -- packed TRI (G_PACK_TRI)
  -- G_PACK_FLAT, only between the transform unit, the list sort and the fetcher (the CPU does not write them):
  -- PFLAT a short packed triangle, IFLAT an ITRI that becomes a PFLAT (the vertex bank bits are those of ITRI)
  constant C_OP_PFLAT : std_logic_vector(7 downto 0) := x"08";
  constant C_OP_IFLAT : std_logic_vector(7 downto 0) := x"0B";
  constant C_OP_CONT : std_logic_vector(7 downto 0) := x"FF";

  -- flags of format v3: bit numbers in word 0 of unit 0
  constant C_F_S    : natural := 16;   -- TRAP: edge switch unit
  constant C_F_R    : natural := 16;   -- ITRI, PTRI: raster unit (unit 1)
  constant C_F_Z    : natural := 17;   -- TRAP: Z plane unit, Z test
  constant C_F_G    : natural := 18;   -- TRAP: 3 color plane units
  constant C_F_ZW   : natural := 19;   -- TRAP: Z write
  constant C_F_CULL : natural := 20;   -- TRI: drop a clockwise triangle
  subtype blend_code_t is unsigned(6 downto 0);
  constant C_BLEND_META_MASK : std_logic_vector(63 downto 0) := x"0000200000E1E000";
  -- TRAP only: preserve A (45), R, G and B (15:13). Zero writes all bytes.
  constant C_COLOR_META_MASK : std_logic_vector(63 downto 0) := x"000020000000E000";
  function f_blend_code(e : std_logic_vector(63 downto 0)) return blend_code_t;
  function f_blend_src(code : blend_code_t) return unsigned;
  function f_blend_dst(code : blend_code_t) return unsigned;

  subtype unit_t is std_logic_vector(C_UNIT_BITS-1 downto 0);
  subtype entry_t is std_logic_vector(C_ENTRY_BITS-1 downto 0);
  subtype coord_t is unsigned(C_COORD_BITS-1 downto 0);
  subtype order_t is unsigned(C_ORDER_BITS-1 downto 0);

  function e_op(e : entry_t) return std_logic_vector;
  function e_y0(e : entry_t) return coord_t;
  function e_y1(e : entry_t) return coord_t;
  function e_order(e : entry_t) return order_t;
  function e_x0(e : entry_t) return coord_t;
  function e_x1(e : entry_t) return coord_t;
  function e_color(e : entry_t) return std_logic_vector;
  -- number of units of an entry, from the op field of unit 0 (format v2)
  function op_units(op : std_logic_vector(7 downto 0)) return positive;
  -- number of units of an entry, from unit 0 (format v3, op and flags)
  function unit_count(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0)) return positive;
  -- G_HW_INDEX (doc/ARCHITECTURE.md section 7.9): the units of an entry in
  -- the list sort: ITRI 1, others unit_count (thus IPOLY 1)
  function flat_tag(w : std_logic_vector(31 downto 0); op : std_logic_vector(7 downto 0)) return boolean;
  function flat_fits(x : signed; bits : positive) return boolean;
  function flat_restore(a : std_logic_vector(15 downto 0); lo : std_logic_vector(9 downto 0)) return std_logic_vector;
  function ix_units(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0); flat : boolean := false) return positive;
  -- the units after the expansion: ITRI as TRI (3 + Z + 3 G), with pack as
  -- PTRI, others ix_units
  function ix_xunits(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0); pack : boolean := false;
                     flat : boolean := false) return positive;
  -- a 28.4 coordinate of a PTRI: 18 bits, -131072 for a value outside
  -- -65536 .. 131071 (SGPU_TRI_VMIN .. SGPU_TRI_VMAX)
  function f_pk_coord(v : std_logic_vector(31 downto 0)) return std_logic_vector;
  -- TRAP fields
  function e_tcolor(e : entry_t) return std_logic_vector;
  function e_xl(e : entry_t) return signed;
  function e_dxl(e : entry_t) return signed;
  function e_xr(e : entry_t) return signed;
  function e_dxr(e : entry_t) return signed;

  -- entry slots of the hardware (see above)
  constant C_SLOT_S : natural := 2;
  function f_b2n(b : boolean) return natural;
  -- slots of an entry: 2 + S + Z + 3 G
  function f_units(hw_setup, zbuffer, gouraud : boolean) return positive;
  -- first slot of the Z unit and of the 3 G units
  function f_slot_z(hw_setup : boolean) return natural;
  function f_slot_g(hw_setup, zbuffer : boolean) return natural;
  -- slot of unit k (1 .. 6) of a TRAP or TRI entry with unit 0 u0 in a
  -- configuration; -1: the configuration does not store the unit (skip)
  function f_unit_slot(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0); k : natural;
                       hw_setup, zbuffer, gouraud : boolean) return integer;
  -- the bits of the slots of a configuration that have a function (see above)
  function f_slot_mask(hw_setup, zbuffer, gouraud : boolean) return std_logic_vector;
  -- the bits of the slots that sgpu_line_walker reads: f_slot_mask
  -- without the flag CULL and without word 3 of the switch slot. The output
  -- FIFO of sgpu_tri_setup in sgpu_core stores only these bits.
  function f_walk_mask(hw_setup, zbuffer, gouraud : boolean) return std_logic_vector;

end package sgpu_list_pkg;

package body sgpu_list_pkg is

  function f_blend_code(e : std_logic_vector(63 downto 0)) return blend_code_t is
    variable code : blend_code_t;
  begin
    if e(31 downto 24) = C_OP_RECT or e(31 downto 24) = C_OP_TRAP then
      code := unsigned(e(23 downto 21) & e(45) & e(15 downto 13));
    elsif e(31 downto 24) = C_OP_TRI then
      code := unsigned(e(23 downto 21) & e(16) & e(15 downto 13));
    else
      code := (others => '0');
    end if;
    if code > 72 then
      return to_unsigned(0, code'length);
    end if;
    return code;
  end function f_blend_code;

  function f_blend_src(code : blend_code_t) return unsigned is
    type factors_t is array (0 to 8) of natural;
    constant C_FACTORS : factors_t := (0, 1, 4, 5, 6, 7, 8, 9, 10);
    variable i : natural;
  begin
    if code = 0 or code > 72 then
      return to_unsigned(0, 4);
    end if;
    i := (to_integer(code)-1)/8;
    return to_unsigned(C_FACTORS(i), 4);
  end function f_blend_src;

  function f_blend_dst(code : blend_code_t) return unsigned is
    variable pair_index : blend_code_t;
  begin
    pair_index := code - 1;
    return resize(pair_index(2 downto 0), 4);
  end function f_blend_dst;
  function f_b2n(b : boolean) return natural is
  begin
    if b then
      return 1;
    end if;
    return 0;
  end function f_b2n;

  function f_units(hw_setup, zbuffer, gouraud : boolean) return positive is
  begin
    return 2 + f_b2n(hw_setup) + f_b2n(zbuffer) + 3 * f_b2n(gouraud);
  end function f_units;

  function f_slot_z(hw_setup : boolean) return natural is
  begin
    return 2 + f_b2n(hw_setup);
  end function f_slot_z;

  function f_slot_g(hw_setup, zbuffer : boolean) return natural is
  begin
    return 2 + f_b2n(hw_setup) + f_b2n(zbuffer);
  end function f_slot_g;

  function f_unit_slot(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0); k : natural;
                       hw_setup, zbuffer, gouraud : boolean) return integer is
    variable i : integer;
  begin
    if k = 1 then
      return 1;
    end if;
    if u0(31 downto 24) = C_OP_TRI then
      -- unit 2 into the switch slot (only with the hardware setup);
      -- the Z unit into the Z slot, the 3 G units into the G slots
      if not hw_setup then
        return -1;
      end if;
      if k = 2 then
        return C_SLOT_S;
      end if;
      i := k - 3;
      if u0(C_F_Z) = '1' then
        if i = 0 then
          if zbuffer then
            return f_slot_z(hw_setup);
          end if;
          return -1;
        end if;
        i := i - 1;
      end if;
      if u0(C_F_G) = '1' and i >= 0 and i <= 2 and gouraud then
        return f_slot_g(hw_setup, zbuffer) + i;
      end if;
      return -1;
    end if;
    -- TRAP: units 2 .. in the order S, Z, G
    i := k - 2;
    if u0(C_F_S) = '1' then
      if i = 0 then
        if hw_setup then
          return C_SLOT_S;
        end if;
        return -1;
      end if;
      i := i - 1;
    end if;
    if u0(C_F_Z) = '1' then
      if i = 0 then
        if zbuffer then
          return f_slot_z(hw_setup);
        end if;
        return -1;
      end if;
      i := i - 1;
    end if;
    if u0(C_F_G) = '1' and i >= 0 and i <= 2 and gouraud then
      return f_slot_g(hw_setup, zbuffer) + i;
    end if;
    return -1;
  end function f_unit_slot;

  function f_slot_mask(hw_setup, zbuffer, gouraud : boolean) return std_logic_vector is
    constant C_N : positive := f_units(hw_setup, zbuffer, gouraud);
    variable m : std_logic_vector(C_UNIT_BITS*C_N-1 downto 0) := (others => '1');
  begin
    -- slot 0: bits 23:16 (flags) and 15:13 of word 0, bits 15:13 of word 1
    m(23 downto 13) := (others => '0');
    m(32+15 downto 32+13) := (others => '0');
    if hw_setup then
      m(C_F_S)    := '1';
      m(C_F_CULL) := '1';
    end if;
    if zbuffer then
      m(C_F_Z)  := '1';
      m(C_F_ZW) := '1';
    end if;
    if gouraud then
      m(C_F_G) := '1';
    end if;
    -- slots after slot 0: no word 0, except side and ym of the switch slot
    for k in 1 to C_N-1 loop
      m(k*C_UNIT_BITS+31 downto k*C_UNIT_BITS) := (others => '0');
    end loop;
    if hw_setup then
      m(C_SLOT_S*C_UNIT_BITS+16) := '1';
      m(C_SLOT_S*C_UNIT_BITS+C_COORD_BITS-1 downto C_SLOT_S*C_UNIT_BITS) := (others => '1');
    end if;
    return m;
  end function f_slot_mask;

  function f_walk_mask(hw_setup, zbuffer, gouraud : boolean) return std_logic_vector is
    variable m : std_logic_vector(C_UNIT_BITS*f_units(hw_setup, zbuffer, gouraud)-1 downto 0);
  begin
    m := f_slot_mask(hw_setup, zbuffer, gouraud);
    m(C_F_CULL) := '0';
    if hw_setup then
      m(C_SLOT_S*C_UNIT_BITS+127 downto C_SLOT_S*C_UNIT_BITS+96) := (others => '0');
    end if;
    return m;
  end function f_walk_mask;

  function unit_count(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0)) return positive is
    variable n : natural;
  begin
    if u0(31 downto 24) = C_OP_TRAP then
      n := 2;
      if u0(C_F_S) = '1' then n := n + 1; end if;
      if u0(C_F_Z) = '1' then n := n + 1; end if;
      if u0(C_F_G) = '1' then n := n + 3; end if;
      return n;
    elsif u0(31 downto 24) = C_OP_TRI then
      n := 3;
      if u0(C_F_Z) = '1' then n := n + 1; end if;
      if u0(C_F_G) = '1' then n := n + 3; end if;
      return n;
    elsif u0(31 downto 24) = C_OP_PTRI then
      n := 2;
      if u0(C_F_R) = '1' then n := n + 1; end if;
      if u0(C_F_Z) = '1' or u0(C_F_G) = '1' then n := n + 1; end if;
      return n;
    end if;
    return 1;
  end function unit_count;

  function flat_tag(w : std_logic_vector(31 downto 0); op : std_logic_vector(7 downto 0)) return boolean is
  begin
    return w(31 downto 24) = op and w(C_F_Z) = '1' and w(C_F_G) = '0';
  end function;

  function flat_fits(x : signed; bits : positive) return boolean is
    alias a : signed(x'length-1 downto 0) is x;
    constant v : signed(x'length-1 downto bits-1) := a(x'length-1 downto bits-1);
  begin
    return (and v) = '1' or (or v) = '0';   -- the sign bits are equal
  end function;

  -- Unique coordinate with these low bits in [a-512, a+511].
  function flat_restore(a : std_logic_vector(15 downto 0); lo : std_logic_vector(9 downto 0)) return std_logic_vector is
    variable delta : signed(9 downto 0);
  begin
    delta := signed(unsigned(lo) - unsigned(a(9 downto 0)));
    return std_logic_vector(resize(resize(signed(a), 18) + resize(delta, 18), 32));
  end function;

  function ix_units(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0); flat : boolean := false) return positive is
  begin
    if flat and flat_tag(u0(31 downto 0), C_OP_PFLAT) then
      return 2 + f_b2n(u0(C_F_R) = '1');
    end if;
    if u0(31 downto 24) = C_OP_ITRI or (flat and flat_tag(u0(31 downto 0), C_OP_IFLAT)) then
      -- the raster unit (SGPU_CAPS3_RASTER) with the flag C_F_R
      if u0(C_F_R) = '1' then
        return 2;
      end if;
      return 1;
    end if;
    return unit_count(u0);
  end function ix_units;

  function f_pk_coord(v : std_logic_vector(31 downto 0)) return std_logic_vector is
  begin
    if unsigned(v(31 downto 17)) = 0 or unsigned(not v(31 downto 16)) = 0 then
      return v(17 downto 0);
    end if;
    return "10" & x"0000";
  end function f_pk_coord;

  function ix_xunits(u0 : std_logic_vector(C_UNIT_BITS-1 downto 0); pack : boolean := false;
                     flat : boolean := false) return positive is
    variable p : std_logic_vector(C_UNIT_BITS-1 downto 0) := u0;
  begin
    if pack and flat and flat_tag(u0(31 downto 0), C_OP_IFLAT) then
      return 2 + f_b2n(u0(C_F_R) = '1');
    end if;
    if u0(31 downto 24) = C_OP_ITRI then
      if pack then
        p(31 downto 24) := C_OP_PTRI;
      else
        p(31 downto 24) := C_OP_TRI;
      end if;
      return unit_count(p);
    end if;
    return ix_units(u0, flat);
  end function ix_xunits;

  function e_op(e : entry_t) return std_logic_vector is
  begin
    return e(31 downto 24);
  end function e_op;

  function e_y0(e : entry_t) return coord_t is
  begin
    return unsigned(e(12 downto 0));
  end function e_y0;

  function e_y1(e : entry_t) return coord_t is
  begin
    return unsigned(e(32+12 downto 32));
  end function e_y1;

  function e_order(e : entry_t) return order_t is
  begin
    return unsigned(e(63 downto 48));
  end function e_order;

  function e_x0(e : entry_t) return coord_t is
  begin
    return unsigned(e(64+12 downto 64));
  end function e_x0;

  function e_x1(e : entry_t) return coord_t is
  begin
    return unsigned(e(64+28 downto 64+16));
  end function e_x1;

  function e_color(e : entry_t) return std_logic_vector is
  begin
    return e(127 downto 96);
  end function e_color;

  function op_units(op : std_logic_vector(7 downto 0)) return positive is
  begin
    if op = C_OP_TRAP then
      return 2;
    end if;
    return 1;
  end function op_units;

  function e_tcolor(e : entry_t) return std_logic_vector is
  begin
    return e(95 downto 64);
  end function e_tcolor;

  function e_xl(e : entry_t) return signed is
  begin
    return signed(e(127 downto 96));
  end function e_xl;

  function e_dxl(e : entry_t) return signed is
  begin
    return signed(e(191 downto 160));
  end function e_dxl;

  function e_xr(e : entry_t) return signed is
  begin
    return signed(e(223 downto 192));
  end function e_xr;

  function e_dxr(e : entry_t) return signed is
  begin
    return signed(e(255 downto 224));
  end function e_dxr;

end package body sgpu_list_pkg;
