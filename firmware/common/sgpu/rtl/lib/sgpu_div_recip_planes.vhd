-------------------------------------------------------------------------------
-- Shared reciprocal and exact quotient correction for triangle planes.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_div_recip_planes is
  port (
    clk_i   : in  std_logic;
    start_i : in  std_logic;
    den_i   : in  unsigned(36 downto 0);
    steps_i : in  unsigned(5 downto 0);
    d1_i    : in  unsigned(57 downto 0);
    neg_i   : in  std_logic_vector(7 downto 0);
    num_i   : in  std_logic_vector(8*56-1 downto 0);
    busy_o  : out std_logic;
    q_o     : out std_logic_vector(8*36-1 downto 0)
  );
end entity sgpu_div_recip_planes;

architecture rtl of sgpu_div_recip_planes is
  subtype value_t is unsigned(55 downto 0);
  type values_t is array (natural range <>) of value_t;
  type state_t is (S_IDLE, S_RECIP, S_SEND, S_DRAIN);
  signal state : state_t := S_IDLE;
  signal den : unsigned(36 downto 0);
  signal neg : std_logic_vector(7 downto 0);
  signal numerators : values_t(0 to 7);
  signal reciprocal : std_logic_vector(56 downto 0);
  signal recip_busy : std_logic;
  signal rd_idx, wr_idx : natural range 0 to 7 := 0;
  signal valid : std_logic_vector(0 to 4) := (others => '0');
  signal num : values_t(0 to 3);
  signal p : unsigned(112 downto 0);
  signal q2, q3, q4, check_prod, remainder : value_t;
begin
  -- R = floor(2^56 / d). Then floor(n*R/2^56) never exceeds floor(n/d)
  -- and is at most one below it: n < 2^56, so truncating R loses < 1.
  recip : entity work.sgpu_div_r4g
    generic map (G_N => 1, G_W => 58, G_QBITS => 57)
    port map (clk_i => clk_i, start_i => start_i, steps_i => steps_i, neg_i => "0",
              num_i => std_logic_vector(to_unsigned(1, 58) sll 56), d1_i => d1_i,
              busy_o => recip_busy, q_o => reciprocal);

  busy_o <= '0' when state = S_IDLE else '1';

  process(clk_i)
    variable q : value_t;
  begin
    if rising_edge(clk_i) then
      valid <= ('0' & valid(0 to 3));
      num(1 to 3) <= num(0 to 2);
      p <= num(0) * unsigned(reciprocal);
      q2 <= p(111 downto 56);
      -- q2*d cannot exceed the numerator, so only 56 product bits matter.
      check_prod <= resize(q2 * den, value_t'length);
      q3 <= q2;
      q4 <= q3;
      remainder <= num(3) - check_prod;

      case state is
        when S_IDLE | S_DRAIN =>
          null;
        when S_RECIP =>
          if recip_busy = '0' then
            state <= S_SEND;
          end if;
        when S_SEND =>
          num(0) <= numerators(rd_idx);
          valid(0) <= '1';
          if rd_idx = 7 then
            state <= S_DRAIN;
          else
            rd_idx <= rd_idx + 1;
          end if;
      end case;

      if valid(4) = '1' then
        q := q4;
        if remainder >= resize(den, value_t'length) then
          q := q + 1;
        end if;
        if neg(wr_idx) = '1' then
          q := not q;
        end if;
        q_o(36*wr_idx+35 downto 36*wr_idx) <= std_logic_vector(q(35 downto 0));
        if wr_idx = 7 then
          state <= S_IDLE;
        else
          wr_idx <= wr_idx + 1;
        end if;
      end if;

      if start_i = '1' then
        den <= den_i;
        neg <= neg_i;
        for i in 0 to 7 loop
          numerators(i) <= unsigned(num_i(56*i+55 downto 56*i));
        end loop;
        state <= S_RECIP;
        rd_idx <= 0;
        wr_idx <= 0;
        valid <= (others => '0');
      end if;
    end if;
  end process;
end architecture rtl;
