-------------------------------------------------------------------------------
-- Title      : Line buffer of one channel
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_line_buffer.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Banks of one line each, ARGB8888 premultiplied (doc/ARCHITECTURE.md
--   section 8.1). G_FILL_W lanes. Pixel x is in lane x mod G_FILL_W, word
--   x / G_FILL_W. The bank bits are the address MSBs. Two modes:
--     - Without G_SPLIT_COLOR: two banks (p_bank_i, f_bank_i). Each lane is
--       one sgpu_lb_ram (one RAMB36 at 1280 pixels and G_FILL_W = 4).
--     - G_SPLIT_COLOR: each lane has two sgpu_lb_ram, one for the even and
--       one for the odd words (parity banks). The fill side has a second
--       read address (f_read_*), thus a read and a write of different word
--       parities occur in the same clock. Two banks, or four banks with
--       G_FOUR_LINES (bank number f_bank_hi_i & f_bank_i, p_bank_hi_i &
--       p_bank_i). G_PARITY_PORTS: the fill side drives each parity bank
--       directly (pp_*).
--
--   Fill port (fill clock): one word of G_FILL_W pixels in each clock.
--   f_mask_i selects the lanes. f_we_i = 1 writes f_data_i into the selected
--   lanes, f_we_i = 0 reads them. f_q_o is the word one clock after a read
--   (G_F_REG: two clocks, through the output registers of the block RAMs).
--   The fill port writes only into the bank that the pixel side has given
--   free (sgpu_pixel_engine, line events).
--
--   Pixel port (pixel clock): p_en_i reads the G_PPC pixels of group
--   p_x_i / G_PPC (p_x_i is a multiple of G_PPC) from bank p_bank_i and
--   clears them. p_q_o has the pixels two clocks later (the output register
--   of the block RAM: the RAM is far from the pixel engine), pixel 0 in
--   the low bits. A pixel x >= G_MAX_WIDTH is not in the buffer: p_q_o is zero
--   (transparent) for it.
--
--   G_FAST_CLEAR: the RAMs store pixel XOR key. The key is the clear color of
--   the line in this bank (bit 24: the 8 alpha bits, bits 23:0: R, G, B),
--   0 without a clear. A word that the fill side does not write is zero, thus
--   it is the clear color. The fill port has the words of the RAMs (the fill
--   unit does the XOR), the pixel port has pixels: p_key_we_i stores the key
--   of bank p_key_bank_i before the pixel side reads the line.
--
--   G_FILL_W must be a multiple of G_PPC.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_pkg.all;

entity sgpu_line_buffer is
  generic (
    G_PPC       : positive := 1;
    G_FILL_W    : positive := 4;
    G_MAX_WIDTH : positive := 1280;
    G_X_BITS    : positive := 13;
    G_SPLIT_COLOR : boolean := false;
    G_FOUR_LINES : boolean := false;
    G_PARITY_PORTS : boolean := false;
    -- f_q_o two clocks after a read, through the output registers of the block RAMs (the fill unit
    -- then has no register of its own, G_LB_QREG)
    G_F_REG : boolean := false;
    -- second read of the pixel port: p_pair_i reads the pixels x and x+1 (x even) in one clock (G_PPC = 1)
    G_PAIR : boolean := false;
    G_FAST_CLEAR : boolean := false
    );
  port (
    f_clk_i  : in  std_logic;
    f_en_i   : in  std_logic;
    f_we_i   : in  std_logic;
    f_bank_i : in  std_logic;
    f_word_i : in  unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0);
    f_mask_i : in  std_logic_vector(G_FILL_W-1 downto 0);
    f_data_i : in  std_logic_vector(G_FILL_W*32-1 downto 0);
    f_q_o    : out std_logic_vector(G_FILL_W*32-1 downto 0);

    p_clk_i  : in  std_logic;
    p_en_i   : in  std_logic;
    p_bank_i : in  std_logic;
    p_x_i    : in  unsigned(G_X_BITS-1 downto 0);
    p_q_o    : out std_logic_vector(G_PPC*32-1 downto 0);
    -- G_PAIR: the pixels x+1 and x of the last reads, not masked with p_en_i. It is also complete when
    -- p_q_o has the odd pixel of a normal read (the RAM of the even pixel holds its output)
    p_pair_i : in  std_logic := '0';
    p_pair_o : out std_logic_vector(63 downto 0);
    f_bank_hi_i, p_bank_hi_i : in std_logic := '0';
    f_read_i, f_read_bank_i, f_read_bank_hi_i : in std_logic := '0';
    f_read_word_i : in unsigned(f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0)
      := (others => '0');
    -- G_PARITY_PORTS (with G_SPLIT_COLOR): the fill side drives each parity bank directly
    -- (sgpu_fill_unit with G_COLOR_HOLD); the f_* port and f_read_* are not used. Index
    -- k * G_FILL_W + l is lane l of the bank of parity k; pp_rpar_i is the parity of a read.
    pp_en_i   : in std_logic_vector(2*G_FILL_W-1 downto 0) := (others => '0');
    pp_we_i   : in std_logic_vector(1 downto 0) := (others => '0');
    pp_bank_i : in std_logic_vector(1 downto 0) := (others => '0');
    pp_hi_i   : in std_logic_vector(1 downto 0) := (others => '0');
    pp_word_i : in unsigned(2*f_clog2((G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W)-1 downto 0) := (others => '0');
    pp_data_i : in std_logic_vector(2*G_FILL_W*32-1 downto 0) := (others => '0');
    pp_rpar_i : in std_logic := '0';
    -- G_FAST_CLEAR
    p_key_we_i   : in std_logic := '0';
    p_key_bank_i : in std_logic_vector(1 downto 0) := "00";
    p_key_i      : in std_logic_vector(24 downto 0) := (others => '0')
    );
end entity sgpu_line_buffer;

architecture rtl of sgpu_line_buffer is

  constant C_WORDS     : positive := (G_MAX_WIDTH + G_FILL_W - 1) / G_FILL_W;
  constant C_WORD_BITS : natural  := f_clog2(C_WORDS);
  constant C_GROUPS    : positive := G_FILL_W / G_PPC;

  type q_t is array (0 to G_FILL_W-1) of std_logic_vector(31 downto 0);
  signal p_q_lane, p_q_ram : q_t;          -- pixels, words of the RAMs
  signal p_key : std_logic_vector(31 downto 0) := (others => '0');

  function f_expand(k : std_logic_vector(24 downto 0)) return std_logic_vector is
  begin
    return (31 downto 24 => k(24)) & k(23 downto 0);
  end function f_expand;

  signal p_addr  : unsigned(C_WORD_BITS downto 0);
  signal p_group : natural range 0 to C_GROUPS-1;
  signal p_in    : std_logic;
  signal p_grp_d, p_grp_r : natural range 0 to C_GROUPS-1 := 0;
  signal p_in_d, p_in_r  : std_logic := '0';
  signal p_parity_d : std_logic := '0';
  signal f_addr  : unsigned(C_WORD_BITS downto 0);
  signal f_parity_r, p_parity_r : std_logic := '0';

  function f_eq(a, b : natural) return std_logic is
  begin
    if a = b then
      return '1';
    end if;
    return '0';
  end function f_eq;

begin

  assert G_FILL_W mod G_PPC = 0
    report "sgpu_line_buffer: G_FILL_W must be a multiple of G_PPC" severity failure;

  f_addr  <= f_bank_i & f_word_i;
  p_in    <= '1' when p_x_i < G_MAX_WIDTH else '0';
  p_group <= (to_integer(p_x_i) mod G_FILL_W) / G_PPC;
  p_addr  <= p_bank_i & resize(p_x_i / G_FILL_W, C_WORD_BITS);

  assert not G_FOUR_LINES or G_SPLIT_COLOR severity failure;
  assert not G_PARITY_PORTS or G_SPLIT_COLOR
    report "sgpu_line_buffer: G_PARITY_PORTS requires G_SPLIT_COLOR" severity failure;

  -- G_FAST_CLEAR: the keys of the banks. p_key has the clock of p_q_o (two clocks after the read)
  key_g : if G_FAST_CLEAR generate
    type key_t is array (0 to 3) of std_logic_vector(24 downto 0);
    signal keys : key_t := (others => (others => '0'));
    attribute ram_style : string;
    attribute ram_style of keys : signal is "distributed";
    signal p_kbank : unsigned(1 downto 0) := "00";
  begin
    process(p_clk_i)
    begin
      if rising_edge(p_clk_i) then
        if p_key_we_i = '1' then
          keys(to_integer(unsigned(p_key_bank_i))) <= p_key_i;
        end if;
        p_kbank <= p_bank_hi_i & p_bank_i;
        p_key   <= f_expand(keys(to_integer(p_kbank)));
      end if;
    end process;
  else generate
    p_key <= (others => '0');
  end generate key_g;
  key_lane_g : for l in 0 to G_FILL_W-1 generate
    p_q_lane(l) <= p_q_ram(l) xor p_key;
  end generate key_lane_g;

  legacy_g : if not G_SPLIT_COLOR generate
  lanes : for l in 0 to G_FILL_W-1 generate
    signal a_en, b_en : std_logic;
  begin
    a_en <= f_en_i and f_mask_i(l);
    b_en <= p_en_i and p_in when p_group = l / G_PPC else '0';

    ram : entity work.sgpu_lb_ram
      generic map (G_ADDR_BITS => C_WORD_BITS + 1, G_WIDTH => 32, G_B_REG => true, G_A_REG => G_F_REG)
      port map (
        a_clk_i  => f_clk_i,
        a_en_i   => a_en,
        a_we_i   => f_we_i,
        a_addr_i => f_addr,
        a_d_i    => f_data_i(l*32+31 downto l*32),
        a_q_o    => f_q_o(l*32+31 downto l*32),
        b_clk_i  => p_clk_i,
        b_en_i   => b_en,
        b_clr_i  => '1',
        b_addr_i => p_addr,
        b_q_o    => p_q_ram(l));
  end generate lanes;
  else generate
    constant C_ADDR : positive := C_WORD_BITS + boolean'pos(G_FOUR_LINES);
    type lane_ports_t is array (0 to 1) of q_t;
    signal fill_q, pixel_q : lane_ports_t;
    signal f_parity_q : std_logic := '0';   -- the parity of f_q_o (G_F_REG: one clock later)
    signal f_par_sel : std_logic;
  begin
    parity_g : for k in 0 to 1 generate
      constant C_P : std_logic := std_logic'val(k+2);
      signal a_en, a_wr, use_extra : std_logic;
      signal a_addr, b_addr : unsigned(C_ADDR-1 downto 0);
      signal rd_addr : unsigned(C_WORD_BITS downto 0);
      signal f_hi, f_low : std_logic;
      signal a_d : std_logic_vector(G_FILL_W*32-1 downto 0);
    begin
      pp_sel_g : if G_PARITY_PORTS generate
        use_extra <= '0';
        a_en <= '0';
        a_wr <= pp_we_i(k);
        rd_addr <= pp_bank_i(k) & pp_word_i((k+1)*C_WORD_BITS-1 downto k*C_WORD_BITS);
        f_hi <= pp_hi_i(k);
        a_d <= pp_data_i((k+1)*G_FILL_W*32-1 downto k*G_FILL_W*32);
      else generate
        use_extra <= '1' when f_read_i = '1' and f_read_word_i(0) = C_P else '0';
        a_en <= '1' when use_extra = '1' or (f_en_i = '1' and f_word_i(0) = C_P) else '0';
        a_wr <= f_we_i and not use_extra;
        rd_addr <= f_read_bank_i & f_read_word_i when use_extra = '1' else f_addr;
        f_hi <= f_read_bank_hi_i when use_extra = '1' else f_bank_hi_i;
        a_d <= f_data_i;
      end generate pp_sel_g;
      f_low <= rd_addr(C_WORD_BITS);
      addr_four_g : if G_FOUR_LINES generate
        a_addr <= f_hi & f_low & rd_addr(C_WORD_BITS-1 downto 1);
        b_addr <= p_bank_hi_i & p_bank_i & p_addr(C_WORD_BITS-1 downto 1);
      else generate
        a_addr <= f_low & rd_addr(C_WORD_BITS-1 downto 1);
        b_addr <= p_bank_i & p_addr(C_WORD_BITS-1 downto 1);
      end generate addr_four_g;
      lanes_g : for l in 0 to G_FILL_W-1 generate
        signal ae, be : std_logic;
      begin
        ae <= pp_en_i(k*G_FILL_W+l) when G_PARITY_PORTS else a_en and (f_mask_i(l) or use_extra);
        be_g : if G_PAIR generate
          be <= p_en_i and p_in and (p_pair_i or f_eq(p_group mod 2, l mod 2))
                when p_addr(0) = C_P and p_group / 2 = l / 2 else '0';
        else generate
          be <= p_en_i and p_in when p_addr(0) = C_P and p_group = l/G_PPC else '0';
        end generate be_g;
        ram : entity work.sgpu_lb_ram
          generic map (G_ADDR_BITS => C_ADDR, G_WIDTH => 32, G_B_REG => true, G_A_REG => G_F_REG)
          port map (a_clk_i => f_clk_i, a_en_i => ae, a_we_i => a_wr, a_addr_i => a_addr,
                    a_d_i => a_d(l*32+31 downto l*32), a_q_o => fill_q(k)(l),
                    b_clk_i => p_clk_i, b_en_i => be, b_clr_i => '1', b_addr_i => b_addr,
                    b_q_o => pixel_q(k)(l));
      end generate lanes_g;
    end generate parity_g;
    process(f_clk_i)
    begin
      if rising_edge(f_clk_i) then
        f_parity_q <= f_parity_r;
        if G_PARITY_PORTS then
          f_parity_r <= pp_rpar_i;   -- the q of a read is the bank of its parity
        else
          f_parity_r <= f_read_word_i(0) when f_read_i = '1' else f_word_i(0);
          assert f_read_i /= '1' or (f_en_i = '1' and f_we_i = '1' and f_read_word_i(0) /= f_word_i(0))
            report "simultaneous color ports require different word parities" severity failure;
        end if;
      end if;
    end process;
    p_q_ram <= pixel_q(0) when p_parity_r = '0' else pixel_q(1);
    f_par_sel <= f_parity_q when G_F_REG else f_parity_r;
    fill_q_g : for l in 0 to G_FILL_W-1 generate
      f_q_o(l*32+31 downto l*32) <= fill_q(0)(l) when f_par_sel = '0' else fill_q(1)(l);
    end generate fill_q_g;
  end generate legacy_g;

  sel : process(p_clk_i)
  begin
    if rising_edge(p_clk_i) then
      -- the selection follows the data through the two registers of the RAM read
      p_grp_d <= p_group;
      p_in_d  <= p_en_i and p_in;
      p_parity_d <= p_addr(0);
      p_grp_r <= p_grp_d;
      p_in_r  <= p_in_d;
      p_parity_r <= p_parity_d;
    end if;
  end process sel;

  pair_g : if G_PAIR generate
    signal q_pair : std_logic_vector(63 downto 0);
  begin
    assert G_PPC = 1 and G_SPLIT_COLOR
      report "sgpu_line_buffer: G_PAIR requires G_PPC = 1 and G_SPLIT_COLOR" severity failure;
    q_pair   <= p_q_lane((p_grp_r / 2) * 2 + 1) & p_q_lane((p_grp_r / 2) * 2);
    p_pair_o <= q_pair;
    p_q_o    <= (others => '0') when p_in_r = '0' else
                q_pair(31 downto 0) when p_grp_r mod 2 = 0 else q_pair(63 downto 32);
  else generate
    p_pair_o <= (others => '0');
    outp : for j in 0 to G_PPC-1 generate
      p_q_o(j*32+31 downto j*32) <= p_q_lane(p_grp_r*G_PPC + j) when p_in_r = '1' else (others => '0');
    end generate outp;
  end generate pair_g;

end architecture rtl;
