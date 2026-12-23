-------------------------------------------------------------------------------
-- Title      : Small FIFO with a visible head (one clock)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_fifo.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Single clock FIFO of G_DEPTH words (a power of 2). The head is always
--   visible: valid_o = 1 means that q_o is the oldest word. rd_i removes it.
--   wr_i with full_o = 1 and rd_i with valid_o = 0 have no effect.
--   level_o is the number of words. clr_i removes all words.
--   room_o = 1: level_o < G_DEPTH - 1 (a register, for timing: no compare
--   after the level).
--   The memory has no reset and an asynchronous read (LUT RAM).
--   G_QREG = true: q_o is a register (the same value in each clock, the read
--   address is the next head, a write into an empty FIFO goes directly into
--   the register). The logic after q_o is then not in the path of the LUT
--   RAM read; rd_i is then in the path of the read address. valid_o is
--   then also a register.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_fifo is
  generic (
    G_WIDTH : positive := 32;
    G_DEPTH : positive := 16;
    G_QREG  : boolean  := false
    );
  port (
    clk_i   : in  std_logic;
    rst_i   : in  std_logic;
    clr_i   : in  std_logic;
    wr_i    : in  std_logic;
    d_i     : in  std_logic_vector(G_WIDTH-1 downto 0);
    full_o  : out std_logic;
    rd_i    : in  std_logic;
    valid_o : out std_logic;
    q_o     : out std_logic_vector(G_WIDTH-1 downto 0);
    level_o : out natural range 0 to G_DEPTH;
    room_o  : out std_logic
    );
end entity sgpu_fifo;

architecture rtl of sgpu_fifo is
  type mem_t is array (0 to G_DEPTH-1) of std_logic_vector(G_WIDTH-1 downto 0);
  signal mem   : mem_t;
  signal rp    : natural range 0 to G_DEPTH-1 := 0;
  signal wp    : natural range 0 to G_DEPTH-1 := 0;
  signal level : natural range 0 to G_DEPTH := 0;
  signal do_wr, do_rd : boolean;
  signal room_r : std_logic := '1';       -- level < G_DEPTH - 1
  signal q_r   : std_logic_vector(G_WIDTH-1 downto 0) := (others => '0');
  signal v_r   : std_logic := '0';        -- G_QREG: level > 0 (a register)
begin

  do_wr <= wr_i = '1' and level < G_DEPTH;
  do_rd <= rd_i = '1' and v_r = '1' when G_QREG else rd_i = '1' and level > 0;

  proc : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if do_wr then
        mem(wp) <= d_i;
        wp      <= (wp + 1) mod G_DEPTH;
      end if;
      if do_rd then
        rp <= (rp + 1) mod G_DEPTH;
      end if;
      if do_wr and not do_rd then
        level <= level + 1;
        if level + 1 >= G_DEPTH - 1 then
          room_r <= '0';
        end if;
      elsif do_rd and not do_wr then
        level <= level - 1;
        if level - 1 < G_DEPTH - 1 then
          room_r <= '1';
        end if;
      end if;
      if G_QREG then
        -- the head of the next clock
        if do_wr and ((level = 0) or (level = 1 and do_rd)) then
          q_r <= d_i;
        elsif do_rd then
          q_r <= mem((rp + 1) mod G_DEPTH);
        else
          q_r <= mem(rp);
        end if;
        if do_wr then
          v_r <= '1';
        elsif do_rd and level = 1 then
          v_r <= '0';
        end if;
      end if;
      if clr_i = '1' or rst_i = '1' then
        rp    <= 0;
        wp    <= 0;
        level <= 0;
        room_r <= '1';
        v_r   <= '0';
      end if;
    end if;
  end process proc;

  room_o  <= room_r;
  q_o     <= q_r when G_QREG else mem(rp);
  valid_o <= v_r when G_QREG else
             '1' when level > 0 else '0';
  full_o  <= '1' when level = G_DEPTH else '0';
  level_o <= level;

end architecture rtl;
