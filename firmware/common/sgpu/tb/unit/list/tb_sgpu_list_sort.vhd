-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_list_sort
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_list_sort.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_list_sort with an AXI4 slave model (read and write, 64 bits) on a
--   memory of four regions. The cases come from G_VEC (sw/tools/
--   sgpu_sort_gen.c -v): an unsorted list (all entry sizes 1 to 7 units,
--   END, cuts by len, y0 out of range, equal keys, orders that do or do not
--   decrease) and the result of sgpu_list_sort_ref with its counts.
--   For each case: the source at a random 16-byte address in region 0, the
--   destination in region 1, tmp in region 2 or tmp = source; random hold_i
--   before the start; sometimes a second start during the sort (pending: the
--   same sort again, if the source stays). Checks: commit_o once for each
--   sort with commit_addr_o = dst, units_o, drop_o, pass3_o, err_o, the
--   line table, the sorted list with END in the memory, no write outside the destination and
--   tmp (the write model checks each beat), no read outside the source and
--   its read-ahead of at most 512 bytes.
--   Slave model: random arready, awready and wready (G_FAST: always 1), read
--   latency 3 to 33 clocks, gaps in rvalid, B delay. It checks the bursts:
--   INCR, 8 bytes, at most 16 beats, no 4 KiB boundary, at most 4 open read
--   bursts, rready = 1, bready = 1, wstrb all 1, wlast at the last beat of
--   the AW, no W beat before its AW. Case 0 also tests refused_o (dst =
--   active list); one case gets a SLVERR read response (err_o = 1).
--   The test bench prints the clocks for each unit (sort clocks / sorted
--   units) of all cases.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use work.sgpu_list_pkg.all;
use std.textio.all;

entity tb_sgpu_list_sort is
  generic (
    G_SEED    : integer  := 7;
    G_OUT_DIR : string   := ".";
    G_VEC     : string   := "sortvec.hex";
    G_LINES   : positive := 24;
    G_FAST    : boolean  := false;
    G_EARLY_W : boolean  := false;  -- buffer W while stalling the first AW of each job
    -- G_HW_INDEX: vectors of sgpu_sort_gen -v -x (with -k G_VC_LINES and caps without the POLY bits)
    G_INDEX   : boolean  := false;
    G_BOUND_OUTPUT : boolean := false;
    G_PACK_TRI : boolean := false;  -- an ITRI becomes a PTRI (vectors with caps bit 31, -C 0x80000007)
    G_VC_LINES : positive := 512;
    G_LQ      : positive := 16;
    G_FILLS   : positive := 8;
    G_REGION  : natural  := 0;      -- words of each memory region (0: 40960, with G_INDEX 163840)
    G_PACK_FLAT : boolean := false
    );
end entity tb_sgpu_list_sort;

architecture sim of tb_sgpu_list_sort is

  constant C_T      : time    := 6.667 ns;
  constant C_MEM    : natural := 16#20000000#;    -- byte address of word 0
  function region_words return natural is
  begin
    if G_REGION > 0 then
      return G_REGION;
    end if;
    if G_INDEX then
      return 163840;
    end if;
    return 40960;
  end function region_words;
  constant C_REGION : natural := region_words;    -- words of a region
  constant C_VB     : natural := 4 * C_REGION;    -- G_INDEX: word of the vertex buffer area (1 MiB)
  constant C_VBW    : natural := 2**18 * boolean'pos(G_INDEX);
  constant C_WORDS  : natural := 4 * C_REGION + C_VBW;

  -- memory: 32-bit words as integers (xor 0x80000000)
  type mem_pt is protected
    procedure set(a : natural; v : std_logic_vector(31 downto 0));
    impure function get(a : natural) return std_logic_vector;
  end protected mem_pt;

  type mem_pt is protected body
    variable m : integer_vector(0 to C_WORDS-1) := (others => 0);
    procedure set(a : natural; v : std_logic_vector(31 downto 0)) is
      variable t : std_logic_vector(31 downto 0) := v;
    begin
      t(31) := not t(31);
      m(a) := to_integer(signed(t));
    end procedure set;
    impure function get(a : natural) return std_logic_vector is
      variable t : std_logic_vector(31 downto 0);
    begin
      t := std_logic_vector(to_signed(m(a), 32));
      t(31) := not t(31);
      return t;
    end function get;
  end protected body mem_pt;

  shared variable mem : mem_pt;

  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal done : boolean := false;

  signal start, hold : std_logic := '0';
  signal src, dst, tmp, active : unsigned(31 downto 0) := (others => '0');
  signal len   : unsigned(23 downto 0) := (others => '0');
  signal busy, pend, commit, pass3, refused : std_logic;
  signal commit_addr : unsigned(31 downto 0);
  signal s_units, drop : unsigned(23 downto 0);
  signal err   : unsigned(7 downto 0);
  signal clks  : unsigned(31 downto 0);
  signal vb_base  : std_logic_vector(8*32-1 downto 0) := (others => '0');
  signal vb_limit : std_logic_vector(8*16-1 downto 0) := (others => '0');
  signal ix_in, ix_miss, ix_err, ix_wait : unsigned(31 downto 0);

  signal araddr, awaddr : std_logic_vector(31 downto 0);
  signal arlen, awlen   : std_logic_vector(7 downto 0);
  signal arsize, awsize : std_logic_vector(2 downto 0);
  signal arburst, awburst : std_logic_vector(1 downto 0);
  signal arvalid, awvalid, rready, wvalid, wlast, bready : std_logic;
  signal arready, awready, wready : std_logic := '0';
  signal rdata  : std_logic_vector(63 downto 0) := (others => '0');
  signal rresp, bresp : std_logic_vector(1 downto 0) := "00";
  signal rlast, rvalid, bvalid : std_logic := '0';
  signal wdata  : std_logic_vector(63 downto 0);
  signal wstrb  : std_logic_vector(7 downto 0);

  -- allowed areas (byte addresses, end not included), from the stimulus
  signal rd_lo, rd_hi : natural := 0;
  signal w1_lo, w1_hi, w2_lo, w2_hi : natural := 0;
  signal slverr_req : boolean := false;
  signal commits    : natural := 0;
  signal ar_n, aw_n : natural := 0;
  signal fills      : natural := 0;

  -- line table: the start unit of each line of the sorted list
  signal lt_we, lt_ok : std_logic;
  signal lt_line   : unsigned(C_COORD_BITS-1 downto 0);
  signal lt_start  : unsigned(19 downto 0);
  type lt_t is array (0 to G_LINES-1) of integer;
  signal lt        : lt_t := (others => -1);

begin

  clk <= not clk after C_T / 2 when not done;

  dut : entity work.sgpu_list_sort
    generic map (G_ADDR_W => 32, G_LINES => G_LINES, G_BURST => 16, G_MAX_OUT => 4, G_FIFO => 64,
                 G_INDEX => G_INDEX, G_VC_LINES => G_VC_LINES,
                 G_BOUND_OUTPUT => G_BOUND_OUTPUT,
                 G_LQ => G_LQ, G_FILLS => G_FILLS, G_PACK_TRI => G_PACK_TRI, G_PACK_FLAT => G_PACK_FLAT)
    port map (
      clk_i => clk, rst_i => rst,
      start_i => start, src_i => src, dst_i => dst, tmp_i => tmp, len_i => len,
      hold_i => hold, active_i => active, busy_o => busy, pend_o => pend,
      commit_o => commit, commit_addr_o => commit_addr,
      lt_we_o => lt_we, lt_line_o => lt_line, lt_start_o => lt_start, lt_ok_o => lt_ok,
      units_o => s_units, drop_o => drop, err_o => err, pass3_o => pass3, refused_o => refused, clks_o => clks,
      vb_base_i => vb_base, vb_limit_i => vb_limit, idx_in_o => ix_in, idx_miss_o => ix_miss,
      idx_err_o => ix_err, idx_wait_o => ix_wait,
      m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => arsize, m_arburst_o => arburst,
      m_arcache_o => open, m_arprot_o => open, m_arvalid_o => arvalid, m_arready_i => arready,
      m_rdata_i => rdata, m_rresp_i => rresp, m_rlast_i => rlast, m_rvalid_i => rvalid, m_rready_o => rready,
      m_awaddr_o => awaddr, m_awlen_o => awlen, m_awsize_o => awsize, m_awburst_o => awburst,
      m_awcache_o => open, m_awprot_o => open, m_awvalid_o => awvalid, m_awready_i => awready,
      m_wdata_o => wdata, m_wstrb_o => wstrb, m_wlast_o => wlast, m_wvalid_o => wvalid, m_wready_i => wready,
      m_bresp_i => bresp, m_bvalid_i => bvalid, m_bready_o => bready);

  cnt_p : process(clk)
  begin
    if rising_edge(clk) then
      if commit = '1' then
        commits <= commits + 1;
      end if;
    end if;
  end process cnt_p;

  -----------------------------------------------------------------------------
  -- AXI4 slave model
  -----------------------------------------------------------------------------
  slave : process
    type burst_t is record
      addr, len : natural;
      t         : time;
      err       : boolean;
    end record burst_t;
    type bq_t is array (0 to 63) of burst_t;
    variable arq, awq, bq : bq_t;
    type wq_t is array (0 to 1023) of std_logic_vector(64 downto 0);
    variable wq : wq_t;
    variable w_w, w_r : natural := 0;
    variable aw_stall : natural range 0 to 1024 := 0;
    variable ar_w, ar_r, aw_w, aw_r, b_w, b_r : natural := 0;
    variable rk, wk : natural := 0;            -- beat in the read burst, in the write burst
    variable s1, s2 : positive := 3;
    variable r      : real;
    variable a, l   : natural;
    variable v      : std_logic_vector(63 downto 0);
    variable open_r : natural := 0;
    variable err_once : boolean := false;
  begin
    s1 := G_SEED + 11;
    loop
      wait until rising_edge(clk);
      assert rready = '1' report "rready is 0" severity failure;
      assert bready = '1' report "bready is 0" severity failure;
      -- AR
      if arvalid = '1' and arready = '1' then
        a := to_integer(unsigned(araddr));
        l := to_integer(unsigned(arlen)) + 1;
        assert arburst = "01" and arsize = "011" report "AR is not INCR of 8 bytes" severity failure;
        assert l <= 16 report "AR longer than 16 beats" severity failure;
        assert a / 4096 = (a + 8 * l - 1) / 4096 report "AR crosses 4 KiB" severity failure;
        if G_INDEX and a >= C_MEM + 4 * C_VB then
          -- a line fill: 4 or 8 beats, aligned, in the vertex buffer area
          assert (l = 8 and a mod 64 = 0) or (l = 4 and a mod 32 = 0)
            report "line fill: " & to_hstring(to_unsigned(a, 32)) & " len " & integer'image(l) severity failure;
          assert a + 8 * l <= C_MEM + 4 * (C_VB + C_VBW) report "line fill outside the area" severity failure;
          fills <= fills + 1;
        else
          assert a >= rd_lo and a + 8 * l <= rd_hi + 512
            report "read outside the source: " & to_hstring(to_unsigned(a, 32)) severity failure;
        end if;
        assert a mod 8 = 0 report "AR address not aligned" severity failure;
        uniform(s1, s2, r);
        arq(ar_w mod 64) := (a, l, now + (3 + integer(r * 30.0)) * C_T, slverr_req and not err_once);
        if slverr_req and not err_once then
          err_once := true;
        end if;
        ar_w   := ar_w + 1;
        open_r := open_r + 1;
        assert open_r <= 4 + G_FILLS * boolean'pos(G_INDEX) report "too many open read bursts" severity failure;
        ar_n <= ar_n + 1;
      end if;
      if not slverr_req then
        err_once := false;
      end if;
      uniform(s1, s2, r);
      arready <= '1' when G_FAST or r < 0.6 else '0';
      -- R (rready = 1: the beat of the last clock is taken)
      rvalid <= '0';
      rlast  <= '0';
      rresp  <= "00";
      if ar_r < ar_w and now >= arq(ar_r mod 64).t then
        uniform(s1, s2, r);
        if G_FAST or r < 0.85 then
          a := arq(ar_r mod 64).addr - C_MEM;
          v := mem.get(a / 4 + 2 * rk + 1) & mem.get(a / 4 + 2 * rk);
          rdata  <= v;
          rvalid <= '1';
          if arq(ar_r mod 64).err and rk = 0 then
            rresp <= "10";
          end if;
          if rk = arq(ar_r mod 64).len - 1 then
            rlast  <= '1';
            rk     := 0;
            ar_r   := ar_r + 1;
            open_r := open_r - 1;
          else
            rk := rk + 1;
          end if;
        end if;
      end if;
      -- AW
      if awvalid = '1' and awready = '1' then
        a := to_integer(unsigned(awaddr));
        l := to_integer(unsigned(awlen)) + 1;
        assert awburst = "01" and awsize = "011" report "AW is not INCR of 8 bytes" severity failure;
        assert l <= 16 report "AW longer than 16 beats" severity failure;
        assert a / 4096 = (a + 8 * l - 1) / 4096 report "AW crosses 4 KiB" severity failure;
        assert (a >= w1_lo and a + 8 * l <= w1_hi) or (a >= w2_lo and a + 8 * l <= w2_hi)
          report "write outside the destination and tmp: " & to_hstring(to_unsigned(a, 32)) & " len "
                 & integer'image(l) severity failure;
        awq(aw_w mod 64) := (a, l, 0 ns, false);
        aw_w := aw_w + 1;
        aw_n <= aw_n + 1;
      end if;
      uniform(s1, s2, r);
      -- A legal AXI slave can wait for WVALID before it accepts AW.
      awready <= '1' when G_FAST or (aw_r = aw_w and wvalid = '1' and r < 0.5) else '0';
      if G_EARLY_W then
        if busy = '0' then
          aw_stall := 0;
        elsif awvalid = '1' and aw_stall < 1024 then
          aw_stall := aw_stall + 1;
        end if;
        awready <= '1' when aw_stall = 1024 and aw_w - aw_r < awq'length else '0';
      end if;
      -- W can arrive before AW; pair the two queues in order.
      if wvalid = '1' and wready = '1' then
        assert wstrb = x"FF" report "wstrb is not all 1" severity failure;
        wq(w_w mod wq'length) := wlast & wdata;
        w_w := w_w + 1;
      end if;
      if aw_r < aw_w and w_r < w_w then
        a := awq(aw_r mod 64).addr - C_MEM + 8 * wk;
        mem.set(a / 4, wq(w_r mod wq'length)(31 downto 0));
        mem.set(a / 4 + 1, wq(w_r mod wq'length)(63 downto 32));
        if wk = awq(aw_r mod 64).len - 1 then
          assert wq(w_r mod wq'length)(64) = '1' report "wlast is 0 at the last beat" severity failure;
          uniform(s1, s2, r);
          bq(b_w mod 64) := (0, 0, now + (1 + integer(r * 20.0)) * C_T, false);
          b_w  := b_w + 1;
          wk   := 0;
          aw_r := aw_r + 1;
        else
          assert wq(w_r mod wq'length)(64) = '0' report "wlast is 1 before the last beat" severity failure;
          wk := wk + 1;
        end if;
        w_r := w_r + 1;
      end if;
      uniform(s1, s2, r);
      wready <= '1' when aw_r < aw_w and (G_FAST or r < 0.7) else '0';
      if G_EARLY_W then
        wready <= '1' when w_w - w_r < wq'length else '0';
      end if;
      -- B (bready = 1)
      bvalid <= '0';
      if b_r < b_w and now >= bq(b_r mod 64).t then
        bvalid <= '1';
        b_r    := b_r + 1;
      end if;
    end loop;
  end process slave;

  -----------------------------------------------------------------------------
  -- stimulus and checks
  -----------------------------------------------------------------------------
  lt_p : process(clk)
  begin
    if rising_edge(clk) and lt_we = '1' then
      assert lt_line < G_LINES report "line table: write outside the lines" severity failure;
      lt(to_integer(lt_line)) <= to_integer(lt_start);
    end if;
  end process lt_p;

  stim : process
    file f          : text;
    variable ln     : line;
    variable st     : file_open_status;
    variable w      : std_logic_vector(31 downto 0);
    variable hdr    : integer_vector(0 to 15);
    variable exp_k, exp_in, exp_miss, exp_err : natural := 0;
    variable vb_off : integer_vector(0 to 7);
    variable tot_in, tot_miss, tot_wait : natural := 0;
    variable s1, s2 : positive := 5;
    variable r      : real;
    variable nin, ln_u, exp_u, exp_d, exp_p : natural;
    variable so, do, to_o : natural;            -- word offsets of the buffers
    variable tsrc   : boolean;
    variable c, c0  : natural := 0;
    variable cm0    : natural;
    variable tot_u, tot_c : natural := 0;
    variable p3     : natural := 0;
    variable ex     : std_logic_vector(31 downto 0);
    variable again  : boolean;
    variable expw   : integer_vector(0 to C_REGION);
    variable u0     : unit_t;

    impure function rd_word return std_logic_vector is
      variable lw : line;
      variable vv : std_logic_vector(31 downto 0);
    begin
      readline(f, lw);
      hread(lw, vv);
      return vv;
    end function rd_word;

    procedure clocks(n : natural) is
    begin
      for i in 1 to n loop
        wait until rising_edge(clk);
      end loop;
    end procedure clocks;

    procedure pulse_start is
    begin
      start <= '1';
      wait until rising_edge(clk);
      start <= '0';
    end procedure pulse_start;

  begin
    file_open(st, f, G_VEC, read_mode);
    assert st = open_ok report "cannot open " & G_VEC severity failure;
    s1 := G_SEED + 1;
    clocks(5);
    rst <= '0';
    clocks(5);

    -- refused: dst is the active list
    src    <= to_unsigned(C_MEM, 32);
    dst    <= to_unsigned(C_MEM + 4 * C_REGION, 32);
    active <= to_unsigned(C_MEM + 4 * C_REGION, 32);
    len    <= to_unsigned(0, 24);
    pulse_start;
    clocks(5);
    assert refused = '1' and busy = '0' and pend = '0' and commits = 0
      report "refused_o: no refusal for dst = active" severity failure;
    active <= to_unsigned(C_MEM + 3 * C_REGION, 32);
    report "refused: PASS";

    loop
      for k in 0 to 7 loop
        w      := rd_word;
        hdr(k) := to_integer(unsigned(w(30 downto 0)));
        exit when k = 0 and hdr(0) = 0;
      end loop;
      exit when hdr(0) = 0;
      if G_INDEX then
        assert hdr(0) = 16#49445853# report "bad case header (G_INDEX: vectors of sgpu_sort_gen -v -x)"
          severity failure;
        for k in 8 to 15 loop
          w      := rd_word;
          hdr(k) := to_integer(unsigned(w(30 downto 0)));
        end loop;
        exp_k    := hdr(7);
        exp_in   := hdr(8);
        exp_miss := hdr(9);
        exp_err  := hdr(10);
        assert hdr(11) = G_VC_LINES report "the vectors have another number of cache lines" severity failure;
        for b in 0 to 7 loop
          w         := rd_word;
          vb_off(b) := to_integer(unsigned(w(30 downto 0)));
          w         := rd_word;
          vb_limit(16*b+15 downto 16*b) <= w(15 downto 0);
          w         := rd_word;
          vb_base(32*b+31 downto 32*b) <= std_logic_vector(to_unsigned(C_MEM + 4 * (C_VB + vb_off(b)), 32))
                                          or ((31 downto 6 => '0') & w(5 downto 0));
        end loop;
        for i in 0 to hdr(12) - 1 loop
          mem.set(C_VB + i, rd_word);
        end loop;
      else
        assert hdr(0) = 16#534F5254# report "bad case header" severity failure;
      end if;
      nin   := hdr(1);
      ln_u  := hdr(2);
      exp_u := hdr(3);
      exp_d := hdr(4);
      exp_p := hdr(5);
      if not G_INDEX then
        exp_k := exp_u;
      end if;
      -- buffer offsets (words, 16-byte units): random, the list fits in the region
      uniform(s1, s2, r);
      so := 4 * integer(r * 1023.0);
      uniform(s1, s2, r);
      do := C_REGION + 4 * integer(r * 1023.0);
      uniform(s1, s2, r);
      tsrc := r < 0.5;
      uniform(s1, s2, r);
      to_o := 2 * C_REGION + 4 * integer(r * 1023.0);
      if tsrc then
        to_o := so;
      end if;
      -- memory: garbage in the regions around the buffers, the source
      for i in 0 to 4 * (nin + 40) loop
        mem.set(so + i, std_logic_vector(to_unsigned(((i mod 32768) * 48271 + c) mod 2**30, 32)));
        mem.set(do + i, std_logic_vector(to_unsigned(((i mod 32768) * 40503 + 77 * c) mod 2**30, 32)) or x"80000000");
        if not tsrc then
          mem.set(to_o + i, std_logic_vector(to_unsigned((i * 977 + c) mod 2**30, 32)));
        end if;
      end loop;
      for i in 0 to 4 * nin - 1 loop
        mem.set(so + i, rd_word);
      end loop;
      for i in 0 to 4 * (exp_u + 1) - 1 loop
        expw(i) := to_integer(signed(rd_word xor x"80000000"));
      end loop;
      -- registers and allowed areas
      src   <= to_unsigned(C_MEM + 4 * so, 32);
      dst   <= to_unsigned(C_MEM + 4 * do, 32);
      tmp   <= to_unsigned(C_MEM + 4 * to_o, 32);
      len   <= to_unsigned(ln_u, 24);
      rd_lo <= C_MEM + 4 * so;
      rd_hi <= C_MEM + 4 * so + 16 * minimum(ln_u, nin + 40);
      w1_lo <= C_MEM + 4 * do;
      w1_hi <= C_MEM + 4 * do + 16 * (exp_u + 1);
      if exp_p = 3 then
        w2_lo <= C_MEM + 4 * to_o;
        w2_hi <= C_MEM + 4 * to_o + 16 * exp_k;
        -- pass 2 reads dst, pass 3 reads tmp
        rd_lo <= C_MEM;
        rd_hi <= C_MEM + 3 * 4 * C_REGION;
      else
        w2_lo <= 0;
        w2_hi <= 0;
      end if;
      slverr_req <= c = 3;
      -- hold before the start (a commit is pending)
      uniform(s1, s2, r);
      if r < 0.2 then
        hold <= '1';
      end if;
      cm0 := commits;
      c0  := 0;
      wait until rising_edge(clk);
      pulse_start;
      if hold = '1' then
        clocks(20 + integer(r * 200.0));
        assert busy = '0' and pend = '1' and commits = cm0 report "the sort starts with hold_i = 1" severity failure;
        hold <= '0';
      end if;
      -- a second start during the sort: the same sort again (only if the source stays)
      uniform(s1, s2, r);
      again := r < 0.15 and (exp_p = 1 or not tsrc);
      if c = 3 and nin > 0 and ln_u > 0 then
        wait until rising_edge(clk) and busy = '1';
        wait until rising_edge(clk) and busy = '0';
        assert err > 0 and refused = '1' and commits = cm0
          report "SLVERR must refuse the job without a commit" severity failure;
        report "SLVERR without commit: PASS";
        c := c + 1;
        next;
      end if;
      if G_BOUND_OUTPUT and exp_u > ln_u then
        wait until rising_edge(clk) and busy = '1';
        wait until rising_edge(clk) and busy = '0';
        assert err = 0 and refused = '1' and commits = cm0
          report "expanded list must fit before scatter" severity failure;
        report "expanded list refused before scatter: PASS";
        c := c + 1;
        next;
      end if;
      if again then
        wait until busy = '1';
        clocks(integer(r * 100.0));
        pulse_start;
        wait for 1 ns;
        assert pend = '1' report "pend_o is 0 after a start in a sort" severity failure;
      end if;
      -- time out: 5 ms, plus 40 clocks for each unit of large lists (sgpu_sort_gen -v -x -H)
      wait until rising_edge(clk) and commit = '1' for 5 ms + (nin + exp_u) * 40 * C_T;
      assert commit = '1' report "timed out waiting for sort commit" severity failure;
      assert commit_addr = to_unsigned(C_MEM + 4 * do, 32) report "commit_addr_o" severity failure;
      if again then
        wait until rising_edge(clk) and commit = '1';
      end if;
      wait until rising_edge(clk);
      assert busy = '0' and pend = '0' report "busy after the commit" severity failure;
      assert commits = cm0 + 1 + boolean'pos(again) report "commits " & integer'image(commits - cm0)
        severity failure;
      assert to_integer(s_units) = exp_u
        report "case " & integer'image(c) & ": units " & integer'image(to_integer(s_units)) & ", expected "
               & integer'image(exp_u) severity failure;
      assert to_integer(drop) = exp_d
        report "case " & integer'image(c) & ": drops " & integer'image(to_integer(drop)) & ", expected "
               & integer'image(exp_d) severity failure;
      assert (pass3 = '1') = (exp_p = 3)
        report "case " & integer'image(c) & ": pass3_o" severity failure;
      assert err = 0 report "err_o is not 0" severity failure;
      if G_INDEX then
        assert to_integer(ix_in) = exp_in and to_integer(ix_miss) = exp_miss and to_integer(ix_err) = exp_err
          report "case " & integer'image(c) & ": IDX_IN/MISS/ERR " & integer'image(to_integer(ix_in)) & " "
                 & integer'image(to_integer(ix_miss)) & " " & integer'image(to_integer(ix_err)) & ", expected "
                 & integer'image(exp_in) & " " & integer'image(exp_miss) & " " & integer'image(exp_err)
          severity failure;
        tot_in   := tot_in + exp_in;
        tot_miss := tot_miss + exp_miss;
        tot_wait := tot_wait + to_integer(ix_wait);
      end if;
      for i in 0 to 4 * (exp_u + 1) - 1 loop
        ex := std_logic_vector(to_signed(expw(i), 32)) xor x"80000000";
        assert mem.get(do + i) = ex
          report "case " & integer'image(c) & ": word " & integer'image(i) & " of the sorted list: got "
                 & to_hstring(mem.get(do + i)) & ", expected " & to_hstring(ex) severity failure;
      end loop;
      -- line table
      ln_u := 0;
      assert lt_ok = '1' report "lt_ok_o is 0" severity failure;
      for y in 0 to G_LINES-1 loop
        loop
          for k in 0 to 3 loop
            u0(32*k+31 downto 32*k) := std_logic_vector(to_signed(expw(4 * ln_u + k), 32)) xor x"80000000";
          end loop;
          exit when u0(31 downto 24) = C_OP_END or to_integer(unsigned(u0(C_COORD_BITS-1 downto 0))) >= y;
          ln_u := ln_u + ix_units(u0, G_PACK_FLAT);
        end loop;
        assert lt(y) = ln_u
          report "case " & integer'image(c) & ": line table, line " & integer'image(y) & ": " & integer'image(lt(y))
                 & ", expected " & integer'image(ln_u) severity failure;
      end loop;
      if exp_u >= 2000 then
        report "case " & integer'image(c) & ": " & integer'image(exp_u) & " units, " & integer'image(exp_p)
               & " pass(es), " & integer'image(to_integer(clks)) & " clocks";
      end if;
      tot_u := tot_u + exp_u;
      tot_c := tot_c + to_integer(clks);
      p3    := p3 + boolean'pos(exp_p = 3);
      c     := c + 1;
      clocks(3);
    end loop;
    file_close(f);
    report "tb_sgpu_list_sort: " & integer'image(c) & " cases, " & integer'image(tot_u) & " sorted units, "
           & integer'image(p3) & " with 3 passes, " & integer'image(tot_c) & " sort clocks ("
           & integer'image((tot_c / maximum(tot_u, 1)) * 100 + ((tot_c mod maximum(tot_u, 1)) * 100) / maximum(tot_u, 1))
           & " clocks for each 100 units), "
           & integer'image(ar_n) & " AR, " & integer'image(aw_n) & " AW";
    if G_INDEX then
      report "tb_sgpu_list_sort: G_INDEX: " & integer'image(tot_in) & " indexed entries, " & integer'image(tot_miss)
             & " line fills (" & integer'image(fills) & " fill bursts), " & integer'image(tot_wait)
             & " clocks of the expander without a vertex (cache lines " & integer'image(G_VC_LINES) & ", tokens "
             & integer'image(G_LQ) & ", fills " & integer'image(G_FILLS) & ")";
    end if;
    report "tb_sgpu_list_sort: PASS (lines " & integer'image(G_LINES) & ", fast " & boolean'image(G_FAST)
           & ", index " & boolean'image(G_INDEX) & ")";
    done <= true;
    wait;
  end process stim;

end architecture sim;
