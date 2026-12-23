-------------------------------------------------------------------------------
-- GL_FUNC_ADD on straight ARGB8888. Three clocks, one pixel per clock.
-- Source and destination products are added before rounding and saturation.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_blend_factors is
  port (
    clk_i                 : in  std_logic;
    src_i, dst_i          : in  argb_t;
    src_factor_i          : in  unsigned(3 downto 0);
    dst_factor_i          : in  unsigned(3 downto 0);
    pixel_o               : out argb_t
  );
end entity sgpu_blend_factors;

architecture rtl of sgpu_blend_factors is
  subtype byte_t is unsigned(7 downto 0);
  type factor_array_t is array (0 to 3) of byte_t;
  type product_array_t is array (0 to 3) of unsigned(24 downto 0);
  signal src, dst : argb_t;
  signal sf, df : factor_array_t;
  signal src_product, dst_product : product_array_t;
  attribute use_dsp : string;
  attribute use_dsp of src_product, dst_product : signal is "yes";

  -- A factor is one of 0, s, d (the channel itself) and a (an alpha), or its inverse. a is sa, da or, for SATURATE,
  -- min(sa, 255 - da). a is the same for the three color channels: 8 LUTs, and then one LUT for each factor bit. The modes are
  -- registers of the span, so their decode is early in the clock and off the data path.
  type ctl_t is record
    src  : std_logic_vector(1 downto 0);             -- 0: 0, 1: s, 2: d, 3: a
    inv  : std_logic;
    a_s  : std_logic;                                -- a = sa (0: da)
    sat  : std_logic;                                -- a = min(sa, 255 - da)
    al_s : std_logic;                                -- alpha channel: sa, da (none: 0), the inverse
    al_d : std_logic;
    al_i : std_logic;
  end record ctl_t;
  function decode(mode : unsigned(3 downto 0)) return ctl_t is
    variable c : ctl_t := ("00", '0', '0', '0', '0', '0', '0');
  begin
    case to_integer(mode) is
      when 1      => c.inv := '1'; c.al_i := '1';
      when 2 | 3  => c.src := "01"; c.al_s := '1';
      when 4 | 5  => c.src := "11"; c.a_s := '1'; c.al_s := '1';
      when 6 | 7  => c.src := "11"; c.al_d := '1';
      when 8 | 9  => c.src := "10"; c.al_d := '1';
      when 10     => c.src := "11"; c.sat := '1'; c.al_i := '1';
      when others => null;
    end case;
    if mode(0) = '1' and to_integer(mode) <= 9 then
      c.inv  := '1';
      c.al_i := '1';
    end if;
    return c;
  end function decode;

  function sel8(b : std_logic) return byte_t is
  begin
    return (others => b);
  end function sel8;

  signal sc, dc : ctl_t;
  signal sa, da : byte_t;
  signal s_a, d_a : byte_t;                          -- a of the two factors
  signal s_lt, d_lt : std_logic;                     -- sa < 255 - da (s_lt: the source factor takes sa)
  signal s_y : unsigned(8 downto 0);                 -- the compare value of s_lt
  attribute keep : string;
  attribute keep of s_a, d_a, s_lt : signal is "true";
  -- the factors are fabric registers next to their last LUT, not the B
  -- registers of the DSPs (the path a4 table ->
  -- compare -> factor ended at the DSP input with about 0.8 ns route and
  -- 0.45 ns setup); the DSP multiplies from them into its M register
  attribute keep of sf, df : signal is "true";
begin
  sc <= decode(src_factor_i);
  dc <= decode(dst_factor_i);
  sa <= unsigned(src_i(31 downto 24));
  da <= unsigned(dst_i(31 downto 24));
  -- one compare for each factor, in two forms (8 bits: not da = 255 - da)
  -- s_lt is late (alpha table, compare), thus it selects a of the source factor alone: the compare value has the mode (256: always
  -- sa, 0: never)
  s_y  <= sc.a_s & (not da and sel8(sc.sat));
  s_lt <= '1' when ('0' & sa) < s_y else '0';
  d_lt <= '1' when da < not sa else '0';
  s_a  <= sa when s_lt = '1' else da xor sel8(sc.sat);
  d_a  <= sa when (dc.sat = '1' and d_lt = '1') or dc.a_s = '1' else da xor sel8(dc.sat);

  pipe : process(clk_i)
    -- a factor bit of the four sources
    function pick(c : ctl_t; s, d, a : byte_t) return byte_t is
    begin
      case c.src is
        when "01"   => return s xor sel8(c.inv);
        when "10"   => return d xor sel8(c.inv);
        when "11"   => return a xor sel8(c.inv);
        when others => return sel8(c.inv);
      end case;
    end function pick;
    variable total : unsigned(24 downto 0);
    variable up : unsigned(0 downto 0);
    variable r : unsigned(9 downto 0);
  begin
    if rising_edge(clk_i) then
      src <= src_i;
      dst <= dst_i;
      for k in 0 to 3 loop
        if k < 3 then
          sf(k) <= pick(sc, unsigned(src_i(8*k+7 downto 8*k)), unsigned(dst_i(8*k+7 downto 8*k)), s_a);
          df(k) <= pick(dc, unsigned(src_i(8*k+7 downto 8*k)), unsigned(dst_i(8*k+7 downto 8*k)), d_a);
        else
          sf(k) <= ((sa and sel8(sc.al_s)) or (da and sel8(sc.al_d))) xor sel8(sc.al_i);
          df(k) <= ((sa and sel8(dc.al_s)) or (da and sel8(dc.al_d))) xor sel8(dc.al_i);
        end if;
        -- Each factor byte twice: the DSP gives the product times 257.
        -- The second DSP adds the first product at its cascade input
        -- (PCIN). No bias in the DSPs: with a constant at port C of the
        -- first DSP, synthesis takes the first product through the
        -- fabric to port C of the second (32 pairs of DSPs without a
        -- fixed place: WNS -1.27 ns in all blocks).
        src_product(k) <= resize(unsigned(src(8*k+7 downto 8*k)) * (sf(k) & sf(k)), 25);
        dst_product(k) <= resize(unsigned(dst(8*k+7 downto 8*k)) * (df(k) & df(k)), 25);
        -- total is 257 * p (p: sum of the two products, 0 .. 130050).
        -- round(p / 255) = (257 * p + 128 * 257) >> 16. The bias gives a
        -- carry into bit 16 if total(15:7) is at least 255. Bit 8 of the
        -- result is the saturation.
        total := src_product(k) + dst_product(k);
        if total(15) = '1' or total(14 downto 7) = x"FF" then up := "1"; else up := "0"; end if;
        r := ('0' & total(24 downto 16)) + up;
        if r(8) = '1' or r(9) = '1' then
          pixel_o(8*k+7 downto 8*k) <= x"FF";
        else
          pixel_o(8*k+7 downto 8*k) <= std_logic_vector(r(7 downto 0));
        end if;
      end loop;
    end if;
  end process pipe;
end architecture rtl;
