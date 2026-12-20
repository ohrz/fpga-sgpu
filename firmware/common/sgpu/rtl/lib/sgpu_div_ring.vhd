-------------------------------------------------------------------------------
-- Title      : Ring of radix-4 dividers for a stream of divisions
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_div_ring.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-18
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   G_N divider units take a stream of divisions in turn (unit 0, 1, ..,
--   G_N-1, 0, ..), and the results come out in the same order. A division
--   has G_NUM numerators with one denominator d (at most G_DW bits). It
--   takes m clocks (its own number of quotient digits) and one clock for
--   the load. Thus the rate is G_N / (m + 1) divisions for each clock, with
--   the mean of m of the stream (if the steps of neighbours are similar).
--
--   A restoring radix-4 division with the remainder in place: the caller
--   aligns each numerator M (0 <= M < d * 4^m):
--     i_r_i  M / 4^m (less than d)
--     i_l_i  the low 2 m bits of M at the top of G_LW bits, the bits below
--            are 0, or 1 with i_neg_i
--   Each step takes the next two bits of l, r4 = 4 r + bits, the digit j is
--   the largest of 0 .. 3 with j * d <= r4, r = r4 - j * d, and j goes into
--   the low end of l. After m steps l has the quotient, r the remainder.
--   i_neg_i: the quotient bits are inverted (floor(N / d) = not
--   floor(not N / d) for N < 0); l then has not q in all G_LW bits.
--   Compared to sgpu_div_r4g (the denominator moves and the numerator stays)
--   the subtractors have G_DW + 3 and not G_LW + 3 bits, and the
--   denominator registers have no multiplexer.
--
--   G_SERIAL: r4 - 2 d first, then the result - d. This needs fewer LUTs
--   (about 25 %) and no register for 3 d, but two carry chains in one clock
--   (at 150 MHz only for a small G_DW: 18 bits are good, 37 bits are not).
--
--   Handshake: a division is taken with i_valid_i and i_ready_o. The output
--   has no ready: o_pop_o = 1 announces the next result, o_valid_o = 1 has
--   it one clock later (registers). i_m_i is 1 or more. clr_i removes all
--   divisions.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_div_ring is
  generic (
    G_N   : positive := 6;        -- divider units
    G_NUM : positive := 2;        -- numerators of a division
    G_DW  : positive := 37;       -- denominator bits
    G_LW  : positive := 56;       -- bits of l, even, 2 * m at most
    G_QW  : positive := 36;       -- quotient bits of the output (the low bits)
    G_SERIAL : boolean := false   -- two subtractors in a row and not three side by side
    );
  port (
    clk_i     : in  std_logic;
    clr_i     : in  std_logic;
    i_valid_i : in  std_logic;
    i_ready_o : out std_logic;
    i_r_i     : in  std_logic_vector(G_NUM*G_DW-1 downto 0);
    i_l_i     : in  std_logic_vector(G_NUM*G_LW-1 downto 0);
    i_neg_i   : in  std_logic_vector(G_NUM-1 downto 0);
    i_d_i     : in  unsigned(G_DW-1 downto 0);
    i_d3_i    : in  unsigned(G_DW+1 downto 0);     -- 3 * d
    i_m_i     : in  unsigned(4 downto 0);          -- steps, 1 or more
    o_pop_o   : out std_logic;
    o_valid_o : out std_logic;
    o_q_o     : out std_logic_vector(G_NUM*G_QW-1 downto 0);
    o_r_o     : out std_logic_vector(G_NUM*G_DW-1 downto 0)
    );
end entity sgpu_div_ring;

architecture rtl of sgpu_div_ring is
  constant C_T : positive := G_DW + 3;             -- compare width, the sign is bit C_T-1

  type q_arr_t is array (0 to G_N-1) of std_logic_vector(G_NUM*G_QW-1 downto 0);
  type r_arr_t is array (0 to G_N-1) of std_logic_vector(G_NUM*G_DW-1 downto 0);
  signal u_q    : q_arr_t;
  signal u_r    : r_arr_t;
  signal busy   : std_logic_vector(0 to G_N-1) := (others => '0');
  signal fin    : std_logic_vector(0 to G_N-1) := (others => '0');   -- busy and the result is ready
  signal wr, rd : natural range 0 to G_N-1 := 0;
  signal load   : std_logic_vector(0 to G_N-1);
  signal ready  : std_logic;
  signal pop    : std_logic;
begin

  assert G_LW mod 2 = 0 and G_QW <= G_LW report "sgpu_div_ring: G_LW or G_QW" severity failure;

  -- a busy unit at wr: the ring is full, the unit is also the oldest (wr = rd). It is free when its result goes
  -- out in this clock.
  ready     <= not busy(wr) or fin(wr);
  pop       <= fin(rd);
  i_ready_o <= ready;
  o_pop_o   <= pop;

  ctrl_p : process(clk_i)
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
      o_q_o     <= u_q(rd);
      o_r_o     <= u_r(rd);
      if clr_i = '1' then
        busy      <= (others => '0');
        wr        <= 0;
        rd        <= 0;
        o_valid_o <= '0';
      end if;
    end if;
  end process ctrl_p;

  unit_g : for u in 0 to G_N-1 generate
    type rem_t is array (0 to G_NUM-1) of unsigned(G_DW-1 downto 0);
    type low_t is array (0 to G_NUM-1) of std_logic_vector(G_LW-1 downto 0);
    signal r   : rem_t := (others => (others => '0'));
    signal l   : low_t := (others => (others => '0'));
    signal ng  : std_logic_vector(G_NUM-1 downto 0) := (others => '0');
    signal d   : unsigned(G_DW-1 downto 0) := (others => '0');
    signal d3  : unsigned(G_DW+1 downto 0) := (others => '0');
    signal cnt : unsigned(4 downto 0) := (others => '0');
    signal run : std_logic := '0';
  begin
    load(u) <= i_valid_i and ready when wr = u else '0';

    unit_p : process(clk_i)
      variable r4, t1, t2, t3 : unsigned(C_T-1 downto 0);
      variable j              : std_logic_vector(1 downto 0);
    begin
      if rising_edge(clk_i) then
        if pop = '1' and rd = u then
          fin(u) <= '0';
        end if;
        if load(u) = '1' then
          for k in 0 to G_NUM-1 loop
            r(k) <= unsigned(i_r_i((k+1)*G_DW-1 downto k*G_DW));
            l(k) <= i_l_i((k+1)*G_LW-1 downto k*G_LW);
          end loop;
          ng  <= i_neg_i;
          d   <= i_d_i;
          d3  <= i_d3_i;
          cnt <= i_m_i;
          run <= '1';
        elsif run = '1' then
          for k in 0 to G_NUM-1 loop
            r4 := '0' & r(k) & unsigned(l(k)(G_LW-1 downto G_LW-2));
            if G_SERIAL then
              t2   := r4 - shift_left(resize(d, C_T), 1);
              j(1) := not t2(C_T-1);
              t1   := r4;
              if j(1) = '1' then
                t1 := t2;
              end if;
              t3   := t1 - d;
              j(0) := not t3(C_T-1);
              r(k) <= t1(G_DW-1 downto 0);
              if j(0) = '1' then
                r(k) <= t3(G_DW-1 downto 0);
              end if;
            else
              t1 := r4 - d;
              t2 := r4 - shift_left(resize(d, C_T), 1);
              t3 := r4 - d3;
              if t3(C_T-1) = '0' then
                r(k) <= t3(G_DW-1 downto 0);
                j    := "11";
              elsif t2(C_T-1) = '0' then
                r(k) <= t2(G_DW-1 downto 0);
                j    := "10";
              elsif t1(C_T-1) = '0' then
                r(k) <= t1(G_DW-1 downto 0);
                j    := "01";
              else
                r(k) <= r4(G_DW-1 downto 0);
                j    := "00";
              end if;
            end if;
            l(k) <= l(k)(G_LW-3 downto 0) & (j xor (ng(k), ng(k)));
          end loop;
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

    out_g : for k in 0 to G_NUM-1 generate
      u_q(u)((k+1)*G_QW-1 downto k*G_QW) <= l(k)(G_QW-1 downto 0);
      u_r(u)((k+1)*G_DW-1 downto k*G_DW) <= std_logic_vector(r(k));
    end generate out_g;
  end generate unit_g;

end architecture rtl;
