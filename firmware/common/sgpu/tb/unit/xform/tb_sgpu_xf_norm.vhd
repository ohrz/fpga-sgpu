library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;

entity tb_sgpu_xf_norm is
  generic (G_VECTORS : string);
end entity tb_sgpu_xf_norm;

architecture sim of tb_sgpu_xf_norm is
  signal clk : std_logic := '0';
  signal start, busy, done : std_logic := '0';
  signal vector_in : std_logic_vector(140 downto 0) := (others => '0');
  signal unit_vector : std_logic_vector(53 downto 0);
  signal length : unsigned(46 downto 0);
begin
  clk <= not clk after 3.333 ns;
  dut : entity work.sgpu_xf_norm
    port map (clk, '0', start, vector_in, busy, done, unit_vector, length);

  stim : process
    file vectors : text open read_mode is G_VECTORS;
    variable row : line;
    variable input_word, expected_length : std_logic_vector(47 downto 0);
    variable expected_component : integer;
    variable expected_vector : std_logic_vector(unit_vector'range);
    variable count : natural := 0;
  begin
    while not endfile(vectors) loop
      readline(vectors, row);
      wait until falling_edge(clk);
      assert busy = '0' severity failure;
      for i in 0 to 2 loop
        hread(row, input_word);
        vector_in(47*i+46 downto 47*i) <= input_word(46 downto 0);
      end loop;
      for i in 0 to 2 loop
        read(row, expected_component);
        expected_vector(18*i+17 downto 18*i) := std_logic_vector(to_signed(expected_component, 18));
      end loop;
      hread(row, expected_length);
      start <= '1';
      wait until falling_edge(clk);
      start <= '0';
      for i in 0 to 140 loop
        exit when done = '1';
        wait until falling_edge(clk);
      end loop;
      assert done = '1' and unit_vector = expected_vector and length = unsigned(expected_length)
        report "norm mismatch at vector " & integer'image(count)
        severity failure;
      count := count + 1;
    end loop;
    assert count > 0 severity failure;
    report "tb_sgpu_xf_norm: PASS (" & integer'image(count) & " vectors)";
    std.env.finish;
    wait;
  end process stim;
end architecture sim;
