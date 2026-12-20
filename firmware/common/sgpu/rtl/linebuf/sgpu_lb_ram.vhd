-------------------------------------------------------------------------------
-- Title      : Line buffer RAM of one pixel lane
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_lb_ram.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent (inferred true dual port block RAM)
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   A true dual port RAM with two independent clocks. doc/ARCHITECTURE.md
--   section 8.1.
--
--   Port A (fill clock): read or write in each clock (a_en_i). The read data
--   comes one clock after the address (a_q_o; G_A_REG: two clocks, through
--   the output register of the RAM). A write does not change a_q_o
--   (NO_CHANGE). The fill unit uses this port for read-modify-write.
--
--   Port B (pixel clock): read with clear. When b_en_i is 1, the port reads
--   the word at b_addr_i and, if b_clr_i is 1, writes zero to the same word
--   in the same clock (READ_FIRST). b_q_o is the old word one clock later
--   (G_B_REG: two clocks later, through the output register of the RAM).
--   Thus the pixel engine leaves each bank empty after the output of its
--   line, and the fill side needs no clear pass.
--
--   The two ports must not use the same address at the same time. The line
--   buffer makes sure of this: the bank bit is the address MSB, and each
--   bank belongs to one side only (sgpu_line_buffer.vhd).
--
--   The RAM is a shared variable (the inference template of UG901 for two
--   write ports). The analysis options of the Makefile permit it in VHDL-2008.
--   GHDL and Vivado give a warning for it (protected type). This is expected.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_lb_ram is
  generic (
    G_ADDR_BITS : positive := 10;
    G_WIDTH     : positive := 32;
    G_B_REG     : boolean  := false;  -- output register of port B (b_q_o two clocks after the read)
    G_A_REG     : boolean  := false   -- output register of port A (a_q_o two clocks after the read)
    );
  port (
    a_clk_i  : in  std_logic;
    a_en_i   : in  std_logic;
    a_we_i   : in  std_logic;
    a_addr_i : in  unsigned(G_ADDR_BITS-1 downto 0);
    a_d_i    : in  std_logic_vector(G_WIDTH-1 downto 0);
    a_q_o    : out std_logic_vector(G_WIDTH-1 downto 0);

    b_clk_i  : in  std_logic;
    b_en_i   : in  std_logic;
    b_clr_i  : in  std_logic;
    b_addr_i : in  unsigned(G_ADDR_BITS-1 downto 0);
    b_q_o    : out std_logic_vector(G_WIDTH-1 downto 0)
    );
end entity sgpu_lb_ram;

architecture rtl of sgpu_lb_ram is

  type ram_t is array (0 to 2**G_ADDR_BITS-1) of std_logic_vector(G_WIDTH-1 downto 0);
  shared variable ram : ram_t := (others => (others => '0'));

  attribute ram_style        : string;
  attribute ram_style of ram : variable is "block";

  signal a_q : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');
  signal b_q : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');

begin

  port_a : process(a_clk_i)
  begin
    if rising_edge(a_clk_i) then
      if a_en_i = '1' then
        if a_we_i = '1' then
          ram(to_integer(a_addr_i)) := a_d_i;
        else
          a_q <= ram(to_integer(a_addr_i));
        end if;
      end if;
    end if;
  end process port_a;

  port_b : process(b_clk_i)
  begin
    if rising_edge(b_clk_i) then
      if b_en_i = '1' then
        b_q <= ram(to_integer(b_addr_i));
        if b_clr_i = '1' then
          ram(to_integer(b_addr_i)) := (others => '0');
        end if;
      end if;
    end if;
  end process port_b;

  a_reg_g : if G_A_REG generate
    signal a_q_r : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');
  begin
    process(a_clk_i)
    begin
      if rising_edge(a_clk_i) then
        a_q_r <= a_q;
      end if;
    end process;
    a_q_o <= a_q_r;
  else generate
    a_q_o <= a_q;
  end generate a_reg_g;

  -- G_B_REG: the output register of the block RAM (DOB_REG), no logic between the RAM and it
  b_reg_g : if G_B_REG generate
    signal b_q_r : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');
  begin
    process(b_clk_i)
    begin
      if rising_edge(b_clk_i) then
        b_q_r <= b_q;
      end if;
    end process;
    b_q_o <= b_q_r;
  else generate
    b_q_o <= b_q;
  end generate b_reg_g;

end architecture rtl;
