-------------------------------------------------------------------------------
-- Title      : Positional and spot lights of one vertex (G_LIGHT_FULL)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_light_full.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-02
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The part of sgpu_xf_light_at (sw/libsgpu/sgpu_xf.c) for the lights of
--   full_mask, bit-exact. Start with the position p and the normal n; after
--   done_o the values of light rk_i are valid until the next start:
--     y   the diffuse factor |n . u| att spot (side: dpos_o, dneg_o)
--     a   the ambient factor att spot
--     s   the specular factor (pow of n . h, times att spot); 0 without it
--   All lights go through the same units, one clock for each light and step,
--   tagged with the light number; only the division is serial:
--     G: P - p and u, len (norm_fast), n . u with h = u + 4 E (norm_fast),
--        u . S, n . h, pow of the spot and of the specular term,
--        f = att spot, y = x f, s = pow f
--     A (parallel): len^2, k1 len, k2 len^2, the sum, 25 steps of a division
--        (G_LPIPE: 13 steps of two bits)
--   With G_LPIPE, the results y, a, s and the sides have two contexts: the
--   next start may come after done_o while the results are read.
--   pow is the unit of the directional specular term; this unit uses it only
--   between start_i and done_o.
--   G_LFAST (needs G_LPIPE): the steps go over the lights of full_mask only
--   (not over all nl lights); the division of a light starts when its den is
--   known, in one of three division units; f, y and s of a light follow as
--   soon as its att is known (tail T, a process of its own with the context
--   of its vertex: G is free for the next start after the pow results, the
--   next vertex waits in G_NW until T and A are idle, so it never changes
--   the values of T); the pow unit is shared without a lock: pow_hold_i stops
--   the requests for one clock (the light unit sends a request in the next
--   clock), pow_own_i marks the results of this unit (the pow unit has a
--   tag).
--   G_LQUEUE (needs G_LFAST): the steps of consecutive vertices overlap. Each
--   step of G starts for a light when its input is written (h_rdy, qs_rdy,
--   qp_rdy), not after the last light.
--   T starts after the pow results (t_pend), while G works on the next
--   vertex. The pow requests are a process of their own (P): G takes the next
--   vertex after the last n . h, and the q values have two contexts (p_open
--   vertices are between the start of G and the end of P, at most 2). The
--   context runs with the tag of the lanes. The starts of the divisions are a process of their own (D), thus
--   A is free after the product k2 len^2. Two vertices can
--   be between the end of G_NW and the end of T (tail_c), thus the values
--   for T (x, spot, pow, att) have two contexts; the results have four.
--   The normalization N of P - p of the next vertex runs while G works on
--   the vertex before (from its second round of G_H on): a start is possible
--   as soon as G has taken the vertex before (n_have). p_i and n_i stay up to
--   the next start, thus N reads p_i without a copy, and n_r takes n_i when G
--   starts.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.sgpu_xf_pkg.all;
use work.sgpu_xf_recip_pkg.all;

entity sgpu_xf_light_full is
  generic (
    G_LPIPE : boolean := false;  -- two contexts of the results (rctx_i) and a radix-4 division
    G_LFAST : boolean := false;  -- only the lights of full_mask, two division units, pow without a lock
    G_LQUEUE : boolean := false;  -- overlap of consecutive vertices in all steps (needs G_LFAST)
    G_LAT  : positive := 3;     -- latency of the 18 x 18 and 26 x 17 multipliers
    G_WLAT : positive := 6      -- latency of the 34 x 52 multiplier
    );
  port (
    clk_i   : in  std_logic;
    rst_i   : in  std_logic;
    obj_i   : in  xf_obj_t;
    nl_i    : in  natural range 0 to 8;
    start_i : in  std_logic;
    p_i     : in  std_logic_vector(95 downto 0);
    n_i     : in  std_logic_vector(47 downto 0);
    -- EXT2 block, 64-bit beats: light k, word pair w (words 2 w and 2 w + 1)
    ext2_we_i : in std_logic;
    ext2_k_i  : in unsigned(2 downto 0);
    ext2_w_i  : in unsigned(2 downto 0);
    ext2_d_i  : in std_logic_vector(63 downto 0);
    -- pow unit
    pow_v_o    : out std_logic;
    pow_q_o    : out unsigned(16 downto 0);
    pow_e_o    : out unsigned(23 downto 0);
    pow_done_i : in  std_logic;
    pow_val_i  : in  unsigned(14 downto 0);
    done_o  : out std_logic;
    -- result of light rk_i
    rk_i    : in  natural range 0 to 7;
    rctx_i  : in  unsigned(1 downto 0) := "00";     -- G_LPIPE: the context, 0 for the first start, then 1, .. (bit 0
                                                    -- only without G_LQUEUE)
    busy_o  : out std_logic := '0';                 -- from the clock after start_i to done_o (with it)
    pow_act_o : out std_logic := '0';               -- the pow unit is in use
    pow_busy_i : in std_logic := '0';               -- G_LPIPE: the pow unit is in use outside
    pow_hold_i : in std_logic := '0';               -- G_LFAST: no pow request in the next clock
    pow_own_i  : in std_logic := '1';               -- G_LFAST: pow_done_i is the result of a request of this unit
    y_o     : out unsigned(15 downto 0);
    a_o     : out unsigned(14 downto 0);
    s_o     : out unsigned(14 downto 0);
    amb_o   : out xf_u16_arr(0 to 2);
    dpos_o  : out std_logic_vector(0 to 7);
    dneg_o  : out std_logic_vector(0 to 7)
    );
end entity sgpu_xf_light_full;

architecture rtl of sgpu_xf_light_full is

  function f_sl(b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function f_sl;

  subtype k_t is unsigned(2 downto 0);
  type word_arr is array (0 to 11) of std_logic_vector(31 downto 0);
  type ra_arr is array (0 to 11) of k_t;
  type s18_arr is array (0 to 2) of signed(17 downto 0);
  type s36_arr is array (0 to 2) of signed(35 downto 0);

  signal bank_we : std_logic_vector(0 to 11);
  signal bank_q  : word_arr;
  signal bank_ra : ra_arr;
  type bq_arr is array (0 to 2) of std_logic_vector(31 downto 0);
  signal bq_r    : bq_arr := (others => (others => '0'));   -- banks 0 .. 2 of the clock before (see bank_ra)
  signal cut_q   : std_logic_vector(15 downto 0);

  constant C_CW : natural := boolean'pos(G_LPIPE) + boolean'pos(G_LQUEUE);   -- bits of the result contexts
  constant C_PW : natural := 2 * boolean'pos(G_LQUEUE);                          -- bits of the contexts of the values for T
  signal ctx  : unsigned(1 downto 0) := "11";           -- context of the last start (bits C_CW-1 .. 0)
  signal gp, tp, pp : unsigned(C_PW-1 downto 0);        -- value context of G, T and of the pow results
  signal wctx, rctx : unsigned(C_CW-1 downto 0);
  type side_arr is array (0 to 2**C_CW-1) of std_logic_vector(0 to 7);
  signal dposc, dnegc : side_arr := (others => (others => '0'));
  signal ci   : natural range 0 to 2**C_CW-1;
  signal gi, ti : natural range 0 to 2**C_PW-1;              -- gp, tp
  signal dpos, dneg : std_logic_vector(0 to 7);
  -- geometry
  type g_t is (G_IDLE, G_N, G_NW, G_H, G_HW, G_D, G_DW, G_P, G_PW, G_AW, G_F, G_FW, G_Y, G_YW);
  signal g   : g_t := G_IDLE;
  signal gk  : k_t := (others => '0');      -- light of the issue slot
  -- gk addresses the light RAMs (fanout 249 in an earlier build, 1.7 ns of route to the read address of u_ram)
  attribute max_fanout : integer;
  attribute max_fanout of gk : signal is 32;
  signal ph  : std_logic := '0';            -- second round over the lights
  signal nlm : k_t := (others => '0');      -- last light
  signal p_r : xf_s32_arr(0 to 2) := (others => (others => '0'));
  signal n_r : xf_s16_arr(0 to 2) := (others => (others => '0'));
  signal done : std_logic := '0';

  -- norm: tag kind (1 = h), last, k
  type ntag_arr is array (0 to 10) of std_logic_vector(4 downto 0);
  signal nv    : std_logic := '0';
  signal nvec  : std_logic_vector(140 downto 0) := (others => '0');
  signal ntag  : std_logic_vector(4 downto 0) := (others => '0');
  signal ntags : ntag_arr := (others => (others => '0'));
  signal no_v  : std_logic;
  signal no_u  : std_logic_vector(53 downto 0);
  signal no_l  : unsigned(46 downto 0);
  signal no_t  : std_logic_vector(4 downto 0);
  signal u_we, h_we : std_logic;
  signal nk    : k_t;
  signal u_q, h_q : std_logic_vector(53 downto 0);
  signal l_q   : std_logic_vector(32 downto 0);
  signal lk : k_t;
  signal n_last, h_done : std_logic := '0';

  -- lanes: tag kind (00 n.u, 01 u.S, 10 n.h), last, k
  signal lv    : std_logic := '0';
  signal ltag  : std_logic_vector(7 downto 0) := (others => '0');   -- 7:6 context
  signal la, lb : s18_arr := (others => (others => '0'));
  signal rv    : std_logic_vector(0 to 2);
  type rtag_arr is array (0 to 2) of std_logic_vector(7 downto 0);
  signal rtag  : rtag_arr;
  signal rp    : s36_arr;
  signal s1_v, s2_v : std_logic := '0';
  signal s1_t, s2_t : std_logic_vector(7 downto 0) := (others => '0');
  signal s1_c  : natural range 0 to 2**C_CW-1;           -- the contexts of s1_t, s2_t and of px
  signal s2_c  : natural range 0 to 2**C_PW-1;
  signal pc    : unsigned(1 downto 0) := "00";
  constant C_QW : natural := boolean'pos(G_LQUEUE);      -- bits of the context of the q values
  -- G_LQUEUE: P, the pow requests: light, round (specular), vertex, vertices from the start of G to the end of P
  signal p_k   : k_t := (others => '0');
  signal p_nx  : k_t;
  signal p_ph  : std_logic := '0';
  signal p_x   : unsigned(1 downto 0) := "00";
  signal p_open : natural range 0 to 2 := 0;
  signal q_ra  : k_t;
  signal s1    : signed(37 downto 0) := (others => '0');
  signal s2    : signed(37 downto 0) := (others => '0');
  type pside_arr is array (0 to 2**C_PW-1) of std_logic_vector(0 to 7);
  signal spot0 : pside_arr := (others => (others => '0'));
  signal us_done, nh_done : std_logic := '0';
  signal x_we, qs_we, qp_we : std_logic := '0';
  signal pk    : k_t := (others => '0');
  signal px    : unsigned(16 downto 0) := (others => '0');
  signal x_q   : std_logic_vector(15 downto 0);
  signal qs_q, qp_q : std_logic_vector(16 downto 0);

  -- pow
  signal pow_v : std_logic := '0';
  signal pow_q : unsigned(16 downto 0) := (others => '0');
  signal pow_e : unsigned(23 downto 0) := (others => '0');
  signal pw_k  : k_t := (others => '0');
  signal pw_ph, pw_end : std_logic := '0';
  signal pow_act : std_logic := '0';
  constant pow_q_en : std_logic := f_sl(G_LQUEUE);   -- G_LQUEUE: each result of this unit counts (no lock)
  signal sp_we, sv_we : std_logic;
  signal sp_q, sv_q : std_logic_vector(14 downto 0);
  signal sp_d, sv_d : std_logic_vector(14 downto 0);
  signal w_side, w_out : std_logic_vector(0 to 7);

  -- factor multiplier: tag kind (00 f, 01 y, 10 s), last, k
  signal fv    : std_logic := '0';
  signal ftag  : std_logic_vector(5 downto 0) := (others => '0');
  signal fa    : signed(25 downto 0) := (others => '0');
  signal fb    : signed(16 downto 0) := (others => '0');
  signal fr_v  : std_logic;
  signal fr_t  : std_logic_vector(5 downto 0);
  signal fr_p  : signed(42 downto 0);
  signal f1_v  : std_logic := '0';
  signal f1_t  : std_logic_vector(5 downto 0) := (others => '0');
  signal f1    : unsigned(42 downto 0) := (others => '0');
  signal f_q   : std_logic_vector(24 downto 0);
  signal f_we, y_we, s_we : std_logic;
  signal fk    : k_t;
  signal f_val : std_logic_vector(24 downto 0);
  signal a_val, s_val : std_logic_vector(14 downto 0);
  signal y_val : std_logic_vector(15 downto 0);
  signal f_last, y_last : std_logic := '0';
  signal y_q   : std_logic_vector(15 downto 0);
  signal a_q, s_q : std_logic_vector(14 downto 0);
  signal rk    : k_t;

  -- attenuation
  type a_t is (A_IDLE, A_SQ, A_K1, A_SQW, A_K2, A_K2W, A_SEL, A_D1, A_D2, A_D3, A_DIV, A_WR, A_WE);
  signal a   : a_t := A_IDLE;
  signal ak  : k_t := (others => '0');
  signal att_go, att_done : std_logic := '0';
  signal wv    : std_logic := '0';
  signal wtag  : std_logic_vector(7 downto 0) := (others => '0');   -- context (G_LQUEUE), kind (00 sq, 01 k1, 10 k2), last, k
  signal wa    : signed(33 downto 0) := (others => '0');
  signal wb    : signed(51 downto 0) := (others => '0');
  signal wr_v  : std_logic;
  signal wr_t  : std_logic_vector(7 downto 0);
  signal wr_p  : signed(85 downto 0);
  signal w1_v, w2_v : std_logic := '0';
  signal w1_t, w2_t : std_logic_vector(7 downto 0) := (others => '0');
  signal wp    : unsigned(C_PW-1 downto 0);                           -- the context of w2_t
  signal wi    : natural range 0 to 2**C_PW-1;
  signal dk    : k_t;                                                 -- the light of the dispatch of den
  signal w1    : unsigned(85 downto 0) := (others => '0');
  signal w2    : unsigned(50 downto 0) := (others => '0');
  signal sq_last, k2_last : std_logic := '0';
  signal sq_we, r1_we, r2_we : std_logic;
  signal sq_q  : std_logic_vector(50 downto 0);
  signal r1_q, r2_q : std_logic_vector(42 downto 0);
  signal den1, den : unsigned(44 downto 0) := (others => '0');
  signal rem_r : unsigned(44 downto 0) := (others => '0');
  signal bits4 : unsigned(25 downto 0) := (others => '0');
  signal bits, quo : unsigned(24 downto 0) := (others => '0');
  signal den3  : unsigned(46 downto 0) := (others => '0');   -- 3 den (G_LPIPE)
  signal dcnt  : natural range 0 to 24 := 0;
  signal att_we : std_logic := '0';
  signal att_d : std_logic_vector(24 downto 0) := (others => '0');
  signal att_q : std_logic_vector(24 downto 0);

  -- G_LFAST: the lights of full_mask (fm), the next light after gk, ak, pw_k, the first light
  signal fm    : std_logic_vector(0 to 7);
  signal k_first, gk_nx, ak_nx, pw_nx : k_t;
  signal pow_done : std_logic;
  -- G_LFAST: C_NE division units (e): the dispatch of a light (den) and the results in one RAM for each unit
  constant C_NE : positive := 3;
  type ke_arr is array (0 to C_NE-1) of k_t;
  type atte_arr is array (0 to C_NE-1) of std_logic_vector(24 downto 0);
  type esel_arr is array (0 to 7) of natural range 0 to C_NE-1;
  type pesel_arr is array (0 to 2**C_PW-1) of esel_arr;
  signal e_go, e_free, e_we : std_logic_vector(0 to C_NE-1) := (others => '0');
  signal e_quiet : std_logic_vector(0 to C_NE-1) := (others => '1');
  signal e_den : unsigned(44 downto 0) := (others => '0');
  signal e_bl  : unsigned(5 downto 0) := (others => '0');            -- bit length of e_den
  signal e_sat : std_logic := '0';                                   -- e_den <= 65536
  signal e_dn  : unsigned(44 downto 0);
  signal e_wn  : unsigned(43 downto 0);
  signal e_m   : unsigned(3 downto 0);
  function f_bitlen(v : unsigned) return unsigned is
    variable n : natural := 0;
  begin
    for i in 0 to v'length - 1 loop
      if v(i) = '1' then n := i + 1; end if;
    end loop;
    return to_unsigned(n, 6);
  end function f_bitlen;
  signal e_k   : k_t := (others => '0');
  signal e_wk  : ke_arr := (others => (others => '0'));
  signal e_d   : atte_arr := (others => (others => '0'));
  signal e_q   : atte_arr;
  signal esel  : pesel_arr := (others => (others => 0));   -- the division unit of light k
  signal tk_e  : natural range 0 to C_NE-1 := 0;                     -- the division unit of light tk (a request of f)
  signal e_q_g : std_logic_vector(24 downto 0);
  -- G_LFAST: den of light k is known (k2_rdy), att of light k is written (att_rdy), f of light k is written (f_rdy)
  signal f_rdy : std_logic_vector(0 to 7) := (others => '0');
  signal k2_rdy, att_rdy : pside_arr := (others => (others => '0'));
  signal n_seen : std_logic := '0';         -- the norm results of G_N are complete (G_NW)
  -- G_LFAST: the tail T: f, y, s of each light; tk the light of the issue (read address of its values), t_kind
  -- the issue (0 none, 1 f, 2 y, 3 s), t_fk and t_yk the next light of f and of y, s
  signal t_run  : std_logic := '0';
  signal tctx   : unsigned(1 downto 0) := "11";
  -- G_LQUEUE: h, q of the spot, q of n . h, len^2 of light k are written; the first norm result of a vertex; the
  -- vertices between G_NW and the end of T; a vertex waits for T; contexts of A and of the pow results
  signal h_rdy, sq_rdy : std_logic_vector(0 to 7) := (others => '0');
  type qrdy_arr is array (0 to 1) of std_logic_vector(0 to 7);
  signal qs_rdy, qp_rdy : qrdy_arr := (others => (others => '0'));
  signal n_first : std_logic := '0';
  -- N: a vertex waits for G, its normals are issued (n_run), their light (n_k)
  signal n_have, n_run, n_iss : std_logic := '0';
  signal n_k, n_knx : k_t := (others => '0');
  signal tail_c  : natural range 0 to 3 := 0;
  signal t_pend  : natural range 0 to 3 := 0;
  signal actx, pctx : unsigned(1 downto 0) := "00";
  -- G_LQUEUE: D, the dispatch of den: one light each 4 clocks or more, its light and context
  type d_t is (D_IDLE, D_SEL, D_1, D_2, D_3);
  signal d      : d_t := D_IDLE;
  signal d_pend : natural range 0 to 3 := 0;
  signal d_k    : k_t := (others => '0');
  signal dctx   : unsigned(1 downto 0) := "11";
  signal dp     : unsigned(C_PW-1 downto 0);
  signal di     : natural range 0 to 2**C_PW-1;
  type kp_arr is array (0 to C_NE-1) of unsigned(C_PW-1 downto 0);
  signal e_p    : unsigned(C_PW-1 downto 0) := (others => '0');
  signal e_wp   : kp_arr := (others => (others => '0'));
  signal tk, t_fk, t_yk, tra : k_t := (others => '0');
  signal t_kind : natural range 0 to 3 := 0;
  signal t_last, t_ysub, t_fdone, t_ydone : std_logic := '0';

  -- the lowest light of m above k (k + 1 without one)
  function f_after(m : std_logic_vector(0 to 7); k : k_t) return k_t is
  begin
    for j in 0 to 7 loop
      if j > to_integer(k) and m(j) = '1' then
        return to_unsigned(j, 3);
      end if;
    end loop;
    return k + 1;
  end function f_after;

  function f_low(m : std_logic_vector(0 to 7)) return k_t is
  begin
    for j in 0 to 7 loop
      if m(j) = '1' then
        return to_unsigned(j, 3);
      end if;
    end loop;
    return (others => '0');
  end function f_low;

  function f_high(m : std_logic_vector(0 to 7)) return k_t is
  begin
    for j in 7 downto 0 loop
      if m(j) = '1' then
        return to_unsigned(j, 3);
      end if;
    end loop;
    return (others => '0');
  end function f_high;

begin

  assert not G_LFAST or G_LPIPE report "sgpu_xf_light_full: G_LFAST needs G_LPIPE" severity failure;
  assert not G_LQUEUE or G_LFAST report "sgpu_xf_light_full: G_LQUEUE needs G_LFAST" severity failure;

  fast_g : if G_LFAST generate
    fm_g : for j in 0 to 7 generate
      fm(j) <= obj_i.full_mask(j) when j < nl_i else '0';
    end generate fm_g;
    k_first  <= f_low(fm);
    gk_nx    <= f_after(fm, gk);
    ak_nx    <= f_after(fm, ak);
    pw_nx    <= f_after(fm, pw_k);
    p_nx     <= f_after(fm, p_k);
    pow_done <= pow_done_i and pow_own_i;
  else generate
    fm       <= (others => '1');
    k_first  <= (others => '0');
    gk_nx    <= gk + 1;
    ak_nx    <= ak + 1;
    pw_nx    <= pw_k + 1;
    p_nx     <= p_k + 1;
    pow_done <= pow_done_i;
  end generate fast_g;

  done_o <= done;
  busy_o <= n_have when G_LQUEUE else '0' when g = G_IDLE and (G_LFAST or done = '0') else '1';
  -- the normalization unit is free of h (the first round of G_H)
  n_iss  <= '1' when G_LQUEUE and n_run = '1' and not (g = G_H and ph = '0') else '0';
  n_knx  <= f_after(fm, n_k);
  tra    <= tk when G_LFAST else gk;
  pow_act_o <= pow_act;
  ctx_g : if G_LPIPE generate
    ci      <= to_integer(ctx(C_CW-1 downto 0));
    wctx    <= tctx(C_CW-1 downto 0) when G_LFAST else ctx(C_CW-1 downto 0);
    rctx    <= rctx_i(C_CW-1 downto 0);
    dpos_o  <= dposc(to_integer(rctx));
    dneg_o  <= dnegc(to_integer(rctx));
  else generate
    ci     <= 0;
    dpos_o <= dposc(0);
    dneg_o <= dnegc(0);
  end generate ctx_g;
  pctx_g : if G_LQUEUE generate
    gp <= ctx(C_PW-1 downto 0);
    tp <= tctx(C_PW-1 downto 0);
    dp <= dctx(C_PW-1 downto 0);
    wp <= unsigned(w2_t(5 + C_PW downto 6));
    pp <= pctx(C_PW-1 downto 0);
    gi <= to_integer(gp);
    ti <= to_integer(tp);
    di <= to_integer(dp);
    wi <= to_integer(wp);
    dk <= d_k;
    s1_c <= to_integer(unsigned(s1_t(7 downto 6)));
    s2_c <= to_integer(unsigned(s2_t(7 downto 6)));
    q_ra <= p_k;
  else generate
    gi <= 0;
    ti <= 0;
    di <= 0;
    wi <= 0;
    dk <= ak;
    s1_c <= ci;
    s2_c <= 0;
    q_ra <= gk;
  end generate pctx_g;
  dpos <= dposc(ci);
  dneg <= dnegc(ci);

  ---------------------------------------------------------------------------
  -- memory of the EXT2 words
  ---------------------------------------------------------------------------
  bank_g : for i in 0 to 11 generate
    used_g : if i /= 9 generate
      bank_we(i) <= ext2_we_i when to_integer(ext2_w_i) = i/2 else '0';
      ram : entity work.sgpu_xf_kram
        generic map (G_W => 32)
        port map (clk_i => clk_i, we_i => bank_we(i), wa_i => ext2_k_i,
                  d_i => ext2_d_i(32*(i mod 2)+31 downto 32*(i mod 2)), ra_i => bank_ra(i), q_o => bank_q(i));
    end generate used_g;
    free_g : if i = 9 generate
      bank_we(i) <= '0';
      bank_q(i)  <= (others => '0');
    end generate free_g;
  end generate bank_g;

  rk <= to_unsigned(rk_i, 3);
  bq_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      for i in 0 to 2 loop
        bq_r(i) <= bank_q(i);
      end loop;
    end if;
  end process bq_p;
  -- banks 0 .. 2 (the light position, read in G_N only): the address of the next clock (k_first before G_N, gk_nx in
  -- G_N), the word into bq_r. The EXT2 writes are done before a start (xf_seq loads the descriptor after the F-pass
  -- of the last object), thus the word of the start clock is the word of G_N.
  ra_pf_g : for i in 0 to 2 generate
    q_g : if G_LQUEUE generate
      bank_ra(i) <= n_knx when n_iss = '1' else n_k;
    else generate
      bank_ra(i) <= k_first when g = G_IDLE else gk_nx;
    end generate q_g;
  end generate ra_pf_g;
  bank_ra(3) <= dk;
  bank_ra(4) <= ak;
  bank_ra(5) <= ak;
  bank_ra(6) <= gk;
  bank_ra(7) <= gk;
  bank_ra(8) <= q_ra;
  bank_ra(9) <= gk;
  bank_ra(10) <= rk;
  bank_ra(11) <= rk;

  -- the cosine of the cut off angle (word 7, high half), for the clamp stage
  cut_ram : entity work.sgpu_xf_kram generic map (G_W => 16)
    port map (clk_i => clk_i, we_i => bank_we(7), wa_i => ext2_k_i, d_i => ext2_d_i(63 downto 48),
              ra_i => unsigned(s2_t(2 downto 0)), q_o => cut_q);

  amb_o(0) <= unsigned(bank_q(10)(15 downto 0));
  amb_o(1) <= unsigned(bank_q(10)(31 downto 16));
  amb_o(2) <= unsigned(bank_q(11)(15 downto 0));

  ---------------------------------------------------------------------------
  -- normalization
  ---------------------------------------------------------------------------
  norm : entity work.sgpu_xf_norm_fast
    port map (clk_i => clk_i, rst_i => rst_i, valid_i => nv, vector_i => nvec, valid_o => no_v, unit_o => no_u,
              length_o => no_l);
  no_t <= ntags(10);
  nk   <= unsigned(no_t(2 downto 0));
  u_we <= no_v and not no_t(4);
  h_we <= no_v and no_t(4);
  u_ram : entity work.sgpu_xf_kram generic map (G_W => 54)
    port map (clk_i => clk_i, we_i => u_we, wa_i => nk, d_i => no_u, ra_i => lk, q_o => u_q);
  l_ram : entity work.sgpu_xf_kram generic map (G_W => 33)
    port map (clk_i => clk_i, we_i => u_we, wa_i => nk, d_i => std_logic_vector(no_l(32 downto 0)), ra_i => ak, q_o => l_q);
  h_ram : entity work.sgpu_xf_kram generic map (G_W => 54)
    port map (clk_i => clk_i, we_i => h_we, wa_i => nk, d_i => no_u, ra_i => lk, q_o => h_q);
  lk <= gk;

  ---------------------------------------------------------------------------
  -- lanes
  ---------------------------------------------------------------------------
  lane_g : for l in 0 to 2 generate
    mul : entity work.sgpu_xf_mul
      generic map (G_A => 18, G_B => 18, G_TAG => 8, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => lv, tag_i => ltag, a_i => la(l), b_i => lb(l),
                v_o => rv(l), tag_o => rtag(l), p_o => rp(l));
  end generate lane_g;

  x_ram : entity work.sgpu_xf_kram generic map (G_W => 16, G_AW => 3 + C_PW)
    port map (clk_i => clk_i, we_i => x_we, wa_i => unsigned'(pc(C_PW-1 downto 0) & pk), d_i => std_logic_vector(px(15 downto 0)),
              ra_i => unsigned'(tp & tra), q_o => x_q);
  qs_ram : entity work.sgpu_xf_kram generic map (G_W => 17, G_AW => 3 + C_QW)
    port map (clk_i => clk_i, we_i => qs_we, wa_i => unsigned'(pc(C_QW-1 downto 0) & pk), d_i => std_logic_vector(px),
              ra_i => unsigned'(p_x(C_QW-1 downto 0) & q_ra), q_o => qs_q);
  qp_ram : entity work.sgpu_xf_kram generic map (G_W => 17, G_AW => 3 + C_QW)
    port map (clk_i => clk_i, we_i => qp_we, wa_i => unsigned'(pc(C_QW-1 downto 0) & pk), d_i => std_logic_vector(px),
              ra_i => unsigned'(p_x(C_QW-1 downto 0) & q_ra), q_o => qp_q);

  ---------------------------------------------------------------------------
  -- pow results (in the order of the requests: spot of all lights, then specular of all lights)
  ---------------------------------------------------------------------------
  pow_v_o <= pow_v;
  pow_q_o <= pow_q;
  pow_e_o <= pow_e;
  sp_we <= (pow_act or pow_q_en) and pow_done and not pw_ph;
  sv_we <= (pow_act or pow_q_en) and pow_done and pw_ph;
  -- the values that do not come from pow are set at the write (timing: the read is before the factor multiplier):
  -- spot 1 without a spot, 0 outside of the cone; specular 0 without the term or with n . u = 0
  pw_z_g : if G_LQUEUE generate
    w_side <= dposc(to_integer(pctx)) or dnegc(to_integer(pctx));
    w_out  <= spot0(to_integer(pctx));
  else generate
    w_side <= dpos or dneg;
    w_out  <= spot0(0);
  end generate pw_z_g;
  sp_d <= std_logic_vector(to_unsigned(16384, 15)) when obj_i.spot_mask(to_integer(pw_k)) = '0' else
          (others => '0') when w_out(to_integer(pw_k)) = '1' else std_logic_vector(pow_val_i);
  sv_d <= std_logic_vector(pow_val_i) when obj_i.spec_mask(to_integer(pw_k)) = '1' and w_side(to_integer(pw_k)) = '1'
          else (others => '0');
  sp_ram : entity work.sgpu_xf_kram generic map (G_W => 15, G_AW => 3 + C_PW)
    port map (clk_i => clk_i, we_i => sp_we, wa_i => unsigned'(pp & pw_k), d_i => sp_d,
              ra_i => unsigned'(tp & tra), q_o => sp_q);
  sv_ram : entity work.sgpu_xf_kram generic map (G_W => 15, G_AW => 3 + C_PW)
    port map (clk_i => clk_i, we_i => sv_we, wa_i => unsigned'(pp & pw_k), d_i => sv_d,
              ra_i => unsigned'(tp & tra), q_o => sv_q);

  ---------------------------------------------------------------------------
  -- factors
  ---------------------------------------------------------------------------
  fmul : entity work.sgpu_xf_mul
    generic map (G_A => 26, G_B => 17, G_TAG => 6, G_LAT => G_LAT)
    port map (clk_i => clk_i, v_i => fv, tag_i => ftag, a_i => fa, b_i => fb, v_o => fr_v, tag_o => fr_t, p_o => fr_p);

  f_we  <= f1_v when f1_t(5 downto 4) = "00" else '0';
  y_we  <= f1_v when f1_t(5 downto 4) = "01" else '0';
  s_we  <= f1_v when f1_t(5 downto 4) = "10" else '0';
  fk    <= unsigned(f1_t(2 downto 0));
  f_val <= std_logic_vector(f1(38 downto 14));
  a_val <= std_logic_vector(resize(shift_right(resize(f1(38 downto 14), 26) + 512, 10), 15));
  y_val <= std_logic_vector(f1(39 downto 24));
  s_val <= std_logic_vector(f1(38 downto 24));
  f_ram : entity work.sgpu_xf_kram generic map (G_W => 25)
    port map (clk_i => clk_i, we_i => f_we, wa_i => fk, d_i => f_val, ra_i => tra, q_o => f_q);
  a_ram : entity work.sgpu_xf_kram generic map (G_W => 15, G_AW => 3 + C_CW)
    port map (clk_i => clk_i, we_i => f_we, wa_i => unsigned'(wctx & fk), d_i => a_val, ra_i => unsigned'(rctx & rk), q_o => a_q);
  y_ram : entity work.sgpu_xf_kram generic map (G_W => 16, G_AW => 3 + C_CW)
    port map (clk_i => clk_i, we_i => y_we, wa_i => unsigned'(wctx & fk), d_i => y_val, ra_i => unsigned'(rctx & rk), q_o => y_q);
  s_ram : entity work.sgpu_xf_kram generic map (G_W => 15, G_AW => 3 + C_CW)
    port map (clk_i => clk_i, we_i => s_we, wa_i => unsigned'(wctx & fk), d_i => s_val, ra_i => unsigned'(rctx & rk), q_o => s_q);
  y_o <= unsigned(y_q);
  a_o <= unsigned(a_q);
  s_o <= unsigned(s_q);

  ---------------------------------------------------------------------------
  -- attenuation
  ---------------------------------------------------------------------------
  wmul : entity work.sgpu_xf_mul
    generic map (G_A => 34, G_B => 52, G_TAG => 8, G_LAT => G_WLAT)
    port map (clk_i => clk_i, v_i => wv, tag_i => wtag, a_i => wa, b_i => wb, v_o => wr_v, tag_o => wr_t, p_o => wr_p);
  sq_we <= w2_v when w2_t(5 downto 4) = "00" else '0';
  r1_we <= w2_v when w2_t(5 downto 4) = "01" else '0';
  r2_we <= w2_v when w2_t(5 downto 4) = "10" else '0';
  sq_ram : entity work.sgpu_xf_kram generic map (G_W => 51)
    port map (clk_i => clk_i, we_i => sq_we, wa_i => unsigned(w2_t(2 downto 0)), d_i => std_logic_vector(w2),
              ra_i => ak, q_o => sq_q);
  r1_ram : entity work.sgpu_xf_kram generic map (G_W => 43, G_AW => 3 + C_PW)
    port map (clk_i => clk_i, we_i => r1_we, wa_i => unsigned'(wp & unsigned(w2_t(2 downto 0))),
              d_i => std_logic_vector(w2(42 downto 0)), ra_i => unsigned'(dp & dk), q_o => r1_q);
  r2_ram : entity work.sgpu_xf_kram generic map (G_W => 43, G_AW => 3 + C_PW)
    port map (clk_i => clk_i, we_i => r2_we, wa_i => unsigned'(wp & unsigned(w2_t(2 downto 0))),
              d_i => std_logic_vector(w2(42 downto 0)), ra_i => unsigned'(dp & dk), q_o => r2_q);
  att_ram : entity work.sgpu_xf_kram generic map (G_W => 25)
    port map (clk_i => clk_i, we_i => att_we, wa_i => ak, d_i => att_d, ra_i => gk, q_o => att_q);

  ---------------------------------------------------------------------------
  -- G_LFAST: C_NE division units: att = (2^40 + den / 2) / den (sgpu_xf_recip, 1 .. 13 steps); a
  -- unit takes the next light in the clock of its write (E_WR)
  ---------------------------------------------------------------------------
  div_fast_g : if G_LFAST generate
    e_q_g <= e_q(tk_e);
    -- den of the dispatch for all units: normalized, and the numerator for the least number of steps
    recip_in(e_den, e_bl, e_sat, e_dn, e_wn, e_m);

    unit_g : for e in 0 to C_NE-1 generate
      ram : entity work.sgpu_xf_kram generic map (G_W => 25, G_AW => 3 + C_PW)
        port map (clk_i => clk_i, we_i => e_we(e), wa_i => unsigned'(e_wp(e) & e_wk(e)), d_i => e_d(e),
                  ra_i => unsigned'(tp & tk), q_o => e_q(e));
      div : entity work.sgpu_xf_recip
        port map (clk_i => clk_i, rst_i => rst_i, go_i => e_go(e), d_i => e_dn, w_i => e_wn, m_i => e_m, sat_i => e_sat,
                  free_o => e_free(e), quiet_o => e_quiet(e), we_o => e_we(e), q_o => e_d(e));
      ep : process(clk_i)
      begin
        if rising_edge(clk_i) then
          if e_go(e) = '1' then
            e_wk(e) <= e_k;
            e_wp(e) <= e_p;
          end if;
        end if;
      end process ep;
    end generate unit_g;
  else generate
    e_q_g <= (others => '0');
  end generate div_fast_g;

  ---------------------------------------------------------------------------
  proc : process(clk_i)
    variable last : std_logic;
    variable kk   : natural range 0 to 7;
    variable ca   : signed(37 downto 0);
    variable sh   : unsigned(37 downto 0);
    variable rr   : unsigned(44 downto 0);
    variable r4   : unsigned(46 downto 0);
    variable t1, t2, t3 : unsigned(47 downto 0);
    variable qd   : unsigned(1 downto 0);
    variable v_tp, v_dp : natural range 0 to 3;
    variable v_po : natural range 0 to 2;
    variable chk_nw, chk_nt : natural := 0;   -- simulation: vertices with a normal, vertices that G has taken
  begin
    if rising_edge(clk_i) then
      v_tp := t_pend;
      v_dp := d_pend;
      v_po := p_open;
      nv   <= '0';
      lv   <= '0';
      fv   <= '0';
      pow_v <= '0';
      done <= '0';
      att_go <= '0';
      n_last <= '0';
      f_last <= '0';
      y_last <= '0';
      x_we  <= '0';
      qs_we <= '0';
      qp_we <= '0';

      -- norm tags and results
      ntags <= ntag & ntags(0 to 9);
      n_first <= '0';
      if no_v = '1' and no_t(4) = '0' and nk = k_first then
        n_first <= '1';
      end if;
      if no_v = '1' and no_t(3) = '1' then
        if no_t(4) = '1' then
          h_done <= '1';
        else
          n_last <= '1';
        end if;
      end if;

      -- lanes: sum, sign, clamp
      s1   <= resize(rp(0), 38) + resize(rp(1), 38) + resize(rp(2), 38);
      s1_v <= rv(0);
      s1_t <= rtag(0);
      kk := to_integer(unsigned(s1_t(2 downto 0)));
      s2_v <= s1_v;
      s2_t <= s1_t;
      case s1_t(5 downto 4) is
        when "00" =>                       -- |n . u|
          if s1 < 0 then
            s2 <= -s1;
          else
            s2 <= s1;
          end if;
          if s1_v = '1' then
            dposc(s1_c)(kk) <= '0';
            dnegc(s1_c)(kk) <= '0';
            if s1 > 0 then
              dposc(s1_c)(kk) <= '1';
            elsif s1 < 0 then
              dnegc(s1_c)(kk) <= '1';
            end if;
          end if;
        when "01" =>                       -- - u . S
          s2 <= -s1;
        when others =>                     -- n . h on the side of the light
          if dnegc(s1_c)(kk) = '1' then
            s2 <= -s1;
          else
            s2 <= s1;
          end if;
      end case;
      pk <= unsigned(s2_t(2 downto 0));
      pc <= unsigned(s2_t(7 downto 6));
      kk := to_integer(unsigned(s2_t(2 downto 0)));
      sh := unsigned(s2);
      if s2_v = '1' then
        case s2_t(5 downto 4) is
          when "00" =>
            x_we <= '1';
            if sh(37 downto 32) /= 0 then
              px <= to_unsigned(65535, 17);
            else
              px <= '0' & sh(31 downto 16);
            end if;
          when "01" =>
            qs_we <= '1';
            ca := shift_left(resize(signed('0' & cut_q), 38), 16);
            spot0(s2_c)(kk) <= '0';
            if s2 < ca then
              spot0(s2_c)(kk) <= '1';
            end if;
            if s2 < 0 then
              px <= (others => '0');
            elsif sh(37 downto 30) /= 0 then
              px <= to_unsigned(65536, 17);
            else
              px <= '0' & sh(29 downto 14);
            end if;
            if s2_t(3) = '1' then
              us_done <= '1';
            end if;
          when others =>
            qp_we <= '1';
            if s2 < 0 then
              px <= (others => '0');
            elsif sh(37 downto 30) /= 0 then
              px <= to_unsigned(65536, 17);
            else
              px <= '0' & sh(29 downto 14);
            end if;
            if s2_t(3) = '1' then
              nh_done <= '1';
            end if;
        end case;
      end if;

      -- pow results
      if (pow_act = '1' or pow_q_en = '1') and pow_done = '1' then
        pw_k <= pw_nx;
        if pw_k = nlm then
          pw_k  <= k_first;
          pw_ph <= '1';
          pw_end <= pw_ph;
          if G_LQUEUE then                 -- the last specular value of a vertex: T can start
            pw_ph <= not pw_ph;
            if pw_ph = '1' then
              v_tp := v_tp + 1;
              pctx <= pctx + 1;
            end if;
          end if;
        end if;
      end if;

      -- factor results
      f1_v <= fr_v;
      f1_t <= fr_t;
      if fr_t(5 downto 4) = "00" then
        f1 <= unsigned(fr_p) + to_unsigned(2**13, 43);
      else
        f1 <= unsigned(fr_p) + to_unsigned(2**23, 43);
      end if;
      if f1_v = '1' and f1_t(3) = '1' then
        if f1_t(5 downto 4) = "00" then
          f_last <= '1';
        elsif f1_t(5 downto 4) = "10" then
          y_last <= '1';
        end if;
      end if;

      -- G_LFAST: the den, att and f of light k are known; the tail T
      if G_LFAST then
        if r2_we = '1' then
          k2_rdy(wi)(to_integer(unsigned(w2_t(2 downto 0)))) <= '1';
        end if;
        for e in 0 to C_NE-1 loop
          if e_we(e) = '1' then
            att_rdy(to_integer(e_wp(e)))(to_integer(e_wk(e))) <= '1';
          end if;
        end loop;
        if f_we = '1' then
          f_rdy(to_integer(fk)) <= '1';
        end if;
        if t_run = '1' then
          -- the issue of the last clock (t_kind, tk): f = att spot, y = x f, s = pow f (G_F, G_Y)
          fa <= signed(resize(unsigned(f_q), 26));
          case t_kind is
            when 1 =>
              assert tk_e = esel(ti)(to_integer(tk)) report "sgpu_xf_light_full: tk_e" severity failure;
              fv   <= '1';
              ftag <= "00" & t_last & std_logic_vector(tk);
              fa   <= signed(resize(unsigned(e_q_g), 26));
              fb   <= signed(resize(unsigned(sp_q), 17));
            when 2 =>
              fv   <= '1';
              ftag <= "01" & '0' & std_logic_vector(tk);
              fb   <= signed(resize(unsigned(x_q), 17));
            when 3 =>
              fv   <= '1';
              ftag <= "10" & t_last & std_logic_vector(tk);
              fb   <= signed(resize(unsigned(sv_q), 17));
            when others =>
              null;
          end case;
          -- the issue of the next clock: y, s of light t_yk when its f is written, else f of light t_fk when its att
          -- is written
          t_kind <= 0;
          if t_ydone = '0' and f_rdy(to_integer(t_yk)) = '1' then
            tk <= t_yk;
            if t_ysub = '0' then
              t_kind <= 2;
              t_ysub <= '1';
            else
              t_kind <= 3;
              t_ysub <= '0';
              t_last <= '0';
              if t_yk = nlm then
                t_last  <= '1';
                t_ydone <= '1';
              else
                t_yk <= f_after(fm, t_yk);
              end if;
            end if;
          elsif t_fdone = '0' and att_rdy(ti)(to_integer(t_fk)) = '1' then
            tk     <= t_fk;
            tk_e   <= esel(ti)(to_integer(t_fk));      -- a register: this select was in front of the multiplier
            t_kind <= 1;
            t_last <= '0';
            if t_fk = nlm then
              t_last  <= '1';
              t_fdone <= '1';
            else
              t_fk <= f_after(fm, t_fk);
            end if;
          end if;
          if y_last = '1' then
            done   <= '1';
            t_run  <= '0';
            t_kind <= 0;
            if G_LQUEUE then
              tail_c <= tail_c - 1;        -- the end of G_NW below changes it again
            end if;
          end if;
        elsif G_LQUEUE and t_pend /= 0 then
          v_tp    := v_tp - 1;
          t_run   <= '1';
          tctx    <= tctx + 1;
          t_fk    <= k_first;
          t_yk    <= k_first;
          t_ysub  <= '0';
          t_fdone <= '0';
          t_ydone <= '0';
          t_kind  <= 0;
          f_rdy   <= (others => '0');
        end if;
      end if;

      -- G_LQUEUE: the inputs of the steps of G and A for light k are written
      if G_LQUEUE then
        if h_we = '1' then
          h_rdy(to_integer(nk)) <= '1';
        end if;
        if qs_we = '1' then
          qs_rdy(to_integer(pc(0 downto 0)))(to_integer(pk)) <= '1';
        end if;
        if qp_we = '1' then
          qp_rdy(to_integer(pc(0 downto 0)))(to_integer(pk)) <= '1';
        end if;
        if sq_we = '1' then
          sq_rdy(to_integer(unsigned(w2_t(2 downto 0)))) <= '1';
        end if;
        if n_first = '1' then
          n_seen <= '1';
        end if;
        -- P: the pow requests, spot of all lights, then specular of all lights
        if p_open = 0 then                 -- a new object can have another first light
          p_k <= k_first;
        elsif pow_hold_i = '0' and ((p_ph = '0' and qs_rdy(to_integer(p_x(0 downto 0)))(to_integer(p_k)) = '1')
                                    or (p_ph = '1' and qp_rdy(to_integer(p_x(0 downto 0)))(to_integer(p_k)) = '1')) then
          pow_v <= '1';
          if p_ph = '0' then
            pow_q <= unsigned(qs_q);
            pow_e <= unsigned(bank_q(8)(23 downto 0));
          else
            pow_q <= unsigned(qp_q);
            pow_e <= obj_i.spec_power;
          end if;
          p_k <= p_nx;
          if p_k = nlm then
            p_k  <= k_first;
            p_ph <= not p_ph;
            if p_ph = '1' then
              p_x  <= p_x + 1;
              v_po := v_po - 1;
            end if;
          end if;
        end if;
      end if;

      last := '0';
      if gk = nlm then
        last := '1';
      end if;
      nlm <= to_unsigned((nl_i + 7) mod 8, 3);
      if G_LFAST then
        nlm <= f_high(fm);
      end if;

      -- G_LQUEUE: N, P - p of the lights
      if G_LQUEUE then
        if n_run = '0' then
          n_k <= k_first;
        end if;
        if start_i = '1' then
          assert n_have = '0' report "sgpu_xf_light_full: start while busy" severity failure;
          n_have <= '1';
          n_run  <= '1';
        end if;
        if n_iss = '1' then
          nv   <= '1';
          ntag <= "00" & std_logic_vector(n_k);
          for i in 0 to 2 loop
            nvec(47*i+46 downto 47*i) <= std_logic_vector(resize(resize(signed(bq_r(i)), 33)
                                                                 - resize(signed(p_i(32*i+31 downto 32*i)), 33), 47));
          end loop;
          n_k <= n_knx;
          if n_k = nlm then
            n_run <= '0';
          end if;
        end if;
        -- pragma translate_off
        -- a normal of the next vertex is not written before G and A have read that of this vertex
        if u_we = '1' and nk = k_first then
          chk_nw := chk_nw + 1;
        end if;
        assert u_we = '0' or chk_nw <= chk_nt or not ((g = G_H and nk >= gk) or a = A_SQ or (a = A_K1 and nk >= ak))
          report "sgpu_xf_light_full: a normal of the next vertex is too early" severity failure;
        if g = G_IDLE and n_seen = '1' and a = A_IDLE and tail_c <= 2 and p_open <= 1 then
          chk_nt := chk_nt + 1;
        end if;
        if rst_i = '1' then
          chk_nw := 0;
          chk_nt := 0;
        end if;
        -- pragma translate_on
      end if;

      case g is
        when G_IDLE =>
          if G_LQUEUE then
            -- the first norm result is written, the others follow in each clock; A is free, and T does not need the
            -- values of the vertex with this context any more
            if n_seen = '1' and a = A_IDLE and tail_c <= 2 and p_open <= 1 then
              n_seen <= '0';
              n_have <= '0';
              for i in 0 to 2 loop
                n_r(i) <= signed(n_i(16*i+15 downto 16*i));
              end loop;
              ctx    <= ctx + 1;
              k2_rdy((gi + 1) mod 2**C_PW) <= (others => '0');
              h_rdy  <= (others => '0');
              qs_rdy((gi + 1) mod 2) <= (others => '0');
              qp_rdy((gi + 1) mod 2) <= (others => '0');
              v_po := v_po + 1;
              sq_rdy <= (others => '0');
              att_rdy((gi + 1) mod 2**C_PW) <= (others => '0');
              actx   <= ctx + 1;
              att_go <= '1';
              v_dp := v_dp + 1;
              if not (t_run = '1' and y_last = '1') then
                tail_c <= tail_c + 1;
              else
                tail_c <= tail_c;
              end if;
              if tail_c = 0 then           -- no pow result is open (a new object can have another first light)
                pw_k <= k_first;
              end if;
              gk <= k_first;
              ph <= '0';
              g  <= G_H;
            end if;
          elsif start_i = '1' then
            for i in 0 to 2 loop
              p_r(i) <= signed(p_i(32*i+31 downto 32*i));
              n_r(i) <= signed(n_i(16*i+15 downto 16*i));
            end loop;
            ctx     <= ctx + 1;
            h_done  <= '0';
            us_done <= '0';
            nh_done <= '0';
            gk  <= k_first;
            ph  <= '0';
            g   <= G_N;
          end if;

        when G_N =>                        -- P - p
          nv   <= '1';
          ntag <= '0' & last & std_logic_vector(gk);
          for i in 0 to 2 loop
            nvec(47*i+46 downto 47*i) <= std_logic_vector(resize(resize(signed(bq_r(i)), 33) - resize(p_r(i), 33), 47));
          end loop;
          gk <= gk_nx;
          if last = '1' then
            gk <= k_first;
            g  <= G_NW;
          end if;

        when G_NW =>
          if G_LFAST then                  -- T and A of the vertex before are done: their values may change
            if n_last = '1' then
              n_seen <= '1';
            end if;
            if (n_last = '1' or n_seen = '1') and t_run = '0' and a = A_IDLE then
              n_seen  <= '0';
              k2_rdy  <= (others => (others => '0'));
              att_rdy <= (others => (others => '0'));
              f_rdy   <= (others => '0');
              att_go  <= '1';
              g <= G_H;
            end if;
          elsif n_last = '1' then
            att_go <= '1';
            g <= G_H;
          end if;

        when G_H =>                        -- n . u and h; u . S
          lv   <= '1';
          if ph = '0' then
            ltag <= std_logic_vector(ctx) & "00" & '0' & std_logic_vector(gk);
            nv   <= '1';
            ntag <= '1' & last & std_logic_vector(gk);
            for i in 0 to 2 loop
              nvec(47*i+46 downto 47*i) <= std_logic_vector(resize(resize(signed(u_q(18*i+17 downto 18*i)), 20)
                                                                  + shift_left(resize(obj_i.eye(i), 20), 2), 47));
            end loop;
          else
            ltag <= std_logic_vector(ctx) & "01" & '0' & std_logic_vector(gk);
            if last = '1' then
              ltag(3) <= '1';
            end if;
          end if;
          for i in 0 to 2 loop
            la(i) <= signed(u_q(18*i+17 downto 18*i));
            if ph = '0' then
              lb(i) <= resize(n_r(i), 18);
            elsif i < 2 then
              lb(i) <= resize(signed(bank_q(6)(16*i+15 downto 16*i)), 18);
            else
              lb(i) <= resize(signed(bank_q(7)(15 downto 0)), 18);
            end if;
          end loop;
          gk <= gk_nx;
          if last = '1' then
            gk <= k_first;
            ph <= not ph;
            if ph = '1' then
              g <= G_HW;
              if G_LQUEUE then
                g <= G_D;
              end if;
            end if;
          end if;

        when G_HW =>
          if h_done = '1' and us_done = '1' then
            g <= G_D;
          end if;

        when G_D =>                        -- n . h
          ltag <= std_logic_vector(ctx) & "10" & last & std_logic_vector(gk);
          for i in 0 to 2 loop
            la(i) <= signed(h_q(18*i+17 downto 18*i));
            lb(i) <= resize(n_r(i), 18);
          end loop;
          if not G_LQUEUE or h_rdy(to_integer(gk)) = '1' then
            lv <= '1';
            gk <= gk_nx;
            if last = '1' then
              gk <= k_first;
              g  <= G_DW;
              if G_LQUEUE then             -- the pow requests: P
                g <= G_IDLE;
              end if;
            end if;
          end if;

        when G_DW =>
          if nh_done = '1' and pow_busy_i = '0' then
            pw_k    <= k_first;
            pw_ph   <= '0';
            pw_end  <= '0';
            pow_act <= '1';
            g <= G_P;
          end if;

        when G_P =>
          if not G_LFAST or pow_hold_i = '0' then
            pow_v <= '1';
            if ph = '0' then
              pow_q <= unsigned(qs_q);
              pow_e <= unsigned(bank_q(8)(23 downto 0));
            else
              pow_q <= unsigned(qp_q);
              pow_e <= obj_i.spec_power;
            end if;
            gk <= gk_nx;
            if last = '1' then
              gk <= k_first;
              ph <= not ph;
              if ph = '1' then
                g <= G_PW;
              end if;
            end if;
          end if;

        when G_PW =>
          if pw_end = '1' then
            pow_act <= '0';
            g <= G_AW;
            if G_LFAST then                -- f, y, s in T; G is free for the next vertex
              assert t_run = '0' report "sgpu_xf_light_full: T is busy" severity failure;
              t_run   <= '1';
              tctx    <= ctx;
              t_fk    <= k_first;
              t_yk    <= k_first;
              t_ysub  <= '0';
              t_fdone <= '0';
              t_ydone <= '0';
              t_kind  <= 0;
              g <= G_IDLE;
            end if;
          end if;

        when G_AW =>
          if att_done = '1' then
            g <= G_F;
          end if;

        when G_F =>                        -- f = att spot
          fv   <= '1';
          ftag <= "00" & last & std_logic_vector(gk);
          fa   <= signed(resize(unsigned(att_q), 26));
          if G_LFAST then
            fa <= signed(resize(unsigned(e_q_g), 26));
          end if;
          fb   <= signed(resize(unsigned(sp_q), 17));
          gk <= gk_nx;
          if last = '1' then
            gk <= k_first;
            g  <= G_FW;
          end if;

        when G_FW =>
          if f_last = '1' then
            g <= G_Y;
          end if;

        when G_Y =>                        -- x f, then pow f
          fv   <= '1';
          fa   <= signed(resize(unsigned(f_q), 26));
          if ph = '0' then
            ftag <= "01" & '0' & std_logic_vector(gk);
            fb   <= signed(resize(unsigned(x_q), 17));
          else
            ftag <= "10" & '0' & std_logic_vector(gk);
            if last = '1' then
              ftag(3) <= '1';
            end if;
            fb <= signed(resize(unsigned(sv_q), 17));
          end if;
          gk <= gk_nx;
          if last = '1' then
            gk <= k_first;
            ph <= not ph;
            if ph = '1' then
              g <= G_YW;
            end if;
          end if;

        when G_YW =>
          if y_last = '1' then
            done <= '1';
            g    <= G_IDLE;
          end if;
      end case;

      -- attenuation: products
      wv   <= '0';
      w1_v <= wr_v;
      w1_t <= wr_t;
      w1   <= unsigned(wr_p) + to_unsigned(2**15, 86);
      w2_v <= w1_v;
      w2_t <= w1_t;
      if w1_t(5 downto 4) /= "00" and w1(85 downto 58) /= 0 then
        w2 <= shift_left(to_unsigned(1, 51), 42);
      else
        w2 <= w1(66 downto 16);
      end if;
      if w2_v = '1' and w2_t(3) = '1' then
        if w2_t(5 downto 4) = "00" then
          sq_last <= '1';
        elsif w2_t(5 downto 4) = "10" then
          k2_last <= '1';
        end if;
      end if;
      att_we <= '0';
      e_go   <= (others => '0');

      last := '0';
      if ak = nlm then
        last := '1';
      end if;
      case a is
        when A_IDLE =>
          if start_i = '1' then
            att_done <= '0';
          end if;
          if att_go = '1' then
            sq_last <= '0';
            k2_last <= '0';
            ak <= k_first;
            a  <= A_SQ;
          end if;

        when A_SQ =>
          wv   <= '1';
          wtag <= std_logic_vector(actx) & "00" & last & std_logic_vector(ak);
          wa   <= signed('0' & l_q);
          wb   <= signed(resize(unsigned(l_q), 52));
          ak   <= ak_nx;
          if last = '1' then
            ak <= k_first;
            a  <= A_K1;
          end if;

        when A_K1 =>
          wv   <= '1';
          wtag <= std_logic_vector(actx) & "01" & last & std_logic_vector(ak);
          wa   <= signed(resize(unsigned(bank_q(4)(30 downto 0)), 34));
          wb   <= signed(resize(unsigned(l_q), 52));
          ak   <= ak_nx;
          if last = '1' then
            ak <= k_first;
            a  <= A_SQW;
            if G_LQUEUE then
              a <= A_K2;
            end if;
          end if;

        when A_SQW =>
          if sq_last = '1' then
            a <= A_K2;
          end if;

        when A_K2 =>
          wtag <= std_logic_vector(actx) & "10" & last & std_logic_vector(ak);
          wa   <= signed(resize(unsigned(bank_q(5)(30 downto 0)), 34));
          wb   <= signed(resize(unsigned(sq_q), 52));
          if not G_LQUEUE or sq_rdy(to_integer(ak)) = '1' then
            wv <= '1';
            ak <= ak_nx;
            if last = '1' then
              ak <= k_first;
              a  <= A_K2W;
              if G_LQUEUE then             -- the divisions: D
                a <= A_IDLE;
              elsif G_LFAST then           -- the division of light k starts when k2_rdy(k)
                a <= A_SEL;
              end if;
            end if;
          end if;

        when A_K2W =>
          if k2_last = '1' then
            a <= A_SEL;
          end if;

        when A_SEL =>
          if G_LFAST then                  -- all lights of the loop are positional: wait for the den of light ak
            if k2_rdy(0)(to_integer(ak)) = '1' then
              a <= A_D1;
            end if;
          elsif obj_i.full_mask(to_integer(ak)) = '1' then
            a <= A_D1;
          elsif last = '1' then
            att_done <= '1';
            a <= A_IDLE;
          else
            ak <= ak + 1;
          end if;

        when A_D1 =>
          den1 <= resize(unsigned(r1_q), 45) + resize(unsigned(r2_q), 45);
          a    <= A_D2;

        when A_D2 =>
          den <= den1 + resize(unsigned(bank_q(3)(30 downto 0)), 45);
          a   <= A_D3;

        when A_D3 =>
          if G_LFAST then                  -- to a free division unit (the lowest)
            for e in C_NE-1 downto 0 loop
              if e_free(e) = '1' then
                e_go    <= (others => '0');
                e_go(e) <= '1';
                esel(0)(to_integer(ak)) <= e;
              end if;
            end loop;
            e_den <= den;
            e_bl  <= f_bitlen(den);
            e_sat <= '1' when den <= 65536 else '0';
            e_k   <= ak;
            if e_free /= (e_free'range => '0') then
              if last = '1' then
                a <= A_WE;
              else
                ak <= ak_nx;
                a  <= A_SEL;
              end if;
            end if;
          else
          dcnt <= 24;
          quo  <= (others => '0');
          rem_r <= (others => '0');
          rr   := shift_left(to_unsigned(1, 45), 40) + shift_right(den, 1);
          rem_r(19 downto 0) <= rr(44 downto 25);
          bits <= rr(24 downto 0);
          if G_LPIPE then                  -- the first step takes the bit 25 and 24, with a 0 before the 25 bits
            rem_r <= (others => '0');
            rem_r(18 downto 0) <= rr(44 downto 26);
            bits4 <= rr(25 downto 0);
            den3  <= resize(den, 47) + shift_left(resize(den, 47), 1);
            dcnt  <= 12;
          end if;
          if den > shift_left(to_unsigned(1, 45), 41) then
            att_d  <= (others => '0');
            att_we <= '1';
            a      <= A_WR;
          elsif den <= 65536 then
            att_d  <= std_logic_vector(shift_left(to_unsigned(1, 25), 24));
            att_we <= '1';
            a      <= A_WR;
          else
            a <= A_DIV;
          end if;

          end if;

        when A_DIV =>
          if G_LPIPE then                  -- two bits of the quotient
            r4 := rem_r(44 downto 0) & bits4(25 downto 24);
            bits4 <= bits4(23 downto 0) & "00";
            t1 := ('0' & r4) - resize(den, 48);          -- bit 47: negative
            t2 := ('0' & r4) - shift_left(resize(den, 48), 1);
            t3 := ('0' & r4) - resize(den3, 48);
            if t3(47) = '0' then
              qd := "11";
            elsif t2(47) = '0' then
              qd := "10";
            elsif t1(47) = '0' then
              qd := "01";
            else
              qd := "00";
            end if;
            case qd is
              when "11"   => rr := t3(44 downto 0);
              when "10"   => rr := t2(44 downto 0);
              when "01"   => rr := t1(44 downto 0);
              when others => rr := r4(44 downto 0);
            end case;
            rem_r <= rr;
            quo   <= quo(22 downto 0) & qd;
            att_d <= std_logic_vector(unsigned'(quo(22 downto 0) & qd));
          else
          rr   := rem_r(43 downto 0) & bits(24);
          bits <= bits(23 downto 0) & '0';
          if rr >= den then
            rem_r <= rr - den;
            quo   <= quo(23 downto 0) & '1';
            att_d <= std_logic_vector(quo(23 downto 0) & '1');
          else
            rem_r <= rr;
            quo   <= quo(23 downto 0) & '0';
            att_d <= std_logic_vector(quo(23 downto 0) & '0');
          end if;
          end if;
          if dcnt = 0 then
            att_we <= '1';
            a      <= A_WR;
          else
            dcnt <= dcnt - 1;
          end if;

        when A_WR =>                       -- att_we: the write of light ac
          if last = '1' then
            att_done <= '1';
            a <= A_IDLE;
          else
            ak <= ak + 1;
            a  <= A_SEL;
          end if;

        when A_WE =>                       -- G_LFAST: the last results of the division units
          if e_go = (e_go'range => '0') and e_quiet = (e_quiet'range => '1') then
            att_done <= '1';
            a <= A_IDLE;
          end if;
      end case;

      -- G_LQUEUE: the dispatch of den to a free division unit, as A_SEL .. A_D3
      if G_LQUEUE then
        case d is
          when D_IDLE =>
            if d_pend /= 0 then
              v_dp   := v_dp - 1;
              dctx   <= dctx + 1;
              d_k    <= k_first;
              d      <= D_SEL;
            end if;
          when D_SEL =>
            if k2_rdy(di)(to_integer(d_k)) = '1' then
              d <= D_1;
            end if;
          when D_1 =>
            den1 <= resize(unsigned(r1_q), 45) + resize(unsigned(r2_q), 45);
            d    <= D_2;
          when D_2 =>
            den <= den1 + resize(unsigned(bank_q(3)(30 downto 0)), 45);
            d   <= D_3;
          when D_3 =>
            for e in C_NE-1 downto 0 loop
              if e_free(e) = '1' then
                e_go    <= (others => '0');
                e_go(e) <= '1';
                esel(di)(to_integer(d_k)) <= e;
              end if;
            end loop;
            e_den <= den;
            e_bl  <= f_bitlen(den);
            e_sat <= '1' when den <= 65536 else '0';
            e_k   <= d_k;
            e_p   <= dp;
            if e_free /= (e_free'range => '0') then
              if d_k = nlm then
                d <= D_IDLE;
              else
                d_k <= f_after(fm, d_k);
                d   <= D_SEL;
              end if;
            end if;
        end case;
      end if;

      t_pend <= v_tp;
      d_pend <= v_dp;
      p_open <= v_po;
      if rst_i = '1' then
        d      <= D_IDLE;
        d_pend <= 0;
        dctx   <= "11";
        done   <= '0';
        att_go <= '0';
        e_go   <= (others => '0');
        nv <= '0'; lv <= '0'; fv <= '0'; wv <= '0'; pow_v <= '0';
        ctx  <= "11";
        tctx <= "11";
        pctx <= "00";
        t_pend <= 0;
        tail_c <= 0;
        p_open <= 0;
        p_x    <= "00";
        p_ph   <= '0';
        pw_ph  <= '0';
        g  <= G_IDLE;
        a  <= A_IDLE;
        pow_act <= '0';
        t_run  <= '0';
        n_first <= '0';
        n_seen <= '0';
        n_have <= '0';
        n_run  <= '0';
      end if;
    end if;
  end process proc;

end architecture rtl;
