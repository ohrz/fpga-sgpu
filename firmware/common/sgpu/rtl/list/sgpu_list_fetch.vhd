-------------------------------------------------------------------------------
-- Title      : List fetcher (AXI4 read master)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_list_fetch.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The list fetcher (doc/ARCHITECTURE.md section 7.2).
--   It reads the display list (16-byte units, sgpu_list.h, format
--   v2 in sgpu_list_pkg) in sequence from memory and gives the entries to
--   sgpu_line_walker in list order (port n_*).
--
--   The FIFO holds units. A head register (u_*) takes the next unit from the
--   FIFO, thus the assembler decodes a register, not the LUT RAM output.
--   The entry assembler writes the units of an entry (format v3,
--   unit_count) directly into an output buffer of 2 entries (LUTRAM, words 0
--   and 1 of unit 0 in registers; head pointer, head = n_entry_o, n_valid_o). Each unit goes into its slot
--   (sgpu_list_pkg, f_unit_slot: slots 0 and 1, the switch slot if
--   G_HW_SETUP, the Z slot if G_ZBUFFER, 3 G slots if G_GOURAUD); the
--   assembler skips the units that the configuration does not store. The
--   entry (f_units slots of 128 bits) is tentative in the buffer (the
--   walker does not see it) until its last unit. Only the bits of
--   f_slot_mask are stored, the other bits are 0. Unit 0 takes an entry of
--   the buffer only when a registered signal shows space in the buffer,
--   thus n_rd_i does not go to the unit FIFO and not to the enables of the
--   entry registers (timing). The assembler takes
--   one unit in each clock: a 1-unit entry takes one clock, a 2-unit entry
--   two clocks; with one read in each clock the buffer keeps one entry.
--   If a unit after unit 0 is not C_OP_CONT (an END after LIST_MAX, or a bad
--   list), the assembler drops the entry and takes that unit as unit 0 of a
--   new entry (sgpu_ref.c). Rules of the options that are off
--   (doc/ARCHITECTURE.md section 7.5): without G_HW_SETUP, the assembler
--   drops TRI entries and TRAP entries with the switch unit (all units,
--   counter unsup_o); TRI entries with the Z flag without G_ZBUFFER or the
--   G flag without G_GOURAUD are also dropped and counted (the
--   triangle setup computes the planes from the Z and G units). Without
--   G_ZBUFFER or G_GOURAUD, the Z or G units of a TRAP are skipped (the entry keeps its flags; the line walker ignores
--   the flags of an option that is off).
--   An entry with the reserved op C_OP_POLY (retired)
--   is an entry with an unknown op (1 unit).
--
--   List pointers: commit_i (one clock) takes list_next_i as the next list
--   (pending_o = 1). At the next frame_i (frame start of the walker), the
--   next list becomes the active list (list_active_o, swap_o for one clock).
--   Thus a frame uses one complete list. Without a commit, each frame uses
--   the same list again. Before the first commit (after a reset), the list
--   is empty: the FIFO has only an END entry and the fetcher reads nothing.
--
--   frame_i starts the active list again: the entry FIFO is empty in the next
--   clock (contract of sgpu_line_walker). Bursts on the bus cannot stop: the
--   fetcher discards the data of all bursts that are open at frame_i (one ID,
--   thus the data comes in the order of the bursts).
--
--   End of the list: the entry C_OP_END, or list_max_i units (then the
--   fetcher adds an END entry; list_max_i = 0 means no limit; the fetcher
--   takes list_max_i at frame_i). The END entry
--   stays at the head of the FIFO, because the walker does not take it.
--   After the end, the fetcher reads no new bursts and discards the rest.
--
--   G_LINE_SKIP: skip_i = 1 (sgpu_line_walker) shows that the entries of the
--   lines before skip_next_i are not necessary. The fetcher reads the start
--   of line skip_next_i from its line table. If the next burst is before this
--   address, the fetcher jumps: it discards the open bursts and the units in
--   the FIFO, as at frame_i, and reads from the new address. All discarded
--   units are before the new address, thus they belong to the lines that the
--   walker does not need. If the next burst is not before this address, the
--   data of these lines is already in the FIFO or on the bus. Then (and
--   always) the assembler removes the entries with y0 < skip_next_i (not
--   1-unit entries: the walker removes them).
--   The line table has two banks: the list sort writes the start unit of
--   each line (lt_*) into the bank that the active list does not use. A
--   commit with commit_tab_i = 1 is a list with a table; the bank changes
--   when this list becomes active. This works because the list sort starts
--   only without a pending commit. Without a table, and with list_max_i /= 0,
--   there is no jump.
--
--   AXI4: one ID, INCR bursts of up to G_BURST beats (G_BURST <= 16 is also
--   correct for AXI3, the HP ports of the Zynq-7000). A burst does not cross
--   a boundary of G_BURST * G_DATA_W / 8 bytes, thus no 4 KiB boundary. The
--   list base must be 16-byte aligned (address bits 3:0 are ignored).
--   rready is always 1: the fetcher starts a burst only if the FIFO has space
--   for all entries of its open bursts. At most G_MAX_OUT bursts are open.
--   A unit is little endian: the word at the lowest address is unit bits
--   31:0. A read response other than OKAY increments rerr_o (the data is used).
--   entries_o counts the units.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;
use work.sgpu_list_pkg.all;

entity sgpu_list_fetch is
  generic (
    G_ADDR_W   : positive := 32;
    G_DATA_W   : positive := 64;     -- 32, 64 or 128
    G_BURST    : positive := 16;     -- beats, a power of 2
    G_MAX_OUT  : positive := 4;      -- open bursts
    G_DEPTH    : positive := 64;     -- units in the FIFO, a power of 2
    -- options (sgpu_core): the slots of an entry
    G_HW_SETUP : boolean  := false;
    G_ZBUFFER  : boolean  := false;
    G_GOURAUD  : boolean  := false;
    G_BLEND_FULL : boolean := false;
    G_ZFUNC : boolean := false;
    G_COLOR_MASK : boolean := false;
    G_LOGIC_OP : boolean := false;
    G_STENCIL : boolean := false;
    G_TEXTURE : boolean := false;
    G_SCISSOR : boolean := false;
    G_POLY_OFFSET : boolean := false;    -- bits 23:0 of word 0 of the Z slot (the offset field of a TRI)
    G_LINE_SKIP : boolean := false;      -- jump to the first entry of a line (skip_i)
    G_LINES    : positive := 720;        -- G_LINE_SKIP: lines of the line table
    G_LT_BITS  : positive := 20;         -- G_LINE_SKIP: bits of a line start (units)
    G_PACK_TRI : boolean := false;       -- packed triangles C_OP_PTRI (else an unknown op with 1 unit)
    G_PACK_FLAT : boolean := false       -- short packed triangles C_OP_PFLAT (with G_PACK_TRI)
    );
  port (
    clk_i          : in  std_logic;
    rst_i          : in  std_logic;
    -- list pointers
    list_next_i    : in  unsigned(G_ADDR_W-1 downto 0);
    commit_i       : in  std_logic;
    commit_tab_i   : in  std_logic := '0';      -- G_LINE_SKIP: with commit_i, the list has a line table
    list_max_i     : in  unsigned(23 downto 0);
    list_active_o  : out unsigned(G_ADDR_W-1 downto 0);
    pending_o      : out std_logic;
    swap_o         : out std_logic;
    -- line walker
    frame_i        : in  std_logic;
    keep_i         : in  std_logic := '0';   -- with frame_i: the same list again, a commit waits
    n_valid_o      : out std_logic;
    n_entry_o      : out std_logic_vector(C_UNIT_BITS*f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD)-1 downto 0);
    n_rd_i         : in  std_logic;
    low_o          : out std_logic := '0';   -- less than G_DEPTH / 4 units in the FIFO and more of the list to read
    -- G_LINE_SKIP: line table (list sort), skip (line walker)
    lt_we_i        : in  std_logic := '0';
    lt_line_i      : in  unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
    lt_start_i     : in  unsigned(G_LT_BITS-1 downto 0) := (others => '0');
    skip_i         : in  std_logic := '0';
    skip_next_i    : in  unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
    -- AXI4 read master
    m_araddr_o     : out std_logic_vector(G_ADDR_W-1 downto 0);
    m_arlen_o      : out std_logic_vector(7 downto 0);
    m_arsize_o     : out std_logic_vector(2 downto 0);
    m_arburst_o    : out std_logic_vector(1 downto 0);
    m_arcache_o    : out std_logic_vector(3 downto 0);
    m_arprot_o     : out std_logic_vector(2 downto 0);
    m_arvalid_o    : out std_logic;
    m_arready_i    : in  std_logic;
    m_rdata_i      : in  std_logic_vector(G_DATA_W-1 downto 0);
    m_rresp_i      : in  std_logic_vector(1 downto 0);
    m_rlast_i      : in  std_logic;
    m_rvalid_i     : in  std_logic;
    m_rready_o     : out std_logic;
    -- counters
    clear_i        : in  std_logic;
    entries_o      : out unsigned(31 downto 0);
    bursts_o       : out unsigned(31 downto 0);
    rerr_o         : out unsigned(15 downto 0);
    unsup_o        : out unsigned(31 downto 0)   -- entries dropped by the rules of the options
    );
end entity sgpu_list_fetch;

architecture rtl of sgpu_list_fetch is

  constant C_BYTES   : natural := G_DATA_W / 8;
  constant C_BPE     : natural := C_UNIT_BITS / G_DATA_W;         -- beats for each unit
  constant C_EPB     : natural := G_BURST / C_BPE;                -- units of a full burst
  constant C_BOUND   : natural := G_BURST * C_BYTES;              -- burst boundary (bytes)
  constant C_BOUND_B : natural := f_clog2(C_BOUND);
  constant C_SIZE    : std_logic_vector(2 downto 0) := std_logic_vector(to_unsigned(f_clog2(C_BYTES), 3));
  constant C_CREDIT  : natural := G_DEPTH + C_EPB;

  subtype addr_t is unsigned(G_ADDR_W-1 downto 0);

  -- list pointers
  signal active    : addr_t := (others => '0');
  signal next_a    : addr_t := (others => '0');
  signal pend      : std_logic := '0';
  signal act_v     : std_logic := '0';                          -- a list is active
  signal swap_r    : std_logic := '0';

  -- address channel
  signal rd_addr   : addr_t := (others => '0');                 -- next burst
  signal ar_v      : std_logic := '0';
  signal ar_addr   : addr_t := (others => '0');
  signal ar_len    : unsigned(7 downto 0) := (others => '0');
  signal remain    : unsigned(23 downto 0) := (others => '0');  -- entries to read (list_max_i)
  signal unlim     : std_logic := '1';                          -- list_max_i = 0
  signal stop_rd   : std_logic := '0';
  signal cool      : std_logic := '0';                          -- one clock after a burst start
  signal space_r   : integer range -2 - C_CREDIT to G_DEPTH := 0;  -- free FIFO entries, registered
  signal ent_r     : natural range 0 to C_EPB := 0;             -- entries of the next burst, registered

  -- bookkeeping
  signal open_b    : natural range 0 to G_MAX_OUT := 0;         -- bursts after arready, before rlast
  signal drop_b    : natural range 0 to G_MAX_OUT := 0;         -- of these, bursts to discard
  signal credit    : natural range 0 to C_CREDIT := 0;          -- entries of the kept bursts, not yet in

  -- data channel
  signal asm       : unit_t := (others => '0');
  signal beat      : natural range 0 to C_BPE-1 := 0;
  signal left      : unsigned(23 downto 0) := (others => '0');  -- entries to the limit
  signal ended     : std_logic := '0';
  signal d_wr      : std_logic := '0';
  signal d_ent     : unit_t := (others => '0');
  signal end_req   : std_logic := '0';
  signal end_wr    : std_logic := '0';

  -- G_LINE_SKIP: line table (two banks, the MSB of the address is the bank), jump
  constant C_LB    : natural := f_clog2(G_LINES);
  type lt_t is array (0 to 2**(C_LB+1) - 1) of unsigned(G_LT_BITS-1 downto 0);
  signal pend_t, act_t, act_b : std_logic := '0';               -- pending list with a table, active list, its bank
  signal lt_a      : unsigned(C_LB downto 0) := (others => '0');
  signal lt_q      : unsigned(G_LT_BITS-1 downto 0) := (others => '0');
  signal skip_d    : std_logic := '0';
  signal sk_v      : std_logic := '0';                          -- entries before line sk_n are not necessary
  signal sk_n      : unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
  signal jp        : std_logic_vector(1 to 5) := (others => '0');  -- steps of a jump (no new burst)
  signal jp_hold   : std_logic;
  signal jgo       : std_logic := '0';                          -- jump now
  signal tgt       : addr_t := (others => '0');
  signal restart   : std_logic;                                 -- frame_i or jgo

  -- FIFO
  signal f_wr      : std_logic;
  signal f_d       : unit_t;
  signal f_level   : natural range 0 to G_DEPTH;
  signal f_q       : unit_t;
  signal f_rd      : std_logic;

  -- entry assembler and output buffer (entries e_0 and e_1, head hp)
  constant C_SLOTS : positive := f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
  constant C_EW    : positive := C_UNIT_BITS * C_SLOTS;
  subtype ent_t is std_logic_vector(C_EW-1 downto 0);
  constant C_FK    : positive := 64;                            -- bits of slot 0 in registers (words 0, 1)
  type k_t is array (0 to 1) of std_logic_vector(C_FK-1 downto 0);
  signal e_k       : k_t := (others => (others => '0'));        -- words 0 and 1 of unit 0 (no reset)
  signal b_v       : std_logic_vector(0 to 1) := "00";          -- valid
  signal b_t       : std_logic_vector(0 to 1) := "00";          -- tentative (not visible yet)
  signal hp        : std_logic := '0';                          -- the head entry
  signal tail      : std_logic;                                 -- the entry for unit 0
  signal room      : std_logic;                                 -- the buffer can take an entry
  signal look_d    : std_logic;
  signal u_v       : std_logic := '0';                          -- head unit register
  signal u_q       : unit_t := (others => '0');
  signal cons      : std_logic;                                 -- the assembler takes u_q
  signal look      : std_logic;                                 -- the assembler looks at u_q
  signal part_v    : std_logic := '0';                          -- units after unit 0 follow
  signal ram_we    : std_logic_vector(f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD)-1 downto 0);
  signal w_r       : std_logic := '0';                          -- the entry in work (e_0 or e_1)
  -- units 1 .. 6 of the entry in work, from unit 0 (shift registers, index 1
  -- is the next unit): slot (one-hot, all 0 = skip), last unit of the entry.
  -- A unit of a PTRI goes into more than one slot: the raster unit into slot
  -- 0, the vertex unit into slots 1 and 2, the last unit into Z and G.
  type sel_t is array (1 to 6) of std_logic_vector(C_SLOTS-1 downto 0);
  signal sel_r     : sel_t := (others => (others => '0'));
  signal end_r     : std_logic_vector(1 to 6) := (others => '0');
  -- sel_r and end_r for each combination of TRI (else TRAP), S, Z, G
  -- (index 8 TRI + 4 S + 2 Z + G): constants, thus the hardware selects one
  -- of 16 values and has no arithmetic on the flags.
  type tab_e_t is record
    sel : sel_t;
    en  : std_logic_vector(1 to 6);
  end record tab_e_t;
  -- G_PACK_TRI: 8 more values (index 16 + 4 R + 2 Z + G) for a PTRI
  constant C_TABN : positive := 16 + 8 * f_b2n(G_PACK_TRI);
  type tab_t is array (0 to C_TABN-1) of tab_e_t;
  function f_tab return tab_t is
    variable t : tab_t;
    variable u : unit_t;
    variable n : positive;
    variable s : integer;
  begin
    for i in 0 to C_TABN-1 loop
      u := (others => '0');
      if i >= 16 then
        u(31 downto 24) := C_OP_PTRI;
      elsif i >= 8 then
        u(31 downto 24) := C_OP_TRI;
      else
        u(31 downto 24) := C_OP_TRAP;
      end if;
      if (i / 4) mod 2 = 1 then u(C_F_S) := '1'; end if;
      if (i / 2) mod 2 = 1 then u(C_F_Z) := '1'; end if;
      if i mod 2 = 1 then u(C_F_G) := '1'; end if;
      n   := unit_count(u);
      t(i).en  := (others => '0');
      for k in 1 to 6 loop
        t(i).sel(k) := (others => '0');
        if i >= 16 then
          if k = 1 and u(C_F_R) = '1' then
            t(i).sel(k)(0) := '1';
          elsif k = 1 + f_b2n(u(C_F_R) = '1') and G_HW_SETUP then
            t(i).sel(k)(1) := '1';
            t(i).sel(k)(C_SLOT_S) := '1';
          elsif k < n then
            if u(C_F_Z) = '1' and G_ZBUFFER then
              t(i).sel(k)(f_slot_z(G_HW_SETUP)) := '1';
            end if;
            if u(C_F_G) = '1' and G_GOURAUD then
              t(i).sel(k)(f_slot_g(G_HW_SETUP, G_ZBUFFER) + 2 downto f_slot_g(G_HW_SETUP, G_ZBUFFER)) := "111";
            end if;
          end if;
        else
          s := f_unit_slot(u, k, G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
          if k < n and s >= 1 then
            t(i).sel(k)(s) := '1';
          end if;
        end if;
        if k = n - 1 then
          t(i).en(k) := '1';
        end if;
      end loop;
    end loop;
    return t;
  end function f_tab;
  constant C_TAB : tab_t := f_tab;
  signal drop_r    : std_logic := '0';                          -- drop the entry (rules of the options)
  signal u_old     : std_logic := '0';                          -- G_LINE_SKIP: u_q is of a line before sk_n
  signal old_r     : std_logic := '0';                          -- drop_r because of u_old (no unsup_o)
  -- G_PACK_TRI: u_q is unit 0 of a PTRI (with u_q, from the FIFO output), the
  -- entry in work is a PTRI, and its values of the units before: words 2 and
  -- 3 of unit 0, the raster unit, the color of vertex 1
  signal u_p       : std_logic := '0';
  signal pk_r      : std_logic := '0';
  signal u_flat, pk_flat : std_logic := '0';
  signal pk_x0 : std_logic_vector(15 downto 0) := (others => '0');
  signal pk_c0, pk_c1 : std_logic_vector(23 downto 0) := (others => '0');
  signal pk_v0     : std_logic_vector(31 downto 0) := (others => '0');
  signal pk_rc, pk_ro : std_logic_vector(23 downto 0) := (others => '0');
  signal ram_d     : std_logic_vector(C_EW-1 downto 0);         -- the unit for each slot
  signal unsup_r   : unsigned(31 downto 0) := (others => '0');
  function to_sl(b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function to_sl;

  -- the bits of the slots that have a function (sgpu_list_pkg); the other
  -- bits are 0 (constant registers, no logic)
  function slot_mask return ent_t is
    variable mask : ent_t := f_slot_mask(G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
  begin
    if G_BLEND_FULL then
      -- TRAP: factor code in the first continuation word, bits 11:5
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
    if G_POLY_OFFSET and G_HW_SETUP and G_ZBUFFER then
      mask(f_slot_z(true)*C_UNIT_BITS+23 downto f_slot_z(true)*C_UNIT_BITS) := (others => '1');
    end if;
    return mask;
  end function slot_mask;
  constant C_MASK : ent_t := slot_mask;

  -- unit u in slot i: the bits of the mask (thus slot 0 has only the flags
  -- of the configuration)
  function slotv(u : unit_t; i : natural) return unit_t is
  begin
    return u and C_MASK(i*C_UNIT_BITS+C_UNIT_BITS-1 downto i*C_UNIT_BITS);
  end function slotv;

  -- bits lo .. C_UNIT_BITS-1 of slot i in the mask
  function f_bits(i, lo : natural) return natural is
    variable n : natural := 0;
  begin
    for b in lo to C_UNIT_BITS-1 loop
      if C_MASK(i*C_UNIT_BITS + b) = '1' then
        n := n + 1;
      end if;
    end loop;
    return n;
  end function f_bits;

  signal entries_r : unsigned(31 downto 0) := (others => '0');
  signal bursts_r  : unsigned(31 downto 0) := (others => '0');
  signal rerr_r    : unsigned(15 downto 0) := (others => '0');

  signal ar_fire   : std_logic;
  signal f_valid   : std_logic;

begin

  assert not G_PACK_FLAT or G_PACK_TRI report "G_PACK_FLAT requires G_PACK_TRI" severity failure;
  assert G_DATA_W = 32 or G_DATA_W = 64 or G_DATA_W = 128
    report "sgpu_list_fetch: G_DATA_W must be 32, 64 or 128" severity failure;
  assert G_BURST >= C_BPE and G_BURST <= 256
    report "sgpu_list_fetch: G_BURST is out of range" severity failure;

  ar_fire <= ar_v and m_arready_i;

  proc : process(clk_i)
    variable v_open   : natural range 0 to G_MAX_OUT + 1;
    variable v_drop   : natural range 0 to G_MAX_OUT;
    variable v_credit : integer;
    variable room     : natural;
    variable ent      : natural;
    variable e        : unit_t;
    variable base     : addr_t;
  begin
    if rising_edge(clk_i) then
      swap_r  <= '0';
      d_wr    <= '0';
      end_req <= '0';
      end_wr  <= end_req;

      v_open   := open_b;
      v_drop   := drop_b;
      v_credit := credit;

      -- address channel: accepted burst
      if ar_fire = '1' then
        ar_v     <= '0';
        v_open   := v_open + 1;
        bursts_r <= bursts_r + 1;
      end if;

      -- data channel (rready = 1)
      if m_rvalid_i = '1' then
        if m_rresp_i /= "00" then
          rerr_r <= rerr_r + 1;
        end if;
        if v_drop = 0 then
          e := asm;
          e((beat+1)*G_DATA_W-1 downto beat*G_DATA_W) := m_rdata_i;
          asm <= e;
          if beat = C_BPE-1 then
            beat     <= 0;
            v_credit := v_credit - 1;
            if ended = '0' then
              d_wr  <= '1';
              d_ent <= e;
              left  <= left - 1;
              if e(31 downto 24) = C_OP_END then
                ended   <= '1';
                stop_rd <= '1';
              elsif unlim = '0' and left = 1 then
                ended   <= '1';
                stop_rd <= '1';
                end_req <= '1';          -- add an END entry
              end if;
            end if;
          else
            beat <= beat + 1;
          end if;
        end if;
        if m_rlast_i = '1' then
          v_open := v_open - 1;
          if v_drop > 0 then
            v_drop := v_drop - 1;
          end if;
        end if;
      end if;

      -- next burst: reserve the FIFO space now (credit). The space, the
      -- length and the open bursts are registered values; the clock after a
      -- start or a frame (cool) gives them the time to include it.
      cool <= '0';
      if ar_v = '0' and cool = '0' and frame_i = '0' and jp_hold = '0' and stop_rd = '0' and ended = '0'
         and open_b < G_MAX_OUT and ent_r > 0 and ent_r <= space_r then
        ar_v     <= '1';
        cool     <= '1';
        ar_addr  <= rd_addr;
        ar_len   <= to_unsigned(ent_r * C_BPE - 1, 8);
        rd_addr  <= rd_addr + to_unsigned(ent_r * C_BPE * C_BYTES, G_ADDR_W);
        remain   <= remain - ent_r;
        v_credit := v_credit + ent_r;
        if unlim = '0' and remain = ent_r then
          stop_rd <= '1';
        end if;
      end if;
      space_r <= G_DEPTH - 2 - f_level - credit;
      -- entries up to the burst boundary, not more than the rest of the list
      room := (C_BOUND - to_integer(rd_addr(C_BOUND_B-1 downto 0))) / (C_BPE * C_BYTES);
      ent  := room;
      if unlim = '0' and remain < room then
        ent := to_integer(remain(f_clog2(C_EPB+1)-1 downto 0));
      end if;
      ent_r <= ent;

      -- frame start: the active list again, discard the open bursts
      if frame_i = '1' then
        base := active;
        if pend = '1' and keep_i = '0' then
          base   := next_a;
          active <= next_a;
          act_v  <= '1';
          pend   <= '0';
          swap_r <= '1';
          act_t  <= pend_t;
          act_b  <= act_b xor pend_t;
        end if;
        rd_addr  <= base(G_ADDR_W-1 downto 4) & "0000";
        remain   <= list_max_i;
        left     <= list_max_i;
        unlim    <= '1' when list_max_i = 0 else '0';
        cool     <= '1';
        stop_rd  <= '0';
        ended    <= '0';
        beat     <= 0;
        d_wr     <= '0';
        end_req  <= '0';
        end_wr   <= '0';
        v_credit := 0;
        if pend = '0' and act_v = '0' then
          -- no list: an empty list
          stop_rd <= '1';
          ended   <= '1';
          end_req <= '1';
        end if;
        -- an address that is not yet accepted is also a burst to discard
        if ar_v = '1' and ar_fire = '0' then
          v_drop := v_open + 1;
        else
          v_drop := v_open;
        end if;
      elsif G_LINE_SKIP and jgo = '1' then
        -- jump: as a frame start, at the first entry of line sk_n. The END entry is not requested yet
        -- (it is not before tgt), thus stop_rd = 0 and ended = 0. There is no list_max_i.
        rd_addr  <= tgt;
        cool     <= '1';
        beat     <= 0;
        d_wr     <= '0';
        v_credit := 0;
        if ar_v = '1' and ar_fire = '0' then
          v_drop := v_open + 1;
        else
          v_drop := v_open;
        end if;
      end if;

      if commit_i = '1' then
        next_a <= list_next_i;
        pend   <= '1';
        pend_t <= commit_tab_i;
      end if;

      if f_wr = '1' then
        entries_r <= entries_r + 1;
      end if;
      if clear_i = '1' then
        entries_r <= (others => '0');
        bursts_r  <= (others => '0');
        rerr_r    <= (others => '0');
      end if;

      open_b <= v_open;
      drop_b <= v_drop;
      credit <= v_credit;

      if rst_i = '1' then
        active  <= (others => '0');
        pend    <= '0';
        ar_v    <= '0';
        open_b  <= 0;
        drop_b  <= 0;
        credit  <= 0;
        act_v   <= '0';
        act_t   <= '0';
        pend_t  <= '0';
        stop_rd <= '1';                 -- no list before the first commit:
        ended   <= '1';                 -- an END entry in the FIFO
        beat    <= 0;
        d_wr    <= '0';
        end_req <= '1';
        end_wr  <= '0';
      end if;
    end if;
  end process proc;

  -- the FIFO runs empty soon. Not at the end of the list or without a list (stop_rd): no more data come then
  low_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      low_o <= '0';
      if f_level < G_DEPTH / 4 and stop_rd = '0' then
        low_o <= '1';
      end if;
    end if;
  end process low_p;

  -----------------------------------------------------------------------------
  -- G_LINE_SKIP: the line table and the steps of a jump. jp(1): address, jp(2): read register, jp(3): output
  -- register, jp(4): tgt = list + start, jp(5): compare with rd_addr. No burst starts from jp(1) on, thus rd_addr is
  -- stable for the compare.
  -----------------------------------------------------------------------------
  restart <= frame_i or jgo;
  skip_g : if G_LINE_SKIP generate
    signal lt      : lt_t;
    signal lt_q0   : unsigned(G_LT_BITS-1 downto 0) := (others => '0');
    attribute ram_style : string;
    attribute ram_style of lt : signal is "block";
  begin
    jp_hold <= '1' when jp /= "00000" or jgo = '1' else '0';
    lt_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if lt_we_i = '1' then
          lt(to_integer(not act_b & lt_line_i(C_LB-1 downto 0))) <= lt_start_i;
        end if;
        lt_q0 <= lt(to_integer(lt_a));
        lt_q  <= lt_q0;
      end if;
    end process lt_p;

    jump_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        skip_d <= skip_i;
        jp     <= '0' & jp(1 to 4);
        jgo    <= '0';
        if skip_i = '1' and skip_d = '0' then
          sk_v <= '1';
          sk_n <= skip_next_i;
          lt_a <= act_b & skip_next_i(C_LB-1 downto 0);
          if act_t = '1' and unlim = '1' and skip_next_i < G_LINES then
            jp(1) <= '1';
          end if;
        end if;
        tgt <= active(G_ADDR_W-1 downto 4) & "0000";
        tgt(G_ADDR_W-1 downto 4) <= active(G_ADDR_W-1 downto 4) + lt_q;
        if jp(5) = '1' and tgt > rd_addr then
          jgo <= '1';
        end if;
        if frame_i = '1' or rst_i = '1' then
          jp   <= (others => '0');
          jgo  <= '0';
          sk_v <= '0';
        end if;
      end if;
    end process jump_p;
  else generate
    jp_hold <= '0';
  end generate skip_g;

  f_wr <= d_wr or end_wr;
  f_d  <= (others => '0') when end_wr = '1' else d_ent;

  fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => C_UNIT_BITS, G_DEPTH => G_DEPTH)
    port map (
      clk_i => clk_i, rst_i => rst_i, clr_i => restart,
      wr_i => f_wr, d_i => f_d, full_o => open,
      rd_i => f_rd, valid_o => f_valid, q_o => f_q, level_o => f_level);

  -----------------------------------------------------------------------------
  -- entry assembler: writes each unit of an entry into its slot of the output
  -- buffer (one unit in each clock). The output buffer has 2 entries (e_0,
  -- e_1) and a head pointer (hp): n_entry_o is the entry hp. Unit 0 of an
  -- entry goes into the free entry after the head (tail, from registered
  -- values only), as a tentative entry (t_r: not visible to the walker) if
  -- more units follow. The units after it go into the same entry (w_r)
  -- without a check of room, and the last unit makes it valid. A bad unit
  -- removes it. The entry in work is always the last entry in the buffer. A
  -- 1-unit entry is valid at once. Only unit 0 needs room (registered),
  -- thus the rate is the same as with an assembler register before the
  -- buffer, or better. The END entry stays in the FIFO and in the output.
  -- n_rd_i changes only hp and the valid flags, and frame_i only the
  -- control, thus neither goes to the enables of the data registers
  -- (timing). The data registers have no reset and no clear: the slots
  -- that an entry does not write have no defined value.
  -----------------------------------------------------------------------------
  room <= not (b_v(0) and b_v(1));
  look <= '1' when u_v = '1' and restart = '0' and (part_v = '1' or room = '1') else '0';
  -- the same without frame_i: frame_i clears the control at the end of asm_p
  look_d <= '1' when u_v = '1' and (part_v = '1' or room = '1') else '0';
  -- the free entry for unit 0: after the head if the head is valid
  tail <= not hp when b_v(to_integer(unsigned'("" & hp))) = '1' else hp;

  asm_p : process(clk_i)
    variable ld   : boolean;                  -- unit 0 into the entry tail
    variable tl   : std_logic;                -- the loaded entry is tentative
    variable cm   : boolean;                  -- the entry in work is valid
    variable dc   : boolean;                  -- remove the entry in work
    variable op   : std_logic_vector(7 downto 0);
    variable f    : std_logic_vector(7 downto 0);
    variable n    : positive;
    variable v, t : std_logic_vector(0 to 1);
    variable ti   : natural range 0 to C_TABN-1;
    variable h, w, tli : natural range 0 to 1;
  begin
    if rising_edge(clk_i) then
      ld   := false;
      tl   := '0';
      cm   := false;
      dc   := false;
      op   := u_q(31 downto 24);
      h    := to_integer(unsigned'("" & hp));
      w    := to_integer(unsigned'("" & w_r));
      tli  := to_integer(unsigned'("" & tail));
      if look_d = '1' then
        if part_v = '1' then
          if op /= C_OP_CONT then
            -- bad unit: drop the entry, the next clock takes this unit as unit 0
            part_v <= '0';
            dc     := drop_r = '0';
          else
            -- the unit goes into its slot (or it is skipped, ram_wp); sel_r(1) comes from the
            -- flags of the list (the entry has only the flags of the options)
            if end_r(1) = '1' then
              part_v <= '0';
              if drop_r = '1' then
                if frame_i = '0' and old_r = '0' then
                  unsup_r <= unsup_r + 1;
                end if;
              else
                cm := true;
              end if;
            else
              sel_r <= sel_r(2 to 6) & sel_r(6);
              end_r <= end_r(2 to 6) & '0';
            end if;
          end if;
        else
          -- unit 0
          n := unit_count(u_q);
          if G_PACK_FLAT and u_flat = '1' then
            n := 2 + f_b2n(u_q(C_F_R) = '1');
          elsif not G_PACK_TRI and op = C_OP_PTRI then
            n := 1;
          end if;
          f := u_q(23 downto 16);
          if n = 1 then
            ld := true;              -- RECT, END (stays in u_q) or an unknown op
          else
            part_v <= '1';
            -- the slot of each unit and the last unit (C_TAB)
            ti := to_integer(unsigned'(to_sl(op = C_OP_TRI) & f(C_F_S - 16) & f(C_F_Z - 16) & f(C_F_G - 16)));
            if G_PACK_FLAT and u_flat = '1' then
              -- The no-Z PTRI has the same length and the same optional
              -- raster unit. The last beat pair also fills the Z slot.
              ti := 16 + 4*f_b2n(u_q(C_F_R) = '1');
            elsif G_PACK_TRI and u_p = '1' then
              ti := 16 + ti mod 8;
            end if;
            sel_r  <= C_TAB(ti).sel;
            end_r  <= C_TAB(ti).en;
            if G_PACK_FLAT and G_ZBUFFER and u_flat = '1' then
              sel_r(n-1)(f_slot_z(G_HW_SETUP)) <= '1';
            end if;
            drop_r <= '0';
            old_r  <= u_old;
            if u_old = '1' then
              drop_r <= '1';         -- G_LINE_SKIP: the walker does not need this line
            elsif (op = C_OP_TRAP and f(C_F_S - 16) = '1' and not G_HW_SETUP)
               or ((op = C_OP_TRI or (G_PACK_TRI and u_p = '1')) and (not G_HW_SETUP or (f(C_F_Z - 16) = '1' and not G_ZBUFFER)
                                      or (f(C_F_G - 16) = '1' and not G_GOURAUD))) then
              drop_r <= '1';
            else
              ld := true;
              tl := '1';
            end if;
          end if;
        end if;
      end if;
      -- data: unit 0 into the entry tail, the other units into the entry w_r (LUTRAM: ram_g)
      if ld then
        e_k(tli) <= slotv(u_q, 0)(C_FK-1 downto 0);
        if G_PACK_TRI and u_p = '1' then
          -- unit 0 of the TRI: the op, no flag C_F_R
          e_k(tli)(31 downto 24) <= C_OP_TRI;
          e_k(tli)(C_F_R)        <= '0';
          if G_PACK_FLAT and u_flat = '1' then
            e_k(tli)(47 downto 32) <= (others => '0');
          end if;
        end if;
        w_r <= tail;
      end if;
      -- flags: the walker takes the head (n_rd_i, valid and not tentative)
      v := b_v;
      t := b_t;
      if n_rd_i = '1' and b_v(h) = '1' and b_t(h) = '0' then
        v(h) := '0';
        hp   <= not hp;
      end if;
      if cm then
        t(w) := '0';
      end if;
      if dc then
        v(w) := '0';
      end if;
      if ld then
        v(tli) := '1';
        t(tli) := tl;
      end if;
      b_v <= v;
      b_t <= t;
      -- head unit register
      if f_rd = '1' then
        u_v <= '1';
        u_q <= f_q;
        u_flat <= to_sl(G_PACK_FLAT and flat_tag(f_q(31 downto 0), C_OP_PFLAT));
        u_p <= to_sl((G_PACK_TRI and f_q(31 downto 24) = C_OP_PTRI) or
                     (G_PACK_FLAT and flat_tag(f_q(31 downto 0), C_OP_PFLAT)));
        u_old <= to_sl(G_LINE_SKIP and sk_v = '1' and unsigned(f_q(C_COORD_BITS-1 downto 0)) < sk_n);
      elsif cons = '1' then
        u_v <= '0';
      end if;
      if clear_i = '1' then
        unsup_r <= (others => '0');
      end if;
      -- G_PACK_TRI: the values of a PTRI that a later unit needs
      if G_PACK_TRI and look_d = '1' then
        if part_v = '0' then
          pk_r  <= u_p;
          pk_flat <= u_flat;
          pk_x0 <= u_q(47 downto 32);
          pk_c0 <= u_q(64+23 downto 64);
          pk_v0 <= u_q(127 downto 96);
          pk_rc <= (others => '0');
          pk_ro <= (others => '0');
        elsif sel_r(1)(0) = '1' then
          pk_rc <= u_q(23 downto 0);
          pk_ro <= u_q(32+23 downto 32);
        elsif sel_r(1)(1) = '1' then
          pk_c1 <= u_q(64+27 downto 64+18) & u_q(32+31 downto 32+18);
        end if;
      end if;
      if frame_i = '1' or rst_i = '1' then
        pk_flat <= '0';
        b_v    <= "00";
        part_v <= '0';
        u_v    <= '0';
      elsif G_LINE_SKIP and jgo = '1' then
        -- the valid entries stay (the walker removes them), the entry in work does not
        pk_flat <= '0';
        b_v    <= v and not t;
        part_v <= '0';
        u_v    <= '0';
      end if;
    end if;
  end process asm_p;

  -- the assembler takes the head unit: all units except END as unit 0; a unit
  -- that is not CONT after unit 0 stays (it is unit 0 of the next entry)
  cons <= '1' when look = '1'
                   and ((part_v = '0' and u_q(31 downto 24) /= C_OP_END)
                        or (part_v = '1' and u_q(31 downto 24) = C_OP_CONT)) else '0';
  -- the head register takes the next unit when it is empty or taken
  f_rd <= '1' when f_valid = '1' and restart = '0' and (u_v = '0' or cons = '1') else '0';

  n_valid_o <= b_v(1) and not b_t(1) when hp = '1' else b_v(0) and not b_t(0);
  n_entry_o(C_FK-1 downto 0) <= e_k(1) when hp = '1' else e_k(0);

  -- the other bits of the two entries: one LUTRAM for each slot (write: the enable and the entry of asm_p,
  -- as combinational signals)
  ram_wp : process(all)
  begin
    ram_we <= (others => '0');
    if look_d = '1' then
      if part_v = '1' then
        if u_q(31 downto 24) = C_OP_CONT and drop_r = '0' then
          ram_we <= sel_r(1);
        end if;
      else
        ram_we(0) <= '1';              -- without ld (a dropped entry), the entry stays invalid
      end if;
    end if;
  end process ram_wp;

  -- the unit u_q for each slot. G_PACK_TRI: a PTRI gives the slots of its TRI. Its fields are at the places of the
  -- slots where this is possible: y1, x2, y2 (slot 2), z (Z slot), word 3 of unit 0 (raster unit)
  ram_dp : process(all)
    variable d : ent_t;
    variable v : unit_t;

    function sx(c : std_logic_vector(17 downto 0)) return std_logic_vector is
    begin
      return std_logic_vector(resize(signed(c), 32));
    end function sx;
  begin
    for i in 0 to C_SLOTS-1 loop
      d((i+1)*C_UNIT_BITS-1 downto i*C_UNIT_BITS) := u_q;
    end loop;
    if G_PACK_TRI then
      if u_p = '1' then
        d(127 downto 96) := (others => '0');       -- no raster unit: it writes slot 0 again
      end if;
      if pk_r = '1' then
        v := sx(u_q(17 downto 0)) & sx(u_q(21 downto 18) & pk_v0(31 downto 18)) & sx(pk_v0(17 downto 0))
             & C_OP_CONT & pk_rc;
        d(2*C_UNIT_BITS-1 downto C_UNIT_BITS) := v;
        if G_HW_SETUP then
          -- word 0 (switch line and side of a TRAP) has no function in a TRI: no logic for it
          v := sx(u_q(96+17 downto 96)) & sx(u_q(64+17 downto 64)) & sx(u_q(32+17 downto 32)) & u_q(31 downto 0);
          d((C_SLOT_S+1)*C_UNIT_BITS-1 downto C_SLOT_S*C_UNIT_BITS) := v;
          if G_PACK_FLAT and pk_flat = '1' then
            -- Restore TRI slots 1 and 2. Z stays in words 1..3 of
            -- the final CONT; pk_ro supplies the polygon offset below.
            v := flat_restore(pk_x0, pk_v0(25 downto 16))
                 & std_logic_vector(resize(signed(pk_v0(15 downto 0)),32))
                 & std_logic_vector(resize(signed(pk_x0),32)) & C_OP_CONT & pk_rc;
            d(2*C_UNIT_BITS-1 downto C_UNIT_BITS) := v;
            v := flat_restore(pk_v0(15 downto 0), u_q(23 downto 14))
                 & flat_restore(pk_x0, u_q(13 downto 4))
                 & flat_restore(pk_v0(15 downto 0), u_q(3 downto 0) & pk_v0(31 downto 26))
                 & C_OP_CONT & x"000000";
            d((C_SLOT_S+1)*C_UNIT_BITS-1 downto C_SLOT_S*C_UNIT_BITS) := v;
          end if;
        end if;
        if G_ZBUFFER then
          d(f_slot_z(G_HW_SETUP)*C_UNIT_BITS+23 downto f_slot_z(G_HW_SETUP)*C_UNIT_BITS) := pk_ro;
        end if;
        if G_GOURAUD then
          -- only bits 7:0 of a color value have a function
          for k in 0 to 2 loop
            v := u_q;
            v(32+7 downto 32) := pk_c0(23-8*k downto 16-8*k);
            v(64+7 downto 64) := pk_c1(23-8*k downto 16-8*k);
            v(96+7 downto 96) := u_q(23-8*k downto 16-8*k);
            d((f_slot_g(G_HW_SETUP, G_ZBUFFER)+k+1)*C_UNIT_BITS-1 downto
              (f_slot_g(G_HW_SETUP, G_ZBUFFER)+k)*C_UNIT_BITS) := v;
          end loop;
        end if;
      end if;
    end if;
    ram_d <= d;
  end process ram_dp;

  ram_g : for i in 0 to C_SLOTS-1 generate
    constant C_LO : natural := C_FK * boolean'pos(i = 0);
    constant C_N  : natural := f_bits(i, C_LO);
    type ram_t is array (0 to 3) of std_logic_vector(C_N-1 downto 0);
    signal ram : ram_t;
    attribute ram_style : string;
    attribute ram_style of ram : signal is "distributed";
    signal wa, ra : unsigned(1 downto 0);
    signal d, q : std_logic_vector(C_N-1 downto 0);
    signal o    : std_logic_vector(C_UNIT_BITS-1 downto 0);
  begin
    wa <= "0" & tail when i = 0 and not (G_PACK_TRI and part_v = '1') else "0" & w_r;
    ra <= "0" & hp;
    q  <= ram(to_integer(ra));
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if ram_we(i) = '1' then
          ram(to_integer(wa)) <= d;
        end if;
      end if;
    end process;
    -- only the bits of the mask
    process(all)
      variable k : natural;
    begin
      k := 0;
      o <= (others => '0');
      for b in C_LO to C_UNIT_BITS-1 loop
        if C_MASK(i*C_UNIT_BITS + b) = '1' then
          d(k) <= ram_d(i*C_UNIT_BITS + b);
          o(b) <= q(k);
          k := k + 1;
        end if;
      end loop;
    end process;
    n_entry_o(i*C_UNIT_BITS+C_UNIT_BITS-1 downto i*C_UNIT_BITS+C_LO) <= o(C_UNIT_BITS-1 downto C_LO);
  end generate ram_g;

  m_araddr_o  <= std_logic_vector(ar_addr);
  m_arlen_o   <= std_logic_vector(ar_len);
  m_arsize_o  <= C_SIZE;
  m_arburst_o <= "01";
  m_arcache_o <= "0011";
  m_arprot_o  <= "000";
  m_arvalid_o <= ar_v;
  m_rready_o  <= '1';

  list_active_o <= active;
  pending_o     <= pend;
  swap_o        <= swap_r;
  entries_o     <= entries_r;
  bursts_o      <= bursts_r;
  rerr_o        <= rerr_r;
  unsup_o       <= unsup_r;

end architecture rtl;
