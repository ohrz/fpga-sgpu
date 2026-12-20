-------------------------------------------------------------------------------
-- Title      : Block RAM FIFO with a registered head
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_bram_fifo.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Single clock FIFO of G_DEPTH words (a power of 2) in a RAM with a
--   synchronous read (block RAM, simple dual port). The head is always
--   visible: valid_o = 1 means that q_o is the oldest word, and q_o is a
--   register. rd_i removes it.
--   the two registers after the RAM are the read register (the
--   latch of the block RAM, enable ENB) and the output register of the
--   block RAM (DOB_REG, enable REGCE); q_o is the output register. There
--   are no registers of the full width in the fabric (before: head and
--   second register and a multiplexer for each bit). The output register
--   takes the read register when it is empty or rd_i takes the head; the
--   RAM read starts when the read register is empty or moves. Thus rd_i
--   goes to the two enables of the block RAM (a few control pins, not the
--   enables of G_WIDTH registers). Rate: one word in each clock. The
--   latency from wr_i to valid_o is 3 clocks, as before.
--   The FIFO holds G_DEPTH + 2 words (RAM, read register, output register).
--   full_o = 1 (a register): the RAM is full, wr_i has no effect.
--   afull_o = 1 (a register): G_DEPTH - 1 or more words in the RAM, thus
--   full_o can be 1 in the next clock. clr_i removes all
--   words; valid_o is 0 in the next clock.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_bram_fifo is
  generic (
    G_WIDTH : positive := 384;
    G_DEPTH : positive := 256
    );
  port (
    clk_i   : in  std_logic;
    rst_i   : in  std_logic;
    clr_i   : in  std_logic;
    wr_i    : in  std_logic;
    d_i     : in  std_logic_vector(G_WIDTH-1 downto 0);
    full_o  : out std_logic;
    afull_o : out std_logic;   -- registered: G_DEPTH - 1 or more words in the RAM
    rd_i    : in  std_logic;
    valid_o : out std_logic;
    q_o     : out std_logic_vector(G_WIDTH-1 downto 0)
    );
end entity sgpu_bram_fifo;

architecture rtl of sgpu_bram_fifo is
  subtype word_t is std_logic_vector(G_WIDTH-1 downto 0);
  type mem_t is array (0 to G_DEPTH-1) of word_t;
  signal mem : mem_t;

  signal wp, rp  : natural range 0 to G_DEPTH-1 := 0;
  signal cnt     : natural range 0 to G_DEPTH := 0;        -- words in the RAM
  signal full    : std_logic := '0';                       -- registered: cnt = G_DEPTH
  signal afull   : std_logic := '0';                       -- registered: cnt >= G_DEPTH - 1
  signal nz      : std_logic := '0';                       -- registered: cnt /= 0
  signal do_wr   : std_logic;
  signal ram_rd  : std_logic;                              -- RAM read into the read register (ENB)
  signal ram_l   : word_t;                                 -- read register (block RAM latch)
  signal l_v     : std_logic := '0';
  signal ld      : std_logic;                              -- read register -> output register (REGCE)
  signal ram_r   : word_t;                                 -- output register (block RAM DOB_REG)
  signal r_v     : std_logic := '0';
begin

  do_wr  <= wr_i and not full;
  -- the output register takes the read register when it is empty or read
  ld     <= l_v and (not r_v or rd_i);
  -- read the RAM when the read register is empty or moves in this clock
  -- (rd_i is in the last LUT: (not l_v or not r_v or rd_i))
  ram_rd <= nz and not clr_i and (not l_v or not r_v or rd_i);

  -- the RAM and its two output registers (no reset)
  ram_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if do_wr = '1' then
        mem(wp) <= d_i;
      end if;
      if ram_rd = '1' then
        ram_l <= mem(rp);
      end if;
      if ld = '1' then
        ram_r <= ram_l;
      end if;
    end if;
  end process ram_p;

  ctrl_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if do_wr = '1' then
        wp <= (wp + 1) mod G_DEPTH;
      end if;
      if ram_rd = '1' then
        rp <= (rp + 1) mod G_DEPTH;
      end if;
      -- the count and its flags: both results are computed from registers,
      -- ram_rd (with rd_i) only selects
      if do_wr = '1' and ram_rd = '0' then
        cnt   <= cnt + 1;
        full  <= '1' when cnt = G_DEPTH - 1 else '0';
        afull <= '1' when cnt >= G_DEPTH - 2 else '0';
        nz    <= '1';
      elsif do_wr = '0' and ram_rd = '1' then
        cnt   <= cnt - 1;
        full  <= '0';
        afull <= '1' when cnt >= G_DEPTH else '0';
        nz    <= '1' when cnt /= 1 else '0';
      end if;
      if ram_rd = '1' then
        l_v <= '1';
      elsif ld = '1' then
        l_v <= '0';
      end if;
      if ld = '1' then
        r_v <= '1';
      elsif rd_i = '1' then
        r_v <= '0';
      end if;
      if clr_i = '1' or rst_i = '1' then
        wp    <= 0;
        rp    <= 0;
        cnt   <= 0;
        full  <= '0';
        afull <= '0' when G_DEPTH > 1 else '1';
        nz    <= '0';
        l_v   <= '0';
        r_v   <= '0';
      end if;
    end if;
  end process ctrl_p;

  full_o  <= full;
  afull_o <= afull;
  valid_o <= r_v;
  q_o     <= ram_r;

end architecture rtl;
