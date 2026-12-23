-------------------------------------------------------------------------------
-- Title      : Procedural screen patterns (G_PATTERN)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- Description:
--   The coverage (0 .. 15) of a pattern at the texel coordinates (u, v) of a
--   textured TRAP (G plane 0 = u, 1 = v, 2 = the mode word, all as P >> 16).
--   With u = x and v = y the pattern is in absolute pixel coordinates.
--   Mode word (sgpu_list.h SGPU_PAT_*):
--     2:0  type: 0 texture RAM (no pattern), 1 checker, 2 stripes, 3 grid,
--          4 hatch, 5 dots, 6 Bayer level, 7 gradient
--     4:3  direction: stripes 0 u, 1 v, 2 u + v, 3 u - v; hatch 0 u + v,
--          1 u - v, 2 and 3 both; gradient 0 dithered (Bayer), 1 coverage
--     7:5  k: cell size 2^k (checker, stripes, grid, hatch, dots) or the
--          gradient step (u >> k per level)
--     12:8 w: width in the cell (stripes, grid, hatch, dots) or the level
--          0 .. 16 (Bayer: covered if B4(u, v) < w)
--     13   invert
--   Covered gives 15, else 0; the coverage gradient gives min(max(u >> k, 0),
--   15) (inverted: 15 - t). u is signed (16 bits).
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package sgpu_pattern_pkg is
  function f_pattern(u, v : unsigned(15 downto 0); mode : unsigned(15 downto 0)) return unsigned;

  -- The mode word decoded once for a span:
  -- f_pattern_cfg(u, v, f_pat_cfg(mode)) = f_pattern(u, v, mode)
  type pat_cfg_t is record
    typ  : unsigned(2 downto 0);
    dir  : unsigned(1 downto 0);
    k    : natural range 0 to 7;
    w    : unsigned(4 downto 0);
    ws, wd : unsigned(4 downto 0);  -- w for the compares of u + v and u - v, 0 (no hit) if they are off
    m    : unsigned(7 downto 0);    -- 2**k - 1
    thr  : unsigned(15 downto 0);   -- 17 * 2**k: u >> k > 16 for u >= thr (u >= 0)
    ramp : std_logic;               -- mode bit 3 of the gradient
    inv  : std_logic;
    -- the terms of the hit (an OR of the enabled compares; and: dots)
    en_cu, en_cv, en_and, en_chk, en_bw, en_bg, cov : std_logic;
    inv_h : std_logic;              -- inverts the hit (not with cov; 1 for type 0: covered)
  end record pat_cfg_t;
  function f_pat_cfg(mode : unsigned(15 downto 0)) return pat_cfg_t;
  function f_pattern_cfg(u, v : unsigned(15 downto 0); c : pat_cfg_t) return unsigned;
  -- f_pattern_cfg in two parts (the fill unit keeps the terms as signals):
  -- f_pattern_join(f_pattern_terms(u, v, c), c) = f_pattern_cfg(u, v, c)
  type pat_terms_t is record
    e1 : std_logic;                  -- hits of u, v (no adder): stripes u/v, grid, dots
    h2 : std_logic;                  -- hits of checker, Bayer, dithered gradient
    ls, ld : std_logic;              -- hits of u + v and u - v (latest: only the compare, no enable)
    tg : unsigned(3 downto 0);       -- gradient coverage (inverted with inv), 0 for the other types
  end record pat_terms_t;
  function f_pattern_terms(u, v : unsigned(15 downto 0); c : pat_cfg_t) return pat_terms_t;
  function f_pattern_join(p : pat_terms_t; c : pat_cfg_t) return unsigned;
  -- G_TEX_A4: the alpha A * t * 17 / 255 (rounded) of the coverage t
  function f_a4(a : unsigned(7 downto 0); t : natural range 0 to 15) return unsigned;
end package sgpu_pattern_pkg;

package body sgpu_pattern_pkg is
  type bayer_t is array (0 to 15) of natural range 0 to 15;
  -- B4(x, y) = C_BAYER(4 * y + x)
  constant C_BAYER : bayer_t := (0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);

  function f_pattern(u, v : unsigned(15 downto 0); mode : unsigned(15 downto 0)) return unsigned is
    variable k : natural range 0 to 7;
    variable w : unsigned(4 downto 0);
    variable m : unsigned(15 downto 0);
    variable cu, cv, cs, cd : unsigned(15 downto 0);
    variable b : unsigned(4 downto 0);
    variable g : signed(15 downto 0);
    variable hit : boolean;
    variable t : unsigned(3 downto 0);
  begin
    k := to_integer(mode(7 downto 5));
    w := mode(12 downto 8);
    m := shift_left(to_unsigned(1, 16), k) - 1;
    cu := u and m;
    cv := v and m;
    cs := (u + v) and m;
    cd := (u - v) and m;
    b := to_unsigned(C_BAYER(to_integer(v(1 downto 0) & u(1 downto 0))), 5);
    hit := false;
    t := "0000";
    case to_integer(mode(2 downto 0)) is
      when 1 => hit := (shift_right(u, k)(0) xor shift_right(v, k)(0)) = '1';
      when 2 =>
        case to_integer(mode(4 downto 3)) is
          when 0 => hit := cu < w;
          when 1 => hit := cv < w;
          when 2 => hit := cs < w;
          when others => hit := cd < w;
        end case;
      when 3 => hit := cu < w or cv < w;
      when 4 =>
        case to_integer(mode(4 downto 3)) is
          when 0 => hit := cs < w;
          when 1 => hit := cd < w;
          when others => hit := cs < w or cd < w;
        end case;
      when 5 => hit := cu < w and cv < w;
      when 6 => hit := b < w;
      when others =>
        g := shift_right(signed(u), k);
        if g < 0 then g := to_signed(0, 16); end if;
        if g > 16 then g := to_signed(16, 16); end if;
        if mode(3) = '0' then
          hit := b < unsigned(g(4 downto 0));
        else
          t := "1111";
          if g < 15 then t := unsigned(g(3 downto 0)); end if;
          if mode(13) = '1' then t := 15 - t; end if;
          return t;
        end if;
    end case;
    if mode(13) = '1' then hit := not hit; end if;
    if hit then t := "1111"; end if;
    return t;
  end function f_pattern;

  function f_pat_cfg(mode : unsigned(15 downto 0)) return pat_cfg_t is
    variable c : pat_cfg_t;
    variable en_cs, en_cd : boolean;
  begin
    c.typ  := mode(2 downto 0);
    c.dir  := mode(4 downto 3);
    c.k    := to_integer(mode(7 downto 5));
    c.w    := mode(12 downto 8);
    c.m    := shift_left(to_unsigned(1, 8), c.k) - 1;
    c.thr  := shift_left(to_unsigned(17, 16), c.k);
    c.ramp := mode(3);
    c.inv  := mode(13);
    c.en_cu := '0'; c.en_cv := '0'; en_cs := false; en_cd := false; c.en_and := '0';
    c.en_chk := '0'; c.en_bw := '0'; c.en_bg := '0'; c.cov := '0';
    case to_integer(c.typ) is
      when 1 => c.en_chk := '1';
      when 2 =>
        case to_integer(c.dir) is
          when 0 => c.en_cu := '1';
          when 1 => c.en_cv := '1';
          when 2 => en_cs := true;
          when others => en_cd := true;
        end case;
      when 3 => c.en_cu := '1'; c.en_cv := '1';
      when 4 =>
        case to_integer(c.dir) is
          when 0 => en_cs := true;
          when 1 => en_cd := true;
          when others => en_cs := true; en_cd := true;
        end case;
      when 5 => c.en_and := '1';
      when 6 => c.en_bw := '1';
      when 7 =>
        if c.ramp = '0' then c.en_bg := '1'; else c.cov := '1'; end if;
      when others => null;   -- type 0: no pattern, f_pattern_cfg gives 15
    end case;
    c.ws := (others => '0');
    c.wd := (others => '0');
    if en_cs then c.ws := c.w; end if;
    if en_cd then c.wd := c.w; end if;
    c.inv_h := c.inv and not c.cov;
    if c.typ = "000" then c.inv_h := '1'; end if;
    return c;
  end function f_pat_cfg;

  function f_pattern_terms(u, v : unsigned(15 downto 0); c : pat_cfg_t) return pat_terms_t is
    variable cu, cv, cs, cd : unsigned(7 downto 0);
    variable b : unsigned(4 downto 0);
    variable sh : unsigned(4 downto 0);
    variable neg, big : boolean;
    variable e1, h2, lu, lv, ls, ld : boolean;
    variable tg : unsigned(3 downto 0);
    variable r : pat_terms_t;
  begin
    -- only the bits below k <= 7 are left by the mask m
    cu := u(7 downto 0) and c.m;
    cv := v(7 downto 0) and c.m;
    cs := (u(7 downto 0) + v(7 downto 0)) and c.m;
    cd := (u(7 downto 0) - v(7 downto 0)) and c.m;
    b := to_unsigned(C_BAYER(to_integer(v(1 downto 0) & u(1 downto 0))), 5);
    -- gradient: g = clamp((int16) u >> k, 0, 16) without a chain of the
    -- compares: neg (u < 0), big (u >> k > 16, u >= 17 * 2**k) and the low
    -- bits sh = (u >> k) mod 32 are parallel
    neg := u(15) = '1';
    big := u >= c.thr;
    sh := resize(shift_right(u, c.k), 5);
    -- the hit as an AND-OR of the enabled terms (no case on the mode bits),
    -- grouped by the arrival of the compares (see pat_terms_t)
    lu := cu < c.w; lv := cv < c.w; ls := cs < c.ws; ld := cd < c.wd;
    e1 := (c.en_cu = '1' and lu) or (c.en_cv = '1' and lv) or (c.en_and = '1' and lu and lv);
    h2 := c.en_chk = '1' and (u(c.k) xor v(c.k)) = '1';
    -- b < g: not neg and (big or sh > b) (sh <= 16 if not big)
    h2 := h2 or (c.en_bw = '1' and b < c.w) or (c.en_bg = '1' and not neg and (big or sh > b));
    -- gradient coverage: min(g, 15), inverted 15 - t
    if neg then
      tg := "0000";
    elsif big or sh(4) = '1' then
      tg := "1111";
    else
      tg := sh(3 downto 0);
    end if;
    if c.inv = '1' then tg := not tg; end if;
    if c.cov = '0' then tg := "0000"; end if;
    r.e1 := '0'; r.h2 := '0'; r.ls := '0'; r.ld := '0';
    if e1 then r.e1 := '1'; end if;
    if h2 then r.h2 := '1'; end if;
    if ls then r.ls := '1'; end if;
    if ld then r.ld := '1'; end if;
    r.tg := tg;
    return r;
  end function f_pattern_terms;

  function f_pattern_join(p : pat_terms_t; c : pat_cfg_t) return unsigned is
    variable t : unsigned(3 downto 0);
  begin
    for i in 0 to 3 loop
      t(i) := ((p.e1 or p.ls or p.ld or p.h2) xor c.inv_h) or p.tg(i);   -- 6 inputs
    end loop;
    return t;
  end function f_pattern_join;

  function f_pattern_cfg(u, v : unsigned(15 downto 0); c : pat_cfg_t) return unsigned is
  begin
    return f_pattern_join(f_pattern_terms(u, v, c), c);
  end function f_pattern_cfg;

  function f_a4(a : unsigned(7 downto 0); t : natural range 0 to 15) return unsigned is
    variable x : unsigned(17 downto 0);
  begin
    x := resize(a * to_unsigned(17 * t, 8), 18) + 128;
    x := x + shift_right(x, 8);
    return x(15 downto 8);
  end function f_a4;
end package body sgpu_pattern_pkg;
