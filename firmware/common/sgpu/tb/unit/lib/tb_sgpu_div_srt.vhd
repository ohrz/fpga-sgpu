-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_div_srt
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_div_srt.vhd
-- Created    : 2026-12-22
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Random divisions with the widths of the plane dividers, 1 to 31 steps, against floor(V / D) with
--   V = (w0 + q D) 4^m + low. The vectors of the setup have few divisions with more than 12 steps, thus this test has
--   all step counts with the same rate. Gaps at the input are random, the order of the results is checked.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

entity tb_sgpu_div_srt is
  generic (G_COUNT : natural := 40000; G_SEED : positive := 1;
           G_OUT_DIR : string := ".");   -- G_OUT_DIR: not used
end entity tb_sgpu_div_srt;

architecture sim of tb_sgpu_div_srt is
  constant C_DW : positive := 37;
  constant C_NW : positive := 21;
  constant C_QW : positive := 36;
  constant C_Q  : positive := 64;                       -- results in flight, more than the units have
  type exp_t is array (0 to C_Q-1) of std_logic_vector(2*C_QW-1 downto 0);
  signal ex      : exp_t := (others => (others => '0'));
  signal clk     : std_logic := '0';
  signal clr     : std_logic := '1';
  signal stop    : boolean := false;
  signal iv, ir  : std_logic := '0';
  signal ov      : std_logic;
  signal w       : std_logic_vector(2*(C_DW+1)-1 downto 0) := (others => '0');
  signal l       : std_logic_vector(2*C_NW-1 downto 0) := (others => '0');
  signal q, neg  : std_logic_vector(1 downto 0) := "00";
  signal d       : unsigned(C_DW-1 downto 0) := (C_DW-1 => '1', others => '0');
  signal m       : unsigned(4 downto 0) := "00001";
  signal oq      : std_logic_vector(2*C_QW-1 downto 0);
  signal n_in    : natural := 0;
  signal n_out   : natural := 0;
begin

  clk <= not clk after 5 ns when not stop;

  dut : entity work.sgpu_div_srt
    generic map (G_N => 5, G_NUM => 2, G_DW => C_DW, G_NW => C_NW, G_QW => C_QW)
    port map (clk_i => clk, clr_i => clr, i_valid_i => iv, i_ready_o => ir, i_w_i => w, i_l_i => l, i_q_i => q,
              i_neg_i => neg, i_d_i => d, i_m_i => m, o_pop_o => open, o_valid_o => ov, o_q_o => oq);

  stim_p : process
    variable s1 : positive := G_SEED;
    variable s2 : positive := 77;
    variable x  : real;
    subtype big_t is signed(119 downto 0);
    variable dv, wv, lv, v, qv : big_t;
    variable lb                : unsigned(C_NW-1 downto 0);
    variable e                 : std_logic_vector(2*C_QW-1 downto 0);
    variable mi                : natural;
    impure function rnd(n : positive) return natural is
    begin
      uniform(s1, s2, x);
      return integer(trunc(x * real(n)));
    end function;
    impure function bits(n : positive) return unsigned is
      variable r : unsigned(n-1 downto 0);
    begin
      for i in r'range loop
        r(i) := '1' when rnd(2) = 1 else '0';
      end loop;
      return r;
    end function;
  begin
    for i in 1 to 4 loop
      wait until rising_edge(clk);
    end loop;
    clr <= '0';
    for i in 0 to G_COUNT-1 loop
      mi := 1 + rnd(31);
      dv := (others => '0');
      dv(C_DW-1 downto 0) := signed(bits(C_DW));
      case rnd(6) is
        when 0      => dv(C_DW-2 downto 0) := (others => '0');       -- the ends of the range of D
        when 1      => dv(C_DW-2 downto 0) := (others => '1');
        when others => null;
      end case;
      dv(C_DW-1) := '1';
      m <= to_unsigned(mi, 5);
      d <= unsigned(dv(C_DW-1 downto 0));
      for k in 0 to 1 loop
        -- w0: random in -2/3 D .. 2/3 D, sometimes the ends, 0 and -1
        wv := (others => '0');
        wv(C_DW-1 downto 0) := signed(bits(C_DW));
        wv := wv mod (resize(shift_left(dv, 1) / 3, 120) + 1);
        case rnd(8) is
          when 0      => wv := resize(shift_left(dv, 1) / 3 - 1, 120);
          when 1      => wv := to_signed(0, 120);
          when 2      => wv := to_signed(1, 120);
          when others => null;
        end case;
        if rnd(2) = 1 then
          wv := -wv;
        end if;
        -- the numerator bits below 4^m: the top 2 m bits of l
        lb := bits(C_NW);
        for b in 0 to C_NW-1 loop
          if C_NW - b > 2*mi then
            lb(b) := '0';
          end if;
        end loop;
        lv := (others => '0');
        lv(C_NW-1 downto 0) := signed(lb);
        lv := shift_right(shift_left(lv, 2*mi), C_NW);
        q(k)   <= '0';
        neg(k) <= '0';
        v := shift_left(wv, 2*mi) + lv;
        if rnd(4) = 0 then
          q(k) <= '1';
          v := v + shift_left(dv, 2*mi);
        end if;
        qv := v / dv;
        if v < 0 and qv * dv /= v then                                -- floor
          qv := qv - 1;
        end if;
        if rnd(3) = 0 then
          neg(k) <= '1';
          qv := not qv;
        end if;
        w((k+1)*(C_DW+1)-1 downto k*(C_DW+1)) <= std_logic_vector(wv(C_DW downto 0));
        l((k+1)*C_NW-1 downto k*C_NW)         <= std_logic_vector(lb);
        e((k+1)*C_QW-1 downto k*C_QW)         := std_logic_vector(qv(C_QW-1 downto 0));
      end loop;
      ex(i mod C_Q) <= e;
      iv <= '1';
      loop
        wait until rising_edge(clk);
        exit when ir = '1';
      end loop;
      n_in <= n_in + 1;
      iv   <= '0';
      if rnd(4) = 0 then
        for g in 0 to rnd(40) loop
          wait until rising_edge(clk);
        end loop;
      end if;
    end loop;
    for i in 1 to 400 loop
      wait until rising_edge(clk);
    end loop;
    assert n_out = G_COUNT report "results are missing: " & integer'image(n_out) severity failure;
    report "tb_sgpu_div_srt: PASS (" & integer'image(n_out) & " divisions)";
    stop <= true;
    wait;
  end process stim_p;

  check_p : process(clk)
  begin
    if rising_edge(clk) and ov = '1' then
      assert oq = ex(n_out mod C_Q) report "tb_sgpu_div_srt: result " & integer'image(n_out) & " differs" severity failure;
      n_out <= n_out + 1;
    end if;
  end process check_p;

end architecture sim;
