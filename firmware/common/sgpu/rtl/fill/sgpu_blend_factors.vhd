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

  -- one-hot decode of a factor mode (the modes are registers of the span,
  -- so the decode is early in the clock and off the data path)
  subtype sel_t is std_logic_vector(0 to 10);
  function decode(mode : unsigned(3 downto 0)) return sel_t is
    variable r : sel_t := (others => '0');
  begin
    if to_integer(mode) <= 10 then
      r(to_integer(mode)) := '1';
    end if;
    return r;
  end function decode;

  function sel8(b : std_logic) return byte_t is
  begin
    return (others => b);
  end function sel8;

  -- factor as an AND-OR of the one-hot modes, without SATURATE (mode 10).
  -- SATURATE min(sa, 255 - da) needs a compare of sa and da; its result only
  -- selects between two terms in the last level (timing round 2026-12-16;
  -- the parts are kept signals, else synthesis merges them again)
  function factor(sel : sel_t; s, d, sa, da : byte_t; alpha : boolean) return byte_t is
    variable r : byte_t;
  begin
    r := sel8(sel(1)) or (sel8(sel(2)) and s) or (sel8(sel(3)) and not s) or
         (sel8(sel(4)) and sa) or (sel8(sel(5)) and not sa) or (sel8(sel(6)) and da) or
         (sel8(sel(7)) and not da) or (sel8(sel(8)) and d) or (sel8(sel(9)) and not d);
    if alpha then
      return r or sel8(sel(10));
    end if;
    return r;
  end function factor;

  signal ss, ds : sel_t;
  signal sf_pre, df_pre : factor_array_t;
  -- sa < 255 - da, one compare for each color channel (timing: one compare drove the 24 factor bits
  -- -0.7 ns with 2.4 ns of route)
  signal sat_lt : std_logic_vector(0 to 2);
  attribute keep : string;
  attribute keep of sf_pre, df_pre : signal is "true";
  -- dont_touch: with keep synthesis merged the three compares into one
  -- (one sat_lt with fanout 25, 1.65 ns of route into the factors)
  attribute dont_touch : string;
  attribute dont_touch of sat_lt : signal is "true";
  signal nda_k : unsigned(7 downto 0);
  attribute keep of nda_k : signal is "true";
  -- the factors are fabric registers next to their last LUT, not the B
  -- registers of the DSPs (the path a4 table ->
  -- compare -> factor ended at the DSP input with about 0.8 ns route and
  -- 0.45 ns setup); the DSP multiplies from them into its M register
  attribute keep of sf, df : signal is "true";
begin
  ss <= decode(src_factor_i);
  ds <= decode(dst_factor_i);
  -- three forms of sa < 255 - da (8 bits: not da = 255 - da), so that synthesis keeps three compares (with the
  -- same form it merged them in spite of dont_touch and copied the result through a LUT1)
  sat_lt(0) <= '1' when unsigned(src_i(31 downto 24)) < not unsigned(dst_i(31 downto 24)) else '0';
  sat_lt(1) <= '1' when unsigned(dst_i(31 downto 24)) < not unsigned(src_i(31 downto 24)) else '0';
  -- the form of 0 against a kept copy of 255 - da (the sum sa + da < 255 had 5 levels)
  nda_k <= not unsigned(dst_i(31 downto 24));
  sat_lt(2) <= '1' when unsigned(src_i(31 downto 24)) < nda_k else '0';
  pre_g : for k in 0 to 3 generate
    sf_pre(k) <= factor(ss, unsigned(src_i(8*k+7 downto 8*k)), unsigned(dst_i(8*k+7 downto 8*k)),
                        unsigned(src_i(31 downto 24)), unsigned(dst_i(31 downto 24)), k = 3);
    df_pre(k) <= factor(ds, unsigned(src_i(8*k+7 downto 8*k)), unsigned(dst_i(8*k+7 downto 8*k)),
                        unsigned(src_i(31 downto 24)), unsigned(dst_i(31 downto 24)), k = 3);
  end generate pre_g;

  pipe : process(clk_i)
    variable sa, da, sat : byte_t;
    variable total : unsigned(24 downto 0);
    variable up : unsigned(0 downto 0);
    variable r : unsigned(9 downto 0);
  begin
    if rising_edge(clk_i) then
      src <= src_i;
      dst <= dst_i;
      sa := unsigned(src_i(31 downto 24));
      da := unsigned(dst_i(31 downto 24));
      for k in 0 to 3 loop
        if k < 3 then
          if sat_lt(k) = '1' then sat := sa; else sat := not da; end if;
          sf(k) <= sf_pre(k) or (sel8(ss(10)) and sat);
          df(k) <= df_pre(k) or (sel8(ds(10)) and sat);
        else
          sf(k) <= sf_pre(k);
          df(k) <= df_pre(k);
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
