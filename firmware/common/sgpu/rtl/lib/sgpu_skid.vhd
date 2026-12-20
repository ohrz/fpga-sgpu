-------------------------------------------------------------------------------
-- Title      : Two-entry first-word-fall-through buffer, data in shift registers
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_skid.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-02
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Data part of a two-entry buffer: push_i shifts d_i in. With one entry q_o is
--   the entry pushed last, with two entries (two_i = 1) the one before. q_o is
--   read from the shift registers (SRL) without an output register; the control
--   (valid flags, push and pop) is in the component that uses it. Bits that must
--   have a register output are kept outside.
--   G_SRL false: the two entries are flip flops and q_o is a 2:1 mux (timing:
--   the address to output delay of an SRL and the fanout of two_i into its
--   address pins were the worst paths of the triangle setup in an earlier build; costs
--   2 G_WIDTH flip flops, no LUT more).
--   G_RAM: the two entries are a distributed RAM of two
--   slots, no flip flop. push_i writes d_i into slot wsel_i, q_o is slot rsel_i
--   (two_i is not used). The caller keeps the slots of its stages in registers,
--   thus the read address is a register and not a select of the data.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_skid is
  generic (
    G_WIDTH : positive := 64;
    G_SRL   : boolean  := true;
    G_RAM   : boolean  := false
    );
  port (
    clk_i  : in  std_logic;
    push_i : in  std_logic;
    d_i    : in  std_logic_vector(G_WIDTH-1 downto 0);
    two_i  : in  std_logic := '0';
    -- G_RAM: the slot of the write and of the read
    wsel_i : in  std_logic := '0';
    rsel_i : in  std_logic := '0';
    q_o    : out std_logic_vector(G_WIDTH-1 downto 0)
    );
end entity sgpu_skid;

architecture rtl of sgpu_skid is
  type regs_t is array (0 to 3) of std_logic_vector(G_WIDTH-1 downto 0);
  signal regs : regs_t;
  signal sel : unsigned(1 downto 0);
  attribute shreg_extract : string;
  attribute shreg_extract of regs : signal is "yes";
  attribute keep : string;
  attribute keep of sel : signal is "true";   -- depth 4: else the synthesis builds flip flops
begin

  ram_g : if G_RAM generate
    type mem_t is array (0 to 1) of std_logic_vector(G_WIDTH-1 downto 0);
    signal mem : mem_t;
    attribute ram_style : string;
    attribute ram_style of mem : signal is "distributed";
  begin
    sel <= (others => '0');
    wr_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if push_i = '1' then
          mem(to_integer(unsigned'("" & wsel_i))) <= d_i;
        end if;
      end if;
    end process wr_p;
    q_o <= mem(to_integer(unsigned'("" & rsel_i)));
  elsif G_SRL generate
    sel <= "0" & two_i;

    shift_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if push_i = '1' then
          regs <= d_i & regs(0 to 2);
        end if;
      end if;
    end process shift_p;

    q_o <= regs(to_integer(sel));
  else generate
    signal r0, r1 : std_logic_vector(G_WIDTH-1 downto 0);
  begin
    sel <= (others => '0');
    ff_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        if push_i = '1' then
          r0 <= d_i;
          r1 <= r0;
        end if;
      end if;
    end process ff_p;

    q_o <= r1 when two_i = '1' else r0;
  end generate ram_g;

end architecture rtl;
