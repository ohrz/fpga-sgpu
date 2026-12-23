-- Random test of sgpu_xf_recip with recip_in against (2^40 + den / 2) / den (2^24 for den <= 65536): den of each bit length
-- 1 .. 45, the values near the powers of two and near 65536 and 2^41. Checks also the clocks (13 steps or less).
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use work.sgpu_xf_recip_pkg.all;

entity tb_sgpu_xf_recip is
  generic (G_SEED : integer := 7; G_N : natural := 200000; G_OUT_DIR : string := ".");
end entity tb_sgpu_xf_recip;

architecture sim of tb_sgpu_xf_recip is
  signal clk, go, sat, free, quiet, we : std_logic := '0';
  signal den, d : unsigned(44 downto 0) := (others => '0');
  signal w  : unsigned(43 downto 0);
  signal m  : unsigned(3 downto 0);
  signal bl : unsigned(5 downto 0) := (others => '0');
  signal q  : std_logic_vector(24 downto 0);
  signal stop : boolean := false;
begin
  clk <= not clk after 5 ns when not stop;
  recip_in(den, bl, sat, d, w, m);
  dut : entity work.sgpu_xf_recip
    port map (clk_i => clk, rst_i => '0', go_i => go, d_i => d, w_i => w, m_i => m, sat_i => sat, free_o => free,
              quiet_o => quiet, we_o => we, q_o => q);
  main : process
    variable s1 : positive := G_SEED + 1;
    variable s2 : positive := 77;
    variable r  : real;
    variable x  : unsigned(44 downto 0);
    variable e  : unsigned(44 downto 0);
    variable n, c, sum : natural := 0;
  begin
    wait until rising_edge(clk);
    for i in 1 to G_N loop
      for b in x'range loop
        uniform(s1, s2, r);
        x(b) := '1' when r < 0.5 else '0';
      end loop;
      uniform(s1, s2, r);
      n := integer(trunc(r * 45.0)) mod 45;          -- the highest bit
      x(44 downto n) := (others => '0');
      x(n) := '1';
      uniform(s1, s2, r);
      if r < 0.1 then
        x := shift_left(to_unsigned(1, 45), n) + integer(trunc(r * 40.0));
      elsif r < 0.2 and n > 0 then
        x := shift_left(to_unsigned(1, 45), n) - 1 - integer(trunc((r - 0.1) * 10.0));
      elsif r < 0.3 then
        x := to_unsigned(65530 + integer(trunc((r - 0.2) * 120.0)), 45);
      end if;
      if x = 0 then x := to_unsigned(1, 45); end if;
      den <= x;
      n := 0;
      for b in 0 to 44 loop
        if x(b) = '1' then n := b + 1; end if;
      end loop;
      bl  <= to_unsigned(n, 6);
      sat <= '1' when x <= 65536 else '0';
      go  <= '1';
      wait until rising_edge(clk);
      go  <= '0';
      den <= (others => 'X');
      c := 0;
      loop
        wait until rising_edge(clk);
        exit when we = '1';
        c := c + 1;
      end loop;
      sum := sum + c;
      e := shift_left(to_unsigned(1, 45), 40) + shift_right(x, 1);
      e := e / x;
      if x <= 65536 then e := to_unsigned(2**24, 45); end if;
      assert unsigned(q) = e(24 downto 0) report "den " & to_hstring(x) & ": " & to_hstring(q) & ", expected "
        & to_hstring(e) severity failure;
      assert c <= 13 report "too many clocks" severity failure;
    end loop;
    report "tb_sgpu_xf_recip: PASS (" & integer'image(G_N) & " divisions, " & integer'image(sum) & " steps)";
    stop <= true;
    wait;
  end process main;
end architecture sim;
