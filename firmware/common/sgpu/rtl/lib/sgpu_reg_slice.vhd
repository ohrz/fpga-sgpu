-------------------------------------------------------------------------------
-- Title      : Register slice of a valid/ready channel (two entries)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_reg_slice.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-03
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   A full register slice for one channel of AXI: m_valid_o, m_data_o and
--   s_ready_o come from flip flops, so that neither side has logic between its
--   pins and the other side. One entry more (skid) keeps one transfer in each
--   clock: the latency is one clock, the rate does not change. The order of
--   the transfers does not change.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

entity sgpu_reg_slice is
  generic (
    G_WIDTH : positive := 64
    );
  port (
    clk_i     : in  std_logic;
    rst_i     : in  std_logic;
    s_valid_i : in  std_logic;
    s_data_i  : in  std_logic_vector(G_WIDTH-1 downto 0);
    s_ready_o : out std_logic;
    m_valid_o : out std_logic;
    m_data_o  : out std_logic_vector(G_WIDTH-1 downto 0);
    m_ready_i : in  std_logic
    );
end entity sgpu_reg_slice;

architecture rtl of sgpu_reg_slice is
  signal m_v   : std_logic := '0';                       -- output entry valid
  signal m_d   : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');
  signal sk_v  : std_logic := '0';                       -- skid entry valid (then s_ready = 0)
  signal sk_d  : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');
begin

  proc : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if sk_v = '0' then
        if m_v = '0' or m_ready_i = '1' then
          m_v <= s_valid_i;
          if s_valid_i = '1' then
            m_d <= s_data_i;
          end if;
        elsif s_valid_i = '1' then          -- output stalled: the transfer goes into the skid entry
          sk_v <= '1';
          sk_d <= s_data_i;
        end if;
      elsif m_ready_i = '1' then            -- (m_v = 1) the skid entry moves to the output
        m_d  <= sk_d;
        sk_v <= '0';
      end if;
      if rst_i = '1' then
        m_v  <= '0';
        sk_v <= '0';
      end if;
    end if;
  end process proc;

  s_ready_o <= not sk_v;
  m_valid_o <= m_v;
  m_data_o  <= m_d;

end architecture rtl;
