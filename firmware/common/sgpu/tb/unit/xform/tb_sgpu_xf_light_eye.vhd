-- sgpu_xf_light_eye, a vertex with normalization directly after a vertex
-- without: the normal must be the normal of the second vertex. The module is not used by
-- sgpu_core. Make target: run-xf-light-eye.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.sgpu_xf_pkg.all;
entity tb_sgpu_xf_light_eye is
  generic (
    G_SEED    : integer := 7;      -- G_SEED and G_OUT_DIR: from the Makefile, not used
    G_OUT_DIR : string  := "."
    );
end entity;
architecture sim of tb_sgpu_xf_light_eye is
  signal clk : std_logic := '0';
  signal start, nrm, busy, done, ovf : std_logic := '0';
  signal mv : xf_s32_arr(0 to 11) := (0 => x"00010000", 5 => x"00010000", 10 => x"00010000", others => (others => '0'));
  signal nm : xf_s32_arr(0 to 8) := (0 => x"00010000", 4 => x"00010000", 8 => x"00010000", others => (others => '0'));
  signal v, n : xf_s32_arr(0 to 2) := (others => (others => '0'));
  signal vo : std_logic_vector(95 downto 0);
  signal no : std_logic_vector(140 downto 0);
  signal stop : boolean := false;
begin
  clk <= not clk after 5 ns when not stop;
  dut : entity work.sgpu_xf_light_eye
    port map (clk, '0', start, nrm, mv, nm, v, n, busy, done, ovf, vo, no);
  process
    variable ref : std_logic_vector(140 downto 0);
    variable c : natural;
    procedure run(nx, ny, nz : integer; normalize : std_logic) is
    begin
      n(0) <= to_signed(nx, 32); n(1) <= to_signed(ny, 32); n(2) <= to_signed(nz, 32);
      nrm <= normalize; start <= '1';
      wait until rising_edge(clk);
      start <= '0'; c := 0;
      loop
        wait until rising_edge(clk);
        c := c + 1;
        exit when done = '1';
      end loop;
      wait until rising_edge(clk);   -- busy_o = 0
      assert busy = '0' severity failure;
    end procedure;
  begin
    wait until rising_edge(clk);
    -- reference: (0, 3, 4) normalized, after a long pause
    run(0, 3*65536, 4*65536, '1');
    ref := no;
    report "reference clocks " & integer'image(c) & " normal z y x " & to_hstring(ref);
    for i in 1 to 300 loop wait until rising_edge(clk); end loop;
    -- a vertex without normalization, then at once a vertex with it
    run(5*65536, 0, 0, '0');
    report "no normalize: clocks " & integer'image(c);
    run(0, 3*65536, 4*65536, '1');
    report "second: clocks " & integer'image(c) & " normal " & to_hstring(no);
    assert no = ref report "FAIL: the normal after a vertex without normalization is not the normal of this vertex" severity error;
    if no = ref then report "PASS"; end if;
    stop <= true;
    wait;
  end process;
end architecture;
