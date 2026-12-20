library ieee;
use ieee.std_logic_1164.all;

entity tb_sgpu_hud_overlay is
end entity;

architecture sim of tb_sgpu_hud_overlay is
  signal core_clk, vid_clk, core_rst, vid_rst, wr, busy : std_logic := '0';
  signal de, hs, vs, out_de, out_hs, out_vs : std_logic := '0';
  signal addr : std_logic_vector(11 downto 0) := (others => '0');
  signal data : std_logic_vector(31 downto 0) := (others => '0');
  signal rgb : std_logic_vector(23 downto 0);
  constant C_RGB : std_logic_vector(23 downto 0) := x"864220";
  constant C_DARK : std_logic_vector(23 downto 0) := x"432110";
  constant C_LATENCY : positive := 4; -- timing register, RAM read, RAM output register, mix register
begin
  core_clk <= not core_clk after 3 ns;
  vid_clk <= not vid_clk after 5 ns;
  dut : entity work.sgpu_hud_overlay
    port map (core_clk, core_rst, wr, addr, data, busy, vid_clk, vid_rst,
              de, hs, vs, C_RGB, out_de, out_hs, out_vs, rgb);

  watchdog : process
  begin
    wait for 10 us;
    assert false report "test timeout" severity failure;
    wait;
  end process;

  test : process
    procedure write_reg(a : std_logic_vector(11 downto 0); d : std_logic_vector(31 downto 0)) is
    begin
      wait until falling_edge(core_clk);
      addr <= a;
      data <= d;
      wr <= '1';
      wait until rising_edge(core_clk);
      wr <= '0';
      wait for 1 ns;
    end procedure;

    procedure new_frame is
    begin
      wait until falling_edge(vid_clk);
      de <= '0';
      hs <= '1';
      vs <= '1';
      for i in 1 to C_LATENCY - 1 loop
        wait until falling_edge(vid_clk);
      end loop;
      assert out_hs = '0' and out_vs = '0' report "video sideband too early" severity failure;
      wait until falling_edge(vid_clk);
      assert out_de = '0' and out_hs = '1' and out_vs = '1' report "video sideband delay" severity failure;
      hs <= '0';
      vs <= '0';
      for i in 1 to C_LATENCY loop
        wait until falling_edge(vid_clk);
      end loop;
    end procedure;

    -- 4 input pixels; the output of pixel k follows C_LATENCY clocks after its input
    procedure line(a, b, c, d : std_logic_vector(23 downto 0)) is
      type quad_t is array (0 to 3) of std_logic_vector(23 downto 0);
      constant want : quad_t := (a, b, c, d);
    begin
      wait until falling_edge(vid_clk);
      de <= '1';
      for n in 1 to C_LATENCY + 4 loop
        wait until falling_edge(vid_clk);
        if n = 4 then
          de <= '0';
        end if;
        if n < C_LATENCY then
          assert out_de = '0' report "pixel too early" severity failure;
        elsif n < C_LATENCY + 4 then
          assert out_de = '1' and out_hs = '0' and out_vs = '0' and rgb = want(n - C_LATENCY)
            report "pixel " & integer'image(n - C_LATENCY) severity failure;
        else
          assert out_de = '0' and rgb = C_RGB report "blanking" severity failure;
        end if;
      end loop;
    end procedure;
  begin
    core_rst <= '1';
    vid_rst <= '1';
    wait for 40 ns;
    core_rst <= '0';
    vid_rst <= '0';
    new_frame;
    line(C_RGB, C_RGB, C_RGB, C_RGB);

    write_reg(x"288", x"00000000");
    write_reg(x"28C", x"000000E4"); -- transparent, dark, white, cyan
    write_reg(x"28C", x"00000000"); -- auto-increment to word 1
    write_reg(x"288", x"00000018");
    write_reg(x"28C", x"00000055"); -- next mask row
    write_reg(x"280", x"00000003");
    assert busy = '1' report "commit did not become pending" severity failure;
    write_reg(x"288", x"00000000");
    write_reg(x"28C", x"FFFFFFFF"); -- ignored while busy
    new_frame;
    line(C_RGB, C_DARK, x"FFFFFF", x"80FFFF");
    assert busy = '0' report "commit not acknowledged" severity failure;
    line(C_DARK, C_DARK, C_DARK, C_DARK);

    write_reg(x"284", x"00000001"); -- x = 1, y = 0
    write_reg(x"288", x"00000000");
    write_reg(x"28C", x"0000003B"); -- cyan, white, cyan
    write_reg(x"280", x"00000003");
    assert busy = '1' report "second commit became visible during the frame" severity failure;
    new_frame;
    line(C_RGB, x"80FFFF", x"FFFFFF", x"80FFFF");

    write_reg(x"284", x"00001FFF"); -- the offscreen origin must not wrap to the left
    write_reg(x"280", x"00000003");
    new_frame;
    line(C_RGB, C_RGB, C_RGB, C_RGB);

    write_reg(x"280", x"00000002"); -- disable at next frame
    new_frame;
    line(C_RGB, C_RGB, C_RGB, C_RGB);
    report "tb_sgpu_hud_overlay: PASS";
    std.env.finish;
  end process;
end architecture;
