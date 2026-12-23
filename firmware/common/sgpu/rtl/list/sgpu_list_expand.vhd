-------------------------------------------------------------------------------
-- Title      : Expander of indexed entries with a vertex cache (list sort)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_list_expand.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The option G_HW_INDEX of sgpu_core (doc/ARCHITECTURE.md section 7.9),
--   part of sgpu_list_sort. The last pass of the sort sends all beats of the
--   kept entries (x_*) through this unit. It expands each ITRI into its TRI
--   entry with the vertices of the records in the vertex buffers (banks),
--   and it gives all other entries without a change (also the reserved op
--   IPOLY, retired with the polygon setup). Output:
--   the beats of the destination (o_wr_o) and the start of each entry with
--   its destination offset and units (o_e_o).
--   The result is bit-identical to sgpu_ix_expand (sw/libsgpu/sgpu_tri.c).
--   G_PACK_TRI: the ITRI becomes a packed triangle (C_OP_PTRI, 2 to 4 units,
--   sw/libsgpu/sgpu_list.h) and not a TRI (3 to 7 units). The V FIFO output
--   gets the 18-bit coordinates (f_pk_coord) when the assembler takes a
--   vertex.
--
--   Flow (all in order):
--     index queue  each beat with indices gives one item (bank, up to 3
--                  indices) when it goes into the beat FIFO X
--     skid buffer  2 items after the index queue (the queue read does not
--                  depend on the tag stage: timing)
--     register P   the next index with its slot, tag, check and the tag RAM
--                  word at its slot (a miss of P in the same clock goes
--                  directly into it); the slot compares with the token
--                  queue are made here (m_vec)
--     tag stage    one index in each clock: an invalid reference gives a
--                  token "invalid" (IDX_ERR); else the line (4 records) of
--                  the index in the direct-mapped cache of G_VC_LINES lines:
--                  slot (line + bank * G_VC_LINES / 8) mod G_VC_LINES. A
--                  miss writes the tag and requests a line fill (IDX_MISS).
--                  A miss waits while a token in the token queue has the
--                  same slot (the line is still in use) or while
--                  G_FILLS fills are open.
--     token queue G_LQ tokens (slot, record, miss)
--     data stage   reads the record of the head token from the data RAM. A
--                  miss token waits for its fill: the fills complete in
--                  sequence (one AXI ID), thus a credit counter (+1 at the
--                  last beat of a fill, -1 for a miss token) is sufficient,
--                  and a hit token never waits (the fill of its line is the
--                  fill of an earlier miss token).
--     assembler    takes one entry from X at a time, the vertex values from
--                  the V FIFO, and makes the beats of the expanded entry
--                  (one clock without an output beat at the start of each
--                  indexed entry; a_vreq: the vertices of the next beat).
--                  The raster unit of an ITRI (SGPU_F_R) gives word 1 of
--                  unit 0, bits 23:0 of the first TRAP continuation word
--                  and, word 2 bits 23:0, the polygon offset field of the
--                  Z unit (G_POLY_OFFSET of sgpu_core).
--   Line fill: one INCR burst at VB_BASE + line * 64 (16-byte records, 8
--   beats) or + line * 32 (8-byte records, 4 beats); VB_BASE is 64-byte
--   aligned, thus a fill does not cross a 4 KiB boundary. The fill
--   requests go to the read engine of the sort (f_*), the beats come back
--   through fb_*.
--   start_i (one clock at the start of a sort): takes the bank registers,
--   clears the counters and, in G_VC_LINES clocks, the tags (clr_busy_o).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;
use work.sgpu_list_pkg.all;

entity sgpu_list_expand is
  generic (
    G_ADDR_W   : positive := 32;
    G_FIFO     : positive := 64;      -- beats of the X FIFO and items of the index queue
    G_DF       : positive := 64;      -- beats of the data FIFO of the sort (df_level_i)
    G_VC_LINES : positive := 512;     -- cache lines (4 records each), a power of 2, 8 .. 4096
    G_LQ       : positive := 16;      -- tokens, 1 .. 32
    G_FILLS    : positive := 8;       -- open line fills, 1 .. 8
    G_VQ       : positive := 16;      -- vertex values of the V FIFO, >= 4
    G_PACK_TRI : boolean  := false;   -- an ITRI becomes a PTRI (else a TRI)
    G_PACK_FLAT : boolean := false    -- an IFLAT becomes a PFLAT (with G_PACK_TRI)
    );
  port (
    clk_i       : in  std_logic;
    rst_i       : in  std_logic;
    start_i     : in  std_logic;
    clr_busy_o  : out std_logic;
    idle_o      : out std_logic;
    -- bank registers: base k in bits 32 k + 31 .. 32 k (31:6 address, 0: 8-byte records),
    -- records k in bits 16 k + 15 .. 16 k
    vb_base_i   : in  std_logic_vector(8*32-1 downto 0);
    vb_limit_i  : in  std_logic_vector(8*16-1 downto 0);
    -- beats of the kept entries (first: unit 0 beat 0 with its offset and expanded units)
    x_wr_i      : in  std_logic;
    x_d_i       : in  std_logic_vector(63 downto 0);
    x_first_i   : in  std_logic;
    x_off_i     : in  unsigned(23 downto 0);
    x_nx_i      : in  unsigned(2 downto 0);
    x_level_o   : out natural range 0 to G_FIFO;
    -- output beats and entry starts (registers)
    o_wr_o      : out std_logic;
    o_d_o       : out std_logic_vector(63 downto 0);
    o_e_o       : out std_logic;
    o_off_o     : out unsigned(23 downto 0);
    o_n_o       : out unsigned(2 downto 0);
    df_level_i  : in  natural range 0 to G_DF;
    -- line fills
    f_req_o     : out std_logic;
    f_addr_o    : out unsigned(G_ADDR_W-1 downto 0);
    f_len_o     : out unsigned(7 downto 0);
    f_ack_i     : in  std_logic;
    fb_wr_i     : in  std_logic;
    fb_d_i      : in  std_logic_vector(63 downto 0);
    fb_last_i   : in  std_logic;
    -- counters of the last sort
    in_o        : out unsigned(31 downto 0);
    miss_o      : out unsigned(31 downto 0);
    err_o       : out unsigned(31 downto 0);
    wait_o      : out unsigned(31 downto 0);
    flat_err_o  : out std_logic := '0'
    );
end entity sgpu_list_expand;

architecture rtl of sgpu_list_expand is

  constant C_LB : natural := f_clog2(G_VC_LINES);     -- slot bits
  constant C_RB : natural := C_LB + 2;                -- record address bits of the data RAM
  constant C_TB : natural := 14 - C_LB;               -- line bits in the tag

  function to_sl(b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function to_sl;

  function u128(d : std_logic_vector(63 downto 0)) return std_logic_vector is
    variable u : std_logic_vector(C_UNIT_BITS-1 downto 0) := (others => '0');
  begin
    u(63 downto 0) := d;
    return u;
  end function u128;

  constant C_CONT : std_logic_vector(31 downto 0) := x"FF000000";
  constant C_INV  : std_logic_vector(31 downto 0) := x"80000000";

  -- bank registers of the sort
  type base_t is array (0 to 7) of unsigned(G_ADDR_W-1 downto 6);
  type lim_t is array (0 to 7) of unsigned(15 downto 0);
  signal vb_base  : base_t := (others => (others => '0'));
  signal vb_r8    : std_logic_vector(7 downto 0) := (others => '0');
  signal vb_lim   : lim_t := (others => (others => '0'));
  signal clr_c    : natural range 0 to G_VC_LINES := 0;

  -- X FIFO: 63:0 beat, 64 first, 88:65 offset, 91:89 expanded units
  signal xf_d, xf_q : std_logic_vector(93 downto 0);   -- flat, triangle, units, offset, first, beat
  signal xf_rd, xf_valid : std_logic;
  signal xf_level : natural range 0 to G_FIFO;

  -- index queue: 47:0 indices 0 .. 2, 49:48 count, 50 zc, 53:51 bank
  signal g_kind   : natural range 0 to 1 := 0;          -- 0 none, 1 ITRI
  signal g_b      : natural range 0 to 7 := 0;          -- beat of the entry
  signal g_bank   : std_logic_vector(2 downto 0) := (others => '0');
  signal g_zc     : std_logic := '0';
  signal iq_wr    : std_logic;
  signal iq_d, iq_q : std_logic_vector(53 downto 0);
  signal iq_rd, iq_valid : std_logic;
  -- skid buffer of 2 index items after the index queue: the queue read does not depend on the tag stage
  signal sb_head, sb_spare : std_logic_vector(53 downto 0) := (others => '0');
  signal sb_cnt   : natural range 0 to 2 := 0;
  signal sb_pop   : std_logic;
  signal iq_level : natural range 0 to G_FIFO;

  -- tag stage
  type tag_ram_t is array (0 to G_VC_LINES-1) of std_logic_vector(C_TB+3 downto 0);   -- valid, bank, line high
  signal tag_ram  : tag_ram_t := (others => (others => '0'));
  signal tk       : natural range 0 to 2 := 0;
  -- the next index (from the head of the index queue) and the index of the tag stage (register P)
  signal n_idx    : unsigned(15 downto 0);
  signal n_bank   : natural range 0 to 7;
  signal n_slot   : unsigned(C_LB-1 downto 0);
  signal n_tag    : std_logic_vector(C_TB+3 downto 0);
  signal n_ok     : std_logic;
  signal p_ld     : std_logic;                         -- P takes the next index
  signal p_v      : std_logic := '0';
  signal t_idx    : unsigned(15 downto 0) := (others => '0');
  signal t_bank   : natural range 0 to 7 := 0;
  signal t_slot   : unsigned(C_LB-1 downto 0) := (others => '0');
  signal t_tag    : std_logic_vector(C_TB+3 downto 0) := (others => '0');
  signal t_tagq   : std_logic_vector(C_TB+3 downto 0) := (others => '0');   -- the tag RAM at t_slot
  signal t_ok     : std_logic := '0';                  -- valid reference
  signal t_hit    : std_logic;
  signal t_conf   : std_logic;                         -- a token has the slot
  signal t_go     : std_logic;                         -- the index is done in this clock
  signal t_miss   : std_logic;                         -- ... as a miss

  -- token queue
  type lq_slot_t is array (0 to G_LQ-1) of unsigned(C_LB-1 downto 0);
  type lq_sub_t is array (0 to G_LQ-1) of unsigned(1 downto 0);
  signal lq_v, lq_inv, lq_miss : std_logic_vector(G_LQ-1 downto 0) := (others => '0');
  signal lq_slot  : lq_slot_t := (others => (others => '0'));
  signal lq_sub   : lq_sub_t := (others => (others => '0'));
  signal lq_wp, lq_rp : natural range 0 to G_LQ-1 := 0;
  signal lq_cnt   : natural range 0 to G_LQ := 0;
  signal m_vec    : std_logic_vector(G_LQ-1 downto 0) := (others => '0');   -- token i has the slot of P

  -- fills: requests and open fills in sequence
  type f_slot_t is array (0 to G_FILLS-1) of unsigned(C_LB-1 downto 0);
  type f_line_t is array (0 to G_FILLS-1) of unsigned(13 downto 0);
  type f_bank_t is array (0 to G_FILLS-1) of natural range 0 to 7;
  signal f_slot   : f_slot_t := (others => (others => '0'));
  signal f_line   : f_line_t := (others => (others => '0'));
  signal f_bank   : f_bank_t := (others => 0);
  signal f_wp, f_ip, f_cp : natural range 0 to G_FILLS-1 := 0;
  signal f_cnt    : natural range 0 to G_FILLS := 0;      -- requested, not complete
  signal f_pend   : natural range 0 to G_FILLS := 0;      -- requested, not issued
  signal fbc      : unsigned(2 downto 0) := (others => '0');
  -- complete fills without their miss token: the limit is the token queue, f_cnt falls at the end of a fill
  signal credit   : natural range 0 to G_LQ := 0;

  -- data RAM (records: lo x, y; hi z, c)
  type dram_t is array (0 to 4*G_VC_LINES-1) of std_logic_vector(63 downto 0);
  signal dram_lo, dram_hi : dram_t;
  signal dw_a     : unsigned(C_RB-1 downto 0);
  signal dw_lo, dw_hi : std_logic;
  -- the write of a fill beat one clock later (timing: f_cp -> f_slot, vb_r8 -> RAM address was -0.48 ns in
  -- an earlier build); the credit of a complete fill thus also comes one clock later (fw_last), after its last write
  signal fw_a     : unsigned(C_RB-1 downto 0) := (others => '0');
  signal fw_lo, fw_hi, fw_last : std_logic := '0';
  signal fw_d     : std_logic_vector(63 downto 0) := (others => '0');
  signal dr_a     : unsigned(C_RB-1 downto 0) := (others => '0');
  signal dq_lo, dq_hi : std_logic_vector(63 downto 0) := (others => '0');
  signal d_pop    : std_logic;
  signal d1_v, d1_inv : std_logic := '0';

  -- V FIFO: x, y, z, c
  signal vf_wr, vf_rd, vf_valid : std_logic;
  signal vf_d, vf_q : std_logic_vector(127 downto 0);
  signal vf_level : natural range 0 to G_VQ;

  -- assembler
  type a_kind_t is (K_PASS, K_TRI);
  type w32x3_t is array (0 to 2) of std_logic_vector(31 downto 0);
  signal a_act    : std_logic := '0';
  signal a_kind   : a_kind_t := K_PASS;
  signal a_flat   : boolean := false;
  signal a_nc2    : natural range 0 to 14 := 0;          -- beats of the compact entry
  signal a_nx2    : natural range 0 to 14 := 0;          -- beats of the expanded entry
  signal a_xb     : natural range 0 to 14 := 0;          -- beats taken from X
  signal a_ob     : natural range 0 to 14 := 0;          -- beats out
  signal a_bc     : natural range 0 to 7 := 0;           -- G_PACK_TRI: beat of the PTRI with a raster unit (f_bc)
  signal a_off    : unsigned(23 downto 0) := (others => '0');
  signal a_nx     : unsigned(2 downto 0) := (others => '0');
  signal a_w0, a_w1, a_col : std_logic_vector(31 downto 0) := (others => '0');
  -- raster unit of an ITRI with C_F_R: word 0 bits 23:0 (unit 1 word 0 of the TRI), word 1 (unit 0 word 3)
  signal a_rc     : std_logic_vector(23 downto 0) := (others => '0');
  signal a_rw     : std_logic_vector(31 downto 0) := (others => '0');
  signal a_ro     : std_logic_vector(23 downto 0) := (others => '0');  -- raster unit word 2: polygon offset
  signal a_vn     : natural range 0 to 3 := 0;           -- vertices taken
  signal a_vneed  : natural range 0 to 3 := 0;
  signal a_vreq   : natural range 0 to 3 := 0;           -- vertices for beat a_ob (vneed_of)
  signal a_vx, a_vy : w32x3_t := (others => (others => '0'));
  signal a_vz, a_vc : w32x3_t := (others => (others => '0'));
  signal a_emit   : std_logic;
  signal a_beat   : std_logic_vector(63 downto 0);
  signal a_start  : std_logic;
  signal a_wait   : std_logic;
  signal space_ok : std_logic := '0';
  signal o_wr, o_e : std_logic := '0';
  signal o_d      : std_logic_vector(63 downto 0) := (others => '0');
  signal o_off    : unsigned(23 downto 0) := (others => '0');
  signal o_n      : unsigned(2 downto 0) := (others => '0');

  signal c_in, c_miss, c_err, c_wait : unsigned(31 downto 0) := (others => '0');

  -- kind of an entry from its first beat
  function kind_of(d : std_logic_vector(63 downto 0)) return a_kind_t is
  begin
    if d(31 downto 24) = C_OP_ITRI or (G_PACK_FLAT and flat_tag(d(31 downto 0), C_OP_IFLAT)) then
      return K_TRI;
    end if;
    return K_PASS;
  end function kind_of;

  -- G_PACK_TRI: beat a_ob as a beat of a PTRI with all 4 units (0, 1 unit 0; 2, 3 raster unit; 4, 5 vertex unit;
  -- 6, 7 last unit); the beat after bc
  function f_bc(bc : natural range 0 to 7; r : std_logic) return natural is
  begin
    if bc = 1 and r = '0' then
      return 4;
    end if;
    return (bc + 1) mod 8;
  end function f_bc;

  -- G_PACK_TRI: vertices that beat bc needs
  function vneed_pk(bc : natural range 0 to 7) return natural is
  begin
    case bc is
      when 0         => return 0;
      when 1 | 2 | 3 => return 1;
      when 4         => return 2;
      when others    => return 3;
    end case;
  end function vneed_pk;

  -- vertices that an ITRI beat needs
  function vneed_of(k : a_kind_t; j : natural) return natural is
  begin
    if j < 2 then
      return 0;
    end if;
    if k = K_TRI then
      case j is
        when 2      => return 1;
        when 3 | 4  => return 2;
        when others => return 3;
      end case;
    end if;
    return 0;
  end function vneed_of;

begin

  assert G_VC_LINES >= 8 and G_VC_LINES <= 4096 and 2**C_LB = G_VC_LINES
    report "sgpu_list_expand: G_VC_LINES must be a power of 2, 8 .. 4096" severity failure;
  assert G_LQ <= 32 and G_FILLS <= 8 and G_VQ >= 4 report "sgpu_list_expand: generics out of range"
    severity failure;

  -----------------------------------------------------------------------------
  -- X FIFO and index queue
  -----------------------------------------------------------------------------
  -- bits 93 and 92: the kind of the entry, decoded before the FIFO (timing); valid with the first beat
  xf_d <= to_sl(G_PACK_FLAT and flat_tag(x_d_i(31 downto 0), C_OP_IFLAT)) & to_sl(kind_of(x_d_i) = K_TRI)
          & std_logic_vector(x_nx_i) & std_logic_vector(x_off_i) & x_first_i & x_d_i;

  x_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => 94, G_DEPTH => G_FIFO, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => x_wr_i, d_i => xf_d, full_o => open,
              rd_i => xf_rd, valid_o => xf_valid, q_o => xf_q, level_o => xf_level);

  x_level_o <= maximum(xf_level, iq_level);

  -- items: the indices of a beat (ITRI beat 0: i0, beat 1: i1 i2)
  item_p : process(all)
    variable cnt : natural range 0 to 3;
    variable d   : std_logic_vector(63 downto 0);
    variable bk  : std_logic_vector(2 downto 0);
    variable zc  : std_logic;
  begin
    d   := x_d_i;
    cnt := 0;
    bk  := g_bank;
    zc  := g_zc;
    iq_d <= (others => '0');
    iq_d(47 downto 32) <= d(63 downto 48);
    iq_d(31 downto 16) <= d(47 downto 32);
    iq_d(15 downto 0)  <= d(47 downto 32);
    if x_first_i = '1' then
      bk := d(15 downto 13);
      zc := (d(C_F_Z) or d(C_F_G)) and to_sl(kind_of(d) = K_TRI);
      if kind_of(d) = K_TRI then
        cnt := 1;
      end if;
    elsif g_kind = 1 and g_b = 1 then
      cnt := 2;
      iq_d(15 downto 0)  <= d(47 downto 32);
      iq_d(31 downto 16) <= d(63 downto 48);
    end if;
    iq_d(49 downto 48) <= std_logic_vector(to_unsigned(cnt, 2));
    iq_d(50)           <= zc;
    iq_d(53 downto 51) <= bk;
    iq_wr <= x_wr_i and to_sl(cnt /= 0);
  end process item_p;

  gen_p : process(clk_i)
    variable k : a_kind_t;
  begin
    if rising_edge(clk_i) then
      if x_wr_i = '1' then
        if x_first_i = '1' then
          k      := kind_of(x_d_i);
          g_kind <= 0;
          if k = K_TRI then
            g_kind <= 1;
          end if;
          g_b    <= 1;
          g_bank <= x_d_i(15 downto 13);
          g_zc   <= (x_d_i(C_F_Z) or x_d_i(C_F_G)) and to_sl(k = K_TRI);
        elsif g_b /= 7 then
          g_b <= g_b + 1;
        end if;
      end if;
    end if;
  end process gen_p;

  i_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => 54, G_DEPTH => G_FIFO, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => iq_wr, d_i => iq_d, full_o => open,
              rd_i => iq_rd, valid_o => iq_valid, q_o => iq_q, level_o => iq_level);

  -----------------------------------------------------------------------------
  -- tag stage
  -----------------------------------------------------------------------------
  -- The next index: slot, tag and check, then register P (the tag stage) with the tag RAM at its slot. A
  -- miss of P writes the tag RAM in the clock that P takes the next index: the tag goes to t_tagq directly
  -- if the next index has the same slot. Thus each lookup sees the tags of all lookups before it.
  iq_rd  <= '1' when iq_valid = '1' and sb_cnt < 2 else '0';
  n_idx  <= unsigned(sb_head(15 downto 0)) when tk = 0 else
            unsigned(sb_head(31 downto 16)) when tk = 1 else unsigned(sb_head(47 downto 32));
  n_bank <= to_integer(unsigned(sb_head(53 downto 51)));
  n_slot <= (n_idx(C_LB+1 downto 2) + shift_left(to_unsigned(n_bank, C_LB), C_LB - 3));
  n_tag  <= '1' & sb_head(53 downto 51) & std_logic_vector(n_idx(15 downto C_LB+2));
  n_ok   <= '1' when n_idx < vb_lim(n_bank) and not (sb_head(50) = '1' and vb_r8(n_bank) = '1') else '0';
  t_hit  <= '1' when t_tagq = t_tag else '0';

  -- a token with the slot of P (the slot compares are made when P takes its index: m_vec)
  t_conf <= '1' when (m_vec and lq_v and not lq_inv) /= (m_vec'range => '0') else '0';

  t_miss <= p_v and t_ok and not t_hit;
  t_go   <= '1' when p_v = '1' and lq_cnt < G_LQ
                     and (t_ok = '0' or t_hit = '1' or (t_conf = '0' and f_cnt < G_FILLS)) else '0';
  p_ld   <= '1' when sb_cnt /= 0 and clr_c = 0 and (p_v = '0' or t_go = '1') else '0';
  sb_pop <= '1' when p_ld = '1' and tk = to_integer(unsigned(sb_head(49 downto 48))) - 1 else '0';

  tag_p : process(clk_i)
    variable v_cnt : integer;
  begin
    if rising_edge(clk_i) then
      -- clear and bank registers
      if start_i = '1' then
        clr_c <= G_VC_LINES;
        for k in 0 to 7 loop
          vb_base(k) <= unsigned(vb_base_i(32*k+G_ADDR_W-1 downto 32*k+6));
          vb_r8(k)   <= vb_base_i(32*k);
          -- VB_BASE bits 5:1: the record type, must be 0; another type: no valid record (IDX_ERR)
          if vb_base_i(32*k+5 downto 32*k+1) = "00000" then
            vb_lim(k) <= unsigned(vb_limit_i(16*k+15 downto 16*k));
          else
            vb_lim(k) <= (others => '0');
          end if;
        end loop;
      elsif clr_c /= 0 then
        clr_c <= clr_c - 1;
      end if;
      -- one write port: the clear, or the tag of P. The tag of a hit is already there, and no lookup reads the
      -- RAM while P waits. Thus the write does not depend on t_go and t_miss (timing: -0.39 ns in an earlier build)
      if clr_c /= 0 then
        tag_ram(clr_c - 1) <= (others => '0');
      elsif p_v = '1' and t_ok = '1' then
        tag_ram(to_integer(t_slot)) <= t_tag;
      end if;
      -- register P
      -- skid buffer
      if iq_rd = '1' then
        sb_spare <= iq_q;
      end if;
      if sb_pop = '1' and sb_cnt = 2 then
        sb_head <= sb_spare;
      elsif iq_rd = '1' and (sb_cnt = 0 or sb_pop = '1') then
        sb_head <= iq_q;
      end if;
      if iq_rd = '1' and sb_pop = '0' then
        sb_cnt <= sb_cnt + 1;
      elsif iq_rd = '0' and sb_pop = '1' then
        sb_cnt <= sb_cnt - 1;
      end if;
      if p_ld = '1' then
        if sb_pop = '1' then
          tk <= 0;
        else
          tk <= tk + 1;
        end if;
        p_v    <= '1';
        t_idx  <= n_idx;
        t_bank <= n_bank;
        t_slot <= n_slot;
        t_tag  <= n_tag;
        t_ok   <= n_ok;
        if p_v = '1' and t_ok = '1' and t_slot = n_slot then
          t_tagq <= t_tag;
        else
          t_tagq <= tag_ram(to_integer(n_slot));
        end if;
        for i in 0 to G_LQ-1 loop
          m_vec(i) <= to_sl(lq_slot(i) = n_slot);
        end loop;
        if t_go = '1' then   -- the token of this clock
          m_vec(lq_wp) <= to_sl(t_slot = n_slot);
        end if;
      elsif t_go = '1' then
        p_v <= '0';
      end if;
      -- lookup
      if t_go = '1' then
        lq_v(lq_wp)    <= '1';
        lq_inv(lq_wp)  <= not t_ok;
        lq_miss(lq_wp) <= t_miss;
        lq_slot(lq_wp) <= t_slot;
        lq_sub(lq_wp)  <= t_idx(1 downto 0);
        lq_wp          <= (lq_wp + 1) mod G_LQ;
        if t_ok = '0' then
          c_err <= c_err + 1;
        elsif t_miss = '1' then
          c_miss <= c_miss + 1;
          f_slot(f_wp) <= t_slot;
          f_line(f_wp) <= t_idx(15 downto 2);
          f_bank(f_wp) <= t_bank;
          f_wp         <= (f_wp + 1) mod G_FILLS;
        end if;
      end if;
      -- pop of the data stage
      if d_pop = '1' then
        lq_v(lq_rp) <= '0';
        lq_rp       <= (lq_rp + 1) mod G_LQ;
      end if;
      v_cnt := lq_cnt;
      if t_go = '1' then
        v_cnt := v_cnt + 1;
      end if;
      if d_pop = '1' then
        v_cnt := v_cnt - 1;
      end if;
      lq_cnt <= v_cnt;
      if start_i = '1' then
        c_in   <= (others => '0');
        c_miss <= (others => '0');
        c_err  <= (others => '0');
      elsif a_start = '1' and xf_q(92) = '1' then
        c_in <= c_in + 1;
      end if;
      if rst_i = '1' then
        clr_c  <= 0;
        tk     <= 0;
        p_v    <= '0';
        sb_cnt <= 0;
        lq_v   <= (others => '0');
        lq_wp  <= 0;
        lq_rp  <= 0;
        lq_cnt <= 0;
        f_wp   <= 0;
      end if;
    end if;
  end process tag_p;

  -----------------------------------------------------------------------------
  -- fills
  -----------------------------------------------------------------------------
  f_req_o  <= '1' when f_pend /= 0 else '0';
  f_addr_o <= (vb_base(f_bank(f_ip)) + shift_left(resize(f_line(f_ip), G_ADDR_W - 6), 0)) & "000000"
              when vb_r8(f_bank(f_ip)) = '0' else
              (vb_base(f_bank(f_ip)) & "000000") + shift_left(resize(f_line(f_ip), G_ADDR_W), 5);
  f_len_o  <= to_unsigned(3, 8) when vb_r8(f_bank(f_ip)) = '1' else to_unsigned(7, 8);

  -- the fill beat: 16-byte records: beat b is half b mod 2 of record b / 2; 8-byte: record b
  dw_a  <= f_slot(f_cp) & fbc(1 downto 0) when vb_r8(f_bank(f_cp)) = '1' else
           f_slot(f_cp) & fbc(2 downto 1);
  dw_lo <= fb_wr_i and (vb_r8(f_bank(f_cp)) or not fbc(0));
  dw_hi <= fb_wr_i and not vb_r8(f_bank(f_cp)) and fbc(0);

  fill_p : process(clk_i)
    variable v_cnt, v_pend, v_cr : integer;
  begin
    if rising_edge(clk_i) then
      v_cnt  := f_cnt;
      v_pend := f_pend;
      v_cr   := credit;
      if t_go = '1' and t_miss = '1' then
        v_cnt  := v_cnt + 1;
        v_pend := v_pend + 1;
      end if;
      if f_ack_i = '1' then
        v_pend := v_pend - 1;
        f_ip   <= (f_ip + 1) mod G_FILLS;
      end if;
      if fb_wr_i = '1' then
        fbc <= fbc + 1;
        if fb_last_i = '1' then
          fbc   <= (others => '0');
          f_cp  <= (f_cp + 1) mod G_FILLS;
          v_cnt := v_cnt - 1;
        end if;
      end if;
      fw_last <= fb_wr_i and fb_last_i;
      if fw_last = '1' then
        v_cr := v_cr + 1;
      end if;
      if d_pop = '1' and lq_miss(lq_rp) = '1' then
        v_cr := v_cr - 1;
      end if;
      f_cnt  <= v_cnt;
      f_pend <= v_pend;
      credit <= v_cr;
      if rst_i = '1' then
        f_ip   <= 0;
        f_cp   <= 0;
        f_cnt  <= 0;
        f_pend <= 0;
        fbc    <= (others => '0');
        credit <= 0;
        fw_last <= '0';
      end if;
    end if;
  end process fill_p;

  -----------------------------------------------------------------------------
  -- data RAM and data stage
  -----------------------------------------------------------------------------
  d_pop <= '1' when lq_cnt /= 0 and (lq_miss(lq_rp) = '0' or credit /= 0)
                    and vf_level + 2 <= G_VQ - 1 else '0';
  -- vf_level + d1_v + (this pop) < G_VQ: with the register of the level, 2 places of reserve

  dram_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      fw_a  <= dw_a;
      fw_d  <= fb_d_i;
      fw_lo <= dw_lo;
      fw_hi <= dw_hi;
      if fw_lo = '1' then
        dram_lo(to_integer(fw_a)) <= fw_d;
      end if;
      if fw_hi = '1' then
        dram_hi(to_integer(fw_a)) <= fw_d;
      end if;
      dq_lo <= dram_lo(to_integer(dr_a));
      dq_hi <= dram_hi(to_integer(dr_a));
    end if;
  end process dram_p;

  dr_a <= lq_slot(lq_rp) & lq_sub(lq_rp);

  data_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      d1_v   <= d_pop;
      d1_inv <= lq_inv(lq_rp);
      if rst_i = '1' then
        d1_v <= '0';
      end if;
    end if;
  end process data_p;

  vf_wr <= d1_v;
  vf_d  <= x"00000000" & x"00000000" & C_INV & C_INV when d1_inv = '1' else dq_hi & dq_lo;

  v_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => 128, G_DEPTH => G_VQ, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => vf_wr, d_i => vf_d, full_o => open,
              rd_i => vf_rd, valid_o => vf_valid, q_o => vf_q, level_o => vf_level);

  -----------------------------------------------------------------------------
  -- assembler
  -----------------------------------------------------------------------------
  -- a register (timing): the level of the clock before plus one beat (at most one beat goes into the data FIFO in
  -- each clock), thus the same bound as df_level_i + 4 <= G_DF in this clock
  space_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      space_ok <= '1' when df_level_i + 5 <= G_DF else '0';
    end if;
  end process space_p;

  -- a new entry: only when no entry is active
  a_start <= '1' when a_act = '0' and xf_valid = '1'
                      and (xf_q(92) = '1' or space_ok = '1') else '0';

  -- G_PACK_TRI: the beat a_bc of the PTRI (a_vx, a_vy: 18 bits, f_pk_coord)
  pk_g : if G_PACK_TRI generate
    pk_p : process(all)
      variable col   : std_logic_vector(31 downto 0);
      variable rgb1  : std_logic_vector(23 downto 0);
      variable w0, w1 : std_logic_vector(31 downto 0);
    begin
      col  := a_col;
      rgb1 := (others => '0');
      if a_w0(C_F_G) = '1' then
        col(23 downto 0) := a_vc(0)(23 downto 0);
        rgb1 := a_vc(1)(23 downto 0);
      end if;
      case a_bc is
        when 0 =>
          w0 := C_OP_PTRI & a_w0(23 downto 16) & "000" & a_w0(12 downto 0);
          w1 := a_w1(31 downto 16) & x"0000";
        when 1 =>
          w0 := col;
          w1 := a_vy(0)(13 downto 0) & a_vx(0)(17 downto 0);
        when 2 =>
          w0 := C_CONT(31 downto 24) & a_rc;
          w1 := x"00" & a_ro;
        when 3 =>
          w0 := col;
          w1 := a_rw;
        when 4 =>
          w0 := C_CONT(31 downto 24) & "00" & a_vy(0)(17 downto 14) & a_vx(1)(17 downto 0);
          w1 := rgb1(13 downto 0) & a_vy(1)(17 downto 0);
        when 5 =>
          w0 := x"0" & rgb1(23 downto 14) & a_vx(2)(17 downto 0);
          w1 := "00" & x"000" & a_vy(2)(17 downto 0);
        when 6 =>
          w0 := C_CONT(31 downto 24) & a_vc(2)(23 downto 0);
          w1 := a_vz(0);
        when others =>
          w0 := a_vz(1);
          w1 := a_vz(2);
      end case;
      -- 08: keep the header flags, order, colour and optional raster.
      -- Use V0 XY as signed anchors. Only the low bits of V1,V2 are
      -- needed; all three Z words remain bit-exact.
      if G_PACK_FLAT and a_flat then
        case a_bc is
          when 0 =>
            w0(31 downto 24) := C_OP_PFLAT;
            w1(15 downto 0) := a_vx(0)(15 downto 0);
          when 1 =>
            w1 := a_vy(1)(5 downto 0) & a_vx(1)(9 downto 0) & a_vy(0)(15 downto 0);
          when 4 =>
            w0 := C_OP_CONT & a_vy(2)(9 downto 0) & a_vx(2)(9 downto 0) & a_vy(1)(9 downto 6);
            w1 := a_vz(0);
          when 5 =>
            w0 := a_vz(1);
            w1 := a_vz(2);
          when others => null;
        end case;
      end if;
      a_beat <= w1 & w0;
    end process pk_p;
  end generate pk_g;

  -- the beat a_ob of an ITRI entry (a loop over the beats: u, h are constants for each beat)
  npk_g : if not G_PACK_TRI generate
  beat_p : process(all)
    variable u, h, e, g : natural;
    variable w0, w1, b0, b1 : std_logic_vector(31 downto 0);
    variable sh : natural;
  begin
    w0 := (others => '0');
    w1 := (others => '0');
    for j in 0 to 13 loop
      u  := j / 2;
      h  := j mod 2;
      b0 := (others => '0');
      b1 := (others => '0');
      if u = 0 then
        if h = 0 then
          b0 := C_OP_TRI & a_w0(23 downto 17) & '0' & "000" & a_w0(12 downto 0);
          b1 := a_w1(31 downto 16) & x"0000";
        else
          b0 := a_col; b1 := a_rw;
        end if;
      else
        if u = 1 then
          if h = 0 then
            b0 := C_CONT(31 downto 24) & a_rc; b1 := a_vx(0);
          else
            b0 := a_vy(0); b1 := a_vx(1);
          end if;
        elsif u = 2 then
          if h = 0 then
            b0 := C_CONT; b1 := a_vy(1);
          else
            b0 := a_vx(2); b1 := a_vy(2);
          end if;
        else
          e := u - 3;
          if a_w0(C_F_Z) = '1' and e = 0 then
            if h = 0 then
              b0 := C_CONT(31 downto 24) & a_ro; b1 := a_vz(0);
            else
              b0 := a_vz(1); b1 := a_vz(2);
            end if;
          else
            g := e;
            if a_w0(C_F_Z) = '1' and e > 0 then
              g := e - 1;
            end if;
            sh := 16 - 8 * minimum(g, 2);
            if h = 0 then
              b0 := C_CONT; b1 := x"000000" & a_vc(0)(sh+7 downto sh);
            else
              b0 := x"000000" & a_vc(1)(sh+7 downto sh); b1 := x"000000" & a_vc(2)(sh+7 downto sh);
            end if;
          end if;
        end if;
      end if;
      if a_ob = j then
        w0 := b0;
        w1 := b1;
      end if;
    end loop;
    a_beat <= w1 & w0;
  end process beat_p;
  end generate npk_g;

  a_emit <= '1' when a_act = '1' and a_kind /= K_PASS and space_ok = '1' and a_ob < a_nx2
                     and (a_ob = 0 or a_xb = a_nc2)
                     and a_vn >= a_vreq else '0';
  a_wait <= '1' when a_act = '1' and a_kind /= K_PASS and a_ob < a_nx2 and a_vn < a_vreq else '0';

  -- X: the start, the beats of a passed entry (with the output), the compact beats of an indexed entry
  xf_rd <= '1' when a_start = '1'
                    or (a_act = '1' and a_kind = K_PASS and xf_valid = '1' and space_ok = '1')
                    or (a_act = '1' and a_kind /= K_PASS and xf_valid = '1' and a_xb < a_nc2) else '0';
  vf_rd <= '1' when a_act = '1' and a_kind /= K_PASS and vf_valid = '1' and a_vn < a_vneed else '0';

  -- The histogram already fixed the output length. Refuse publication
  -- rather than expanding a stale/invalid short tag into a longer entry.
  check_flat_g : if G_PACK_FLAT generate
    function fits(v : w32x3_t) return boolean is
      variable a : signed(18 downto 0);
    begin
      a := resize(signed(v(0)(17 downto 0)), 19);
      return flat_fits(a, 16) and
             flat_fits(resize(signed(v(1)(17 downto 0)), 19) - a, 10) and
             flat_fits(resize(signed(v(2)(17 downto 0)), 19) - a, 10);
    end function;
  begin
    assert G_PACK_TRI severity failure;
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        flat_err_o <= '0';
        if a_flat and a_emit = '1' and a_bc = 4 and rst_i = '0' then
          if not fits(a_vx) or not fits(a_vy) then flat_err_o <= '1'; end if;
        end if;
      end if;
    end process;
  else generate
    flat_err_o <= '0';
  end generate;

  asm_p : process(clk_i)
    variable k  : a_kind_t;
    variable nc : natural;
    variable d  : std_logic_vector(63 downto 0);
  begin
    if rising_edge(clk_i) then
      o_wr <= '0';
      o_e  <= '0';
      d    := xf_q(63 downto 0);
      if a_start = '1' then
        k       := K_PASS;
        if xf_q(92) = '1' then
          k := K_TRI;
        end if;
        nc      := ix_units(u128(d), G_PACK_FLAT);
        a_flat  <= G_PACK_FLAT and xf_q(93) = '1';
        a_act   <= '1';
        a_kind  <= k;
        a_nc2   <= 2 * nc;
        a_nx2   <= 2 * to_integer(unsigned(xf_q(91 downto 89)));
        a_nx    <= unsigned(xf_q(91 downto 89));
        a_off   <= unsigned(xf_q(88 downto 65));
        a_xb    <= 1;
        a_w0    <= d(31 downto 0);
        a_w1    <= d(63 downto 32);
        a_vn    <= 0;
        a_vreq  <= 0;
        if G_PACK_FLAT and xf_q(93) = '1' then a_vreq <= 1; end if;
        a_vx    <= (others => (others => '0'));
        a_rc    <= (others => '0');
        a_rw    <= (others => '0');
        a_ro    <= (others => '0');
        a_vy    <= (others => (others => '0'));
        a_vneed <= 0;
        if k = K_TRI then
          a_vneed <= 3;
        end if;
        a_ob    <= 0;
        a_bc    <= 0;
        if k = K_PASS then
          -- beat 0 goes out now
          o_wr  <= '1';
          o_e   <= '1';
          o_d   <= d;
          o_off <= unsigned(xf_q(88 downto 65));
          o_n   <= unsigned(xf_q(91 downto 89));
          a_ob  <= 1;
        end if;
      elsif a_act = '1' then
        if a_kind = K_PASS then
          if xf_rd = '1' then
            o_wr <= '1';
            o_d  <= d;
            a_ob <= a_ob + 1;
            if a_ob + 1 = a_nx2 then
              a_act <= '0';
            end if;
          end if;
        else
          if xf_rd = '1' then
            a_xb <= a_xb + 1;
            if a_xb = 1 then
              a_col <= d(31 downto 0);
            end if;
            if a_xb = 2 then
              a_rc <= d(23 downto 0);
              a_rw <= d(63 downto 32);
            end if;
            if a_xb = 3 then
              a_ro <= d(23 downto 0);
            end if;
          end if;
          if vf_rd = '1' then
            if G_PACK_TRI then
              a_vx(a_vn)(17 downto 0) <= f_pk_coord(vf_q(31 downto 0));
              a_vy(a_vn)(17 downto 0) <= f_pk_coord(vf_q(63 downto 32));
            else
              a_vx(a_vn) <= vf_q(31 downto 0);
              a_vy(a_vn) <= vf_q(63 downto 32);
            end if;
            if a_vn < 3 then
              a_vz(a_vn) <= vf_q(95 downto 64);
              a_vc(a_vn) <= vf_q(127 downto 96);
            end if;
            a_vn <= a_vn + 1;
          end if;
          if a_emit = '1' then
            o_wr  <= '1';
            o_e   <= to_sl(a_ob = 0);
            o_d   <= a_beat;
            o_off <= a_off;
            o_n   <= a_nx;
            a_ob  <= a_ob + 1;
            if G_PACK_TRI then
              a_bc <= f_bc(a_bc, a_w0(C_F_R));
              if G_PACK_FLAT and a_flat then
                -- Beat 1 needs V1, and beat 4 already needs V2.
                if a_bc = 0 or (a_w0(C_F_R) = '1' and a_bc < 3) then
                  a_vreq <= 2;
                else
                  a_vreq <= 3;
                end if;
              else
                for j in 0 to 7 loop
                  if a_bc = j then
                    a_vreq <= vneed_pk(f_bc(j, a_w0(C_F_R)));
                  end if;
                end loop;
              end if;
            else
              for j in 0 to 13 loop
                if a_ob = j then
                  a_vreq <= vneed_of(a_kind, j + 1);
                end if;
              end loop;
            end if;
            if a_ob + 1 = a_nx2 then
              a_act <= '0';
            end if;
          end if;
        end if;
      end if;
      if start_i = '1' then
        c_wait <= (others => '0');
      elsif a_wait = '1' then
        c_wait <= c_wait + 1;
      end if;
      if rst_i = '1' then
        a_act <= '0';
        o_wr  <= '0';
        o_e   <= '0';
      end if;
    end if;
  end process asm_p;

  o_wr_o  <= o_wr;
  o_d_o   <= o_d;
  o_e_o   <= o_e;
  o_off_o <= o_off;
  o_n_o   <= o_n;

  clr_busy_o <= '1' when clr_c /= 0 else '0';
  idle_o     <= '1' when xf_valid = '0' and xf_level = 0 and iq_level = 0 and sb_cnt = 0 and p_v = '0' and lq_cnt = 0 and f_cnt = 0
                         and d1_v = '0' and vf_level = 0 and a_act = '0' and o_wr = '0' and o_e = '0'
                else '0';

  in_o   <= c_in;
  miss_o <= c_miss;
  err_o  <= c_err;
  wait_o <= c_wait;

end architecture rtl;
