-------------------------------------------------------------------------------
-- Title      : Internal video source (timing and test pattern)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_pattern_gen.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   A video source for mode "Pattern" (doc/ARCHITECTURE.md section 5). The
--   generics set the timing. The default is 1280x720p60 of CEA-861 (VIC 4,
--   74.25 MHz): horizontal 1280 + 110 + 40 + 220 = 1650, vertical
--   720 + 5 + 5 + 20 = 750, positive sync. A line starts with the active
--   pixels, then the front porch, the sync and the back porch. A frame
--   starts with the active lines. The horizontal values must be multiples
--   of G_PPC.
--
--   pattern_i:
--     0  8 color bars: white, yellow, cyan, green, magenta, red, blue, black
--     1  gray ramp, value = x mod 256
--     2  checkerboard of 32 x 32 pixels, black and white
--     3  color bars that move 4 pixels to the left in each frame
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_pattern_gen is
  generic (
    G_PPC      : positive := 1;
    G_H_ACTIVE : positive := 1280;
    G_H_FP     : positive := 110;
    G_H_SYNC   : positive := 40;
    G_H_BP     : positive := 220;
    G_V_ACTIVE : positive := 720;
    G_V_FP     : positive := 5;
    G_V_SYNC   : positive := 5;
    G_V_BP     : positive := 20;
    G_HS_POL   : std_logic := '1';
    G_VS_POL   : std_logic := '1'
    );
  port (
    clk_i     : in  std_logic;
    rst_i     : in  std_logic;
    pattern_i : in  std_logic_vector(1 downto 0);
    de_o      : out std_logic;
    hs_o      : out std_logic;
    vs_o      : out std_logic;
    data_o    : out std_logic_vector(G_PPC*24-1 downto 0)
    );
end entity sgpu_pattern_gen;

architecture rtl of sgpu_pattern_gen is

  constant C_H_TOTAL : positive := G_H_ACTIVE + G_H_FP + G_H_SYNC + G_H_BP;
  constant C_V_TOTAL : positive := G_V_ACTIVE + G_V_FP + G_V_SYNC + G_V_BP;

  type bars_t is array (0 to 7) of std_logic_vector(23 downto 0);
  constant C_BARS : bars_t := (x"FFFFFF", x"FFFF00", x"00FFFF", x"00FF00",
                               x"FF00FF", x"FF0000", x"0000FF", x"000000");

  signal h     : natural range 0 to C_H_TOTAL-1 := 0;
  signal v     : natural range 0 to C_V_TOTAL-1 := 0;
  signal offs  : natural range 0 to G_H_ACTIVE-1 := 0;
  signal de_r, hs_r, vs_r : std_logic := '0';
  signal data_r : std_logic_vector(G_PPC*24-1 downto 0) := (others => '0');

  -- bar of pixel x (0 <= x < G_H_ACTIVE): comparisons with constants only
  function bar(x : natural) return std_logic_vector is
    variable idx : natural range 0 to 7 := 0;
  begin
    for k in 1 to 7 loop
      if x >= (k * G_H_ACTIVE) / 8 then
        idx := k;
      end if;
    end loop;
    return C_BARS(idx);
  end function bar;

begin

  proc : process(clk_i)
    variable x   : natural;
    variable xo  : natural;
    variable g   : std_logic_vector(7 downto 0);
    variable pix : std_logic_vector(23 downto 0);
  begin
    if rising_edge(clk_i) then
      if h + G_PPC >= C_H_TOTAL then
        h <= 0;
        if v = C_V_TOTAL-1 then
          v <= 0;
          if offs + 4 >= G_H_ACTIVE then
            offs <= offs + 4 - G_H_ACTIVE;
          else
            offs <= offs + 4;
          end if;
        else
          v <= v + 1;
        end if;
      else
        h <= h + G_PPC;
      end if;

      if h < G_H_ACTIVE and v < G_V_ACTIVE then
        de_r <= '1';
      else
        de_r <= '0';
      end if;
      if h >= G_H_ACTIVE + G_H_FP and h < G_H_ACTIVE + G_H_FP + G_H_SYNC then
        hs_r <= G_HS_POL;
      else
        hs_r <= not G_HS_POL;
      end if;
      if (v > G_V_ACTIVE + G_V_FP or (v = G_V_ACTIVE + G_V_FP and h >= G_H_ACTIVE + G_H_FP))
        and (v < G_V_ACTIVE + G_V_FP + G_V_SYNC
             or (v = G_V_ACTIVE + G_V_FP + G_V_SYNC and h < G_H_ACTIVE + G_H_FP)) then
        vs_r <= G_VS_POL;
      else
        vs_r <= not G_VS_POL;
      end if;

      for j in 0 to G_PPC-1 loop
        x := h + j;
        case pattern_i is
          when "00" =>
            pix := bar(x);
          when "01" =>
            g   := std_logic_vector(to_unsigned(x mod 256, 8));
            pix := g & g & g;
          when "10" =>
            if ((x / 32) + (v / 32)) mod 2 = 0 then
              pix := x"FFFFFF";
            else
              pix := x"000000";
            end if;
          when others =>
            xo := x + offs;
            if xo >= G_H_ACTIVE then
              xo := xo - G_H_ACTIVE;
            end if;
            pix := bar(xo);
        end case;
        if x >= G_H_ACTIVE or v >= G_V_ACTIVE then
          pix := (others => '0');
        end if;
        data_r(j*24+23 downto j*24) <= pix;
      end loop;

      if rst_i = '1' then
        h    <= 0;
        v    <= 0;
        offs <= 0;
        de_r  <= '0';
      end if;
    end if;
  end process proc;

  de_o   <= de_r;
  hs_o   <= hs_r;
  vs_o   <= vs_r;
  data_o <= data_r;

end architecture rtl;
