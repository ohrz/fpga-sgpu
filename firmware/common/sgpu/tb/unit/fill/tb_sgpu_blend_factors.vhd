library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity tb_sgpu_blend_factors is
end entity tb_sgpu_blend_factors;

architecture sim of tb_sgpu_blend_factors is
  signal clk : std_logic := '0';
  signal src, dst, pixel : argb_t := (others => '0');
  signal sf, df : unsigned(3 downto 0) := (others => '0');

  function reference(mode, s, d, sa, da : natural; alpha : boolean) return natural is
    type factors_t is array (0 to 10) of natural;
    variable f : factors_t := (0, 255, s, 255-s, sa, 255-sa, da, 255-da, d, 255-d, minimum(sa, 255-da));
  begin
    if alpha then
      f(10) := 255;
    end if;
    return f(mode);
  end function reference;
begin
  clk <= not clk after 3.333 ns;
  dut : entity work.sgpu_blend_factors
    port map (clk, src, dst, sf, df, pixel);

  stim : process
    type pixels_t is array (0 to 2) of argb_t;
    variable expected : pixels_t;
    variable lfsr : unsigned(31 downto 0) := x"F21B47C3";
    variable s, d : unsigned(31 downto 0);
    variable sc, dc, sa, da, n : natural;
    variable count : natural := 0;
  begin
    for pass in 0 to 257 loop
      for source_mode in 0 to 10 loop
        for dest_mode in 0 to 10 loop
          wait until falling_edge(clk);
          if count >= 3 then
            assert pixel = expected(count mod 3)
              report "blend factor mismatch at pixel " & integer'image(count-3) severity failure;
          end if;
          lfsr := lfsr(30 downto 0) & (lfsr(31) xor lfsr(21) xor lfsr(1) xor lfsr(0));
          s := lfsr;
          d := rotate_left(lfsr xor x"CA32EB57", 15);
          if pass = 0 then s := (others => '0'); end if;
          if pass = 1 then s := (others => '1'); end if;
          if pass = 2 then d := (others => '0'); end if;
          if pass = 3 then d := (others => '1'); end if;
          -- SRC_ALPHA, DST_ALPHA: 254*255 + {127,128} rounds to
          -- {254,255}. With 255*255 also check the carry into bit 24.
          if pass = 256 or pass = 257 then
            if pass = 256 then s := x"FEFFFFFF"; else s := x"FFFFFFFF"; end if;
            d := x"017F80FF";
          end if;
          sa := to_integer(s(31 downto 24));
          da := to_integer(d(31 downto 24));
          src <= std_logic_vector(s);
          dst <= std_logic_vector(d);
          sf <= to_unsigned(source_mode, sf'length);
          df <= to_unsigned(dest_mode, df'length);
          for k in 0 to 3 loop
            sc := to_integer(s(8*k+7 downto 8*k));
            dc := to_integer(d(8*k+7 downto 8*k));
            n := sc*reference(source_mode, sc, dc, sa, da, k = 3)
                 + dc*reference(dest_mode, sc, dc, sa, da, k = 3);
            expected(count mod 3)(8*k+7 downto 8*k) :=
              std_logic_vector(to_unsigned(minimum(255, (n+127)/255), 8));
          end loop;
          count := count + 1;
        end loop;
      end loop;
    end loop;
    for i in 0 to 2 loop
      wait until falling_edge(clk);
      assert pixel = expected((count+i) mod 3) severity failure;
    end loop;
    report "tb_sgpu_blend_factors: PASS (" & integer'image(count) & " pixels)";
    std.env.finish;
    wait;
  end process stim;
end architecture sim;
