-------------------------------------------------------------------------------
-- Title      : Two AXI4 read masters on one port
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_axi_rd_share.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-19
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The read channels of two masters (a, b) go to one AXI4 port (m). The
--   option G_XF_SHARE of sgpu_core uses it: the list fetcher (a) and the
--   transform unit (b) read through the port of the unit.
--
--   AR: master a has priority. An address that the port did not take yet
--   keeps the port (AXI: valid and the address stay until ready).
--   R: all bursts have the same ID, so the port answers them in the order
--   of the addresses. A FIFO of one bit for each open burst keeps the
--   owner; the last beat of a burst removes its bit. No address is passed
--   while the FIFO is full (2**G_OPEN_LOG2 open bursts of both masters).
--   Master b has at most G_B_OPEN open bursts (0: no limit of its own):
--   the data of a burst of master a then wait for at most G_B_OPEN bursts
--   of master b, however many addresses master b has ready.
--   G_B_DYN: while a_low_i = 1 (master a needs data soon) the limit is 1,
--   else G_B_OPEN. The limit is for a new address: open bursts stay open
--   when it falls, and an address of master b that waits for ready is not
--   taken back. a_low_i works one clock later (a register).
--   The masters must take each beat (rready = 1 always), as the list
--   fetcher and the transform unit do. Thus the data go to both masters
--   without a register, and only valid has a gate.
--
--   Reset: the port must have no open burst at a reset (as without the
--   block: the masters do not expect data of a burst from before a reset).
--   With an open burst the owners of all later bursts are wrong.
--
--   No register in the path: the masters drive AR from registers and take
--   R into registers.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_axi_rd_share is
  generic (
    G_OPEN_LOG2 : positive := 3;       -- open bursts of both masters: at most 2**G_OPEN_LOG2
    G_B_OPEN    : natural  := 1;       -- open bursts of master b: at most this number (0: no limit of its own)
    G_B_DYN     : boolean  := false    -- only 1 open burst of master b while a_low_i = 1 (needs G_B_OPEN > 1)
    );
  port (
    clk_i       : in  std_logic;
    rst_i       : in  std_logic;
    -- master a (priority)
    a_araddr_i  : in  std_logic_vector(31 downto 0);
    a_arlen_i   : in  std_logic_vector(7 downto 0);
    a_arvalid_i : in  std_logic;
    a_arready_o : out std_logic;
    a_rvalid_o  : out std_logic;
    a_low_i     : in  std_logic := '0';   -- G_B_DYN: master a needs data soon
    -- master b
    b_araddr_i  : in  std_logic_vector(31 downto 0);
    b_arlen_i   : in  std_logic_vector(7 downto 0);
    b_arvalid_i : in  std_logic;
    b_arready_o : out std_logic;
    b_rvalid_o  : out std_logic;
    -- port
    m_araddr_o  : out std_logic_vector(31 downto 0);
    m_arlen_o   : out std_logic_vector(7 downto 0);
    m_arvalid_o : out std_logic;
    m_arready_i : in  std_logic;
    m_rlast_i   : in  std_logic;
    m_rvalid_i  : in  std_logic
    );
end entity sgpu_axi_rd_share;

architecture rtl of sgpu_axi_rd_share is
  constant C_DEPTH : positive := 2**G_OPEN_LOG2;
  type ram_t is array (0 to C_DEPTH-1) of std_logic;
  signal ram    : ram_t := (others => '0');
  attribute ram_style : string;
  attribute ram_style of ram : signal is "distributed";
  signal wp, rp : unsigned(G_OPEN_LOG2-1 downto 0) := (others => '0');
  signal cnt    : unsigned(G_OPEN_LOG2 downto 0) := (others => '0');
  signal full   : std_logic := '0';
  signal hold   : std_logic := '0';     -- an address waits for ready
  signal drain  : std_logic := '0';     -- after a reset: the beats of the bursts of before the reset are dropped
  signal own_r  : std_logic := '0';     -- its master (1: b)
  signal pick   : std_logic;            -- master of this clock (1: b)
  signal req, arvalid, push, pop, head : std_logic;
  signal b_cnt  : unsigned(G_OPEN_LOG2 downto 0) := (others => '0');   -- open bursts of master b
  signal b_stop : std_logic := '0';     -- master b is at its limit
begin

  assert not G_B_DYN or G_B_OPEN > 1 report "sgpu_axi_rd_share: G_B_DYN requires G_B_OPEN > 1" severity failure;

  pick    <= own_r when hold = '1' else not a_arvalid_i;
  req     <= (b_arvalid_i and not b_stop) when pick = '1' else a_arvalid_i;
  arvalid <= req and not full and not drain;
  push    <= arvalid and m_arready_i;
  pop     <= m_rvalid_i and m_rlast_i;
  head    <= ram(to_integer(rp));

  m_araddr_o  <= b_araddr_i when pick = '1' else a_araddr_i;
  m_arlen_o   <= b_arlen_i when pick = '1' else a_arlen_i;
  m_arvalid_o <= arvalid;
  a_arready_o <= m_arready_i and not pick and not full and not drain;
  b_arready_o <= m_arready_i and pick and not full and not drain and not b_stop;
  a_rvalid_o  <= m_rvalid_i and not head and not drain;
  b_rvalid_o  <= m_rvalid_i and head and not drain;

  ctrl : process(clk_i)
    variable n : unsigned(b_cnt'range);
  begin
    if rising_edge(clk_i) then
      hold  <= arvalid and not m_arready_i;
      own_r <= pick;
      if push = '1' then
        ram(to_integer(wp)) <= pick;
        wp <= wp + 1;
      end if;
      if pop = '1' then
        rp <= rp + 1;
      end if;
      if push = '1' and pop = '0' then
        cnt  <= cnt + 1;
        full <= '1' when cnt = C_DEPTH - 1 else '0';
      elsif push = '0' and pop = '1' then
        cnt  <= cnt - 1;
        full <= '0';
      end if;
      -- b_stop falls with the last beat of a burst of master b, and only an address of master b sets it: an address of
      -- master b that waits for ready is never taken back
      if G_B_DYN then
        n := b_cnt;
        if push = '1' and pick = '1' and not (pop = '1' and head = '1') then
          n := b_cnt + 1;
        elsif not (push = '1' and pick = '1') and pop = '1' and head = '1' then
          n := b_cnt - 1;
        end if;
        b_cnt  <= n;
        b_stop <= '0';
        -- n can be larger than the limit of 1. Not while an address of master b waits for ready
        if (n >= G_B_OPEN or (a_low_i = '1' and n /= 0)) and not (arvalid = '1' and pick = '1' and m_arready_i = '0') then
          b_stop <= '1';
        end if;
      elsif G_B_OPEN > 0 then
        if push = '1' and pick = '1' and not (pop = '1' and head = '1') then
          b_cnt  <= b_cnt + 1;
          b_stop <= '1' when b_cnt = G_B_OPEN - 1 else '0';
        elsif not (push = '1' and pick = '1') and pop = '1' and head = '1' then
          b_cnt  <= b_cnt - 1;
          b_stop <= '0';
        end if;
      end if;
      -- the port is not reset with the core: the open bursts still give their beats, thus the counters go on
      if rst_i = '1' then
        hold  <= '0';
        drain <= '1';
      elsif cnt = 0 then
        drain <= '0';
      end if;
      -- pragma translate_off
      assert not (pop = '1' and cnt = 0)
        report "sgpu_axi_rd_share: read data without an open burst" severity failure;
      -- pragma translate_on
    end if;
  end process ctrl;

end architecture rtl;
