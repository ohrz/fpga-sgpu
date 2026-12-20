-------------------------------------------------------------------------------
-- Title      : Types and functions of the transform and light unit
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_pkg.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The object descriptor of G_HW_XFORM (64 words, doc/GL_PROFILE.md
--   section 5.5, sw/libsgpu/sgpu_xf.h SGPU_XF_D*) as a record, the decoder
--   of one descriptor word, the descriptor checks (sgpu_xf_desc_unpack) and
--   the factor functions sgpu_xf_fs, sgpu_xf_a. The C model sgpu_xf.c is the
--   bit-exact reference of all blocks in rtl/xform.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_xf_pkg is

  type xf_s32_arr is array (natural range <>) of signed(31 downto 0);
  type xf_s16_arr is array (natural range <>) of signed(15 downto 0);
  type xf_u3_arr is array (natural range <>) of unsigned(2 downto 0);
  type xf_u4_arr is array (natural range <>) of unsigned(3 downto 0);
  type xf_w32_arr is array (natural range <>) of std_logic_vector(31 downto 0);
  type xf_u16_arr is array (natural range <>) of unsigned(15 downto 0);

  -- Internal eye-space lighting inputs; independent of the job wire format.
  subtype xf_light_rgb_t is std_logic_vector(50 downto 0); -- three unsigned Q1.16
  type xf_light_eye_t is record
    position_or_dir : std_logic_vector(95 downto 0);
    spot_direction  : std_logic_vector(53 downto 0);
    cutoff          : signed(31 downto 0);
    spot_exp        : unsigned(23 downto 0);
    k0, k1, k2      : unsigned(30 downto 0);
    ambient, diffuse, specular_product : xf_light_rgb_t;
    positional, specular, spot : std_logic;
  end record;
  type xf_light_eye_arr is array (natural range <>) of xf_light_eye_t;

  -- flags of descriptor word 0 (SGPU_XF_O_*)
  constant C_XF_LIGHT_V : natural := 0;
  constant C_XF_LIGHT_F : natural := 1;   -- face light: retired, a descriptor error (DERR_OPT)
  constant C_XF_CMAT    : natural := 2;
  constant C_XF_TWO     : natural := 3;
  constant C_XF_FNRM    : natural := 4;   -- face normals: not implemented, a descriptor error (DERR_OPT)
  constant C_XF_CW      : natural := 5;
  constant C_XF_CULL_B  : natural := 6;
  constant C_XF_CULL_F  : natural := 7;
  -- entry flags of word 2 (SGPU_XF_E_*)
  constant C_XF_E_Z     : natural := 0;
  constant C_XF_E_ZW    : natural := 1;
  constant C_XF_E_G     : natural := 2;
  -- index types
  constant C_XF_IDX_NONE : unsigned(1 downto 0) := "00";
  constant C_XF_IDX_U8   : unsigned(1 downto 0) := "01";
  constant C_XF_IDX_U16  : unsigned(1 downto 0) := "10";
  constant C_XF_IDX_FACE : unsigned(1 downto 0) := "11";
  -- descriptor errors (SGPU_XF_DERR_*)
  constant C_XF_DERR_RSV   : natural := 0;
  constant C_XF_DERR_OPT   : natural := 1;
  constant C_XF_DERR_COMB  : natural := 2;
  constant C_XF_DERR_SIZE  : natural := 3;
  constant C_XF_DERR_ALIGN : natural := 4;
  constant C_XF_D2_VALPHA  : natural := 19;
  constant C_XF_CAPS2_VALPHA : natural := 21;

  type xf_obj_t is record
    flags  : std_logic_vector(7 downto 0);
    omode  : unsigned(1 downto 0);
    rtype  : unsigned(1 downto 0);
    prim   : unsigned(1 downto 0);
    itype  : unsigned(1 downto 0);
    nl     : unsigned(3 downto 0);
    kshift : unsigned(3 downto 0);
    base   : unsigned(15 downto 0);
    omax   : unsigned(15 downto 0);
    alpha  : unsigned(7 downto 0);
    fsm    : unsigned(1 downto 0);
    am     : unsigned(1 downto 0);
    ef     : std_logic_vector(2 downto 0);
    bank   : unsigned(2 downto 0);
    clip   : std_logic;
    valpha : std_logic;
    zfunc  : std_logic_vector(2 downto 0);
    alpha_test : std_logic;
    alpha_func : unsigned(2 downto 0);
    alpha_ref  : unsigned(7 downto 0);
    ext        : std_logic;
    spec_mask  : std_logic_vector(7 downto 0);
    spec_power : unsigned(23 downto 0);
    ext2       : std_logic;
    copy       : std_logic;           -- SGPU_XF_D0_COPY (G_XF_COPY): copy nidx units from vaddr into the output list
    full_mask, spot_mask : std_logic_vector(7 downto 0);   -- EXT2: positional lights, spots
    eye        : xf_s16_arr(0 to 2);                       -- axis to the viewer
    scr_w  : unsigned(15 downto 0);
    scr_h  : unsigned(15 downto 0);
    ox, oy : signed(31 downto 0);
    hx, hy : signed(31 downto 0);
    dz0    : unsigned(31 downto 0);
    dzs    : signed(31 downto 0);
    dmin   : unsigned(31 downto 0);
    dmax   : unsigned(31 downto 0);
    amb    : xf_u16_arr(0 to 2);
    em     : xf_u16_arr(0 to 2);
    color  : std_logic_vector(31 downto 0);
    -- words 32 .. 55 (the lights) are in LUTRAM of sgpu_xf_light
    vaddr  : unsigned(31 downto 0);
    nrec   : unsigned(31 downto 0);
    iaddr  : unsigned(31 downto 0);
    nidx   : unsigned(31 downto 0);
    rebase : unsigned(15 downto 0);
    oaddr  : unsigned(31 downto 0);
    nxt    : unsigned(31 downto 0);
    bias   : unsigned(15 downto 0);
    -- SGPU_XF_D0_RASTER (G_XF_RASTER): word 53 bits 23:0, word 54 bits 26:0 (the raster unit of each ITRI)
    raster : std_logic;
    rcont  : std_logic_vector(23 downto 0);
    rword  : std_logic_vector(26 downto 0);
    rpofs  : std_logic_vector(23 downto 0);  -- word 55 bits 23:0: the polygon offset field (G_POFS)
    -- SGPU_XF_D0_FOG (G_XF_FOG): EXT words 40 .. 46 (sgpu_xf_fog_f of sw/libsgpu/sgpu_xf.c)
    fog     : std_logic;
    fog_mode : unsigned(1 downto 0);  -- word 0 bits 13:12: 0 GL_LINEAR, 1 GL_EXP, 2 GL_EXP2 (G_XF_FOG_EXP)
    fog_row : xf_w32_arr(0 to 3);     -- eye z = row . (x, y, z, 1), 16.16
    fog_c   : std_logic_vector(23 downto 0);   -- R 7:0, G 15:8, B 23:16
    fog_k   : unsigned(16 downto 0);
    fog_dsh : unsigned(4 downto 0);   -- 0 .. 24
    fog_sh  : unsigned(5 downto 0);
    fog_a   : signed(31 downto 0);
    rsv    : std_logic;               -- a reserved field is not 0
  end record xf_obj_t;

  function f_xf_obj_init return xf_obj_t;
  -- the object after descriptor word i = w
  function f_xf_word(o : xf_obj_t; i : natural range 0 to 63; w : std_logic_vector(31 downto 0)) return xf_obj_t;
  -- SGPU_XF_DERR_* mask of a decoded descriptor for a configuration (no
  -- configuration has face light or face normals)
  function f_xf_check(o : xf_obj_t; light_v, two_side, cliplist : boolean;
                      lights, vstore_log2 : natural; valpha, zfunc, alpha_test : boolean := false;
                      raster : boolean := false; fog : boolean := false;
                      fog_exp : boolean := false; pofs : boolean := false;
                      copy : boolean := false) return std_logic_vector;
  function f_xf_spec_word(o : xf_obj_t; i : natural; w : std_logic_vector(31 downto 0)) return xf_obj_t;
  function f_xf_fs(m : unsigned(1 downto 0); a : unsigned(7 downto 0)) return unsigned;
  function f_xf_a(m : unsigned(1 downto 0); a : unsigned(7 downto 0)) return unsigned;
  function f_xf_vertex_alpha(o : xf_obj_t; lit : std_logic; record_alpha : unsigned(7 downto 0)) return unsigned;
  -- two banks: two-sided vertex light with PNC32 records
  function f_xf_two_banks(o : xf_obj_t) return boolean;
  -- CAPS2 of a configuration (sgpu_xf_caps2; bits 13 face light and 17 face
  -- normals are 0)
  function f_xf_caps2(coord_w, lights : natural; light_v, two_side, cliplist : boolean;
                      muls, lmuls, vstore_log2 : natural; valpha, zfunc, alpha_test : boolean := false) return std_logic_vector;

end package sgpu_xf_pkg;

package body sgpu_xf_pkg is

  function f_xf_obj_init return xf_obj_t is
    variable o : xf_obj_t;
  begin
    o.flags := (others => '0'); o.omode := "00"; o.rtype := "00"; o.prim := "00"; o.itype := "00";
    o.nl := (others => '0'); o.kshift := (others => '0'); o.base := (others => '0'); o.omax := (others => '0');
    o.alpha := (others => '0'); o.fsm := "00"; o.am := "00"; o.ef := "000"; o.bank := "000"; o.clip := '0';
    o.valpha := '0';
    o.zfunc := "000";
    o.alpha_test := '0';
    o.alpha_func := (others => '0');
    o.alpha_ref := (others => '0');
    o.ext := '0';
    o.spec_mask := (others => '0');
    o.spec_power := (others => '0');
    o.ext2 := '0';
    o.copy := '0';
    o.full_mask := (others => '0');
    o.spot_mask := (others => '0');
    o.eye := (others => (others => '0'));
    o.scr_w := (others => '0'); o.scr_h := (others => '0');
    o.ox := (others => '0'); o.oy := (others => '0'); o.hx := (others => '0'); o.hy := (others => '0');
    o.dz0 := (others => '0'); o.dzs := (others => '0'); o.dmin := (others => '0'); o.dmax := (others => '0');
    o.amb := (others => (others => '0')); o.em := (others => (others => '0'));
    o.color := (others => '0');
    o.vaddr := (others => '0'); o.nrec := (others => '0'); o.iaddr := (others => '0'); o.nidx := (others => '0');
    o.rebase := (others => '0'); o.oaddr := (others => '0'); o.nxt := (others => '0'); o.bias := (others => '0');
    o.raster := '0';
    o.rcont := (others => '0');
    o.rword := (others => '0');
    o.rpofs := (others => '0');
    o.fog := '0';
    o.fog_mode := (others => '0');
    o.fog_row := (others => (others => '0'));
    o.fog_c := (others => '0');
    o.fog_k := (others => '0');
    o.fog_dsh := (others => '0');
    o.fog_sh := (others => '0');
    o.fog_a := (others => '0');
    o.rsv := '0';
    return o;
  end function f_xf_obj_init;

  function f_xf_word(o : xf_obj_t; i : natural range 0 to 63; w : std_logic_vector(31 downto 0)) return xf_obj_t is
    variable r : xf_obj_t := o;
    variable u : unsigned(31 downto 0) := unsigned(w);
  begin
    case i is
      when 0 =>
        r.flags  := w(7 downto 0);
        r.ext    := w(8);
        r.ext2   := w(9);
        r.raster := w(10);
        r.fog    := w(11);
        r.fog_mode := u(13 downto 12);
        r.copy   := w(14);
        r.omode  := u(17 downto 16);
        r.rtype  := u(19 downto 18);
        r.prim   := u(21 downto 20);
        r.itype  := u(23 downto 22);
        r.nl     := u(27 downto 24);
        r.kshift := u(31 downto 28);
        if w(15) = '1' or u(13 downto 12) = "11" or u(17 downto 16) = "11" or u(19) = '1'
           or u(21 downto 20) = "11" then
          r.rsv := '1';
        end if;
      when 1 =>
        r.base := u(15 downto 0);
        r.omax := u(31 downto 16);
      when 2 =>
        r.alpha := u(7 downto 0);
        r.fsm   := u(9 downto 8);
        r.am    := u(11 downto 10);
        r.ef    := w(14 downto 12);
        r.bank  := u(17 downto 15);
        r.clip  := w(18);
        r.valpha := w(C_XF_D2_VALPHA);
        r.zfunc := w(22 downto 20);
        if w(31 downto 23) /= (31 downto 23 => '0') then
          r.rsv := '1';
        end if;
      when 3 =>
        r.scr_w := u(15 downto 0);
        r.scr_h := u(31 downto 16);
      when 4 to 19 =>
        null;                         -- matrix: sgpu_xf_vpass
      when 20 => r.ox := signed(w);
      when 21 => r.oy := signed(w);
      when 22 => r.hx := signed(w);
      when 23 => r.hy := signed(w);
      when 24 => r.dz0 := u;
      when 25 => r.dzs := signed(w);
      when 26 => r.dmin := u;
      when 27 => r.dmax := u;
      when 28 =>
        r.amb(0) := u(15 downto 0);
        r.amb(1) := u(31 downto 16);
      when 29 =>
        r.amb(2) := u(15 downto 0);
        r.em(0)  := u(31 downto 16);
      when 30 =>
        r.em(1) := u(15 downto 0);
        r.em(2) := u(31 downto 16);
      when 31 => r.color := w;
      when 32 to 52 => null;          -- lights: sgpu_xf_light
      when 53 to 55 =>
        -- light 7, or with SGPU_XF_D0_RASTER the raster words (word 0 comes first)
        if o.raster = '1' then
          if i = 53 then
            r.rcont := w(23 downto 0);
            if w(31 downto 24) /= x"00" or w(12) = '1' then r.rsv := '1'; end if;
          elsif i = 54 then
            r.rword := w(26 downto 0);
            if w(31 downto 27) /= "00000" then r.rsv := '1'; end if;
          else
            r.rpofs := w(23 downto 0);
            if w(31 downto 24) /= x"00" then r.rsv := '1'; end if;
          end if;
        end if;
      when 56 =>
        r.vaddr := u;
        if u(5 downto 0) /= 0 then
          r.rsv := '1';
        end if;
      when 57 => r.nrec := u;
      when 58 => r.iaddr := u;
      when 59 => r.nidx := u;
      when 60 =>
        r.rebase := u(15 downto 0);
        if u(31 downto 16) /= 0 then
          r.rsv := '1';
        end if;
      when 61 =>
        r.oaddr := u;
        if u(3 downto 0) /= 0 then
          r.rsv := '1';
        end if;
      when 62 =>
        r.nxt := u(31 downto 6) & "000000";
        if u(5 downto 0) /= 0 then
          r.rsv := '1';
        end if;
      when 63 =>
        r.bias := u(15 downto 0);
        r.alpha_test := u(31);
        r.alpha_func := u(30 downto 28);
        r.alpha_ref  := u(27 downto 20);
        if u(19 downto 16) /= 0 or (u(31) = '0' and u(30 downto 20) /= 0) then
          r.rsv := '1';
        end if;
    end case;
    return r;
  end function f_xf_word;

  function f_xf_spec_word(o : xf_obj_t; i : natural; w : std_logic_vector(31 downto 0)) return xf_obj_t is
    variable r : xf_obj_t := o;
    variable k : natural;
  begin
    if i = 0 then
      r.spec_mask := w(7 downto 0);
      if w(31 downto 8) /= x"000000" then r.rsv := '1'; end if;
    elsif i = 1 then
      r.spec_power := unsigned(w(23 downto 0));
      if unsigned(w) > 128*65536 then r.rsv := '1'; end if;
    elsif i >= 8 and i <= 31 then
      k := ((i-8)/3)*3;   -- the values of the light k/3 go to the memory of sgpu_xf_light
      if k/3 >= to_integer(o.nl) and (o.spec_mask(k/3) = '1' or w /= x"00000000") then
        r.rsv := '1';
      end if;
    elsif o.ext2 = '1' and i = 32 then
      r.eye(0) := signed(w(15 downto 0));
      r.eye(1) := signed(w(31 downto 16));
    elsif o.ext2 = '1' and i = 33 then
      r.eye(2) := signed(w(15 downto 0));
      if w(31 downto 16) /= x"0000" then r.rsv := '1'; end if;
    elsif o.fog = '1' and i >= 40 and i <= 43 then
      r.fog_row(i - 40) := w;
    elsif o.fog = '1' and i = 44 then
      r.fog_c := w(23 downto 0);
      if w(31 downto 24) /= x"00" then r.rsv := '1'; end if;
    elsif o.fog = '1' and i = 45 then
      r.fog_k := unsigned(w(16 downto 0));
      r.fog_dsh := unsigned(w(21 downto 17));
      r.fog_sh := unsigned(w(29 downto 24));
      if w(31 downto 30) /= "00" or w(23 downto 22) /= "00" or unsigned(w(21 downto 17)) > 24 then r.rsv := '1'; end if;
    elsif o.fog = '1' and i = 46 then
      r.fog_a := signed(w);
    elsif w /= x"00000000" then
      r.rsv := '1';
    end if;
    return r;
  end function f_xf_spec_word;

  function f_xf_check(o : xf_obj_t; light_v, two_side, cliplist : boolean;
                      lights, vstore_log2 : natural; valpha, zfunc, alpha_test : boolean := false;
                      raster : boolean := false; fog : boolean := false;
                      fog_exp : boolean := false; pofs : boolean := false;
                      copy : boolean := false) return std_logic_vector is
    variable e  : std_logic_vector(4 downto 0) := (others => '0');
    variable lv, lf, tw, fn : boolean;
  begin
    lv := o.flags(C_XF_LIGHT_V) = '1';
    lf := o.flags(C_XF_LIGHT_F) = '1';
    tw := o.flags(C_XF_TWO) = '1';
    fn := o.flags(C_XF_FNRM) = '1';
    if o.rsv = '1' then
      e(C_XF_DERR_RSV) := '1';
    end if;
    if (lv and not light_v) or lf or (tw and not two_side) or fn
       or (o.clip = '1' and not cliplist) or (o.valpha = '1' and not valpha)
       or (o.zfunc /= "000" and not zfunc) or (o.alpha_test = '1' and not alpha_test)
       or (o.raster = '1' and not raster) or (o.fog = '1' and not fog)
       or (o.fog_mode /= "00" and not fog_exp)
       or (o.raster = '1' and o.rpofs /= x"000000" and not pofs)
       or (o.copy = '1' and not copy)
       or to_integer(o.nl) > lights then
      e(C_XF_DERR_OPT) := '1';
    end if;
    if (o.rtype = "01" and lv) or (lf and o.itype /= C_XF_IDX_FACE and not fn)
       or (o.itype = C_XF_IDX_FACE and o.prim /= "00") or (tw and not lv and not lf)
       or (o.valpha = '1' and (o.rtype /= "00" or o.itype = C_XF_IDX_FACE))
       or (o.zfunc /= "000" and o.ef(C_XF_E_Z) = '0')
       or (o.clip = '1' and (o.rtype /= "00" or o.itype = C_XF_IDX_FACE or lf))
       or (o.raster = '1' and o.nl > 7)
       or (o.fog = '1' and (o.ext = '0' or o.rtype /= "00" or lf))
       or (o.fog = '0' and o.fog_mode /= "00") then
      e(C_XF_DERR_COMB) := '1';
    end if;
    -- face records and copied units: 2 beats each, the beat counter of the sequencer has 32 bits (limit 2**28)
    if o.nrec > to_unsigned(2**vstore_log2, 33)
       or ((o.itype = C_XF_IDX_FACE or o.copy = '1') and o.nidx(31 downto 28) /= 0) then
      e(C_XF_DERR_SIZE) := '1';
    end if;
    if (o.itype = C_XF_IDX_U16 and o.iaddr(0) = '1') or (o.itype = C_XF_IDX_FACE and o.iaddr(3 downto 0) /= 0) then
      e(C_XF_DERR_ALIGN) := '1';
    end if;
    return e;
  end function f_xf_check;

  function f_xf_fs(m : unsigned(1 downto 0); a : unsigned(7 downto 0)) return unsigned is
  begin
    case m is
      when "00"   => return to_unsigned(0, 8);
      when "01"   => return to_unsigned(255, 8);
      when "10"   => return a;
      when others => return 255 - a;
    end case;
  end function f_xf_fs;

  function f_xf_a(m : unsigned(1 downto 0); a : unsigned(7 downto 0)) return unsigned is
  begin
    case m is
      when "00"   => return to_unsigned(255, 8);
      when "01"   => return to_unsigned(0, 8);
      when "10"   => return a;
      when others => return 255 - a;
    end case;
  end function f_xf_a;

  function f_xf_vertex_alpha(o : xf_obj_t; lit : std_logic; record_alpha : unsigned(7 downto 0)) return unsigned is
  begin
    if lit = '1' and o.flags(C_XF_CMAT) = '0' then
      return o.alpha;
    end if;
    return record_alpha;
  end function f_xf_vertex_alpha;

  function f_xf_two_banks(o : xf_obj_t) return boolean is
  begin
    return o.flags(C_XF_TWO) = '1' and o.flags(C_XF_LIGHT_V) = '1' and o.rtype = "00";
  end function f_xf_two_banks;

  function f_xf_caps2(coord_w, lights : natural; light_v, two_side, cliplist : boolean;
                      muls, lmuls, vstore_log2 : natural; valpha, zfunc, alpha_test : boolean := false) return std_logic_vector is
    variable c : std_logic_vector(31 downto 0) := (others => '0');
    function b(x : boolean) return std_logic is
    begin
      if x then return '1'; else return '0'; end if;
    end function b;
  begin
    c(7 downto 0)   := std_logic_vector(to_unsigned(coord_w, 8));
    c(11 downto 8)  := std_logic_vector(to_unsigned(lights, 4));
    c(12)           := b(light_v);
    c(15)           := b(cliplist);
    c(16)           := b(two_side);
    if muls >= 12 then
      c(19 downto 18) := "10";
    elsif muls >= 3 then
      c(19 downto 18) := "01";
    end if;
    if lmuls >= 3 then
      c(20) := '1';
    end if;
    c(C_XF_CAPS2_VALPHA) := b(valpha);
    c(22) := b(zfunc);
    c(29) := b(alpha_test);
    c(27 downto 24) := std_logic_vector(to_unsigned(vstore_log2, 4));
    return c;
  end function f_xf_caps2;

end package body sgpu_xf_pkg;
