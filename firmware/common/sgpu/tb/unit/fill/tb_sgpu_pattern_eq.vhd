-- Equivalence of the pattern functions of the timing round 2026-12-16:
-- f_pattern_cfg(u, v, f_pat_cfg(m)) = f_pattern(u, v, m) for all mode words m
-- with bits 13:0 (type 0 gives 15) and random and swept u, v; f_a4 equals the
-- A4 alpha formula for all A and t. make run-pattern-eq
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.sgpu_pattern_pkg.all;
entity tb_sgpu_pattern_eq is
  generic (G_SEED : natural := 1; G_OUT_DIR : string := ".");   -- G_OUT_DIR: not used
end entity;
architecture sim of tb_sgpu_pattern_eq is
begin
  process
    variable lfsr : unsigned(31 downto 0) := x"9E3779B9" xor to_unsigned(G_SEED, 32);
    variable u, v, m : unsigned(15 downto 0);
    variable n : natural := 0;
    variable x : unsigned(17 downto 0);
  begin
    for mode in 0 to 16383 loop
      m := to_unsigned(mode, 16);
      if m(2 downto 0) = "000" then
        assert f_pattern_cfg(lfsr(15 downto 0), lfsr(31 downto 16), f_pat_cfg(m)) = 15 report "type 0 not 15" severity failure;
      else
        for i in 0 to 63 loop
          lfsr := lfsr(30 downto 0) & (lfsr(31) xor lfsr(21) xor lfsr(1) xor lfsr(0));
          lfsr := lfsr(30 downto 0) & (lfsr(31) xor lfsr(21) xor lfsr(1) xor lfsr(0));
          u := lfsr(15 downto 0); v := lfsr(31 downto 16);
          if i < 8 then u := to_unsigned(i * 300 + 2100, 16); end if;   -- gradient thresholds
          if i = 8 then u := x"8000"; end if;
          if i = 9 then u := x"7FFF"; end if;
          assert f_pattern(u, v, m) = f_pattern_cfg(u, v, f_pat_cfg(m))
            report "pattern differs: mode " & to_hstring(m) & " u " & to_hstring(u) & " v " & to_hstring(v) severity failure;
          n := n + 1;
        end loop;
        for uu in 0 to 2300 loop   -- all small u (gradient, k <= 7)
          u := to_unsigned(uu, 16);
          assert f_pattern(u, v, m) = f_pattern_cfg(u, v, f_pat_cfg(m)) report "pattern differs (u sweep)" severity failure;
        end loop;
      end if;
    end loop;
    for a in 0 to 255 loop
      for t in 0 to 15 loop
        x := resize(to_unsigned(a, 8) * (to_unsigned(t, 4) * to_unsigned(17, 5)), 18) + 128;
        x := x + shift_right(x, 8);
        assert x(15 downto 8) = f_a4(to_unsigned(a, 8), t) report "a4 differs" severity failure;
      end loop;
    end loop;
    report "tb_sgpu_pattern_eq PASS (" & integer'image(n) & " random pattern cases)";
    wait;
  end process;
end architecture;
