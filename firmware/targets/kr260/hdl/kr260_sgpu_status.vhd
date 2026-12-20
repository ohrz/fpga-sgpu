-------------------------------------------------------------------------------
-- Title      : Status word and fan output of the KR260 SGPU design
-- Project    : fpga-sgpu
-------------------------------------------------------------------------------
-- File       : kr260_sgpu_status.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-20
-- Platform   : KR260 (Kria K26, Zynq UltraScale+ XCK26)
-- Standard   : VHDL-93 (Vivado module reference)
-------------------------------------------------------------------------------
-- Description:
--   status, read through an AXI GPIO:
--     31..24  0xA5, a constant
--     23..17  0
--     16      the MMCM of the pixel clock has locked
--     15..0   video frames since the configuration, modulo 65536. The value
--             increases by 60 in a second when the pixel clock and the video
--             timing run. The DisplayPort has no influence on it
--   fan_en: the PWM of the PS (TTC0 channel 2), inverted. FAN_EN of the
--   carrier is active low. Thus the pwm-fan node of the device tree must have
--   a normal polarity (dts/zynqmp-kr260-sgpu.dtso).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity kr260_sgpu_status is
  port (
    reg_clk    : in  std_logic;
    pix_clk    : in  std_logic;
    pix_locked : in  std_logic;
    vsync      : in  std_logic;   -- pix_clk
    status     : out std_logic_vector(31 downto 0);
    ttc0_wave  : in  std_logic_vector(2 downto 0);
    fan_en     : out std_logic
  );
end entity;

architecture rtl of kr260_sgpu_status is

  signal vs_q   : std_logic := '0';
  signal toggle : std_logic := '0';   -- pix_clk: changes with each frame
  signal sync   : std_logic_vector(2 downto 0) := (others => '0');
  signal lock_s : std_logic_vector(1 downto 0) := (others => '0');
  signal frames : unsigned(15 downto 0) := (others => '0');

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

  status <= x"A5" & "0000000" & lock_s(1) & std_logic_vector(frames);
  fan_en <= not ttc0_wave(2);

end architecture;
