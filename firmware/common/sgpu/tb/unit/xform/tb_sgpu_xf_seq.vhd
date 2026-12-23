-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_xf_seq (jobs of sgpu_xf_hwvec -m job)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_xf_seq.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The complete unit (descriptors, V-pass, light, F-pass, read and write
--   engine) against sgpu_xf_job of sw/libsgpu/sgpu_xf.c. For each job of
--   G_VEC: the memory (1 MiB at 0x10000000) gets the W words, the test
--   bench starts the job, an AXI4 slave model answers with random ready and
--   valid gaps (G_GAP percent) and several open read bursts, and after
--   done the memory must be the expected memory (all words) and the
--   counters must be the counters of the model. The model also checks the
--   AXI rules of the unit (INCR, 8-byte beats, at most 16 beats, no 4 KiB
--   crossing, addresses in the memory). A write beat may come only once in a
--   job. G_STALL stops one write channel for a long time. With G_WMERGE the
--   bench counts the critical cases of the blocks (cover_g). G_RST_PCT: a
--   reset of G_RST_LEN to G_RST_LEN + 3 clocks at a random clock of a job, then
--   the same job from the start. The unit needs a reset of more than one clock:
--   a read request of the sequencer is a register without a reset.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

library work;
use work.sgpu_xf_pkg.all;

entity tb_sgpu_xf_seq is
  generic (
    G_VEC         : string   := "job.txt";
    G_COORD_W     : positive := 32;
    G_LIGHTS      : positive := 8;
    G_LIGHT_V     : boolean  := true;
    G_TWO_SIDE    : boolean  := true;
    G_MULS        : positive := 3;
    G_LMULS       : positive := 3;
    G_VSTORE_LOG2 : positive := 8;
    G_GAP         : natural  := 30;
    G_WRITE_STALL : boolean  := false;  -- 512 consecutive stalled clocks per 1024
    G_RLAT        : natural  := 0;      -- clocks from the read address to the first beat
    G_SEED        : natural  := 1;
    G_OUT_DIR     : string   := ".";
    G_VALPHA      : boolean  := false;
    G_VPIPE       : boolean  := false;
    G_LPIPE       : boolean  := false;
    G_LFAST       : boolean  := false;
    G_LTAIL       : boolean  := false;
    G_LQUEUE      : boolean  := false;
    G_LAHEAD      : boolean  := false;
    G_FCHASE      : boolean  := false;
    G_DPIPE       : boolean  := false;
    G_ZFUNC       : boolean  := false;
    G_ALPHA_TEST  : boolean  := false;
    G_CLIP        : boolean  := false;
    G_LIGHT_SPEC  : boolean  := false;
    G_LIGHT_FULL  : boolean  := false;
    G_RASTER      : boolean  := false;  -- SGPU_XF_D0_RASTER (sgpu_xf_hwvec -X 1)
    G_FOG         : boolean  := false;  -- SGPU_XF_D0_FOG (sgpu_xf_hwvec -E 1 -G 1)
    G_FOG_EXP     : boolean  := false;  -- SGPU_XF_D0_FOGM (sgpu_xf_hwvec -G 1 -Q 1 or -Q 3)
    G_COPY        : boolean  := false;  -- copy descriptors (sgpu_xf_hwvec -Y 1)
    G_POFS        : boolean  := false;  -- word 55 polygon offset field (sgpu_xf_hwvec -X 1 -O 1)
    G_WMERGE      : boolean  := false;  -- write bursts of up to 64 bytes
    G_RST_PCT     : natural  := 0;      -- percent of the jobs with a reset in the middle
    G_RST_LEN     : positive := 4;
    G_STALL       : natural  := 0;      -- 512 stalled clocks per 1024 of one channel: 1 AW, 2 W, 3 B
    -- true: the read of the first descriptor of each job gets SLVERR (with the correct data). Then the job must
    -- end with the error bit and without a record of an object (only the END unit); no compare with the vectors
    G_RERR        : boolean  := false
    );
end entity tb_sgpu_xf_seq;

architecture sim of tb_sgpu_xf_seq is
  constant BASE  : natural := 16#10000000#;
  constant WORDS : natural := 2**18;

  signal clk   : std_logic := '0';
  signal stop  : boolean := false;
  signal rst : std_logic := '0';
  signal start, chain, busy, done, chain_o, req, grant : std_logic := '0';
  signal job, outa, out_len : unsigned(31 downto 0) := (others => '0');
  signal clip_base, clip_len : unsigned(31 downto 0) := (others => '0');
  signal clip_held : std_logic;
  signal axi_err : std_logic_vector(7 downto 0);
  signal cnt   : std_logic_vector(21*32-1 downto 0) := (others => '0');   -- read after the job
  signal cnt_rd : std_logic := '0';
  signal cnt_a  : unsigned(4 downto 0) := (others => '0');
  signal cnt_q  : std_logic_vector(31 downto 0);
  signal araddr, awaddr : std_logic_vector(31 downto 0);
  signal arlen, awlen : std_logic_vector(7 downto 0);
  signal arsize, awsize, arprot, awprot : std_logic_vector(2 downto 0);
  signal arburst, awburst : std_logic_vector(1 downto 0);
  signal arcache, awcache : std_logic_vector(3 downto 0);
  signal arvalid, arready, rlast, rvalid, rready, awvalid, awready : std_logic := '0';
  signal wlast, wvalid, wready, bvalid, bready : std_logic := '0';
  signal rdata, wdata : std_logic_vector(63 downto 0) := (others => '0');
  signal rresp, bresp : std_logic_vector(1 downto 0) := "00";
  signal wstrb : std_logic_vector(7 downto 0);
begin

  clk <= not clk after 5 ns when not stop;

  dut : entity work.sgpu_xf_seq
    generic map (G_COORD_W => G_COORD_W, G_LIGHTS => G_LIGHTS, G_LIGHT_V => G_LIGHT_V,
                 G_TWO_SIDE => G_TWO_SIDE, G_MULS => G_MULS, G_LMULS => G_LMULS, G_VSTORE_LOG2 => G_VSTORE_LOG2,
                 G_VALPHA => G_VALPHA, G_VPIPE => G_VPIPE, G_LPIPE => G_LPIPE, G_LFAST => G_LFAST, G_LTAIL => G_LTAIL, G_LQUEUE => G_LQUEUE, G_LAHEAD => G_LAHEAD, G_FCHASE => G_FCHASE, G_DPIPE => G_DPIPE, G_ZFUNC => G_ZFUNC,
                 G_ALPHA_TEST => G_ALPHA_TEST, G_CLIPX => G_CLIP, G_CLIPLIST => G_CLIP,
                 G_LIGHT_SPEC => G_LIGHT_SPEC, G_LIGHT_FULL => G_LIGHT_FULL, G_RASTER => G_RASTER, G_FOG => G_FOG,
                 G_FOG_EXP => G_FOG_EXP, G_POFS => G_POFS, G_COPY => G_COPY, G_WMERGE => G_WMERGE)
    port map (
      clk_i => clk, rst_i => rst, start_i => start, chain_i => chain, job_i => job, out_i => outa,
      clip_base_i => clip_base, clip_len_i => clip_len, clip_hold_i => '1', clip_held_o => clip_held,
      out_len_i => out_len, busy_o => busy, done_o => done, chain_o => chain_o, axi_err_o => axi_err, cnt_rd_i => cnt_rd, cnt_a_i => cnt_a, cnt_o => cnt_q,
      req_o => req, grant_i => grant,
      m_araddr_o => araddr, m_arlen_o => arlen, m_arsize_o => arsize, m_arburst_o => arburst,
      m_arcache_o => arcache, m_arprot_o => arprot, m_arvalid_o => arvalid, m_arready_i => arready,
      m_rdata_i => rdata, m_rresp_i => rresp, m_rlast_i => rlast, m_rvalid_i => rvalid, m_rready_o => rready,
      m_awaddr_o => awaddr, m_awlen_o => awlen, m_awsize_o => awsize, m_awburst_o => awburst,
      m_awcache_o => awcache, m_awprot_o => awprot, m_awvalid_o => awvalid, m_awready_i => awready,
      m_wdata_o => wdata, m_wstrb_o => wstrb, m_wlast_o => wlast, m_wvalid_o => wvalid, m_wready_i => wready,
      m_bresp_i => bresp, m_bvalid_i => bvalid, m_bready_o => bready);

  -- the critical cases of the write blocks, counted for the report at the end
  cover_g : if G_WMERGE generate
    alias wf_wr   is << signal .tb_sgpu_xf_seq.dut.wf_wr : std_logic >>;
    alias wf_d    is << signal .tb_sgpu_xf_seq.dut.wf_d : std_logic_vector(159 downto 0) >>;
    alias wf_x    is << signal .tb_sgpu_xf_seq.dut.wf_x : std_logic_vector(75 downto 0) >>;
    alias clip_wr is << signal .tb_sgpu_xf_seq.dut.clip_write : std_logic >>;
    alias cp_wr   is << signal .tb_sgpu_xf_seq.dut.cp_wr : std_logic >>;
    alias v_valid is << signal .tb_sgpu_xf_seq.dut.v_out_valid : std_logic >>;
    alias closed  is << signal .tb_sgpu_xf_seq.dut.blocks_g.closed : std_logic_vector(0 to 7) >>;
    alias in_r    is << signal .tb_sgpu_xf_seq.dut.blocks_g.in_r : std_logic >>;
  begin
    process
      type kind_t is (K_NONE, K_LIST, K_RASTER3, K_CLIP, K_CLIP3, K_COPY);
      variable last : kind_t := K_NONE;     -- the last write of stream 0; K_RASTER3: its raster unit is at place 3
      variable age  : natural := 100;       -- clocks since the last write
      variable two, two_r, clip3, clip3b, v_ras, v_next, end_copy, full0, full1 : natural := 0;
      variable f0, f1 : boolean := false;
      type hist_t is array (0 to 4) of natural;
      type hist2_t is array (0 to 1) of hist_t;
      variable hist : hist2_t := (others => (others => 0));   -- clocks with 0 to 4 closed blocks
      variable n : natural;
      variable ras : boolean := false;      -- the last write had a raster unit
    begin
      wait until rising_edge(clk) or stop;
      if stop then
        report "cover: writes in consecutive clocks " & integer'image(two) & " (the second with a raster unit "
          & integer'image(two_r) & "), clip record after a raster unit at place 3 " & integer'image(clip3)
          & " and a list unit after it " & integer'image(clip3b) & ", record waits for a raster unit " & integer'image(v_ras)
          & ", record at most 4 clocks after an ITRI with a raster unit " & integer'image(v_next)
          & ", END after a copy " & integer'image(end_copy) & ", 4 blocks closed " & integer'image(full0) & " / "
          & integer'image(full1) & ", clocks with 2, 3, 4 closed blocks: list " & integer'image(hist(0)(2)) & " "
          & integer'image(hist(0)(3)) & " " & integer'image(hist(0)(4)) & ", records " & integer'image(hist(1)(2)) & " "
          & integer'image(hist(1)(3)) & " " & integer'image(hist(1)(4));
        wait;
      end if;
      if in_r = '1' and v_valid = '1' then v_ras := v_ras + 1; end if;
      if wf_wr = '1' then
        if age = 0 then
          two := two + 1;
          if wf_x(51) = '1' then two_r := two_r + 1; end if;
        end if;
        if wf_d(128) = '1' then
          if ras and age <= 4 then v_next := v_next + 1; end if;
        elsif clip_wr = '1' then
          if last = K_RASTER3 then clip3 := clip3 + 1; last := K_CLIP3; else last := K_CLIP; end if;
        elsif cp_wr = '1' then
          last := K_COPY;
        elsif wf_d(127 downto 0) = (127 downto 0 => '0') then
          if last = K_COPY then end_copy := end_copy + 1; end if;
          last := K_NONE;
        else
          if last = K_CLIP3 then clip3b := clip3b + 1; end if;
          last := K_LIST;
          if wf_x(51) = '1' and wf_d(133 downto 132) = "10" then last := K_RASTER3; end if;
        end if;
        ras := wf_x(51) = '1';
        age := 0;
      elsif age < 100 then
        age := age + 1;
      end if;
      if closed(0 to 3) = "1111" and not f0 then full0 := full0 + 1; end if;
      if closed(4 to 7) = "1111" and not f1 then full1 := full1 + 1; end if;
      for k in 0 to 1 loop
        n := 0;
        for i in 0 to 3 loop
          if closed(4 * k + i) = '1' then n := n + 1; end if;
        end loop;
        hist(k)(n) := hist(k)(n) + 1;
      end loop;
      f0 := closed(0 to 3) = "1111";
      f1 := closed(4 to 7) = "1111";
    end process;
  end generate cover_g;

  main : process
    type mem_t is array (0 to WORDS-1) of std_logic_vector(31 downto 0);
    type q_t is array (0 to 63) of natural;
    type stamp_t is array (0 to WORDS/2-1) of natural;
    variable stamp : stamp_t := (others => 0); -- the attempt (a job or its repetition) of the last write of a beat
    variable mem, expm, mem0 : mem_t;
    file f         : text open read_mode is G_VEC;
    variable l     : line;
    variable c     : character;
    variable w, a  : std_logic_vector(31 downto 0);
    variable j_job, j_out, j_len, j_nw, j_nx : std_logic_vector(31 downto 0);
    variable j_clip, j_clip_len : std_logic_vector(31 downto 0);
    variable has_clip : boolean;
    variable ecnt  : std_logic_vector(31 downto 0);
    variable s1, s2 : positive := 1;
    variable r     : real;
    variable rq_a, rq_n, rq_c : q_t;    -- read bursts: address (word index), beats, first clock
    variable rq_h, rq_t, rq_b : natural := 0;
    variable wq_a, wq_n : q_t;          -- write bursts
    variable wq_h, wq_t, wq_b : natural := 0;
    variable bq    : natural := 0;      -- write responses to send
    variable nj, errors, merr, cerr, clocks, vmax, fmax, tot_v, tot_f, tot_u, tot_c : natural := 0;
    variable ai, k : natural;
    variable done_seen : boolean;
    variable write_window, stall_window : boolean;
    variable aw_n, resets, attempt, rst_at, burst_cut : natural := 0;
    variable wbeats, jw : natural := 0;

    impure function rnd_ok return boolean is
    begin
      uniform(s1, s2, r);
      return r * 100.0 >= real(G_GAP);
    end function rnd_ok;

    procedure check_burst(addr : std_logic_vector(31 downto 0); len : std_logic_vector(7 downto 0);
                          size : std_logic_vector(2 downto 0); burst : std_logic_vector(1 downto 0);
                          name : string) is
      variable ad : natural := to_integer(unsigned(addr));
      variable n  : natural := to_integer(unsigned(len)) + 1;
    begin
      assert size = "011" and burst = "01" and n <= 16 and ad mod 8 = 0
        report name & ": burst rule " & to_hstring(addr) severity failure;
      assert (ad mod 4096) + 8 * n <= 4096 report name & ": 4 KiB crossing at " & to_hstring(addr)
        severity failure;
      assert ad >= BASE and ad + 8 * n <= BASE + 4 * WORDS report name & ": address outside the memory "
        & to_hstring(addr) severity failure;
    end procedure check_burst;
  begin
    s1 := G_SEED + 3;
    wait until rising_edge(clk);
    while not endfile(f) loop
      readline(f, l);
      if l'length = 0 or l(l'left) /= 'J' then
        next;
      end if;
      read(l, c);
      hread(l, j_job); hread(l, j_out); hread(l, j_len); hread(l, j_nw); hread(l, j_nx);
      hread(l, j_clip, has_clip);
      if has_clip then
        hread(l, j_clip_len);
        clip_base <= unsigned(j_clip);
        clip_len <= unsigned(j_clip_len);
      else
        clip_base <= (others => '0');
        clip_len <= (others => '0');
      end if;
      mem := (others => (others => '0'));
      for i in 1 to to_integer(unsigned(j_nw)) loop
        readline(f, l);
        read(l, c);
        hread(l, a); hread(l, w);
        mem((to_integer(unsigned(a)) - BASE) / 4) := w;
      end loop;
      expm := mem;
      mem0 := mem;
      for i in 1 to to_integer(unsigned(j_nx)) loop
        readline(f, l);
        read(l, c);
        hread(l, a); hread(l, w);
        expm((to_integer(unsigned(a)) - BASE) / 4) := w;
      end loop;
      readline(f, l);
      read(l, c);
      -- start
      job     <= unsigned(j_job);
      outa    <= unsigned(j_out);
      out_len <= unsigned(j_len);
      chain   <= '1';
      start   <= '1';
      wait until rising_edge(clk);
      start  <= '0';
      clocks := 0;
      done_seen := false;
      wbeats := 0;
      attempt := attempt + 1;
      rst_at := 0;
      if G_RST_PCT > 0 then
        uniform(s1, s2, r);
        if r * 100.0 < real(G_RST_PCT) then
          uniform(s1, s2, r);
          rst_at := 20 + integer(r * r * 6000.0);
        end if;
      end if;
      jw := (to_integer(unsigned(j_job)) - BASE) / 4;
      -- the AXI slave until done
      while not done_seen loop
        -- outputs of this clock were set before the edge; handshakes at this edge
        if arvalid = '1' and arready = '1' then
          check_burst(araddr, arlen, arsize, arburst, "AR");
          rq_a(rq_t) := (to_integer(unsigned(araddr)) - BASE) / 4;
          rq_n(rq_t) := to_integer(unsigned(arlen)) + 1;
          rq_c(rq_t) := clocks + G_RLAT;
          rq_t := (rq_t + 1) mod 64;
        end if;
        if rvalid = '1' and rready = '1' then
          rq_b := rq_b + 1;
          if rq_b = rq_n(rq_h) then
            rq_b := 0;
            rq_h := (rq_h + 1) mod 64;
          end if;
        end if;
        if awvalid = '1' and awready = '1' then
          check_burst(awaddr, awlen, awsize, awburst, "AW");
          wq_a(wq_t) := (to_integer(unsigned(awaddr)) - BASE) / 4;
          wq_n(wq_t) := to_integer(unsigned(awlen)) + 1;
          wq_t := (wq_t + 1) mod 64;
          aw_n := aw_n + 1;
        end if;
        if wvalid = '1' and wready = '1' then
          assert wq_h /= wq_t report "W before AW (the model accepts no early W)" severity failure;
          assert wstrb = x"FF" report "wstrb" severity failure;
          wbeats := wbeats + 1;
          ai := wq_a(wq_h) + 2 * wq_b;
          assert stamp(ai / 2) /= attempt report "job " & integer'image(nj) & ": second write to "
            & to_hstring(to_unsigned(BASE + 4 * ai, 32)) severity failure;
          stamp(ai / 2) := attempt;
          mem(ai)     := wdata(31 downto 0);
          mem(ai + 1) := wdata(63 downto 32);
          wq_b := wq_b + 1;
          assert (wlast = '1') = (wq_b = wq_n(wq_h)) report "wlast" severity failure;
          if wq_b = wq_n(wq_h) then
            wq_b := 0;
            wq_h := (wq_h + 1) mod 64;
            bq   := bq + 1;
          end if;
        end if;
        if bvalid = '1' and bready = '1' then
          bq := bq - 1;
        end if;
        if done = '1' then
          done_seen := true;
        end if;
        -- new outputs
        grant   <= req;
        arready <= '1' when rnd_ok and (rq_t + 1) mod 64 /= rq_h else '0';
        if rq_h /= rq_t and rnd_ok and clocks >= rq_c(rq_h) then
          rvalid <= '1';
          ai     := rq_a(rq_h) + 2 * rq_b;
          rdata  <= mem(ai + 1) & mem(ai);
          rresp  <= "10" when G_RERR and rq_a(rq_h) >= jw and rq_a(rq_h) < jw + 64 else "00";
          rlast  <= '1' when rq_b + 1 = rq_n(rq_h) else '0';
        else
          rvalid <= '0';
          rlast  <= '0';
        end if;
        write_window := not G_WRITE_STALL or clocks mod 1024 >= 512;
        stall_window := clocks mod 1024 < 512;
        awready <= '1' when rnd_ok and write_window and not (G_STALL = 1 and stall_window) and (wq_t + 1) mod 64 /= wq_h else '0';
        wready  <= '1' when rnd_ok and write_window and not (G_STALL = 2 and stall_window) and wq_h /= wq_t else '0';
        if bvalid = '1' and bready = '1' then
          bvalid <= '0';
        end if;
        if bq > 0 and rnd_ok and not (G_STALL = 3 and stall_window) and not (bvalid = '1' and bready = '0') then
          bvalid <= '1';
        elsif not (bvalid = '1' and bready = '0') then
          bvalid <= '0';
        end if;
        wait until rising_edge(clk);
        clocks := clocks + 1;
        if clocks = rst_at and done = '0' then
          -- the slave drops its open bursts too
          resets := resets + 1;
          if wq_h /= wq_t then burst_cut := burst_cut + 1; end if;
          rst     <= '1';
          grant   <= '0';
          arready <= '0'; rvalid <= '0'; rlast <= '0'; awready <= '0'; wready <= '0'; bvalid <= '0';
          for i in 1 to G_RST_LEN + resets mod 4 loop
            wait until rising_edge(clk);
          end loop;
          rst   <= '0';
          start <= '0';
          wait until rising_edge(clk);
          wait for 1 ns;
          assert busy = '0' and awvalid = '0' and wvalid = '0' and arvalid = '0' report "busy after a reset" severity failure;
          rq_h := 0; rq_t := 0; rq_b := 0; wq_h := 0; wq_t := 0; wq_b := 0; bq := 0;
          mem     := mem0;
          wbeats  := 0;
          attempt := attempt + 1;
          clocks  := 0;
          rst_at  := 0;
          start   <= '1';
          wait until rising_edge(clk);
          start   <= '0';
        end if;
        assert clocks < 5000000 report "tb_sgpu_xf_seq: timeout" severity failure;
      end loop;
      -- check
      assert busy = '0' report "busy after done" severity failure;
      assert axi_err = x"00" or G_RERR report "AXI error bits" severity failure;
      if G_RERR and (axi_err /= x"01" or wbeats > 2) then
        errors := errors + 1;
        if errors < 20 then
          report "job " & integer'image(nj) & ": read error: error bits " & to_hstring(axi_err) & ", "
            & integer'image(wbeats) & " write beats (expected 01 and at most 2)" severity error;
        end if;
      end if;
      assert rq_h = rq_t and wq_h = wq_t and bq = 0 report "open bursts after done" severity failure;
      merr := 0;
      for i in 0 to WORDS-1 loop
        if not G_RERR and mem(i) /= expm(i) then
          merr := merr + 1;
          if merr <= 5 and errors < 20 then
            report "job " & integer'image(nj) & ": word " & to_hstring(to_unsigned(BASE + 4 * i, 32)) & " is "
              & to_hstring(mem(i)) & ", expected " & to_hstring(expm(i)) severity error;
          end if;
        end if;
      end loop;
      cerr := 0;
      for i in 0 to 20 loop
        cnt_rd <= '1';
        cnt_a  <= to_unsigned(5 + i, 5);
        wait until rising_edge(clk);
        cnt_rd <= '0';
        wait until rising_edge(clk);
        cnt(32*i+31 downto 32*i) <= cnt_q;
      end loop;
      cnt_rd <= '0';
      wait until rising_edge(clk);
      for i in 0 to 20 loop
        hread(l, ecnt);
        if i = 1 and G_CLIP and not G_RERR then
          assert (clip_held = '1') = (unsigned(ecnt) /= 0) severity failure;
        end if;
        if not G_RERR and (i /= 1 or G_CLIP) and i /= 2 and i /= 19 and i /= 20 and cnt(32*i+31 downto 32*i) /= ecnt then
          cerr := cerr + 1;
          if errors < 20 then
            report "job " & integer'image(nj) & ": counter " & integer'image(i) & " is "
              & to_hstring(cnt(32*i+31 downto 32*i)) & ", expected " & to_hstring(ecnt) severity error;
          end if;
        end if;
      end loop;
      if merr /= 0 or cerr /= 0 then
        errors := errors + 1;
      end if;
      k := to_integer(unsigned(cnt(32*19+31 downto 32*19)));
      tot_v := tot_v + k;
      if k > vmax then vmax := k; end if;
      k := to_integer(unsigned(cnt(32*20+31 downto 32*20)));
      tot_f := tot_f + k;
      if k > fmax then fmax := k; end if;
      tot_u := tot_u + to_integer(unsigned(cnt(31 downto 0)));
      tot_c := tot_c + to_integer(unsigned(cnt(32*2+31 downto 32*2)));
      nj := nj + 1;
      grant <= '0';
      wait until rising_edge(clk);
    end loop;
    assert nj > 0 report "tb_sgpu_xf_seq: no jobs" severity failure;
    assert errors = 0 report "tb_sgpu_xf_seq: " & integer'image(errors) & " of " & integer'image(nj)
      & " jobs with errors" severity failure;
    report "tb_sgpu_xf_seq: PASS (" & integer'image(nj) & " jobs, " & integer'image(tot_u) & " ITRI units, V "
      & integer'image(tot_v) & " clocks (max " & integer'image(vmax) & "), F " & integer'image(tot_f)
      & " clocks (max " & integer'image(fmax) & "), total " & integer'image(tot_c) & " clocks, "
      & integer'image(aw_n) & " write bursts, " & integer'image(resets) & " resets, " & integer'image(burst_cut)
      & " with an open write burst)";
    stop <= true;
    wait;
  end process main;

end architecture sim;
