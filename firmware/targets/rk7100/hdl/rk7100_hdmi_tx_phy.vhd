-------------------------------------------------------------------------------
-- Title      : RK7100 HDMI output PHY: parallel RGB to the ADV7511
-------------------------------------------------------------------------------
-- File       : rk7100_hdmi_tx_phy.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Standard   : VHDL'93 (block-design module reference top)
-------------------------------------------------------------------------------
-- Description:
--   The ADV7511 takes 24-bit RGB 4:4:4 with separate
--   syncs and DE (input ID 0, Linux adv7511: adi,input-colorspace "rgb",
--   adi,input-clock "1x").  Data and syncs leave from IOB flops on the rising
--   pixel clock; the forwarded clock (HDMI_TX_CLK) is the inverted pixel clock
--   from an ODDR, so the ADV7511 samples in the middle of the data eye.
--   The AXI4-Stream video RGB order (bits 23:16 R, 15:8 B, 7:0 G) is turned
--   into the ADV7511 order (D23:16 R, D15:8 G, D7:0 B).
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

library unisim;
use unisim.vcomponents.all;

entity rk7100_hdmi_tx_phy is
  port (
    pix_clk      : in  std_logic;
    vid_data     : in  std_logic_vector(23 downto 0);
    vid_hsync    : in  std_logic;
    vid_vsync    : in  std_logic;
    vid_active   : in  std_logic;
    hdmi_tx_clk  : out std_logic;
    hdmi_tx_d    : out std_logic_vector(23 downto 0);
    hdmi_tx_hs   : out std_logic;
    hdmi_tx_vs   : out std_logic;
    hdmi_tx_de   : out std_logic);
end entity rk7100_hdmi_tx_phy;

architecture rtl of rk7100_hdmi_tx_phy is
  attribute X_INTERFACE_INFO : string;
  attribute X_INTERFACE_PARAMETER : string;
  attribute X_INTERFACE_INFO of hdmi_tx_clk : signal is "xilinx.com:signal:clock:1.0 hdmi_tx_clk CLK";
  attribute X_INTERFACE_PARAMETER of hdmi_tx_clk : signal is "FREQ_HZ 148500000";
  signal d_q  : std_logic_vector(23 downto 0);
  signal hs_q, vs_q, de_q : std_logic;
  attribute IOB : string;
  attribute IOB of d_q, hs_q, vs_q, de_q : signal is "TRUE";
begin
  process(pix_clk)
  begin
    if rising_edge(pix_clk) then
      d_q  <= vid_data(23 downto 16) & vid_data(7 downto 0) & vid_data(15 downto 8);
      hs_q <= vid_hsync;
      vs_q <= vid_vsync;
      de_q <= vid_active;
    end if;
  end process;

  hdmi_tx_d  <= d_q;
  hdmi_tx_hs <= hs_q;
  hdmi_tx_vs <= vs_q;
  hdmi_tx_de <= de_q;

  clk_fwd : ODDR
    generic map (DDR_CLK_EDGE => "SAME_EDGE", INIT => '0', SRTYPE => "SYNC")
    port map (Q => hdmi_tx_clk, C => pix_clk, CE => '1', D1 => '0', D2 => '1', R => '0', S => '0');
end architecture rtl;
