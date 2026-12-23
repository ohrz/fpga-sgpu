-------------------------------------------------------------------------------
-- Title      : Hardware triangle setup, streaming version
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_tri_setup_stream.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-18
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The same function and the same ports as sgpu_tri_setup (its header has
--   the list entries, the END rule and the arithmetic). The output is
--   bit-identical. sgpu_tri_setup has 3 stages with one entry in each stage
--   and needs 14 clocks for a TRI with Z and G. This unit has no stages of
--   an entry: the edges and the planes of the triangles are two streams.
--   Option G_SETUP_STREAM of sgpu_core. It has a use only with packed
--   triangles (G_PACK_TRI), else the list read gives one TRI in 14 clocks.
--
--     input -> F -> edge FIFO  -> ring of G_EDGE_DIV dividers  -> edge pipeline  -> X RAM -+
--                -> plane FIFO -> ring of G_PLANE_DIV dividers -> plane pipeline -> P RAM -+-> output FIFO
--                -> E RAM, L RAM ----------------------------------------------------------+
--
--   Slots: each entry takes one of 16 slots at the input, in turn. The slot
--   is the address of the RAMs (distributed RAM) for this entry. The output
--   takes the slots in turn, when the entry of the slot is complete. Thus
--   the output order is the input order. A dropped TRI also has a slot, the
--   output skips it.
--
--   No stage stops: F, the edge pipeline and the plane pipeline always
--   move. The input takes an entry only if a slot is free and at most 7 TRI
--   are in the unit. Thus the FIFOs (32 words) always have room for 3 edges
--   and 4 planes of each TRI, and the results always have room in the RAMs.
--   Only the heads of the two FIFOs wait for a free divider.
--
--   F: a TRI takes 6 clocks (the registers of step n hold for 6 clocks).
--   ft(n) = 1 in the clock in which the TRI is n clocks old.
--     ft(0) .. ft(4)  steps 1 to 5 as in sgpu_tri_setup (range, sort,
--                     determinant, lines, drop decision)
--     edges           one edge in each clock from ft(4): e0, then e1 (not for
--                     the lower part only), then e2 (not for the upper part
--                     only). Bit lengths, steps, FIFO.
--     planes          one plane in each clock from ft(1): Z, R, G, B (only
--                     the planes of the flags). Products, X and Y, N, M, bit
--                     length, steps, normalization, FIFO.
--   Divider steps: m is the number of quotient digits of this edge or plane,
--   for an edge rounded up to one of 8 values (C_EM), thus the alignment is
--   one 8:1 multiplexer for each bit. 8 to 12 steps are common. A plane has
--   the exact number: |A| and N are normalized before the FIFO
--   (sgpu_div_srt).
--   Edge pipeline: signed Q and R, dx, X(n0) as stage P of sgpu_tri_setup,
--   then x = X(n0) + off * dx of this edge (one multiplier).
--   Plane pipeline: p0 = v0 + (px (8 - x0) + py (8 - y0) + 8) >> 4, then the
--   bias of the polygon offset for the Z plane.
--
--   An entry that is not a TRI goes through F only. Its words take the last
--   registers of the edge pipeline (3 clocks) and of the plane pipeline (4
--   clocks) to the RAMs, in the clocks in which no result is there. Thus the
--   RAMs need no second input. Rate: one such entry in 5 clocks.
--
--   frame_i (and rst_i) clears all valid flags, counters and slots.
--
--   Rate for a TRI with Z and G and typical triangles: 7 clocks with 6 plane
--   dividers, 8 clocks with 5. At least 6 clocks for each TRI.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_list_pkg.all;

entity sgpu_tri_setup_stream is
  generic (
    G_UNITS     : positive := 3;      -- entry width in units of 128 bits, >= 3
    G_X_BITS    : positive := 13;     -- coordinate bits (G_WIDTH and G_HEIGHT < 2**G_X_BITS)
    G_WIDTH     : positive := 1280;   -- video width (pixels)
    G_HEIGHT    : positive := 720;    -- video height (lines)
    G_DEPTH     : positive := 256;    -- output FIFO entries, a power of 2, >= 2
    G_ZBUFFER   : boolean  := false;
    G_GOURAUD   : boolean  := false;
    G_WALK_MASK : boolean  := false;  -- the output has only the bits that sgpu_line_walker reads
    G_BLEND_FULL : boolean := false;
    G_ZFUNC      : boolean := false;
    G_COLOR_MASK : boolean := false;
    G_LOGIC_OP   : boolean := false;
    G_SCISSOR    : boolean := false;
    G_STENCIL    : boolean := false;
    G_TEXTURE    : boolean := false;
    G_POLY_OFFSET : boolean := false;
    G_STRIPS    : boolean  := false;  -- the x reject uses win_lo_i and win_hi_i (stable from frame_i)
    G_EDGE_DIV  : positive := 4;      -- edge dividers
    G_PLANE_DIV : positive := 6       -- plane dividers (x and y of one plane each)
    );
  port (
    clk_i     : in  std_logic;
    rst_i     : in  std_logic;
    win_lo_i  : in  unsigned(10 downto 0) := (others => '0');   -- G_STRIPS: pixels of the strip [win_lo_i, win_hi_i)
    win_hi_i  : in  unsigned(10 downto 0) := (others => '0');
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
end entity sgpu_tri_setup_stream;

architecture rtl of sgpu_tri_setup_stream is

  constant C_EW    : positive := G_UNITS * C_UNIT_BITS;
  constant C_XHI   : integer  := 16 * G_WIDTH + 8;   -- a vertex x > C_XHI is right of the screen
  constant C_H     : integer  := G_HEIGHT;
  constant C_Z     : boolean  := G_ZBUFFER;
  constant C_G     : boolean  := G_GOURAUD;
  constant C_PL    : boolean  := G_ZBUFFER or G_GOURAUD;
  -- the Z slot and the first G slot (clipped to the entry; not used without the option)
  constant C_SZ    : natural  := minimum(f_slot_z(true), G_UNITS - 1);
  constant C_SG    : natural  := minimum(f_slot_g(true, G_ZBUFFER), G_UNITS - 3);

  -- the planes of the options: 0 Z, 1 to 3 color
  constant C_K0    : natural  := 1 - boolean'pos(G_ZBUFFER);
  constant C_K1    : natural  := 3 * boolean'pos(G_GOURAUD);

  subtype ent_t is std_logic_vector(C_EW-1 downto 0);
    signal fifo_rd, fifo_valid : std_logic;
  signal fifo_entry, skid_q : ent_t;
  constant C_HK : natural := 64;                     -- head bits with a register output: units 0 (op, y0, order)
  signal head_k, spare_k : std_logic_vector(C_HK-1 downto 0);
  signal head_valid, spare_valid : std_logic := '0';
  signal skid_w, skid_r : std_logic := '0';          -- slot of sgpu_skid for the next push, slot of the head
  attribute max_fanout : integer;
  attribute max_fanout of skid_r : signal is 64;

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
  subtype u32_t is unsigned(31 downto 0);
  type v18_arr_t is array (0 to 2) of v18_t;
  type d19_arr_t is array (0 to 2) of d19_t;
  type u18_arr_t is array (0 to 2) of unsigned(17 downto 0);
  type u32_pipe_t is array (natural range <>) of u32_t;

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

  -- x * 2^sh + h, or -x * 2^sh + h with s = 1: one carry chain (the lowest bit makes the carry in)
  function num(x : signed(52 downto 0); z, s : std_logic; h : unsigned(35 downto 0)) return signed is
    variable u, v : signed(58 downto 0);
  begin
    if z = '1' then
      u := shift_left(resize(x, 59), 5);             -- Z: 2^4
    else
      u := shift_left(resize(x, 59), 21);            -- color: 2^20
    end if;
    for i in u'range loop
      u(i) := u(i) xor s;
    end loop;
    v := signed(resize(h & s, 59));
    u := u + v;
    return u(58 downto 1);
  end function num;

  -- the divider steps of an edge: the least value that is not less than the digits
  type steps_t is array (0 to 7) of natural;
  constant C_EM : steps_t := (8, 9, 10, 11, 12, 13, 15, 17);
  function step_sel(m : unsigned(5 downto 0); t : steps_t) return unsigned is
    variable r : unsigned(2 downto 0) := "111";
  begin
    for i in 6 downto 0 loop
      if m <= t(i) then
        r := to_unsigned(i, 3);
      end if;
    end loop;
    return r;
  end function step_sel;

  -- M / 4^m (the low bits of the result), and the low 2 m bits of M at the top with the fill bit below.
  -- Constant shifts and one 8:1 multiplexer (a shift with a variable count gives a full shifter).
  function al_rem(m : unsigned; s : unsigned(2 downto 0); t : steps_t; w : positive) return std_logic_vector is
    variable r : unsigned(w-1 downto 0) := (others => '0');
  begin
    for i in 0 to 7 loop
      if s = i then
        r := resize(shift_right(m, 2 * t(i)), w);
      end if;
    end loop;
    return std_logic_vector(r);
  end function al_rem;
  function al_low(m : unsigned; s : unsigned(2 downto 0); t : steps_t; f : std_logic) return std_logic_vector is
    variable r : unsigned(m'length-1 downto 0) := (others => '0');
  begin
    for i in 0 to 7 loop
      if s = i then
        r := shift_left(m, m'length - 2 * t(i));
        for b in 0 to m'length - 2 * t(i) - 1 loop
          r(b) := f;
        end loop;
      end if;
    end loop;
    return std_logic_vector(r);
  end function al_low;

  -- v * 2^(v'length - bn): the highest bit of v (bit length bn) goes to the top. The shift is by not bn = 63 - bn, thus
  -- there is no subtraction
  function norm(v : unsigned; bn : unsigned(5 downto 0)) return unsigned is
    variable r : unsigned(62 downto 0);
  begin
    r := shift_left(resize(v, 63), to_integer(not bn));
    return r(62 downto 63 - v'length);
  end function norm;

  constant C_SB   : positive := 4;                   -- slot bits
  constant C_NS   : positive := 2**C_SB;             -- slots
  constant C_TMAX : positive := 7;                   -- TRI in the unit (the next take starts below this)
  subtype slot_t is unsigned(C_SB-1 downto 0);
  type slot_pipe_t is array (natural range <>) of slot_t;
  subtype flags_t is std_logic_vector(0 to C_NS-1);

  type pos_t is array (0 to 2) of natural;
  constant C_WX : pos_t := (3, 6, 9);                -- word of x, word of dx (of the entry) in the X RAM
  constant C_WD : pos_t := (5, 7, 10);

  signal clr      : std_logic;                       -- frame_i or rst_i
  -- input
  signal i_take   : std_logic;
  signal i_end    : std_logic;
  signal end_seen : std_logic := '0';
  signal f_rdy    : std_logic := '1';                -- F takes an entry (registered)
  signal room     : std_logic := '1';                -- slots and TRI in the unit (registered)
  signal used     : natural range 0 to C_NS := 0;
  signal ntri     : natural range 0 to 15 := 0;
  signal wslot    : slot_t := (others => '0');

  -- F: the entry and the steps
  signal f_pass   : std_logic := '0';                -- an entry that is not a TRI waits for its RAM write
  signal f_e      : ent_t := (others => '0');
  signal x_lo, x_hi : signed(17 downto 0);
  signal f_hz     : std_logic := '0';
  signal f_hg     : std_logic := '0';
  signal f_slot   : slot_t := (others => '0');
  signal ft       : std_logic_vector(0 to 8) := (others => '0');
  signal f_xk     : natural range 0 to 2 := 0;       -- pass: the next word pair of the X RAM and slot of the P RAM
  signal f_pk     : natural range 0 to 3 := 0;
  signal f_xd     : std_logic := '0';                -- pass: all word pairs, all slots are out
  signal f_pd     : std_logic := '0';
  signal x_in     : std_logic;                       -- pass: a word pair goes into s9, a slot goes into t6
  signal p_in     : std_logic;
  signal pass_end : std_logic;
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

  -- edge stream: ea operands, eb bit lengths, ec steps (FIFO word)
  signal ea_v, eb_v, ec_v : std_logic := '0';
  type eop_t is record
    neg  : std_logic;
    dy   : unsigned(17 downto 0);
    k    : unsigned(3 downto 0);
    b    : u32_t;                                    -- xa * 4096 - 0x8000
    off  : unsigned(12 downto 0);
    two  : std_logic;                                -- edge 1 or 2
    sw   : std_logic;                                -- edge 2 of a TRAP with S
    last : std_logic;
    slot : slot_t;
  end record eop_t;
  constant C_EOP0 : eop_t := ('0', (others => '0'), (others => '0'), (others => '0'), (others => '0'), '0', '0', '0',
                              (others => '0'));
  signal ea, eb, ec : eop_t := C_EOP0;
  signal ea_adx, eb_adx, ec_adx : unsigned(17 downto 0) := (others => '0');
  signal eb_bn, eb_bd : unsigned(4 downto 0) := (others => '0');
  signal ec_s     : unsigned(2 downto 0) := (others => '0');
  signal e_push   : std_logic;
  -- FIFO of the ring operands and of the operands of the edge pipeline (the same order)
  constant C_EQ   : positive := 18 + 3 + 18;
  constant C_ES   : positive := 1 + 18 + 4 + 32 + 13 + 2 + 1 + C_SB;
  type eq_t is array (0 to 31) of std_logic_vector(C_EQ-1 downto 0);
  type es_t is array (0 to 31) of std_logic_vector(C_ES-1 downto 0);
  signal eq_mem   : eq_t;
  signal es_mem   : es_t;
  signal eq_wp, eq_rp, es_rp : unsigned(4 downto 0) := (others => '0');
  signal eq_cnt   : natural range 0 to 31 := 0;
  signal eh_ld, eh_v : std_logic := '0';
  signal eh_r     : std_logic_vector(17 downto 0) := (others => '0');
  signal eh_l     : std_logic_vector(33 downto 0) := (others => '0');
  signal eh_m     : unsigned(4 downto 0) := (others => '0');
  signal eh_d     : unsigned(17 downto 0) := (others => '0');
  signal eh_d3    : unsigned(19 downto 0) := (others => '0');
  signal eh_rdy   : std_logic;
  signal er_pop, er_v : std_logic;
  signal er_q     : std_logic_vector(33 downto 0);
  signal er_r     : std_logic_vector(17 downto 0);
  signal er_s     : std_logic_vector(C_ES-1 downto 0) := (others => '0');
  -- edge pipeline (s0 .. s9), as stage P of sgpu_tri_setup
  signal sv       : std_logic_vector(0 to 9) := (others => '0');
  type spos_t is array (0 to 9) of std_logic_vector(2 downto 0);   -- last, position (0 left, 1 right, 2 switch)
  signal sp       : spos_t := (others => (others => '0'));
  signal ss       : slot_pipe_t(0 to 9) := (others => (others => '0'));
  type off_pipe_t is array (0 to 6) of unsigned(12 downto 0);
  signal so       : off_pipe_t := (others => (others => '0'));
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
  signal s6_x, s7_x, s8_x, s9_x : u32_t := (others => '0');
  signal s6_dx, s7_dx, s8_dx, s9_dx : u32_t := (others => '0');
  signal s7_pl    : unsigned(28 downto 0) := (others => '0');   -- off * dx(15:0)
  signal s7_ph    : unsigned(28 downto 0) := (others => '0');   -- off * dx(31:16)
  signal s8_p     : u32_t := (others => '0');

  -- plane stream: pa differences, pb and pc products, px X and Y, pn N, pm M, pl bit length, po steps (FIFO word)
  signal pv       : std_logic_vector(1 to 8) := (others => '0');
  type ptag_t is record
    k    : unsigned(1 downto 0);                     -- 0 Z, 1 .. 3 R, G, B
    last : std_logic;
    slot : slot_t;
  end record ptag_t;
  type ptag_pipe_t is array (natural range <>) of ptag_t;
  constant C_PTAG0 : ptag_t := ((others => '0'), '0', (others => '0'));
  signal pt       : ptag_pipe_t(1 to 8) := (others => C_PTAG0);
  signal pw_v0    : u32_pipe_t(1 to 8) := (others => (others => '0'));
  signal pa_dv1   : signed(32 downto 0) := (others => '0');
  signal pa_dv2   : signed(32 downto 0) := (others => '0');
  signal pb_ax, pb_ay, pb_bx, pb_by : d19_t := (others => '0');
  signal pb_p1, pb_p2, pb_p3, pb_p4 : signed(51 downto 0) := (others => '0');
  signal pc_p1, pc_p2, pc_p3, pc_p4 : signed(51 downto 0) := (others => '0');
  signal px_x, px_y : signed(52 downto 0) := (others => '0');
  signal p_k      : unsigned(1 downto 0) := (others => '0');      -- the plane of this clock (ft(1) .. ft(4))
  signal pn_x, pn_y : signed(57 downto 0) := (others => '0');
  subtype m_t is unsigned(55 downto 0);
  signal pm_x, pm_y, pl_x, pl_y, po_x, po_y : m_t := (others => '0');
  signal pm_n, pl_n, po_n : std_logic_vector(1 downto 0) := "00";   -- N < 0 (y, x)
  signal pl_bn    : unsigned(5 downto 0) := (others => '0');
  signal c6_bd    : unsigned(5 downto 0) := (others => '0');      -- bitlen(|A|)
  signal po_m     : unsigned(4 downto 0) := (others => '0');      -- steps
  signal po_h     : std_logic := '0';                             -- the numerators need a shift by one to the right
  signal po_z     : std_logic := '0';                             -- |N| < |A|: the quotients are 0 (or -1)
  signal c9_ad    : unsigned(36 downto 0) := (others => '0');     -- |A| for the push of the planes, normalized
  signal c2_a, c2_b, c8_a, c8_b : d19_t := (others => '0');       -- 8 - x0, 8 - y0
  constant C_PQ   : positive := 56 + 56 + 2 + 5 + 1 + 1 + 37;
  constant C_PS   : positive := 32 + 19 + 19 + 2 + 1 + C_SB;
  type pq_mem_t is array (0 to 31) of std_logic_vector(C_PQ-1 downto 0);
  type ps_mem_t is array (0 to 31) of std_logic_vector(C_PS-1 downto 0);
  signal pq_mem   : pq_mem_t;
  signal ps_mem   : ps_mem_t;
  signal pq_wp, pq_rp, ps_rp : unsigned(4 downto 0) := (others => '0');
  signal pq_cnt   : natural range 0 to 31 := 0;
  signal ph_ld, ph_v : std_logic := '0';
  signal ph_w     : std_logic_vector(75 downto 0) := (others => '0');
  signal ph_l     : std_logic_vector(41 downto 0) := (others => '0');
  signal ph_q     : std_logic_vector(1 downto 0) := "00";
  signal ph_n     : std_logic_vector(1 downto 0) := "00";
  signal ph_m     : unsigned(4 downto 0) := (others => '0');
  signal ph_d     : unsigned(36 downto 0) := (others => '0');
  signal ph_rdy   : std_logic;
  signal pr_pop, pr_v : std_logic;
  signal pr_q     : std_logic_vector(71 downto 0);
  signal pr_s     : std_logic_vector(C_PS-1 downto 0) := (others => '0');
  -- plane pipeline (t0 = the output registers of the ring)
  signal tv       : std_logic_vector(1 to 6) := (others => '0');
  signal tt       : ptag_pipe_t(1 to 6) := (others => C_PTAG0);
  signal t_px, t_py : u32_pipe_t(1 to 6) := (others => (others => '0'));
  signal t_v0     : u32_pipe_t(1 to 3) := (others => (others => '0'));
  signal t1_ma, t1_mb, t2_ma, t2_mb, t3_t : unsigned(35 downto 0) := (others => '0');
  signal t4_p0, t5_p0, t6_p0 : u32_t := (others => '0');
  signal bias     : u32_t;                                        -- polygon offset for t5_p0 (Z plane)

  -- slots: flags and RAMs
  signal rdy_x, rdy_p : flags_t := (others => '0');               -- edges and planes complete
  signal drp, is_tri  : flags_t := (others => '0');
  type x_mem_t is array (0 to C_NS-1) of std_logic_vector(63 downto 0);
  type p_mem_t is array (0 to C_NS-1) of std_logic_vector(95 downto 0);
  type l_mem_t is array (0 to C_NS-1) of std_logic_vector(3*13+1 downto 0);
  signal l_mem    : l_mem_t;
  type xr_t is array (0 to 2) of std_logic_vector(63 downto 0);
  type pr_t is array (0 to 3) of std_logic_vector(95 downto 0);
  signal xo       : xr_t;                                         -- x, dx of left, right, switch
  signal po       : pr_t := (others => (others => '0'));          -- p0, px, py of Z, R, G, B
  -- output
  signal oslot    : slot_t := (others => '0');                    -- the next slot
  signal o_go     : std_logic := '0';                             -- the slot r_slot leaves (written, or dropped)
  signal o_wr     : std_logic := '0';
  signal r_slot   : slot_t := (others => '0');
  signal r_tri    : std_logic := '0';
  attribute max_fanout of r_slot : signal is 48;
  signal r_e      : ent_t;                                        -- the E RAM
  signal r_l      : std_logic_vector(3*13+1 downto 0);
  signal t_ent    : ent_t;
  signal q_d      : ent_t;
  signal q_full, q_afull : std_logic;

  attribute ram_style : string;
  attribute ram_style of eq_mem, es_mem, pq_mem, ps_mem, l_mem : signal is "distributed";

  -- counters
  signal tri_r    : unsigned(31 downto 0) := (others => '0');
  signal drop_r   : unsigned(31 downto 0) := (others => '0');
  signal tri_n    : std_logic := '0';
  signal y0err_r  : unsigned(15 downto 0) := (others => '0');
  signal y0err_n  : std_logic := '0';

begin

  assert G_UNITS >= 3 report "sgpu_tri_setup_stream: G_UNITS must be 3 or more" severity failure;
  assert G_WIDTH < 2**G_X_BITS and G_HEIGHT < 2**G_X_BITS and G_X_BITS <= C_COORD_BITS
    report "sgpu_tri_setup_stream: G_WIDTH, G_HEIGHT or G_X_BITS too large" severity failure;
  assert G_UNITS >= f_units(true, G_ZBUFFER, G_GOURAUD)
    report "sgpu_tri_setup_stream: G_UNITS is less than the slots of G_ZBUFFER and G_GOURAUD" severity failure;
  assert not G_WALK_MASK or G_UNITS = f_units(true, G_ZBUFFER, G_GOURAUD)
    report "sgpu_tri_setup_stream: G_WALK_MASK needs G_UNITS = f_units(true, G_ZBUFFER, G_GOURAUD)" severity failure;
  assert G_DEPTH >= 2 report "sgpu_tri_setup_stream: G_DEPTH must be 2 or more" severity failure;

  clr <= frame_i or rst_i;

  -----------------------------------------------------------------------------
  -- input and slots
  -----------------------------------------------------------------------------
  -- the input: an END entry is loaded (once) but not read
  i_end  <= '1' when i_entry_i(31 downto 24) = C_OP_END else '0';
  i_take <= i_valid_i and f_rdy and room and not end_seen and not frame_i;
  i_rd_o <= i_take and not i_end;

  -- an entry that is not a TRI: its words go through the last registers of the two pipelines, in the clocks in
  -- which no result is there
  x_in     <= f_pass and not f_xd and not sv(8);
  p_in     <= f_pass and not f_pd and not tv(5);
  pass_end <= '1' when f_pass = '1' and (f_xd = '1' or (x_in = '1' and f_xk = 2))
              and (f_pd = '1' or (p_in = '1' and f_pk = C_K1)) else '0';

  ctrl_p : process(clk_i)
    variable tri  : std_logic;
    variable hit  : std_logic;
    variable s    : natural range 0 to C_NS-1;
  begin
    if rising_edge(clk_i) then
      tri := '0';
      ft  <= '0' & ft(0 to 7);
      if i_take = '1' then
        tri    := '1' when i_entry_i(31 downto 24) = C_OP_TRI else '0';
        f_e    <= i_entry_i;
        f_hz   <= i_entry_i(C_F_Z) when C_Z else '0';
        f_hg   <= i_entry_i(C_F_G) when C_G else '0';
        f_slot <= wslot;
        f_pass <= not tri;
        ft(0)  <= tri;
        f_rdy  <= '0';
        f_xk   <= 0;
        f_xd   <= '0';
        f_pk   <= C_K0;
        f_pd   <= '0' when C_PL else '1';
        wslot  <= wslot + 1;
        is_tri(to_integer(wslot)) <= tri;
        if i_end = '1' then
          end_seen <= '1';
        end if;
      elsif pass_end = '1' then
        f_pass <= '0';
        f_rdy  <= '1';
      elsif ft(4) = '1' then
        f_rdy  <= '1';                               -- the next take is in the clock ft(5)
      end if;

      if x_in = '1' then
        if f_xk = 2 then
          f_xd <= '1';
        else
          f_xk <= f_xk + 1;
        end if;
      end if;
      if p_in = '1' then
        if f_pk = C_K1 then
          f_pd <= '1';
        else
          f_pk <= f_pk + 1;
        end if;
      end if;

      -- complete entries
      if not C_PL and f_pass = '1' then
        rdy_p(to_integer(f_slot)) <= '1';
      end if;
      if ft(5) = '1' then
        if c5_drop = '1' then
          drp(to_integer(f_slot))   <= '1';
          rdy_x(to_integer(f_slot)) <= '1';
        end if;
        if c5_drop = '1' or (f_hz = '0' and f_hg = '0') then
          rdy_p(to_integer(f_slot)) <= '1';
        end if;
      end if;
      if sv(9) = '1' and sp(9)(2) = '1' then
        rdy_x(to_integer(ss(9))) <= '1';
      end if;
      if tv(6) = '1' and tt(6).last = '1' then
        rdy_p(to_integer(tt(6).slot)) <= '1';
      end if;

      -- output: the next slot, if it is complete
      s    := to_integer(oslot);
      hit  := rdy_x(s) and rdy_p(s) and not q_afull;
      o_go <= hit;
      o_wr <= hit and not drp(s);
      r_slot <= oslot;
      r_tri  <= is_tri(s);
      if hit = '1' then
        rdy_x(s) <= '0';
        rdy_p(s) <= '0';
        drp(s)   <= '0';
        oslot    <= oslot + 1;
      end if;

      -- room: takes are 2 clocks or more apart, thus the registered flag sees the take before
      if i_take = '1' and o_go = '0' then
        used <= used + 1;
      elsif i_take = '0' and o_go = '1' then
        used <= used - 1;
      end if;
      if (i_take = '1' and tri = '1') and not (o_go = '1' and r_tri = '1') then
        ntri <= ntri + 1;
      elsif not (i_take = '1' and tri = '1') and o_go = '1' and r_tri = '1' then
        ntri <= ntri - 1;
      end if;
      room <= '1' when used < C_NS - 2 and ntri < C_TMAX else '0';

      -- counters (the take counts one clock later)
      tri_n  <= '0';
      if i_take = '1' and i_entry_i(31 downto 24) = C_OP_TRI then
        tri_n <= '1';
      end if;
      if tri_n = '1' then
        tri_r <= tri_r + 1;
      end if;
      if ft(5) = '1' and c5_drop = '1' then
        drop_r <= drop_r + 1;
      end if;
      y0err_n <= '0';
      if o_wr = '1' and r_tri = '1' and r_l(12 downto 0) /= r_e(C_COORD_BITS-1 downto 0) then
        y0err_n <= '1';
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

      if clr = '1' then
        ft       <= (others => '0');
        f_pass   <= '0';
        f_rdy    <= '1';
        end_seen <= '0';
        used     <= 0;
        ntri     <= 0;
        room     <= '1';
        wslot    <= (others => '0');
        oslot    <= (others => '0');
        rdy_x    <= (others => '0');
        rdy_p    <= (others => '0');
        drp      <= (others => '0');
        o_go     <= '0';
        o_wr     <= '0';
      end if;
    end if;
  end process ctrl_p;

  -----------------------------------------------------------------------------
  -- stage F: step n (registers c<n>_*) computes in the clock ft(n - 1) and
  -- holds its result for 6 clocks or more
  -----------------------------------------------------------------------------
  -- the limits of the x reject: a vertex x <= x_lo is left of the screen or the strip, x > x_hi is right of it
  win_g : if G_STRIPS generate
    win_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        x_lo <= signed(resize(win_lo_i & "0000", 18)) - 8;
        x_hi <= signed(resize(win_hi_i & "0000", 18)) + 8;
      end if;
    end process win_p;
  else generate
    x_lo <= to_signed(-8, 18);
    x_hi <= to_signed(C_XHI, 18);
  end generate win_g;

  f_p : process(clk_i)
    variable x, y       : v18_arr_t;
    variable inr        : boolean;
    variable it, im, ib : natural range 0 to 2;
    variable odd        : std_logic;
    variable ddx        : d19_t;
    variable nt, nm, nb : ln_t;
    variable merge, upper, lower : boolean;
    variable ad         : signed(38 downto 0);
  begin
    if rising_edge(clk_i) then
      if ft(0) = '1' then
        -- step 1: range, flags, x reject, differences, sort compares
        inr := true;
        for i in 0 to 2 loop
          inr  := inr and in_range(word(f_e, 1 + (2*i) / 3, 1 + (2*i) mod 3))
                      and in_range(word(f_e, 1 + (2*i+1) / 3, 1 + (2*i+1) mod 3));
          x(i) := signed(word(f_e, 1 + (2*i) / 3, 1 + (2*i) mod 3)(17 downto 0));
          y(i) := signed(word(f_e, 1 + (2*i+1) / 3, 1 + (2*i+1) mod 3)(17 downto 0));
          c1_xlo(i) <= '1' when x(i) <= x_lo else '0';
          c1_xhi(i) <= '1' when x(i) > x_hi else '0';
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

      if ft(1) = '1' then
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

      if ft(2) = '1' then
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

      if ft(3) = '1' then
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

      if ft(4) = '1' then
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
      end if;
      if ft(5) = '1' then
        c6_bd <= bitlen(c5_ad);
      end if;
      if ft(8) = '1' then
        c9_ad <= norm(c5_ad, c6_bd);
      end if;
    end if;
  end process f_p;

  -----------------------------------------------------------------------------
  -- edges: one edge in each clock from ft(4) to the edge FIFO
  -----------------------------------------------------------------------------
  e_push <= ec_v and not c5_drop;

  edge_p : process(clk_i)
    variable n, k : natural range 0 to 2;
    variable w    : std_logic_vector(C_EQ-1 downto 0);
    variable pos  : unsigned(1 downto 0);
  begin
    if rising_edge(clk_i) then
      -- operands of the edge: e0 top to bottom, e1 top to middle, e2 middle to bottom
      ea_v <= ft(4) or (ft(5) and not c4_lower) or (ft(6) and (c4_lower or c4_merge));
      n := 2 when ft(6) = '1' else 1 when ft(5) = '1' else 0;
      ea_adx  <= c4_adx(n);
      ea.neg  <= c4_neg(n);
      ea.dy   <= c3_dy(n);
      ea.k    <= c3_km when n = 2 else c3_kt;
      ea.b    <= c3_bm when n = 2 else c3_bt;
      ea.off  <= c4_offt;
      if n = 2 then
        ea.off <= c4_offm;
        if c4_merge = '1' then
          ea.off <= (others => '0');                 -- the edge after the switch: X at its first line
        end if;
      end if;
      ea.two  <= '0' when n = 0 else '1';
      ea.sw   <= c4_merge when n = 2 else '0';
      ea.last <= '1' when n = 2 or (n = 1 and c4_upper = '1') else '0';
      if n = 0 then
        ea.slot <= f_slot;
      end if;
      -- bit lengths
      eb_v    <= ea_v;
      eb      <= ea;
      eb_adx  <= ea_adx;
      eb_bn   <= resize(bitlen(ea_adx), 5);
      eb_bd   <= resize(bitlen(ea.dy), 5);
      -- steps: ceil((bn + 16 - bd + 1) / 2) (dx = 0: Q = 0 with any m)
      ec_v    <= eb_v;
      ec      <= eb;
      ec_adx  <= eb_adx;
      ec_s    <= step_sel(digits(resize(eb_bn, 6) + 16, resize(eb_bd, 6)), C_EM);

      -- FIFO: the ring operands, and the operands of the edge pipeline
      -- e0 is the right edge if the middle vertex is on the left
      if ec.sw = '1' then
        pos := "10";
      elsif ec.two = '0' then
        pos := '0' & c5_mleft;
      else
        pos := '0' & not c5_mleft;
      end if;
      if e_push = '1' then
        eq_mem(to_integer(eq_wp)) <= std_logic_vector(ec_adx) & std_logic_vector(ec_s) & std_logic_vector(ec.dy);
        es_mem(to_integer(eq_wp)) <= ec.neg & std_logic_vector(ec.dy) & std_logic_vector(ec.k) & std_logic_vector(ec.b)
                                     & std_logic_vector(ec.off) & std_logic_vector(pos) & ec.last
                                     & std_logic_vector(ec.slot);
        eq_wp <= eq_wp + 1;
      end if;
      -- head register: the alignment of |dx| * 2^16, and 3 dy
      if eh_ld = '1' then
        w     := eq_mem(to_integer(eq_rp));
        eh_r  <= al_rem(unsigned(w(38 downto 21)) & x"0000", unsigned(w(20 downto 18)), C_EM, 18);
        eh_l  <= al_low(unsigned(w(38 downto 21)) & x"0000", unsigned(w(20 downto 18)), C_EM, '0');
        eh_m  <= to_unsigned(C_EM(to_integer(unsigned(w(20 downto 18)))), 5);
        eh_d  <= unsigned(w(17 downto 0));
        eh_d3 <= resize(unsigned(w(17 downto 0)), 20) + shift_left(resize(unsigned(w(17 downto 0)), 20), 1);
        eh_v  <= '1';
        eq_rp <= eq_rp + 1;
      elsif eh_rdy = '1' then
        eh_v <= '0';
      end if;
      if e_push = '1' and eh_ld = '0' then
        eq_cnt <= eq_cnt + 1;
      elsif e_push = '0' and eh_ld = '1' then
        eq_cnt <= eq_cnt - 1;
      end if;
      if er_pop = '1' then
        er_s  <= es_mem(to_integer(es_rp));
        es_rp <= es_rp + 1;
      end if;
      if clr = '1' then
        ea_v   <= '0';
        eb_v   <= '0';
        ec_v   <= '0';
        eh_v   <= '0';
        eq_wp  <= (others => '0');
        eq_rp  <= (others => '0');
        es_rp  <= (others => '0');
        eq_cnt <= 0;
      end if;
    end if;
  end process edge_p;
  eh_ld <= '1' when eq_cnt /= 0 and (eh_v = '0' or eh_rdy = '1') else '0';

  edge_div : entity work.sgpu_div_ring
    generic map (G_N => G_EDGE_DIV, G_NUM => 1, G_DW => 18, G_LW => 34, G_QW => 34, G_SERIAL => true)
    port map (
      clk_i     => clk_i,
      clr_i     => clr,
      i_valid_i => eh_v,
      i_ready_o => eh_rdy,
      i_r_i     => eh_r,
      i_l_i     => eh_l,
      i_neg_i   => "0",
      i_d_i     => eh_d,
      i_d3_i    => eh_d3,
      i_m_i     => eh_m,
      o_pop_o   => er_pop,
      o_valid_o => er_v,
      o_q_o     => er_q,
      o_r_o     => er_r);

  -----------------------------------------------------------------------------
  -- edge pipeline: c and X(n0) of the edge, then X at y0
  -----------------------------------------------------------------------------
  s_p : process(clk_i)
    variable q : unsigned(35 downto 0);
    variable a : unsigned(44 downto 0);
  begin
    if rising_edge(clk_i) then
      sv <= er_v & sv(0 to 8);
      sp(0)      <= er_s(C_SB) & er_s(C_SB+2 downto C_SB+1);
      sp(1 to 9) <= sp(0 to 8);
      ss <= unsigned(er_s(C_SB-1 downto 0)) & ss(0 to 8);
      so <= unsigned(er_s(C_SB+15 downto C_SB+3)) & so(0 to 5);
      -- s0
      s0_qu  <= unsigned(er_q);
      s0_ru  <= unsigned(er_r);
      s0_rz  <= '1' when unsigned(er_r) = 0 else '0';
      s0_b   <= unsigned(er_s(C_SB+47 downto C_SB+16));
      s0_k   <= unsigned(er_s(C_SB+51 downto C_SB+48));
      s0_dy  <= unsigned(er_s(C_SB+69 downto C_SB+52));
      s0_neg <= er_s(C_SB+70);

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

      -- s6: X(n0) = xa * 4096 - 0x8000 + c
      s6_x  <= s5_bq + s5_inc;
      s6_dx <= s5_dx;
      -- s7, s8: off * dx (32-bit wrap), s9: X at y0. The product is in two parts of 16 bits: Vivado 2025.2
      -- maps the product of 13 x 32 bits to two DSPs with a cascade of off, and the upper DSP got off two
      -- clocks too early (so(4), wrong x at y0 for an edge with off /= 0).
      s7_pl <= so(6) * s6_dx(15 downto 0);
      s7_ph <= so(6) * s6_dx(31 downto 16);
      s7_x  <= s6_x;
      s7_dx <= s6_dx;
      s8_p  <= resize(s7_pl, 32) + shift_left(resize(s7_ph, 32), 16);
      s8_x  <= s7_x;
      s8_dx <= s7_dx;
      s9_x  <= s8_x + s8_p;
      s9_dx <= s8_dx;
      if x_in = '1' then                             -- a word pair of an entry that is not a TRI
        s9_x  <= unsigned(f_e(32*C_WX(f_xk)+31 downto 32*C_WX(f_xk)));
        s9_dx <= unsigned(f_e(32*C_WD(f_xk)+31 downto 32*C_WD(f_xk)));
        sv(9) <= '1';
        ss(9) <= f_slot;
        sp(9) <= '1' & std_logic_vector(to_unsigned(f_xk, 2));
        if f_xk /= 2 then
          sp(9)(2) <= '0';
        end if;
      end if;
      if clr = '1' then
        sv <= (others => '0');
      end if;
    end if;
  end process s_p;

  -----------------------------------------------------------------------------
  -- planes: one plane in each clock from ft(1) to the plane FIFO, then the
  -- divider ring and the plane pipeline
  -----------------------------------------------------------------------------
  plane_g : if C_PL generate
    signal p_push : std_logic;
  begin

    p_push <= pv(8);

    plane_p : process(clk_i)
      variable k          : natural range 0 to 3;
      variable v0, v1, v2 : signed(32 downto 0);
      variable sg, z      : std_logic;
      variable w          : std_logic_vector(C_PQ-1 downto 0);
      variable df         : unsigned(6 downto 0);
      variable a, b       : unsigned(38 downto 0);
      variable m          : std_logic_vector(55 downto 0);
      variable h, q       : std_logic;
    begin
      if rising_edge(clk_i) then
        -- 1: the differences of the plane k
        p_k <= to_unsigned(3, 2) when ft(3) = '1' else to_unsigned(2, 2) when ft(2) = '1' else
               to_unsigned(1, 2) when ft(1) = '1' else to_unsigned(0, 2);
        k := to_integer(p_k);
        pv <= ((ft(1) and f_hz) or ((ft(2) or ft(3) or ft(4)) and f_hg)) & pv(1 to 7);
        pt <= ptag_t'(to_unsigned(k, 2), ft(4) or (ft(1) and not f_hg), f_slot) & pt(1 to 7);
        v0 := (others => '0');
        v1 := (others => '0');
        v2 := (others => '0');
        pw_v0 <= u32_t'(others => '0') & pw_v0(1 to 7);
        if k = 0 then
          if C_Z then
            v0 := signed(resize(unsigned(word(f_e, C_SZ, 1)), 33));
            v1 := signed(resize(unsigned(word(f_e, C_SZ, 2)), 33));
            v2 := signed(resize(unsigned(word(f_e, C_SZ, 3)), 33));
            pw_v0(1) <= unsigned(word(f_e, C_SZ, 1));
          end if;
        elsif C_G then
          v0 := signed(resize(unsigned(word(f_e, C_SG + k - 1, 1)(7 downto 0)), 33));
          v1 := signed(resize(unsigned(word(f_e, C_SG + k - 1, 2)(7 downto 0)), 33));
          v2 := signed(resize(unsigned(word(f_e, C_SG + k - 1, 3)(7 downto 0)), 33));
          pw_v0(1) <= x"00" & unsigned(word(f_e, C_SG + k - 1, 1)(7 downto 0)) & x"8000";
        end if;
        pa_dv1 <= v1 - v0;
        pa_dv2 <= v2 - v0;
        pb_ax  <= c1_ax;
        pb_ay  <= c1_ay;
        pb_bx  <= c1_bx;
        pb_by  <= c1_by;
        -- 2, 3: the products
        pb_p1 <= pa_dv1 * pb_by;
        pb_p2 <= pa_dv2 * pb_ay;
        pb_p3 <= pa_dv2 * pb_ax;
        pb_p4 <= pa_dv1 * pb_bx;
        pc_p1 <= pb_p1;
        pc_p2 <= pb_p2;
        pc_p3 <= pb_p3;
        pc_p4 <= pb_p4;
        -- 4: X and Y, still without the sign of A
        px_x <= resize(pc_p1, 53) - resize(pc_p2, 53);
        px_y <= resize(pc_p3, 53) - resize(pc_p4, 53);
        -- 5: N = X * 2^sh + (|A| >> 1), X with the sign of A (c4_a: ft(4) to ft(9))
        sg   := c4_a(c4_a'high);
        z    := '1' when pt(4).k = 0 else '0';
        pn_x <= num(px_x, z, sg, c5_ad(36 downto 1));
        pn_y <= num(px_y, z, sg, c5_ad(36 downto 1));
        -- 6: M = N or not N; a dropped TRI leaves here
        pm_x  <= unsigned(pn_x(55 downto 0)) when pn_x(57) = '0' else unsigned(not pn_x(55 downto 0));
        pm_y  <= unsigned(pn_y(55 downto 0)) when pn_y(57) = '0' else unsigned(not pn_y(55 downto 0));
        pm_n  <= pn_y(57) & pn_x(57);
        pv(6) <= pv(5) and not c5_drop;
        -- 7: bit length
        pl_bn <= bitlen(pm_x or pm_y);
        pl_x  <= pm_x;
        pl_y  <= pm_y;
        pl_n  <= pm_n;
        -- 8: the highest bit of the larger M goes to the top, steps = floor((bn - bd) / 2) + 1
        df    := resize(pl_bn, 7) - resize(c6_bd, 7);
        po_z  <= df(6);
        po_h  <= not df(0);
        po_m  <= df(5 downto 1) + 1;
        if df(6) = '1' then
          po_m <= to_unsigned(1, 5);
        end if;
        po_x  <= norm(pl_x, pl_bn);
        po_y  <= norm(pl_y, pl_bn);
        po_n  <= pl_n;
        -- 8 - x0 and 8 - y0 for the push (ft(9) to ft(12))
        if ft(1) = '1' then
          c2_a <= 8 - resize(c1_x(0), 19);
          c2_b <= 8 - resize(c1_y(0), 19);
        end if;
        if ft(7) = '1' then
          c8_a <= c2_a;
          c8_b <= c2_b;
        end if;

        -- FIFO: the ring operands, and the operands of the plane pipeline
        if p_push = '1' then
          pq_mem(to_integer(pq_wp)) <= std_logic_vector(po_y) & std_logic_vector(po_x) & po_n & std_logic_vector(po_m)
                                       & po_z & po_h & std_logic_vector(c9_ad);
          ps_mem(to_integer(pq_wp)) <= std_logic_vector(pw_v0(8)) & std_logic_vector(c8_b) & std_logic_vector(c8_a)
                                       & std_logic_vector(pt(8).k) & pt(8).last & std_logic_vector(pt(8).slot);
          pq_wp <= pq_wp + 1;
        end if;
        -- head register: M / 4^m with the highest bit at bit 35 (or 34 with h = 1), thus less than half of the
        -- normalized |A|, or |A| less with the first quotient digit 1. The rest of M is 21 bits.
        if ph_ld = '1' then
          w := pq_mem(to_integer(pq_rp));
          h := w(37);
          for i in 0 to 1 loop
            m := w(46+56*i+55 downto 46+56*i);
            q := not h and m(55) and (m(54) or not w(35));
            a := (others => '1');
            b := (others => q);
            for k in 0 to 37 loop
              a(k+1) := '0';
              if k < 35 then
                a(k+1) := (m(k+20) and not h) or (m(k+21) and h);
              elsif k = 35 then
                a(k+1) := m(55) and not h;
              end if;
              if k < 37 then
                b(k+1) := not w(k) and q;
              end if;
            end loop;
            a := a + b;
            ph_w(38*i+37 downto 38*i) <= std_logic_vector(a(38 downto 1));
            ph_q(i) <= q;
            ph_l(21*i+20 downto 21*i) <= m(19 downto 0) & '0';
            if h = '1' then
              ph_l(21*i+20 downto 21*i) <= m(20 downto 0);
            end if;
          end loop;
          ph_n  <= w(45 downto 44);
          ph_m  <= unsigned(w(43 downto 39));
          ph_d  <= unsigned(w(36 downto 0));
          ph_v  <= '1';
          pq_rp <= pq_rp + 1;
          if w(38) = '1' then
            ph_w <= (others => '0');
            ph_l <= (others => '0');
            ph_q <= "00";
          end if;
        elsif ph_rdy = '1' then
          ph_v <= '0';
        end if;
        if p_push = '1' and ph_ld = '0' then
          pq_cnt <= pq_cnt + 1;
        elsif p_push = '0' and ph_ld = '1' then
          pq_cnt <= pq_cnt - 1;
        end if;
        if pr_pop = '1' then
          pr_s  <= ps_mem(to_integer(ps_rp));
          ps_rp <= ps_rp + 1;
        end if;
        if clr = '1' then
          pv     <= (others => '0');
          ph_v   <= '0';
          pq_wp  <= (others => '0');
          pq_rp  <= (others => '0');
          ps_rp  <= (others => '0');
          pq_cnt <= 0;
        end if;
      end if;
    end process plane_p;
    ph_ld <= '1' when pq_cnt /= 0 and (ph_v = '0' or ph_rdy = '1') else '0';

    plane_div : entity work.sgpu_div_srt
      generic map (G_N => G_PLANE_DIV, G_NUM => 2, G_DW => 37, G_NW => 21, G_QW => 36)
      port map (
        clk_i     => clk_i,
        clr_i     => clr,
        i_valid_i => ph_v,
        i_ready_o => ph_rdy,
        i_w_i     => ph_w,
        i_l_i     => ph_l,
        i_q_i     => ph_q,
        i_neg_i   => ph_n,
        i_d_i     => ph_d,
        i_m_i     => ph_m,
        o_pop_o   => pr_pop,
        o_valid_o => pr_v,
        o_q_o     => pr_q);

    t_p : process(clk_i)
      variable pa, pb : signed(54 downto 0);
      variable u      : natural range 0 to G_UNITS-1;
    begin
      if rising_edge(clk_i) then
        tv    <= pr_v & tv(1 to 5);
        tt    <= ptag_t'(unsigned(pr_s(C_SB+2 downto C_SB+1)), pr_s(C_SB), unsigned(pr_s(C_SB-1 downto 0)))
                 & tt(1 to 5);
        t_px  <= unsigned(pr_q(31 downto 0)) & t_px(1 to 5);
        t_py  <= unsigned(pr_q(67 downto 36)) & t_py(1 to 5);
        t_v0  <= unsigned(pr_s(C_PS-1 downto C_PS-32)) & t_v0(1 to 2);
        -- 1, 2: the products (modulo 2^36), 3: the sum, 4: p0, 5: wait for the bias, 6: p0 with the bias
        pa    := signed(pr_q(35 downto 0)) * signed(pr_s(C_SB+21 downto C_SB+3));
        pb    := signed(pr_q(71 downto 36)) * signed(pr_s(C_SB+40 downto C_SB+22));
        t1_ma <= unsigned(pa(35 downto 0));
        t1_mb <= unsigned(pb(35 downto 0));
        t2_ma <= t1_ma;
        t2_mb <= t1_mb;
        t3_t  <= t2_ma + t2_mb + 8;
        t4_p0 <= t_v0(3) + t3_t(35 downto 4);
        t5_p0 <= t4_p0;
        t6_p0 <= t5_p0;
        if G_POLY_OFFSET and C_Z and tt(5).k = 0 then
          t6_p0 <= t5_p0 + bias;
        end if;
        if p_in = '1' then                           -- a slot of an entry that is not a TRI
          u       := C_SZ when f_pk = 0 else C_SG + f_pk - 1;
          t6_p0   <= unsigned(word(f_e, u, 1));
          t_px(6) <= unsigned(word(f_e, u, 2));
          t_py(6) <= unsigned(word(f_e, u, 3));
          tv(6)   <= '1';
          tt(6)   <= (to_unsigned(f_pk, 2), '0', f_slot);
          if f_pk = C_K1 then
            tt(6).last <= '1';
          end if;
        end if;
        if clr = '1' then
          tv <= (others => '0');
        end if;
      end if;
    end process t_p;

    -- polygon offset: the bias for the Z plane (sgpu_tri_pofs of libsgpu), b = max(|px|, |py|) saturated to 2^24 - 1
    -- times the factor >> 4, plus the units * 65536, clamped to [-zmin, 2^32 - 1 - zmax]
    po_g : if G_POLY_OFFSET and C_Z generate
      signal z01n, z01x, z2, z3n, z3x, z9n, z9x : u32_t := (others => '0');
      signal fo, fo9  : std_logic_vector(23 downto 0) := (others => '0');
      type of_mem_t is array (0 to 31) of std_logic_vector(87 downto 0);
      signal of_mem   : of_mem_t;
      attribute ram_style of of_mem : signal is "distributed";
      signal of_wp, of_rp : unsigned(4 downto 0) := (others => '0');
      signal b1_x, b1_y, b2_m : unsigned(23 downto 0) := (others => '0');
      signal b1_w, b2_w : std_logic_vector(87 downto 0) := (others => '0');
      signal b3_p     : signed(33 downto 0) := (others => '0');
      signal b3_u     : signed(15 downto 0) := (others => '0');
      signal b3_zn, b3_zx, b4_zn, b4_zx : u32_t := (others => '0');
      signal b4_b     : signed(34 downto 0) := (others => '0');
      signal b5_b     : u32_t := (others => '0');
    begin
      bias <= b5_b;

      po_p : process(clk_i)
        constant C_MSAT : signed(32 downto 0) := to_signed(2**24 - 1, 33);
        variable a, b   : signed(32 downto 0);
        variable z0, z1 : u32_t;
        variable s1, s2 : signed(35 downto 0);
      begin
        if rising_edge(clk_i) then
          -- F: min and max of the vertex depths and the field, to the push of the Z plane (ft(9))
          if ft(1) = '1' then
            z0 := unsigned(word(f_e, C_SZ, 1));
            z1 := unsigned(word(f_e, C_SZ, 2));
            if z0 < z1 then
              z01n <= z0;
              z01x <= z1;
            else
              z01n <= z1;
              z01x <= z0;
            end if;
            z2 <= unsigned(word(f_e, C_SZ, 3));
          end if;
          if ft(2) = '1' then
            z3n <= z2 when z2 < z01n else z01n;
            z3x <= z2 when z2 > z01x else z01x;
          end if;
          if ft(5) = '1' then
            fo <= word(f_e, C_SZ, 0)(23 downto 0);
          end if;
          if ft(8) = '1' then
            z9n <= z3n;
            z9x <= z3x;
            fo9 <= fo;
          end if;
          if p_push = '1' and pt(8).k = 0 then
            of_mem(to_integer(of_wp)) <= fo9 & std_logic_vector(z9x) & std_logic_vector(z9n);
            of_wp <= of_wp + 1;
          end if;
          -- 1
          a := abs(resize(signed(pr_q(31 downto 0)), 33));
          b := abs(resize(signed(pr_q(67 downto 36)), 33));
          if a > C_MSAT then a := C_MSAT; end if;
          if b > C_MSAT then b := C_MSAT; end if;
          b1_x <= unsigned(a(23 downto 0));
          b1_y <= unsigned(b(23 downto 0));
          b1_w <= of_mem(to_integer(of_rp));
          if pr_v = '1' and unsigned(pr_s(C_SB+2 downto C_SB+1)) = 0 then
            of_rp <= of_rp + 1;
          end if;
          -- 2
          b2_m <= b1_x when b1_x > b1_y else b1_y;
          b2_w <= b1_w;
          -- 3
          b3_p  <= resize(signed(b2_w(71 downto 64)) * signed('0' & b2_m), 34);
          b3_u  <= signed(b2_w(87 downto 72));
          b3_zx <= unsigned(b2_w(63 downto 32));
          b3_zn <= unsigned(b2_w(31 downto 0));
          -- 4
          b4_b  <= resize(shift_right(b3_p, 4), 35) + shift_left(resize(b3_u, 35), 16);
          b4_zx <= b3_zx;
          b4_zn <= b3_zn;
          -- 5
          s1 := resize(b4_b, 36) + signed(resize(b4_zn, 36));
          s2 := resize(b4_b, 36) + signed(resize(b4_zx, 36));
          if s1 < 0 then
            b5_b <= 0 - b4_zn;
          elsif s2(35 downto 32) /= "0000" then      -- s2 >= 2^32 (s1 >= 0, thus s2 >= 0)
            b5_b <= not b4_zx;
          else
            b5_b <= unsigned(b4_b(31 downto 0));
          end if;
          if clr = '1' then
            of_wp <= (others => '0');
            of_rp <= (others => '0');
          end if;
        end if;
      end process po_p;
    end generate po_g;

    -- P RAM: p0, px, py of each plane slot (a TRI), or the words 1 to 3 of the slot
    ram_g : for k in 0 to 3 generate
      ram_on_g : if (k = 0 and C_Z) or (k > 0 and C_G) generate
        signal mem : p_mem_t;
        attribute ram_style of mem : signal is "distributed";
      begin
        mem_p : process(clk_i)
        begin
          if rising_edge(clk_i) then
            if tv(6) = '1' and tt(6).k = k then
              mem(to_integer(tt(6).slot)) <= std_logic_vector(t_py(6)) & std_logic_vector(t_px(6))
                                             & std_logic_vector(t6_p0);
            end if;
          end if;
        end process mem_p;
        po(k) <= mem(to_integer(r_slot));
      end generate ram_on_g;
    end generate ram_g;
  end generate plane_g;

  -----------------------------------------------------------------------------
  -- X RAM: x and dx of the left edge, the right edge and the switch edge (a
  -- TRI), or the words of the entry at these positions
  -----------------------------------------------------------------------------
  x_g : for p in 0 to 2 generate
    signal mem : x_mem_t;
    attribute ram_style of mem : signal is "distributed";
  begin
    mem_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if sv(9) = '1' and unsigned(sp(9)(1 downto 0)) = p then
          mem(to_integer(ss(9))) <= std_logic_vector(s9_dx) & std_logic_vector(s9_x);
        end if;
      end if;
    end process mem_p;
    xo(p) <= mem(to_integer(r_slot));
  end generate x_g;

  -----------------------------------------------------------------------------
  -- E RAM: the bits of the entry that are in no other RAM (and word 3 of unit
  -- 0 of a TRI: the raster field). L RAM: the lines of the TRAP.
  -----------------------------------------------------------------------------
  e_ram_b : block
    type e_mem_t is array (0 to C_NS-1) of ent_t;
    signal mem : e_mem_t;
    attribute ram_style of mem : signal is "distributed";
  begin
    mem_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if ft(0) = '1' or f_pass = '1' then
          mem(to_integer(f_slot)) <= f_e;
        end if;
        if ft(5) = '1' then
          l_mem(to_integer(f_slot)) <= c5_mleft & c4_merge & std_logic_vector(c4_ym) & std_logic_vector(c5_y1)
                                       & std_logic_vector(c5_y0);
        end if;
      end if;
    end process mem_p;
    r_e <= mem(to_integer(r_slot));
    r_l <= l_mem(to_integer(r_slot));
  end block e_ram_b;

  -----------------------------------------------------------------------------
  -- the entry of the slot r_slot: the TRAP of a TRI (unit 2 only with S, the Z
  -- and G slots only with the flags Z and G; with G_WALK_MASK the walker
  -- ignores the slots without their flag, thus they need no mask), or the
  -- entry itself
  -----------------------------------------------------------------------------
  res_p : process(all)
    variable t, u  : ent_t;
    variable hz, hg, merge, mleft : std_logic;
    variable b     : natural;
    variable sc    : std_logic;                      -- scissor field of the TRI (enable)
  begin
    hz    := r_e(C_F_Z) when C_Z else '0';
    hg    := r_e(C_F_G) when C_G else '0';
    merge := r_l(39);
    mleft := r_l(40);
    sc    := r_e(96+22);
    -- an entry that is not a TRI: the words of the X RAM and of the P RAM
    u := r_e;
    u(127 downto 96)  := xo(0)(31 downto 0);
    u(191 downto 160) := xo(0)(63 downto 32);
    u(223 downto 192) := xo(1)(31 downto 0);
    u(255 downto 224) := xo(1)(63 downto 32);
    u(319 downto 288) := xo(2)(31 downto 0);
    u(351 downto 320) := xo(2)(63 downto 32);
    -- TRI
    t := (others => '0');
    t(31 downto 0)    := C_OP_TRAP & "0000" & (hz and r_e(C_F_ZW)) & hg & hz & (merge or sc) & "000" & r_l(12 downto 0);
    if G_ZFUNC and hz = '1' then
      t(23 downto 21) := r_e(23 downto 21);
    end if;
    t(63 downto 32)   := r_e(63 downto 48) & "000" & r_l(25 downto 13);
    t(95 downto 64)   := r_e(95 downto 64);
    t(127 downto 96)  := xo(0)(31 downto 0);
    t(159 downto 128) := C_OP_CONT & x"000000";
    -- raster fields (SGPU_CAPS3_RASTER), see sgpu_tri_setup
    t(15 downto 13)   := r_e(96+25 downto 96+23);
    t(45)             := r_e(96+26);
    t(128+23 downto 128+13) := r_e(128+23 downto 128+13);
    t(128+11 downto 128)    := r_e(128+11 downto 128);
    t(191 downto 160) := xo(0)(63 downto 32);
    t(223 downto 192) := xo(1)(31 downto 0);
    t(255 downto 224) := xo(1)(63 downto 32);
    if merge = '1' or G_WALK_MASK then
      t(287 downto 256) := C_OP_CONT & "0000000" & (not mleft) & "000" & r_l(38 downto 26);
      t(319 downto 288) := xo(2)(31 downto 0);
      t(351 downto 320) := xo(2)(63 downto 32);
    end if;
    if sc = '1' then
      if merge = '0' then
        -- the switch unit of the scissor: no switch (ym 0x1FFF, side 0)
        t(351 downto 256) := (others => '0');
        t(287 downto 256) := C_OP_CONT & "000" & x"0" & "0" & "000" & "1111111111111";
      end if;
      t(352+22 downto 352) := r_e(96+22 downto 96);
    end if;
    -- planes
    for k in 0 to 3 loop
      if (k = 0 and C_Z) or (k > 0 and C_G) then
        b := C_SZ * C_UNIT_BITS;
        if k > 0 then
          b := (C_SG + k - 1) * C_UNIT_BITS;
        end if;
        u(b+127 downto b+32) := po(k);
        if G_WALK_MASK or (k = 0 and hz = '1') or (k > 0 and hg = '1') then
          t(b+31 downto b)     := C_OP_CONT & x"000000";
          t(b+127 downto b+32) := po(k);
        end if;
      end if;
    end loop;
    t_ent <= t;
    if r_tri = '1' then
      q_d <= t and C_OMASK;
    else
      q_d <= u and C_OMASK;
    end if;
  end process res_p;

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
      wr_i    => o_wr,
      d_i     => q_d,
      full_o  => q_full,
      afull_o => q_afull,
      rd_i    => fifo_rd,
      valid_o => fifo_valid,
      q_o     => fifo_entry);

  fifo_rd   <= not spare_valid;
  o_valid_o <= head_valid;

  -- the data is in a RAM of two slots (sgpu_skid); the opcode, y0 and order of the head (the merge
  -- decision of the walker) are registers
  skid : entity work.sgpu_skid
    generic map (G_WIDTH => C_EW, G_RAM => true)
    port map (
      clk_i  => clk_i,
      push_i => fifo_valid and fifo_rd,
      d_i    => fifo_entry,
      wsel_i => skid_w,
      rsel_i => skid_r,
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
        skid_w  <= not skid_w;
      end if;
      if o_rd_i = '1' and spare_valid = '1' then
        head_k <= spare_k;
        skid_r <= not skid_r;
        spare_valid <= '0';
      elsif fifo_valid = '1' and fifo_rd = '1' then
        if head_valid = '0' or o_rd_i = '1' then
          head_k <= fifo_entry(C_HK-1 downto 0);
          skid_r <= skid_w;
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

  busy_o  <= '1' when used /= 0 else '0';
  tri_o   <= tri_r;
  drop_o  <= drop_r;
  y0err_o <= y0err_r;

end architecture rtl;
