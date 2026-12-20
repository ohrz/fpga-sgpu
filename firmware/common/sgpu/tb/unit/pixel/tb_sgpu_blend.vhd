-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_blend
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_blend.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   All 65536 pairs of alpha A and video value V, each with three overlay
--   values C (0, A / 2, A) on the three components. The reference does not
--   use f_div255: round(V * (255 - A) / 255) = (2 * V * (255 - A) + 255)
--   div 510 (no tie is possible, 255 is odd). Also checks the latency of 3
--   clocks with the sideband.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_sgpu_blend is
  generic (G_SEED : integer := 7; G_OUT_DIR : string := ".");
end entity tb_sgpu_blend;

architecture sim of tb_sgpu_blend is
  constant C_LAT : natural := 3;
  signal clk    : std_logic := '0';
  signal done   : boolean := false;
  signal chk_done : boolean := false;
  signal ovl    : std_logic_vector(31 downto 0) := (others => '0');
  signal vid    : std_logic_vector(23 downto 0) := (others => '0');
  signal side   : std_logic_vector(19 downto 0) := (others => '0');
  signal vid_o  : std_logic_vector(23 downto 0);
  signal side_o : std_logic_vector(19 downto 0);

  function ref(c, v, a : natural) return natural is
    variable r : natural;
  begin
    r := c + (2 * v * (255 - a) + 255) / 510;
    if r > 255 then
      r := 255;
    end if;
    return r;
  end function ref;
begin
  clk <= not clk after 5 ns when not done;

  dut : entity work.sgpu_blend
    generic map (G_SIDE_BITS => 20)
    port map (clk, ovl, vid, side, vid_o, side_o);

  stim : process
    variable n : natural := 0;
  begin
    for a in 0 to 255 loop
      for v in 0 to 255 loop
        wait until rising_edge(clk);
        ovl  <= std_logic_vector(to_unsigned(a, 8) & to_unsigned(0, 8) & to_unsigned(a / 2, 8)
                                 & to_unsigned(a, 8));
        vid  <= std_logic_vector(to_unsigned(v, 8) & to_unsigned(v, 8) & to_unsigned(v, 8));
        side <= std_logic_vector(to_unsigned(a * 256 + v, 20));
        n    := n + 1;
      end loop;
    end loop;
    for i in 0 to C_LAT + 1 loop
      wait until rising_edge(clk);
    end loop;
    assert chk_done report "the check process did not see all outputs" severity failure;
    report "tb_sgpu_blend: PASS (" & integer'image(n) & " pairs)";
    done <= true;
    wait;
  end process stim;

  check : process
    variable a, v, cnt : natural := 0;
  begin
    -- the first input is at the first rising edge; it comes out C_LAT edges later
    for i in 0 to C_LAT loop
      wait until rising_edge(clk);
    end loop;
    while cnt < 65536 loop
      wait until falling_edge(clk);
      a := to_integer(unsigned(side_o)) / 256;
      v := to_integer(unsigned(side_o)) mod 256;
      assert to_integer(unsigned(side_o)) = cnt
        report "sideband latency: got " & integer'image(to_integer(unsigned(side_o)))
               & ", expected " & integer'image(cnt) severity failure;
      assert to_integer(unsigned(vid_o(23 downto 16))) = ref(0, v, a)
        and to_integer(unsigned(vid_o(15 downto 8))) = ref(a / 2, v, a)
        and to_integer(unsigned(vid_o(7 downto 0))) = ref(a, v, a)
        report "blend A=" & integer'image(a) & " V=" & integer'image(v) severity failure;
      if a = 0 then
        assert to_integer(unsigned(vid_o(23 downto 16))) = v report "A=0 must give V" severity failure;
      end if;
      if a = 255 then
        assert to_integer(unsigned(vid_o(7 downto 0))) = 255 report "A=255 must give C" severity failure;
      end if;
      cnt := cnt + 1;
      wait until rising_edge(clk);
    end loop;
    chk_done <= true;
    wait;
  end process check;
end architecture sim;
