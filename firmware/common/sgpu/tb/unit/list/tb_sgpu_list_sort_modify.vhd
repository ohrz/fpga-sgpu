-- Test of sgpu_list_sort with a source list that changes while the sort is busy (review 2026-12-12, L2).
-- sgpu_list_sort and sgpu_list_fetch are connected as in sgpu_core (no G_HW_XFORM). 200 RECT entries.
-- G_VARIANT = 1: after the histogram pass the last entry becomes a TRAP (2 units). The sort must
-- end with a commit (the list content is then incorrect, as the input was), it must not stay busy.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_list_pkg.all;

entity tb_sgpu_list_sort_modify is
  generic (G_SEED    : integer := 7;      -- not used (the make flow gives it to each bench)
           G_OUT_DIR : string  := ".";    -- not used
           G_VARIANT : natural := 0);   -- 0: the source does not change, 1: the last entry changes after the histogram
end entity tb_sgpu_list_sort_modify;

architecture sim of tb_sgpu_list_sort_modify is
  constant C_T : time := 6.667 ns;
  type mem_t is array (0 to 8191) of std_logic_vector(63 downto 0);
  shared variable mem : mem_t := (others => (others => '0'));

  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal done : boolean := false;

  signal start, hold, frame : std_logic := '0';
  signal src, dst, tmp, active : unsigned(31 downto 0) := (others => '0');
  signal len : unsigned(23 downto 0) := (others => '0');
  signal busy, pend, commit, refused, f_pending, swap : std_logic;
  signal commit_addr : unsigned(31 downto 0);

  signal araddr, awaddr : std_logic_vector(31 downto 0);
  signal arlen, awlen : std_logic_vector(7 downto 0);
  signal arvalid, awvalid, wvalid, wlast : std_logic;
  signal rdata, wdata : std_logic_vector(63 downto 0) := (others => '0');
  signal rlast, rvalid, bvalid : std_logic := '0';

  signal n_valid : std_logic;
  signal n_entry : std_logic_vector(255 downto 0);
  signal f_arvalid : std_logic;
  signal f_araddr : std_logic_vector(31 downto 0);
  signal wr_while_pending : natural := 0;   -- write beats of the sort into the list of a pending commit
  signal start_while_pending : natural := 0;
begin
  clk <= not clk after C_T / 2 when not done;

  dut : entity work.sgpu_list_sort
    generic map (G_ADDR_W => 32, G_LINES => 24, G_BURST => 16, G_MAX_OUT => 4, G_FIFO => 64,
                 G_INDEX => false, G_BOUND_OUTPUT => true)
    port map (
      clk_i => clk, rst_i => rst,
      start_i => start, src_i => src, dst_i => dst, tmp_i => tmp, len_i => len,
      hold_i => f_pending, active_i => active, busy_o => busy, pend_o => pend,
      commit_o => commit, commit_addr_o => commit_addr,
      units_o => open, drop_o => open, err_o => open, pass3_o => open, refused_o => refused, clks_o => open,
      idx_in_o => open, idx_miss_o => open, idx_err_o => open, idx_wait_o => open,
      m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => open, m_arburst_o => open,
      m_arcache_o => open, m_arprot_o => open, m_arvalid_o => arvalid, m_arready_i => '1',
      m_rdata_i => rdata, m_rresp_i => "00", m_rlast_i => rlast, m_rvalid_i => rvalid, m_rready_o => open,
      m_awaddr_o => awaddr, m_awlen_o => awlen, m_awsize_o => open, m_awburst_o => open,
      m_awcache_o => open, m_awprot_o => open, m_awvalid_o => awvalid, m_awready_i => '1',
      m_wdata_o => wdata, m_wstrb_o => open, m_wlast_o => wlast, m_wvalid_o => wvalid, m_wready_i => '1',
      m_bresp_i => "00", m_bvalid_i => bvalid, m_bready_o => open);

  f_pending <= '0';
  swap <= '0';
  active <= x"00000000";

  -- AXI slave of the sort: always ready, one read burst after the other, latency 2
  slave : process
    type q_t is array (0 to 63) of natural;
    variable qa, ql : q_t;
    variable qw, qr, rk : natural := 0;
    variable wa, wk : natural := 0;
    type aq_t is array (0 to 63) of natural;
    variable awq : aq_t;
    variable aww, awr : natural := 0;
    variable bp : natural := 0;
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
      if wvalid = '1' then
        assert awr < aww report "W before AW in this simple model" severity failure;
        mem(awq(awr mod 64) + wk) := wdata;
        if f_pending = '1' and to_unsigned(awq(awr mod 64) * 8, 32) (31 downto 12) = commit_addr(31 downto 12) then
          wr_while_pending <= wr_while_pending + 1;
        end if;
        if wlast = '1' then
          wk := 0;
          awr := awr + 1;
          bp := bp + 1;
        else
          wk := wk + 1;
        end if;
      end if;
    end loop;
  end process slave;

  mon : process(clk)
    variable busy_d : std_logic := '0';
  begin
    if rising_edge(clk) then
      if busy = '1' and busy_d = '0' and f_pending = '1' then
        start_while_pending <= start_while_pending + 1;
        report "sort starts (busy_o 0 -> 1) while the fetcher has a commit pending (pending_o = 1)";
      end if;
      if commit = '1' then
        report "commit_o, commit_addr_o = " & to_hstring(commit_addr);
      end if;
      if busy = '0' and busy_d = '1' then
        report "sort ends, refused_o = " & std_logic'image(refused);
      end if;
      if swap = '1' then
        report "swap: active list = " & to_hstring(active);
      end if;
      busy_d := busy;
    end if;
  end process mon;

  stim : process
    procedure clocks(n : natural) is
    begin
      for i in 1 to n loop
        wait until rising_edge(clk);
      end loop;
    end procedure clocks;
    procedure pulse(signal s : out std_logic) is
    begin
      s <= '1';
      wait until rising_edge(clk);
      s <= '0';
    end procedure pulse;
    variable w0, w1 : std_logic_vector(31 downto 0);
  begin
    -- source at 0x4000: 200 RECT entries, y0 = i mod 24, order in sequence, then END
    for i in 0 to 199 loop
      w0 := C_OP_RECT & x"00" & "000" & std_logic_vector(to_unsigned(i mod 24, 13));
      w1 := std_logic_vector(to_unsigned(i, 16)) & "000" & std_logic_vector(to_unsigned((i mod 24) + 1, 13));
      mem(16#4000# / 8 + 2 * i)     := w1 & w0;
      mem(16#4000# / 8 + 2 * i + 1) := x"FF00FF00" & x"00100008";
    end loop;
    mem(16#4000# / 8 + 400) := (others => '0');
    mem(16#4000# / 8 + 401) := (others => '0');
    clocks(5);
    rst <= '0';
    clocks(5);
    src <= x"00004000";
    tmp <= x"0000C000";
    len <= to_unsigned(300, 24);

    dst <= x"00008000";
    wait until rising_edge(clk);
    pulse(start);
    if G_VARIANT = 1 then
      -- the program changes the source during the prefix sums (clock 256 + about 450 of the histogram + 100):
      -- the last entry (RECT, 1 unit) becomes a TRAP (2 units)
      clocks(850);
      mem(16#4000# / 8 + 2 * 199)(31 downto 24) := C_OP_TRAP;
      report "the source changes while the sort is busy";
    end if;
    wait until rising_edge(clk) and commit = '1' for 200 us;
    if commit = '1' then
      report "PASS: commit";
    else
      report "HANG: no commit 30000 clocks after the start, busy_o = " & std_logic'image(busy) severity error;
    end if;
    done <= true;
    wait;
  end process stim;
end architecture sim;
