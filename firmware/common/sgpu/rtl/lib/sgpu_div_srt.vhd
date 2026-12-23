-------------------------------------------------------------------------------
-- Title      : Ring of radix-4 SRT dividers for a stream of divisions
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_div_srt.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-22
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The function of sgpu_div_ring (G_N units in turn, the results in the order of the input, m + 1 clocks for each
--   division) with fewer LUTs for a wide denominator. sgpu_div_ring has three subtractors for each numerator (r - d,
--   r - 2 d, r - 3 d) and selects with the full carry chains. Here the quotient digit is one of -2 .. 2 and comes from
--   the 6 highest bits of the partial remainder w and the 3 bits below the highest bit of d. Thus there is one adder
--   (w4 - digit * d, one LUT for each bit), and no register for 3 d. For this d must be normalized.
--
--   Input (the caller aligns): D = i_d_i with the bit G_DW-1 = 1. A numerator is V = w0 * 4^m + low: i_w_i = w0 has the sign and
--   -2/3 D <= w0 <= 2/3 D, i_l_i has the next G_NW numerator bits (all others are 0). A numerator with 2/3 D < V / 4^m < D
--   is possible with w0 - D and i_q_i = 1 (the first quotient digit, with the weight 4^m).
--   Each step: w4 = 4 w + the next two bits of l, w = w4 - j D with abs(w) <= 2/3 D. The digit j (modulo 4) goes into the low
--   end of l, and the sign of j into n. At the end q = l - 4 n, minus 1 for w < 0: floor(V / D), the low G_QW bits.
--   i_neg_i: the output is not q (floor(N / D) = not floor(not N / D) for N < 0).
--   l has G_QW bits for the numerator bits (from the top) and for the quotient. A division with more than G_QW / 2 steps
--   moves quotient bits out at the top: after 12 steps the bits at the top do not go into w.
--
--   Selection of the digit: sgpu_srt_pkg (one LUT6 from registers of their own, em).
--
--   Handshake: as sgpu_div_ring. A division is taken with i_valid_i and i_ready_o. o_pop_o = 1 announces the next result,
--   o_valid_o = 1 has it one clock later (registers). i_m_i is 1 or more. clr_i removes all divisions.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_srt_pkg.all;

entity sgpu_div_srt is
  generic (
    G_N   : positive := 5;        -- divider units
    G_NUM : positive := 2;        -- numerators of a division
    G_DW  : positive := 37;       -- denominator bits
    G_NW  : positive := 21;       -- numerator bits in i_l_i, 24 at most
    G_QW  : positive := 36        -- quotient bits (the low bits), even, 26 or more
    );
  port (
    clk_i     : in  std_logic;
    clr_i     : in  std_logic;
    i_valid_i : in  std_logic;
    i_ready_o : out std_logic;
    i_w_i     : in  std_logic_vector(G_NUM*(G_DW+1)-1 downto 0);
    i_l_i     : in  std_logic_vector(G_NUM*G_NW-1 downto 0);
    i_q_i     : in  std_logic_vector(G_NUM-1 downto 0);
    i_neg_i   : in  std_logic_vector(G_NUM-1 downto 0);
    i_d_i     : in  unsigned(G_DW-1 downto 0);
    i_m_i     : in  unsigned(4 downto 0);          -- steps, 1 or more
    o_pop_o   : out std_logic;
    o_valid_o : out std_logic;
    o_q_o     : out std_logic_vector(G_NUM*G_QW-1 downto 0)
    );
end entity sgpu_div_srt;

architecture rtl of sgpu_div_srt is
  constant C_NB : positive := G_QW/2 - 1;          -- sign bits that have a weight below 2^G_QW

  type q_arr_t is array (0 to G_N-1) of std_logic_vector(G_NUM*G_QW-1 downto 0);
  type n_arr_t is array (0 to G_N-1) of std_logic_vector(G_NUM*C_NB-1 downto 0);
  type s_arr_t is array (0 to G_N-1) of std_logic_vector(G_NUM-1 downto 0);
  signal u_l    : q_arr_t;
  signal u_n    : n_arr_t;
  signal u_s    : s_arr_t;                                           -- w < 0
  signal u_ng   : s_arr_t;
  signal busy   : std_logic_vector(0 to G_N-1) := (others => '0');
  signal fin    : std_logic_vector(0 to G_N-1) := (others => '0');   -- busy and the result is ready
  signal wr, rd : natural range 0 to G_N-1 := 0;
  signal load   : std_logic_vector(0 to G_N-1);
  signal ready  : std_logic;
  signal pop    : std_logic;

begin

  assert G_QW mod 2 = 0 and G_QW >= 26 and G_NW <= 24 and G_NW < G_QW report "sgpu_div_srt: G_QW or G_NW" severity failure;

  -- a busy unit at wr: the ring is full, the unit is also the oldest (wr = rd). It is free when its result goes
  -- out in this clock.
  ready     <= not busy(wr) or fin(wr);
  pop       <= fin(rd);
  i_ready_o <= ready;
  o_pop_o   <= pop;

  ctrl_p : process(clk_i)
    variable a, b, s : unsigned(G_QW downto 0);
    variable ng      : std_logic;
  begin
    if rising_edge(clk_i) then
      if pop = '1' then
        busy(rd) <= '0';
        rd       <= 0 when rd = G_N - 1 else rd + 1;
      end if;
      if i_valid_i = '1' and ready = '1' then
        busy(wr) <= '1';
        wr       <= 0 when wr = G_N - 1 else wr + 1;
      end if;
      o_valid_o <= pop;
      -- q = l - 4 n - s, or not q = not l + 4 n + s: one adder
      for k in 0 to G_NUM-1 loop
        ng := u_ng(rd)(k);
        a  := unsigned(u_l(rd)((k+1)*G_QW-1 downto k*G_QW)) & '1';
        b  := (others => '0');
        for i in 0 to C_NB-1 loop
          b(2*i+3) := u_n(rd)(k*C_NB+i);
        end loop;
        b(0) := u_s(rd)(k);
        for i in 1 to G_QW loop
          a(i) := a(i) xor ng;
        end loop;
        for i in 0 to G_QW loop
          b(i) := b(i) xor not ng;
        end loop;
        s := a + b;
        o_q_o((k+1)*G_QW-1 downto k*G_QW) <= std_logic_vector(s(G_QW downto 1));
      end loop;
      if clr_i = '1' then
        busy      <= (others => '0');
        wr        <= 0;
        rd        <= 0;
        o_valid_o <= '0';
      end if;
    end if;
  end process ctrl_p;

  unit_g : for u in 0 to G_N-1 generate
    subtype w_t is unsigned(G_DW downto 0);
    type w_arr_t is array (0 to G_NUM-1) of w_t;
    type l_arr_t is array (0 to G_NUM-1) of std_logic_vector(G_QW-1 downto 0);
    type nb_arr_t is array (0 to G_NUM-1) of std_logic_vector(C_NB-1 downto 0);
    signal w   : w_arr_t := (others => (others => '0'));
    signal l   : l_arr_t := (others => (others => '0'));
    type em_arr_t is array (0 to G_NUM-1) of unsigned(3 downto 0);
    signal em  : em_arr_t := (others => (others => '0'));            -- srt_mag of w
    signal i1  : std_logic := '0';                                   -- srt_i1 and srt_c0 of d
    signal c0  : std_logic := '0';
    signal n   : nb_arr_t := (others => (others => '0'));
    signal ng  : std_logic_vector(G_NUM-1 downto 0) := (others => '0');
    signal d   : unsigned(G_DW-1 downto 0) := (others => '0');
    signal cnt : unsigned(4 downto 0) := (others => '0');
    signal stp : unsigned(3 downto 0) := (others => '0');            -- steps done, 12 at most
    signal run : std_logic := '0';
  begin
    load(u) <= i_valid_i and ready when wr = u else '0';

    unit_p : process(clk_i)
      variable sl         : std_logic_vector(1 downto 0);
      variable x          : unsigned(G_DW downto 0);
      variable neg        : std_logic;
      variable s1, s2     : std_logic;                               -- abs(j) = 1, abs(j) = 2
      variable a, b, s    : unsigned(G_DW+1 downto 0);
      variable old        : boolean;                                 -- no numerator bits in l
    begin
      if rising_edge(clk_i) then
        if pop = '1' and rd = u then
          fin(u) <= '0';
        end if;
        old := stp(3 downto 2) = "11";
        if load(u) = '1' then
          for k in 0 to G_NUM-1 loop
            x       := unsigned(i_w_i((k+1)*(G_DW+1)-1 downto k*(G_DW+1)));
            w(k)    <= x;
            em(k)   <= srt_mag(x(G_DW downto G_DW-5), srt_i1(i_d_i(G_DW-2 downto G_DW-4)));
            l(k)    <= (others => '0');
            l(k)(G_QW-1 downto G_QW-G_NW) <= i_l_i((k+1)*G_NW-1 downto k*G_NW);
            l(k)(0) <= i_q_i(k);
            n(k)    <= (others => '0');
          end loop;
          ng  <= i_neg_i;
          d   <= i_d_i;
          i1  <= srt_i1(i_d_i(G_DW-2 downto G_DW-4));
          c0  <= srt_c0(i_d_i(G_DW-2 downto G_DW-4));
          cnt <= i_m_i;
          stp <= (others => '0');
          run <= '1';
        elsif run = '1' then
          for k in 0 to G_NUM-1 loop
            neg := w(k)(G_DW);
            sl  := srt_sel(em(k), d(G_DW-2), c0);
            s1  := sl(0);
            s2  := sl(1);
            -- w4 - j * d: the operand is not (j * d) with a carry, or abs(j) * d
            a := w(k)(G_DW-2 downto 0) & unsigned(l(k)(G_QW-1 downto G_QW-2)) & '1';
            if old then
              a(2 downto 1) := "00";
            end if;
            for i in 0 to G_DW loop
              b(i+1) := '0';
              if s2 = '1' then
                if i > 0 then
                  b(i+1) := d(i-1);
                end if;
              elsif s1 = '1' and i < G_DW then
                b(i+1) := d(i);
              end if;
              b(i+1) := b(i+1) xor not neg;
            end loop;
            b(0) := not neg;
            s    := a + b;
            x    := s(G_DW+1 downto 1);
            w(k) <= x;
            em(k) <= srt_mag(x(G_DW downto G_DW-5), i1);
            -- j modulo 4: 1 is 01, -1 is 11, 2 and -2 are 10
            l(k) <= l(k)(G_QW-3 downto 0) & (s2 or (s1 and neg)) & s1;
            n(k) <= n(k)(C_NB-2 downto 0) & ((s1 or s2) and neg);
          end loop;
          if not old then
            stp <= stp + 1;
          end if;
          cnt <= cnt - 1;
          if cnt = 1 then
            run    <= '0';
            fin(u) <= '1';
          end if;
        end if;
        if clr_i = '1' then
          run    <= '0';
          fin(u) <= '0';
        end if;
      end if;
    end process unit_p;

    -- synthesis translate_off
    check_p : process(clk_i)
      variable x : signed(G_DW+4 downto 0);
    begin
      if rising_edge(clk_i) and (run = '1' or fin(u) = '1') then
        for k in 0 to G_NUM-1 loop
          x := abs(resize(signed(w(k)), G_DW+5));
          assert x + x + x <= signed(resize(d, G_DW+5) & '0') report "sgpu_div_srt: remainder too large" severity failure;
        end loop;
      end if;
    end process check_p;
    -- synthesis translate_on

    out_g : for k in 0 to G_NUM-1 generate
      u_l(u)((k+1)*G_QW-1 downto k*G_QW) <= l(k);
      u_n(u)((k+1)*C_NB-1 downto k*C_NB) <= n(k);
      u_s(u)(k)  <= w(k)(G_DW);
      u_ng(u)(k) <= ng(k);
    end generate out_g;
  end generate unit_g;

end architecture rtl;
