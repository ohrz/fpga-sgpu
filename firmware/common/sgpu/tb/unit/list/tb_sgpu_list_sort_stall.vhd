-- Test of sgpu_list_sort with G_INDEX (generics of sgpu_core: G_VC_LINES 512, G_LQ 16, G_FILLS 8) .
-- A list of ITRI entries whose indices are all in different cache lines (each lookup is a miss), and a write
-- channel that stalls (wready = 0) for G_WSTALL_LEN clocks in the expanding pass. All is legal AXI.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_list_pkg.all;

entity tb_sgpu_list_sort_stall is
  generic (
    G_SEED       : integer := 7;       -- not used (the make flow gives it to each bench)
    G_OUT_DIR    : string  := ".";     -- not used
    G_WSTALL_LEN : natural := 600;     -- clocks with wready = 0, from the first W beat of the scatter pass
    G_WDIV       : positive := 1;      -- else wready = 1 in one clock of G_WDIV
    G_NTRI       : positive := 300;
    G_STEP       : positive := 4);     -- index step (4: each index in a new line)
end entity tb_sgpu_list_sort_stall;

architecture sim of tb_sgpu_list_sort_stall is
  constant C_T : time := 6.667 ns;
  type mem_t is array (0 to 262143) of std_logic_vector(63 downto 0);   -- 2 MiB
  shared variable mem : mem_t := (others => (others => '0'));
  constant C_SRC : natural := 16#004000#;
  constant C_DST : natural := 16#010000#;
  constant C_TMP : natural := 16#020000#;
  constant C_VB  : natural := 16#100000#;

  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal done : boolean := false;
  signal start : std_logic := '0';
  signal busy, commit, refused : std_logic;
  signal s_units : unsigned(23 downto 0);
  signal vb_base  : std_logic_vector(8*32-1 downto 0) := (others => '0');
  signal vb_limit : std_logic_vector(8*16-1 downto 0) := (others => '0');
  signal ix_in, ix_miss, ix_err, ix_wait : unsigned(31 downto 0);
  signal araddr, awaddr : std_logic_vector(31 downto 0);
  signal arlen, awlen : std_logic_vector(7 downto 0);
  signal arvalid, awvalid, wvalid, wlast : std_logic;
  signal wready : std_logic := '1';
  signal rdata, wdata : std_logic_vector(63 downto 0) := (others => '0');
  signal rlast, rvalid, bvalid : std_logic := '0';
  signal wbeats : natural := 0;
  signal max_credit, max_lq : natural := 0;
begin
  clk <= not clk after C_T / 2 when not done;

  dut : entity work.sgpu_list_sort
    generic map (G_ADDR_W => 32, G_LINES => 24, G_BURST => 16, G_MAX_OUT => 4, G_MAX_WR => 16, G_FIFO => 64,
                 G_INDEX => true, G_BOUND_OUTPUT => true, G_VC_LINES => 512, G_LQ => 16, G_FILLS => 8)
    port map (
      clk_i => clk, rst_i => rst,
      start_i => start, src_i => to_unsigned(C_SRC, 32), dst_i => to_unsigned(C_DST, 32),
      tmp_i => to_unsigned(C_TMP, 32), len_i => to_unsigned(4000, 24),
      hold_i => '0', active_i => x"00000000", busy_o => busy, pend_o => open,
      commit_o => commit, commit_addr_o => open,
      units_o => s_units, drop_o => open, err_o => open, pass3_o => open, refused_o => refused, clks_o => open,
      vb_base_i => vb_base, vb_limit_i => vb_limit,
      idx_in_o => ix_in, idx_miss_o => ix_miss, idx_err_o => ix_err, idx_wait_o => ix_wait,
      m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => open, m_arburst_o => open,
      m_arcache_o => open, m_arprot_o => open, m_arvalid_o => arvalid, m_arready_i => '1',
      m_rdata_i => rdata, m_rresp_i => "00", m_rlast_i => rlast, m_rvalid_i => rvalid, m_rready_o => open,
      m_awaddr_o => awaddr, m_awlen_o => awlen, m_awsize_o => open, m_awburst_o => open,
      m_awcache_o => open, m_awprot_o => open, m_awvalid_o => awvalid, m_awready_i => '1',
      m_wdata_o => wdata, m_wstrb_o => open, m_wlast_o => wlast, m_wvalid_o => wvalid, m_wready_i => wready,
      m_bresp_i => "00", m_bvalid_i => bvalid, m_bready_o => open);

  slave : process
    type q_t is array (0 to 63) of natural;
    variable qa, ql, awq : q_t;
    variable qw, qr, rk, wk, aww, awr, bp : natural := 0;
    variable stall : natural := 0;
    variable seen  : boolean := false;
    variable div   : natural := 0;
  begin
    loop
      wait until rising_edge(clk);
      if arvalid = '1' then
        qa(qw mod 64) := to_integer(unsigned(araddr)) / 8;
        ql(qw mod 64) := to_integer(unsigned(arlen)) + 1;
        qw := qw + 1;
      end if;
      rvalid <= '0';
      rlast  <= '0';
      if qr < qw then
        rdata  <= mem(qa(qr mod 64) + rk);
        rvalid <= '1';
        if rk = ql(qr mod 64) - 1 then
          rlast <= '1';
          rk := 0;
          qr := qr + 1;
        else
          rk := rk + 1;
        end if;
      end if;
      if awvalid = '1' then
        awq(aww mod 64) := to_integer(unsigned(awaddr)) / 8;
        aww := aww + 1;
      end if;
      bvalid <= '0';
      if bp > 0 then
        bvalid <= '1';
        bp := bp - 1;
      end if;
      if wvalid = '1' and wready = '1' then
        assert awr < aww report "W before AW in this simple model" severity failure;
        mem(awq(awr mod 64) + wk) := wdata;
        wbeats <= wbeats + 1;
        if wlast = '1' then
          wk := 0;
          awr := awr + 1;
          bp := bp + 1;
        else
          wk := wk + 1;
        end if;
        if not seen and wbeats >= 40 then
          seen  := true;
          stall := G_WSTALL_LEN;
        end if;
      end if;
      div := (div + 1) mod G_WDIV;
      if stall > 0 then
        stall := stall - 1;
        wready <= '0';
      elsif div = 0 then
        wready <= '1';
      else
        wready <= '0';
      end if;
    end loop;
  end process slave;

  mon : process(clk)
    alias credit is << signal .tb_sgpu_list_sort_stall.dut.ix_g.expand.credit : natural range 0 to 16 >>;
    alias lq_cnt is << signal .tb_sgpu_list_sort_stall.dut.ix_g.expand.lq_cnt : natural range 0 to 16 >>;
  begin
    if rising_edge(clk) then
      if credit > max_credit then
        max_credit <= credit;
      end if;
      if lq_cnt > max_lq then
        max_lq <= lq_cnt;
      end if;
    end if;
  end process mon;

  stim : process
    variable w0, w1, w2, w3 : std_logic_vector(31 downto 0);
    variable ix : natural := 0;
    variable pos, bad, k, i0 : natural := 0;
    type exp_t is array (0 to 5) of std_logic_vector(63 downto 0);
    variable exp : exp_t;
  begin
    -- bank 0: 16-byte records at C_VB, 60000 records; record i: x = i, y = i + 1, z = i + 2, c = i + 3
    for i in 0 to 59999 loop
      mem(C_VB / 8 + 2 * i)     := std_logic_vector(to_unsigned(i + 1, 32)) & std_logic_vector(to_unsigned(i, 32));
      mem(C_VB / 8 + 2 * i + 1) := std_logic_vector(to_unsigned(i + 3, 32)) & std_logic_vector(to_unsigned(i + 2, 32));
    end loop;
    vb_base(31 downto 0)  <= std_logic_vector(to_unsigned(C_VB, 32));
    vb_limit(15 downto 0) <= std_logic_vector(to_unsigned(60000, 16));
    for k in 0 to G_NTRI - 1 loop
      w0 := C_OP_ITRI & x"00" & "000" & std_logic_vector(to_unsigned(k mod 24, 13));
      w1 := std_logic_vector(to_unsigned(k, 16)) & std_logic_vector(to_unsigned(ix, 16));
      w2 := x"FF112233";
      w3 := std_logic_vector(to_unsigned(ix + 2 * G_STEP, 16)) & std_logic_vector(to_unsigned(ix + G_STEP, 16));
      ix := ix + 3 * G_STEP;
      mem(C_SRC / 8 + 2 * k)     := w1 & w0;
      mem(C_SRC / 8 + 2 * k + 1) := w3 & w2;
    end loop;
    mem(C_SRC / 8 + 2 * G_NTRI)     := (others => '0');
    mem(C_SRC / 8 + 2 * G_NTRI + 1) := (others => '0');
    for i in 1 to 5 loop wait until rising_edge(clk); end loop;
    rst <= '0';
    for i in 1 to 5 loop wait until rising_edge(clk); end loop;
    start <= '1';
    wait until rising_edge(clk);
    start <= '0';
    wait until rising_edge(clk) and commit = '1' for 400 us;
    if commit = '1' then
      report "PASS: commit, units " & integer'image(to_integer(s_units)) & ", IDX_IN " & integer'image(to_integer(ix_in))
             & ", IDX_MISS " & integer'image(to_integer(ix_miss)) & ", IDX_ERR " & integer'image(to_integer(ix_err))
             & ", W beats " & integer'image(wbeats) & ", max credit " & integer'image(max_credit)
             & ", max tokens " & integer'image(max_lq);
      -- check the expanded list: stable by y0 = k mod 24; entry k: TRI with the records 3 k G_STEP + (0, 1, 2) G_STEP
      pos := 0;
      bad := 0;
      for y in 0 to 23 loop
        k := y;
        while k < G_NTRI loop
          i0 := 3 * k * G_STEP;
          exp(0) := std_logic_vector(to_unsigned(k, 16)) & x"0000" & C_OP_TRI & x"00" & "000" & std_logic_vector(to_unsigned(y, 13));
          exp(1) := x"00000000" & x"FF112233";
          exp(2) := std_logic_vector(to_unsigned(i0, 32)) & x"FF000000";
          exp(3) := std_logic_vector(to_unsigned(i0 + G_STEP, 32)) & std_logic_vector(to_unsigned(i0 + 1, 32));
          exp(4) := std_logic_vector(to_unsigned(i0 + G_STEP + 1, 32)) & x"FF000000";
          exp(5) := std_logic_vector(to_unsigned(i0 + 2 * G_STEP + 1, 32)) & std_logic_vector(to_unsigned(i0 + 2 * G_STEP, 32));
          for j in 0 to 5 loop
            if mem(C_DST / 8 + 6 * pos + j) /= exp(j) then
              bad := bad + 1;
              if bad < 4 then
                report "entry " & integer'image(pos) & " (k " & integer'image(k) & ") beat " & integer'image(j) & ": "
                       & to_hstring(mem(C_DST / 8 + 6 * pos + j)) & ", expected " & to_hstring(exp(j)) severity error;
              end if;
            end if;
          end loop;
          pos := pos + 1;
          k := k + 24;
        end loop;
      end loop;
      if mem(C_DST / 8 + 6 * pos) /= x"0000000000000000" then
        bad := bad + 1;
      end if;
      report "data check: " & integer'image(pos) & " entries, " & integer'image(bad) & " wrong beats";
    else
      report "HANG: no commit after 60000 clocks: busy_o = " & std_logic'image(busy) & ", W beats "
             & integer'image(wbeats) & " of " & integer'image(6 * G_NTRI + 2) & ", IDX_MISS "
             & integer'image(to_integer(ix_miss)) & ", max credit " & integer'image(max_credit)
             & ", max tokens " & integer'image(max_lq) severity error;
    end if;
    done <= true;
    wait;
  end process stim;
end architecture sim;
