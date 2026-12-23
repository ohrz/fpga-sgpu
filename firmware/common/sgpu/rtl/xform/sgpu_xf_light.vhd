-------------------------------------------------------------------------------
-- Title      : Light unit of the transform and light unit (G_HW_XFORM)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_light.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The colors of one vertex (V-pass, vertex light) or of one face (F-pass,
--   face light): sgpu_xf_light and sgpu_xf_premul of sw/libsgpu/sgpu_xf.c,
--   bit-exact. The light is the ambient term and at most G_LIGHTS colored
--   directional diffuse lights of the object (doc/GL_PROFILE.md section
--   5.4):
--     d_k  = min(0xFFFF, max(0, n . L_k) >> 14)  (back: max(0, -n . L_k))
--     acc  = amb << 14 + sum_k d_k D_k           (each channel)
--     CMAT: acc = (acc cv 257 + 2^15) >> 16
--     c    = min(255, ((em << 14 + acc) 255 + 2^27) >> 28)
--   and the result is premultiplied with the source factor fs of the
--   object (div255(c fs), c if fs = 255). With en_i = 0 the colors are the
--   input color cv_i (premultiplied). The back colors are the front colors
--   without the flag TWO_SIDE.
--
--   Steps (one start at a time, start_i one clock, done_o one clock):
--     DOT  the 3 nl products n_i L_k,i, G_LMULS (1 or 3) in each clock
--     ACC  the 3 nl products d_k D_k,ch (and the back products with
--          TWO_SIDE), G_LMULS in each clock
--     CM   CMAT: one 38 x 17 product for each channel (and side)
--     F    one channel in each clock (3 or, with two sides, 6), five clocks
--          for the end value and the premultiplication.
--   With 3 lights and G_LMULS = 3 a start takes about 30 clocks.
--   G_LPIPE: with positional lights, the next start may come when
--   sgpu_xf_light_full is done (ready_o): it works on the next vertex while
--   the steps above run for the vertex before (two contexts of its results).
--   Both use the pow unit, each waits for the end of the other use.
--   G_LFAST (needs G_LPIPE): a shorter schedule with the same sums. DOT also
--   issues n H_k of the directional specular lights (one lane step after
--   n L_k); the q of the side of n L_k goes to the pow unit at once (it has a
--   tag and no lock: this unit has priority, pow_hold stops the positional
--   unit for one clock) and the result is kept for the light (svm). ACC
--   issues each light only on the side of n L_k (the product of the other
--   side is 0), AMB issues each positional light once for both sides, and the
--   specular adds of all lights come one lane step after the other after CM
--   (with one wait at the end). sgpu_xf_light_full gets G_LFAST.
--   G_LTAIL (needs G_LPIPE): the state machine starts the next vertex when the
--   last channel went into the end stage. The end stage has its own copy of
--   the vertex values (t_*) and works on one vertex: the first channel of a
--   vertex waits until the vertex before is complete (t_busy).
--   G_LQUEUE (needs G_LFAST and G_LTAIL): the vertices wait in a FIFO (n, cv,
--   en, fog: at most 2 and the one in work), thus sgpu_xf_light_full can be
--   two vertices ahead. DOT issues the directional lights only; AMB comes
--   before ACC, in the latency of the dot products; without CMAT the specular
--   adds come directly after ACC (the sum does not depend on the sequence).
--   G_LAHEAD (needs G_LQUEUE): the dot products n L_k, n H_k and the pow
--   values of the next vertex are made while the steps from ACC on run for
--   the vertex before. The issue (a_*) takes the lanes in each clock in which
--   ACC, AMB and the specular adds do not use them. dk, dpos, dneg, svm and
--   spend have two contexts (ax: the vertex of the issue, bx: the vertex of
--   the state machine); abusy: the context is in use, adok: its dk are there.
--   The sums and the end values of consecutive vertices overlap too: the products
--   are collected in acc and go to a second register set, the sum of the light
--   terms to shl and the sum of the specular terms to shs (sn_l, sn_s: markers
--   that run beside the lanes). acc is 0 after that, the ambient term is added
--   when shl is read. The state machine has only the states of the issue
--   (AMB, ACC, SPEC_ADD); sh_busy stops the last light of a vertex until the
--   vertex before leaves shl. The process of the end value (sh_v, f_c) reads one
--   channel in each clock: (shl + amb) cv 257 (CMAT, else x 65536) + shs + em in
--   the pipeline of cmul. The end stage takes its vertex values from small RAMs
--   (ev_*, 8 vertices), addressed by the context f_x of the channel.
--   Area: the lights of the object (ll, ld), the light strengths d_k and the
--   end stage use one value in each clock (LUTRAM and serial paths), not one
--   copy for each light or channel.
--   Timing (150 MHz on the XC7Z020-1): the dot products of the lanes are
--   added in one clock (l1_sum) and go into the dot accumulator dsum in the
--   next clock; the premultiplication c fs is two 4 x 8 products and their
--   sum, in two clocks of the end stage.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.sgpu_pkg.all;
use work.sgpu_xf_pkg.all;

entity sgpu_xf_light is
  generic (
    G_LIGHTS   : positive := 8;      -- 1 .. 8
    G_LMULS    : positive := 3;      -- 1 or 3 products in each clock
    G_TWO_SIDE : boolean  := false;  -- back colors with the flag TWO_SIDE
    G_LAT      : positive := 3;      -- latency of the multipliers
    G_VALPHA   : boolean := false;
    G_LIGHT_SPEC : boolean := false;
    G_LIGHT_FULL : boolean := false;     -- positional and spot lights (needs G_LIGHT_SPEC)
    G_LPIPE      : boolean := false;     -- a start may come while a vertex is in work (ready_o)
    G_LFAST      : boolean := false;     -- the shorter schedule (needs G_LPIPE)
    G_LTAIL      : boolean := false;     -- the next vertex starts while the end stage works (needs G_LPIPE)
    G_LQUEUE     : boolean := false;     -- a FIFO of vertices and a shorter schedule (needs G_LFAST, G_LTAIL)
    G_LAHEAD     : boolean := false;     -- the dot products of the next vertex overlap (needs G_LQUEUE)
    G_FOG        : boolean := false      -- fog of the end value (SGPU_XF_D0_FOG): two more clocks in F
    );
  port (
    clk_i   : in  std_logic;
    rst_i   : in  std_logic;
    obj_i   : in  xf_obj_t;
    start_i : in  std_logic;
    en_i    : in  std_logic;                       -- 1: light, 0: the color cv_i
    -- the descriptor words 32 .. 55 (lights): bank (i-32) mod 3, address (i-32) / 3; the EXT words 8 .. 31
    -- (G_LIGHT_SPEC): bank (i-8) mod 3, address 8 + (i-8) / 3; the last writes come before the first start
    dl_we_i : in std_logic_vector(0 to 2) := (others => '0');
    dl_k_i  : in xf_u4_arr(0 to 2) := (others => (others => '0'));
    dl_d_i  : in xf_w32_arr(0 to 2) := (others => (others => '0'));
    n_i     : in  std_logic_vector(47 downto 0);   -- nx 15:0, ny 31:16, nz 47:32 (Q1.14)
    cv_i    : in  std_logic_vector(31 downto 0);   -- RGBA8888 (r 7:0)
    -- G_FOG: fog_i with the start (the vertex is fogged, as en_i); the fog factors f of the fogged vertices come in
    -- their order (fog_we_i one clock, at most 4 ahead of the end of their vertex)
    fog_i    : in  std_logic := '0';
    fog_we_i : in  std_logic := '0';
    fog_f_i  : in  unsigned(8 downto 0) := (others => '0');
    p_i     : in  std_logic_vector(95 downto 0) := (others => '0');   -- object position (G_LIGHT_FULL)
    ext2_we_i : in std_logic := '0';               -- EXT2 beats (G_LIGHT_FULL): light k, word pair w
    ext2_k_i  : in unsigned(2 downto 0) := (others => '0');
    ext2_w_i  : in unsigned(2 downto 0) := (others => '0');
    ext2_d_i  : in std_logic_vector(63 downto 0) := (others => '0');
    busy_o  : out std_logic;
    ready_o : out std_logic := '1';                -- G_LPIPE: a start is possible (n_i, cv_i, en_i stay up to the
                                                   -- next start)
    done_o  : out std_logic;
    front_o : out std_logic_vector(23 downto 0);   -- premultiplied, r 23:16, g 15:8, b 7:0
    back_o  : out std_logic_vector(23 downto 0)
    );
end entity sgpu_xf_light;

architecture rtl of sgpu_xf_light is

  constant LN : positive := G_LMULS;
  -- tag of the lanes: side 5, k 4:2, c 1:0; G_LFAST: TW-1 a dot product (5: n H), TW-2 both sides
  -- G_LAHEAD: TB_X the context of a dot product
  constant TW      : positive := 6 + 2 * boolean'pos(G_LFAST) + boolean'pos(G_LAHEAD);
  constant TB_DOT  : natural  := 5 + 2 * boolean'pos(G_LFAST);
  constant TB_BOTH : natural  := 4 + 2 * boolean'pos(G_LFAST);
  constant TB_X    : natural  := TW - 1;
  constant NX      : positive := 1 + boolean'pos(G_LAHEAD);   -- contexts of the directional lights

  type st_t is (S_IDLE, S_DOT, S_DOTW, S_FULLW, S_DK, S_ACC, S_AMB, S_ACCW, S_CM, S_CMW,
                S_SPEC_SEL, S_SPEC_DOT, S_SPEC_DOTW, S_SPEC_NEG, S_SPEC_Q, S_SPEC_POW, S_SPEC_WAIT,
                S_SPEC_ADD, S_SPEC_ADDW,
                S_F1, S_FW, S_END);
  signal st : st_t := S_IDLE;
  attribute fsm_encoding : string;
  attribute fsm_encoding of st : signal is "one_hot";   -- timing: 1 LUT for a state decode

  type dk_arr is array (0 to 8*NX-1) of unsigned(15 downto 0);
  type acc_arr is array (0 to 5) of unsigned(37 downto 0);     -- side 3 + ch
  type fj_arr is array (0 to 7) of natural range 0 to 5;
  -- the stage of the end value: 4, with G_FOG 7 (fog: c - fc, the product f (c - fc), then
  -- (256 fc + product + 128) >> 8)
  constant FL : natural := 4 + 3 * boolean'pos(G_FOG);
  type s17_arr is array (0 to 2) of signed(16 downto 0);
  type s34_arr is array (0 to 2) of signed(33 downto 0);
  type tag_arr is array (0 to 2) of std_logic_vector(TW-1 downto 0);

  signal n_r   : xf_s16_arr(0 to 2) := (others => (others => '0'));
  signal cv_r  : std_logic_vector(31 downto 0) := (others => '0');
  signal en_r  : std_logic := '0';
  signal dsum  : signed(33 downto 0) := (others => '0');   -- dot product of the light in work
  signal dabs  : unsigned(33 downto 0) := (others => '0'); -- its value
  signal da_v, db_v, dm_v : std_logic := '0';
  signal da_k, db_k, dm_k : natural range 0 to 8*NX-1 := 0;   -- 8 context + k
  signal dm    : unsigned(15 downto 0) := (others => '0'); -- min(0xFFFF, |dot| >> 14)
  signal dk    : dk_arr := (others => (others => '0'));    -- LUTRAM, the side is dpos, dneg
  signal acc   : acc_arr := (others => (others => '0'));
  type dl_ram_t is array (0 to 15) of std_logic_vector(31 downto 0);
  signal dl_r0, dl_r1, dl_r2 : dl_ram_t := (others => (others => '0'));
  signal dl_ra   : natural range 0 to 15;
  signal dl_q0, dl_q1, dl_q2 : std_logic_vector(31 downto 0);
  signal lv      : xf_s16_arr(0 to 2);      -- direction and color of the light k_c (spec_ph: half vector and color of
  signal lc      : xf_u16_arr(0 to 2);      -- the specular term)
  signal spec_ph : std_logic := '0';        -- the states of the specular term
  signal fac     : unsigned(15 downto 0);   -- scalar factor of the products with a color
  signal acc_q   : unsigned(37 downto 0);   -- sum of channel f_c
  signal spec_sum, spec_d : signed(33 downto 0) := (others => '0');
  signal spec_q : unsigned(16 downto 0) := (others => '0');
  signal spec_value, spec_val : unsigned(14 downto 0) := (others => '0');
  signal spec_start, spec_done : std_logic;
  signal pow_start : std_logic;
  signal pow_qi    : unsigned(16 downto 0);
  signal pow_ei    : unsigned(23 downto 0);
  signal pend      : std_logic := '0';      -- G_LPIPE: a vertex waits at the inputs
  signal sx        : unsigned(1 downto 0) := "11";   -- context of the vertex in work
  signal full_n    : natural range 0 to 3 := 0;      -- G_LQUEUE: finished vertices of sgpu_xf_light_full that wait
  -- G_LQUEUE: the FIFO of the vertices: fog 81, en 80, cv 79:48, n 47:0
  type vq_t is array (0 to 3) of std_logic_vector(81 downto 0);
  signal vq        : vq_t := (others => (others => '0'));
  signal vq_wp, vq_rp : unsigned(1 downto 0) := (others => '0');
  signal vq_n      : natural range 0 to 4 := 0;
  signal i_n       : std_logic_vector(47 downto 0);   -- the vertex of the start: the inputs or the head of the FIFO
  signal i_cv      : std_logic_vector(31 downto 0);
  signal i_en, i_fog : std_logic;
  signal dot_m     : std_logic_vector(0 to 7) := (others => '0');    -- the lights of S_DOT (directional)
  signal amb_m     : std_logic_vector(0 to 7) := (others => '0');    -- the lights of S_AMB (positional)
  signal spc_m     : std_logic_vector(0 to 7) := (others => '0');    -- the lights of S_SPEC_ADD
  signal go        : std_logic;             -- start of the vertex at the inputs
  signal full_busy, full_pow, pow_busy : std_logic := '0';
  signal full_act, full_start, full_done, full_have : std_logic := '0';
  signal full_nl : natural range 0 to 8 := 0;         -- a signal as the actual of nl_i (GHDL needs the range)
  signal fp_v      : std_logic := '0';
  signal fp_q      : unsigned(16 downto 0) := (others => '0');
  signal fp_e      : unsigned(23 downto 0) := (others => '0');
  signal full_y    : unsigned(15 downto 0) := (others => '0');
  signal full_a, full_s : unsigned(14 downto 0) := (others => '0');
  signal full_amb  : xf_u16_arr(0 to 2) := (others => (others => '0'));
  signal full_dpos, full_dneg : std_logic_vector(0 to 7) := (others => '0');
  signal pos_c     : std_logic;             -- light k_c is positional
  signal spec_on   : std_logic;             -- the object has a specular term
  signal f_early   : natural range 0 to 3;
  signal dp_c, dn_c : std_logic;            -- n . L of light k_c > 0, < 0
  signal spec_side : natural range 0 to 1 := 0;
  signal dpos, dneg : std_logic_vector(0 to 8*NX-1) := (others => '0');   -- dot(k) > 0, < 0
  signal use_k : std_logic_vector(0 to 7);   -- the light term of light k on side s_c
  signal use_c : std_logic;                  -- use_k(k_c)
  -- end value and premultiplication: one channel in each clock (f_v, f_j: channel 3 side + ch)
  signal f_c   : natural range 0 to 5 := 0;                 -- issue counter
  signal f_n   : natural range 0 to 6 := 3;                 -- channels
  signal f_v   : std_logic_vector(0 to 7) := (others => '0');
  -- G_FOG: the fog factors (FIFO of 4), the flag of the vertex, the fog stages
  type fq_t is array (0 to 7) of unsigned(8 downto 0);
  signal fq     : fq_t := (others => (others => '0'));
  signal fq_wp, fq_rp : unsigned(2 downto 0) := (others => '0');
  signal fq_n   : natural range 0 to 8 := 0;
  signal fog_r  : std_logic := '0';
  signal f_ok   : boolean;
  -- the values of the vertex in the end stage (e_*): with G_LTAIL registers (t_*, from the first channel on)
  signal t_busy : std_logic := '0';
  signal t_en, t_fog, e_en, e_fog : std_logic := '0';
  signal t_cv, e_cv : std_logic_vector(31 downto 0) := (others => '0');
  signal t_fs, e_fs : unsigned(7 downto 0) := (others => '0');
  signal t_n, e_n   : natural range 0 to 6 := 3;
  signal f_end  : boolean;                  -- the last channel of the vertex leaves the end stage
  signal x1_m   : signed(18 downto 0) := (others => '0');   -- f (c - fc)
  signal x1_c, x1_fc : unsigned(7 downto 0) := (others => '0');
  signal x0_c, x0_fc : unsigned(7 downto 0) := (others => '0');
  signal x0_d   : signed(9 downto 0) := (others => '0');     -- c - fc
  signal x0_f   : unsigned(8 downto 0) := (others => '0');   -- f
  signal c3f    : unsigned(7 downto 0) := (others => '0');
  signal f_j   : fj_arr := (others => 0);
  signal v1    : unsigned(39 downto 0) := (others => '0');
  signal v2    : unsigned(47 downto 0) := (others => '0');
  signal c3, c4, c5 : unsigned(7 downto 0) := (others => '0');
  signal ph, pl : unsigned(11 downto 0) := (others => '0'); -- c(7:4) fs, c(3:0) fs
  signal pm    : unsigned(15 downto 0) := (others => '0');
  -- dot products: the sum of the lanes, one clock before the accumulator
  signal l1_v   : std_logic := '0';
  signal l1_k   : natural range 0 to 8*NX-1 := 0;
  signal l1_first, l1_last : std_logic := '0';   -- the first, the last products of a light
  signal l1_sum : signed(33 downto 0) := (others => '0');
  signal fs    : unsigned(7 downto 0) := (others => '0');

  signal k_c   : natural range 0 to 7 := 0;   -- issue counters
  signal i_c   : natural range 0 to 2 := 0;
  signal s_c   : natural range 0 to 1 := 0;
  signal wait_c : natural range 0 to G_LAT+1 := 0;
  signal drain  : natural range 0 to G_LAT+1 := 0;   -- after a reset: the products that are in the multipliers are ignored
  signal rv0    : std_logic;

  -- lanes
  signal m_v   : std_logic := '0';
  signal m_tag : std_logic_vector(TW-1 downto 0) := (others => '0');   -- side 5, k 4:2, c 1:0
  signal m_a, m_b : s17_arr := (others => (others => '0'));
  signal r_v   : std_logic_vector(0 to 2) := (others => '0');
  signal r_tag : tag_arr;
  signal r_p   : s34_arr;
  -- CMAT
  signal cm_v  : std_logic := '0';
  signal cm_tag : std_logic_vector(2 downto 0) := (others => '0');
  signal cm_a  : signed(38 downto 0) := (others => '0');
  signal cm_b  : signed(16 downto 0) := (others => '0');
  signal cr_v  : std_logic;
  signal cr_tag : std_logic_vector(2 downto 0);
  signal cr_p  : signed(55 downto 0);

  -- G_LAHEAD: overlap of the sums and of the end stage (see the description)
  signal sn_l, sn_s : std_logic_vector(1 to G_LAT+2) := (others => '0');   -- the last product of a sum: issue + n clocks
  signal shl, shs : acc_arr := (others => (others => '0'));
  signal sh_v     : std_logic := '0';       -- shl, shs have the sums of vertex fx
  signal sh_busy  : std_logic := '0';       -- a vertex is between its last issue and its first channel
  subtype x_t is unsigned(2 downto 0);      -- number of a vertex mod 8
  type x_arr is array (0 to 7) of x_t;
  signal ix, fx   : x_t := (others => '0'); -- the next vertex of the state machine, the vertex of shl
  signal f_x      : x_arr := (others => (others => '0'));
  type ev8_t is array (0 to 7) of std_logic_vector(7 downto 0);
  type ev9_t is array (0 to 7) of unsigned(8 downto 0);
  type ev32_t is array (0 to 7) of std_logic_vector(31 downto 0);
  signal ev_cv, ev_cv2 : ev32_t := (others => (others => '0'));   -- two read ports
  signal ev_fs    : ev8_t := (others => (others => '0'));
  signal ev_ff    : ev9_t := (others => (others => '0'));         -- fog factor
  signal ev_en, ev_fog, ev_two : std_logic_vector(0 to 7) := (others => '0');
  signal ev_n     : natural range 0 to 8 := 0;                    -- vertices from the start to the end
  signal fs255    : std_logic_vector(0 to 2) := (others => '0');
  signal fp_ok    : std_logic;              -- a channel of shl is read
  signal e1_v     : std_logic := '0';
  signal e1_tag   : std_logic_vector(5 downto 0) := (others => '0');
  signal e1_a     : signed(38 downto 0) := (others => '0');
  signal e1_b     : signed(17 downto 0) := (others => '0');
  type s1_arr is array (0 to G_LAT) of unsigned(39 downto 0);
  signal e1_s     : s1_arr := (others => (others => '0'));        -- shs + em, beside the multiplier
  signal e4_v     : std_logic := '0';
  signal e4_tag   : std_logic_vector(5 downto 0) := (others => '0');
  signal e4_p     : signed(56 downto 0) := (others => '0');

  signal done  : std_logic := '0';
  signal front, back : std_logic_vector(23 downto 0) := (others => '0');

  -- G_LFAST: n H of the directional specular lights in DOT (hph: the lane step of n H), its sum (hsum, valid hv
  -- for light hk), the side and q (q1, q2: the request), the results (svm) and the open specular values (spend)
  type svm_arr is array (0 to 8*NX-1) of unsigned(14 downto 0);
  signal hph   : std_logic := '0';
  signal l1_h  : std_logic := '0';
  signal hsum  : signed(33 downto 0) := (others => '0');
  signal hv    : std_logic := '0';
  signal hk    : natural range 0 to 8*NX-1 := 0;
  signal q1_v, q2_v : std_logic := '0';
  signal q1_k, q2_k : natural range 0 to 8*NX-1 := 0;
  signal q1_d  : signed(33 downto 0) := (others => '0');
  signal q2_q  : unsigned(16 downto 0) := (others => '0');
  signal svm   : svm_arr := (others => (others => '0'));
  -- one bit for each light and context (timing round 2026-12-22: before a counter, dpos and dneg went through the select
  -- of light hk and two adders)
  signal spend : std_logic_vector(0 to 8*NX-1) := (others => '0');
  -- G_LAHEAD
  signal a_v, a_go, a_h : std_logic := '0';          -- the issue works; it has the lanes; n H
  signal a_k   : natural range 0 to 7 := 0;
  signal a_i   : natural range 0 to 2 := 0;
  signal a_rp  : unsigned(1 downto 0) := (others => '0');   -- the next vertex of the issue in the FIFO
  signal a_n   : natural range 0 to 4 := 0;          -- vertices in the FIFO that the issue did not take
  signal ax, bx : natural range 0 to 1 := 1;
  signal bo    : natural range 0 to 8 := 0;          -- 8 bx: the context in dk, dpos, dneg, svm
  signal abusy, adok : std_logic_vector(0 to 1) := "00";
  signal a_take : boolean;                           -- the issue takes the next vertex into the context not ax
  signal dot_l : natural range 0 to 7 := 0;          -- the last light of dot_m
  signal spec_h : std_logic;                -- light k_c is a directional specular light of a vertex with specular
  signal ptag_i, ptag_o : std_logic_vector(2 + NX downto 0);   -- pow tag: 3 (G_LAHEAD: 4) this unit, rest context, k
  signal full_own : std_logic;

  -- the lowest light of m from k on (0 without one), a light of m above k
  function f_from(m : std_logic_vector(0 to 7); k : natural) return natural is
  begin
    for j in 0 to 7 loop
      if j >= k and m(j) = '1' then
        return j;
      end if;
    end loop;
    return 0;
  end function f_from;
  function f_more(m : std_logic_vector(0 to 7); k : natural) return boolean is
  begin
    for j in 0 to 7 loop
      if j > k and m(j) = '1' then
        return true;
      end if;
    end loop;
    return false;
  end function f_more;

  function f_nl(o : xf_obj_t) return natural is
  begin
    if to_integer(o.nl) > G_LIGHTS then
      return G_LIGHTS;
    end if;
    return to_integer(o.nl);
  end function f_nl;

  function f_sides(o : xf_obj_t) return natural is
  begin
    if G_TWO_SIDE and o.flags(C_XF_TWO) = '1' then
      return 2;
    end if;
    return 1;
  end function f_sides;

begin
  spec_g : if G_LIGHT_SPEC and not G_LFAST generate
    spec_start <= '1' when st = S_SPEC_POW and (not G_LPIPE or full_pow = '0') else '0';
    pow_busy   <= '1' when G_LPIPE and (st = S_SPEC_POW or st = S_SPEC_WAIT) else '0';
    pow : entity work.sgpu_xf_spec_pow
      port map (clk_i, rst_i, pow_start, pow_qi, pow_ei, spec_done, spec_value);
    pow_start <= spec_start or fp_v;
    pow_qi    <= fp_q when fp_v = '1' else spec_q;
    pow_ei    <= fp_e when fp_v = '1' else obj_i.spec_power;
    full_own  <= '1';
  end generate;
  -- G_LFAST: the requests of this unit (q2_v) have priority, the positional unit holds for one clock (q1_v)
  spec_fast_g : if G_LIGHT_SPEC and G_LFAST generate
    spec_start <= '0';
    pow_busy   <= '0';
    pow : entity work.sgpu_xf_spec_pow
      generic map (G_TW => 3 + NX)
      port map (clk_i => clk_i, rst_i => rst_i, valid_i => pow_start, q_i => pow_qi, exponent_i => pow_ei,
                valid_o => spec_done, result_o => spec_value, tag_i => ptag_i, tag_o => ptag_o);
    pow_start <= q2_v or fp_v;
    pow_qi    <= q2_q when q2_v = '1' else fp_q;
    pow_ei    <= obj_i.spec_power when q2_v = '1' else fp_e;
    ptag_i    <= q2_v & std_logic_vector(to_unsigned(q2_k, 2 + NX));
    full_own  <= not ptag_o(2 + NX);
  end generate;
  assert not G_LTAIL or G_LPIPE report "sgpu_xf_light: G_LTAIL needs G_LPIPE" severity failure;
  assert not G_LFAST or G_LPIPE report "sgpu_xf_light: G_LFAST needs G_LPIPE" severity failure;

  assert not G_LQUEUE or (G_LFAST and G_LTAIL) report "sgpu_xf_light: G_LQUEUE needs G_LFAST and G_LTAIL" severity failure;

  assert not G_LAHEAD or G_LQUEUE report "sgpu_xf_light: G_LAHEAD needs G_LQUEUE" severity failure;

  full_g : if G_LIGHT_FULL generate
    -- a register (timing): obj_i holds for the object, the first vertex starts clocks after its load
    full_act_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        full_act <= obj_i.ext2 when obj_i.full_mask /= x"00" and obj_i.flags(C_XF_LIGHT_V) = '1' else '0';
      end if;
    end process full_act_p;
    full_start <= start_i and en_i and full_act when st = S_IDLE or G_LPIPE else '0';
    full_nl    <= f_nl(obj_i);
    full : entity work.sgpu_xf_light_full
      generic map (G_LAT => G_LAT, G_LPIPE => G_LPIPE, G_LFAST => G_LFAST, G_LQUEUE => G_LQUEUE)
      port map (clk_i => clk_i, rst_i => rst_i, obj_i => obj_i, nl_i => full_nl, start_i => full_start,
                p_i => p_i, n_i => n_i, ext2_we_i => ext2_we_i, ext2_k_i => ext2_k_i, ext2_w_i => ext2_w_i,
                ext2_d_i => ext2_d_i, pow_v_o => fp_v, pow_q_o => fp_q, pow_e_o => fp_e,
                pow_done_i => spec_done, pow_val_i => spec_value, done_o => full_done, rk_i => k_c, rctx_i => sx, busy_o => full_busy, pow_act_o => full_pow,
                pow_busy_i => pow_busy, pow_hold_i => q1_v, pow_own_i => full_own,
                y_o => full_y, a_o => full_a, s_o => full_s, amb_o => full_amb,
                dpos_o => full_dpos, dneg_o => full_dneg);
  end generate full_g;
  queue_g : if G_LQUEUE generate
    go      <= '1' when vq_n /= 0 else '0';
    ready_o <= '1' when vq_n < 3 and full_busy = '0' else '0';
    i_n     <= vq(to_integer(vq_rp))(47 downto 0);
    i_cv    <= vq(to_integer(vq_rp))(79 downto 48);
    i_en    <= vq(to_integer(vq_rp))(80);
    i_fog   <= vq(to_integer(vq_rp))(81);
    vq_p : process(clk_i)
      variable n : natural range 0 to 4;
    begin
      if rising_edge(clk_i) then
        n := vq_n;
        if start_i = '1' then
          assert vq_n < 4 report "sgpu_xf_light: start without ready_o" severity failure;
          vq(to_integer(vq_wp)) <= fog_i & en_i & cv_i & n_i;
          vq_wp <= vq_wp + 1;
          n     := n + 1;
        end if;
        if st = S_IDLE and go = '1' then
          vq_rp <= vq_rp + 1;
          n     := n - 1;
        end if;
        vq_n <= n;
        if rst_i = '1' then
          vq_wp <= (others => '0');
          vq_rp <= (others => '0');
          vq_n  <= 0;
        end if;
        if G_LAHEAD then
          n := a_n;
          if start_i = '1' then
            n := n + 1;
          end if;
          if a_take then
            a_rp <= a_rp + 1;
            n    := n - 1;
          end if;
          a_n <= n;
          if rst_i = '1' then
            a_rp <= (others => '0');
            a_n  <= 0;
          end if;
          dot_l <= 0;
          for j in 0 to 7 loop
            if dot_m(j) = '1' then
              dot_l <= j;
            end if;
          end loop;
        end if;
        -- constant for the object: two clocks after its load, before the first vertex
        for j in 0 to 7 loop
          dot_m(j) <= '0';
          amb_m(j) <= '0';
          spc_m(j) <= '0';
          if j < f_nl(obj_i) then
            amb_m(j) <= full_act and obj_i.full_mask(j);
            dot_m(j) <= not (full_act and obj_i.full_mask(j));
            spc_m(j) <= obj_i.spec_mask(j);
          end if;
        end loop;
      end if;
    end process vq_p;
  else generate
    go      <= start_i or pend when G_LPIPE else start_i;
    ready_o <= '1' when pend = '0' and full_busy = '0' else '0';
    i_n     <= n_i;
    i_cv    <= cv_i;
    i_en    <= en_i;
    i_fog   <= fog_i;
  end generate queue_g;
  dl_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if dl_we_i(0) = '1' then dl_r0(to_integer(dl_k_i(0))) <= dl_d_i(0); end if;
      if dl_we_i(1) = '1' then dl_r1(to_integer(dl_k_i(1))) <= dl_d_i(1); end if;
      if dl_we_i(2) = '1' then dl_r2(to_integer(dl_k_i(2))) <= dl_d_i(2); end if;
      if dm_v = '1' then dk(dm_k) <= dm; end if;
    end if;
  end process dl_p;
  a_go   <= '1' when G_LAHEAD and a_v = '1' and st /= S_ACC and st /= S_AMB and st /= S_SPEC_ADD else '0';
  a_take <= G_LAHEAD and a_v = '0' and a_n /= 0 and abusy(1 - ax) = '0';
  bo     <= 8 * bx when G_LAHEAD else 0;
  dl_ra <= a_k + 8 when a_go = '1' and a_h = '1' else
           a_k when a_go = '1' else
           k_c + 8 when G_LIGHT_SPEC and (spec_ph = '1' or (G_LFAST and hph = '1')) else k_c;
  dl_q0 <= dl_r0(dl_ra);
  dl_q1 <= dl_r1(dl_ra);
  dl_q2 <= dl_r2(dl_ra);
  lv(0) <= signed(dl_q0(15 downto 0));
  lv(1) <= signed(dl_q0(31 downto 16));
  lv(2) <= signed(dl_q1(15 downto 0));
  lc(0) <= unsigned(dl_q1(31 downto 16));
  lc(1) <= unsigned(dl_q2(15 downto 0));
  lc(2) <= unsigned(dl_q2(31 downto 16));

  acc_q <= acc(f_c);
  rv0   <= r_v(0) when drain = 0 else '0';

  -- one scalar factor for all lanes
  fac_p : process(all)
  begin
    fac <= (others => '0');
    if G_LFAST and G_LIGHT_SPEC and spec_ph = '1' then
      fac <= resize(svm(bo + k_c), 16);         -- the specular factor of light k_c
      if G_LIGHT_FULL and pos_c = '1' then
        fac <= resize(full_s, 16);
      end if;
    elsif G_LIGHT_SPEC and spec_ph = '1' then
      fac <= resize(spec_val, 16);
    elsif G_LIGHT_FULL and st = S_AMB then
      fac <= resize(full_a, 16);
    elsif use_c = '1' then
      fac <= dk(bo + k_c);
      if G_LIGHT_FULL and pos_c = '1' then
        fac <= full_y;
      end if;
    end if;
  end process fac_p;

  -- the light term of light k uses its color on this side: computed for all lights from registers,
  -- then chosen by k_c (the same as (s_c = 0 and dp_c) or (s_c = 1 and dn_c) or (G_LFAST and dn_c))
  use_g : for k in 0 to 7 generate
    signal pk, dpk, dnk : std_logic;
  begin
    pk  <= full_act and obj_i.full_mask(k);
    dpk <= full_dpos(k) when pk = '1' else dpos(bo + k);
    dnk <= full_dneg(k) when pk = '1' else dneg(bo + k);
    use_k(k) <= '1' when (s_c = 0 and dpk = '1') or (s_c = 1 and dnk = '1') or (G_LFAST and dnk = '1') else '0';
  end generate use_g;
  use_c <= use_k(k_c);

  spec_on <= '1' when G_LIGHT_SPEC and obj_i.ext = '1' and obj_i.spec_mask /= x"00" and f_nl(obj_i) /= 0 else '0';
  f_early <= 0 when G_LFAST or obj_i.flags(C_XF_CMAT) = '1' or spec_on = '1' or f_sides(obj_i) = 1
             else minimum(3, f_nl(obj_i));
  spec_h  <= '1' when G_LFAST and spec_on = '1' and obj_i.spec_mask(k_c) = '1' and pos_c = '0' else '0';
  pos_c <= full_act and obj_i.full_mask(k_c);
  dp_c  <= full_dpos(k_c) when pos_c = '1' else dpos(bo + k_c);
  dn_c  <= full_dneg(k_c) when pos_c = '1' else dneg(bo + k_c);

  assert not G_LIGHT_FULL or G_LIGHT_SPEC report "sgpu_xf_light: G_LIGHT_FULL needs G_LIGHT_SPEC" severity failure;
  assert G_LMULS = 1 or G_LMULS = 3 report "sgpu_xf_light: G_LMULS must be 1 or 3" severity failure;
  assert G_LIGHTS <= 8 report "sgpu_xf_light: G_LIGHTS must be 1 .. 8" severity failure;

  lane_g : for l in 0 to LN-1 generate
    mul : entity work.sgpu_xf_mul
      generic map (G_A => 17, G_B => 17, G_TAG => TW, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => m_v, tag_i => m_tag, a_i => m_a(l), b_i => m_b(l),
                v_o => r_v(l), tag_o => r_tag(l), p_o => r_p(l));
  end generate lane_g;

  cmul_g : if not G_LAHEAD generate
    cmul : entity work.sgpu_xf_mul
      generic map (G_A => 39, G_B => 17, G_TAG => 3, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => cm_v, tag_i => cm_tag, a_i => cm_a, b_i => cm_b,
                v_o => cr_v, tag_o => cr_tag, p_o => cr_p);
  else generate
    cmul : entity work.sgpu_xf_mul
      generic map (G_A => 39, G_B => 18, G_TAG => 6, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => e1_v, tag_i => e1_tag, a_i => e1_a, b_i => e1_b,
                v_o => e4_v, tag_o => e4_tag, p_o => e4_p);
    cr_v   <= '0';
    cr_tag <= (others => '0');
    cr_p   <= (others => '0');
  end generate cmul_g;
  -- the first channel waits for the fog factor of the vertex
  fp_ok <= '1' when sh_v = '1' and (f_c /= 0 or not G_FOG or ev_fog(to_integer(fx)) = '0' or fq_n /= 0) else '0';

  proc : process(clk_i)
    variable nl, ns : natural;
    variable kk, cc, ss, jj : natural;
    variable dv : signed(33 downto 0);
    variable cvc : unsigned(7 downto 0);
    variable fv  : signed(18 downto 0);
    variable a37 : unsigned(55 downto 0);
    variable spn : std_logic_vector(0 to 8*NX-1);
    variable acn : acc_arr;
    variable e_l, e_s : std_logic;         -- G_LAHEAD: the issue of the last product of a sum
    variable vn  : natural range 0 to 8;
    variable fsv : unsigned(7 downto 0);
    variable cb  : unsigned(7 downto 0);
  begin
    if rising_edge(clk_i) then
      nl := f_nl(obj_i);
      ns := f_sides(obj_i);
      m_v  <= '0';
      cm_v <= '0';
      done <= '0';
      e_l  := '0';
      e_s  := '0';
      vn   := ev_n;
      if full_done = '1' then
        full_have <= '1';
      end if;
      if G_LQUEUE then
        if full_done = '1' and not (st = S_FULLW and full_n /= 0) then
          full_n <= full_n + 1;
        elsif full_done = '0' and st = S_FULLW and full_n /= 0 then
          full_n <= full_n - 1;
        end if;
      end if;

      -- the operands of the lanes: the dot products, else factor x color (valid: m_v)
      for l in 0 to LN-1 loop
        if st = S_DOT or (G_LIGHT_SPEC and st = S_SPEC_DOT) then
          m_a(l) <= resize(n_r(i_c + l), 17);
          m_b(l) <= resize(lv(i_c + l), 17);
        elsif a_go = '1' then
          m_a(l) <= resize(n_r(a_i + l), 17);
          m_b(l) <= resize(lv(a_i + l), 17);
        else
          m_a(l) <= signed(resize(fac, 17));
          m_b(l) <= signed(resize(lc(i_c + l), 17));
          if G_LIGHT_FULL and st = S_AMB then
            m_b(l) <= signed(resize(full_amb(i_c + l), 17));
          end if;
        end if;
      end loop;
      cm_tag <= std_logic_vector(to_unsigned(f_c, 3));
      cm_a   <= signed(resize(acc_q, 39));

      -- collect the products of the lanes (all lanes of a clock have the same tag)
      if G_LAHEAD then
        acn := acc;
        if sn_l(G_LAT+2) = '1' or sn_s(G_LAT+2) = '1' then
          acn := (others => (others => '0'));
        end if;
        for ch in 0 to 5 loop
          -- LN = 3: the lane is the channel mod 3
          for l in 0 to LN-1 loop
            if rv0 = '1' and r_tag(0)(TB_DOT) = '0' and to_integer(unsigned(r_tag(0)(1 downto 0))) + l = ch mod 3
              and (r_tag(0)(TB_BOTH) = '1' or (r_tag(0)(5) = '1') = (ch >= 3)) then
              acn(ch) := acn(ch) + unsigned(r_p(l)(31 downto 0));
            end if;
          end loop;
        end loop;
        for ch in 0 to 5 loop              -- at most 16 products of 32 bits
          acn(ch)(37 downto 36) := "00";
        end loop;
        acc <= acn;
        if sn_l(G_LAT+2) = '1' then
          shl <= acc;
        end if;
        if sn_s(G_LAT+2) = '1' then
          shs <= acc;
          if sn_l(G_LAT+2) = '1' then
            shs <= (others => (others => '0'));
          end if;
          for ch in 0 to 5 loop            -- 8 products of 31 bits
            shs(ch)(37 downto 34) <= "0000";
          end loop;
          sh_v <= '1';
        end if;
      elsif rv0 = '1' then
        kk := to_integer(unsigned(r_tag(0)(4 downto 2)));
        ss := 0;
        if r_tag(0)(5) = '1' then
          ss := 1;
        end if;
        if (not G_LFAST and (st = S_DOT or st = S_DOTW or st = S_SPEC_DOT or st = S_SPEC_DOTW))
          or (G_LFAST and r_tag(0)(TB_DOT) = '1') then
          null;   -- the dot products: l1_* below
        else
          for l in 0 to LN-1 loop
            cc := to_integer(unsigned(r_tag(0)(1 downto 0))) + l;
            acc(3*ss + cc) <= acc(3*ss + cc) + unsigned(r_p(l)(31 downto 0));
            if G_LFAST and r_tag(0)(TB_BOTH) = '1' then   -- the same product for the back side
              acc(3 + cc) <= acc(3 + cc) + unsigned(r_p(l)(31 downto 0));
            end if;
          end loop;
        end if;
      end if;
      -- dot products: 1. the sum of the lanes, 2. the accumulator
      l1_v <= '0';
      if rv0 = '1' and ((not G_LFAST and (st = S_DOT or st = S_DOTW or st = S_SPEC_DOT or st = S_SPEC_DOTW))
                           or (G_LFAST and r_tag(0)(TB_DOT) = '1')) then
        l1_h <= r_tag(0)(5);
        dv := (others => '0');
        for l in 0 to LN-1 loop
          dv := dv + r_p(l);
        end loop;
        l1_sum <= dv;
        l1_k   <= to_integer(unsigned(r_tag(0)(4 downto 2)));
        if G_LAHEAD and r_tag(0)(TB_X) = '1' then
          l1_k <= 8 + to_integer(unsigned(r_tag(0)(4 downto 2)));
        end if;
        l1_v   <= '1';
        l1_first <= '0';
        l1_last  <= '0';
        if r_tag(0)(1 downto 0) = "00" then
          l1_first <= '1';
        end if;
        if to_integer(unsigned(r_tag(0)(1 downto 0))) + LN >= 3 then
          l1_last <= '1';
        end if;
      end if;
      -- 3. the absolute value, 4. the saturation, 5. the write of dk
      da_v <= '0';
      db_v <= da_v;
      db_k <= da_k;
      dm_v <= db_v;
      dm_k <= db_k;
      hv <= '0';
      if l1_v = '1' then
        if G_LFAST and l1_h = '1' then     -- n H (G_LFAST)
          if l1_first = '1' then
            hsum <= l1_sum;
          else
            hsum <= hsum + l1_sum;
          end if;
          hk <= l1_k;
          hv <= l1_last;
        elsif not G_LFAST and (st = S_SPEC_DOT or st = S_SPEC_DOTW) then
          spec_sum <= spec_sum + l1_sum;
        else
          dv := l1_sum;
          if l1_first = '0' then
            dv := dsum + l1_sum;
          end if;
          dsum <= dv;
          da_k <= l1_k;
          da_v <= l1_last;
        end if;
      end if;
      if da_v = '1' then
        dabs       <= unsigned(abs(dsum));
        dpos(da_k) <= '1' when dsum > 0 else '0';
        dneg(da_k) <= dsum(33);
      end if;
      dm <= dabs(29 downto 14);
      if dabs(33 downto 30) /= "0000" then
        dm <= (others => '1');
      end if;
      if cr_v = '1' then
        jj := to_integer(unsigned(cr_tag));
        a37 := unsigned(cr_p) + to_unsigned(2**15, 56);
        acc(jj) <= resize(shift_right(a37, 16), 38);
      end if;

      spn := spend;
      -- G_LFAST: the specular term of a directional light (as S_SPEC_SEL .. S_SPEC_WAIT): the side of n L (its
      -- dpos, dneg are written one clock before hv), q, the request (q2_v), the result (svm); spend has the
      -- n H in work
      if G_LFAST and G_LIGHT_SPEC then
        q1_v <= '0';
        if hv = '1' then
          if dpos(hk) = '1' or (ns = 2 and dneg(hk) = '1') then
            q1_v <= '1';
          end if;
          for i in spn'range loop
            if hk = i and dpos(i) = '0' and (ns /= 2 or dneg(i) = '0') then
              spn(i) := '0';                 -- no specular term on this side
            end if;
          end loop;
        end if;
        q1_k <= hk;
        if dneg(hk) = '1' then
          q1_d <= -hsum;
        else
          q1_d <= hsum;
        end if;
        q2_v <= q1_v;
        q2_k <= q1_k;
        if q1_d <= 0 then
          q2_q <= (others => '0');
        elsif q1_d >= 2**28 then
          q2_q <= to_unsigned(65536, 17);
        else
          q2_q <= unsigned(q1_d(28 downto 12));
        end if;
        if spec_done = '1' and ptag_o(2 + NX) = '1' then
          kk := to_integer(unsigned(ptag_o(1 + NX downto 0)));
          svm(kk) <= spec_value;
          spn(kk) := '0';
        end if;
        if G_LAHEAD then
          -- counted with the issue of n L: n H can wait for the lanes until dk is written (adok)
          if a_go = '1' and a_h = '0' and a_i + LN >= 3 and spec_on = '1' and obj_i.spec_mask(a_k) = '1' then
            spn(8 * (ax mod NX) + a_k) := '1';
          end if;
        elsif st = S_DOT and hph = '1' and i_c + LN >= 3 then
          spn(k_c) := '1';
        end if;
        spend <= spn;
      end if;

      -- G_LAHEAD: the issue of the dot products
      if G_LAHEAD then
        if dm_v = '1' and dm_k mod 8 = dot_l then
          adok(dm_k / 8) <= '1';           -- dk is written in this clock
        end if;
        if a_take then
          ax <= 1 - ax;
          abusy(1 - ax) <= '1';
          n_r(0) <= signed(vq(to_integer(a_rp))(15 downto 0));
          n_r(1) <= signed(vq(to_integer(a_rp))(31 downto 16));
          n_r(2) <= signed(vq(to_integer(a_rp))(47 downto 32));
          a_k <= f_from(dot_m, 0);
          a_i <= 0;
          a_h <= '0';
          if vq(to_integer(a_rp))(80) = '1' and dot_m /= x"00" then
            a_v <= '1';
          else
            adok(1 - ax) <= '1';
          end if;
        end if;
        if a_go = '1' then
          m_v   <= '1';
          m_tag <= (others => '0');
          m_tag(4 downto 2) <= std_logic_vector(to_unsigned(a_k, 3));
          m_tag(1 downto 0) <= std_logic_vector(to_unsigned(a_i, 2));
          m_tag(TB_DOT)     <= '1';
          m_tag(5)          <= a_h;
          if ax = 1 then
            m_tag(TB_X) <= '1';
          end if;
          if a_i + LN >= 3 then
            a_i <= 0;
            if a_h = '0' and spec_on = '1' and obj_i.spec_mask(a_k) = '1' then
              a_h <= '1';
            else
              a_h <= '0';
              a_k <= f_from(dot_m, a_k + 1);
              if not f_more(dot_m, a_k) then
                a_v <= '0';
              end if;
            end if;
          else
            a_i <= a_i + LN;
          end if;
        end if;
      end if;

      if G_LPIPE and not G_LQUEUE and start_i = '1' and st /= S_IDLE then
        pend <= '1';
      end if;
      case st is
        when S_IDLE =>
          if go = '1' then
            pend <= '0';
            if i_en = '1' and full_act = '1' then
              sx <= sx + 1;
            end if;
            if not G_LAHEAD then
              n_r(0) <= signed(i_n(15 downto 0));
              n_r(1) <= signed(i_n(31 downto 16));
              n_r(2) <= signed(i_n(47 downto 32));
            end if;
            bx     <= 1 - bx;
            cv_r   <= i_cv;
            en_r   <= i_en;
            if G_FOG then
              fog_r <= i_fog;
            end if;
            if G_VALPHA and obj_i.valpha = '1' then
              fs <= f_xf_fs(obj_i.fsm, f_xf_vertex_alpha(obj_i, i_en, unsigned(i_cv(31 downto 24))));
            else
              fs <= f_xf_fs(obj_i.fsm, obj_i.alpha);
            end if;
            if not G_LPIPE then
              full_have <= '0';
            end if;
            spec_ph   <= '0';
            hph       <= '0';
            if not G_LAHEAD then
              for s in 0 to 1 loop
                for ch in 0 to 2 loop
                  acc(3*s + ch) <= shift_left(resize(obj_i.amb(ch), 38), 14);
                end loop;
              end loop;
            end if;
            k_c <= 0;
            i_c <= 0;
            s_c <= 0;
            if G_LAHEAD then
              if G_VALPHA and obj_i.valpha = '1' then
                fsv := f_xf_fs(obj_i.fsm, f_xf_vertex_alpha(obj_i, i_en, unsigned(i_cv(31 downto 24))));
              else
                fsv := f_xf_fs(obj_i.fsm, obj_i.alpha);
              end if;
              ev_cv(to_integer(ix))  <= i_cv;
              ev_cv2(to_integer(ix)) <= i_cv;
              ev_fs(to_integer(ix))  <= std_logic_vector(fsv);
              ev_en(to_integer(ix))  <= i_en;
              ev_fog(to_integer(ix)) <= i_fog;
              ev_two(to_integer(ix)) <= '0';
              if i_en = '1' and ns = 2 then
                ev_two(to_integer(ix)) <= '1';
              end if;
              ix <= ix + 1;
              vn := vn + 1;
              assert ev_n < 8 or f_end report "sgpu_xf_light: too many vertices" severity failure;
            else
              f_c <= 0;
            end if;
            f_n <= 3;
            if i_en = '1' and ns = 2 then
              f_n <= 6;
            end if;
            if G_LAHEAD and (i_en = '0' or nl = 0) then
              st <= S_END;
            elsif i_en = '0' then
              st <= S_F1;
            elsif nl = 0 then
              st <= S_DK;
            else
              st <= S_DOT;
              if G_LQUEUE then
                k_c    <= f_from(dot_m, 0);
                wait_c <= 0;
                if dot_m = x"00" then      -- only positional lights
                  k_c    <= f_from(amb_m, 0);
                  wait_c <= G_LAT+1;
                  st     <= S_FULLW;
                end if;
              end if;
              if G_LAHEAD then
                k_c    <= 0;
                wait_c <= G_LAT+1;
                st     <= S_DK;
                if full_act = '1' then
                  k_c <= f_from(amb_m, 0);
                  st  <= S_FULLW;
                elsif adok(1 - bx) = '1' then
                  st <= S_ACC;
                end if;
              end if;
            end if;
          end if;

        when S_DOT =>
          -- issue n_i L_k,i for i = i_c .. i_c + L - 1 (G_LFAST: then n_i H_k,i with hph)
          m_v   <= '1';
          m_tag(5 downto 0) <= '0' & std_logic_vector(to_unsigned(k_c, 3)) & std_logic_vector(to_unsigned(i_c, 2));
          if G_LFAST then
            m_tag(TB_DOT)  <= '1';
            m_tag(TB_BOTH) <= '0';
            m_tag(5)       <= hph;
          end if;
          if i_c + LN >= 3 then
            i_c <= 0;
            if G_LFAST and hph = '0' and spec_h = '1' then
              hph <= '1';
            else
              hph <= '0';
              if (not G_LQUEUE and k_c + 1 >= nl) or (G_LQUEUE and not f_more(dot_m, k_c)) then
                k_c    <= 0;
                wait_c <= 0;
                st     <= S_DOTW;
                if G_LQUEUE and full_act = '1' then
                  k_c <= f_from(amb_m, 0);
                  st  <= S_FULLW;
                end if;
              elsif G_LQUEUE then
                k_c <= f_from(dot_m, k_c + 1);
              else
                k_c <= k_c + 1;
              end if;
            end if;
          else
            i_c <= i_c + LN;
          end if;

        when S_DOTW =>
          if wait_c = G_LAT+1 then
            st <= S_DK;
            if G_LIGHT_FULL and full_act = '1' and not G_LQUEUE then
              st <= S_FULLW;
            end if;
          else
            wait_c <= wait_c + 1;
          end if;

        when S_FULLW =>                    -- G_LQUEUE: then AMB, the rest of DOTW (wait_c) and DK
          if G_LQUEUE then
            if wait_c /= G_LAT+1 then
              wait_c <= wait_c + 1;
            end if;
            if full_n /= 0 then
              st <= S_AMB;
            end if;
          elsif full_have = '1' then
            full_have <= '0';
            st <= S_DK;
          end if;

        when S_DK =>                       -- dk of the light k is read (k+1) lane steps or more after this
          if (G_LAHEAD and (adok(bx) = '1' or nl = 0)) or (not G_LAHEAD and
             ((nl >= 3 and (not G_LQUEUE or full_act = '0')) or (da_v = '0' and db_v = '0'))) then
            k_c <= 0;
            i_c <= 0;
            s_c <= 0;
            if nl = 0 then
              st <= S_CM;
            else
              st <= S_ACC;
            end if;
          end if;

        when S_ACC =>
          m_v   <= '1';
          m_tag(5 downto 0) <= std_logic_vector(to_unsigned(s_c, 1)) & std_logic_vector(to_unsigned(k_c, 3))
                               & std_logic_vector(to_unsigned(i_c, 2));
          if G_LFAST then                  -- only the side of n L (the product of the other side is 0)
            m_v <= '0';
            m_tag(TW-1 downto 5) <= (others => '0');
            if dp_c = '1' then
              m_v <= '1';
            elsif dn_c = '1' and ns = 2 then
              m_v <= '1';
              m_tag(5) <= '1';
            end if;
          end if;
          if G_LAHEAD and sh_busy = '1' and k_c + 1 >= nl and i_c + LN >= 3 then
            m_v <= '0';                    -- the vertex before is not in the end stage: shl is in use
          elsif G_LFAST then
            if i_c + LN >= 3 then
              i_c <= 0;
              if k_c + 1 >= nl then
                k_c    <= 0;
                wait_c <= 0;
                st     <= S_ACCW;
                if G_LAHEAD then
                  e_l := '1';
                  if spec_on = '1' then
                    st      <= S_SPEC_SEL;
                    spec_ph <= '1';
                    if spend(8*bx to 8*bx+7) = x"00" then  -- as S_SPEC_SEL
                      st  <= S_SPEC_ADD;
                      k_c <= f_from(spc_m, 0);
                    end if;
                  else
                    e_s := '1';
                    st  <= S_IDLE;
                    abusy(bx) <= '0';
                    adok(bx)  <= '0';
                  end if;
                elsif G_LQUEUE then
                  if spec_on = '1' and obj_i.flags(C_XF_CMAT) = '0' then
                    st      <= S_SPEC_SEL;
                    spec_ph <= '1';
                  end if;
                elsif G_LIGHT_FULL and full_act = '1' then
                  st <= S_AMB;
                end if;
              else
                k_c <= k_c + 1;
              end if;
            else
              i_c <= i_c + LN;
            end if;
          elsif i_c + LN >= 3 then
            i_c <= 0;
            if k_c + 1 >= nl then
              k_c <= 0;
              if s_c + 1 >= ns then
                s_c    <= 0;
                wait_c <= 0;
                st     <= S_ACCW;
                if G_LIGHT_FULL and full_act = '1' then
                  st <= S_AMB;
                end if;
              else
                s_c <= s_c + 1;
              end if;
            else
              k_c <= k_c + 1;
            end if;
          else
            i_c <= i_c + LN;
          end if;

        when S_AMB =>                      -- the ambient terms of the positional lights, both sides
          m_v   <= pos_c;
          m_tag(5 downto 0) <= std_logic_vector(to_unsigned(s_c, 1)) & std_logic_vector(to_unsigned(k_c, 3))
                               & std_logic_vector(to_unsigned(i_c, 2));
          if G_LFAST then                  -- one product for both sides
            m_tag(TW-1 downto 5) <= (others => '0');
            if ns = 2 then
              m_tag(TB_BOTH) <= '1';
            end if;
            if G_LQUEUE and wait_c /= G_LAT+1 then
              wait_c <= wait_c + 1;
            end if;
            if i_c + LN >= 3 then
              i_c <= 0;
              if G_LQUEUE then
                k_c <= f_from(amb_m, k_c + 1);
                if not f_more(amb_m, k_c) then
                  k_c <= 0;
                  st  <= S_DOTW;
                  if wait_c = G_LAT+1 then
                    st <= S_DK;
                  end if;
                end if;
              elsif k_c + 1 >= nl then
                k_c    <= 0;
                wait_c <= 0;
                st     <= S_ACCW;
              else
                k_c <= k_c + 1;
              end if;
            else
              i_c <= i_c + LN;
            end if;
          elsif i_c + LN >= 3 then
            i_c <= 0;
            if k_c + 1 >= nl then
              k_c <= 0;
              if s_c + 1 >= ns then
                s_c    <= 0;
                wait_c <= 0;
                st     <= S_ACCW;
              else
                s_c <= s_c + 1;
              end if;
            else
              k_c <= k_c + 1;
            end if;
          else
            i_c <= i_c + LN;
          end if;

        when S_ACCW =>
          -- the products are in acc after wait_c = G_LAT; without CMAT and the specular term the end value starts
          -- early: with two sides the front sums are complete nl lane steps before the back sums
          if wait_c + f_early >= G_LAT then
            if obj_i.flags(C_XF_CMAT) = '1' then
              st <= S_CM;
            elsif spec_on = '1' then
              k_c <= 0;
              i_c <= 0;
              st  <= S_SPEC_SEL;
              spec_ph <= '1';
            else
              st <= S_F1;
            end if;
          else
            wait_c <= wait_c + 1;
          end if;

        when S_CM =>
          if obj_i.flags(C_XF_CMAT) = '0' then
            st <= S_F1;
            if spec_on = '1' then
              k_c <= 0;
              st <= S_SPEC_SEL;
              spec_ph <= '1';
            end if;
          else
            cvc := unsigned(cv_r(8*(f_c mod 3)+7 downto 8*(f_c mod 3)));
            cm_v   <= '1';
            cm_b   <= signed(resize(cvc & cvc, 17));
            if f_c + 1 >= 3*ns then
              f_c    <= 0;
              wait_c <= 0;
              st     <= S_CMW;
              -- The sum of channel j is complete one clock before f_c = j
              -- only for G_LAT <= 4 (cmul writes acc(j) G_LAT + 2 clocks
              -- after the issue); a longer latency waits in S_CMW.
              if ns = 2 and spec_on = '0' and G_LAT <= 4 then
                st <= S_F1;
              end if;
              if G_LFAST and spec_on = '1' then     -- the specular products come after the CM results
                k_c <= 0;
                i_c <= 0;
                st  <= S_SPEC_SEL;
                spec_ph <= '1';
              end if;
            else
              f_c <= f_c + 1;
            end if;
          end if;

        when S_CMW =>
          -- one side: the sum of channel j is complete in the clock of f_c = j
          if wait_c + 2 >= G_LAT and spec_on = '0' then
            st <= S_F1;
          elsif wait_c = G_LAT then
            k_c <= 0;
            st  <= S_SPEC_SEL;
            spec_ph <= '1';
          else
            wait_c <= wait_c + 1;
          end if;

        -- specular term: the lanes give n_i H_k,i (sum in spec_sum) and pow S_k,ch (into acc)
        when S_SPEC_SEL =>
          i_c      <= 0;
          wait_c   <= 0;
          spec_sum <= (others => '0');
          if G_LFAST then                  -- all specular values of the directional lights are in svm
            if spend(8*(bx mod NX) to 8*(bx mod NX)+7) = x"00" then
              st <= S_SPEC_ADD;
              if G_LQUEUE then
                k_c <= f_from(spc_m, 0);
              end if;
            end if;
          elsif obj_i.spec_mask(k_c) = '1' and (dp_c = '1' or (ns = 2 and dn_c = '1')) then
            spec_side <= 0;
            if dn_c = '1' then
              spec_side <= 1;
            end if;
            st <= S_SPEC_DOT;
            if G_LIGHT_FULL and pos_c = '1' then
              spec_val <= full_s;
              st <= S_SPEC_ADD;
            end if;
          elsif k_c + 1 >= nl then
            st <= S_F1;
          else
            k_c <= k_c + 1;
          end if;

        when S_SPEC_DOT =>
          m_v   <= '1';
          m_tag <= (others => '0');
          if i_c + LN >= 3 then
            i_c <= 0;
            st  <= S_SPEC_DOTW;
          else
            i_c <= i_c + LN;
          end if;

        when S_SPEC_DOTW =>
          if wait_c = G_LAT+1 then
            st <= S_SPEC_NEG;
          else
            wait_c <= wait_c + 1;
          end if;

        when S_SPEC_NEG =>
          if spec_side = 1 then
            spec_d <= -spec_sum;
          else
            spec_d <= spec_sum;
          end if;
          st <= S_SPEC_Q;

        when S_SPEC_Q =>
          if spec_d <= 0 then
            spec_q <= (others => '0');
          elsif spec_d >= 2**28 then
            spec_q <= to_unsigned(65536, 17);
          else
            spec_q <= unsigned(spec_d(28 downto 12));
          end if;
          st <= S_SPEC_POW;

        when S_SPEC_POW =>
          if not G_LPIPE or full_pow = '0' then
            st <= S_SPEC_WAIT;
          end if;

        when S_SPEC_WAIT =>
          if spec_done = '1' then
            spec_val <= spec_value;
            i_c      <= 0;
            st       <= S_SPEC_ADD;
          end if;

        when S_SPEC_ADD =>
          m_v   <= '1';
          m_tag(5 downto 0) <= std_logic_vector(to_unsigned(spec_side, 1)) & std_logic_vector(to_unsigned(k_c, 3))
                               & std_logic_vector(to_unsigned(i_c, 2));
          wait_c <= 0;
          if G_LFAST then                  -- each light in turn, on the side of n L
            m_v <= '0';
            m_tag(TW-1 downto 5) <= (others => '0');
            if obj_i.spec_mask(k_c) = '1' and (dp_c = '1' or (ns = 2 and dn_c = '1')) then
              m_v <= '1';
            end if;
            if dn_c = '1' then
              m_tag(5) <= '1';
            end if;
            if i_c + LN >= 3 then
              i_c <= 0;
              if (not G_LQUEUE and k_c + 1 >= nl) or (G_LQUEUE and not f_more(spc_m, k_c)) then
                k_c <= 0;
                st  <= S_SPEC_ADDW;
                if G_LAHEAD then
                  e_s := '1';
                  st  <= S_IDLE;
                  abusy(bx) <= '0';
                  adok(bx)  <= '0';
                end if;
              elsif G_LQUEUE then
                k_c <= f_from(spc_m, k_c + 1);
              else
                k_c <= k_c + 1;
              end if;
            else
              i_c <= i_c + LN;
            end if;
          elsif i_c + LN >= 3 then
            i_c <= 0;
            st  <= S_SPEC_ADDW;
          else
            i_c <= i_c + LN;
          end if;

        when S_SPEC_ADDW =>
          if wait_c = G_LAT then
            if G_LFAST then
              st <= S_F1;
            elsif k_c + 1 >= nl then
              st <= S_F1;
            else
              k_c <= k_c + 1;
              st  <= S_SPEC_SEL;
              spec_ph <= '1';
            end if;
          else
            wait_c <= wait_c + 1;
          end if;

        -- the end value of one channel in each clock (the registers f_*, v1 .. pm are below)
        when S_F1 =>
          if f_ok then   -- G_FOG: the fog factor of the vertex is there
            if f_c + 1 >= f_n then
              st <= S_FW;
              if G_LTAIL then
                st <= S_IDLE;
              end if;
              if G_LAHEAD then
                abusy(bx) <= '0';
                adok(bx)  <= '0';
              end if;
            else
              f_c <= f_c + 1;
            end if;
          end if;

        when S_FW =>
          if f_end then
            done <= '1';
            st   <= S_IDLE;
          end if;

        when S_END =>                      -- G_LAHEAD: a vertex without a product (no light)
          if sh_busy = '0' then
            e_l := '1';
            e_s := '1';
            st  <= S_IDLE;
            abusy(bx) <= '0';
            adok(bx)  <= '0';
          end if;
      end case;

      if G_LAHEAD then
        sn_l <= e_l & sn_l(1 to G_LAT+1);
        sn_s <= e_s & sn_s(1 to G_LAT+1);
        -- shl is free for the next vertex: its sum comes G_LAT + 2 clocks or more after the first channel was read
        -- (6 channels, the last one is read in the clock of the write)
        if e_s = '1' then
          sh_busy <= '1';
        elsif fp_ok = '1' and f_c = 0 then
          sh_busy <= '0';
        end if;
        if fp_ok = '1' then
          if f_c = 0 and G_FOG and ev_fog(to_integer(fx)) = '1' then
            ev_ff(to_integer(fx)) <= fq(to_integer(fq_rp));
          end if;
          if f_c = 5 or (f_c = 2 and ev_two(to_integer(fx)) = '0') then
            f_c  <= 0;
            sh_v <= '0';
            fx   <= fx + 1;
          else
            f_c <= f_c + 1;
          end if;
        end if;
        if f_end then
          done <= '1';
          vn   := vn - 1;
        end if;
        ev_n <= vn;
      elsif G_LTAIL then
        if f_end then
          done   <= '1';
          t_busy <= '0';
        end if;
        if st = S_F1 and f_ok and f_c = 0 then
          t_busy <= '1';
          t_en   <= en_r;
          t_cv   <= cv_r;
          t_fog  <= fog_r;
          t_fs   <= fs;
          t_n    <= f_n;
        end if;
      end if;

      -- G_FOG: the FIFO of the fog factors (the head is used up at the end of its vertex)
      if G_FOG then
        if fog_we_i = '1' then
          fq(to_integer(fq_wp)) <= fog_f_i;
          fq_wp <= fq_wp + 1;
        end if;
        if (G_LAHEAD and fp_ok = '1' and f_c = 0 and ev_fog(to_integer(fx)) = '1')
          or (not G_LAHEAD and (G_LTAIL or st = S_FW) and f_end and e_fog = '1') then
          fq_rp <= fq_rp + 1;
          if fog_we_i = '0' then
            fq_n <= fq_n - 1;
          end if;
        elsif fog_we_i = '1' then
          fq_n <= fq_n + 1;
        end if;
      end if;

      f_v(0) <= '1' when st = S_F1 and f_ok else '0';
      f_j(0) <= f_c;
      f_v(1 to 7) <= f_v(0 to 6);
      f_j(1 to 7) <= f_j(0 to 6);
      v1 <= shift_left(resize(obj_i.em(f_c mod 3), 40), 14) + resize(acc_q, 40);
      if G_LAHEAD then
        e1_v   <= fp_ok;
        e1_tag <= std_logic_vector(fx) & std_logic_vector(to_unsigned(f_c, 3));
        e1_a   <= signed(resize(shl(f_c), 39)) + signed(shift_left(resize(obj_i.amb(f_c mod 3), 39), 14));
        cb     := unsigned(ev_cv(to_integer(fx))(8*(f_c mod 3)+7 downto 8*(f_c mod 3)));
        e1_b   <= to_signed(65536, 18);    -- x 65536, then >> 16: no change
        if obj_i.flags(C_XF_CMAT) = '1' then
          e1_b <= signed(resize(cb & cb, 18));
        end if;
        e1_s(0) <= shift_left(resize(obj_i.em(f_c mod 3), 40), 14) + resize(shs(f_c), 40);
        e1_s(1 to G_LAT) <= e1_s(0 to G_LAT-1);
        -- (p + 2^15) >> 16, plus the specular and the emission term
        a37 := unsigned(e4_p(55 downto 0)) + (e1_s(G_LAT) & x"8000");
        v1  <= a37(55 downto 16);
        f_v(0) <= '0';
        if drain = 0 then                  -- not the channels from before a reset
          f_v(0) <= e4_v;
        end if;
        f_j(0) <= to_integer(unsigned(e4_tag(2 downto 0))) mod 6;
        f_x(0) <= unsigned(e4_tag(5 downto 3));
        f_x(1 to 7) <= f_x(0 to 6);
        fs255(0) <= '0';
        if e_fs = 255 then                 -- beside pm, c5
          fs255(0) <= '1';
        end if;
        fs255(1) <= fs255(0);
      end if;
      v2 <= shift_left(resize(v1, 48), 8) - v1 + to_unsigned(2**27, 48);
      if e_en = '0' then
        c3 <= unsigned(e_cv(8*(f_j(1) mod 3)+7 downto 8*(f_j(1) mod 3)));
      elsif v2(47 downto 36) /= 0 then
        c3 <= x"FF";
      else
        c3 <= v2(35 downto 28);
      end if;
      -- G_FOG: c = (256 fc + f (c - fc) + 128) >> 8 in three clocks (channel f_j(2) mod 3 at c3): c - fc, the
      -- product, the sum (timing: the difference and the product had one clock in an earlier build, -0.9 ns)
      x0_c  <= c3;
      x0_fc <= unsigned(obj_i.fog_c(8*(f_j(2) mod 3)+7 downto 8*(f_j(2) mod 3)));
      x0_d  <= signed(resize(c3, 10)) - signed(resize(unsigned(obj_i.fog_c(8*(f_j(2) mod 3)+7 downto 8*(f_j(2) mod 3))), 10));
      x0_f  <= fq(to_integer(fq_rp));
      if G_LAHEAD then
        x0_f <= ev_ff(to_integer(f_x(2)));
      end if;
      x1_c  <= x0_c;
      x1_fc <= x0_fc;
      x1_m  <= resize(signed('0' & x0_f) * x0_d, 19);
      if e_fog = '1' then
        fv := shift_left(signed(resize(x1_fc, 19)), 8) + x1_m + 128;   -- 0 .. 65535 + 128
        c3f <= unsigned(fv(15 downto 8));
      else
        c3f <= x1_c;
      end if;
      if G_FOG then
        ph <= c3f(7 downto 4) * e_fs;
        pl <= c3f(3 downto 0) * e_fs;
        c4 <= c3f;
      else
        ph <= c3(7 downto 4) * e_fs;
        pl <= c3(3 downto 0) * e_fs;
        c4 <= c3;
      end if;
      pm <= shift_left(resize(ph, 16), 4) + resize(pl, 16);
      c5 <= c4;
      cvc := f_div255(pm);
      if (not G_LAHEAD and e_fs = 255) or (G_LAHEAD and fs255(1) = '1') then
        cvc := c5;
      end if;
      if f_v(FL) = '1' then
        for ch in 0 to 2 loop
          -- the back colors are the front colors without two sides (or without light)
          if f_j(FL) = ch then
            front(23 - 8*ch downto 16 - 8*ch) <= std_logic_vector(cvc);
          end if;
          if f_j(FL) = 3 + ch or (f_j(FL) = ch and e_n = 3) then
            back(23 - 8*ch downto 16 - 8*ch) <= std_logic_vector(cvc);
          end if;
        end loop;
      end if;

      if drain /= 0 then
        drain <= drain - 1;
      end if;
      if rst_i = '1' then
        drain <= G_LAT+1;
        done  <= '0';
        fq_wp <= (others => '0');
        fq_rp <= (others => '0');
        fq_n  <= 0;
        m_v   <= '0';
        cm_v  <= '0';
        l1_v  <= '0';
        pend <= '0';
        sx   <= "11";
        full_n    <= 0;
        full_have <= '0';
        st <= S_IDLE;
        if G_LTAIL then
          t_busy <= '0';
          f_v    <= (others => '0');
        end if;
        hph   <= '0';                      -- G_LFAST: no n H, q or pow result is open
        hv    <= '0';
        q1_v  <= '0';
        q2_v  <= '0';
        spend <= (others => '0');
        if G_LAHEAD then                   -- a dk on its way must not set adok after the reset
          da_v <= '0';
          db_v <= '0';
          dm_v <= '0';
        end if;
        if G_LAHEAD then
          acc  <= (others => (others => '0'));
          sn_l <= (others => '0');
          sn_s <= (others => '0');
          sh_v <= '0';
          sh_busy <= '0';
          e1_v <= '0';
          f_c  <= 0;
          ix   <= (others => '0');
          fx   <= (others => '0');
          ev_n <= 0;
        end if;
        a_v   <= '0';
        ax    <= 1;
        bx    <= 1;
        abusy <= "00";
        adok  <= "00";
      end if;
    end if;
  end process proc;

  -- the first channel also waits for the end of the vertex before (its fog factor is then out of the FIFO)
  f_ok    <= not (G_FOG and fog_r = '1' and fq_n = 0) and not (G_LTAIL and f_c = 0 and t_busy = '1');
  f_end   <= f_v(FL) = '1' and f_j(FL) + 1 = e_n;
  tail_g : if G_LAHEAD generate
    e_en  <= ev_en(to_integer(f_x(1)));
    e_cv  <= ev_cv2(to_integer(f_x(1)));
    e_fog <= ev_fog(to_integer(f_x(FL-3))) when G_FOG else '0';
    e_fs  <= unsigned(ev_fs(to_integer(f_x(FL-2))));
    e_n   <= 6 when ev_two(to_integer(f_x(FL))) = '1' else 3;
  elsif G_LTAIL generate
    e_en  <= t_en;
    e_cv  <= t_cv;
    e_fog <= t_fog;
    e_fs  <= t_fs;
    e_n   <= t_n;
  else generate
    e_en  <= en_r;
    e_cv  <= cv_r;
    e_fog <= fog_r;
    e_fs  <= fs;
    e_n   <= f_n;
  end generate tail_g;
  busy_o  <= '0' when st = S_IDLE and t_busy = '0' and (not G_LAHEAD or ev_n = 0) and (not G_LQUEUE or vq_n = 0) else '1';
  done_o  <= done;
  front_o <= front;
  back_o  <= back;

end architecture rtl;
