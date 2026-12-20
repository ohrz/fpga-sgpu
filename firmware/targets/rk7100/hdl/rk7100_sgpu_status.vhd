-------------------------------------------------------------------------------
-- Title      : Status word and fan output of the RK7100 SGPU design
-- Project    : fpga-sgpu
-------------------------------------------------------------------------------
-- File       : rk7100_sgpu_status.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-20
-- Platform   : RK7100 (Zynq-7000 XC7Z100)
-- Standard   : VHDL-93 (Vivado module reference)
-------------------------------------------------------------------------------
-- Description:
--   status, read through an AXI GPIO:
--     31..24  0xA5, a constant
--     23..17  0
--     16      the MMCM of the pixel clock has locked
--     15..0   video frames since the configuration, modulo 65536. The value
--             increases by 60 in a second when the pixel clock and the video
--             timing run. The HDMI transmitter has no influence on it
--   fan_pwm: 25 kHz with a constant duty (G_FAN_PERCENT). There is no fan
--   regulation. A transistor on the board pulls the PWM input
--   of the fan low while the pin is high. Thus the pin has the inverted PWM.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity rk7100_sgpu_status is
  generic (
    G_FAN_PERCENT : natural := 50);
  port (
    clk_50     : in  std_logic;
    reg_clk    : in  std_logic;
    pix_clk    : in  std_logic;
    pix_locked : in  std_logic;
    vsync      : in  std_logic;   -- pix_clk
    status     : out std_logic_vector(31 downto 0);
    fan_pwm    : out std_logic
  );
end entity;

architecture rtl of rk7100_sgpu_status is

  constant C_PERIOD : positive := 2000;   -- 50 MHz / 25 kHz

  signal vs_q    : std_logic := '0';
  signal toggle  : std_logic := '0';      -- pix_clk: changes with each frame
  signal sync    : std_logic_vector(2 downto 0) := (others => '0');
  signal lock_s  : std_logic_vector(1 downto 0) := (others => '0');
  signal frames  : unsigned(15 downto 0) := (others => '0');
  signal fan_cnt : integer range 0 to C_PERIOD - 1 := 0;
  signal fan_q   : std_logic := '0';

  attribute async_reg : string;
  attribute async_reg of sync   : signal is "true";
  attribute async_reg of lock_s : signal is "true";

begin

  process (pix_clk)
  begin
    if rising_edge(pix_clk) then
      vs_q <= vsync;
      if vsync = '1' and vs_q = '0' then
        toggle <= not toggle;
      end if;
    end if;
  end process;

  process (reg_clk)
  begin
    if rising_edge(reg_clk) then
      sync   <= sync(1 downto 0) & toggle;
      lock_s <= lock_s(0) & pix_locked;
      if sync(2) /= sync(1) then
        frames <= frames + 1;
      end if;
    end if;
  end process;

  process (clk_50)
  begin
    if rising_edge(clk_50) then
      if fan_cnt = C_PERIOD - 1 then
        fan_cnt <= 0;
      else
        fan_cnt <= fan_cnt + 1;
      end if;
      if fan_cnt < C_PERIOD * G_FAN_PERCENT / 100 then
        fan_q <= '0';                     -- fan on
      else
        fan_q <= '1';
      end if;
    end if;
  end process;

  status  <= x"A5" & "0000000" & lock_s(1) & std_logic_vector(frames);
  fan_pwm <= fan_q;

end architecture;
