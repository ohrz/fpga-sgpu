-- Random test of sgpu_cnt_bank against 32-bit counters: random increments (0 .. 1 or 0 .. 3), counters that count in each
-- clock, clears, and reads with a distance of 3 clocks or more. nvc --std=2008 -a rtl/lib/sgpu_cnt_bank.vhd
-- tb/unit/lib/tb_sgpu_cnt_bank.vhd -e tb_sgpu_cnt_bank -r
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

entity tb_sgpu_cnt_bank is
  generic (G_SEED : integer := 7; G_CLOCKS : natural := 300000; G_OUT_DIR : string := ".");
end entity tb_sgpu_cnt_bank;

architecture sim of tb_sgpu_cnt_bank is
  constant C_F : natural := 7;
  constant C_L : natural := 29;
  type m_t is array (0 to 31) of unsigned(31 downto 0);
  signal clk : std_logic := '0';
  signal clr, rd : std_logic := '0';
  signal inc : std_logic_vector(95 downto 0) := (others => '0');
  signal a : unsigned(4 downto 0) := (others => '0');
  signal q : std_logic_vector(31 downto 0);
  signal stop : boolean := false;
begin
  clk <= not clk after 5 ns when not stop;
  dut : entity work.sgpu_cnt_bank
    generic map (G_FIRST => C_F, G_LAST => C_L)
    port map (clk_i => clk, clr_i => clr, inc_i => inc, rd_i => rd, a_i => a, q_o => q);
  main : process
    variable s1, s2 : positive := 1;
    variable m : m_t := (others => (others => '0'));
    variable rd_d : boolean := false;
    variable ad   : natural := 0;
    variable md   : unsigned(31 downto 0);
    variable gap, reads, clears : natural := 0;
    impure function rnd(n : positive) return natural is
      variable r : real;
    begin
      uniform(s1, s2, r);
      return integer(trunc(r * real(n))) mod n;
    end function rnd;
  begin
    s1 := G_SEED + 1;
    for c in 1 to G_CLOCKS loop
      clr <= '0';
      if rnd(3000) = 0 then clr <= '1'; end if;
      for k in C_F to C_L loop
        inc(3*k+2 downto 3*k) <= "000";
        if k < C_F + 3 or rnd(1 + k) = 0 then inc(3*k) <= '1'; end if;
        if k mod 8 = 1 and k >= C_F + 3 and rnd(8) = 0 then inc(3*k+2 downto 3*k) <= std_logic_vector(to_unsigned(rnd(6), 3)); end if;
      end loop;
      rd <= '0';
      if gap >= 2 and rnd(3) = 0 then
        rd  <= '1';
        a   <= to_unsigned(C_F + rnd(C_L - C_F + 1), 5);
        gap := 0;
      else
        gap := gap + 1;
      end if;
      wait until rising_edge(clk);
      if rd_d then
        reads := reads + 1;
        assert unsigned(q) = md report "counter " & integer'image(ad) & " is " & to_hstring(q)
          & ", expected " & to_hstring(md) severity failure;
      end if;
      rd_d := rd = '1' and clr = '0';
      ad   := to_integer(a);
      md   := m(ad);
      for k in C_F to C_L loop
        m(k) := m(k) + unsigned(inc(3*k+2 downto 3*k));
        if clr = '1' then m(k) := (others => '0'); end if;
      end loop;
      if clr = '1' then clears := clears + 1; end if;
    end loop;
    report "tb_sgpu_cnt_bank: PASS (" & integer'image(reads) & " reads, " & integer'image(clears) & " clears)";
    stop <= true;
    wait;
  end process main;
end architecture sim;
