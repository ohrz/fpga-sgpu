-- One value for each light: 2**G_AW words, one write port, asynchronous read (LUTRAM).
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_kram is
  generic (G_W : positive := 32; G_AW : positive := 3);
  port (
    clk_i : in  std_logic;
    we_i  : in  std_logic;
    wa_i  : in  unsigned(G_AW-1 downto 0);
    d_i   : in  std_logic_vector(G_W-1 downto 0);
    ra_i  : in  unsigned(G_AW-1 downto 0);
    q_o   : out std_logic_vector(G_W-1 downto 0)
    );
end entity sgpu_xf_kram;

architecture rtl of sgpu_xf_kram is
  type ram_t is array (0 to 2**G_AW-1) of std_logic_vector(G_W-1 downto 0);
  signal ram : ram_t := (others => (others => '0'));
  attribute ram_style : string;
  attribute ram_style of ram : signal is "distributed";
begin
  wr : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if we_i = '1' then
        ram(to_integer(wa_i)) <= d_i;
      end if;
    end if;
  end process wr;
  q_o <= ram(to_integer(ra_i));
end architecture rtl;
