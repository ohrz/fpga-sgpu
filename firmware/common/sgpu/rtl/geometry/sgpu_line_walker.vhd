-------------------------------------------------------------------------------
-- Title      : Line walker with the active object list
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_line_walker.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The line walker (doc/ARCHITECTURE.md sections 7.3
--   and 7.4). For each
--   line event (line n, bank b), it does these steps:
--     1  It reads the active array (the objects of the lines before) and the
--        new entries of the list with y0 <= n (port n_*, from the list
--        fetcher, in list order). It merges the two streams by the order
--        field (for the same order, the active object first). Thus the draw
--        order of sgpu_list.h stays without a sort.
--     2  For each object that covers line n, it sends one span (x0, x1
--        clipped to the line width, color) to the fill unit.
--        RECT: [x0, x1). TRAP: [ceil(L / 2^16), ceil(R / 2^16)) with the
--        edge values L, R of line n (sgpu_list_pkg).
--     3  It writes each object with y1 > n + 1 into the other array. If the
--        array is full, it drops the object (counter drop_o). For a TRAP,
--        the written object has the edge values of line n + 1 (L + dxl,
--        R + dxr): the edge walk (DDA). Thus each walk advances the
--        edges by one line. A line without a walk (a line event that is
--        missing or was dropped because the walker was late) gets a walk
--        without spans and without done before the next line starts (from
--        line 0 in a new frame). Thus the merge, the edge walk and the edge
--        switch see each line of the frame.
--     4  When the fill unit is idle, it sends done (n, b).
--   The rate is one object in each clock, if the fill unit and the list
--   fetcher keep up. The walker stops when the head of the new entries is
--   not available (n_valid_i = 0): an entry that comes later can have a
--   lower order. The list fetcher keeps the entry C_OP_END at the head at
--   the end of the list.
--
--   Frame start: the first line event of a frame (line 0, or a line number
--   less than the line number of the last event, doc/ARCHITECTURE.md section
--   8.1) clears the active list and gives frame_o for one clock. The list
--   fetcher then starts the list again and removes its old entries. Contract
--   of the list fetcher: in the clock after frame_o, n_valid_i is 0 until the
--   head is the first entry of the list (the walker merges in that clock).
--   At the end of the list, the entry C_OP_END stays at the head with
--   n_valid_i = 1. A line with n_valid_i = 0 waits; a late fetcher thus
--   causes a late line, not a wrong line.
--
--   Array full: the merge is in draw order, thus the walker drops the
--   objects after the first G_MAX_ACTIVE objects in draw order (the top
--   objects). drop_o counts each drop for each line.
--
--   G_LATE_LIMIT (needs G_FOUR_LINES, doc/ARCHITECTURE.md section 16.4): a
--   full array needs almost the time of a line, also for a walk without
--   spans. Thus a walker that is late stays late while the array is full,
--   and the lines have no overlay. With limit_i > 0, the array takes only
--   the first limit_i objects in draw order if the walker is late:
--     - a line abort or a walk without spans (skip_r) sets the late state,
--     - a line that starts with all 3 line events left clears it,
--     - the limit works only after a drop in the same frame, thus a frame
--       that never fills the array does not change.
--   The limit is constant during a walk. limit_i = 0: no limit.
--
--   G_LINE_SKIP: the new entries of a line are in draw order. Thus after the
--   first drop of a full array, the walker would drop each new entry of the
--   line that follows. With skip_en_i = 1 the walker then takes no more new
--   objects in this line: it removes them (one in each clock) until the first
--   entry of the next line is at the port, and it completes the active list
--   in parallel. skip_o = 1 during this time, skip_next_o is the next line:
--   the list fetcher can jump to the first entry of that line. The objects
--   that the walker removes lose only the span of this line, because the
--   array did not keep them before too. drop_o does not count them.
--   late_skip_i = 1 adds a second condition: the walk has no spans (an aborted
--   line after its abort, or a line that nobody shows), and the walker waits
--   for the list fetcher or the setup. This wait is the reason that the
--   lines after it have no overlay too. The new objects of the line that
--   are not at the port at this time are lost, also for the lines below.
--   Not in line 0: large objects start there.
--
--   G_STRIPS (needs G_SCISSOR and G_FOUR_LINES, write-back mode only): the
--   upper two bits of the line number are the code of the strip: 0 the full
--   width, 1 the first vertical strip of strip_w_i * 32 pixels, then 2 and 3
--   in turn. The strips of a picture come
--   one after the other, each as a frame of its own with the same list
--   (frame_keep_o = 1 from the second strip: no list change). Each span is
--   clipped to the strip. win_lo_o and win_hi_o go to the triangle setup,
--   which drops the triangles that are outside of the strip. Thus the active
--   list has only the objects of the strip.
--
--   late_o (G_STRIPS): lines that would be late in the direct mode, also when
--   the lines have no deadline (write-back). A model of the four line queue:
--   lag = max(lag - line_clks_i, 0) + clocks of the line, late if lag is 3
--   lines or more, 0 at the start of a frame. The driver uses it to find out
--   if the direct mode is possible again.
--
--   Line abort: a line event before done stops the spans of the line
--   (f_flush_o, abort_o increments). When the fill unit is idle after the
--   flush, the walker sends done for the late line: the pixel engine shows
--   the part of the line that the fill unit completed (partial line, user
--   doc/ARCHITECTURE.md section 16.4). The done must
--   arrive before the start of the late line, thus within the horizontal
--   blank (at 720p about 700 fill clocks; the flush takes a few clocks). The
--   walker then completes the merge of the line without spans, so the active
--   list stays correct, and starts the new line after it.
--
--   Pipeline: merge -> P (y test, edge values ceil and DDA add) -> Q (clip
--   and span test, write of the active array) -> R (span FIFO write).
--   C_OP_RECT and C_OP_TRAP are objects. Entries with other op values are
--   dropped.
--
--   Active array word: only the fields that the walker uses (order, y1,
--   color, xl, dxl, xr, dxr, the flags of the options, the switch fields
--   and the planes: 189 bits with all options off, 655 bits with all
--   options on). A RECT goes into the word as a TRAP with xl = x0 * 2^16,
--   xr = x1 * 2^16 and dxl = dxr = 0 (the same span on each line), thus
--   stage P has one path for both. The write of the active array takes
--   the register of stage Q directly.
--
--   options (doc/ARCHITECTURE.md sections 7.5 and 13.6 to 13.8): n_entry_i
--   has the slots of the list fetcher (sgpu_list_pkg, f_units). The walker
--   keeps only the used fields of the slots in the active array (189 bits
--   for units 0 and 1, 1 bit for each flag of an option, 78 bits for the
--   switch unit, 96 bits for each plane unit).
--   G_HW_SETUP: a TRAP with the flag S changes the edge of the side (0 left,
--   1 right) on line ym: the edge gets x3, its change gets dx3 (stage P,
--   the same as sgpu_ref.c draw_trap). The next lines then add dx3.
--   G_ZBUFFER, G_GOURAUD: for a TRAP with the flag Z or G, three more stages
--   after stage R calculate the plane values at the first pixel xw of the
--   start word of the span (x0 rounded down to a multiple of G_FILL_W):
--     S  products px * xw and py * n (low 32 bits, DSP)
--     T  register of the products
--     U  p0 + py * n + px * xw (32-bit wrap) -> span FIFO
--   The span then has the flags z, zw, g, the plane values (f_p_o: Z, R, G,
--   B from the low bits) and the changes px (f_dp_o). The flags of an option
--   that is off are 0 (the TRAP has a flat color and no Z test). f_p_o and
--   f_dp_o come from a LUT RAM FIFO without an output register (the fill
--   unit takes them into registers in each clock); the other span fields
--   are registers.
--   f_lend_o: one clock after the walker completed a line (the fill unit is
--   idle), also after an abort. The fill unit then changes its Z line.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;
use work.sgpu_list_pkg.all;

entity sgpu_line_walker is
  generic (
    G_MAX_WIDTH  : positive := 1280;
    G_X_BITS     : positive := 13;
    G_MAX_ACTIVE : positive := 128;
    G_SPAN_DEPTH : positive := 16;
    -- options (sgpu_core)
    G_FILL_W     : positive := 4;
    G_HW_SETUP   : boolean  := false;
    G_ZBUFFER    : boolean  := false;
    G_GOURAUD    : boolean  := false;
    G_PLANE_POOL : natural  := 0; -- entries per plane type and bank; zero keeps dense storage
    G_GOURAUD_POOL : natural := 0; -- optional override for the Gouraud stream
    G_BLEND_FULL : boolean := false;
    G_ZFUNC : boolean := false;
    G_FOUR_LINES : boolean := false;
    G_COLOR_MASK : boolean := false;
    G_LOGIC_OP : boolean := false;
    G_SCISSOR : boolean := false;
    G_STENCIL : boolean := false;
    G_TEXTURE : boolean := false;  -- D3: TRAP continuation bit 12 (textured span)
    G_LATE_LIMIT : boolean := false; -- limit_i objects while the walker is late (needs G_FOUR_LINES)
    G_LINE_SKIP : boolean := false; -- after a drop, no more new entries of the line (skip_o to the list fetcher)
    G_LANE_HAZ : boolean := false; -- f_fmask_o (sgpu_fill_unit G_LANE_HAZ)
    G_FAST_CLEAR : boolean := false; -- f_full_o (sgpu_fill_unit G_FAST_CLEAR)
    G_STRIPS   : boolean := false  -- ev_line_i has the strip in the upper two bits
    );
  port (
    clk_i        : in  std_logic;
    rst_i        : in  std_logic;
    -- line events of the pixel side
    ev_i         : in  std_logic;
    ev_line_i    : in  unsigned(G_X_BITS-1 downto 0);
    ev_bank_i    : in  std_logic;
    width_i      : in  unsigned(G_X_BITS-1 downto 0);
    done_o       : out std_logic;
    done_line_o  : out unsigned(G_X_BITS-1 downto 0);
    done_bank_o  : out std_logic;
    -- new entries (list fetcher)
    frame_o      : out std_logic;
    n_valid_i    : in  std_logic;
    n_entry_i    : in  std_logic_vector(C_UNIT_BITS*f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD)-1 downto 0);
    n_rd_o       : out std_logic;
    -- fill unit
    f_valid_o    : out std_logic;
    f_ready_i    : in  std_logic;
    f_x0_o       : out unsigned(G_X_BITS-1 downto 0);
    f_x1_o       : out unsigned(G_X_BITS-1 downto 0);
    f_color_o    : out argb_t;
    f_bank_o     : out std_logic;
    f_flush_o    : out std_logic;
    f_idle_i     : in  std_logic;
    f_z_o        : out std_logic;
    f_zw_o       : out std_logic;
    f_g_o        : out std_logic;
    f_p_o        : out std_logic_vector(127 downto 0);
    f_dp_o       : out std_logic_vector(127 downto 0);
    f_lend_o     : out std_logic;
    -- counters
    clear_i      : in  std_logic;
    abort_o      : out unsigned(31 downto 0);
    max_clks_o   : out unsigned(15 downto 0);
    spans_o      : out unsigned(31 downto 0);
    drop_o       : out unsigned(31 downto 0);
    active_max_o : out unsigned(15 downto 0);
    f_blend_code_o : out blend_code_t := (others => '0');
    ev_bank_hi_i : in std_logic := '0';
    done_bank_hi_o, f_bank_hi_o : out std_logic := '0';
    done_ready_i : in std_logic := '1';
    f_zfunc_o : out unsigned(2 downto 0) := (others => '0');
    f_preserve_o : out std_logic_vector(3 downto 0) := (others => '0');
    f_logic_o : out std_logic_vector(4 downto 0) := (others => '0');
    f_stencil_o : out std_logic_vector(10 downto 0) := (others => '0');
    f_tex_o : out std_logic := '0';
    f_fmask_o : out std_logic_vector(G_FILL_W-1 downto 0);  -- G_LANE_HAZ: lanes of the span in its first word, else all
    f_full_o  : out std_logic;       -- G_FAST_CLEAR: the span has all pixels of the line (of the strip)
    limit_i : in unsigned(15 downto 0) := (others => '0'); -- G_LATE_LIMIT: objects of a late line (0: no limit)
    skip_en_i   : in  std_logic := '0';              -- G_LINE_SKIP: 1 = use it
    lim_off_i   : in  std_logic := '0';              -- G_LATE_LIMIT: 1 = no limit (no line is late)
    late_skip_i : in  std_logic := '0';              -- G_LINE_SKIP: 1 = also in a walk without spans that waits
    strip_w_i   : in  unsigned(5 downto 0) := (others => '0');  -- G_STRIPS: width of a strip in units of 32 pixels
    line_clks_i : in  unsigned(12 downto 0) := (others => '0');  -- G_STRIPS: core clocks between two lines of the display
    late_o      : out unsigned(15 downto 0);         -- G_STRIPS: late lines of the model
    win_lo_o, win_hi_o : out unsigned(10 downto 0);   -- G_STRIPS: first pixel of the strip, first pixel behind it
    frame_keep_o : out std_logic;                    -- G_STRIPS: with frame_o, no list change
    skip_o      : out std_logic;                     -- the entries of the lines before skip_next_o are not necessary
    skip_next_o : out unsigned(G_X_BITS-1 downto 0)
    );
end entity sgpu_line_walker;

architecture rtl of sgpu_line_walker is

  constant C_A_BITS : natural := f_clog2(G_MAX_ACTIVE);
  constant C_MAIN_DEPTH : positive := 2**(f_clog2(G_MAX_ACTIVE + 1) - 1);
  constant C_TAIL_DEPTH : natural := G_MAX_ACTIVE - C_MAIN_DEPTH;
  constant C_SPAN_W : natural := 2*G_X_BITS + 32;

  constant C_XS_BITS : natural := 17;           -- span limits before the clip (signed)

  -- the fields of the active array (the used bits of the entry slots)
  constant C_S      : boolean := G_HW_SETUP;
  constant C_Z      : boolean := G_ZBUFFER;
  constant C_G      : boolean := G_GOURAUD;
  constant C_PL     : boolean := C_Z or C_G;
  constant C_BUS_W  : positive := C_UNIT_BITS * f_units(G_HW_SETUP, G_ZBUFFER, G_GOURAUD);
  -- the active array word (went)
  constant C_W_ORD  : natural := 0;                                 -- order (16)
  constant C_W_Y1   : natural := C_W_ORD + C_ORDER_BITS;            -- y1 (13)
  constant C_W_COL  : natural := C_W_Y1 + C_COORD_BITS;             -- color
  constant C_W_XL   : natural := C_W_COL + 32;                      -- xl
  constant C_W_DXL  : natural := C_W_XL + 32;                       -- dxl
  constant C_W_XR   : natural := C_W_DXL + 32;                      -- xr
  constant C_W_DXR  : natural := C_W_XR + 32;                       -- dxr
  constant C_W_FS   : natural := C_W_DXR + 32;                      -- flag S
  -- Save the explicit Z enable in dense masked entries. The plane pool
  -- still needs the flag for its independent read and write counters.
  constant C_PACK_Z : boolean := G_COLOR_MASK and G_ZFUNC and C_Z and G_PLANE_POOL = 0;
  constant C_NO_Z   : std_logic_vector(2 downto 0) := "111";
  constant C_W_FZ   : natural := C_W_FS + f_b2n(C_S);
  constant C_W_FZW  : natural := C_W_FZ + f_b2n(C_Z and not C_PACK_Z);
  constant C_W_FG   : natural := C_W_FZW + f_b2n(C_Z);
  constant C_OFF_S  : natural := C_W_FG + f_b2n(C_G);               -- ym 12:0, side 13, x3, dx3
  constant C_ST_OFF : natural := 3 * f_b2n(G_ZFUNC)
                                 + 4 * f_b2n(G_COLOR_MASK) + 5 * f_b2n(G_LOGIC_OP);
  -- G_BLEND_FULL: 7-bit factor code of the TRAP (continuation bits 11:5)
  constant C_BF_OFF : natural := C_ST_OFF + 11 * f_b2n(G_STENCIL);
  constant C_TX_OFF : natural := C_BF_OFF + 7 * f_b2n(G_BLEND_FULL);
  constant C_BLEND_BITS : natural := C_TX_OFF + f_b2n(G_TEXTURE);
  constant C_OFF_CLIP : natural := C_OFF_S + 78 * f_b2n(C_S);
  constant C_OFF_BLEND : natural := C_OFF_CLIP + 23 * f_b2n(G_SCISSOR);
  constant C_OFF_Z  : natural := C_OFF_BLEND + C_BLEND_BITS;      -- p0, px, py
  constant C_OFF_G  : natural := C_OFF_Z + 96 * f_b2n(C_Z);         -- 3 x (p0, px, py)
  constant C_WE     : positive := C_OFF_G + 288 * f_b2n(C_G);
  constant C_POOL   : boolean := C_PL and G_PLANE_POOL > 0;
  constant C_BASE_W : positive := C_WE - (C_WE - C_OFF_Z) * f_b2n(C_POOL);
  constant C_PL_LAT : natural := 3 * f_b2n(C_PL);                  -- stages S, T, U
  constant C_SPAN_HOLD : integer := G_SPAN_DEPTH - 4 - C_PL_LAT;
  -- span FIFO: flags z, zw, g and (P, px) of each plane of the configuration
  constant C_NPL    : natural := f_b2n(C_Z) + 3 * f_b2n(C_G);
  constant C_SPAN_X : natural := 3 * f_b2n(C_PL);                 -- flags in the span FIFO
  constant C_SPAN_P : natural := 64 * C_NPL;                        -- planes in the plane FIFO
  subtype went_t is std_logic_vector(C_WE-1 downto 0);
  subtype base_t is std_logic_vector(C_BASE_W-1 downto 0);
  type pl_t is array (0 to 3) of unsigned(31 downto 0);
  constant C_PL0 : pl_t := (others => (others => '0'));

  type state_t is (S_IDLE, S_START, S_MERGE, S_DRAIN);
  signal state : state_t := S_IDLE;

  -- active arrays: one RAM, the MSB of the address selects the array
  attribute ram_style        : string;
  signal ram_r  : went_t;                            -- output register (block RAM DOB_REG)
  signal base_q, base_r : base_t;
  signal plane_room : std_logic := '1';
  signal raddr  : unsigned(C_A_BITS downto 0);
  -- sequential read into the two output registers of the block RAM
  signal rd_ptr   : natural range 0 to G_MAX_ACTIVE := 0;
  signal rd_go    : std_logic;                       -- RAM read (enable of the read register)
  signal l_v      : std_logic := '0';                -- the read register has an entry
  signal h_v      : std_logic := '0';                -- the output register has an entry
  signal h_ld     : std_logic;                       -- read register -> output register
  signal pf_take, pf_clr : std_logic;
  signal pf_valid, pf_spare_valid : std_logic := '0';
  signal pf_q : went_t;                              -- data (sgpu_skid), not the order
  signal pf_ord, pf_spare_ord : std_logic_vector(15 downto 0);
  -- the two words of the prefetch buffer are two slots of distributed RAM (before
  -- shift registers, 360 SRL and 352 LUT): pf_take writes slot pf_w, the head is slot pf_r (registers, a FIFO
  -- of two; pf_r has copies for the fanout into the RAM read addresses)
  signal pf_w, pf_r : std_logic := '0';
  signal we     : std_logic;
  signal waddr  : unsigned(C_A_BITS downto 0);
  -- the new entry in the format of the active array
  signal n_went : went_t;
  attribute keep : string;
  -- n_went as a net of its own: the select of p_e is the last LUT (pe_s, pf_q, n_went)
  attribute keep of n_went : signal is "true";
  signal n_rect : std_logic;                         -- the new entry is a RECT
  signal n_ob   : std_logic;                         -- the new entry is a RECT or a TRAP

  signal sel      : std_logic := '0';                -- array of the current line
  signal cnt_a    : natural range 0 to G_MAX_ACTIVE := 0;
  signal a_idx    : natural range 0 to G_MAX_ACTIVE := 0;
  signal wr_cnt   : natural range 0 to G_MAX_ACTIVE := 0;
  -- the read and write addresses go to all block RAMs of the active arrays (up to 28 at 2,048
  -- objects, in several columns): copies of the counters for small groups of RAMs
  attribute max_fanout : integer;
  attribute max_fanout of rd_ptr, wr_cnt : signal is 8;
  attribute max_fanout of pf_r : signal is 24;

  signal line_r   : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal bank_r   : std_logic := '0';
  signal bank_hi_r : std_logic := '0';
  signal last_r   : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  -- last_r + 1, one clock later (timing): a start comes many clocks after the start before
  signal next_r   : unsigned(G_X_BITS-1 downto 0) := to_unsigned(1, G_X_BITS);
  signal lim_r    : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal skip_r   : std_logic := '0';
  signal frame_r  : std_logic := '0';
  signal pend_v   : std_logic := '0';
  signal pend_ln  : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal pend_bk  : std_logic := '0';
  type request_t is record
    line : unsigned(G_X_BITS-1 downto 0);
    bank : std_logic_vector(1 downto 0);
    events_left : natural range 0 to 3;
  end record;
  type requests_t is array (0 to 3) of request_t;
  signal requests : requests_t := (others => (line => (others => '0'), bank => "00", events_left => 0));
  signal request_count : natural range 0 to requests'length := 0;
  -- G_FOUR_LINES: the line compares of the queue head, one clock before the start (timing). hd_v = 1: they are
  -- valid. An event into an empty queue thus starts one clock later; a waiting request has no additional clock.
  signal hd_v      : std_logic := '0';
  signal hd_behind : boolean := false;   -- f_behind(requests(0).line, ...)
  signal hd_newfr  : boolean := false;   -- requests(0) is in a new frame
  signal deadline : natural range 0 to 3 := 0;
  -- G_LATE_LIMIT: late state, a drop in this frame, the limit works in this walk, the array has limit_i objects
  signal late_r, full_r, lim_on, lim_full : std_logic := '0';
  signal skp_r    : std_logic := '0';                -- G_LINE_SKIP: remove the new entries (only in S_MERGE)
  signal lsk_en   : std_logic := '0';                -- late_skip_i, not in line 0
  signal lim_en   : std_logic := '0';                -- limit_i > 0
  signal lim_last : unsigned(15 downto 0) := (others => '0'); -- limit_i - 1

  -- merge
  signal a_av, a_wait, b_av, b_wait, hold : std_logic;
  signal pick_a, pick_b, merge_end : std_logic;
  signal ord_le   : std_logic;
  -- the select of p_e (pick_a for all C_WE bits): pe_s = pe_x and (pe_v or ord_le or not pe_yle), one LUT of
  -- the two compares (line, order) and two terms of registers; the synthesis copies pe_s for groups of 32 bits
  -- (pick_a alone: 2.3 ns of route in an earlier build; copies with dont_touch: 7 levels from line_r in an earlier build; the
  -- order compare through pe_a and copies for 64 bits: 1.9 ns of route in an earlier build)
  signal pe_x, pe_v, pe_yle, pe_s : std_logic;
  signal n_old    : std_logic;
  attribute keep of pe_x, pe_v, pe_yle, ord_le : signal is "true";
  attribute max_fanout of pe_s : signal is 32;
  -- stage P: the picked object
  signal p_v      : std_logic := '0';
  signal p_ob     : std_logic := '0';                -- RECT or TRAP (always 1 from the active array)
  signal p_e      : went_t := (others => '0');
  alias n_e0 : std_logic_vector(C_ENTRY_BITS-1 downto 0) is n_entry_i(C_ENTRY_BITS-1 downto 0);

  -- span FIFO
  signal sf_wr, sf_full, sf_valid, sf_rd, sf_clr : std_logic;
  constant C_SPAN_BLEND : natural := C_SPAN_W + C_SPAN_X;
  constant C_SPAN_FM : natural := C_SPAN_BLEND + C_BLEND_BITS;
  constant C_FM : natural := G_FILL_W * f_b2n(G_LANE_HAZ and C_PL);
  constant C_SPAN_FC : natural := C_SPAN_FM + C_FM;
  signal sf_d, sf_q : std_logic_vector(C_SPAN_FC+f_b2n(G_FAST_CLEAR)-1 downto 0);
  signal sf_level   : natural range 0 to G_SPAN_DEPTH;

  signal done_r    : std_logic := '0';
  signal flush_r   : std_logic := '0';
  signal part_r    : std_logic := '0';               -- done for a late line is pending
  signal clks      : unsigned(15 downto 0) := (others => '0');
  signal abort_r   : unsigned(31 downto 0) := (others => '0');
  signal abort_inc : std_logic := '0';                              -- see ctl
  signal max_r     : unsigned(15 downto 0) := (others => '0');
  signal spans_r   : unsigned(31 downto 0) := (others => '0');
  signal drop_r    : unsigned(31 downto 0) := (others => '0');
  signal amax_r    : unsigned(15 downto 0) := (others => '0');

  -- stage P values
  signal p_yok     : std_logic;
  signal p_keep    : std_logic;
  signal p_s0, p_s1 : signed(C_XS_BITS-1 downto 0);
  signal p_next    : went_t;                         -- the object for line n + 1
  signal p_color   : argb_t;
  -- edge switch of stage P (G_HW_SETUP)
  signal p_ym      : unsigned(C_COORD_BITS-1 downto 0) := (others => '0');
  signal p_side    : std_logic := '0';
  signal p_x3      : signed(31 downto 0) := (others => '0');
  signal p_dx3     : signed(31 downto 0) := (others => '0');
  signal p_fs      : std_logic;                      -- flag S of p_e
  signal p_sw      : std_logic;
  -- stage Q: registered values of stage P
  signal q_yok     : std_logic := '0';
  signal q_keep    : std_logic := '0';
  signal q_e       : went_t := (others => '0');
  signal q_fz, q_fzw, q_fg : std_logic;              -- flags Z, Z write, G of q_e
  signal q_s0, q_s1 : signed(C_XS_BITS-1 downto 0) := (others => '0');
  signal q_color   : argb_t := (others => '0');
  signal q_emit    : std_logic;
  signal q_x0c, q_x1c : unsigned(G_X_BITS-1 downto 0);
  -- the planes of q_e (0 Z, 1 R, 2 G, 3 B; zero without the option)
  signal q_p0, q_px, q_py : pl_t := C_PL0;
  -- stage R: the span
  signal r_emit    : std_logic := '0';
  signal r_x0, r_x1 : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal r_color   : argb_t := (others => '0');
  signal r_z, r_zw, r_g : std_logic := '0';
  signal r_p0, r_px, r_py : pl_t := C_PL0;
  -- the span to the span FIFO (stage R, or stage U with planes)
  signal w_emit    : std_logic;
  signal w_x0, w_x1 : unsigned(G_X_BITS-1 downto 0);
  signal fm_x0, fm_x1 : unsigned(G_X_BITS-1 downto 0);             -- G_LANE_HAZ: w_x0, w_x1 of the next clock
  signal w_color   : argb_t;
  signal w_z, w_zw, w_g : std_logic;
  signal w_p, w_px : pl_t;
  signal pl_busy   : std_logic;                      -- a span in the stages S, T, U
  signal lend_r    : std_logic := '0';
  -- lend_r clears the present flags of a stencil bank in the fill unit (several hundred flip flops, 6 ns of
  -- route in an earlier build): copies near their groups
  attribute max_fanout of lend_r : signal is 32;

  -- the walk of line ln is not the next walk after line last: lines without a walk are in between
  -- (ln < last: a new frame, its first line is 0). nxt = last + 1
  function f_behind (ln, last, nxt : unsigned) return boolean is
  begin
    if ln < last then
      return ln /= 0;
    end if;
    return ln > nxt;
  end function f_behind;

  -- the line number without the strip
  constant C_LN : positive := G_X_BITS - 2 * f_b2n(G_STRIPS);
  function f_ln (l : unsigned) return unsigned is
  begin
    return resize(l(C_LN-1 downto 0), G_X_BITS);
  end function f_ln;

  signal strip_r : unsigned(1 downto 0) := "00";
  -- late_o
  signal est     : std_logic_vector(1 to 3) := "000";
  signal est_nf, est_f0 : std_logic := '0';          -- the line is the first one of a frame
  signal est_t   : unsigned(15 downto 0) := (others => '0');
  signal lag     : unsigned(16 downto 0) := (others => '0');
  signal lag_d   : signed(17 downto 0) := (others => '0');
  signal late_c  : unsigned(15 downto 0) := (others => '0');
  signal keep_r  : std_logic := '0';
  signal win_lo  : unsigned(10 downto 0) := (others => '0');
  signal win_hi  : unsigned(10 downto 0) := to_unsigned(G_MAX_WIDTH, 11);
  signal q_lo, q_hi : unsigned(10 downto 0) := (others => '0');   -- clip of the object and of the strip

  function f_b2sl (b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function f_b2sl;

begin

  assert not G_LATE_LIMIT or G_FOUR_LINES
    report "sgpu_line_walker: G_LATE_LIMIT requires G_FOUR_LINES" severity failure;
  assert not G_STRIPS or (G_FOUR_LINES and G_SCISSOR)
    report "sgpu_line_walker: G_STRIPS requires G_FOUR_LINES and G_SCISSOR" severity failure;

  -----------------------------------------------------------------------------
  -- The two-entry prefetch buffer decouples the merge from the enables
  -- shared by all active-list BRAMs. The RAM stages advance using only
  -- registered occupancy; the spare slot absorbs one clock of backpressure.
  -----------------------------------------------------------------------------
  pf_take <= h_v and not pf_spare_valid;
  h_ld  <= l_v and (not h_v or pf_take);
  rd_go <= '1' when state = S_MERGE and rd_ptr < cnt_a and (l_v = '0' or h_ld = '1') else '0';
  raddr <= sel & to_unsigned(rd_ptr mod 2**C_A_BITS, C_A_BITS);

  -- write: the object of stage Q into the other array (if it has room)
  we    <= '1' when q_keep = '1' and wr_cnt < G_MAX_ACTIVE and plane_room = '1' and lim_full = '0' else '0';
  waddr <= (not sel) & to_unsigned(wr_cnt mod 2**C_A_BITS, C_A_BITS);

  single_ram_g : if C_TAIL_DEPTH = 0 generate
    type ram_t is array (0 to 2*C_MAIN_DEPTH-1) of base_t;
    signal ram : ram_t;
    attribute ram_style of ram : signal is "block";
  begin
    ram_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if we = '1' then
          ram(to_integer(waddr)) <= q_e(base_t'range);
        end if;
        if rd_go = '1' then
          base_q <= ram(to_integer(raddr));
        end if;
        if h_ld = '1' then
          base_r <= base_q;
        end if;
      end if;
    end process ram_p;
  else generate
    -- Keep both ping-pong banks in each physical section. Register the
    -- section selection alongside the two synchronous RAM read stages.
    constant C_TAIL_ALLOC : positive := 2**f_clog2(C_TAIL_DEPTH);
    type main_ram_t is array (0 to 2*C_MAIN_DEPTH-1) of base_t;
    type tail_ram_t is array (0 to 2*C_TAIL_ALLOC-1) of base_t;
    signal main_ram : main_ram_t;
    signal tail_ram : tail_ram_t;
    attribute ram_style of main_ram, tail_ram : signal is "block";
    signal main_q, main_r, tail_q, tail_r : base_t;
    signal tail_rd, tail_q_sel, tail_r_sel : std_logic := '0';
    signal r_bank, w_bank : natural range 0 to 1;
  begin
    r_bank <= 1 when sel = '1' else 0;
    w_bank <= 1 - r_bank;
    tail_rd <= '1' when rd_ptr >= C_MAIN_DEPTH else '0';
    base_q <= tail_q when tail_q_sel = '1' else main_q;
    base_r <= tail_r when tail_r_sel = '1' else main_r;

    ram_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if we = '1' then
          if wr_cnt < C_MAIN_DEPTH then
            main_ram(w_bank*C_MAIN_DEPTH + wr_cnt mod C_MAIN_DEPTH) <= q_e(base_t'range);
          else
            tail_ram(w_bank*C_TAIL_ALLOC + wr_cnt mod C_TAIL_ALLOC) <= q_e(base_t'range);
          end if;
        end if;
        if rd_go = '1' then
          tail_q_sel <= tail_rd;
          if tail_rd = '0' then
            main_q <= main_ram(r_bank*C_MAIN_DEPTH + rd_ptr mod C_MAIN_DEPTH);
          else
            tail_q <= tail_ram(r_bank*C_TAIL_ALLOC + rd_ptr mod C_TAIL_ALLOC);
          end if;
        end if;
        if h_ld = '1' then
          tail_r_sel <= tail_q_sel;
          main_r <= main_q;
          tail_r <= tail_q;
        end if;
      end if;
    end process ram_p;
  end generate single_ram_g;

  plane_pool_g : if C_POOL generate
    signal room : std_logic_vector(0 to 1) := (others => '1');
    signal rd_bank, wr_bank : natural range 0 to 1;
  begin
    rd_bank <= 1 when sel = '1' else 0;
    wr_bank <= 1 - rd_bank;
    plane_room <= room(0) and room(1);
    ram_r(base_t'range) <= base_r;
    -- Writes and reads walk equally ordered streams. The base word's flags
    -- advance each plane stream independently; no per-entry index is needed.
    planes_g : for k in 0 to 1 generate
      constant C_ENABLE : boolean := (k = 0 and C_Z) or (k = 1 and C_G);
      constant C_BITS   : positive := 96 + 192*k;
      constant C_OFFSET : natural := C_OFF_Z + 96*f_b2n(C_Z)*k;
      constant C_FLAG   : natural := C_W_FZ + 2*f_b2n(C_Z)*k;
      constant C_OVERRIDE : boolean := k = 1 and G_GOURAUD_POOL > 0;
      constant C_DEPTH  : positive := G_PLANE_POOL*f_b2n(not C_OVERRIDE) + G_GOURAUD_POOL*f_b2n(C_OVERRIDE);
    begin
      enabled_g : if C_ENABLE generate
        type ram_t is array (0 to 2*C_DEPTH-1) of std_logic_vector(C_BITS-1 downto 0);
        signal ram : ram_t;
        signal plane_r : std_logic_vector(C_BITS-1 downto 0);
        signal rd_count, wr_count : natural range 0 to C_DEPTH := 0;
        attribute ram_style of ram : signal is "block";
      begin
        assert C_DEPTH = 2**f_clog2(C_DEPTH)
          report "sgpu_line_walker: plane pool depth must be a power of two" severity failure;
        room(k) <= '0' when q_e(C_FLAG) = '1' and wr_count = C_DEPTH else '1';
        ram_r(C_OFFSET+C_BITS-1 downto C_OFFSET) <= plane_r when base_r(C_FLAG) = '1' else (others => '0');
        process(clk_i)
        begin
          if rising_edge(clk_i) then
            if we = '1' and q_e(C_FLAG) = '1' then
              ram(wr_bank*C_DEPTH + wr_count mod C_DEPTH) <= q_e(C_OFFSET+C_BITS-1 downto C_OFFSET);
              wr_count <= wr_count + 1;
            end if;
            if h_ld = '1' then
              plane_r <= ram(rd_bank*C_DEPTH + rd_count mod C_DEPTH);
              if base_q(C_FLAG) = '1' then
                rd_count <= rd_count + 1;
              end if;
            end if;
            if pf_clr = '1' or rst_i = '1' then
              rd_count <= 0;
              wr_count <= 0;
            end if;
          end if;
        end process;
      end generate enabled_g;
    end generate planes_g;
  else generate
    plane_room <= '1';
    ram_r <= base_r;
  end generate plane_pool_g;

  pf_clr <= '1' when state = S_START else '0';

  -- the data of the prefetch buffer; its order field (the merge decision) is also in registers
  pf_skid : entity work.sgpu_skid
    generic map (G_WIDTH => went_t'length, G_RAM => true)
    port map (
      clk_i  => clk_i,
      push_i => pf_take,
      d_i    => ram_r,
      wsel_i => pf_w,
      rsel_i => pf_r,
      q_o    => pf_q);

  head_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if rd_go = '1' then
        l_v <= '1';
      elsif h_ld = '1' then
        l_v <= '0';
      end if;
      if h_ld = '1' then
        h_v <= '1';
      elsif pf_take = '1' then
        h_v <= '0';
      end if;
      if pf_take = '1' then
        pf_spare_ord <= ram_r(C_W_ORD+15 downto C_W_ORD);
        pf_w <= not pf_w;
      end if;
      -- pick_a takes the head (pf_valid = 1)
      if pick_a = '1' then
        pf_r <= not pf_r;
      end if;
      if pick_a = '1' and pf_spare_valid = '1' then
        pf_ord <= pf_spare_ord;
        pf_spare_valid <= '0';
      elsif pf_take = '1' then
        if pf_valid = '0' or pick_a = '1' then
          pf_ord <= ram_r(C_W_ORD+15 downto C_W_ORD);
          pf_valid <= '1';
        else
          pf_spare_valid <= '1';
        end if;
      elsif pick_a = '1' then
        pf_valid <= '0';
      end if;
      if pf_clr = '1' or rst_i = '1' then
        l_v <= '0';
        h_v <= '0';
        pf_valid <= '0';
        pf_spare_valid <= '0';
        pf_w <= '0';
        pf_r <= '0';
      end if;
    end if;
  end process head_p;

  -----------------------------------------------------------------------------
  -- merge of the active array (head pf_q, a_idx objects taken) and the new
  -- entries
  -----------------------------------------------------------------------------
  a_av   <= '1' when state = S_MERGE and pf_valid = '1' else '0';
  a_wait <= '1' when state = S_MERGE and pf_valid = '0' and a_idx < cnt_a else '0';
  b_wait <= '1' when state = S_MERGE and n_valid_i = '0' and skp_r = '0' else '0';
  b_av   <= '1' when state = S_MERGE and n_valid_i = '1' and skp_r = '0' and e_op(n_e0) /= C_OP_END
                     and e_y0(n_e0) <= resize(line_r, C_COORD_BITS) else '0';
  -- stages P, Q, R (and S, T, U with planes)
  -- Compare the level after this clock's FIFO operations so the registered
  -- hold flag has the same timing as a comparison of the current level.
  span_hold_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if sf_clr = '1' or rst_i = '1' then
        hold <= '1' when C_SPAN_HOLD <= 0 else '0';
      elsif sf_wr = '1' and sf_full = '0' and sf_rd = '0' then
        hold <= '1' when sf_level >= C_SPAN_HOLD - 1 else '0';
      elsif (sf_wr = '0' or sf_full = '1') and sf_rd = '1' then
        hold <= '1' when sf_level > C_SPAN_HOLD else '0';
      else
        hold <= '1' when sf_level >= C_SPAN_HOLD else '0';
      end if;
    end if;
  end process span_hold_p;

  ord_le <= '1' when unsigned(pf_ord) <= e_order(n_e0) else '0';
  pick_a <= '1' when a_av = '1' and b_wait = '0' and hold = '0'
                     and (b_av = '0' or ord_le = '1') else '0';
  -- the select of p_e = pick_a as X and (V or ord_le or not y_le): a_av includes S_MERGE, thus not b_av =
  -- not (n_valid_i and not skp_r and not END) or not y_le; the two compares are the last inputs of one LUT before the copies
  pe_x   <= '1' when a_av = '1' and b_wait = '0' and hold = '0' else '0';
  pe_v   <= '1' when n_valid_i = '0' or skp_r = '1' or e_op(n_e0) = C_OP_END else '0';
  pe_yle <= '1' when e_y0(n_e0) <= resize(line_r, C_COORD_BITS) else '0';
  pe_s   <= pe_x and (pe_v or ord_le or not pe_yle);
  pick_b <= '1' when b_av = '1' and a_wait = '0' and hold = '0'
                     and (a_av = '0' or e_order(n_e0) < unsigned(pf_ord)) else '0';
  merge_end <= '1' when state = S_MERGE and a_av = '0' and a_wait = '0' and b_av = '0'
                        and b_wait = '0' and (skp_r = '0' or (n_valid_i = '1' and n_old = '0')) else '0';
  -- G_LINE_SKIP: an entry of this line at the port (pe_yle), not END
  n_old     <= '1' when pe_yle = '1' and e_op(n_e0) /= C_OP_END else '0';
  n_rd_o    <= pick_b or (skp_r and n_valid_i and n_old);
  skip_o      <= skp_r;
  skip_next_o <= next_r;

  -----------------------------------------------------------------------------
  -- stage P: y test, span limits before the clip, edge walk
  -----------------------------------------------------------------------------
  p_yok  <= '1' when p_v = '1' and p_ob = '1'
                     and resize(unsigned(p_e(C_W_Y1+C_COORD_BITS-1 downto C_W_Y1)), G_X_BITS+1)
                         > resize(line_r, G_X_BITS+1) else '0';
  p_keep <= '1' when p_v = '1' and p_ob = '1'
                     and resize(unsigned(p_e(C_W_Y1+C_COORD_BITS-1 downto C_W_Y1)), G_X_BITS+1)
                         > resize(line_r, G_X_BITS+1) + 1 else '0';
  -- edge switch on line ym (G_HW_SETUP)
  p_sw   <= '1' when C_S and p_fs = '1' and p_ym = resize(line_r, C_COORD_BITS) else '0';

  -- The sums are formed for the edges of p_e and for the third edge (p_x3, p_dx3) side by side;
  -- the edge switch p_sw then only selects the results (the compare of p_ym is not in front of
  -- the adders). Same values as a selection before the adders.
  p_span : process(p_e, p_sw, p_side, p_x3, p_dx3)
    variable cl, cr, c3 : signed(32 downto 0);
    variable xl, dxl, xr, dxr : signed(31 downto 0);
    variable nl, nr, n3 : signed(31 downto 0);
    variable sw_l, sw_r : boolean;
    variable nx     : went_t;
  begin
    xl  := signed(p_e(C_W_XL+31 downto C_W_XL));
    dxl := signed(p_e(C_W_DXL+31 downto C_W_DXL));
    xr  := signed(p_e(C_W_XR+31 downto C_W_XR));
    dxr := signed(p_e(C_W_DXR+31 downto C_W_DXR));
    sw_l := p_sw = '1' and p_side = '0';
    sw_r := p_sw = '1' and p_side = '1';
    -- ceil(x / 2^16) = (x + 2^16 - 1) / 2^16 (arithmetic shift)
    cl := resize(xl, 33) + 16#FFFF#;
    cr := resize(xr, 33) + 16#FFFF#;
    c3 := resize(p_x3, 33) + 16#FFFF#;
    nl := xl + dxl;
    nr := xr + dxr;
    n3 := p_x3 + p_dx3;
    if sw_l then
      cl := c3;
      nl := n3;
      dxl := p_dx3;
    end if;
    if sw_r then
      cr := c3;
      nr := n3;
      dxr := p_dx3;
    end if;
    nx := p_e;
    p_s0    <= resize(cl(32 downto 16), C_XS_BITS);
    p_s1    <= resize(cr(32 downto 16), C_XS_BITS);
    p_color <= p_e(C_W_COL+31 downto C_W_COL);
    nx(C_W_XL+31 downto C_W_XL) := std_logic_vector(nl);
    nx(C_W_XR+31 downto C_W_XR) := std_logic_vector(nr);
    if C_S then
      nx(C_W_DXL+31 downto C_W_DXL) := std_logic_vector(dxl);
      nx(C_W_DXR+31 downto C_W_DXR) := std_logic_vector(dxr);
    end if;
    p_next <= nx;
  end process p_span;

  -----------------------------------------------------------------------------
  -- the fields of the active array (generate: no field without option)
  -----------------------------------------------------------------------------
  -- units 0 and 1: a RECT as a TRAP (x0 * 2^16, x1 * 2^16, no change for
  -- each line; its unit 1 has no defined value), the flags only for a TRAP
  n_rect <= '1' when e_op(n_e0) = C_OP_RECT else '0';
  n_ob   <= '1' when e_op(n_e0) = C_OP_RECT or e_op(n_e0) = C_OP_TRAP else '0';
  n_went(C_W_ORD+C_ORDER_BITS-1 downto C_W_ORD) <= std_logic_vector(e_order(n_e0));
  n_went(C_W_Y1+C_COORD_BITS-1 downto C_W_Y1)   <= std_logic_vector(e_y1(n_e0));
  n_went(C_W_COL+31 downto C_W_COL) <= e_color(n_e0) when n_rect = '1' else e_tcolor(n_e0);
  n_went(C_W_XL+31 downto C_W_XL)   <= "000" & std_logic_vector(e_x0(n_e0)) & x"0000" when n_rect = '1'
                                       else std_logic_vector(e_xl(n_e0));
  n_went(C_W_DXL+31 downto C_W_DXL) <= (others => '0') when n_rect = '1' else std_logic_vector(e_dxl(n_e0));
  n_went(C_W_XR+31 downto C_W_XR)   <= "000" & std_logic_vector(e_x1(n_e0)) & x"0000" when n_rect = '1'
                                       else std_logic_vector(e_xr(n_e0));
  n_went(C_W_DXR+31 downto C_W_DXR) <= (others => '0') when n_rect = '1' else std_logic_vector(e_dxr(n_e0));

  sw_g : if C_S generate
    constant C_B : natural := C_UNIT_BITS * C_SLOT_S;
  begin
    n_went(C_W_FS) <= n_entry_i(C_F_S) and not n_rect;
    p_fs           <= p_e(C_W_FS);
    n_went(C_OFF_S+12 downto C_OFF_S)      <= n_entry_i(C_B+12 downto C_B);
    n_went(C_OFF_S+13)                     <= n_entry_i(C_B+16);
    n_went(C_OFF_S+77 downto C_OFF_S+14)   <= n_entry_i(C_B+95 downto C_B+32);
    p_ym   <= unsigned(p_e(C_OFF_S+12 downto C_OFF_S));
    p_side <= p_e(C_OFF_S+13);
    p_x3   <= signed(p_e(C_OFF_S+45 downto C_OFF_S+14));
    p_dx3  <= signed(p_e(C_OFF_S+77 downto C_OFF_S+46));
  else generate
    p_fs   <= '0';
    p_ym   <= (others => '0');
    p_side <= '0';
    p_x3   <= (others => '0');
    p_dx3  <= (others => '0');
  end generate sw_g;

  z_g : if C_Z generate
    constant C_B : natural := C_UNIT_BITS * f_slot_z(C_S);
  begin
    z_enable_g : if C_PACK_Z generate
      q_fz <= '0' when q_e(C_OFF_BLEND+2 downto C_OFF_BLEND) = C_NO_Z else '1';
    else generate
      n_went(C_W_FZ) <= n_entry_i(C_F_Z) and not n_rect;
      q_fz <= q_e(C_W_FZ);
    end generate z_enable_g;
    n_went(C_W_FZW) <= n_entry_i(C_F_Z) and n_entry_i(C_F_ZW) and not n_rect;
    q_fzw <= q_e(C_W_FZW);
    n_went(C_OFF_Z+95 downto C_OFF_Z) <= n_entry_i(C_B+127 downto C_B+32);
    q_p0(0) <= unsigned(q_e(C_OFF_Z+31 downto C_OFF_Z));
    q_px(0) <= unsigned(q_e(C_OFF_Z+63 downto C_OFF_Z+32));
    q_py(0) <= unsigned(q_e(C_OFF_Z+95 downto C_OFF_Z+64));
  else generate
    q_fz    <= '0';
    q_fzw   <= '0';
    q_p0(0) <= (others => '0');
    q_px(0) <= (others => '0');
    q_py(0) <= (others => '0');
  end generate z_g;

  g_g : if C_G generate
    n_went(C_W_FG) <= n_entry_i(C_F_G) and not n_rect;
    q_fg           <= q_e(C_W_FG);
    gl : for k in 0 to 2 generate
      constant C_B : natural := C_UNIT_BITS * (f_slot_g(C_S, C_Z) + k);
      constant C_O : natural := C_OFF_G + 96 * k;
    begin
      n_went(C_O+95 downto C_O) <= n_entry_i(C_B+127 downto C_B+32);
      q_p0(k+1) <= unsigned(q_e(C_O+31 downto C_O));
      q_px(k+1) <= unsigned(q_e(C_O+63 downto C_O+32));
      q_py(k+1) <= unsigned(q_e(C_O+95 downto C_O+64));
    end generate gl;
  else generate
    q_fg <= '0';
    gl : for k in 1 to 3 generate
      q_p0(k) <= (others => '0');
      q_px(k) <= (others => '0');
      q_py(k) <= (others => '0');
    end generate gl;
  end generate g_g;

  -----------------------------------------------------------------------------
  -- stage Q: clip to [0, lim) and span test (the tests use the values
  -- before the clip, in parallel: x0c < x1c <=> s0 < s1, s1 > 0, s0 < lim)
  -----------------------------------------------------------------------------
  clip_g : if G_SCISSOR generate
    signal lo, hi : unsigned(10 downto 0);
  begin
    -- Unit 1 word 0 has 23 spare bits, available even when no edge switch
    -- exists. The driver caps the width at 2047 pixels.
    n_went(C_OFF_CLIP+22 downto C_OFF_CLIP) <=
      n_entry_i(C_SLOT_S*C_UNIT_BITS+118 downto C_SLOT_S*C_UNIT_BITS+96)
      when n_rect = '0' and n_e0(C_F_S) = '1' else (others => '0');
    strip_g : if G_STRIPS generate
      lo <= q_lo;
      hi <= q_hi;
      process(clk_i)
        variable a, b : unsigned(10 downto 0);
      begin
        if rising_edge(clk_i) then
          a := unsigned(p_next(C_OFF_CLIP+10 downto C_OFF_CLIP));
          b := unsigned(p_next(C_OFF_CLIP+21 downto C_OFF_CLIP+11));
          q_lo <= win_lo;
          if p_next(C_OFF_CLIP+22) = '1' and a > win_lo then
            q_lo <= a;
          end if;
          q_hi <= win_hi;
          if p_next(C_OFF_CLIP+22) = '1' and (b < win_hi or strip_r = 0) then
            q_hi <= b;
          end if;
        end if;
      end process;
    else generate
      lo <= unsigned(q_e(C_OFF_CLIP+10 downto C_OFF_CLIP))
        when q_e(C_OFF_CLIP+22) = '1' else (others => '0');
      hi <= unsigned(q_e(C_OFF_CLIP+21 downto C_OFF_CLIP+11))
        when q_e(C_OFF_CLIP+22) = '1' else resize(lim_r, 11);
    end generate strip_g;
    q_emit <= '1' when q_yok = '1' and skip_r = '0' and q_s0 < q_s1 and lo < hi
                       and q_s1 > signed(resize(lo, C_XS_BITS))
                       and q_s0 < signed(resize(hi, C_XS_BITS)) else '0';
    q_x0c <= resize(lo, G_X_BITS) when q_s0 < signed(resize(lo, C_XS_BITS)) else
             (others => '0') when q_s0 < 0 else resize(unsigned(q_s0), G_X_BITS);
    q_x1c <= resize(hi, G_X_BITS) when q_s1 > signed(resize(hi, C_XS_BITS)) else
             resize(unsigned(q_s1), G_X_BITS) when q_s1 > 0 else (others => '0');
  else generate
  q_emit <= '1' when q_yok = '1' and skip_r = '0' and q_s0 < q_s1 and q_s1 > 0
                     and q_s0 < signed(resize(lim_r, C_XS_BITS)) else '0';
  q_x0c  <= (others => '0') when q_s0 < 0 else
            lim_r when q_s0 > signed(resize(lim_r, C_XS_BITS)) else
            resize(unsigned(q_s0), G_X_BITS);
  q_x1c  <= (others => '0') when q_s1 < 0 else
            lim_r when q_s1 > signed(resize(lim_r, C_XS_BITS)) else
            resize(unsigned(q_s1), G_X_BITS);
  end generate clip_g;

  -----------------------------------------------------------------------------
  -- plane values of the span (stages S, T, U), only with G_ZBUFFER or
  -- G_GOURAUD; else the span goes from stage R into the span FIFO
  -----------------------------------------------------------------------------
  pl_g : if C_PL generate
    signal s_emit, t_emit, u_emit : std_logic := '0';
    signal s_x0, s_x1, t_x0, t_x1, u_x0, u_x1 : unsigned(G_X_BITS-1 downto 0) := (others => '0');
    signal s_color, t_color, u_color : argb_t := (others => '0');
    signal s_f, t_f, u_f : std_logic_vector(2 downto 0) := (others => '0');   -- g, zw, z
    signal s_p0, s_px, s_mx, s_my : pl_t := C_PL0;
    signal t_p0, t_px, t_mx, t_my : pl_t := C_PL0;
    signal u_p, u_px : pl_t := C_PL0;
  begin
    pl_p : process(clk_i)
      variable xw : unsigned(G_X_BITS-1 downto 0);
    begin
      if rising_edge(clk_i) then
        -- stage S: products (low 32 bits)
        xw := resize((r_x0 / G_FILL_W) * G_FILL_W, G_X_BITS);
        s_emit  <= r_emit;
        s_x0    <= r_x0;
        s_x1    <= r_x1;
        s_color <= r_color;
        s_f     <= r_g & r_zw & r_z;
        for k in 0 to 3 loop
          s_mx(k) <= resize(r_px(k) * xw, 32);
          s_my(k) <= resize(r_py(k) * line_r, 32);
        end loop;
        s_p0 <= r_p0;
        s_px <= r_px;
        -- stage T: register of the products
        t_emit  <= s_emit;
        t_x0    <= s_x0;
        t_x1    <= s_x1;
        t_color <= s_color;
        t_f     <= s_f;
        t_mx    <= s_mx;
        t_my    <= s_my;
        t_p0    <= s_p0;
        t_px    <= s_px;
        -- stage U: P(xw, n) = p0 + px * xw + py * n
        u_emit  <= t_emit;
        u_x0    <= t_x0;
        u_x1    <= t_x1;
        u_color <= t_color;
        u_f     <= t_f;
        for k in 0 to 3 loop
          u_p(k) <= t_p0(k) + t_my(k) + t_mx(k);
        end loop;
        u_px <= t_px;
        if rst_i = '1' then
          s_emit <= '0';
          t_emit <= '0';
          u_emit <= '0';
        end if;
      end if;
    end process pl_p;

    pl_busy <= s_emit or t_emit or u_emit;
    w_emit  <= u_emit;
    w_x0    <= u_x0;
    w_x1    <= u_x1;
    fm_x0   <= t_x0;
    fm_x1   <= t_x1;
    w_color <= u_color;
    w_z     <= u_f(0);
    w_zw    <= u_f(1);
    w_g     <= u_f(2);
    w_p     <= u_p;
    w_px    <= u_px;
  else generate
    pl_busy <= '0';
    w_emit  <= r_emit;
    w_x0    <= r_x0;
    w_x1    <= r_x1;
    fm_x0   <= r_x0;
    fm_x1   <= r_x1;
    w_color <= r_color;
    w_z     <= '0';
    w_zw    <= '0';
    w_g     <= '0';
    w_p     <= C_PL0;
    w_px    <= C_PL0;
  end generate pl_g;

  sf_wr  <= w_emit and not skip_r;
  sf_d(C_SPAN_W-1 downto 0) <= w_color & std_logic_vector(w_x1) & std_logic_vector(w_x0);
  assert not G_COLOR_MASK or G_ZFUNC
    report "G_COLOR_MASK requires G_ZFUNC" severity failure;
  preserve_g : if G_COLOR_MASK generate
    n_went(C_OFF_BLEND+6 downto C_OFF_BLEND+3) <= n_e0(45) & n_e0(15 downto 13)
      when e_op(n_e0) = C_OP_TRAP else "0000";
    f_preserve_o <= sf_q(C_SPAN_BLEND+6 downto C_SPAN_BLEND+3);
  else generate
    f_preserve_o <= (others => '0');
  end generate preserve_g;
  assert not G_LOGIC_OP or G_COLOR_MASK severity failure;
  logic_g : if G_LOGIC_OP generate
    n_went(C_OFF_BLEND+11 downto C_OFF_BLEND+7) <= n_entry_i(C_UNIT_BITS+4 downto C_UNIT_BITS)
      when e_op(n_e0) = C_OP_TRAP else "00000";
    f_logic_o <= sf_q(C_SPAN_BLEND+11 downto C_SPAN_BLEND+7);
  else generate
    f_logic_o <= (others => '0');
  end generate logic_g;
  stencil_g : if G_STENCIL generate
    -- Continuation bits 23:14 are the control (enable at 23), bit 13 is
    -- depth-NEVER. The fill unit expects depth-NEVER in bit 10 and the
    -- control in bits 9:0.
    n_went(C_OFF_BLEND+C_ST_OFF+10 downto C_OFF_BLEND+C_ST_OFF) <=
      n_entry_i(C_UNIT_BITS+13) & n_entry_i(C_UNIT_BITS+23 downto C_UNIT_BITS+14)
      when e_op(n_e0) = C_OP_TRAP else (others => '0');
    f_stencil_o <= sf_q(C_SPAN_BLEND+C_ST_OFF+10 downto C_SPAN_BLEND+C_ST_OFF);
  else generate
    f_stencil_o <= (others => '0');
  end generate stencil_g;
  span_blend_g : if G_BLEND_FULL or G_ZFUNC or G_TEXTURE generate
    subtype metadata_t is std_logic_vector(C_BLEND_BITS-1 downto 0);
    type delay_t is array (0 to C_PL_LAT) of metadata_t;
    signal meta : delay_t;
  begin
    zfunc_g : if G_ZFUNC generate
      -- External code 7 aliases LESS. Internally it denotes disabled Z;
      -- the fill unit ignores the function on spans with Z disabled.
      n_went(C_OFF_BLEND+2 downto C_OFF_BLEND) <=
        C_NO_Z when C_PACK_Z and (n_rect = '1' or n_entry_i(C_F_Z) = '0') else
        "000" when C_PACK_Z and n_e0(23 downto 21) = C_NO_Z else n_e0(23 downto 21);
      f_zfunc_o <= unsigned(sf_q(C_SPAN_BLEND+2 downto C_SPAN_BLEND));
    else generate
      f_zfunc_o <= (others => '0');
    end generate zfunc_g;
    bf_g : if G_BLEND_FULL generate
      n_went(C_OFF_BLEND+C_BF_OFF+6 downto C_OFF_BLEND+C_BF_OFF) <=
        n_entry_i(C_UNIT_BITS+11 downto C_UNIT_BITS+5) when e_op(n_e0) = C_OP_TRAP else (others => '0');
      f_blend_code_o <= unsigned(sf_q(C_SPAN_BLEND+C_BF_OFF+6 downto C_SPAN_BLEND+C_BF_OFF));
    else generate
      f_blend_code_o <= (others => '0');
    end generate bf_g;
    tx_g : if G_TEXTURE generate
      n_went(C_OFF_BLEND+C_TX_OFF) <= n_entry_i(C_UNIT_BITS+12) when e_op(n_e0) = C_OP_TRAP else '0';
      f_tex_o <= sf_q(C_SPAN_BLEND+C_TX_OFF);
    else generate
      f_tex_o <= '0';
    end generate tx_g;
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        meta(0) <= q_e(C_OFF_BLEND+C_BLEND_BITS-1 downto C_OFF_BLEND);
        for i in 1 to C_PL_LAT loop
          meta(i) <= meta(i-1);
        end loop;
      end if;
    end process;
    sf_d(C_SPAN_BLEND+C_BLEND_BITS-1 downto C_SPAN_BLEND) <= meta(C_PL_LAT);
  else generate
    f_blend_code_o <= (others => '0');
    f_zfunc_o <= (others => '0');
    f_tex_o <= '0';
  end generate span_blend_g;
  sf_clr <= flush_r;

  -- the lanes of the span in its first word: computed one stage before the span FIFO
  fm_g : if C_FM > 0 generate
    signal fm : std_logic_vector(G_FILL_W-1 downto 0) := (others => '1');
  begin
    process(clk_i)
      variable x : unsigned(G_X_BITS-1 downto 0);
    begin
      if rising_edge(clk_i) then
        x := fm_x1 - 1;
        for l in 0 to G_FILL_W-1 loop
          fm(l) <= '0';
          if l >= to_integer(fm_x0 mod G_FILL_W)
             and (x / G_FILL_W /= fm_x0 / G_FILL_W or l <= to_integer(x mod G_FILL_W)) then
            fm(l) <= '1';
          end if;
        end loop;
      end if;
    end process;
    sf_d(C_SPAN_FM+C_FM-1 downto C_SPAN_FM) <= fm;
    f_fmask_o <= sf_q(C_SPAN_FM+C_FM-1 downto C_SPAN_FM);
  else generate
    f_fmask_o <= (others => '1');
  end generate fm_g;

  -- a span with all pixels of the line, computed one stage before the span FIFO (with planes)
  full_g : if G_FAST_CLEAR generate
    signal lo, hi, x0, x1 : unsigned(G_X_BITS-1 downto 0);
    signal full, full_r   : std_logic := '0';
  begin
    lo   <= resize(win_lo, G_X_BITS) when G_STRIPS else (others => '0');
    hi   <= resize(win_hi, G_X_BITS) when G_STRIPS else lim_r;
    x0   <= fm_x0 when C_PL else w_x0;
    x1   <= fm_x1 when C_PL else w_x1;
    full <= '1' when x0 = lo and x1 = hi else '0';
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        full_r <= full;
      end if;
    end process;
    sf_d(C_SPAN_FC) <= full_r when C_PL else full;
    f_full_o <= sf_q(C_SPAN_FC);
  else generate
    f_full_o <= '0';
  end generate full_g;

  span_fifo : entity work.sgpu_fifo
    generic map (G_WIDTH => sf_d'length, G_DEPTH => G_SPAN_DEPTH, G_QREG => C_PL)
    port map (
      clk_i => clk_i, rst_i => rst_i, clr_i => sf_clr,
      wr_i => sf_wr, d_i => sf_d, full_o => sf_full,
      rd_i => sf_rd, valid_o => sf_valid, q_o => sf_q, level_o => sf_level);

  f_valid_o <= sf_valid and not flush_r;
  sf_rd     <= sf_valid and f_ready_i and not flush_r;
  f_x0_o    <= unsigned(sf_q(G_X_BITS-1 downto 0));
  f_x1_o    <= unsigned(sf_q(2*G_X_BITS-1 downto G_X_BITS));
  f_color_o <= sf_q(C_SPAN_W-1 downto 2*G_X_BITS);
  f_bank_o  <= bank_r;
  f_bank_hi_o <= bank_hi_r;
  f_flush_o <= flush_r;
  f_lend_o  <= lend_r;

  -- span FIFO fields of the planes: flags in the span FIFO; (P, px) of Z and
  -- of R, G, B in the plane FIFO. The plane FIFO has the same write, read and
  -- clear as the span FIFO, thus the same words, but no output register
  -- (the fill unit takes f_p_o and f_dp_o into registers in each clock).
  sfx_g : if C_PL generate
    signal pf_d, pf_q2 : std_logic_vector(C_SPAN_P-1 downto 0);
  begin
    sf_d(C_SPAN_W+2 downto C_SPAN_W) <= w_g & w_zw & w_z;
    f_z_o  <= sf_q(C_SPAN_W);
    f_zw_o <= sf_q(C_SPAN_W+1);
    f_g_o  <= sf_q(C_SPAN_W+2);

    plane_fifo : entity work.sgpu_fifo
      generic map (G_WIDTH => C_SPAN_P, G_DEPTH => G_SPAN_DEPTH, G_QREG => false)
      port map (
        clk_i => clk_i, rst_i => rst_i, clr_i => sf_clr,
        wr_i => sf_wr, d_i => pf_d, full_o => open,
        rd_i => sf_rd, valid_o => open, q_o => pf_q2, level_o => open);

    pk : for k in 0 to 3 generate
      constant C_ON : boolean := (k = 0 and C_Z) or (k > 0 and C_G);
      -- index of the plane in the FIFO
      constant C_I  : natural := (k - 1 + f_b2n(C_Z)) * f_b2n(k > 0) ;
      constant C_O  : natural := 64 * C_I;
    begin
      on_g : if C_ON generate
        pf_d(C_O+63 downto C_O) <= std_logic_vector(w_px(k)) & std_logic_vector(w_p(k));
        f_p_o(k*32+31 downto k*32)  <= pf_q2(C_O+31 downto C_O);
        f_dp_o(k*32+31 downto k*32) <= pf_q2(C_O+63 downto C_O+32);
      else generate
        f_p_o(k*32+31 downto k*32)  <= (others => '0');
        f_dp_o(k*32+31 downto k*32) <= (others => '0');
      end generate on_g;
    end generate pk;
  else generate
    f_z_o  <= '0';
    f_zw_o <= '0';
    f_g_o  <= '0';
    f_p_o  <= (others => '0');
    f_dp_o <= (others => '0');
  end generate sfx_g;

  -----------------------------------------------------------------------------
  -- control
  -----------------------------------------------------------------------------
  ctl : process(clk_i)
    variable ln      : unsigned(G_X_BITS-1 downto 0);
    variable bk      : std_logic;
    variable bk_hi   : std_logic;
    variable todo    : requests_t;
    variable queued  : natural range 0 to requests'length;
    variable slack   : natural range 0 to 3;
    variable start   : boolean;
    variable finish  : boolean;
    variable catch   : boolean;
    variable newfr   : boolean;
    variable strip   : unsigned(1 downto 0);
    variable w_lo    : unsigned(10 downto 0);
  begin
    if rising_edge(clk_i) then
      done_r  <= '0';
      lend_r  <= '0';
      flush_r <= '0';
      frame_r <= '0';
      -- the abort counter counts one clock later (the line compares of an abort drove the enables of its
      -- 32 bits)
      abort_inc <= '0';
      if abort_inc = '1' then
        abort_r <= abort_r + 1;
      end if;
      start   := false;
      finish  := false;
      catch   := false;
      newfr   := false;
      strip   := "00";
      est(1)  <= '0';
      next_r  <= last_r + 1;

      if state /= S_IDLE then
        clks <= clks + 1;
      end if;

      -- merge
      -- The data may change in a bubble: p_v qualifies all uses of p_e.
      p_v <= pick_a or pick_b;
      for i in p_e'range loop
        if pe_s = '1' then
          p_e(i) <= pf_q(i);
        else
          p_e(i) <= n_went(i);
        end if;
      end loop;
      p_ob <= pick_a or n_ob;
      if rd_go = '1' then
        rd_ptr <= rd_ptr + 1;
      end if;
      if pick_a = '1' then
        a_idx <= a_idx + 1;
      end if;

      -- stage P -> stage Q
      q_yok   <= p_yok;
      q_keep  <= p_keep;
      q_e     <= p_next;
      q_s0    <= p_s0;
      q_s1    <= p_s1;
      q_color <= p_color;

      -- stage Q -> stage R
      r_emit  <= q_emit;
      r_x0    <= q_x0c;
      r_x1    <= q_x1c;
      r_color <= q_color;
      if C_PL then
        -- flags of a TRAP (an option that is off gives 0) and planes
        r_z  <= q_fz;
        r_zw <= q_fzw;
        r_g  <= q_fg;
        r_p0 <= q_p0;
        r_px <= q_px;
        r_py <= q_py;
      end if;

      -- span FIFO write
      if sf_wr = '1' then
        spans_r <= spans_r + 1;
      end if;

      -- stage Q: the active array (the write is we, waddr)
      if q_keep = '1' then
        if we = '1' then
          wr_cnt <= wr_cnt + 1;
          if wr_cnt + 1 > amax_r then
            amax_r <= to_unsigned(wr_cnt + 1, 16);
          end if;
          if G_LATE_LIMIT and lim_on = '1' and to_unsigned(wr_cnt, 16) = lim_last then
            lim_full <= '1';
          end if;
        else
          drop_r <= drop_r + 1;
          if G_LATE_LIMIT then
            full_r <= '1';
          end if;
          -- (not for a full plane pool: the next object can have no planes)
          if G_LINE_SKIP and skip_en_i = '1' and plane_room = '1' and state = S_MERGE and merge_end = '0' then
            skp_r <= '1';
          end if;
        end if;
      end if;
      if G_LINE_SKIP and lsk_en = '1' and skip_r = '1' and b_wait = '1' then
        skp_r <= '1';               -- (b_wait: S_MERGE, no merge_end)
      end if;
      if G_LATE_LIMIT then
        lim_last <= limit_i - 1;
        lim_en   <= '1' when limit_i /= 0 and lim_off_i = '0' else '0';
      end if;

      case state is
        when S_IDLE =>
          -- as with G_FOUR_LINES: a start waits until the clock crossing
          -- of done_o is free (a done in flight would drop the next done)
          if not G_FOUR_LINES and pend_v = '1' and done_r = '0' and done_ready_i = '1' then
            start := true;
            ln    := pend_ln;
            bk    := pend_bk;
            catch := f_behind(pend_ln, last_r, next_r);
          end if;
        when S_START =>
          a_idx  <= 0;
          rd_ptr <= 0;
          if frame_r = '1' then
            cnt_a <= 0;
          end if;
          if G_LATE_LIMIT then
            -- skip_r and deadline (the events left) have the values of the start, no object is in the pipeline
            lim_full <= '0';
            if skip_r = '1' then
              late_r <= '1';
            elsif deadline = 3 then
              late_r <= '0';
            end if;
            if frame_r = '1' then
              full_r <= '0';
              lim_on <= '0';
            else
              lim_on <= full_r and lim_en and (skip_r or (late_r and not f_b2sl(deadline = 3)));
            end if;
          end if;
          state <= S_MERGE;
        when S_MERGE =>
          if merge_end = '1' then
            state <= S_DRAIN;
            skp_r <= '0';
          end if;
        when S_DRAIN =>
          -- p_v is 0 here (no pick in the last clock of S_MERGE)
          if p_v = '0' and q_yok = '0' and q_keep = '0' and r_emit = '0'
             and pl_busy = '0' and sf_valid = '0' and f_idle_i = '1' and part_r = '0' then
            if skip_r = '0' then
              done_r <= '1';
              if clks > max_r then
                max_r <= clks;
              end if;
              est(1) <= '1';
              est_t  <= clks;
              est_nf <= est_f0;
            end if;
            -- a pending line starts in S_IDLE (one clock later, short paths)
            finish := true;
            lend_r <= '1';
            sel    <= not sel;
            cnt_a  <= wr_cnt;
            state  <= S_IDLE;
          end if;
      end case;

      -- line events
      if G_FOUR_LINES then
        bk_hi := '0';
        slack := 0;
        queued := request_count;
        todo := requests;
        if ev_i = '1' then
          for i in todo'range loop
            if i < queued and todo(i).events_left > 0 then
              todo(i).events_left := todo(i).events_left - 1;
            end if;
          end loop;
          if deadline > 0 then deadline <= deadline - 1; end if;
          if state /= S_IDLE and not finish and deadline = 1 and skip_r = '0' then
            abort_inc <= '1';
            part_r <= '1';
            skip_r <= '1';
            flush_r <= '1';
            if G_LATE_LIMIT then
              late_r <= '1';
            end if;
          end if;
        end if;
        hd_v      <= f_b2sl(request_count > 0);
        hd_behind <= f_behind(f_ln(requests(0).line), last_r, next_r);
        hd_newfr  <= f_ln(requests(0).line) = 0 or f_ln(requests(0).line) < last_r;
        if state = S_IDLE and hd_v = '1' and done_r = '0' and done_ready_i = '1' then
          start := true;
          hd_v  <= '0';             -- the head and last_r change; the next start comes many clocks later
          ln := f_ln(todo(0).line);
          strip := todo(0).line(G_X_BITS-1 downto G_X_BITS-2);
          bk := todo(0).bank(0);
          bk_hi := todo(0).bank(1);
          if hd_behind then
            catch := true;          -- the request stays in the queue
          else
            slack := todo(0).events_left;
            todo(0 to 2) := todo(1 to 3);
            queued := queued - 1;
          end if;
        end if;
        if ev_i = '1' then
          -- If even walking the lists runs behind by more than four lines,
          -- keep the newest request; queued expired lines never touch RAM.
          if queued = requests'length then
            todo(0 to 2) := todo(1 to 3);
            queued := queued - 1;
            abort_inc <= '1';
            hd_v <= '0';            -- a new head
          end if;
          todo(queued) := (ev_line_i, ev_bank_hi_i & ev_bank_i, 3);
          queued := queued + 1;
        end if;
        requests <= todo;
        request_count <= queued;
      elsif ev_i = '1' then
        if state = S_IDLE and done_r = '0' and done_ready_i = '1' then
          -- the newest event wins over a pending one
          start := true;
          ln    := ev_line_i;
          bk    := ev_bank_i;
          catch := f_behind(ev_line_i, last_r, next_r);
          if catch then             -- the event waits
            pend_v  <= '1';
            pend_ln <= ev_line_i;
            pend_bk <= ev_bank_i;
          end if;
        elsif state = S_IDLE or finish then
          -- the done crossing is busy, or the line is complete in this
          -- clock (no abort): the newest event waits
          pend_v  <= '1';
          pend_ln <= ev_line_i;
          pend_bk <= ev_bank_i;
        else
          -- the line is late: stop its spans, complete the merge, then start
          if skip_r = '0' then
            abort_inc <= '1';
            part_r  <= '1';         -- done for the partial line after the flush
          end if;
          skip_r  <= '1';
          flush_r <= '1';
          pend_v  <= '1';
          pend_ln <= ev_line_i;
          pend_bk <= ev_bank_i;
        end if;
      end if;

      -- partial line: the fill unit is idle after the flush
      if part_r = '1' and flush_r = '0' and f_idle_i = '1' then
        part_r <= '0';
        done_r <= '1';
      end if;

      -- A line without a walk (a dropped request) comes first, without spans and without done:
      -- the merge and the edge walk then see each line of the frame, as the list order needs it.
      -- newfr is the same for ln before and after the change (timing: before it).
      if G_FOUR_LINES then
        -- only the registered queue head can start
        newfr := hd_newfr;
      elsif start then
        newfr := ln = 0 or ln < last_r;
      end if;
      if catch then
        if newfr then
          ln := (others => '0');
        else
          ln := next_r;
        end if;
      end if;
      if start then
        if not catch then
          pend_v <= '0';
        end if;
        skip_r  <= '0';
        line_r  <= ln;
        bank_r  <= bk;
        if G_FOUR_LINES then
          bank_hi_r <= bk_hi;
          deadline <= slack;
          if catch then
            skip_r <= '1';
          elsif slack = 0 then
            skip_r <= '1';
            abort_inc <= '1';
          end if;
        elsif catch then
          skip_r <= '1';
        end if;
        last_r  <= ln;
        lsk_en  <= late_skip_i and not f_b2sl(newfr);
        wr_cnt  <= 0;
        clks    <= to_unsigned(1, clks'length);
        state   <= S_START;
        if width_i = 0 or width_i > G_MAX_WIDTH then
          lim_r <= to_unsigned(G_MAX_WIDTH, G_X_BITS);
        else
          lim_r <= width_i;
        end if;
        if newfr then
          frame_r <= '1';           -- S_START clears the active list
        end if;
        if G_STRIPS then
          strip_r <= strip;
          est_f0  <= f_b2sl(newfr);
          keep_r  <= strip(1);
          if strip = 0 then
            win_lo <= (others => '0');
            win_hi <= to_unsigned(G_MAX_WIDTH, 11);
            if width_i /= 0 and width_i < G_MAX_WIDTH then
              win_hi <= resize(width_i, 11);
            end if;
          elsif newfr then
            w_lo := (others => '0');
            if strip /= 1 then
              w_lo := win_hi;
            end if;
            win_lo <= w_lo;
            win_hi <= w_lo + (strip_w_i & "00000");
          end if;
        end if;
      end if;

      if clear_i = '1' then
        abort_r <= (others => '0');
        abort_inc <= '0';
        max_r   <= (others => '0');
        spans_r <= (others => '0');
        drop_r  <= (others => '0');
        amax_r  <= (others => '0');
      end if;
      if rst_i = '1' then
        state  <= S_IDLE;
        cnt_a  <= 0;
        pend_v <= '0';
        request_count <= 0;
        hd_v   <= '0';
        deadline <= 0;
        skip_r <= '0';
        p_v    <= '0';
        q_yok  <= '0';
        q_keep <= '0';
        r_emit <= '0';
        part_r <= '0';
        done_r <= '0';
        lend_r <= '0';
        late_r <= '0';
        full_r <= '0';
        lim_on <= '0';
        lim_full <= '0';
        skp_r  <= '0';
      end if;
    end if;
  end process ctl;

  frame_o      <= frame_r;
  done_o       <= done_r;
  late_g : if G_STRIPS generate
    late_p : process(clk_i)
      variable l3 : unsigned(16 downto 0);
    begin
      if rising_edge(clk_i) then
        l3    := resize(line_clks_i, 17) + (resize(line_clks_i, 16) & '0');
        lag_d <= signed('0' & lag) - signed(resize(line_clks_i, 18));
        est(2 to 3) <= est(1 to 2);
        if est(2) = '1' then
          lag <= resize(est_t, 17);
          if lag_d >= 0 and est_nf = '0' then
            lag <= unsigned(lag_d(16 downto 0)) + est_t;
          end if;
        end if;
        if est(3) = '1' and lag >= l3 and late_c /= x"FFFF" then
          late_c <= late_c + 1;
        end if;
        if clear_i = '1' or rst_i = '1' then
          late_c <= (others => '0');
        end if;
        if rst_i = '1' then
          est(2 to 3) <= "00";
        end if;
      end if;
    end process late_p;
  end generate late_g;
  late_o       <= late_c;

  done_line_o  <= strip_r & line_r(G_X_BITS-3 downto 0) when G_STRIPS else line_r;
  frame_keep_o <= keep_r;
  win_lo_o     <= win_lo;
  win_hi_o     <= win_hi;
  done_bank_o  <= bank_r;
  done_bank_hi_o <= bank_hi_r;
  abort_o      <= abort_r;
  max_clks_o   <= max_r;
  spans_o      <= spans_r;
  drop_o       <= drop_r;
  active_max_o <= amax_r;

end architecture rtl;
