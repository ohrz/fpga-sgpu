library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;

entity tb_sgpu_xf_pow is
  generic (G_VECTORS : string);
end entity tb_sgpu_xf_pow;

architecture sim of tb_sgpu_xf_pow is
  signal clk : std_logic := '0';
  signal rst, start, busy, done : std_logic := '0';
  signal base : signed(31 downto 0) := (others => '0');
  signal exponent : unsigned(23 downto 0) := (others => '0');
  signal result : unsigned(16 downto 0);
begin
  clk <= not clk after 3.333 ns;
  dut : entity work.sgpu_xf_pow
    port map (clk, rst, start, base, exponent, busy, done, result);

  stim : process
    file vectors : text open read_mode is G_VECTORS;
    variable row : line;
    variable x, e, expected : integer;
    variable count : natural := 0;
  begin
    while not endfile(vectors) loop
      readline(vectors, row);
      read(row, x);
      read(row, e);
      read(row, expected);
      wait until falling_edge(clk);
      assert busy = '0' severity failure;
      base <= to_signed(x, base'length);
      exponent <= to_unsigned(e, exponent'length);
      start <= '1';
      wait until falling_edge(clk);
      start <= '0';
      for i in 0 to 104 loop
        exit when done = '1';
        wait until falling_edge(clk);
      end loop;
      assert done = '1' and result = expected
        report "pow mismatch: base" & integer'image(x) & ", exponent" & integer'image(e)
          & ", expected" & integer'image(expected) & ", got" & integer'image(to_integer(result))
        severity failure;
      count := count + 1;
    end loop;
    assert count > 0 severity failure;
    report "tb_sgpu_xf_pow: PASS (" & integer'image(count) & " vectors)";
    std.env.finish;
    wait;
  end process stim;
end architecture sim;
