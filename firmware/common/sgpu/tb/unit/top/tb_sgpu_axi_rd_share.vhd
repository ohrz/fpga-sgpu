-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_axi_rd_share
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- Description:
--   Two masters with random bursts (1 to 16 beats, random pauses) and a slave
--   with random ready, latency and gaps that answers in the order of the
--   addresses. Checks:
--     - each master gets the beats of its own bursts, in order, with the
--       last beat at the right place (the data word has the address and the
--       beat number),
--     - an address that waits for ready does not change and stays valid,
--     - the number of open bursts is at most 2**G_OPEN_LOG2, and that of master b at most G_B_OPEN (if not 0),
--     - master a wins when both ask in a free clock,
--     - a new address of master b comes to the port if, and only if, master b is below its limit (G_B_DYN: 1 in the clock
--       after a_low = 1, else G_B_OPEN) and the port is free for it,
--     - the run ends (a time-out of 200 clocks for each burst).
--   G_B_DYN: a_low changes at random (G_LOW = 0), or is always 1 (1) or 0 (2).
--   G_B_BURSTS = 0: only master a (the port is then as without the block).
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

entity tb_sgpu_axi_rd_share is
  generic (
    G_SEED      : positive := 1;
    G_OPEN_LOG2 : positive := 2;
    G_B_OPEN    : natural  := 1;
    G_B_DYN     : boolean  := false;
    G_LOW       : natural  := 0;
    G_A_BURSTS  : natural  := 3000;
    G_B_BURSTS  : natural  := 3000;
    G_GAP       : natural  := 30;       -- percent of the clocks without ready or data
    G_OUT_DIR   : string   := "."       -- not used (the make flow gives it to each bench)
    );
end entity tb_sgpu_axi_rd_share;

architecture sim of tb_sgpu_axi_rd_share is
  constant C_T : time := 6.667 ns;
  signal clk : std_logic := '0';
  signal rst : std_logic := '1';
  signal fin : boolean := false;
  type m_t is record
    araddr  : std_logic_vector(31 downto 0);
    arlen   : std_logic_vector(7 downto 0);
    arvalid : std_logic;
  end record m_t;
  type ms_t is array (0 to 1) of m_t;
  signal mq : ms_t := (others => ((others => '0'), (others => '0'), '0'));
  signal arready, rvalid : std_logic_vector(0 to 1);
  signal done : std_logic_vector(0 to 1) := "00";
  signal m_araddr : std_logic_vector(31 downto 0);
  signal m_arlen : std_logic_vector(7 downto 0);
  signal m_arvalid, m_arready, m_rlast, m_rvalid : std_logic := '0';
  signal m_rdata : std_logic_vector(63 downto 0) := (others => '0');
  signal a_first : natural := 0;
  signal open_max : natural := 0;
  signal a_low : std_logic := '0';
begin
  clk <= not clk after C_T / 2 when not fin;
  rst <= '0' after 5 * C_T;

  dut : entity work.sgpu_axi_rd_share
    generic map (G_OPEN_LOG2 => G_OPEN_LOG2, G_B_OPEN => G_B_OPEN, G_B_DYN => G_B_DYN)
    port map (
      clk_i => clk, rst_i => rst,
      a_araddr_i => mq(0).araddr, a_arlen_i => mq(0).arlen, a_arvalid_i => mq(0).arvalid,
      a_arready_o => arready(0), a_rvalid_o => rvalid(0), a_low_i => a_low,
      b_araddr_i => mq(1).araddr, b_arlen_i => mq(1).arlen, b_arvalid_i => mq(1).arvalid,
      b_arready_o => arready(1), b_rvalid_o => rvalid(1),
      m_araddr_o => m_araddr, m_arlen_o => m_arlen, m_arvalid_o => m_arvalid, m_arready_i => m_arready,
      m_rlast_i => m_rlast, m_rvalid_i => m_rvalid);

  low : process
    variable s1 : positive := G_SEED + 77;
    variable s2 : positive := 9;
    variable r : real;
  begin
    a_low <= '1' when G_LOW = 1 else '0';
    if G_LOW /= 0 then wait; end if;
    while not fin loop
      uniform(s1, s2, r);
      for i in 0 to integer(r * r * 60.0) loop wait until rising_edge(clk) or fin; end loop;
      a_low <= not a_low;
    end loop;
    wait;
  end process low;

  watch : process
  begin
    wait until fin for (G_A_BURSTS + G_B_BURSTS + 1000) * 200 * C_T;
    assert fin report "the run does not end" severity failure;
    wait;
  end process watch;

  -- the limit of master b, with counters of the clocks as the port has them
  limit : process(clk, fin)
    type own_t is array (0 to 255) of boolean;
    variable own : own_t;
    variable w, r, b_n, lim, clks : natural := 0;
    variable held : boolean := false;
    variable low_d : std_logic := '0';
    variable over, waits : natural := 0;
  begin
    if rising_edge(clk) and rst = '0' then
      clks := clks + 1;
      lim := G_B_OPEN;
      if G_B_OPEN = 0 then lim := 1000; end if;
      if G_B_DYN and low_d = '1' then lim := 1; end if;
      if clks > 10 then
        if m_arvalid = '1' and m_araddr(30) = '1' and not held then
          assert b_n < lim report "limit: a new address of master b with " & integer'image(b_n) & " open bursts, the limit is "
            & integer'image(lim) severity failure;
        end if;
        assert m_arvalid = '1' or mq(0).arvalid = '1' or mq(1).arvalid = '0' or b_n >= lim or w - r >= 2**G_OPEN_LOG2
          report "limit: an address of master b waits below the limit" severity failure;
      end if;
      if b_n > lim then over := over + 1; end if;                    -- the limit fell with more bursts open
      if held and m_araddr(30) = '1' and b_n >= lim then waits := waits + 1; end if;   -- and with an address that waits
      if m_arvalid = '1' and m_arready = '1' then
        own(w mod 256) := m_araddr(30) = '1';
        w := w + 1;
        if m_araddr(30) = '1' then b_n := b_n + 1; end if;
      end if;
      if m_rvalid = '1' and m_rlast = '1' then
        if own(r mod 256) then b_n := b_n - 1; end if;
        r := r + 1;
      end if;
      held  := m_arvalid = '1' and m_arready = '0';
      low_d := a_low;
    end if;
    if fin'event and fin and G_B_DYN then
      report "limit: above the limit in " & integer'image(over) & " clocks, an address waited at the limit in "
        & integer'image(waits) & " clocks";
      assert G_LOW /= 0 or G_B_BURSTS = 0 or G_GAP = 0 or (over > 0 and waits > 0) report "limit: a case is missing" severity failure;
    end if;
  end process limit;

  -- the two masters
  masters_g : for k in 0 to 1 generate
    master : process
      constant C_N : natural := G_A_BURSTS * (1 - k) + G_B_BURSTS * k;
      type q_t is array (0 to 255) of natural;
      variable qa, ql : q_t;
      variable q_w, q_r, sent, got, beat : natural := 0;
      variable s1, s2 : positive := 7;
      variable r : real;
      variable wait_n : natural := 0;
    begin
      s1 := G_SEED + 11 + 1000 * k;
      wait until rising_edge(clk) and rst = '0';
      while got < C_N loop
        wait until rising_edge(clk);
        -- data
        if rvalid(k) = '1' then
          assert q_r < q_w report "master " & integer'image(k) & ": data without a burst" severity failure;
          assert m_rdata(31 downto 0) = std_logic_vector(to_unsigned(qa(q_r mod 256), 32))
                 and to_integer(unsigned(m_rdata(39 downto 32))) = beat
            report "master " & integer'image(k) & ": data of another burst or beat" severity failure;
          assert (m_rlast = '1') = (beat = ql(q_r mod 256))
            report "master " & integer'image(k) & ": last at the wrong beat" severity failure;
          if m_rlast = '1' then
            beat := 0; q_r := q_r + 1; got := got + 1;
          else
            beat := beat + 1;
          end if;
        end if;
        -- address
        if mq(k).arvalid = '1' and arready(k) = '1' then
          mq(k).arvalid <= '0';
          uniform(s1, s2, r);
          wait_n := integer(r * r * 12.0);
        end if;
        if (mq(k).arvalid = '0' or arready(k) = '1') and sent < C_N and q_w - q_r < 200 then
          if wait_n > 0 then
            wait_n := wait_n - 1;
          else
            uniform(s1, s2, r);
            qa(q_w mod 256) := k * 2**30 + sent * 16 + 1;
            ql(q_w mod 256) := integer(r * 15.99);
            mq(k).araddr  <= std_logic_vector(to_unsigned(qa(q_w mod 256), 32));
            mq(k).arlen   <= std_logic_vector(to_unsigned(ql(q_w mod 256), 8));
            mq(k).arvalid <= '1';
            q_w := q_w + 1; sent := sent + 1;
          end if;
        end if;
      end loop;
      assert q_r = q_w and mq(k).arvalid = '0' report "master " & integer'image(k) & ": bursts left" severity failure;
      done(k) <= '1';
      wait;
    end process master;
  end generate masters_g;

  -- the slave: answers in the order of the addresses
  slave : process
    type q_t is array (0 to 255) of natural;
    variable qa, ql : q_t;
    type tq_t is array (0 to 255) of time;
    variable qt : tq_t;
    variable q_w, q_r, beat : natural := 0;
    variable s1, s2 : positive := 5;
    variable r : real;
    variable gap : real := real(G_GAP) / 100.0;
    variable hold_v : boolean := false;
    variable hold_a : std_logic_vector(31 downto 0);
    variable hold_l : std_logic_vector(7 downto 0);
    variable both, a_won : natural := 0;
    variable omax, b_open, bmax : natural := 0;
  begin
    s1 := G_SEED + 3;
    loop
      wait until rising_edge(clk);
      exit when done = "11";
      -- AXI: an address that waits does not change
      assert not hold_v or (m_arvalid = '1' and m_araddr = hold_a and m_arlen = hold_l)
        report "port: an address that waits changed" severity failure;
      if m_arvalid = '1' and m_arready = '1' then
        if not hold_v and mq(0).arvalid = '1' and mq(1).arvalid = '1' then
          both := both + 1;
          if m_araddr(30) = '0' then a_won := a_won + 1; end if;
        end if;
        uniform(s1, s2, r);
        qa(q_w mod 256) := to_integer(unsigned(m_araddr));
        ql(q_w mod 256) := to_integer(unsigned(m_arlen));
        qt(q_w mod 256) := now + integer(r * 20.0 - 0.45) * C_T;   -- 0: the first beat in the clock after the address
        q_w := q_w + 1;
        assert q_w - q_r <= 2**G_OPEN_LOG2 report "port: more open bursts than the limit" severity failure;
        if q_w - q_r > omax then omax := q_w - q_r; end if;
        if m_araddr(30) = '1' then
          b_open := b_open + 1;
          assert G_B_OPEN = 0 or b_open <= G_B_OPEN report "port: more open bursts of master b than its limit" severity failure;
          if b_open > bmax then bmax := b_open; end if;
        end if;
      end if;
      hold_v := m_arvalid = '1' and m_arready = '0';
      hold_a := m_araddr;
      hold_l := m_arlen;
      uniform(s1, s2, r);
      m_arready <= '1' when r >= gap else '0';
      m_rvalid <= '0';
      m_rlast  <= '0';
      if q_r < q_w and now >= qt(q_r mod 256) then
        uniform(s1, s2, r);
        if r >= gap * 0.5 then
          m_rdata  <= x"000000" & std_logic_vector(to_unsigned(beat, 8)) & std_logic_vector(to_unsigned(qa(q_r mod 256), 32));
          m_rvalid <= '1';
          if beat = ql(q_r mod 256) then
            if qa(q_r mod 256) / 2**30 mod 2 = 1 then b_open := b_open - 1; end if;
            m_rlast <= '1'; beat := 0; q_r := q_r + 1;
          else
            beat := beat + 1;
          end if;
        end if;
      end if;
    end loop;
    assert q_r = q_w report "port: bursts without data at the end" severity failure;
    assert both = a_won report "master a did not win " & integer'image(both - a_won) & " of " & integer'image(both) severity failure;
    report "tb_sgpu_axi_rd_share: PASS seed " & integer'image(G_SEED) & ", bursts " & integer'image(q_w)
           & ", both asked " & integer'image(both) & ", most open bursts " & integer'image(omax) & ", of master b " & integer'image(bmax);
    assert G_B_BURSTS = 0 or bmax = G_B_OPEN or (G_B_DYN and G_LOW = 1 and bmax = 1) or (G_B_OPEN = 0 and bmax > 1) report "master b did not reach its limit" severity failure;
    fin <= true;
    wait;
  end process slave;
end architecture sim;
