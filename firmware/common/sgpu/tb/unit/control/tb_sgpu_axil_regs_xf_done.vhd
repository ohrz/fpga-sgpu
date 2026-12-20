-------------------------------------------------------------------------------
-- Title      : XF_CTRL at the end of a job (sgpu_axil_regs)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_axil_regs_xf_done.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-13
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   Review finding XS1. A started job must always read as busy or done in
--   XF_CTRL (0x200), never as none of them. The test bench replaces the
--   unit: busy starts one clock after xf_start_o, done is one clock long in
--   the first clock without busy (as sgpu_xf_seq). For each job the read
--   request comes one clock later relative to the end of the job, so one of
--   the reads samples the clock of the end. Busy and done together are a
--   failure too. Both values must occur in the sweep.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity tb_sgpu_axil_regs_xf_done is
  generic (
    G_SEED    : integer := 7;      -- G_SEED and G_OUT_DIR: from the Makefile, not used
    G_OUT_DIR : string  := "."
    );
end entity tb_sgpu_axil_regs_xf_done;

architecture sim of tb_sgpu_axil_regs_xf_done is
  constant C_SWEEP : positive := 24;   -- read requests from 12 clocks before to 11 clocks after the end

  signal clk      : std_logic := '0';
  signal rst      : std_logic := '1';
  signal stop     : boolean   := false;
  signal awaddr, araddr   : std_logic_vector(11 downto 0) := (others => '0');
  signal awvalid, awready, wvalid, wready, bvalid : std_logic := '0';
  signal arvalid, arready, rvalid : std_logic := '0';
  signal wdata, rdata     : std_logic_vector(31 downto 0) := (others => '0');
  signal xf_start : std_logic;
  signal xf_busy, xf_done : std_logic := '0';
  signal job_end  : std_logic := '0';
begin

  clk <= not clk after 5 ns when not stop;

  dut : entity work.sgpu_axil_regs
    generic map (G_XFORM => true)
    port map (
      clk_i => clk, rst_i => rst,
      s_axi_awaddr => awaddr, s_axi_awvalid => awvalid, s_axi_awready => awready,
      s_axi_wdata => wdata, s_axi_wstrb => "1111", s_axi_wvalid => wvalid, s_axi_wready => wready,
      s_axi_bresp => open, s_axi_bvalid => bvalid, s_axi_bready => '1',
      s_axi_araddr => araddr, s_axi_arvalid => arvalid, s_axi_arready => arready,
      s_axi_rdata => rdata, s_axi_rresp => open, s_axi_rvalid => rvalid, s_axi_rready => '1',
      mode_o => open, pattern_o => open, clear_o => open, rect_x_o => open, rect_y_o => open,
      rect_color_o => open, rect_en_o => open,
      status_val_i => '0', h_active_i => (others => '0'), v_active_i => (others => '0'),
      h_total_i => (others => '0'), frame_clks_i => (others => '0'), frame_cnt_i => (others => '0'),
      crc_in_i => (others => '0'), crc_out_i => (others => '0'), line_miss_i => (others => '0'),
      fill_abort_i => (others => '0'), fill_max_i => (others => '0'),
      list_o => open, list_next_o => open, list_max_o => open, commit_o => open, pending_i => '0',
      list_active_i => (others => '0'), frame_i => '0', swap_i => '0', irq_o => open,
      fill_opaque_i => (others => '0'), fill_blend_i => (others => '0'), walk_spans_i => (others => '0'),
      walk_drop_i => (others => '0'), walk_amax_i => (others => '0'), list_entries_i => (others => '0'),
      list_bursts_i => (others => '0'), list_rerr_i => (others => '0'),
      sort_src_o => open, sort_dst_o => open, sort_tmp_o => open, sort_len_o => open, sort_start_o => open,
      vb_base_o => open, vb_limit_o => open,
      xf_start_o => xf_start, xf_chain_o => open, xf_clip_hold_o => open, xf_clip_base_o => open,
      xf_clip_len_o => open, xf_job_o => open, xf_out_o => open, xf_len_o => open,
      xf_busy_i => xf_busy, xf_done_i => xf_done);

  -- the unit: busy until job_end, then done for one clock
  unit_p : process(clk)
  begin
    if rising_edge(clk) then
      xf_done <= '0';
      if xf_start = '1' then
        xf_busy <= '1';
      elsif job_end = '1' then
        xf_busy <= '0';
        xf_done <= '1';
      end if;
    end if;
  end process unit_p;

  stim : process
    variable n_busy, n_done, n_gap : natural := 0;
    variable d : std_logic_vector(1 downto 0);
  begin
    for i in 1 to 5 loop
      wait until rising_edge(clk);
    end loop;
    rst <= '0';
    wait until rising_edge(clk);

    for k in 0 to C_SWEEP - 1 loop
      -- start the job
      awaddr  <= x"200";
      wdata   <= x"00000001";
      awvalid <= '1';
      wvalid  <= '1';
      loop
        wait until rising_edge(clk);
        exit when awready = '1' and wready = '1';
      end loop;
      awvalid <= '0';
      wvalid  <= '0';
      for i in 1 to 10 loop
        wait until rising_edge(clk);
      end loop;
      assert xf_busy = '1' report "the job did not start" severity failure;

      -- the end in clock C_SWEEP / 2, the read request in clock k
      for i in 0 to C_SWEEP + 8 loop
        job_end <= '1' when i = C_SWEEP / 2 else '0';
        if i = k then
          araddr  <= x"200";
          arvalid <= '1';
        end if;
        wait until rising_edge(clk);
        if arvalid = '1' and arready = '1' then
          arvalid <= '0';
        end if;
        if rvalid = '1' then
          d := rdata(1 downto 0);
          case d is
            when "01"   => n_busy := n_busy + 1;
            when "10"   => n_done := n_done + 1;
            when "00"   =>
              n_gap := n_gap + 1;
              report "read request " & integer'image(k) & ": not busy and not done" severity warning;
            when others => report "busy and done together" severity failure;
          end case;
        end if;
      end loop;
    end loop;

    assert n_busy + n_done + n_gap = C_SWEEP report "a read is missing" severity failure;
    assert n_busy > 0 and n_done > 0 report "the sweep does not cover the end of the job" severity failure;
    assert n_gap = 0 report "tb_sgpu_axil_regs_xf_done: FAIL, " & integer'image(n_gap) & " reads without busy and done"
      severity failure;
    report "tb_sgpu_axil_regs_xf_done: PASS (" & integer'image(n_busy) & " busy, " & integer'image(n_done) & " done)";
    stop <= true;
    wait;
  end process stim;

end architecture sim;
