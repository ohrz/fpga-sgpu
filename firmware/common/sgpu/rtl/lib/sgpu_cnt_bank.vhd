-------------------------------------------------------------------------------
-- Title      : Bank of 32-bit event counters in distributed RAM
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_cnt_bank.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-22
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The counters G_FIRST .. G_LAST (at most 0 .. 31). Counter k adds inc_i(3 k + 2 .. 3 k) in each clock. It has
--   a low part of G_LOW bits in flip-flops and the 32-bit value in one RAM for all counters. One adder goes through
--   the counters in turn: value(k) = value(k) + low(k), and low(k) starts again with the increment of this clock.
--   A read (rd_i, a_i) takes the place of one step of this scan. One clock later q_o = value + low, the exact count of
--   all clocks before the clock of rd_i. Thus the read needs no port and no adder of its own. The low part of the step or
--   read is a register in front of the adder.
--
--   clr_i sets all counters to 0 in one clock: the scan starts again, and in its first round the RAM values count as 0
--   (for a read: the values that the round has not written).
--
--   The low part must not overflow between two scans of a counter: at most (G_LAST - G_FIRST + 1) clocks and the clocks
--   with a read. G_LOW = 6 is enough for 25 counters that count in each clock, with a read in each second clock (an
--   AXI-Lite read takes 3 clocks or more). An assertion checks this in the simulation.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_cnt_bank is
  generic (
    G_FIRST : natural  := 0;
    G_LAST  : natural  := 31;
    G_LOW   : positive := 6
    );
  port (
    clk_i : in  std_logic;
    clr_i : in  std_logic;
    inc_i : in  std_logic_vector(3*32-1 downto 0);
    rd_i  : in  std_logic;
    a_i   : in  unsigned(4 downto 0);
    q_o   : out std_logic_vector(31 downto 0)
    );
end entity sgpu_cnt_bank;

architecture rtl of sgpu_cnt_bank is
  type mem_t is array (0 to 31) of unsigned(31 downto 0);
  type low_t is array (0 to 31) of unsigned(G_LOW-1 downto 0);
  signal mem   : mem_t := (others => (others => '0'));
  attribute ram_style : string;
  attribute ram_style of mem : signal is "distributed";
  signal low   : low_t := (others => (others => '0'));
  signal ptr   : unsigned(4 downto 0) := to_unsigned(G_FIRST, 5);    -- next counter of the scan
  signal first : std_logic := '1';                                   -- first round after clr_i
  signal a     : unsigned(4 downto 0) := to_unsigned(G_FIRST, 5);    -- counter in the adder
  signal step  : std_logic := '0';                                   -- a is a step of the scan (0: a read)
  signal sel   : unsigned(4 downto 0);                               -- a of the next clock
  signal la    : unsigned(G_LOW-1 downto 0) := (others => '0');      -- low part of a
  signal zero  : std_logic := '1';                                   -- the RAM value counts as 0
  signal sum   : unsigned(31 downto 0);
begin

  assert G_LAST <= 31 and G_FIRST <= G_LAST report "sgpu_cnt_bank: G_FIRST, G_LAST" severity failure;

  sum_p : process(all)
    variable v : unsigned(31 downto 0);
  begin
    v := mem(to_integer(a));
    if zero = '1' then
      v := (others => '0');
    end if;
    sum <= v + la;
  end process sum_p;
  q_o <= std_logic_vector(sum);
  sel <= a_i when rd_i = '1' else ptr;

  proc : process(clk_i)
    variable n : unsigned(G_LOW downto 0);
  begin
    if rising_edge(clk_i) then
      if step = '1' then
        mem(to_integer(a)) <= sum;
      end if;
      step <= not rd_i;
      zero <= first;
      a    <= sel;
      la   <= low(to_integer(sel));
      if rd_i = '1' then
        if a_i < ptr then
          zero <= '0';
        end if;
      else
        if ptr = G_LAST then
          ptr   <= to_unsigned(G_FIRST, 5);
          first <= '0';
        else
          ptr <= ptr + 1;
        end if;
      end if;
      for k in G_FIRST to G_LAST loop
        n := resize(unsigned(inc_i(3*k+2 downto 3*k)), G_LOW+1);
        if rd_i = '1' or ptr /= k then
          n := n + low(k);
        end if;
        -- synthesis translate_off
        assert n(G_LOW) = '0' or clr_i = '1' report "sgpu_cnt_bank: low part too small" severity failure;
        -- synthesis translate_on
        low(k) <= n(G_LOW-1 downto 0);
        if clr_i = '1' then
          low(k) <= (others => '0');
        end if;
      end loop;
      if clr_i = '1' then
        ptr   <= to_unsigned(G_FIRST, 5);
        a     <= to_unsigned(G_FIRST, 5);
        la    <= (others => '0');
        step  <= '0';
        first <= '1';
        zero  <= '1';
      end if;
    end if;
  end process proc;

end architecture rtl;
