-------------------------------------------------------------------------------
-- Title      : Clock-Crossing vector
-- Project    : 
-------------------------------------------------------------------------------
-- File       : cc_vector.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2021-04-03
-- Last update: 2026-10-04
-- Platform   : 
-- Standard   : VHDL'93
-------------------------------------------------------------------------------
-- Description:
-- Clock-domain-crossing of a multi-bit vector with a toggle handshake.
--   clkin_i domain:  a rising edge of vec_rdy_i starts a transfer if none is
--                    in flight: vec_i is captured in a hold register and the
--                    request toggle flips.  A rising edge while a transfer is
--                    in flight is ignored (the source sees this in no port;
--                    keep vec_rdy_i edges at least one round trip apart).
--   clkout_i domain: only the toggle is synchronized (2 FF).  When it
--                    changes, the hold register, stable since the toggle,
--                    is copied to vec_o and vec_val_o pulses for one clock.
--   The destination's toggle, taken after the copy, returns to clkin_i
--   (2 FF); the next transfer starts only after it matches the request
--   toggle.
-- The vector itself is never synchronized bit by bit, so a value can not be
-- torn.  No reset: the registers start from their initial values.
-------------------------------------------------------------------------------
-- Copyright (c) 2021-2026 by OHRZ
-------------------------------------------------------------------------------
-- Revisions  :
-- Date        Version  Author          Description
-- 2021-04-03  1.0      Konstantin      Created
-- 2026-10-04  2.0      Konstantin      Toggle handshake (the vector was
--                                      copied while it could still change)
-- 2026-12-10  2.1      Konstantin      Acknowledge after the copy (a source
--                                      clock more than 2x faster could
--                                      change hold before the copy)
-------------------------------------------------------------------------------

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity cc_vector is
  generic (
    G_VEC_WIDTH : integer := 32
    );
  port (
    clkin_i   : in  std_logic;
    clkout_i  : in  std_logic;
    vec_rdy_i : in  std_logic;
    vec_i     : in  std_logic_vector(G_VEC_WIDTH-1 downto 0);
    vec_o     : out std_logic_vector(G_VEC_WIDTH-1 downto 0);
    vec_val_o : out std_logic;
    src_ready_o : out std_logic := '0' -- source may issue a new rising ready pulse
    );

end entity cc_vector;

-------------------------------------------------------------------------------
-- Architecture
-------------------------------------------------------------------------------
architecture implementation of cc_vector is

  -- clkin_i domain
  signal rdy_d    : std_logic                                := '0';
  signal req_tgl  : std_logic                                := '0';
  signal hold     : std_logic_vector(G_VEC_WIDTH-1 downto 0) := (others => '0');
  signal ack_meta : std_logic                                := '0';
  signal ack_sync : std_logic                                := '0';
  -- clkout_i domain
  signal req_meta : std_logic                                := '0';
  signal req_sync : std_logic                                := '0';
  signal req_prev : std_logic                                := '0';
  signal data     : std_logic_vector(G_VEC_WIDTH-1 downto 0) := (others => '0');

  attribute ASYNC_REG             : string;
  attribute ASYNC_REG of ack_meta : signal is "TRUE";
  attribute ASYNC_REG of ack_sync : signal is "TRUE";
  attribute ASYNC_REG of req_meta : signal is "TRUE";
  attribute ASYNC_REG of req_sync : signal is "TRUE";

begin

  source : process(clkin_i)
  begin
    if rising_edge(clkin_i) then
      rdy_d    <= vec_rdy_i;
      -- The acknowledge leaves only after the destination copied hold (req_prev
      -- follows the copy): hold stays stable for every clock ratio.
      ack_meta <= req_prev;
      ack_sync <= ack_meta;
      if vec_rdy_i = '1' and rdy_d /= '1' and ack_sync = req_tgl then
        hold    <= vec_i;
        req_tgl <= not req_tgl;
      end if;
    end if;
  end process source;

  destination : process(clkout_i)
  begin
    if rising_edge(clkout_i) then
      req_meta  <= req_tgl;
      req_sync  <= req_meta;
      req_prev  <= req_sync;
      vec_val_o <= '0';
      if req_sync /= req_prev then
        data      <= hold;
        vec_val_o <= '1';
      end if;
    end if;
  end process destination;

  vec_o <= data;
  src_ready_o <= '1' when ack_sync = req_tgl and rdy_d = '0' else '0';

end implementation;
