-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_lb_ram
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_lb_ram.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Port A writes a pattern into bank 0 and reads it back. Port B (other
--   clock) reads bank 0 with clear and gets the pattern. A second read of
--   port B gets zero. Port A reads zero after the clear. At the same time,
--   port A writes bank 1 while port B clears bank 0: bank 1 keeps its data.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_sgpu_lb_ram is
  generic (G_SEED : integer := 7; G_OUT_DIR : string := ".");
end entity tb_sgpu_lb_ram;

architecture sim of tb_sgpu_lb_ram is
  constant C_AB : positive := 6;
  constant C_W  : positive := 32;
  signal a_clk  : std_logic := '0';
  signal b_clk  : std_logic := '0';
  signal a_en, a_we, b_en, b_clr : std_logic := '0';
  signal a_addr, b_addr : unsigned(C_AB-1 downto 0) := (others => '0');
  signal a_d, a_q, b_q  : std_logic_vector(C_W-1 downto 0) := (others => '0');
  signal done   : boolean := false;

  function pat(i : natural; bank : natural) return std_logic_vector is
  begin
    return std_logic_vector(to_unsigned(16#A5000000# / 2 + i * 7919 + bank * 65536, C_W));
  end function;
begin
  a_clk <= not a_clk after 3.333 ns when not done;
  b_clk <= not b_clk after 6.734 ns when not done;

  dut : entity work.sgpu_lb_ram
    generic map (G_ADDR_BITS => C_AB, G_WIDTH => C_W)
    port map (a_clk, a_en, a_we, a_addr, a_d, a_q, b_clk, b_en, b_clr, b_addr, b_q);

  stim : process
    constant C_HALF : natural := 2**(C_AB-1);
  begin
    -- port A: write bank 0, then read back
    for i in 0 to C_HALF-1 loop
      wait until rising_edge(a_clk);
      a_en <= '1'; a_we <= '1'; a_addr <= to_unsigned(i, C_AB); a_d <= pat(i, 0);
    end loop;
    -- port A readback (one clock latency)
    for i in 0 to C_HALF-1 loop
      wait until rising_edge(a_clk);
      a_en <= '1'; a_we <= '0'; a_addr <= to_unsigned(i, C_AB);
      wait until rising_edge(a_clk);
      a_en <= '0';
      wait until falling_edge(a_clk);
      assert a_q = pat(i, 0) report "port A readback " & integer'image(i) severity failure;
    end loop;

    -- port B clears bank 0 while port A writes bank 1
    for i in 0 to C_HALF-1 loop
      wait until rising_edge(b_clk);
      b_en <= '1'; b_clr <= '1'; b_addr <= to_unsigned(i, C_AB);
      wait until rising_edge(a_clk);
      a_en <= '1'; a_we <= '1'; a_addr <= to_unsigned(C_HALF + i, C_AB); a_d <= pat(i, 1);
      wait until rising_edge(b_clk);
      b_en <= '0'; b_clr <= '0';
      a_en <= '0';
      wait until falling_edge(b_clk);
      assert b_q = pat(i, 0) report "port B read with clear " & integer'image(i) severity failure;
    end loop;
    -- port B: bank 0 is zero now, bank 1 has the data
    for bank in 0 to 1 loop
      for i in 0 to C_HALF-1 loop
        wait until rising_edge(b_clk);
        b_en <= '1'; b_clr <= '0'; b_addr <= to_unsigned(bank * C_HALF + i, C_AB);
        wait until rising_edge(b_clk);
        b_en <= '0';
        wait until falling_edge(b_clk);
        if bank = 0 then
          assert unsigned(b_q) = 0 report "bank 0 not clear " & integer'image(i) severity failure;
        else
          assert b_q = pat(i, 1) report "bank 1 data " & integer'image(i) severity failure;
        end if;
      end loop;
    end loop;
    -- port A sees the clear too
    for i in 0 to C_HALF-1 loop
      wait until rising_edge(a_clk);
      a_en <= '1'; a_we <= '0'; a_addr <= to_unsigned(i, C_AB);
      wait until rising_edge(a_clk);
      a_en <= '0';
      wait until falling_edge(a_clk);
      assert unsigned(a_q) = 0 report "port A after clear " & integer'image(i) severity failure;
    end loop;
    report "tb_sgpu_lb_ram: PASS";
    done <= true;
    wait;
  end process stim;
end architecture sim;
