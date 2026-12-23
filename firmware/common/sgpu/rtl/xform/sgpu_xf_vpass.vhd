-------------------------------------------------------------------------------
-- Title      : V-pass of the transform and light unit (G_HW_XFORM)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_vpass.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Transform, projection and (through sgpu_xf_light) light of one vertex
--   record: sgpu_xf_vertex and sgpu_xf_vertex_p16 of sw/libsgpu/sgpu_xf.c,
--   bit-exact (doc/GL_PROFILE.md section 5.3).
--     M  the input coordinates saturated to G_COORD_W bits, then the
--        12 products m_ij q_j of the 16.16 matrix (64 bits each, G_MULS of
--        1, 3 or 12 in each clock), the exact floor of the row sums / 2^16
--        and the saturation to 48 bits (+-2^47).
--     P  the checks w <= 0, z < -w, |x| or |y| > 2^13 w (invalid vertex,
--        reasons 1 .. 3), z = min(z, w) (far clamp), the 24-bit mantissa m
--        of w and the same shift of x, y, z, r = floor(2^47 / m) in
--        sgpu_div_r4g (13 radix-4 steps), then with one 40 x 33 multiplier
--        sx = ox + (xs r + 2^42) >> 43, sy, zn = (zs r + 2^16) >> 17
--        (saturated to +-2^30), the range check of sx, sy (reason 3) and
--        d = dz0 + (dzs zn + 2^29) >> 30 (saturated to dmin .. dmax).
--     L  at the start of the record the light unit gets the normal and the
--        color (PNC32 with the flag LIGHT_V), or the color only (light off,
--        P16: the color of descriptor word 31). It runs in parallel to M
--        and P.
--   The output is the OUT16 record (x, y, z, premultiplied front color)
--   and the back color, or {0x80000000, reason, 0, 0} for an invalid
--   vertex, with the counters of the record. Without G_VPIPE one record at
--   a time: about 12 / G_MULS + 40 clocks for each vertex.
--   G_VPIPE: the stages work on different vertices: A (M), B (the checks and
--   the shifts), D (the division), C (sx, sy, zn) and E (the depth, the
--   record). The checks of the next vertex run during the division, thus a
--   vertex takes 14 clocks (the start and 13 steps of the division; with fog
--   15: the matrix stage with G_MULS = 3).
--   G_LPIPE (with G_VPIPE): the stages do not wait for the light; the
--   colors of the vertices come in order, a FIFO of 16 entries holds them up
--   to the output.
--   Timing (150 MHz on the XC7Z020-1): the matrix products go through two
--   adder stages (the sum of three lanes) before the row accumulator, and
--   the accumulator adds the low and the high 33 bits in two clocks (S_MATW
--   waits G_LAT + 3 clocks); the projection products get the
--   rounding constant in one stage and the offset or the saturation in the
--   next; the checks of P (S_P0) and of the depth range (S_DZW) are flags
--   that the next state (S_P0B, S_DZC) uses.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.sgpu_xf_pkg.all;
use work.sgpu_xf_fogtab_pkg.all;

entity sgpu_xf_vpass is
  generic (
    G_COORD_W : positive := 32;     -- 25 or 32
    G_MULS    : positive := 3;      -- 1, 3 or 12 matrix products in each clock
    G_SHARE_MUL : boolean := false;
    G_LAT     : positive := 3;      -- latency of the multipliers
    G_VPIPE   : boolean := false;
    G_LPIPE   : boolean := false;   -- the light of a vertex overlaps the light of the one before (needs G_VPIPE)
    G_VALPHA  : boolean := false;
    G_CLIPX   : boolean := false;
    G_LIGHT_FULL : boolean := false;
    G_FOG     : boolean := false;       -- the fog row (SGPU_XF_D0_FOG) and the fog factor
    G_FOG_EXP : boolean := false        -- GL_EXP and GL_EXP2 by the fog table (SGPU_XF_D0_FOGM, one more clock)
    );
  port (
    clk_i       : in  std_logic;
    rst_i       : in  std_logic;
    obj_i       : in  xf_obj_t;
    -- the matrix (descriptor words 4 + 4 row + column), written before the first record
    mw_we_i     : in  std_logic_vector(0 to 3) := (others => '0');
    mw_row_i    : in  unsigned(1 downto 0) := (others => '0');
    mw_d_i      : in  xf_w32_arr(0 to 3) := (others => (others => '0'));
    -- record (PNC32: words 0 .. 7; P16: words 0 .. 3), word k in bits 32 k + 31 .. 32 k
    in_valid_i  : in  std_logic;
    in_rec_i    : in  std_logic_vector(255 downto 0);
    in_ready_o  : out std_logic;
    -- light unit
    l_start_o   : out std_logic;
    l_en_o      : out std_logic;
    l_n_o       : out std_logic_vector(47 downto 0);
    l_cv_o      : out std_logic_vector(31 downto 0);
    l_p_o       : out std_logic_vector(95 downto 0) := (others => '0');   -- position (G_LIGHT_FULL)
    l_fog_o     : out std_logic := '0';       -- G_FOG: the vertex is fogged (with l_start_o)
    fog_v_o     : out std_logic := '0';       -- G_FOG: the fog factor of the vertex (one clock, in the order)
    fog_f_o     : out unsigned(8 downto 0) := (others => '0');
    l_ready_i   : in  std_logic := '1';           -- G_LPIPE: a start is possible
    l_done_i    : in  std_logic;
    l_front_i   : in  std_logic_vector(23 downto 0);
    l_back_i    : in  std_logic_vector(23 downto 0);
    -- OUT16 record
    out_valid_o : out std_logic;
    out_ready_i : in  std_logic;
    out_x_o     : out std_logic_vector(31 downto 0);
    out_y_o     : out std_logic_vector(31 downto 0);
    out_z_o     : out std_logic_vector(31 downto 0);
    out_cf_o    : out std_logic_vector(23 downto 0);
    out_cb_o    : out std_logic_vector(23 downto 0);
    out_bad_o   : out std_logic;
    -- counters of the record (valid with out_valid_o)
    st_ovf_in_o  : out unsigned(1 downto 0);
    st_ovf_mat_o : out unsigned(2 downto 0);
    st_why_o     : out unsigned(1 downto 0);  -- 0 valid, 1 w, 2 near, 3 guard
    st_far_o     : out std_logic;
    out_alpha_o  : out unsigned(7 downto 0) := (others => '0');
    busy_o       : out std_logic := '0'
    );
end entity sgpu_xf_vpass;

architecture rtl of sgpu_xf_vpass is

  constant M      : positive := G_MULS;
  constant STEPS  : positive := 12 / G_MULS;
  -- G_FOG: 15 products (the fog row is row 4), the steps of a fogged vertex
  constant STEPS_F : positive := (15 + G_MULS - 1) / G_MULS;
  constant VMIN   : integer  := -4096 * 16;
  constant VMAX   : integer  := 8192 * 16 - 1;

  type matrix_state_t is (A_IDLE, S_MAT, S_MATW, S_SAT, A_OUT);
  type divide_state_t is (B_IDLE, S_P0, S_P0B, S_P1, S_D0, S_D1, S_D2);
  type project_state_t is (C_IDLE, S_X, S_XW);
  type depth_state_t is (E_IDLE, S_DZ, S_DZW, S_DZC, S_FIN, S_OUT);
  -- clocks from the last product of the multipliers to the accumulator: two adder stages, then the low and
  -- the high half of the accumulator
  constant C_ACC  : natural  := 3;
  -- lane groups: three lanes add into the same row (G_MULS 3 or 12), or one lane (G_MULS 1)
  constant NG     : positive := (G_MULS + 2) / 3;
  signal st_a : matrix_state_t := A_IDLE;
  signal st_b : divide_state_t := B_IDLE;
  signal st_c : project_state_t := C_IDLE;
  signal st_e : depth_state_t := E_IDLE;
  attribute fsm_encoding : string;
  attribute fsm_encoding of st_a, st_b, st_c, st_e : signal is "one_hot";

  type q_arr is array (0 to 2) of signed(G_COORD_W-1 downto 0);
  type h_arr is array (0 to 4) of unsigned(32 downto 0);   -- a half of a row accumulator (row 4: fog)
  type hc_arr is array (0 to 3) of signed(47 downto 0);
  type a_arr is array (0 to M-1) of signed(31 downto 0);
  type a_arr3 is array (0 to 2) of signed(31 downto 0);
  type b_arr is array (0 to M-1) of signed(G_COORD_W-1 downto 0);
  type p_arr is array (0 to M-1) of signed(G_COORD_W+31 downto 0);
  type t_arr is array (0 to M-1) of std_logic_vector(3 downto 0);

  signal q      : q_arr := (others => (others => '0'));
  signal acc_lo, acc_hi : h_arr := (others => (others => '0'));   -- row i: acc_hi(i) & acc_lo(i)
  signal w_pos_b : std_logic := '0';                   -- hc_b(3) > 0
  signal hc, hc_b : hc_arr := (others => (others => '0'));
  signal hc3n_b : signed(48 downto 0) := (others => '0');   -- -hc_b(3), no overflow (the clip bound of G_CLIPX)
  signal m_step, x_step : natural range 0 to 15 := 0;
  signal wait_c : natural range 0 to G_LAT+C_ACC := 0;
  -- adder stages of the matrix products
  type g_arr is array (0 to NG-1) of signed(65 downto 0);
  signal s01, s2, gs : g_arr := (others => (others => '0'));
  signal a1_v, a2_v : std_logic := '0';
  signal a1_tag, a2_tag : std_logic_vector(3 downto 0) := (others => '0');
  signal a3_v   : std_logic := '0';
  type g33_arr is array (0 to NG-1) of unsigned(32 downto 0);
  type gr_arr is array (0 to NG-1) of natural range 0 to 4;
  signal a3_hi  : g33_arr := (others => (others => '0'));
  signal a3_c   : std_logic_vector(0 to NG-1) := (others => '0');
  signal a3_rr  : gr_arr := (others => 0);
  -- flags of S_P0, shift of S_P1 to S_D2, flags of S_DZW
  signal f_w0, f_near, f_far : boolean := false;
  signal f_gxh, f_gxl, f_gyh, f_gyl : boolean := false;   -- guard band: x > g, x < -g, y > g, y < -g
  signal sh     : natural range 0 to 47 := 0;         -- 47 - bl (47: an invalid vertex): the result of the shifter is (value << sh) >> 23
  signal sh_in  : signed(47 downto 0);
  signal sh_out : signed(39 downto 0);
  signal d_lo, d_hi : boolean := false;

  signal m_v    : std_logic := '0';
  signal m_tag  : std_logic_vector(3 downto 0) := (others => '0');
  signal m_a    : a_arr := (others => (others => '0'));
  signal m_b    : b_arr := (others => (others => '0'));
  signal r_v    : std_logic_vector(0 to M-1);
  signal r_tag  : t_arr;
  signal r_p    : p_arr;

  -- projection
  signal bl     : natural range 0 to 48 := 0;
  signal zc     : signed(47 downto 0) := (others => '0');
  signal xs, ys, zs : signed(39 downto 0) := (others => '0');
  signal mw     : unsigned(23 downto 0) := (others => '0');
  signal d_start : std_logic := '0';
  signal d_q    : std_logic_vector(25 downto 0);
  -- the division D: d_t clocks up to its end, d_rdy: its vertex waits for the projection C
  constant C_DIV : positive := 14;                    -- the start and 13 steps
  signal d_t    : natural range 0 to C_DIV := 0;
  signal d_rdy  : std_logic := '0';
  signal d_go, d_give, a_give : std_logic;
  signal xs_c, ys_c, zs_c : signed(39 downto 0) := (others => '0');
  signal rcp_c : signed(32 downto 0) := (others => '0');
  signal x_v    : std_logic := '0';
  signal x_tag  : std_logic_vector(1 downto 0) := (others => '0');
  signal x_a    : signed(39 downto 0) := (others => '0');
  signal x_b    : signed(32 downto 0) := (others => '0');
  signal xr_v   : std_logic;
  signal xr_tag : std_logic_vector(1 downto 0);
  signal xr_p   : signed(72 downto 0);
  signal x1_v   : std_logic := '0';
  signal x1_tag : std_logic_vector(1 downto 0) := (others => '0');
  signal x1_p   : signed(72 downto 0) := (others => '0');
  signal sx, sy : signed(63 downto 0) := (others => '0');
  signal zn     : signed(31 downto 0) := (others => '0');
  signal dz     : signed(63 downto 0) := (others => '0');
  signal got    : std_logic_vector(3 downto 0) := (others => '0');

  signal l_have : std_logic := '0';
  signal cf, cb : std_logic_vector(23 downto 0) := (others => '0');
  type cfifo_t is array (0 to 15) of std_logic_vector(47 downto 0);
  signal c_mem  : cfifo_t := (others => (others => '0'));       -- G_LPIPE: the colors (at most 9 vertices)
  signal c_wp, c_rp : unsigned(3 downto 0) := (others => '0');
  -- G_LPIPE: the queue of the records that wait for their color (4 records; thus A to E work on the next vertices
  -- while the light is late): x 84:67, y 66:49, z 48:17, why 16:14, far 13, alpha 12:5, ovf_mat 4:2, ovf_in 1:0. With
  -- why /= 0 the field y has the clip code (14:8 of the word y)
  type pq_t is array (0 to 3) of std_logic_vector(84 downto 0);
  signal pq     : pq_t := (others => (others => '0'));
  attribute ram_style : string;
  attribute ram_style of pq : signal is "distributed";
  signal pq_wp, pq_rp : unsigned(1 downto 0) := (others => '0');
  signal pq_n   : natural range 0 to 4 := 0;
  signal pq_q   : std_logic_vector(84 downto 0);
  signal pq_v   : std_logic := '0';                     -- the head and its color are there (two clocks after a take)
  signal c_q    : std_logic_vector(47 downto 0);
  signal ovf_in : unsigned(1 downto 0) := (others => '0');
  signal ovf_mat : unsigned(2 downto 0) := (others => '0');
  type vertex_meta_t is record
    cf, cb : std_logic_vector(23 downto 0);
    alpha : unsigned(7 downto 0);
    ovf_in : unsigned(1 downto 0);
    ovf_mat : unsigned(2 downto 0);
  end record;
  signal meta_a, meta_b, meta_d, meta_c, meta_e : vertex_meta_t;
  signal va : unsigned(7 downto 0) := (others => '0');
  signal why_b : unsigned(2 downto 0) := (others => '0');
  signal far_b : std_logic := '0';
  signal why_d, why_c, why : unsigned(2 downto 0) := (others => '0');      -- why, far, clip_e: the stage E
  signal clip_b, clip_d, clip_c, clip_e : std_logic_vector(6 downto 0) := (others => '0');
  signal far_d, far_c, far : std_logic := '0';
  signal o_x, o_y, o_z : std_logic_vector(31 downto 0) := (others => '0');
  signal l_start : std_logic := '0';
  signal l_en   : std_logic := '0';
  signal l_n : std_logic_vector(47 downto 0) := (others => '0');
  signal l_cv   : std_logic_vector(31 downto 0) := (others => '0');
  signal input_ready, busy_x : std_logic;               -- busy_x: a vertex in B, D, C or E
  signal a3_first : std_logic_vector(0 to NG-1) := (others => '0');
  type col_t is array (0 to 3) of signed(31 downto 0);
  type rows_t is array (0 to 2) of col_t;
  signal mt     : col_t := (others => (others => '0'));
  attribute ram_style of mt : signal is "distributed";
  attribute ram_style of c_mem : signal is "distributed";
  signal m_col  : a_arr3;                             -- column c at row m_step (G_MULS = 3)
  signal m_rows : rows_t;                             -- all rows (G_MULS 1 or 12)
  signal restart_wait : natural range 0 to G_LAT+C_ACC+1 := 0;
  -- G_FOG
  signal fog_on : std_logic := '0';                   -- the vertex in M is fogged
  signal hc_f   : signed(47 downto 0) := (others => '0');   -- eye z
  signal fz     : std_logic_vector(0 to 6) := (others => '0');
  signal fz_a   : unsigned(47 downto 0) := (others => '0');
  signal fz_d   : unsigned(23 downto 0) := (others => '0');
  signal fz_p1, fz_p2 : unsigned(40 downto 0) := (others => '0');
  signal fz_t   : unsigned(40 downto 0) := (others => '0');
  -- G_FOG_EXP: the fog table (one RAMB18, read with a register), the f of GL_LINEAR and the mode beside it
  signal fog_rom : fogtab_t := C_FOG_TAB;
  attribute rom_style : string;
  attribute rom_style of fog_rom : signal is "block";
  signal fz_q   : std_logic_vector(17 downto 0) := (others => '0');
  signal fz_lin : signed(42 downto 0) := (others => '0');       -- a - t, clamped in the next clock
  signal fz_m   : unsigned(1 downto 0) := (others => '0');

  -- the translation (column 3) of row r: the matrix, or the fog row
  function f_tr(mt_v : col_t; o : xf_obj_t; r : natural) return signed is
  begin
    if r = 4 then
      return signed(o.fog_row(3));
    end if;
    return mt_v(r mod 4);
  end function f_tr;

  function f_bitlen(v : signed(47 downto 0)) return natural is
  begin
    for i in 46 downto 0 loop
      if v(i) = '1' then
        return i + 1;
      end if;
    end loop;
    return 0;
  end function f_bitlen;

  function f_clip_shift(size : unsigned(31 downto 0); round_up : boolean) return integer is
    variable result : integer range -1 to 16 := -1;
  begin
    if round_up then
      for i in 0 to 16 loop
        if resize(size, 33) <= shift_left(to_unsigned(1, 33), 16+i) then
          return i;
        end if;
      end loop;
    else
      for i in 0 to 15 loop
        if size >= shift_left(to_unsigned(1, 32), 16+i) then
          result := i;
        end if;
      end loop;
    end if;
    return result;
  end function f_clip_shift;

begin

  assert not G_LPIPE or G_VPIPE report "sgpu_xf_vpass: G_LPIPE needs G_VPIPE" severity failure;
  assert G_COORD_W = 25 or G_COORD_W = 32 report "sgpu_xf_vpass: G_COORD_W must be 25 or 32" severity failure;
  assert G_MULS = 1 or G_MULS = 3 or G_MULS = 12 report "sgpu_xf_vpass: G_MULS must be 1, 3 or 12" severity failure;

  constant_lanes_g : for l in boolean'pos(G_SHARE_MUL and not G_VPIPE) to M-1 generate
    mul : entity work.sgpu_xf_mul
      generic map (G_A => 32, G_B => G_COORD_W, G_TAG => 4, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => m_v, tag_i => m_tag, a_i => m_a(l), b_i => m_b(l),
                v_o => r_v(l), tag_o => r_tag(l), p_o => r_p(l));
  end generate constant_lanes_g;

  projection_g : if not G_SHARE_MUL or G_VPIPE generate
    xmul : entity work.sgpu_xf_mul
      generic map (G_A => 40, G_B => 33, G_TAG => 2, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => x_v, tag_i => x_tag, a_i => x_a, b_i => x_b,
                v_o => xr_v, tag_o => xr_tag, p_o => xr_p);
  else generate
    signal mul_a : signed(39 downto 0);
    signal mul_b : signed(32 downto 0);
    signal tag, result_tag : std_logic_vector(4 downto 0);
    signal valid : std_logic;
  begin
    -- Matrix and projection issue in disjoint FSM phases. Carry the phase
    -- through the multiplier so both consumers keep their original latency.
    mul_a <= x_a when x_v = '1' else resize(m_a(0), mul_a'length);
    mul_b <= x_b when x_v = '1' else resize(m_b(0), mul_b'length);
    tag <= "100" & x_tag when x_v = '1' else '0' & m_tag;
    mul : entity work.sgpu_xf_mul
      generic map (G_A => 40, G_B => 33, G_TAG => 5, G_LAT => G_LAT)
      port map (clk_i => clk_i, v_i => m_v or x_v, tag_i => tag, a_i => mul_a, b_i => mul_b,
                v_o => valid, tag_o => result_tag, p_o => xr_p);
    r_v(0) <= valid and not result_tag(4);
    r_tag(0) <= result_tag(3 downto 0);
    r_p(0) <= xr_p(r_p(0)'range);
    xr_v <= valid and result_tag(4);
    xr_tag <= result_tag(1 downto 0);
  end generate projection_g;

  div : entity work.sgpu_div_r4g
    generic map (G_N => 1, G_W => 50, G_QBITS => 26)
    port map (
      clk_i   => clk_i,
      start_i => d_start,
      steps_i => to_unsigned(13, 6),
      neg_i   => "0",
      num_i   => std_logic_vector(shift_left(to_unsigned(1, 50), 47)),
      d1_i    => shift_left(resize(mw, 50), 24),
      busy_o  => open,
      q_o     => d_q);

  -- The descriptor remains stable until all vertices of the job retire.
  -- With pipelining enabled, these registers belong to the receiving stage;
  -- a blocked stage keeps both its arithmetic state and the vertex metadata.
  --   A -> B  with a_give: B is free, or in its last clock (S_D2 reads zc only)
  --   B -> D  with d_go: the values of D (x, y, z, metadata) follow in S_D0 to S_D2, when the vertex before has
  --           left D: d_go comes one clock before the end of its division only if C is free
  --   D -> C  with d_give, C -> E at the end of S_XW
  meta_a <= (cf, cb, va, ovf_in, ovf_mat);
  a_give <= '1' when st_a = A_OUT and (G_LPIPE or l_have = '1') and (st_b = B_IDLE or st_b = S_D2) else '0';
  d_give <= '1' when d_rdy = '1' and st_c = C_IDLE else '0';
  d_go   <= '1' when st_b = S_P1 and ((d_t = 0 and d_rdy = '0') or (d_t <= 1 and st_c = C_IDLE)) else '0';
  pipeline_g : if G_VPIPE generate
    transfer : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if a_give = '1' then
          hc_b <= hc;
          hc3n_b <= -resize(hc(3), 49);
          w_pos_b <= '0';
          if hc(3) > 0 then
            w_pos_b <= '1';
          end if;
          meta_b <= meta_a;
        end if;
        if st_b = S_D0 then
          meta_d <= meta_b;
        end if;
        if d_give = '1' then
          meta_c <= meta_d;
        end if;
        if st_c = S_XW and st_e = E_IDLE then
          meta_e <= meta_c;
        end if;
      end if;
    end process;
  else generate
    hc_b <= hc;
    hc3n_b <= -resize(hc(3), 49);
    w_pos_b <= '1' when hc(3) > 0 else '0';
    meta_b <= meta_a;
    meta_d <= meta_a;
    meta_c <= meta_a;
    meta_e <= meta_a;
  end generate pipeline_g;

  -- the translation column (one read port in each accumulator stage, G_MULS = 3)
  process(clk_i)
  begin
    if rising_edge(clk_i) then
      if mw_we_i(3) = '1' then
        mt(to_integer(mw_row_i)) <= signed(mw_d_i(3));
      end if;
    end if;
  end process;

  -- the matrix columns in LUTRAM (one read port: the row of the step, G_MULS = 3)
  cols_g : for c in 0 to 2 generate
    signal ram : col_t := (others => (others => '0'));
    attribute ram_style of ram : signal is "distributed";
  begin
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if mw_we_i(c) = '1' then
          ram(to_integer(mw_row_i)) <= signed(mw_d_i(c));
        end if;
      end if;
    end process;
    rows_g : if M = 3 generate
      m_col(c)  <= ram(m_step mod 4);
      m_rows(c) <= (others => (others => '0'));
    else generate
      m_col(c)  <= (others => '0');
      m_rows(c) <= ram;
    end generate rows_g;
  end generate cols_g;

  alpha_g : if G_VALPHA generate
    process(clk_i)
    begin
      if rising_edge(clk_i) and l_start = '1' then
        va <= (others => '0');
        if obj_i.valpha = '1' then
          va <= f_xf_vertex_alpha(obj_i, l_en, unsigned(l_cv(31 downto 24)));
        end if;
      end if;
    end process;
  end generate alpha_g;

  proc : process(clk_i)
    variable vlo, vhi : h_arr;
    variable v_pn  : integer range 0 to 5;
    variable t34   : unsigned(33 downto 0);
    variable base_lo, base_hi : unsigned(32 downto 0);
    variable item  : natural;
    variable rr    : natural;
    variable w, x, y, z : signed(47 downto 0);
    variable g     : signed(63 downto 0);
    variable t72   : signed(72 downto 0);
    variable cnt   : unsigned(2 downto 0);
    variable vin   : signed(31 downto 0);
    variable invalid_reason : unsigned(2 downto 0);
    variable fzv   : signed(42 downto 0);
    variable fzl   : unsigned(8 downto 0);
  begin
    if rising_edge(clk_i) then
      m_v     <= '0';
      x_v     <= '0';
      -- G_FOG: the fog factor f = clamp(a - ((min(|e| >> dsh, 2^24 - 1) k) >> sh), 0, 256) of the eye z e
      -- (sgpu_xf_fog_f): 1. |e|, 2. the shift and the saturation, 3., 4. the product, 5. the shift, 6. f.
      -- G_FOG_EXP: 6. a - t, the table entry min(t, 1023) and the mode, 7. f of the mode (the clamp of a - t is
      -- here, timing round 2026-12-22)
      if G_FOG then
        fz(0) <= '0';
        fz(1 to 6) <= fz(0 to 5);
        if hc_f < 0 then
          fz_a <= unsigned(resize(-resize(hc_f, 49), 48));
        else
          fz_a <= unsigned(hc_f);
        end if;
        if shift_right(fz_a, to_integer(obj_i.fog_dsh)) > 16#FFFFFF# then
          fz_d <= (others => '1');
        else
          fz_d <= resize(shift_right(fz_a, to_integer(obj_i.fog_dsh)), 24);
        end if;
        fz_p1 <= fz_d * obj_i.fog_k;
        fz_p2 <= fz_p1;
        fz_t  <= shift_right(fz_p2, to_integer(obj_i.fog_sh));
        fzv := resize(obj_i.fog_a, 43) - signed(resize(fz_t, 43));
        fz_lin <= fzv;
        if G_FOG_EXP then
          fzv := fz_lin;
        end if;
        if fzv < 0 then
          fzl := (others => '0');
        elsif fzv > 256 then
          fzl := to_unsigned(256, 9);
        else
          fzl := unsigned(fzv(8 downto 0));
        end if;
        if not G_FOG_EXP then
          fog_v_o <= fz(5);
          fog_f_o <= fzl;
        else
          fz_m   <= obj_i.fog_mode;
          if fz_t > 1023 then
            fz_q <= fog_rom(1023);
          else
            fz_q <= fog_rom(to_integer(fz_t(9 downto 0)));
          end if;
          fog_v_o <= fz(6);
          case fz_m is
            when "01"   => fog_f_o <= unsigned(fz_q(8 downto 0));
            when "10"   => fog_f_o <= unsigned(fz_q(17 downto 9));
            when others => fog_f_o <= fzl;
          end case;
        end if;
      end if;
      d_start <= '0';
      l_start <= '0';
      v_pn    := pq_n;

      if l_done_i = '1' then
        l_have <= '1';
        cf     <= l_front_i;
        cb     <= l_back_i;
        if G_LPIPE then
          c_mem(to_integer(c_wp)) <= l_front_i & l_back_i;
        end if;
        c_wp <= c_wp + 1;
      end if;

      -- collect the matrix products: 1. two lanes, 2. the third lane (the row sum of a lane group),
      -- 3. the row accumulator
      a1_v   <= r_v(0);
      a1_tag <= r_tag(0);
      for gi in 0 to NG-1 loop
        if M = 1 then
          s01(gi) <= resize(r_p(0), 66);
          s2(gi)  <= (others => '0');
        else
          s01(gi) <= resize(r_p(3*gi), 66) + resize(r_p(3*gi+1), 66);
          s2(gi)  <= resize(r_p(3*gi+2), 66);
        end if;
      end loop;
      a2_v   <= a1_v;
      a2_tag <= a1_tag;
      for gi in 0 to NG-1 loop
        gs(gi) <= s01(gi) + s2(gi);
      end loop;
      -- the row accumulator in two halves of 33 bits: 3. the low half (and its carry), 4. the high half
      a3_v <= '0';
      if a2_v = '1' then
        vlo := acc_lo;
        for gi in 0 to NG-1 loop
          if M = 1 then
            item := to_integer(unsigned(a2_tag));
          else
            item := to_integer(unsigned(a2_tag)) * M + 3*gi;
          end if;
          rr   := item / 3;
          if rr > 4 then   -- G_FOG with G_MULS 12: lanes after product 14
            rr := 4;
          end if;
          -- the first products of a row start with the translation (column 3, 16.16 to 32 fraction bits)
          base_lo := unsigned(f_tr(mt, obj_i, rr)(16 downto 0)) & x"0000";
          if M = 1 and item mod 3 /= 0 then
            base_lo := vlo(rr);
          end if;
          t34  := resize(base_lo, 34) + resize(unsigned(gs(gi)(32 downto 0)), 34);
          a3_first(gi) <= '1' when M /= 1 or item mod 3 = 0 else '0';
          a3_rr(gi) <= rr;
          if item < 15 then
            vlo(rr) := t34(32 downto 0);
            a3_c(gi)  <= t34(33);
            a3_hi(gi) <= unsigned(gs(gi)(65 downto 33));
          else
            a3_first(gi) <= '0';   -- no product: the row 4 stays (base vhi, + 0)
            a3_c(gi)  <= '0';
            a3_hi(gi) <= (others => '0');
          end if;
        end loop;
        acc_lo <= vlo;
        a3_v   <= '1';
      end if;
      if a3_v = '1' then
        vhi := acc_hi;
        for gi in 0 to NG-1 loop
          base_hi := vhi(a3_rr(gi));
          if a3_first(gi) = '1' then
            base_hi := unsigned(resize(f_tr(mt, obj_i, a3_rr(gi))(31 downto 17), 33));
          end if;
          if a3_c(gi) = '1' then
            vhi(a3_rr(gi)) := base_hi + a3_hi(gi) + 1;
          else
            vhi(a3_rr(gi)) := base_hi + a3_hi(gi);
          end if;
        end loop;
        acc_hi <= vhi;
      end if;

      -- collect the projection products: 1. the rounding constant, 2. offset, saturation
      x1_v   <= xr_v;
      x1_tag <= xr_tag;
      case xr_tag is
        when "00" | "01" => x1_p <= xr_p + shift_left(to_signed(1, 73), 42);
        when "10"        => x1_p <= xr_p + shift_left(to_signed(1, 73), 16);
        when others      => x1_p <= xr_p + shift_left(to_signed(1, 73), 29);
      end case;
      if x1_v = '1' then
        case x1_tag is
          when "00" =>
            t72 := x1_p;
            sx  <= resize(obj_i.ox, 64) + resize(shift_right(t72, 43), 64);
            got(0) <= '1';
          when "01" =>
            t72 := x1_p;
            sy  <= resize(obj_i.oy, 64) + resize(shift_right(t72, 43), 64);
            got(1) <= '1';
          when "10" =>
            t72 := shift_right(x1_p, 17);
            if t72 > shift_left(to_signed(1, 73), 30) then
              zn <= to_signed(2**30, 32);
            elsif t72 < -shift_left(to_signed(1, 73), 30) then
              zn <= to_signed(-2**30, 32);
            else
              zn <= resize(t72, 32);
            end if;
            got(2) <= '1';
          when others =>
            t72 := shift_right(x1_p, 30);
            dz  <= signed(resize(obj_i.dz0, 64)) + resize(t72, 64);
            got(3) <= '1';
        end case;
      end if;

      case st_a is
        when A_IDLE =>
          if in_valid_i = '1' and input_ready = '1' then
            -- input saturation
            cnt := (others => '0');
            for j in 0 to 2 loop
              vin := signed(in_rec_i(32*j+31 downto 32*j));
              if G_COORD_W < 32 and vin > 2**(G_COORD_W-1)-1 then
                q(j) <= to_signed(2**(G_COORD_W-1)-1, G_COORD_W);
                cnt  := cnt + 1;
              elsif G_COORD_W < 32 and vin < -2**(G_COORD_W-1) then
                q(j) <= to_signed(-2**(G_COORD_W-1), G_COORD_W);
                cnt  := cnt + 1;
              else
                q(j) <= resize(vin, G_COORD_W);
              end if;
            end loop;
            ovf_in <= cnt(1 downto 0);
            -- light request
            l_start <= '1';
            if G_LIGHT_FULL then
              l_p_o <= in_rec_i(95 downto 0);
            end if;
            if obj_i.rtype = "00" then
              l_en <= obj_i.flags(C_XF_LIGHT_V);
              l_n  <= in_rec_i(32*4+15 downto 32*4) & in_rec_i(32*3+31 downto 32*3);
              l_cv <= in_rec_i(32*5+31 downto 32*5);
            else
              l_en <= '0';
              l_n  <= (others => '0');
              l_cv <= obj_i.color;
            end if;
            l_have <= '0';
            m_step <= 0;
            if G_FOG then
              fog_on <= obj_i.fog;
              l_fog_o <= obj_i.fog;
            end if;
            st_a   <= S_MAT;
          end if;

        when S_MAT =>
          m_v   <= '1';
          m_tag <= std_logic_vector(to_unsigned(m_step, 4));
          for l in 0 to M-1 loop
            item := m_step * M + l;
            if G_FOG and item >= 12 then   -- the fog row (row 4); after product 14 nothing
              if item < 15 then
                m_a(l) <= signed(obj_i.fog_row(item mod 3));
              else
                m_a(l) <= (others => '0');
              end if;
            elsif M = 3 then
              m_a(l) <= m_col(l);
            else
              m_a(l) <= m_rows(item mod 3)(item / 3 mod 4);
            end if;
            m_b(l) <= q(item mod 3);
          end loop;
          if (not G_FOG or fog_on = '0') and m_step + 1 >= STEPS then
            wait_c <= 0;
            st_a   <= S_MATW;
          elsif G_FOG and fog_on = '1' and m_step + 1 >= STEPS_F then
            wait_c <= 0;
            st_a   <= S_MATW;
          else
            m_step <= m_step + 1;
          end if;

        when S_MATW =>
          if wait_c = G_LAT+C_ACC then
            st_a <= S_SAT;
          else
            wait_c <= wait_c + 1;
          end if;

        when S_SAT =>
          cnt := (others => '0');
          for i in 0 to 3 loop
            t72 := resize(shift_right(signed(unsigned'(acc_hi(i) & acc_lo(i))), 16), 73);
            if t72 > shift_left(to_signed(1, 73), 47) - 1 then
              hc(i) <= (47 => '0', others => '1');
              cnt   := cnt + 1;
            elsif t72 < -shift_left(to_signed(1, 73), 47) then
              hc(i) <= (47 => '1', others => '0');
              cnt   := cnt + 1;
            else
              hc(i) <= resize(t72, 48);
            end if;
          end loop;
          ovf_mat <= cnt;
          -- G_FOG: the eye z (no counter), then the fog factor (fz)
          if G_FOG then
            t72 := resize(shift_right(signed(unsigned'(acc_hi(4) & acc_lo(4))), 16), 73);
            if t72 > shift_left(to_signed(1, 73), 47) - 1 then
              hc_f <= (47 => '0', others => '1');
            elsif t72 < -shift_left(to_signed(1, 73), 47) then
              hc_f <= (47 => '1', others => '0');
            else
              hc_f <= resize(t72, 48);
            end if;
            fz(0) <= fog_on;
          end if;
          if G_VPIPE then
            st_a <= A_OUT;
          else
            st_a <= A_IDLE;
            st_b <= S_P0;
          end if;

        when A_OUT =>                      -- (a_give: st_b goes to S_P0 below)
          if a_give = '1' then
            st_a <= A_IDLE;
          end if;
      end case;

      case st_b is
        when B_IDLE =>
          null;
        when S_P0 =>
          -- the checks as flags
          x := hc_b(0); y := hc_b(1); z := hc_b(2); w := hc_b(3);
          g := shift_left(resize(w, 64), 13);
          f_w0    <= w <= 0;
          f_near  <= resize(z, 49) < -resize(w, 49);
          -- guard band: |x| > g or |y| > g (x < -g as x + g < 0)
          f_gxh <= resize(x, 64) > g;
          f_gxl <= resize(x, 64) + g < 0;
          f_gyh <= resize(y, 64) > g;
          f_gyl <= resize(y, 64) + g < 0;
          f_far   <= z > w;
          bl      <= f_bitlen(w);
          st_b    <= S_P0B;

        when S_P0B =>
          far_b <= '0';
          invalid_reason := "000";
          if f_w0 then
            invalid_reason := "001";
          elsif f_near then
            invalid_reason := "010";
          elsif G_CLIPX and obj_i.clip = '1' and f_far then
            invalid_reason := "100";
          elsif f_gxh or f_gxl or f_gyh or f_gyl then
            invalid_reason := "011";
          end if;
          why_b <= invalid_reason;
          if invalid_reason = "000" then
            if f_far then
              zc    <= hc_b(3);
              far_b <= '1';
            else
              zc    <= hc_b(2);
            end if;
          end if;
          -- shift s = bl - 24 (w > 0: bl 1 .. 47)
          sh   <= 47 - bl;
          st_b <= S_P1;

        when S_P1 =>                       -- one shifter: w here, x, y and z while the divider works
          if d_go = '1' then
            mw      <= unsigned(sh_out(23 downto 0));
            d_start <= '1';
            st_b    <= S_D0;
          end if;

        when S_D0 =>                       -- (the clip code is complete)
          xs     <= sh_out;
          why_d  <= why_b;
          far_d  <= far_b;
          clip_d <= clip_b;
          st_b   <= S_D1;

        when S_D1 =>
          ys   <= sh_out;
          st_b <= S_D2;

        when S_D2 =>
          zs   <= sh_out;
          st_b <= B_IDLE;
      end case;
      if a_give = '1' then
        st_b <= S_P0;
      end if;

      -- the division: an invalid vertex does not wait for it, only for its metadata
      if d_t /= 0 then
        d_t <= d_t - 1;
      end if;
      if d_give = '1' then
        d_rdy <= '0';
      end if;
      if d_t = 1 then
        d_rdy <= '1';
      end if;
      if d_go = '1' then
        d_t <= C_DIV;
        if why_b /= "000" then
          d_t <= 2;
        end if;
      end if;

      case st_c is
        when C_IDLE =>
          if d_give = '1' then
            xs_c   <= xs;
            ys_c   <= ys;
            zs_c   <= zs;
            rcp_c  <= signed(resize(unsigned(d_q), 33));
            why_c  <= why_d;
            far_c  <= far_d;
            clip_c <= clip_d;
            x_step <= 0;
            got(2 downto 0) <= "000";
            st_c   <= S_X;
            if why_d /= "000" then
              st_c <= S_XW;
            end if;
          end if;

        when S_X =>
          x_v   <= '1';
          x_tag <= std_logic_vector(to_unsigned(x_step, 2));
          x_b   <= rcp_c;
          case x_step is
            when 0      => x_a <= xs_c;
            when 1      => x_a <= ys_c;
            when others => x_a <= zs_c;
          end case;
          if x_step = 2 then
            st_c <= S_XW;
          else
            x_step <= x_step + 1;
          end if;

        when S_XW =>                       -- to the stage E below
          if st_e = E_IDLE and (got(2 downto 0) = "111" or why_c /= "000") then
            st_c <= C_IDLE;
          end if;
      end case;

      case st_e is
        when E_IDLE =>
          why    <= why_c;
          far    <= far_c;
          clip_e <= clip_c;
          o_x    <= std_logic_vector(sx(31 downto 0));
          o_y    <= std_logic_vector(sy(31 downto 0));
          got(3) <= '0';
          if st_c = S_XW then
            if why_c /= "000" then
              if why_c = "100" then
                far <= '1';
              end if;
              st_e <= S_FIN;
            elsif got(2 downto 0) = "111" then
              st_e <= S_DZ;
              if sx < VMIN or sx > VMAX or sy < VMIN or sy > VMAX then
                why  <= "011";
                st_e <= S_FIN;
              end if;
            end if;
          end if;

        when S_DZ =>                       -- (C has left S_XW one clock before: the multiplier is free)
          x_v   <= '1';
          x_tag <= "11";
          x_a   <= resize(obj_i.dzs, 40);
          x_b   <= resize(zn, 33);
          st_e  <= S_DZW;

        when S_DZW =>
          if got(3) = '1' then
            d_lo <= dz < signed(resize(obj_i.dmin, 64));
            d_hi <= dz > signed(resize(obj_i.dmax, 64));
            st_e <= S_DZC;
          end if;

        when S_DZC =>
          if d_lo then
            dz <= signed(resize(obj_i.dmin, 64));
          elsif d_hi then
            dz <= signed(resize(obj_i.dmax, 64));
          end if;
          st_e <= S_FIN;

        when S_FIN =>
          if G_VPIPE or l_have = '1' then
            o_z <= std_logic_vector(dz(31 downto 0));
            if why /= "000" then
              o_x <= x"80000000";
              o_y <= std_logic_vector(resize(why, 32));
              if G_CLIPX and obj_i.clip = '1' then o_y(14 downto 8) <= clip_e; end if;
              o_z <= (others => '0');
            end if;
            st_e <= S_OUT;
          end if;

        when S_OUT =>
          if G_LPIPE then
            if pq_n /= 4 then
              if why = "000" then
                pq(to_integer(pq_wp))(84 downto 49) <= o_x(17 downto 0) & o_y(17 downto 0);
              else
                pq(to_integer(pq_wp))(84 downto 49) <= (35 downto 15 => '0') & o_y(14 downto 0);
              end if;
              pq(to_integer(pq_wp))(48 downto 0) <= o_z & std_logic_vector(why) & far & std_logic_vector(meta_e.alpha)
                                                    & std_logic_vector(meta_e.ovf_mat) & std_logic_vector(meta_e.ovf_in);
              pq_wp <= pq_wp + 1;
              st_e  <= E_IDLE;
              v_pn  := v_pn + 1;
            end if;
          elsif out_ready_i = '1' then
            c_rp <= c_rp + 1;
            st_e <= E_IDLE;
          end if;
      end case;
      if G_LPIPE and out_ready_i = '1' and pq_v = '1' then
        c_rp  <= c_rp + 1;
        pq_rp <= pq_rp + 1;
        v_pn  := v_pn - 1;
      end if;
      pq_n <= v_pn;
      pq_v <= '0';
      if pq_n /= 0 and c_wp /= c_rp and not (out_ready_i = '1' and pq_v = '1') then
        pq_v <= '1';
      end if;

      if G_VPIPE and restart_wait > 0 then
        restart_wait <= restart_wait - 1;
      end if;
      if rst_i = '1' then
        if G_FOG then
          fz <= (others => '0');
          fog_v_o <= '0';
        end if;
        c_wp <= "0000";
        c_rp <= "0000";
        pq_wp <= "00";
        pq_rp <= "00";
        pq_n  <= 0;
        pq_v  <= '0';
        st_a <= A_IDLE;
        st_b <= B_IDLE;
        st_c <= C_IDLE;
        st_e <= E_IDLE;
        d_t   <= 0;
        d_rdy <= '0';
        if G_VPIPE then
          -- Drain the multiplier and the three matrix accumulation stages
          -- while no new vertex can use their state.
          restart_wait <= G_LAT+C_ACC+1;
        end if;
      end if;
    end if;
  end process proc;

  sh_in <= hc_b(0) when st_b = S_D0 else hc_b(1) when st_b = S_D1 else zc when st_b = S_D2 else hc_b(3);
  shift_p : process(all)
    variable s : signed(62 downto 0);
  begin
    s      := shift_left(resize(sh_in, 63), sh);
    sh_out <= s(62 downto 23);
  end process shift_p;

  clip_g : if G_CLIPX generate
    type shifts_t is array (0 to 1) of integer range -1 to 16;
    signal up_shift, down_shift : shifts_t;
    signal bnd  : signed(63 downto 0);     -- the limit of x (S_P0B), then of y
    signal nbnd : signed(63 downto 0);     -- -bnd (registered, no negation before the compare)
    signal view : boolean;
    signal y_now : std_logic := '0';       -- y: the clock after S_P0B
  begin
    process(clk_i)
      variable s : integer range -1 to 16;
      variable h : signed(63 downto 0);
    begin
      if rising_edge(clk_i) then
        -- The descriptor is stable before the first vertex reaches B.
        up_shift <= (f_clip_shift(unsigned(obj_i.hx), true), f_clip_shift(unsigned(obj_i.hy), true));
        down_shift <= (f_clip_shift(unsigned(obj_i.hx), false), f_clip_shift(unsigned(obj_i.hy), false));
        y_now <= '1' when st_b = S_P0B else '0';
        s := down_shift(0);
        if st_b = S_P0B then
          s := down_shift(1);
        end if;
        if w_pos_b = '1' then
          s := up_shift(0);
          if st_b = S_P0B then
            s := up_shift(1);
          end if;
        end if;
        bnd  <= shift_left(resize(hc_b(3), 64), natural(maximum(0, s)));
        nbnd <= shift_left(resize(hc3n_b, 64), natural(maximum(0, s)));   -- = -bnd
        view <= s >= 0;
        -- x in S_P0B, y in the next clock
        h := resize(hc_b(0), 64);
        if y_now = '1' then
          h := resize(hc_b(1), 64);
        end if;
        if st_b = S_P0B then
          clip_b(0) <= '1' when f_near else '0';
          clip_b(1) <= '1' when f_far else '0';
          clip_b(2) <= '1' when view and h < nbnd else '0';
          clip_b(3) <= '1' when view and h > bnd else '0';
          clip_b(6) <= '1' when f_w0 else '0';
        end if;
        if y_now = '1' then
          clip_b(4) <= '1' when view and h < nbnd else '0';
          clip_b(5) <= '1' when view and h > bnd else '0';
        end if;
      end if;
    end process;
  end generate clip_g;

  input_ready <= '1' when st_a = A_IDLE and
    ((G_VPIPE and restart_wait = 0 and (not G_LPIPE or l_ready_i = '1')) or (not G_VPIPE and busy_x = '0')) else '0';
  in_ready_o  <= input_ready;
  busy_x      <= '1' when st_b /= B_IDLE or d_t /= 0 or d_rdy = '1' or st_c /= C_IDLE or st_e /= E_IDLE else '0';
  busy_o      <= '1' when st_a /= A_IDLE or busy_x = '1' else '0';
  l_start_o   <= l_start;
  l_en_o      <= l_en;
  l_n_o       <= l_n;
  l_cv_o      <= l_cv;
  c_q         <= c_mem(to_integer(c_rp)) when G_LPIPE else meta_e.cf & meta_e.cb;
  pq_q        <= pq(to_integer(pq_rp));
  outq_g : if G_LPIPE generate
    signal ok : boolean;
  begin
    ok           <= pq_q(16 downto 14) = "000";
    out_valid_o  <= pq_v;
    out_x_o      <= std_logic_vector(resize(signed(pq_q(84 downto 67)), 32)) when ok else x"80000000";
    out_y_o      <= std_logic_vector(resize(signed(pq_q(66 downto 49)), 32));
    out_z_o      <= pq_q(48 downto 17);
    out_cf_o     <= c_q(47 downto 24) when ok else (others => '0');
    out_cb_o     <= c_q(23 downto 0) when ok else (others => '0');
    out_alpha_o  <= unsigned(pq_q(12 downto 5));
    out_bad_o    <= '0' when ok else '1';
    st_ovf_in_o  <= unsigned(pq_q(1 downto 0));
    st_ovf_mat_o <= unsigned(pq_q(4 downto 2));
    st_why_o     <= unsigned(pq_q(15 downto 14));
    st_far_o     <= pq_q(13);
  else generate
    out_valid_o  <= '1' when st_e = S_OUT else '0';
    out_x_o      <= o_x;
    out_y_o      <= o_y;
    out_z_o      <= o_z;
    out_cf_o     <= c_q(47 downto 24) when why = "000" else (others => '0');
    out_cb_o     <= c_q(23 downto 0) when why = "000" else (others => '0');
    out_alpha_o  <= meta_e.alpha;
    out_bad_o    <= '0' when why = "000" else '1';
    st_ovf_in_o  <= meta_e.ovf_in;
    st_ovf_mat_o <= meta_e.ovf_mat;
    st_why_o     <= why(1 downto 0);
    st_far_o     <= far;
  end generate outq_g;

end architecture rtl;
