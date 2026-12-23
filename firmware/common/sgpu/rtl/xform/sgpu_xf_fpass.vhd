-------------------------------------------------------------------------------
-- Title      : F-pass of the transform and light unit (G_HW_XFORM)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_fpass.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The triangles of one object: the F-pass loop of sgpu_xf_job and
--   sgpu_xf_face of sw/libsgpu/sgpu_xf.c, bit-exact (doc/GL_PROFILE.md
--   section 5.6).
--   Vertex store: 2^G_VSTORE_LOG2 entries, written by the V-pass (port
--   vs_*): valid, x, y (18 bits, 28.4), z(31:16), the front color and with
--   G_TWO_SIDE the back color. The F-pass reads only this store (not the
--   OUT16 records in the memory).
--   Indices: none (index n = word 58 + n), u8 or u16 from the beats of the
--   index stream (ix_*, from the address word 58 & ~7), or face records
--   (2 beats each). The primitives TRIANGLES, TRIANGLE_STRIP (odd triangle
--   i: i + 1, i, i + 2) and TRIANGLE_FAN (0, i + 1, i + 2) give the three
--   vertices; the third vertex is the provoking vertex.
--   For each triangle t (in this order, the first rule that applies ends
--   it): faces + 1; an index outside the records or an ITRI index above
--   65534 (idx_bad); an invalid vertex (clip); all three vertices on the
--   outer side of the same view plane (rounded positions,
--   sgpu_xf_outcode_sv: outside); the cull rule with the determinant of the
--   rounded vertices (culled); the colors (store, or the face light through
--   sgpu_xf_light), the depth key and the order (order_ovf); the screen
--   test of sgpu_tri_visible (outside); then the ITRI unit (it_*).
--   Three parts work on consecutive triangles, strictly in order:
--     A  indices: one index in each clock (register, minus bias, check: the
--        largest valid record number of the object is nlim - 1), then the
--        assembly of the triangle (tri, tri_v)
--     B  the reads of the three vertices (B0 .. B4, b_full)
--     C  the rules from the vertex check on (C_T5 .. C_OUT)
--   A, B of a triangle overlap C of the one before: B may take the first
--   vertex from C_T8 on (the last use of the vertex registers). 7 clocks for
--   each triangle that gives an ITRI unit, 5 for a triangle that ends at the
--   vertex check or the outcodes (3 indices in each). With face light, the
--   triangles do not overlap up to the end of the light.
--   G_FCHASE: the F-pass may start while the V-pass of its object runs. B
--   then waits in B1 until the three records are in the vertex store.
--   Timing (150 MHz on the XC7Z020-1): each state has at most one wide adder
--   or comparator. Values of the object (obj_i) that the triangle loop needs
--   are registers (lo_*, hi_*, rbn, rlim1, nlim), after obj_i. The
--   determinant (two DSP products with M and P register, then the
--   difference and its sign flags det_gt, det_lt) and the
--   values of the vertices (bounds, depth key, order, screen test, y0) are
--   free-running pipelines after the vertex registers: C_T6 waits
--   C_DET_CLKS clocks for the determinant, and the other values are ready
--   before C_T9 (see the asserts). The vertex registers shift (a vertex
--   enters at 2); the bounds, the depth sum and the outcodes accumulate over
--   the three vertices, with one comparator each.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.sgpu_xf_pkg.all;
use work.sgpu_list_pkg.flat_fits;
use work.sgpu_list_pkg.C_OP_IFLAT;

entity sgpu_xf_fpass is
  generic (
    G_VSTORE_LOG2 : positive := 11;
    G_TWO_SIDE    : boolean  := false;
    G_VALPHA      : boolean  := false;
    G_ZFUNC       : boolean  := false;
    G_ALPHA_TEST  : boolean  := false;
    G_CLIPX       : boolean  := false;
    G_FCHASE      : boolean  := false;  -- the F-pass can start before the V-pass of its object is complete (vs_open_i)
    G_PACK_FLAT   : boolean  := false   -- IFLAT in place of ITRI for a small triangle with Z and one color
    );
  port (
    clk_i      : in  std_logic;
    rst_i      : in  std_logic;
    obj_i      : in  xf_obj_t;
    start_i    : in  std_logic;
    busy_o     : out std_logic;
    -- vertex store (V-pass)
    vs_we_i    : in  std_logic;
    vs_addr_i  : in  unsigned(G_VSTORE_LOG2-1 downto 0);
    vs_valid_i : in  std_logic;
    vs_x_i     : in  std_logic_vector(31 downto 0);
    vs_y_i     : in  std_logic_vector(31 downto 0);
    vs_z_i     : in  std_logic_vector(31 downto 0);
    vs_cf_i    : in  std_logic_vector(23 downto 0);
    vs_cb_i    : in  std_logic_vector(23 downto 0);
    vs_alpha_i : in  unsigned(7 downto 0) := (others => '0');
    vs_base_i  : in  unsigned(G_VSTORE_LOG2-1 downto 0) := (others => '0');   -- entry of record 0 (stable)
    -- G_FCHASE: the V-pass of this object still writes, vs_n_i records are complete (only becomes larger)
    vs_open_i  : in  std_logic := '0';
    vs_n_i     : in  unsigned(G_VSTORE_LOG2 downto 0) := (others => '0');
    -- index stream
    ix_valid_i : in  std_logic;
    ix_data_i  : in  std_logic_vector(63 downto 0);
    ix_ready_o : out std_logic;
    -- light unit (face light)
    l_start_o  : out std_logic;
    l_en_o     : out std_logic;
    l_n_o      : out std_logic_vector(47 downto 0);
    l_cv_o     : out std_logic_vector(31 downto 0);
    l_done_i   : in  std_logic;
    l_front_i  : in  std_logic_vector(23 downto 0);
    l_back_i   : in  std_logic_vector(23 downto 0);
    -- ITRI units
    it_valid_o : out std_logic;
    it_o       : out std_logic_vector(127 downto 0);
    it_ready_i : in  std_logic;
    -- counters (one clock each)
    st_face_o    : out std_logic;
    st_idx_bad_o : out std_logic;
    st_clip_o    : out std_logic;
    st_outside_o : out std_logic;
    st_cull_o    : out std_logic;
    st_oovf_o    : out std_logic;
    clip_ready_i : in std_logic := '1';
    clip_tri_o   : out unsigned(31 downto 0) := (others => '0')
    );
end entity sgpu_xf_fpass;

architecture rtl of sgpu_xf_fpass is

  constant CW : natural := 24;
  constant SW : natural := 1 + 18 + 18 + 16 + CW + CW;   -- valid, x, y, z, cf, cb
  constant AW : natural := SW + 8*boolean'pos(G_VALPHA);
  constant MW : natural := AW + boolean'pos(G_PACK_FLAT);
  signal flat_ok : std_logic_vector(0 to 2) := (others => '0');
  signal anchor_ok : boolean := false;
  type mem_t is array (0 to 2**G_VSTORE_LOG2-1) of std_logic_vector(MW-1 downto 0);
  signal mem   : mem_t;
  signal av_r  : std_logic_vector(0 to 2) := (others => '0');   -- G_FCHASE: vertex i of tri is complete
  signal ra    : unsigned(G_VSTORE_LOG2-1 downto 0) := (others => '0');
  signal rq    : std_logic_vector(MW-1 downto 0) := (others => '0');
  signal wd    : std_logic_vector(MW-1 downto 0);
  signal provoking_alpha : unsigned(7 downto 0) := (others => '0');
  signal triangle_alpha : unsigned(7 downto 0);
  signal alpha_reject : boolean := false;

  function alpha_pass(fn : unsigned(2 downto 0); a, ref : unsigned(7 downto 0)) return boolean is
  begin
    case fn is
      when "000" => return false;
      when "001" => return a < ref;
      when "010" => return a = ref;
      when "011" => return a <= ref;
      when "100" => return a > ref;
      when "101" => return a /= ref;
      when "110" => return a >= ref;
      when others => return true;
    end case;
  end function alpha_pass;

  type a_st_t is (A_IDLE, A_RUN, A_FACE, A_F2);
  type b_st_t is (B0, B1, B2, B3, B4);
  type c_st_t is (C_T5, C_T6, C_T8, C_TL, C_T9, C_OUT);   -- C_T5: idle or the vertex check
  -- clocks from the difference registers (dx1 .. dy1) to det: product (M), product (P), difference
  constant C_DET_CLKS : positive := 3;
  signal a_st : a_st_t := A_IDLE;
  signal b_st : b_st_t := B0;
  signal c_st : c_st_t := C_T5;
  attribute fsm_encoding : string;
  attribute fsm_encoding of b_st : signal is "one_hot";   -- timing: 1 LUT for a state decode
  attribute fsm_encoding of c_st : signal is "one_hot";

  type ixr_arr is array (0 to 2) of unsigned(16 downto 0);   -- ok, record number
  type u16_arr is array (0 to 2) of unsigned(15 downto 0);
  type s18_arr is array (0 to 2) of signed(17 downto 0);
  type z_arr is array (0 to 2) of unsigned(15 downto 0);
  type c_arr is array (0 to 2) of std_logic_vector(23 downto 0);

  -- A: indices
  signal ixn    : unsigned(31 downto 0) := (others => '0');   -- next index without an index stream
  signal rem_n  : unsigned(31 downto 0) := (others => '0');   -- indices (or face records) to do
  signal a_last : boolean := false;                           -- rem_n = 1
  signal bt     : std_logic_vector(63 downto 0) := (others => '0');
  signal bt_v   : std_logic := '0';
  signal bp     : unsigned(2 downto 0) := (others => '0');
  signal fw     : std_logic_vector(127 downto 0) := (others => '0');  -- face record
  signal fh     : std_logic := '0';                                   -- the second beat is there
  signal fc     : natural range 0 to 3 := 0;                          -- indices of the face record sent
  signal ix     : unsigned(31 downto 0) := (others => '0');
  signal i_v, d_v, e_v : std_logic := '0';
  signal d_r    : unsigned(31 downto 0) := (others => '0');   -- ix - bias
  signal e_r    : unsigned(16 downto 0) := (others => '0');   -- ok, record number
  signal nc     : natural range 0 to 2 := 0;                  -- indices of the primitive
  signal par    : std_logic := '0';                           -- odd triangle of a strip
  signal first, pa, pb : unsigned(16 downto 0) := (others => '0');
  signal tri    : ixr_arr := (others => (others => '0'));
  signal tri_v  : std_logic := '0';
  signal tri_ok, tri_rel, fe, empty : boolean;
  -- B, C
  signal t      : unsigned(31 downto 0) := (others => '0');   -- triangle number
  signal tc     : unsigned(31 downto 0) := (others => '0');   -- number of the triangle in C
  signal rc     : u16_arr := (others => (others => '0'));     -- its record numbers
  signal b_full : std_logic := '0';                           -- the vertex registers have a triangle for C
  signal cap, cap_d : std_logic_vector(2 downto 0) := (others => '0');   -- a vertex enters (0, 1, 2)
  signal c_go   : boolean;
  signal oc_a, oc_n : std_logic_vector(3 downto 0) := (others => '0');
  signal ca_a, ca_n : std_logic_vector(6 downto 0) := (others => '0');
  signal busy_d : std_logic := '0';
  signal vx, vy : s18_arr := (others => (others => '0'));
  signal vz     : z_arr := (others => (others => '0'));
  signal vok    : std_logic_vector(2 downto 0) := (others => '0');
  signal vcf, vcb : c_arr := (others => (others => '0'));
  signal oc_and : std_logic_vector(3 downto 0) := (others => '0');
  signal dx1, dy2, dx2, dy1 : signed(18 downto 0) := (others => '0');
  signal pm1, pm2, pp1, pp2 : signed(37 downto 0) := (others => '0');
  signal det    : signed(38 downto 0) := (others => '0');
  signal det_gt, det_lt : boolean := false;   -- det > 0, det < 0 (with det)
  signal rlim1  : signed(33 downto 0) := (others => '0');   -- 16#FFFF# - rbn (one clock after rbn)
  signal nlim   : unsigned(16 downto 0) := (others => '0');  -- min(nrec, rlim1), at least 0
  signal oc_r   : std_logic_vector(3 downto 0) := (others => '0');   -- view bits (C_T5), used in C_T6
  signal wt     : natural range 0 to C_DET_CLKS := 0;
  -- registers of the object values (one clock after obj_i)
  signal lo_xw, hi_xw, lo_yw, hi_yw : signed(32 downto 0) := (others => '0');
  signal lo_x, hi_x, lo_y, hi_y : signed(18 downto 0) := (others => '0');   -- saturated, the same result for 18 bits
  signal rbn    : unsigned(32 downto 0) := (others => '0');
  -- pipeline of the vertex values (A: sum and bounds, B: key, lines, x test, C: order value, y test, y0,
  -- D: order)
  signal zs_a   : unsigned(17 downto 0) := (others => '0');
  signal xmin_a, xmax_a, ymin_a, ymax_a : signed(17 downto 0) := (others => '0');
  signal key_b  : unsigned(17 downto 0) := (others => '0');
  signal nt_b, nb_b : signed(14 downto 0) := (others => '0');
  signal xvis_b : boolean := false;
  signal ov_c   : unsigned(33 downto 0) := (others => '0');
  signal vis_c  : boolean := false;
  signal y0_c   : unsigned(12 downto 0) := (others => '0');
  signal ovf_d  : std_logic := '0';
  signal ord_d  : unsigned(15 downto 0) := (others => '0');
  signal side   : std_logic := '0';
  signal col    : c_arr := (others => (others => '0'));
  signal it     : std_logic_vector(127 downto 0) := (others => '0');
  signal ready  : std_logic := '0';
  signal st_face, st_idx_bad, st_clip, st_outside, st_cull, st_oovf : std_logic := '0';
  signal l_start : std_logic := '0';

  signal two_banks : boolean;
  -- pragma translate_off
  signal sx, sy : s18_arr;
  signal sz     : z_arr;
  signal stc    : unsigned(31 downto 0);
  -- pragma translate_on

  -- 33 bits to 19 bits: outside the range of 18 bits, the next value outside of it
  function f_sat(v : signed(32 downto 0)) return signed is
  begin
    if v > 2**17 then
      return to_signed(2**17, 19);
    elsif v < -2**17 - 1 then
      return to_signed(-2**17 - 1, 19);
    end if;
    return resize(v, 19);
  end function f_sat;

  function to_sl(b : boolean) return std_logic is
  begin
    if b then
      return '1';
    end if;
    return '0';
  end function to_sl;

  function f_line(y : signed(17 downto 0)) return signed is
  begin
    return shift_right(resize(y, 19) + 7, 4);   -- 15 bits significant
  end function f_line;

begin

  assert G_VSTORE_LOG2 <= 16 report "sgpu_xf_fpass: G_VSTORE_LOG2 must be at most 16" severity failure;

  two_banks <= G_TWO_SIDE and f_xf_two_banks(obj_i);

  -- vertex store
  wd(SW-1)                   <= vs_valid_i;
  wd(SW-2 downto SW-19)      <= vs_x_i(17 downto 0);
  wd(SW-20 downto SW-37)     <= vs_y_i(17 downto 0);
  wd(SW-38 downto SW-53)     <= vs_z_i(31 downto 16);
  wd(2*CW-1 downto CW)       <= vs_cf_i;
  wd(CW-1 downto 0)          <= vs_cb_i;
  valpha_g : if G_VALPHA generate
    wd(AW-1 downto SW) <= std_logic_vector(vs_alpha_i);
  end generate valpha_g;
  -- The local XY store truncates to 18 bits. Certify the full DDR
  -- coordinates first. All possible anchor + delta values fit signed 17.
  flat_g : if G_PACK_FLAT generate
    wd(MW-1) <= '1' when flat_fits(signed(vs_x_i), 17) and flat_fits(signed(vs_y_i), 17) else '0';
  end generate;
  triangle_alpha <= provoking_alpha when G_VALPHA and obj_i.valpha = '1' else obj_i.alpha;

  mem_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if vs_we_i = '1' then
        mem(to_integer(vs_addr_i)) <= wd;
      end if;
      rq <= mem(to_integer(ra));
    end if;
  end process mem_p;

  -- registers of the object values (obj_i does not change during the F-pass)
  objr_p : process(clk_i)
    variable ex, ey : signed(31 downto 0);
  begin
    if rising_edge(clk_i) then
      ex   := shift_right(obj_i.hx, 12);
      ey   := shift_right(obj_i.hy, 12);
      lo_xw <= resize(obj_i.ox, 33) - resize(ex, 33);
      hi_xw <= resize(obj_i.ox, 33) + resize(ex, 33);
      lo_yw <= resize(obj_i.oy, 33) - resize(ey, 33);
      hi_yw <= resize(obj_i.oy, 33) + resize(ey, 33);
      lo_x <= f_sat(lo_xw);
      hi_x <= f_sat(hi_xw);
      lo_y <= f_sat(lo_yw);
      hi_y <= f_sat(hi_yw);
      rbn  <= resize(obj_i.rebase, 33);
      if two_banks then
        rbn <= resize(obj_i.rebase, 33) + resize(obj_i.nrec, 33);
      end if;
      rlim1 <= to_signed(16#FFFF#, 34) - signed('0' & rbn);
      -- a record number r is valid with r < nrec and rbn + r <= 16#FFFE# (ITRI index)
      if rlim1 <= 0 then
        nlim <= (others => '0');
      elsif resize(obj_i.nrec, 33) > unsigned(rlim1(32 downto 0)) then
        nlim <= unsigned(rlim1(16 downto 0));
      else
        nlim <= obj_i.nrec(16 downto 0);
      end if;
    end if;
  end process objr_p;

  -- determinant of the rounded vertices: dx1 dy2 - dx2 dy1, C_DET_CLKS clocks after the differences
  det_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      pm1 <= dx1 * dy2;
      pm2 <= dx2 * dy1;
      pp1 <= pm1;
      pp2 <= pm2;
      det <= resize(pp1, 39) - resize(pp2, 39);
      det_gt <= resize(pp1, 39) > resize(pp2, 39);
      det_lt <= resize(pp1, 39) < resize(pp2, 39);
    end if;
  end process det_p;

  -- values of the three vertices: free-running stages after the vertex registers (a vertex is at 2 in the
  -- clock after its capture, cap_d), ready before C_T9
  geo_p : process(clk_i)
    variable ov    : unsigned(33 downto 0);
    variable nt_v, nb_v : signed(14 downto 0);
    variable vis   : boolean;
  begin
    if rising_edge(clk_i) then
      -- A: depth sum and bounds, accumulated
      if cap_d(0) = '1' then
        zs_a <= resize(vz(2), 18);
      elsif cap_d(1) = '1' or cap_d(2) = '1' then
        zs_a <= zs_a + resize(vz(2), 18);
      end if;
      if cap_d(0) = '1' or ((cap_d(1) = '1' or cap_d(2) = '1') and vx(2) < xmin_a) then
        xmin_a <= vx(2);
      end if;
      if cap_d(0) = '1' or ((cap_d(1) = '1' or cap_d(2) = '1') and vx(2) > xmax_a) then
        xmax_a <= vx(2);
      end if;
      if cap_d(0) = '1' or ((cap_d(1) = '1' or cap_d(2) = '1') and vy(2) < ymin_a) then
        ymin_a <= vy(2);
      end if;
      if cap_d(0) = '1' or ((cap_d(1) = '1' or cap_d(2) = '1') and vy(2) > ymax_a) then
        ymax_a <= vy(2);
      end if;
      -- B: depth key, lines, x test
      key_b  <= shift_right(to_unsigned(3 * 16#FFFF#, 18) - zs_a, to_integer(obj_i.kshift));
      nt_b   <= resize(f_line(ymin_a), 15);
      nb_b   <= resize(f_line(ymax_a), 15);
      xvis_b <= not (xmax_a <= -8 or resize(xmin_a, 24) > signed(shift_left(resize(obj_i.scr_w, 24), 4)) + 8);
      -- C: order value, y test, y0
      ov := resize(obj_i.base, 34);
      if obj_i.omode = "01" then
        ov := ov + resize(tc, 34);
      elsif obj_i.omode = "10" then
        ov := ov + resize(key_b, 34);
      end if;
      ov_c <= ov;
      nt_v := nt_b;
      nb_v := nb_b;
      vis  := xvis_b;
      if nb_v <= nt_v or nb_v <= 0 or resize(nt_v, 18) >= signed(resize(obj_i.scr_h, 18)) then
        vis := false;
      end if;
      vis_c <= vis;
      if nt_v < 0 then
        y0_c <= (others => '0');
      elsif nt_v > 16#1FFF# then
        y0_c <= (others => '1');
      else
        y0_c <= unsigned(nt_v(12 downto 0));
      end if;
      -- D: the order with the overflow rule
      if ov_c > resize(obj_i.omax, 34) then
        ovf_d <= '1';
        ord_d <= obj_i.omax;
      else
        ovf_d <= '0';
        ord_d <= ov_c(15 downto 0);
      end if;
    end if;
  end process geo_p;

  ---------------------------------------------------------------------------
  -- A: indices and triangles
  ---------------------------------------------------------------------------
  tri_ok  <= tri(0)(16) = '1' and tri(1)(16) = '1' and tri(2)(16) = '1';
  tri_rel <= b_st = B3 or (b_st = B0 and tri_v = '1' and not tri_ok);   -- tri is free after this clock
  fe      <= e_v = '0' or tri_v = '0' or tri_rel;                       -- the front part moves
  -- no triangle before needs the face record
  empty   <= i_v = '0' and d_v = '0' and e_v = '0' and tri_v = '0' and b_st = B0 and b_full = '0'
             and (c_st = C_T5 or c_st = C_T9 or c_st = C_OUT);

  a_p : process(clk_i)
    variable emit : boolean;
    variable byte : natural range 0 to 7;
    variable form : boolean;
    variable load : boolean;
  begin
    if rising_edge(clk_i) then
      ready <= '0';
      emit  := false;
      if fe then
        i_v <= '0';
      end if;
      byte := to_integer(bp);
      case a_st is
        when A_IDLE =>
          if start_i = '1' then
            ixn    <= obj_i.iaddr;
            rem_n  <= obj_i.nidx;
            a_last <= obj_i.nidx = 1;
            bt_v   <= '0';
            fh     <= '0';
            fc     <= 0;
            bp     <= obj_i.iaddr(2 downto 0);
            if obj_i.nidx = 0 then
              a_st <= A_IDLE;
            elsif obj_i.itype = "11" then
              a_st <= A_FACE;
            else
              a_st <= A_RUN;
            end if;
          end if;

        when A_RUN =>
          -- the index ix
          load := bt_v = '0';
          if fe then
            if obj_i.itype = "00" then
              ix   <= ixn;
              ixn  <= ixn + 1;
              emit := true;
            elsif bt_v = '1' then
              emit := true;
              if obj_i.itype = "01" then
                ix <= resize(shift_right(unsigned(bt), 8*byte)(7 downto 0), 32);
                bp <= bp + 1;
                load := bp = 7;
              else
                ix <= resize(shift_right(unsigned(bt), 8*byte)(15 downto 0), 32);
                bp <= bp + 2;
                load := bp = 6;
              end if;
            end if;
          end if;
          -- the next beat
          if load then
            bt_v <= '0';
            if obj_i.itype /= "00" and ix_valid_i = '1' and ready = '0' and not (emit and a_last) then
              ready <= '1';
              bt    <= ix_data_i;
              bt_v  <= '1';
            end if;
          end if;
          if emit then
            i_v <= '1';
            if a_last then
              a_st <= A_IDLE;
            end if;
          end if;

        when A_FACE =>
          -- the first beat of the face record: the three indices
          if empty and ix_valid_i = '1' and ready = '0' then
            ready <= '1';
            fw(63 downto 0) <= ix_data_i;
            fh   <= '0';
            fc   <= 0;
            a_st <= A_F2;
          end if;

        when A_F2 =>
          -- the second beat, and the indices
          if fh = '0' and ix_valid_i = '1' and ready = '0' then
            ready <= '1';
            fw(127 downto 64) <= ix_data_i;
            fh    <= '1';
          end if;
          if fe and fc /= 3 then
            ix  <= resize(shift_right(unsigned(fw(47 downto 0)), 16*fc)(15 downto 0), 32);
            i_v <= '1';
            fc  <= fc + 1;
          end if;
          if fh = '1' and fc = 3 and fe then
            emit := true;
            if a_last then
              a_st <= A_IDLE;
            else
              a_st <= A_FACE;
            end if;
          end if;
      end case;
      if emit then
        rem_n  <= rem_n - 1;
        a_last <= rem_n = 2;
      end if;

      -- the record number and its check, then the triangles of the primitive
      if fe then
        d_r <= ix - resize(obj_i.bias, 32);
        d_v <= i_v;
        e_r <= to_sl(d_r < nlim) & d_r(15 downto 0);
        e_v <= d_v;
      end if;
      if tri_rel then
        tri_v <= '0';
      end if;
      if e_v = '1' and fe then
        form := nc = 2;
        if obj_i.itype = "11" or obj_i.prim = "00" then
          tri(nc) <= e_r;
          if nc = 2 then
            nc <= 0;
          else
            nc <= nc + 1;
          end if;
        else
          if nc /= 2 then
            nc <= nc + 1;
          end if;
          if nc = 0 then
            first <= e_r;
          end if;
          if obj_i.prim = "01" then
            if par = '0' then
              tri(0) <= pa;
              tri(1) <= pb;
            else
              tri(0) <= pb;
              tri(1) <= pa;
            end if;
            par <= par xor to_sl(form);
          else
            tri(0) <= first;
            tri(1) <= pb;
          end if;
          tri(2) <= e_r;
          pa <= pb;
          pb <= e_r;
        end if;
        tri_v <= to_sl(form);
      end if;
      if start_i = '1' and a_st = A_IDLE then
        nc  <= 0;
        par <= '0';
      end if;
      if rst_i = '1' then
        a_st  <= A_IDLE;
        i_v   <= '0';
        d_v   <= '0';
        e_v   <= '0';
        tri_v <= '0';
      end if;
    end if;
  end process a_p;

  ---------------------------------------------------------------------------
  -- B: the vertices
  ---------------------------------------------------------------------------
  -- in the next clock, the vertex registers may shift
  c_go <= b_full = '0' and (c_st = C_T5 or (c_st = C_T6 and wt = C_DET_CLKS - 1) or c_st = C_T8 or c_st = C_T9
                            or c_st = C_OUT);

  cap <= to_sl(b_st = B4) & to_sl(b_st = B3) & to_sl(b_st = B2);

  b_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      -- the records of the triangle are in the vertex store (the write was at least one clock before)
      for i in 0 to 2 loop
        av_r(i) <= not vs_open_i or to_sl(resize(tri(i)(15 downto 0), 17) < resize(vs_n_i, 17));
      end loop;
      st_face    <= '0';
      st_idx_bad <= '0';
      case b_st is
        when B0 =>
          ra <= resize(tri(0)(15 downto 0), G_VSTORE_LOG2) + vs_base_i;
          if tri_v = '1' then
            st_face <= '1';
            if tri_ok then
              b_st <= B1;
            else
              st_idx_bad <= '1';
              t          <= t + 1;
            end if;
          end if;
        when B1 =>
          -- G_FCHASE: tri is stable from B0 on, thus av_r belongs to it
          if c_go and (not G_FCHASE or av_r = "111") then
            ra   <= resize(tri(1)(15 downto 0), G_VSTORE_LOG2) + vs_base_i;
            b_st <= B2;
          end if;
        when B2 =>
          ra   <= resize(tri(2)(15 downto 0), G_VSTORE_LOG2) + vs_base_i;
          b_st <= B3;
        when B3 =>
          for i in 0 to 2 loop
            rc(i) <= tri(i)(15 downto 0);
          end loop;
          tc   <= t;
          t    <= t + 1;
          b_st <= B4;
        when B4 =>
          b_st <= B0;
      end case;
      -- the vertex registers shift
      if cap /= "000" then
        if G_PACK_FLAT then flat_ok <= flat_ok(1 to 2) & rq(MW-1); end if;
        for i in 0 to 1 loop
          vok(i) <= vok(i+1);
          vx(i)  <= vx(i+1);
          vy(i)  <= vy(i+1);
          vz(i)  <= vz(i+1);
          vcf(i) <= vcf(i+1);
          vcb(i) <= vcb(i+1);
        end loop;
        vok(2) <= rq(SW-1);
        vx(2)  <= signed(rq(SW-2 downto SW-19));
        vy(2)  <= signed(rq(SW-20 downto SW-37));
        vz(2)  <= unsigned(rq(SW-38 downto SW-53));
        vcf(2) <= rq(2*CW-1 downto CW);
        vcb(2) <= rq(CW-1 downto 0);
      end if;
      if G_VALPHA and cap(2) = '1' then
        provoking_alpha <= unsigned(rq(AW-1 downto AW-8));
      end if;
      cap_d <= cap;
      -- outcodes of the vertices 0 and 1
      if cap_d(0) = '1' then
        oc_a <= oc_n;
        ca_a <= ca_n;
      elsif cap_d(1) = '1' then
        oc_a <= oc_a and oc_n;
        ca_a <= ca_a and ca_n;
      end if;
      if start_i = '1' and a_st = A_IDLE then
        t <= (others => '0');
      end if;
      if rst_i = '1' then
        b_st  <= B0;
        cap_d <= (others => '0');
      end if;
    end if;
  end process b_p;

  -- outcodes of the vertex at 2: the view, and with G_CLIPX the clip code of an invalid vertex
  oc_p : process(all)
    variable w : std_logic_vector(3 downto 0);
  begin
    w    := (others => '0');
    w(0) := to_sl(resize(vx(2), 19) < lo_x);
    w(1) := to_sl(resize(vx(2), 19) > hi_x);
    w(2) := to_sl(resize(vy(2), 19) < lo_y);
    w(3) := to_sl(resize(vy(2), 19) > hi_y);
    oc_n <= w;
    ca_n <= (others => '0');
    if G_CLIPX then
      ca_n <= '0' & w & "00";
      if vok(2) = '0' then
        ca_n <= std_logic_vector(vy(2)(14 downto 8));
      end if;
    end if;
  end process oc_p;

  ---------------------------------------------------------------------------
  -- C: the rules
  ---------------------------------------------------------------------------
  proc : process(clk_i)
    variable ofs   : unsigned(32 downto 0);
    variable fr    : boolean;
    variable cull  : boolean;
    variable vis   : boolean;
    variable g     : std_logic;
    variable fl    : std_logic_vector(7 downto 0);
    variable a8    : unsigned(7 downto 0);
  begin
    if rising_edge(clk_i) then
      l_start    <= '0';
      st_clip    <= '0';
      st_outside <= '0';
      st_cull    <= '0';
      st_oovf    <= '0';
      if cap(2) = '1' then
        b_full <= '1';
      end if;

      case c_st is
        when C_T5 =>
          -- the differences go into the determinant pipeline (det_p)
          anchor_ok <= flat_ok = "111" and flat_fits(vx(0),16) and flat_fits(vy(0),16);
          dx1 <= resize(vx(1), 19) - resize(vx(0), 19);
          dy2 <= resize(vy(2), 19) - resize(vy(0), 19);
          dx2 <= resize(vx(2), 19) - resize(vx(0), 19);
          dy1 <= resize(vy(1), 19) - resize(vy(0), 19);
          wt  <= 0;
          if G_ALPHA_TEST then
            alpha_reject <= obj_i.alpha_test = '1'
                            and not alpha_pass(obj_i.alpha_func, triangle_alpha, obj_i.alpha_ref);
          end if;
          oc_r <= oc_a and oc_n;
          if b_full = '1' then
            if G_CLIPX and obj_i.clip = '1' and vok /= "111" and clip_ready_i = '0' then
              null;
            elsif vok /= "111" then
              if G_CLIPX and obj_i.clip = '1' then
                if (ca_a and ca_n) /= "0000000" then
                  st_outside <= '1';
                else
                  st_clip <= '1';
                  clip_tri_o <= tc;
                end if;
              else
                st_clip <= '1';
              end if;
              b_full <= '0';
            else
              b_full <= '0';
              c_st   <= C_T6;
            end if;
          end if;

        when C_T6 =>
          -- the view bits of C_T5, then wait for det
          if oc_r /= "0000" then
            st_outside <= '1';
            c_st       <= C_T5;
          elsif wt = C_DET_CLKS - 1 then
            c_st <= C_T8;
          else
            wt <= wt + 1;
          end if;

        when C_T8 =>
          if obj_i.flags(C_XF_CW) = '1' then
            fr := det_gt;
          else
            fr := det_lt;
          end if;
          if fr then
            cull := obj_i.flags(C_XF_CULL_F) = '1';
          else
            cull := obj_i.flags(C_XF_CULL_B) = '1';
          end if;
          if cull then
            st_cull <= '1';
            c_st    <= C_T5;
          elsif G_ALPHA_TEST and alpha_reject then
            c_st <= C_T5;
          else
            side <= '0';
            if obj_i.flags(C_XF_TWO) = '1' and not fr then
              side <= '1';
            end if;
            if obj_i.itype = "11" then
              -- the light reads the second beat of the face record (nx, ny, color): wait for it. The
              -- indices come from the first beat, thus with slow reads the triangle can be here first.
              -- A loads no other face record before C_T9 (empty), thus fh belongs to this triangle.
              if fh = '1' then
                l_start <= '1';
                c_st    <= C_TL;
              end if;
            else
              for i in 0 to 2 loop
                if two_banks and obj_i.flags(C_XF_TWO) = '1' and not fr then
                  col(i) <= vcb(i);
                else
                  col(i) <= vcf(i);
                end if;
              end loop;
              c_st <= C_T9;
            end if;
          end if;

        when C_TL =>
          if l_done_i = '1' then
            for i in 0 to 2 loop
              if side = '1' then
                col(i) <= l_back_i;
              else
                col(i) <= l_front_i;
              end if;
            end loop;
            c_st <= C_T9;
          end if;

        when C_T9 =>
          -- Gouraud flag, order, screen test (sgpu_tri_visible) and the ITRI unit; the vertex values of
          -- geo_p are ready
          g := '0';
          if obj_i.itype /= "11" and obj_i.ef(C_XF_E_G) = '1' and not (col(0) = col(1) and col(0) = col(2)) then
            g := '1';
          end if;
          st_oovf <= ovf_d;
          vis := vis_c;
          if not det_gt and not det_lt then
            vis := false;
          end if;
          if not vis then
            st_outside <= '1';
            c_st       <= C_T5;
          else
            c_st <= C_OUT;
          end if;
          ofs := resize(obj_i.rebase, 33);
          if two_banks and side = '1' then
            ofs := ofs + resize(obj_i.nrec, 33);
          end if;
          fl := (others => '0');
          if obj_i.ef(C_XF_E_Z) = '1' then
            fl(1) := '1';                  -- SGPU_F_Z (bit 17)
            fl(3) := obj_i.ef(C_XF_E_ZW);  -- SGPU_F_ZW (bit 19)
            if G_ZFUNC then fl(7 downto 5) := obj_i.zfunc; end if;
          end if;
          fl(2) := g;                      -- SGPU_F_G (bit 18)
          fl(0) := obj_i.raster;           -- SGPU_F_R (bit 16): the raster unit follows (sgpu_xf_seq)
          a8 := f_xf_a(obj_i.am, triangle_alpha);
          it(31 downto 24)  <= x"05";
          -- Reserve the exact output length before the histogram pass.
          if G_PACK_FLAT and g = '0' and fl(1) = '1' and anchor_ok and
             flat_fits(dx1,10) and flat_fits(dy1,10) and flat_fits(dx2,10) and flat_fits(dy2,10) then
            it(31 downto 24) <= C_OP_IFLAT;
          end if;
          it(23 downto 16)  <= fl;
          it(15 downto 13)  <= std_logic_vector(obj_i.bank);
          it(12 downto 0)   <= std_logic_vector(y0_c);
          it(63 downto 48)  <= std_logic_vector(ord_d);
          it(47 downto 32)  <= std_logic_vector(resize(ofs, 16) + rc(0));
          it(95 downto 88)  <= std_logic_vector(a8);
          it(87 downto 64)  <= col(2);
          it(127 downto 112) <= std_logic_vector(resize(ofs, 16) + rc(2));
          it(111 downto 96) <= std_logic_vector(resize(ofs, 16) + rc(1));

        when C_OUT =>
          if it_ready_i = '1' then
            c_st <= C_T5;
          end if;
      end case;

      -- one clock more than the last triangle: the counter pulses
      busy_d <= to_sl(not (a_st = A_IDLE and i_v = '0' and d_v = '0' and e_v = '0' and tri_v = '0' and b_st = B0
                           and b_full = '0' and c_st = C_T5));

      if rst_i = '1' then
        c_st   <= C_T5;
        b_full <= '0';
        busy_d <= '0';
      end if;
    end if;
  end process proc;

  -- pragma translate_off
  -- the pipelines give the values of the direct computation (simulation check)
  chk_p : process(clk_i)
    variable zs    : unsigned(17 downto 0);
    variable key   : unsigned(17 downto 0);
    variable ov    : unsigned(33 downto 0);
    variable nt_v, nb_v : signed(14 downto 0);
    variable vis   : boolean;
    variable o16   : unsigned(15 downto 0);
    variable ovf   : std_logic;
    variable xmin, xmax, ymin, ymax : signed(17 downto 0);
    variable d     : signed(38 downto 0);
  begin
    if rising_edge(clk_i) then
      if c_st = C_T5 and b_full = '1' then
        sx <= vx; sy <= vy; sz <= vz; stc <= tc;
      end if;
      if c_st = C_T8 then
        d := resize((resize(sx(1), 19) - resize(sx(0), 19)) * (resize(sy(2), 19) - resize(sy(0), 19)), 39)
             - resize((resize(sx(2), 19) - resize(sx(0), 19)) * (resize(sy(1), 19) - resize(sy(0), 19)), 39);
        assert d = det and det_gt = (d > 0) and det_lt = (d < 0) report "sgpu_xf_fpass: det pipeline" severity failure;
      end if;
      if c_st = C_T9 then
        zs  := resize(sz(0), 18) + resize(sz(1), 18) + resize(sz(2), 18);
        key := shift_right(to_unsigned(3 * 16#FFFF#, 18) - zs, to_integer(obj_i.kshift));
        ov  := resize(obj_i.base, 34);
        if obj_i.omode = "01" then
          ov := ov + resize(stc, 34);
        elsif obj_i.omode = "10" then
          ov := ov + resize(key, 34);
        end if;
        if ov > resize(obj_i.omax, 34) then
          ovf := '1';
          o16 := obj_i.omax;
        else
          ovf := '0';
          o16 := ov(15 downto 0);
        end if;
        xmin := sx(0); xmax := sx(0); ymin := sy(0); ymax := sy(0);
        for i in 1 to 2 loop
          if sx(i) < xmin then xmin := sx(i); end if;
          if sx(i) > xmax then xmax := sx(i); end if;
          if sy(i) < ymin then ymin := sy(i); end if;
          if sy(i) > ymax then ymax := sy(i); end if;
        end loop;
        nt_v := resize(f_line(ymin), 15);
        nb_v := resize(f_line(ymax), 15);
        vis  := true;
        if xmax <= -8 or resize(xmin, 24) > signed(shift_left(resize(obj_i.scr_w, 24), 4)) + 8 then
          vis := false;
        end if;
        if nb_v <= nt_v or nb_v <= 0 or resize(nt_v, 18) >= signed(resize(obj_i.scr_h, 18)) then
          vis := false;
        end if;
        assert ovf = ovf_d and o16 = ord_d and vis = vis_c
          report "sgpu_xf_fpass: vertex value pipeline" severity failure;
      end if;
    end if;
  end process chk_p;
  -- pragma translate_on

  busy_o     <= '0' when a_st = A_IDLE and i_v = '0' and d_v = '0' and e_v = '0' and tri_v = '0' and b_st = B0
                         and b_full = '0' and c_st = C_T5 and busy_d = '0' else '1';
  ix_ready_o <= ready;
  l_start_o  <= l_start;
  l_en_o     <= obj_i.flags(C_XF_LIGHT_F);
  l_n_o      <= fw(63 downto 48) & fw(95 downto 80) & fw(79 downto 64);   -- nz (w1 31:16), ny, nx (w2)
  l_cv_o     <= fw(127 downto 96);
  it_valid_o <= '1' when c_st = C_OUT else '0';
  it_o       <= it;
  st_face_o    <= st_face;
  st_idx_bad_o <= st_idx_bad;
  st_clip_o    <= st_clip;
  st_outside_o <= st_outside;
  st_cull_o    <= st_cull;
  st_oovf_o    <= st_oovf;

end architecture rtl;
