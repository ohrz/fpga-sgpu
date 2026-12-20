-------------------------------------------------------------------------------
-- Title      : One-bit glyph texture of the fill lanes (G_TEXTURE)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- Description:
--   2**G_W_BITS x 2**G_H_BITS texels of one bit (1 = covered), stored as
--   32-bit words (bit 0 = lowest u of the word, row after row). Each lane
--   has its own copy in distributed RAM, so G_LANES texels with arbitrary
--   (u, v) are read in the same clock (asynchronous read). All copies take
--   the same writes. u and v are wrapped to the size (GL_REPEAT, nearest).
--   First path: no optimization of the copies.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_glyph_tex is
  generic (
    G_W_BITS : positive := 8;
    G_H_BITS : positive := 6;
    G_LANES  : positive := 8;
    -- G_A4 (D3 step 3): four bits per texel (coverage 0 .. 15), 8 texels
    -- per word (bits 4i+3 .. 4i = texel i), 4 times the RAM
    G_A4     : boolean := false
  );
  port (
    clk_i   : in  std_logic;
    -- write port: word index (row-major, 2**(G_W_BITS-5) words per row)
    we_i    : in  std_logic;
    waddr_i : in  unsigned(G_W_BITS+G_H_BITS-4 downto 0);   -- A1: bits W+H-6 .. 0
    wdata_i : in  std_logic_vector(31 downto 0);
    -- lane l reads texel (u_i(l), v_i(l)): bits G_W_BITS-1 .. 0 of each 16-bit coordinate
    u_i     : in  std_logic_vector(16*G_LANES-1 downto 0);
    v_i     : in  std_logic_vector(16*G_LANES-1 downto 0);
    texel_o : out std_logic_vector(G_LANES-1 downto 0);
    -- the coverage of each lane (A1: 0 or 15)
    t4_o    : out std_logic_vector(4*G_LANES-1 downto 0)
  );
end entity sgpu_glyph_tex;

architecture rtl of sgpu_glyph_tex is
  constant C_SH    : natural := 5 - 2 * boolean'pos(G_A4);   -- log2 texels per word
  constant C_WORDS : positive := 2**(G_W_BITS+G_H_BITS-C_SH);
  type ram_t is array (0 to C_WORDS-1) of std_logic_vector(31 downto 0);
begin
  assert G_W_BITS >= 5 report "sgpu_glyph_tex: width below 32 texels" severity failure;

  lanes_g : for l in 0 to G_LANES-1 generate
    signal ram : ram_t := (others => (others => '0'));
    attribute ram_style : string;
    attribute ram_style of ram : signal is "distributed";
    signal u : unsigned(G_W_BITS-1 downto 0);
    signal v : unsigned(G_H_BITS-1 downto 0);
    signal word : std_logic_vector(31 downto 0);
    signal t4 : std_logic_vector(3 downto 0);
  begin
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if we_i = '1' then
          ram(to_integer(waddr_i(G_W_BITS+G_H_BITS-C_SH-1 downto 0))) <= wdata_i;
        end if;
      end if;
    end process;
    u <= unsigned(u_i(16*l+G_W_BITS-1 downto 16*l));
    v <= unsigned(v_i(16*l+G_H_BITS-1 downto 16*l));
    word <= ram(to_integer(v & u(G_W_BITS-1 downto C_SH)));
    a1_g : if not G_A4 generate
      t4 <= (others => word(to_integer(u(4 downto 0))));
    else generate
      t4 <= word(4*to_integer(u(2 downto 0))+3 downto 4*to_integer(u(2 downto 0)));
    end generate a1_g;
    t4_o(4*l+3 downto 4*l) <= t4;
    texel_o(l) <= '1' when t4 /= "0000" else '0';
  end generate lanes_g;
end architecture rtl;
