-------------------------------------------------------------------------------
-- Title      : Fill unit (spans into the line buffer, blend "over")
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_fill_unit.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The fill unit (doc/ARCHITECTURE.md sections 11 and 14). It
--   takes solid spans (x0, x1, color) and writes them into the line buffer
--   with the blend "over" (premultiplied). Each span keeps the value of
--   bank_i at the time the unit takes it:
--     dst = min(255, src + div255(dst * (255 - A_src)))  for A, R, G, B
--   The caller clips the span: x0 < x1 <= the line width.
--
--   Opaque span (A = 255): one write for each word, one word in each clock.
--   Translucent span: a read, the blend and a write for each word. The fill
--   port of the line buffer has one access in each clock, thus the rate is
--   one word in two clocks.
--
--   Pipeline of a translucent word (issue in clock t):
--     t      read of the word
--     t + 1  read data -> register (q_r)
--     t + 2  products dst * (255 - A) * 257 -> register (DSP48 M
--            register; the value 255 - A is a register of stage 2)
--     t + 3  div255 = (product + 128 * 257) >> 16 -> register (DSP48 P
--            register; no adders in the fabric)
--     t + 4  sum and saturation -> register
--     t + 5  write of the word (this write has priority on the port)
--   A word is not issued while an older word of the same bank and address is
--   in the pipeline (two spans that touch the same word). The rate of this
--   case is lower, the result is correct.
--
--   flush_i stops the current span and removes the words in the pipeline
--   (line abort). idle_o is 1 when no span and no word is in work.
--
--   options (doc/ARCHITECTURE.md sections 7.5, 13.6 to 13.8):
--   G_GOURAUD: a span with s_g_i = 1 has 3 color planes (R, G, B). s_p_i has
--   the plane values P at the first pixel of the start word (x0 rounded down
--   to a multiple of G_FILL_W), s_dp_i the change px for each pixel (32 bits
--   each: Z, R, G, B from the low bits). Lane l of word w gets
--   P + px * (G_FILL_W * (w - w0) + l) (uint32 wrap, the same as
--   p0 + px * x + py * y of sgpu_list.h). Channel = clamp((int32) P >> 16,
--   0, 255), alpha from s_color_i.
--   G_ZBUFFER: a span with s_z_i = 1 has the Z plane (plane 0): depth =
--   P >> 16. The unit reads the Z word (sgpu_zbuf) at the issue of the word,
--   compares depth < Z for each lane in stage 2 and writes only the lanes
--   that pass (the compare result is a register of stage 3, it does not go
--   into the enable of the line buffer). With s_zw_i = 1, the Z of these
--   lanes becomes depth (Z write in stage 5, with the color write).
--   An opaque span with Z or G uses the pipeline without the read of the
--   line buffer (no blend, 255 - A = 0): its issue does not use the port,
--   thus the rate stays one word in each clock (if no other span touches
--   the same word in the pipeline). A translucent span with Z or G has the
--   rate of a translucent span.
--   Z lines: two banks of the Z RAM, independent of bank_i. lend_i (the line
--   walker completed a line, the fill unit is idle) gives the Z bank of the
--   line free and selects the other bank. The unit then clears the free bank
--   (0xFFFF to the words 0 .. zhi - 1, zhi = 1 + the last word with a Z
--   write in the line) on the write port of the Z RAM in the clocks without
--   a Z write. A bank without a Z write needs no clear. Thus each line
--   starts with Z = 0xFFFF and the fill needs no clear pass. A span with Z
--   waits while its bank is not clear (after a reset: all words of both
--   banks, or after a very short line at full Z write load).
--   zfail_o counts the pixels that fail the Z test.
--   Timing with the planes (G_ZBUFFER or G_GOURAUD): the hazard and the
--   last word flag are registers that are computed one clock before (the
--   same result), the plane registers follow the take and the issue one
--   clock later, and the lane values are computed in stage 2. The rate does
--   not change.
--   G_SPLIT_COLOR: the line buffer has a bank for the even and a bank for the
--   odd words, and a second (read) address. The read of a translucent word
--   and the write of stage 5 then occur in the same clock if their words have
--   different parities, else the read waits one clock.
--   G_COLOR_HOLD (with G_SPLIT_COLOR): a hold register for one color write.
--   When the write of stage 5 has the parity of the read in the same clock,
--   the write goes into the hold register and the read does not wait. In each
--   clock, one write of the hold register or of stage 5 occurs (the older
--   first) in the bank that the read does not use; the other write stays in
--   (or goes into) the hold register. A read waits only if both the hold
--   register and stage 5 have the parity of the read. The hold register is
--   empty again after a clock without a read or with a read of the other
--   parity. Words of the same address have the same parity, thus their
--   writes keep their order. A translucent word waits (hazard) while the hold
--   register has the write of its address, an opaque word written at the
--   issue waits while the hold register is not empty. The Z RAM is not
--   changed (its write stays in stage 5). idle_o includes the hold register.
--
--   G_LANE_HAZ (with the planes): a word waits for an older word of the same
--   bank and address only if both write a common lane. All writes (color, Z,
--   stencil) have an enable for each lane, and a lane reads only its own old
--   values, thus words without a common lane are independent. The spans of
--   two neighbour triangles share the word at their edge but no pixel: before,
--   about one third of the clocks of a busy line were such waits (features
--   L1). s_fmask_i has the lanes of a span in its first word.
--
--   G_FAST_CLEAR: the first span of a line can be the clear of the complete line (s_full_i: it has all pixels
--   of the line, opaque, without Z, planes, stencil, protected bytes, blend code and logic operation). The unit
--   then does not write its words: it gives its color to key_o and issues one word. The bank of the line buffer
--   is empty (zero) at the start of a line, and the line buffer stores pixel XOR key: the unit does the XOR for
--   its reads and writes, sgpu_line_buffer for the pixel port. Thus each word without a write has the color of
--   the clear. key_o keeps its value until lend_i, then it is 0 (no
--   clear). opaque_o counts one word for such a span.
--
--   Timing round 2026-12-16: the factor modes and the dst = 0 condition of
--   G_BLEND_FULL are registers of stage 2; the stencil storage reads in
--   stage 1 (G_EARLY_READ) and writes from a register; G_TEXTURE and
--   G_PATTERN compute the coverage in stage 1 from registered lane
--   coordinates (texture_g) and take the A4 alpha from a table of the span.
--   Area round 2026-12-22: the table is distributed RAM (a4_tab_g), not
--   flip-flops. It is loaded only for a span with a coverage other than 0 and
--   15 (gradient with bit 3 of the mode word, A4 texture) and only if its
--   alpha is not that of the table: such a span waits 15 clocks more.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;
use work.sgpu_pattern_pkg.all;

entity sgpu_fill_unit is
  generic (
    G_FILL_W    : positive := 4;
    G_MAX_WIDTH : positive := 1280;
    G_X_BITS    : positive := 13;
    G_ZBUFFER   : boolean  := false;
    G_GOURAUD   : boolean  := false;
    G_Z_FORWARD : boolean  := false;
    G_BLEND_FULL : boolean := false;
    G_Z_FORWARD_2 : boolean := false;
    G_ZFUNC : boolean := false;
    G_SPLIT_COLOR : boolean := false;
    G_COLOR_HOLD : boolean := false;
    G_COLOR_MASK : boolean := false;
    G_LOGIC_OP : boolean := false;
    G_STENCIL : boolean := false;
    -- n-bit stencil: the TRAP control bits 3:0 select one
    -- of 16 GL states of the table (st_tab_*), taken over at the list swap
    G_STENCIL_BITS : positive := 1;
    -- n-bit stencil (G_STENCIL_BITS > 1) in a block RAM (timing and area
    -- round 2026-12-17: one RAMB36 instead of about 700 LUT RAM and their
    -- read mux); false: distributed RAM
    G_STENCIL_BRAM : boolean := true;
    -- lb_q_i comes from the output registers of the line buffer RAMs (two
    -- clocks after the read, sgpu_line_buffer G_F_REG): q_r is lb_q_i without
    -- a register of the fill unit
    G_LB_QREG : boolean := false;
    -- G_TEXTURE: one-bit glyph texture, G planes 1 and 2
    -- are u and v; texel 0 drops the pixel before stencil, depth and color
    G_TEXTURE : boolean := false;
    G_TEX_W_BITS : positive := 8;
    G_TEX_H_BITS : positive := 6;
    -- G_TEX_A4 (D3 step 3, needs G_TEXTURE and G_BLEND_FULL): 4-bit
    -- coverage; a textured span with a blend code takes A * t * 17 / 255
    -- as its source alpha
    G_TEX_A4 : boolean := false;
    -- G_PATTERN (D2, needs G_GOURAUD): a textured span with a mode word
    -- (G plane 2, P >> 16) other than 0 takes a procedural pattern of
    -- (u, v) (sgpu_pattern_pkg) instead of the texture RAM
    G_PATTERN : boolean := false;
    -- G_LANE_HAZ: a word waits for an older word of the same address only if
    -- both write a common lane (with the planes; needs no other option). The
    -- spans of neighbour triangles share a word but no lane.
    G_LANE_HAZ : boolean := false;
    -- G_FAST_CLEAR: an opaque span with all pixels of the line, the first span of the line, takes one clock (key_o)
    G_FAST_CLEAR : boolean := false
    );
  port (
    clk_i       : in  std_logic;
    rst_i       : in  std_logic;
    flush_i     : in  std_logic;
    bank_i      : in  std_logic;
    -- spans
    s_valid_i   : in  std_logic;
    s_ready_o   : out std_logic;
    s_x0_i      : in  unsigned(G_X_BITS-1 downto 0);
    s_x1_i      : in  unsigned(G_X_BITS-1 downto 0);
    -- G_LANE_HAZ: the lanes of the span in its first word (all lanes: correct, but more waits)
    s_fmask_i   : in  std_logic_vector(G_FILL_W-1 downto 0) := (others => '1');
    -- G_FAST_CLEAR: the span has all pixels of the line; clear color of the line: valid (= the alpha bits), R, G, B
    s_full_i    : in  std_logic := '0';
    key_o       : out std_logic_vector(24 downto 0);
    s_color_i   : in  argb_t;
    -- Z test, Z write, color planes; plane values (Z, R, G, B)
    s_z_i       : in  std_logic := '0';
    s_zw_i      : in  std_logic := '0';
    s_g_i       : in  std_logic := '0';
    s_p_i       : in  std_logic_vector(127 downto 0) := (others => '0');
    s_dp_i      : in  std_logic_vector(127 downto 0) := (others => '0');
    lend_i      : in  std_logic := '0';
    idle_o      : out std_logic;
    -- counters (words)
    opaque_o    : out unsigned(31 downto 0);
    blend_o     : out unsigned(31 downto 0);
    zfail_o     : out unsigned(31 downto 0);
    clear_i     : in  std_logic;
    -- line buffer, fill port
    lb_en_o     : out std_logic;
    lb_we_o     : out std_logic;
    lb_bank_o   : out std_logic;
    lb_word_o   : out unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    lb_mask_o   : out std_logic_vector(G_FILL_W-1 downto 0);
    lb_data_o   : out std_logic_vector(G_FILL_W*32-1 downto 0);
    lb_q_i      : in  std_logic_vector(G_FILL_W*32-1 downto 0);
    -- Z RAM (sgpu_zbuf, G_ZBUFFER)
    zr_bank_o   : out std_logic;
    zr_word_o   : out unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    zr_q_i      : in  std_logic_vector(G_FILL_W*16-1 downto 0) := (others => '1');
    zw_en_o     : out std_logic_vector(G_FILL_W-1 downto 0);
    zw_bank_o   : out std_logic;
    zw_word_o   : out unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    zw_d_o      : out std_logic_vector(G_FILL_W*16-1 downto 0);
    s_blend_full_i : in std_logic := '0';
    s_src_factor_i, s_dst_factor_i : in unsigned(3 downto 0) := (others => '0');
    s_zfunc_i : in unsigned(2 downto 0) := (others => '0');
    bank_hi_i : in std_logic := '0';
    lb_bank_hi_o, lb_read_o, lb_read_bank_o, lb_read_bank_hi_o : out std_logic := '0';
    lb_read_word_o : out unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0)
      := (others => '0');
    -- G_COLOR_HOLD: the port of each parity bank of the line buffer (sgpu_line_buffer
    -- G_PARITY_PORTS); index k * G_FILL_W + l is lane l of parity k (k = word bit 0)
    pp_en_o   : out std_logic_vector(2*G_FILL_W-1 downto 0) := (others => '0');
    pp_we_o   : out std_logic_vector(1 downto 0) := (others => '0');
    pp_bank_o : out std_logic_vector(1 downto 0) := (others => '0');
    pp_hi_o   : out std_logic_vector(1 downto 0) := (others => '0');
    pp_word_o : out unsigned(2*f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0) := (others => '0');
    pp_data_o : out std_logic_vector(2*G_FILL_W*32-1 downto 0) := (others => '0');
    pp_rpar_o : out std_logic := '0';
    s_preserve_i : in std_logic_vector(3 downto 0) := (others => '0');
    s_logic_i : in std_logic_vector(4 downto 0) := (others => '0');
    s_stencil_i : in std_logic_vector(10 downto 0) := (others => '0');
    s_tex_i : in std_logic := '0';
    st_tab_we_i : in std_logic := '0';
    st_tab_idx_i : in unsigned(3 downto 0) := (others => '0');
    st_tab_data_i : in std_logic_vector(35 downto 0) := (others => '0');
    st_tab_swap_i : in std_logic := '0';
    tex_we_i : in std_logic := '0';
    tex_waddr_i : in unsigned(G_TEX_W_BITS+G_TEX_H_BITS-4 downto 0) := (others => '0');
    tex_wdata_i : in std_logic_vector(31 downto 0) := (others => '0')
    );
end entity sgpu_fill_unit;

architecture rtl of sgpu_fill_unit is

  constant C_WORDS     : natural := (G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W;
  constant C_WORD_BITS : natural := f_clog2(C_WORDS);
  constant C_W         : natural := G_FILL_W;
  constant C_PL        : boolean := G_ZBUFFER or G_GOURAUD;

  subtype word_t is unsigned(C_WORD_BITS-1 downto 0);
  subtype mask_t is std_logic_vector(C_W-1 downto 0);
  subtype data_t is std_logic_vector(C_W*32-1 downto 0);
  type prod_t is array (0 to C_W*4-1) of unsigned(23 downto 0);
  -- planes (0 Z, 1 R, 2 G, 3 B) and lanes
  type pl32_t is array (0 to 3) of unsigned(31 downto 0);
  type off_t is array (0 to 3, 0 to C_W-1) of unsigned(31 downto 0);
  type lv_t is array (0 to 3, 0 to C_W-1) of unsigned(15 downto 0);   -- bits 31:16 of the lane values
  type z16_t is array (0 to C_W-1) of unsigned(15 downto 0);
  type rgb_t is array (0 to C_W-1) of std_logic_vector(23 downto 0);

  -- current span
  signal cur_v      : std_logic := '0';
  signal cur_word   : word_t := (others => '0');
  signal cur_last   : word_t := (others => '0');
  signal cur_x0     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal cur_x1     : unsigned(G_X_BITS-1 downto 0) := (others => '0');
  signal cur_color  : argb_t := (others => '0');
  signal cur_opaque : std_logic := '0';
  signal cur_bank   : std_logic := '0';
  signal cur_bank_hi : std_logic := '0';
  signal bank_hi : std_logic_vector(1 to 5) := (others => '0');
  -- the span flags and planes (constant without the options)
  signal cur_z      : std_logic := '0';
  signal cur_zw     : std_logic := '0';
  signal cur_g      : std_logic := '0';
  signal cur_pipe   : std_logic := '0';      -- opaque with Z or G: pipeline without the read
  signal cur_direct : std_logic := '0';      -- opaque, written at the issue
  signal cur_full  : std_logic := '0';
  signal cur_sf, cur_df : unsigned(3 downto 0);
  signal full_s1, full_s2 : std_logic := '0';
  signal sf_s1, df_s1, sf_s2, df_s2 : unsigned(3 downto 0);
  signal dz_s2 : std_logic := '0';   -- stage 2: dst = 0 (premultiplied opaque), from stage 1
  signal full_data, full_raw : data_t;
  signal full_in : std_logic;
  signal clr_in  : std_logic;                -- G_FAST_CLEAR: the span at the input is a clear of the line
  signal first_r : std_logic := '1';         -- no span of the line yet
  signal key_r   : std_logic_vector(24 downto 0) := (others => '0');
  signal key_w, st5_store : data_t;          -- key for all lanes; the word of stage 5 as the line buffer stores it
  signal cur_store : argb_t;                 -- the color of an opaque word as the line buffer stores it
  signal cur_next : word_t := (others => '0');   -- G_FAST_CLEAR: cur_word + 1 (a register: short path to hz_r)
  signal take_en  : std_logic;                   -- G_FAST_CLEAR: take without the issue (kept: take is one LUT after the issue)
  function f_expand(k : std_logic_vector(24 downto 0)) return std_logic_vector is
  begin
    return (31 downto 24 => k(24)) & k(23 downto 0);
  end function f_expand;
  -- planes: one clock after cur_word (the take and the issue go to the plane
  -- registers through iss_r and tk_r, thus they do not drive the adders and
  -- the many plane registers combinationally)
  signal acc        : pl32_t := (others => (others => '0'));   -- plane values at lane 0 of the word of stage 1
  signal off        : off_t := (others => (others => (others => '0')));   -- px * lane
  signal step       : pl32_t := (others => (others => '0'));   -- px * G_FILL_W
  signal hd_p       : pl32_t := (others => (others => '0'));   -- s_p_i and s_dp_i of the last clock
  signal hd_dp      : pl32_t := (others => (others => '0'));
  signal iss_r      : std_logic := '0';
  signal tk_r       : std_logic := '0';

  -- pipeline of the translucent words: stage 1 (read), 2 (q_r), 3 (products),
  -- 4 (div255), 5 (sum, write)
  type stage_t is record
    v     : std_logic;
    bank  : std_logic;
    word  : word_t;
    mask  : mask_t;
    color : argb_t;
    z     : std_logic;
    zw    : std_logic;
    g     : std_logic;
  end record stage_t;
  constant C_STAGE0 : stage_t := ('0', '0', (others => '0'), (others => '0'), (others => '0'), '0', '0', '0');
  signal st1, st2, st3, st4, st5 : stage_t := C_STAGE0;
  signal q_r   : data_t := (others => '0');
  type inv_t is array (0 to 3) of unsigned(7 downto 0);
  signal inv_r : inv_t := (others => (others => '0'));
  type preserve_t is array (0 to 4) of std_logic_vector(3 downto 0);
  signal preserve : preserve_t := (others => (others => '0'));
  type logic_pipe_t is array (0 to 4) of std_logic_vector(4 downto 0);
  signal logic_pipe : logic_pipe_t := (others => (others => '0'));
  signal logic_result : data_t := (others => '0');
  signal depth_ok, stencil_ok : mask_t;
  signal tex_ok : mask_t := (others => '1');   -- G_TEXTURE: texel of the lane (1 without texture)
  signal tex_s2 : std_logic := '0';            -- the span of stage 2 is textured (flat color)
  signal tex_cur : std_logic := '0';           -- the current span is textured
  signal tex_wait : std_logic := '0';          -- no issue in the clock of tk_r (see texture_g)
  signal tab_wait : std_logic := '0';          -- the alpha table is loaded, no issue (see a4_tab_g)
  signal tab_need : std_logic;                 -- in the clock of tk_r: the span has coverages other than 0 and 15
  signal a4_q : std_logic_vector(8*C_W-1 downto 0);   -- stage 2: f_a4 of the span alpha and the coverage of the lane
  attribute keep : string;
  signal lane2  : mask_t;                      -- st2.mask and tex_ok
  signal tex_t4 : std_logic_vector(4*C_W-1 downto 0) := (others => '1');   -- coverage of each lane
  signal stencil_ctrl : std_logic_vector(10 downto 0);
  signal prod  : prod_t := (others => (others => '0'));
  -- the products use DSP48 slices, LUT multipliers limit the clock
  attribute use_dsp : string;
  attribute use_dsp of prod : signal is "yes";
  -- div255(x) = ((x + 128) * 257) >> 16 (the same value as f_div255 for
  -- all x = a * b, see sgpu_pkg): the product with (255 - A) * 257 and the
  -- constant are in the DSP48 (M and P register), no adders in the fabric
  signal div_p : prod_t := (others => (others => '0'));
  attribute use_dsp of div_p : signal is "yes";
  signal sum_r : data_t := (others => '0');
  -- values of the stages
  signal lv2   : lv_t;
  signal lv32  : off_t := (others => (others => (others => '0')));   -- acc + off, in DSP48 (A:B + C, P register)
  attribute use_dsp of off  : signal is "yes";
  attribute use_dsp of lv32 : signal is "yes";
  signal dep3, dep4, dep5 : z16_t := (others => (others => '0'));
  signal zq_r  : z16_t := (others => (others => '1'));
  signal z_forward_mask : mask_t := (others => '0');
  signal z_forward_data : z16_t;
  signal z_match3, z_match4, z_match5 : boolean;
  signal zfunc_cur, zfunc_s1, zfunc_s2 : unsigned(2 downto 0);
  signal col3, col4 : rgb_t := (others => (others => '0'));
  signal zfail_r : unsigned(31 downto 0) := (others => '0');
  -- Z lines: bank of the line, banks to clear, used words, clear in work
  type zhi_t is array (0 to 1) of unsigned(C_WORD_BITS downto 0);
  signal zb       : std_logic := '0';
  signal dirty    : std_logic_vector(1 downto 0) := "11";
  signal zhi      : zhi_t := (others => to_unsigned(C_WORDS, C_WORD_BITS+1));
  signal clr_v    : std_logic := '0';
  signal clr_bank : std_logic := '0';
  signal clr_word : word_t := (others => '0');
  signal clr_end  : word_t := (others => '0');                  -- the last word of the clear
  signal zblk     : std_logic;
  signal z_wr     : std_logic;

  signal issue     : std_logic;
  signal hazard    : std_logic;
  signal hz_r      : std_logic := '0';     -- hazard of the next clock (with the planes)
  signal il_r      : std_logic := '0';     -- cur_word = cur_last (with the planes)
  signal is_last   : std_logic;
  -- lanes of stage 3 that failed the Z test: zd3 without the stencil test, zs3 the stencil test; zf4 both, in stage 4
  signal zd3, zs3, zf4 : mask_t := (others => '0');
  attribute extract_set : string;
  attribute extract_set of zs3 : signal is "no";     -- the stencil test is late, the set input has a long setup
  signal nf_r      : natural range 0 to C_W := 0;   -- Z test fails of stage 5 (count of zf4)
  signal cur_mask  : mask_t;
  signal cur_first : std_logic := '0';     -- cur_word is the first word of the span
  signal cur_l0    : natural range 0 to C_W-1 := 0;   -- lane of x0 in the first word
  signal cur_l1    : natural range 0 to C_W-1 := 0;   -- lane of x1 - 1 in the last word
  signal take      : std_logic;
  -- G_COLOR_HOLD: the hold register and the choice of the color write
  signal hold      : stage_t := C_STAGE0;     -- color is not used
  signal hold_hi   : std_logic := '0';
  signal hold_data : data_t := (others => '0');
  signal st5_data  : data_t;
  signal cur_rd    : std_logic;               -- the current word reads the color
  signal rd_try    : std_logic;               -- it can issue, if the port permits
  signal hold_blk  : std_logic;               -- hold register and stage 5 have the parity of the read
  signal rd_now    : std_logic;               -- read of the color in this clock
  signal pg, pg_x, pg_rd1, pg_id0 : std_logic;  -- G_COLOR_HOLD, parity ports: see pp_g
  attribute keep of pg, pg_rd1, take_en : signal is "true";
  signal h_wr      : std_logic;               -- write of the hold register in this clock
  signal s_wr      : std_logic;               -- write of stage 5 in this clock
  signal to_hold   : std_logic;               -- stage 5 goes into the hold register
  signal hold_keep : std_logic;               -- the hold register keeps its write
  signal opaque_r  : unsigned(31 downto 0) := (others => '0');
  signal blend_r   : unsigned(31 downto 0) := (others => '0');

  function word_of(x : unsigned) return word_t is
  begin
    return resize(x / C_W, C_WORD_BITS);
  end function word_of;

  function replicate(c : argb_t) return data_t is
    variable d : data_t;
  begin
    for l in 0 to C_W-1 loop
      d(l*32+31 downto l*32) := c;
    end loop;
    return d;
  end function replicate;

  function same(s : stage_t; b : std_logic; w : word_t) return boolean is
  begin
    return s.v = '1' and s.bank = b and s.word = w;
  end function same;

  constant C_M0 : mask_t := (others => '0');
  -- G_LANE_HAZ: the stage writes the word, and a lane of m
  function samel(s : stage_t; b : std_logic; w : word_t; m : mask_t) return boolean is
  begin
    return same(s, b, w) and (not G_LANE_HAZ or (s.mask and m) /= C_M0);
  end function samel;

  function depth_pass(fn : unsigned(2 downto 0); src, dst : unsigned(15 downto 0)) return boolean is
  begin
    case fn is
      when "001" => return src <= dst;
      when "010" => return src = dst;
      when "011" => return src > dst;
      when "100" => return src >= dst;
      when "101" => return src /= dst;
      when "110" => return true;
      when others => return src < dst;
    end case;
  end function depth_pass;

  function to_sl(b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function to_sl;

  -- d * l (mod 2^32) with at most one adder
  function times(d : unsigned(31 downto 0); l : natural) return unsigned is
  begin
    case l is
      when 0 => return to_unsigned(0, 32);
      when 1 => return d;
      when 2 => return shift_left(d, 1);
      when 3 => return shift_left(d, 1) + d;
      when 4 => return shift_left(d, 2);
      when 5 => return shift_left(d, 2) + d;
      when 6 => return shift_left(d, 2) + shift_left(d, 1);
      when 7 => return shift_left(d, 3) - d;
      when others => return resize(d * l, 32);
    end case;
  end function times;

  -- clamp((int32) P >> 16, 0, 255) from P(31:16)
  function clamp8(h : unsigned(15 downto 0)) return std_logic_vector is
  begin
    if h(15) = '1' then
      return x"00";
    elsif h(14 downto 8) /= 0 then
      return x"FF";
    end if;
    return std_logic_vector(h(7 downto 0));
  end function clamp8;

begin

  zfunc_g : if G_ZBUFFER and G_ZFUNC generate
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if take = '1' then
          zfunc_cur <= s_zfunc_i;
        end if;
        zfunc_s1 <= zfunc_cur;
        zfunc_s2 <= zfunc_s1;
      end if;
    end process;
  end generate zfunc_g;

  lv2_g : for k in 0 to 3 generate
    lane_g : for l in 0 to C_W-1 generate
      lv2(k, l) <= lv32(k, l)(31 downto 16);
    end generate lane_g;
  end generate lv2_g;

  -- A masked opaque span also needs a destination read. Use the same
  -- interlocks as a blend, including the early next-span hazard checks.
  full_in <= '1' when (G_BLEND_FULL and s_blend_full_i = '1') or
                      (G_COLOR_MASK and s_preserve_i /= "0000") or
                      (G_LOGIC_OP and s_logic_i(4) = '1') else '0';
  clr_in <= s_full_i and first_r when G_FAST_CLEAR and full_in = '0' and s_color_i(31 downto 24) = x"FF"
            and not (G_ZBUFFER and s_z_i = '1') and not (G_GOURAUD and s_g_i = '1')
            and not (G_STENCIL and s_stencil_i(10 downto 9) /= "00") else '0';
  key_o  <= key_r;
  depth_g : for l in 0 to C_W-1 generate
    depth_ok(l) <= '0' when (G_STENCIL and stencil_ctrl(10) = '1') or
      (G_ZBUFFER and st2.z = '1' and
       ((G_ZFUNC and not depth_pass(zfunc_s2, lv2(0, l), zq_r(l))) or
        (not G_ZFUNC and not (lv2(0, l) < zq_r(l))))) else '1';
  end generate;
  lane2 <= st2.mask and tex_ok;
  texture_g : if G_TEXTURE or G_PATTERN generate
    -- Timing: the coverage of a lane is a register of stage 2.
    -- The lane coordinates u, v (planes 1, 2) of the word of stage 1 are
    -- registers (eu, ev: the running value acc_n of cur_word plus the lane
    -- offset, at the issue), the pattern and the texture RAM work in stage
    -- 1, t4_r has the coverage in stage 2. acc_n and off are loaded at tk_r;
    -- a textured span thus does not issue in the clock of tk_r (tex_wait,
    -- one clock for each textured span). The mode word is the value of
    -- plane 3 at the start of the span (constant along the span: px = 0).
    signal s1 : std_logic := '0';
    type ln16_t is array (0 to C_W-1) of unsigned(15 downto 0);
    signal acc_n : pl32_t := (others => (others => '0'));
    signal eu, ev : ln16_t := (others => (others => '0'));
    signal mode_c : unsigned(15 downto 0) := (others => '0');
    type cfgs_t is array (0 to C_W-1) of pat_cfg_t;
    signal cfg1 : cfgs_t;               -- one copy for each lane (fanout)
    signal tex_tk : std_logic := '0';   -- G_FAST_CLEAR: tk_r and tex_cur as a register
    signal ram1 : std_logic := '0';     -- mode type 0: texture RAM (stage 1)
    signal u, v : std_logic_vector(16*C_W-1 downto 0);
    signal ram_t4, t4 : std_logic_vector(4*C_W-1 downto 0) := (others => '1');
    signal t4_r : std_logic_vector(4*C_W-1 downto 0) := (others => '1');
    -- the last OR goes into the D input (the set input has a long setup)
    attribute extract_reset : string;
    attribute extract_reset of t4_r : signal is "no";
    -- the coverage goes to the color and to the factors of its lane (1.9 ns of route in an earlier build)
    attribute max_fanout : integer;
    attribute max_fanout of t4_r : signal is 12;
    signal texel : mask_t;
  begin
    assert G_GOURAUD report "G_TEXTURE and G_PATTERN require G_GOURAUD" severity failure;
    -- the same value in both forms: the register is the shorter path with G_FAST_CLEAR, the AND without it (OOC synthesis)
    tex_wait <= tex_tk or tab_wait when G_FAST_CLEAR else (tk_r and tex_cur) or tab_wait;
    -- the mode word is in hd_p(3) in the clock of tk_r (then in mode_c)
    tab_need <= '1' when tex_cur = '1'
                and ((G_PATTERN and hd_p(3)(18 downto 16) = "111" and hd_p(3)(19) = '1')
                     or (G_TEX_A4 and (not G_PATTERN or hd_p(3)(18 downto 16) = "000"))) else '0';
    process(clk_i)
      variable c : pat_cfg_t;
    begin
      if rising_edge(clk_i) then
        if take = '1' then tex_cur <= s_tex_i and s_g_i; end if;   -- u, v and the mode are G planes
        tex_tk <= take and s_tex_i and s_g_i;
        s1 <= tex_cur;
        tex_s2 <= s1;
        for k in 1 to 2 loop
          if tk_r = '1' then
            acc_n(k) <= hd_p(k);
          elsif issue = '1' then
            acc_n(k) <= acc_n(k) + step(k);
          end if;
        end loop;
        for l in 0 to C_W-1 loop
          if l = 0 then
            eu(l) <= acc_n(1)(31 downto 16);
            ev(l) <= acc_n(2)(31 downto 16);
          else
            eu(l) <= resize(shift_right(acc_n(1) + off(1, l), 16), 16);
            ev(l) <= resize(shift_right(acc_n(2) + off(2, l), 16), 16);
          end if;
        end loop;
        if tk_r = '1' then
          mode_c <= hd_p(3)(31 downto 16);
        end if;
        c := f_pat_cfg(mode_c);
        if G_TEXTURE and (not G_PATTERN or c.typ = "000") then
          c := f_pat_cfg(x"0000");
          c.inv_h := '0';                  -- the pattern gives 0: the coverage is that of the texture RAM
          ram1 <= '1';
        else
          ram1 <= '0';
        end if;
        cfg1 <= (others => c);
        t4_r <= t4;
      end if;
    end process;
    lanes_g : for l in 0 to C_W-1 generate
      u(16*l+15 downto 16*l) <= std_logic_vector(eu(l));
      v(16*l+15 downto 16*l) <= std_logic_vector(ev(l));
    end generate;
    ram_g : if G_TEXTURE generate
      tex : entity work.sgpu_glyph_tex
        generic map (G_W_BITS => G_TEX_W_BITS, G_H_BITS => G_TEX_H_BITS, G_LANES => C_W, G_A4 => G_TEX_A4)
        port map (clk_i => clk_i, we_i => tex_we_i, waddr_i => tex_waddr_i, wdata_i => tex_wdata_i,
                  u_i => u, v_i => v, texel_o => open, t4_o => ram_t4);
    end generate ram_g;
    -- without G_TEXTURE the mode word 0 covers each pixel (ram_t4 = 15)
    pat_g : for l in 0 to C_W-1 generate
      -- the terms are kept as signals: the compares, then one level for the
      -- coverage (6 inputs). What does not depend on them (a span without
      -- texture has the coverage 15, entry 15 of the alpha table; the texture
      -- RAM; the gradient) comes with tg, that is an OR in this level
      signal pt, px : pat_terms_t;
      attribute keep : string;
      attribute keep of px : signal is "true";
    begin
      pt <= f_pattern_terms(eu(l), ev(l), cfg1(l));
      process(all)
      begin
        px <= pt;
        if s1 = '0' then
          px.tg <= "1111";
        elsif G_TEXTURE and ram1 = '1' then
          px.tg <= unsigned(ram_t4(4*l+3 downto 4*l));
        end if;
      end process;
      t4(4*l+3 downto 4*l) <= std_logic_vector(f_pattern_join(px, cfg1(l)));
      texel(l) <= '1' when t4_r(4*l+3 downto 4*l) /= "0000" else '0';
    end generate pat_g;
    tex_t4 <= t4_r;
    assert not G_TEX_A4 or G_BLEND_FULL report "G_TEX_A4 requires G_BLEND_FULL" severity failure;
    tex_ok <= texel when tex_s2 = '1' and st2.g = '1' else (others => '1');
  end generate texture_g;
  stencil_g : if G_STENCIL generate
    signal cur, s1, s2 : std_logic_vector(10 downto 0) := (others => '0');
    signal sx_cur, sx1, sx2 : std_logic_vector(35 downto 0) := (others => '0');
  begin
    assert G_ZBUFFER and G_ZFUNC and G_COLOR_MASK severity failure;
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if take = '1' then cur <= s_stencil_i; end if;
        s1 <= cur;
        s2 <= s1;
      end if;
    end process;
    stencil_ctrl <= s2;
    -- n-bit: the state table of 16 entries, written at any time, active from the list swap
    tab_g : if G_STENCIL_BITS > 1 generate
      -- tab_next and tab_act as two banks of distributed RAM (area round
      -- 2026-12-17: before 1,152 flip flops). Entry i is active in bank
      -- bact(i); a write goes into the other bank and is pending (pend(i)); the
      -- swap makes each pending entry active. Same values as the copy
      -- tab_act <= tab_next of all entries at the swap.
      type tab2_t is array (0 to 31) of std_logic_vector(35 downto 0);
      signal tram : tab2_t := (others => (others => '0'));
      attribute ram_style : string;
      attribute ram_style of tram : signal is "distributed";
      signal bact, pend : std_logic_vector(15 downto 0) := (others => '0');
    begin
      process(clk_i)
        variable c : std_logic_vector(15 downto 0);
        variable i, r : natural range 0 to 15;
      begin
        if rising_edge(clk_i) then
          i := to_integer(st_tab_idx_i);
          r := to_integer(unsigned(s_stencil_i(3 downto 0)));
          -- the take reads the active entry before the swap
          if take = '1' then sx_cur <= tram(2*r + boolean'pos(bact(r) = '1')); end if;
          c := bact;
          if st_tab_swap_i = '1' then
            c := bact xor pend;
            pend <= (others => '0');
          end if;
          if st_tab_we_i = '1' then
            tram(2*i + boolean'pos(c(i) = '0')) <= st_tab_data_i;
            pend(i) <= '1';
          end if;
          bact <= c;
          sx1 <= sx_cur;
          sx2 <= sx1;
        end if;
      end process;
    end generate tab_g;
    storage : entity work.sgpu_stencil_line
      generic map (G_WORDS => C_WORDS, G_LANES => C_W, G_BITS => G_STENCIL_BITS, G_EARLY_READ => true,
                   G_BRAM => G_STENCIL_BRAM and G_STENCIL_BITS > 1)
      -- the word of stage 2 is st1.word one clock before and cur_word two
      -- clocks before (st1 takes cur_word in each clock)
      port map (clk_i => clk_i, rst_i => rst_i, valid_i => st2.v and not flush_i,
                bank_i => zb, word_i => st2.word, rd_bank_i => zb, rd_word_i => resize(st1.word, 32),
                rd2_bank_i => zb, rd2_word_i => resize(cur_word, 32),
                lane_mask_i => lane2,
                clear_i => lend_i, clear_bank_i => zb, control_i => stencil_ctrl,
                depth_pass_i => depth_ok, stencil_pass_o => stencil_ok, state_i => sx2);
  else generate
    stencil_ctrl <= (others => '0');
    stencil_ok <= (others => '1');
  end generate;
  assert not G_LOGIC_OP or G_COLOR_MASK severity failure;
  logic_g : if G_LOGIC_OP generate
    signal dst3 : data_t;
  begin
    process(clk_i)
      variable src : std_logic_vector(31 downto 0);
      variable op : std_logic_vector(3 downto 0);
    begin
      if rising_edge(clk_i) then
        if take = '1' then
          logic_pipe(0) <= s_logic_i;
        end if;
        logic_pipe(1 to 4) <= logic_pipe(0 to 3);
        dst3 <= q_r;
        -- GL opcode bits 0..3 are the results for SD = 11, 10, 01, 00.
        -- With G_BLEND_FULL the result is formed in stage 4 of merge_g (from
        -- q4, without the registers dst3 and logic_result); this one only
        -- for the premultiplied path (sum_r).
        op := logic_pipe(3)(3 downto 0);
        for l in 0 to C_W-1 loop
          src := st3.color;
          if G_GOURAUD then
            src(23 downto 0) := col3(l);
          end if;
          for b in 0 to 31 loop
            case std_logic_vector'(src(b) & dst3(32*l+b)) is
              when "11" => logic_result(32*l+b) <= op(0);
              when "10" => logic_result(32*l+b) <= op(1);
              when "01" => logic_result(32*l+b) <= op(2);
              when others => logic_result(32*l+b) <= op(3);
            end case;
          end loop;
        end loop;
      end if;
    end process;
  end generate logic_g;
  preserve_g : if G_COLOR_MASK generate
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if take = '1' then
          preserve(0) <= s_preserve_i;
        end if;
        preserve(1 to 4) <= preserve(0 to 3);
      end if;
    end process;
  end generate preserve_g;

  blend_full_g : if G_BLEND_FULL generate
    full_pipe_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if take = '1' then
          -- cur_full: the span uses its own factors (else ONE,
          -- ONE_MINUS_SRC_ALPHA, the premultiplied operation)
          cur_full <= s_blend_full_i;
          cur_sf <= s_src_factor_i;
          cur_df <= s_dst_factor_i;
        end if;
        full_s1 <= cur_full;
        full_s2 <= full_s1;
        sf_s1 <= cur_sf;
        df_s1 <= cur_df;
        -- stage 2 gets the factor modes and the dst = 0 condition as
        -- registers (no mux and no compare in front of the factor logic)
        sf_s2 <= sf_s1 when full_s1 = '1' else to_unsigned(1, 4);
        df_s2 <= df_s1 when full_s1 = '1' else to_unsigned(5, 4);
        dz_s2 <= '1' when full_s1 = '0' and st1.color(31 downto 24) = x"FF" else '0';
      end if;
    end process full_pipe_p;

    -- The alpha table: entry t = f_a4(A, t), a small RAM for each lane (its read address is the coverage of the
    -- lane). Entry 15 is A in each case: it is written in each clock from stage 1, thus it has the alpha of
    -- stage 2, like st2.color. Only a coverage of 1 .. 14 needs the other entries. They are loaded in the clocks after
    -- tk_r, if the table does not have them already for this alpha: x = 17 * A * t + 128, one addition for each
    -- entry, f_a4 = (x + x >> 8) >> 8 (x < 2**16). A span without factors has x = A * 256, thus A in each entry.
    -- No word is issued during the load, and the words of the span before leave stage 2 before the first write
    -- (entry 0, its lane is not written).
    a4_tab_g : if G_TEX_A4 or G_PATTERN generate
      signal tab_v   : std_logic := '0';
      signal tab_key : std_logic_vector(8 downto 0) := (others => '0');   -- with factors, A
      signal tab_n   : unsigned(3 downto 0) := (others => '0');
      signal tab_x   : unsigned(15 downto 0) := (others => '0');
      signal tab_a17 : unsigned(12 downto 0) := (others => '0');
      signal tab_wa  : unsigned(3 downto 0);
      signal tab_wd  : std_logic_vector(7 downto 0);
    begin
      load_p : process(clk_i)
        variable a : unsigned(7 downto 0);
      begin
        if rising_edge(clk_i) then
          a := unsigned(cur_color(31 downto 24));
          if tab_wait = '1' then
            tab_n <= tab_n + 1;
            tab_x <= tab_x + tab_a17;
            if tab_n = 14 then
              tab_wait <= '0';
              tab_v    <= '1';
            end if;
          end if;
          if tk_r = '1' then
            tab_wait <= '0';                   -- a load that a flush left does not go on
            if tab_need = '1' and (tab_v = '0' or tab_key /= cur_full & std_logic_vector(a)) then
              tab_wait <= '1';
              tab_v    <= '0';
              tab_key  <= cur_full & std_logic_vector(a);
              tab_n    <= (others => '0');
              if cur_full = '1' then
                tab_x   <= to_unsigned(128, 16);
                tab_a17 <= a * to_unsigned(17, 5);
              else
                tab_x   <= a & x"00";
                tab_a17 <= (others => '0');
              end if;
            end if;
          end if;
          if rst_i = '1' then
            tab_wait <= '0';
            tab_v    <= '0';
          end if;
        end if;
      end process load_p;
      tab_wa <= tab_n when tab_wait = '1' else "1111";
      tab_wd <= std_logic_vector(resize(shift_right(tab_x + shift_right(tab_x, 8), 8), 8)) when tab_wait = '1' else
                st1.color(31 downto 24);
      ram_g : for l in 0 to C_W-1 generate
        type a4tab_t is array (0 to 15) of std_logic_vector(7 downto 0);
        signal a4tab : a4tab_t := (others => (others => '0'));
        attribute ram_style : string;
        attribute ram_style of a4tab : signal is "distributed";
      begin
        process(clk_i)
        begin
          if rising_edge(clk_i) then
            a4tab(to_integer(tab_wa)) <= tab_wd;
          end if;
        end process;
        a4_q(8*l+7 downto 8*l) <= a4tab(to_integer(unsigned(tex_t4(4*l+3 downto 4*l))));
      end generate ram_g;
    end generate a4_tab_g;

    lanes_g : for l in 0 to C_W-1 generate
      signal src, dst : argb_t;
      signal sf, df : unsigned(3 downto 0);
      signal a4 : std_logic_vector(7 downto 0);
    begin
      -- G_TEX_A4: the source alpha of a textured span with factors is
      -- A * t * 17 / 255 (rounded), as GL_MODULATE with a 4-bit alpha
      -- (the table a4_tab_g)
      a4_g : if G_TEX_A4 or G_PATTERN generate
        a4 <= a4_q(8*l+7 downto 8*l);
      else generate
        a4 <= st2.color(31 downto 24);
      end generate a4_g;
      -- the alpha is a4 in each case (the table has A for a span without
      -- texture or without factors), only the colors have a mux
      src(31 downto 24) <= a4;
      src(23 downto 0) <= clamp8(lv2(1, l)) & clamp8(lv2(2, l)) & clamp8(lv2(3, l))
             when G_GOURAUD and st2.g = '1' and tex_s2 = '0' else st2.color(23 downto 0);
      dst <= (others => '0') when dz_s2 = '1' else q_r(32*l+31 downto 32*l);
      -- The legacy premultiplied operation is ONE, ONE_MINUS_SRC_ALPHA
      -- (sf_s2, df_s2 of a span without factors). Use the same multipliers;
      -- there is no separate legacy data path.
      sf <= sf_s2;
      df <= df_s2;
      blend : entity work.sgpu_blend_factors
        port map (clk_i => clk_i, src_i => src, dst_i => dst,
                  src_factor_i => sf, dst_factor_i => df, pixel_o => full_raw(32*l+31 downto 32*l));
    end generate lanes_g;

    -- Stage 5: protected bytes keep the destination, a logic operation
    -- replaces the blend result (as in the premultiplied path). Both come from
    -- one register m5 (before q5 and lres5): a
    -- protected byte uses the opcode NOOP (the destination), op4 is the opcode
    -- of each byte in stage 4.
    merge_g : block
      constant C_NOOP : std_logic_vector(3 downto 0) := "0101";
      type op4_t is array (0 to 3) of std_logic_vector(3 downto 0);
      signal op4 : op4_t := (others => C_NOOP);
      signal q3, q4, m5 : data_t;
      signal sel5 : std_logic_vector(3 downto 0) := (others => '0');
    begin
      process(clk_i)
        variable src : std_logic_vector(31 downto 0);
        variable op : std_logic_vector(3 downto 0);
      begin
        if rising_edge(clk_i) then
          q3 <= q_r;
          q4 <= q3;
          for k in 0 to 3 loop
            -- GL opcode bits 0..3: results for SD = 11, 10, 01, 00
            if preserve(3)(k) = '1' or not G_LOGIC_OP then
              op4(k) <= C_NOOP;
            else
              op4(k) <= logic_pipe(3)(3 downto 0);
            end if;
            sel5(k) <= preserve(4)(k) or (logic_pipe(4)(4) and to_sl(G_LOGIC_OP));
          end loop;
          for l in 0 to C_W-1 loop
            src := st4.color;
            if G_GOURAUD then
              src(23 downto 0) := col4(l);
            end if;
            for b in 0 to 31 loop
              op := op4(b / 8);
              case std_logic_vector'(src(b) & q4(32*l+b)) is
                when "11" => m5(32*l+b) <= op(0);
                when "10" => m5(32*l+b) <= op(1);
                when "01" => m5(32*l+b) <= op(2);
                when others => m5(32*l+b) <= op(3);
              end case;
            end loop;
          end loop;
        end if;
      end process;
      process(all)
      begin
        full_data <= full_raw;
        for l in 0 to C_W-1 loop
          for k in 0 to 3 loop
            if sel5(k) = '1' then
              full_data(l*32+k*8+7 downto l*32+k*8) <= m5(l*32+k*8+7 downto l*32+k*8);
            end if;
          end loop;
        end loop;
      end process;
    end block merge_g;
  end generate blend_full_g;

  -- lane mask of the current word: x0 <= x < x1 for the pixel x = G_FILL_W * cur_word + l.
  -- cur_word is in w0 .. wlast while cur_v = 1, thus the mask follows from the flags of the first
  -- and the last word and the lanes of x0 and x1 - 1 (registers, no compare of the coordinates)
  mask_p : process(cur_first, is_last, cur_l0, cur_l1)
  begin
    for l in 0 to C_W-1 loop
      if (cur_first = '0' or l >= cur_l0) and (is_last = '0' or l <= cur_l1) then
        cur_mask(l) <= '1';
      else
        cur_mask(l) <= '0';
      end if;
    end loop;
  end process mask_p;

  -- with the planes (more logic after the take), the hazard and the last
  -- word flag are registers: hz_p computes them one clock before (the same
  -- result, see hz_p)
  hazard <= hz_r or tex_wait when C_PL else
            '1' when same(st1, cur_bank, cur_word) or same(st2, cur_bank, cur_word)
                     or same(st3, cur_bank, cur_word) or same(st4, cur_bank, cur_word)
                     or same(st5, cur_bank, cur_word)
                     or (G_COLOR_HOLD and same(hold, cur_bank, cur_word)) else '0';

  is_last <= il_r when C_PL else
             '1' when cur_word = cur_last else '0';

  -- hazard of the next clock: stages 2 to 5 are then stage 1 to 4 of now,
  -- stage 1 is the word issued now (not opaque direct), and the word is the
  -- word of a new span (take), the next word (issue) or the same word
  hz_p : process(clk_i)
    variable w0, wn : word_t;
    variable ha, hb, hc : boolean;
    variable forward_current, forward_new, early_current, early_new : boolean;
    variable rd_new : boolean;

    -- G_COLOR_HOLD: the hold register of the next clock has the write of
    -- address (b, w)
    impure function hold_next(b : std_logic; w : word_t; m : mask_t) return boolean is
    begin
      return G_COLOR_HOLD and ((to_hold = '1' and samel(st5, b, w, m)) or (hold_keep = '1' and samel(hold, b, w, m)));
    end function hold_next;
    variable m0, m1 : mask_t;
  begin
    if rising_edge(clk_i) then
      if C_PL then
        w0 := word_of(s_x0_i);
        m0 := s_fmask_i;
        wn := cur_word + 1;
        if G_FAST_CLEAR then wn := cur_next; end if;
        for l in 0 to C_W-1 loop
          m1(l) := to_sl(wn /= cur_last or l <= cur_l1);
        end loop;
        -- Stage 4 becomes the committing Z write next clock. Only opaque
        -- Z spans can issue then: a color read still needs the write port.
        forward_current := G_ZBUFFER and G_Z_FORWARD and cur_pipe = '1' and cur_z = '1' and st4.zw = '1';
        forward_new := G_ZBUFFER and G_Z_FORWARD and full_in = '0' and s_color_i(31 downto 24) = x"FF"
                       and s_z_i = '1' and st4.zw = '1';
        early_current := G_ZBUFFER and G_Z_FORWARD_2 and cur_pipe = '1' and cur_z = '1';
        early_new := G_ZBUFFER and G_Z_FORWARD_2 and full_in = '0' and s_color_i(31 downto 24) = x"FF"
                     and s_z_i = '1';
        ha := (not early_new and (samel(st1, bank_i, w0, m0) or samel(st2, bank_i, w0, m0) or samel(st3, bank_i, w0, m0)))
              or (samel(st4, bank_i, w0, m0) and not (forward_new or early_new))
              or (issue = '1' and cur_direct = '0' and cur_bank = bank_i and cur_word = w0 and (not G_LANE_HAZ or (cur_mask and m0) /= C_M0));
        hb := (not early_current and (samel(st1, cur_bank, wn, m1)
               or samel(st2, cur_bank, wn, m1) or samel(st3, cur_bank, wn, m1)))
              or (samel(st4, cur_bank, wn, m1) and not (forward_current or early_current));
        hc := (not early_current and (samel(st1, cur_bank, cur_word, cur_mask)
               or samel(st2, cur_bank, cur_word, cur_mask) or samel(st3, cur_bank, cur_word, cur_mask)))
              or (samel(st4, cur_bank, cur_word, cur_mask) and not (forward_current or early_current));
        -- G_COLOR_HOLD: a word that reads the color waits for the write of
        -- its address in the hold register (the order of the writes of one
        -- address does not change, see the description)
        rd_new := full_in = '1' or s_color_i(31 downto 24) /= x"FF";
        ha := ha or (rd_new and hold_next(bank_i, w0, m0));
        hb := hb or (cur_rd = '1' and hold_next(cur_bank, wn, m1));
        hc := hc or (cur_rd = '1' and hold_next(cur_bank, cur_word, cur_mask));
        if take = '1' then
          hz_r <= to_sl(ha);
          il_r <= to_sl(w0 = word_of(s_x1_i - 1)) or clr_in;
        elsif issue = '1' then
          hz_r <= to_sl(hb);
          il_r <= to_sl(wn = cur_last);
        else
          hz_r <= to_sl(hc);
        end if;
        if flush_i = '1' or rst_i = '1' then
          hz_r <= '0';
        end if;
      end if;
    end if;
  end process hz_p;

  z_forward_g : if G_ZBUFFER and (G_Z_FORWARD or G_Z_FORWARD_2) generate
    forward_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        z_forward_mask <= (others => '0');
        -- Stages advance at issue; these matches refer to their positions
        -- when the new word captures its synchronous RAM read.
        z_match3 <= same(st2, cur_bank, cur_word) and st2.zw = '1';
        z_match4 <= same(st3, cur_bank, cur_word) and st3.zw = '1';
        z_match5 <= same(st4, cur_bank, cur_word) and st4.zw = '1';
        if issue = '1' and cur_pipe = '1' and cur_z = '1' and z_wr = '1'
           and same(st5, cur_bank, cur_word) then
          z_forward_mask <= st5.mask;
        end if;
        z_forward_data <= dep5;     -- only used with a bit of the mask, thus no enable (timing)
      end if;
    end process forward_p;
  end generate z_forward_g;

  -- stage 2: the read data (G_LB_QREG: the output registers of the line buffer RAMs)
  qreg_g : if G_LB_QREG generate
    q_r <= lb_q_i xor key_w;
  else generate
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        q_r <= lb_q_i xor key_w;
      end if;
    end process;
  end generate qreg_g;

  -- the write of stage 5 has priority on the port; a word of cur_pipe does
  -- not use the port at its issue
  assert not G_SPLIT_COLOR or C_WORD_BITS > 0
    report "split color port needs at least two words" severity failure;
  assert not G_COLOR_HOLD or G_SPLIT_COLOR
    report "G_COLOR_HOLD requires G_SPLIT_COLOR" severity failure;
  issue <= cur_v and not hazard and not flush_i
             and (cur_pipe or (cur_direct and not st5.v and not hold.v) or (cur_rd and not hold_blk))
           when G_COLOR_HOLD else
           cur_v and not hazard and not flush_i
           when G_SPLIT_COLOR and cur_direct = '0' and cur_word(0) /= st5.word(0)
           else cur_v and (not st5.v or cur_pipe) and not hazard and not flush_i;

  -- G_COLOR_HOLD: the read of the color (rd_now) has priority, then the
  -- older write (hold register) in the other bank, then stage 5. The write
  -- that cannot occur goes into (or stays in) the hold register.
  cur_rd   <= not cur_pipe and not cur_direct;
  rd_try   <= cur_v and not hazard and not flush_i and cur_rd;
  hold_blk <= rd_try and hold.v and st5.v and (hold.word(0) xnor cur_word(0)) and (st5.word(0) xnor cur_word(0));
  rd_now   <= rd_try and not hold_blk;
  h_wr     <= hold.v and (not rd_now or (hold.word(0) xor cur_word(0))) when G_COLOR_HOLD else '0';
  s_wr     <= st5.v and not h_wr and (not rd_now or (st5.word(0) xor cur_word(0))) when G_COLOR_HOLD else '0';
  to_hold  <= st5.v and not s_wr when G_COLOR_HOLD else '0';
  hold_keep <= hold.v and not h_wr when G_COLOR_HOLD else '0';
  st5_data <= full_data when G_BLEND_FULL else sum_r;
  -- G_FAST_CLEAR: the line buffer stores pixel XOR key. The writes of stage 5 and of the hold register use
  -- st5_store, the words written at the issue cur_store (0 for the word of a clear: its color is the key)
  key_w     <= replicate(f_expand(key_r)) when G_FAST_CLEAR else (others => '0');
  st5_store <= st5_data xor key_w;
  cur_store <= cur_color xor f_expand(key_r) when G_FAST_CLEAR else cur_color;
  -- a span with Z waits while its Z bank is not clear
  zblk  <= dirty(0) when zb = '0' else dirty(1);
  take_en <= s_valid_i and not flush_i and not (to_sl(G_ZBUFFER) and s_z_i and zblk) when G_FAST_CLEAR else '0';
  take  <= take_en and (not cur_v or (issue and is_last)) when G_FAST_CLEAR else
           '1' when s_valid_i = '1' and flush_i = '0'
                    and (cur_v = '0' or (issue = '1' and is_last = '1'))
                    and not (G_ZBUFFER and s_z_i = '1' and zblk = '1') else '0';
  s_ready_o <= take;

  -- port of the line buffer
  hold_port_g : if G_COLOR_HOLD generate
    lb_en_o   <= h_wr or s_wr or (issue and not cur_pipe);
    lb_we_o   <= h_wr or s_wr or (issue and cur_direct);
    lb_bank_o <= hold.bank when h_wr = '1' else st5.bank when s_wr = '1' else cur_bank;
    lb_bank_hi_o <= hold_hi when h_wr = '1' else bank_hi(5) when s_wr = '1' else cur_bank_hi;
    lb_word_o <= hold.word when h_wr = '1' else st5.word when s_wr = '1' else cur_word;
    lb_mask_o <= hold.mask when h_wr = '1' else st5.mask when s_wr = '1' else cur_mask;
    lb_data_o <= hold_data when h_wr = '1' else st5_store when s_wr = '1' else replicate(cur_store);
    lb_read_o <= rd_now and (h_wr or s_wr);

    -- The same accesses for each parity bank of the line buffer (G_PARITY_PORTS). At most one
    -- write occurs in a clock, and never a read and a write in the same bank. The source of a
    -- write into bank k follows from registers only: the hold register if it has the parity k
    -- (then stage 5 does not write into k in this clock), else stage 5 if it has the parity k,
    -- else the current word (opaque, written at the issue; hold register and stage 5 are empty).
    -- Address, data and mask thus need no choice by h_wr and s_wr; only the enables, and the
    -- address of the bank of a read, depend on the issue. A read enables all lanes of its bank
    -- (the lanes outside the mask are not written back).
    pp_rpar_o <= cur_word(0);
    -- the issue gate g and the read r (= rd_now for g = 1, see pp_g)
    pg     <= cur_v and not hazard and not flush_i;
    pg_x   <= hold.v and st5.v and (hold.word(0) xnor cur_word(0)) and (st5.word(0) xnor cur_word(0));
    pg_rd1 <= cur_rd and not pg_x;
    pg_id0 <= cur_direct and (cur_pipe or (not st5.v and not hold.v));   -- issue and cur_direct for r = 0
    pp_g : for k in 0 to 1 generate
      constant C_P : std_logic := std_logic'val(k + 2);   -- '0', '1'
      signal hk, sk, ck, rk, wk : std_logic;
      signal wmask : mask_t;
      signal w_r1, w_r0, wk0 : std_logic;
      signal e_r1, e_r0, en0 : mask_t;
      attribute keep of w_r1, w_r0, wk0, e_r1, e_r0, en0 : signal is "true";
      -- the write address without the read (from registers only); the read of bank k (rk, late in
      -- the clock) then selects only between it and the current word
      signal aw_word : word_t;
      signal aw_bank, aw_hi : std_logic;
      attribute keep of aw_word, aw_bank, aw_hi : signal is "true";
    begin
      hk <= hold.v when hold.word(0) = C_P else '0';
      sk <= st5.v when st5.word(0) = C_P and hk = '0' else '0';
      ck <= '1' when cur_word(0) = C_P else '0';
      rk <= rd_now and ck;
      -- h_wr into k: hk and no read of k; s_wr into k: sk, no read of k, no write of the hold
      -- register (into the other bank); the current word: opaque at the issue
      wk <= (hk and not rk) or (sk and not rk and not h_wr) or (issue and cur_direct and ck);
      wmask <= hold.mask when hk = '1' else st5.mask when sk = '1' else cur_mask;
      -- the enables for g = 1 with r = 1, g = 1 with r = 0 and g = 0, each from registers only; g and r select
      -- in the last LUT (flush_i went through rd_now, h_wr and wk, six LUTs to the
      -- enables of the RAMs in an earlier build; r went through rk, h_wr and wk, six LUTs in an earlier build). r = 1: rk = ck,
      -- h_wr = hold.v and (the hold register has the other parity), issue and cur_direct = cur_direct;
      -- r = 0: no read, h_wr = hold.v; g = 0: no read, no issue, h_wr = hold.v
      w_r1 <= (hk and not ck) or (sk and not ck and not (hold.v and (hold.word(0) xor cur_word(0))))
              or (cur_direct and ck);
      w_r0 <= hk or (sk and not hold.v) or (pg_id0 and ck);
      wk0  <= hk or (sk and not hold.v);
      lane_g : for l in 0 to C_W-1 generate
        e_r1(l) <= ck or (w_r1 and wmask(l));
        e_r0(l) <= w_r0 and wmask(l);
        en0(l)  <= wk0 and wmask(l);
        pp_en_o(k*C_W+l) <= en0(l) when pg = '0' else e_r1(l) when pg_rd1 = '1' else e_r0(l);
      end generate lane_g;
      pp_we_o(k)   <= wk0 when pg = '0' else w_r1 when pg_rd1 = '1' else w_r0;
      aw_word <= hold.word when hk = '1' else st5.word when sk = '1' else cur_word;
      aw_bank <= hold.bank when hk = '1' else st5.bank when sk = '1' else cur_bank;
      aw_hi   <= hold_hi when hk = '1' else bank_hi(5) when sk = '1' else cur_bank_hi;
      pp_word_o((k+1)*C_WORD_BITS-1 downto k*C_WORD_BITS) <= cur_word when rk = '1' else aw_word;
      pp_bank_o(k) <= cur_bank when rk = '1' else aw_bank;
      pp_hi_o(k)   <= cur_bank_hi when rk = '1' else aw_hi;
      pp_data_o((k+1)*C_W*32-1 downto k*C_W*32) <=
        hold_data when hk = '1' else st5_store when sk = '1' else replicate(cur_store);
    end generate pp_g;
  else generate
  lb_en_o   <= st5.v or (issue and not cur_pipe);
  lb_we_o   <= st5.v or (issue and cur_direct);
  lb_bank_o <= st5.bank when st5.v = '1' else cur_bank;
  lb_bank_hi_o <= bank_hi(5) when st5.v = '1' else cur_bank_hi;
  lb_word_o <= st5.word when st5.v = '1' else cur_word;
  lb_mask_o <= st5.mask when st5.v = '1' else cur_mask;
  lb_data_o <= st5_store when st5.v = '1' else replicate(cur_store);
  lb_read_o <= issue and not cur_pipe and not cur_direct and st5.v when G_SPLIT_COLOR else '0';
  end generate hold_port_g;
  lb_read_bank_o <= cur_bank;
  lb_read_bank_hi_o <= cur_bank_hi;
  lb_read_word_o <= cur_word;

  -- synthesis translate_off
  fmask_chk_p : process(clk_i)
  begin
    if rising_edge(clk_i) and G_LANE_HAZ and take = '1' then
      for l in 0 to C_W-1 loop
        assert s_fmask_i(l) = '1' or l < to_integer(s_x0_i mod C_W)
               or (word_of(s_x1_i - 1) = word_of(s_x0_i) and l > to_integer((s_x1_i - 1) mod C_W))
          report "s_fmask_i without a lane of the span" severity failure;
      end loop;
    end if;
  end process fmask_chk_p;
  -- synthesis translate_on

  proc : process(clk_i)
    variable v   : unsigned(8 downto 0);
    variable c   : unsigned(7 downto 0);
    variable cs  : std_logic_vector(7 downto 0);
    variable zf  : mask_t;
    variable nf  : natural range 0 to C_W;
  begin
    if rising_edge(clk_i) then
      bank_hi <= cur_bank_hi & bank_hi(1 to 4);
      -- span
      if issue = '1' then
        cur_word <= cur_word + 1;
        cur_next <= cur_next + 1;
        cur_first <= '0';
        if (is_last = '1' and G_FAST_CLEAR) or (cur_word = cur_last and not G_FAST_CLEAR) then   -- or a clear
          cur_v <= '0';
        end if;
        if cur_opaque = '1' then
          opaque_r <= opaque_r + 1;
        else
          blend_r <= blend_r + 1;
        end if;
      end if;
      if take = '1' then
        cur_v      <= '1';
        cur_word   <= word_of(s_x0_i);
        cur_next   <= word_of(s_x0_i) + 1;
        cur_last   <= word_of(s_x1_i - 1);
        first_r    <= '0';
        if clr_in = '1' then
          -- the first word only (with the planes: il_r), it stays zero in the RAM
          if not C_PL then
            cur_last <= word_of(s_x0_i);
          end if;
          key_r <= '1' & s_color_i(23 downto 0);
        end if;
        cur_x0     <= s_x0_i;
        cur_x1     <= s_x1_i;
        cur_first  <= '1';
        cur_l0     <= to_integer(s_x0_i mod C_W);
        cur_l1     <= to_integer((s_x1_i - 1) mod C_W);
        cur_color  <= s_color_i;
        cur_bank   <= bank_i;
        cur_bank_hi <= bank_hi_i;
        cur_opaque <= '1' when full_in = '0' and s_color_i(31 downto 24) = x"FF" else '0';
        cur_direct <= '1' when full_in = '0' and s_color_i(31 downto 24) = x"FF" else '0';
        if C_PL then
          cur_z  <= '0';
          cur_zw <= '0';
          cur_g  <= '0';
          if G_ZBUFFER then
            cur_z  <= s_z_i;
            cur_zw <= s_z_i and s_zw_i;
          end if;
          if G_GOURAUD then
            cur_g <= s_g_i;
          end if;
          -- An opaque span with a stencil test or operation (or depth
          -- NEVER) also needs the pipeline: the stencil store is in stage 2.
          if full_in = '0' and s_color_i(31 downto 24) = x"FF"
             and ((G_ZBUFFER and s_z_i = '1') or (G_GOURAUD and s_g_i = '1')
                  or (G_STENCIL and s_stencil_i(10 downto 9) /= "00")) then
            cur_pipe   <= '1';
            cur_direct <= '0';
          else
            cur_pipe <= '0';
          end if;
        end if;
      end if;
      -- planes: acc follows cur_word one clock later (the same rules: take
      -- before issue), thus acc is the value of the word of stage 1
      if C_PL then
        iss_r <= issue;
        tk_r  <= take;
        for k in 0 to 3 loop
          hd_p(k)  <= unsigned(s_p_i(k*32+31 downto k*32));
          hd_dp(k) <= unsigned(s_dp_i(k*32+31 downto k*32));
          if tk_r = '1' then
            acc(k)  <= hd_p(k);
            step(k) <= resize(hd_dp(k) * C_W, 32);
            for l in 0 to C_W-1 loop
              off(k, l) <= times(hd_dp(k), l);
            end loop;
          elsif iss_r = '1' then
            acc(k) <= acc(k) + step(k);
          end if;
        end loop;
      end if;

      -- stage 1: read issued (the data fields of a stage have no defined
      -- value when v = 0; all users check v)
      st1 <= ('0', cur_bank, cur_word, cur_mask, cur_color, cur_z, cur_zw, cur_g);
      if issue = '1' and cur_direct = '0' then
        st1.v <= '1';
      end if;
      -- stage 2: read data; the plane values of the lanes (bits 31:16)
      st2   <= st1;
      -- Protected byte: 0 + div255(dst * 255) = dst, with no second
      -- destination pipeline. Other bytes still use the original alpha.
      for k in 0 to 3 loop
        inv_r(k) <= x"FF" when G_COLOR_MASK and preserve(1)(k) = '1' else
                    255 - unsigned(st1.color(31 downto 24));
      end loop;
      if C_PL then
        for k in 0 to 3 loop
          for l in 0 to C_W-1 loop
            if l = 0 then
              lv32(k, l) <= acc(k);
            else
              lv32(k, l) <= acc(k) + off(k, l);
            end if;
          end loop;
        end loop;
      end if;
      if G_ZBUFFER then
        for l in 0 to C_W-1 loop
          if G_Z_FORWARD_2 and z_match3 and st3.mask(l) = '1' then
            zq_r(l) <= dep3(l);
          elsif G_Z_FORWARD_2 and z_match4 and st4.mask(l) = '1' then
            zq_r(l) <= dep4(l);
          elsif G_Z_FORWARD_2 and z_match5 and st5.mask(l) = '1' then
            zq_r(l) <= dep5(l);
          elsif (G_Z_FORWARD or G_Z_FORWARD_2) and z_forward_mask(l) = '1' then
            zq_r(l) <= z_forward_data(l);
          else
            zq_r(l) <= unsigned(zr_q_i(l*16+15 downto l*16));
          end if;
        end loop;
      end if;
      -- stage 3: products dst * (255 - A) * 257; Z test (only the lanes that
      -- pass are written)
      st3 <= st2;
      for i in 0 to C_W*4-1 loop
        prod(i) <= unsigned(q_r(i*8+7 downto i*8)) * (inv_r(i mod 4) & inv_r(i mod 4));
      end loop;
      if G_ZBUFFER then
        -- the fails of the lanes are registers (zd3, zs3, then zf4), their count one clock later
        -- (nf_r), thus the Z compare and the stencil test do not drive the adder tree (the
        -- counter zfail_o is two clocks later, the images do not change)
        for l in 0 to C_W-1 loop
          zf(l) := st2.v and st2.z and lane2(l) and not depth_ok(l);
        end loop;
        st3.mask <= lane2 and depth_ok and stencil_ok;
        zd3      <= zf;
        zs3      <= stencil_ok;
        zf4      <= zd3 and zs3;
        nf := 0;
        for l in 0 to C_W-1 loop
          if zf4(l) = '1' then
            nf := nf + 1;
          end if;
        end loop;
        nf_r     <= nf;
        zfail_r  <= zfail_r + nf_r;
        for l in 0 to C_W-1 loop
          dep3(l) <= lv2(0, l);
        end loop;
        dep4     <= dep3;
        dep5     <= dep4;
      elsif G_TEXTURE or G_PATTERN then
        st3.mask <= lane2;                 -- without a Z test the texel or the pattern still masks the lanes
      end if;
      if G_GOURAUD then
        for l in 0 to C_W-1 loop
          if st2.g = '1' and tex_s2 = '0' then
            col3(l) <= clamp8(lv2(1, l)) & clamp8(lv2(2, l)) & clamp8(lv2(3, l));
          else
            col3(l) <= st2.color(23 downto 0);
          end if;
        end loop;
        col4 <= col3;
      end if;
      -- stage 4: div255 = (product + 128 * 257) >> 16 (DSP48 P register)
      st4 <= st3;
      for i in 0 to C_W*4-1 loop
        div_p(i) <= prod(i) + 32896;
      end loop;
      -- stage 5: sum and saturation
      st5 <= st4;
      for l in 0 to C_W-1 loop
        for k in 0 to 3 loop
          c := div_p(l*4+k)(23 downto 16);
          cs := st4.color(k*8+7 downto k*8);
          if G_GOURAUD and k < 3 then
            cs := col4(l)(k*8+7 downto k*8);
          end if;
          if G_COLOR_MASK and preserve(4)(k) = '1' then
            cs := (others => '0');
          end if;
          v := resize(unsigned(cs), 9) + c;
          if G_LOGIC_OP and logic_pipe(4)(4) = '1' and preserve(4)(k) = '0' then
            sum_r(l*32+k*8+7 downto l*32+k*8) <= logic_result(l*32+k*8+7 downto l*32+k*8);
          elsif v > 255 then
            sum_r(l*32+k*8+7 downto l*32+k*8) <= x"FF";
          else
            sum_r(l*32+k*8+7 downto l*32+k*8) <= std_logic_vector(v(7 downto 0));
          end if;
        end loop;
      end loop;

      -- G_COLOR_HOLD: the hold register
      if G_COLOR_HOLD then
        if to_hold = '1' then
          hold      <= st5;
          hold_hi   <= bank_hi(5);
          hold_data <= st5_store;
        elsif h_wr = '1' then
          hold.v <= '0';
        end if;
        assert not (to_hold = '1' and hold_keep = '1')
          report "two color writes for the hold register" severity failure;
      end if;

      -- Z lines: the clear of a free bank in the clocks without a Z write.
      -- zhi: the words 0 .. zhi - 1 of a bank can have a Z value other than
      -- 0xFFFF (the clear writes only these words)
      if G_ZBUFFER then
        if z_wr = '1' and zhi(to_integer(unsigned'("" & zb))) <= st5.word then
          zhi(to_integer(unsigned'("" & zb))) <= resize(st5.word, C_WORD_BITS+1) + 1;
        end if;
        if clr_v = '0' then
          -- a dirty bank has zhi >= 1, and zhi of the bank does not change
          -- during the clear (no Z write into this bank)
          if dirty(to_integer(unsigned'("" & zb))) = '1' then
            clr_v    <= '1';
            clr_bank <= zb;
            clr_word <= (others => '0');
            clr_end  <= resize(zhi(to_integer(unsigned'("" & zb))) - 1, C_WORD_BITS);
          elsif dirty /= "00" then
            clr_v    <= '1';
            clr_bank <= not zb;
            clr_word <= (others => '0');
            clr_end  <= resize(zhi(to_integer(unsigned'("" & not zb))) - 1, C_WORD_BITS);
          end if;
        elsif z_wr = '0' then
          clr_word <= clr_word + 1;
          if clr_word = clr_end then
            clr_v <= '0';
            dirty(to_integer(unsigned'("" & clr_bank))) <= '0';
            zhi(to_integer(unsigned'("" & clr_bank))) <= (others => '0');
          end if;
        end if;
        if lend_i = '1' then
          -- a bank without a Z write stays clear, also a bank whose clear ends in this clock
          -- (zhi is still the old value here)
          if zhi(to_integer(unsigned'("" & zb))) /= 0
            and not (clr_v = '1' and z_wr = '0' and clr_word = clr_end and clr_bank = zb) then
            dirty(to_integer(unsigned'("" & zb))) <= '1';
          end if;
          zb <= not zb;
        end if;
      end if;

      if lend_i = '1' or rst_i = '1' then
        first_r <= '1';
        key_r   <= (others => '0');
      end if;

      if clear_i = '1' then
        opaque_r <= (others => '0');
        blend_r  <= (others => '0');
        zfail_r  <= (others => '0');
      end if;
      if flush_i = '1' or rst_i = '1' then
        cur_v  <= '0';
        st1.v  <= '0';
        st2.v  <= '0';
        st3.v  <= '0';
        st4.v  <= '0';
        st5.v  <= '0';
        hold.v <= '0';
      end if;
      if rst_i = '1' then
        zb     <= '0';
        dirty  <= "11";
        zhi    <= (others => to_unsigned(C_WORDS, C_WORD_BITS+1));
        clr_v  <= '0';
      end if;
    end if;
  end process proc;

  -- Z RAM: read at the issue (in each clock, the data is used in stage 2),
  -- write of stage 5 or the clear
  z_wr      <= st5.v and st5.zw;
  zr_bank_o <= zb;
  zr_word_o <= cur_word;
  zw_p : process(z_wr, st5, dep5, clr_v, clr_bank, clr_word, zb)
  begin
    zw_en_o   <= (others => '0');
    zw_bank_o <= zb;
    zw_word_o <= st5.word;
    zw_d_o    <= (others => '1');
    if G_ZBUFFER then
      if z_wr = '1' then
        zw_en_o <= st5.mask;
        for l in 0 to C_W-1 loop
          zw_d_o(l*16+15 downto l*16) <= std_logic_vector(dep5(l));
        end loop;
      elsif clr_v = '1' then
        zw_en_o   <= (others => '1');
        zw_bank_o <= clr_bank;
        zw_word_o <= clr_word;
      end if;
    end if;
  end process zw_p;

  idle_o   <= not (cur_v or st1.v or st2.v or st3.v or st4.v or st5.v or (hold.v and to_sl(G_COLOR_HOLD)));
  opaque_o <= opaque_r;
  blend_o  <= blend_r;
  zfail_o  <= zfail_r;

end architecture rtl;
