-------------------------------------------------------------------------------
-- Title      : Vertex sequence and reset test of sgpu_xf_light
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_xf_light_seq.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-12-12
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_xf_light with many vertices for each object. G_VEC comes from
--   sgpu_xf_hwvec -m light -K count (L lines: descriptor and first vertex,
--   V lines: more vertices). With G_LPIPE a vertex starts at ready_o, thus
--   up to three vertices are in the unit; else one vertex at a time.
--   G_GAP gives random gaps before a start. The results come back in order
--   and must be equal to the model bit by bit.
--   G_RST_PCT > 0: in this percentage of the objects a reset of G_RST_LEN
--   clocks comes while the vertices are in the unit. The results of these
--   vertices do not count. The next object starts G_RST_WAIT clocks after
--   the reset and must be correct (review findings XL1 to XL3: a hang or
--   incorrect colors after a short reset).
--   No done for G_TIMEOUT clocks with an open vertex is a failure.
--   Make targets: run-xf-light-seq, run-xf-light-reset-*.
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

entity tb_sgpu_xf_light_seq is
  generic (
    G_VEC      : string   := "light.txt";
    G_LIGHTS   : positive := 8;
    G_LMULS    : positive := 3;
    G_TWO_SIDE : boolean  := true;
    G_LAT      : positive := 3;
    G_SEED     : natural  := 1;
    G_OUT_DIR  : string   := ".";      -- from the Makefile, not used
    G_VALPHA   : boolean  := false;
    G_LIGHT_SPEC : boolean := false;
    G_LIGHT_FULL : boolean := false;
    G_LPIPE    : boolean  := false;
    G_LFAST    : boolean  := false;
    G_LTAIL    : boolean  := false;
    G_LQUEUE   : boolean  := false;
    G_LAHEAD   : boolean  := false;
    G_GAP      : natural  := 0;      -- random gap 0 .. G_GAP clocks before a start
    G_RST_PCT  : natural  := 0;      -- percent of the objects with a reset in the work
    G_RST_LEN  : positive := 1;
    G_RST_WAIT : natural  := 40;     -- clocks after the reset before the next descriptor
    G_TIMEOUT  : natural  := 20000
    );
end entity tb_sgpu_xf_light_seq;

architecture sim of tb_sgpu_xf_light_seq is
  signal clk   : std_logic := '0';
  signal rst   : std_logic := '0';
  signal obj   : xf_obj_t := f_xf_obj_init;
  signal start, en, busy, done, ready : std_logic := '0';
  signal n     : std_logic_vector(47 downto 0) := (others => '0');
  signal cv    : std_logic_vector(31 downto 0) := (others => '0');
  signal front, back : std_logic_vector(23 downto 0);
  signal stop  : boolean := false;
  signal dl_we   : std_logic_vector(0 to 2) := (others => '0');
  signal dl_k    : xf_u4_arr(0 to 2) := (others => (others => '0'));
  signal dl_d    : xf_w32_arr(0 to 2) := (others => (others => '0'));
  signal ext2_we : std_logic := '0';
  signal ext2_k, ext2_w : unsigned(2 downto 0) := (others => '0');
  signal ext2_d  : std_logic_vector(63 downto 0) := (others => '0');
  signal p       : std_logic_vector(95 downto 0) := (others => '0');
  type exp_arr is array (0 to 63) of std_logic_vector(47 downto 0);
  signal ex : exp_arr;
  signal wp, rp : natural := 0;
  signal flush : std_logic := '0';
  signal errors : natural := 0;
  signal idle_c : natural := 0;
begin
  clk <= not clk after 5 ns when not stop;

  dut : entity work.sgpu_xf_light
    generic map (G_LIGHTS => G_LIGHTS, G_LMULS => G_LMULS, G_TWO_SIDE => G_TWO_SIDE, G_VALPHA => G_VALPHA,
                 G_LAT => G_LAT,
                 G_LIGHT_SPEC => G_LIGHT_SPEC, G_LIGHT_FULL => G_LIGHT_FULL, G_LPIPE => G_LPIPE, G_LFAST => G_LFAST, G_LTAIL => G_LTAIL, G_LQUEUE => G_LQUEUE, G_LAHEAD => G_LAHEAD)
    port map (clk_i => clk, rst_i => rst, obj_i => obj, start_i => start, en_i => en, n_i => n, cv_i => cv,
              dl_we_i => dl_we, dl_k_i => dl_k, dl_d_i => dl_d, p_i => p,
              ext2_we_i => ext2_we, ext2_k_i => ext2_k, ext2_w_i => ext2_w, ext2_d_i => ext2_d,
              busy_o => busy, ready_o => ready, done_o => done, front_o => front, back_o => back);

  chk : process(clk)
  begin
    if rising_edge(clk) then
      if flush = '1' then
        rp <= wp;
      elsif done = '1' then
        if rp = wp then
          report "done without a vertex" severity error;
          errors <= errors + 1;
        else
          if front & back /= ex(rp mod 64) then
            errors <= errors + 1;
            if errors < 10 then
              report "vertex " & integer'image(rp) & ": front " & to_hstring(front) & " back " & to_hstring(back)
                & " expected " & to_hstring(ex(rp mod 64)) severity error;
            end if;
          end if;
          rp <= rp + 1;
        end if;
      end if;
      if done = '1' or start = '1' or rp = wp then idle_c <= 0; else idle_c <= idle_c + 1; end if;
      assert idle_c < G_TIMEOUT report "HANG: no done for " & integer'image(G_TIMEOUT) & " clocks, open " & integer'image(wp - rp) severity failure;
    end if;
  end process chk;

  stim : process
    file f      : text open read_mode is G_VEC;
    variable l  : line;
    variable c  : character;
    variable w  : std_logic_vector(31 downto 0);
    variable h4 : std_logic_vector(3 downto 0);
    variable h16 : std_logic_vector(15 downto 0);
    variable ef, eb : std_logic_vector(23 downto 0);
    variable o  : xf_obj_t;
    variable nv, nobj, nrst : natural := 0;
    variable s1 : positive := 17 + G_SEED;
    variable s2 : positive := 99;
    variable r  : real;
    variable do_rst : boolean := false;
    variable rst_at : natural;
    variable open_v : natural;
    procedure rnd(m : natural; v : out natural) is
    begin
      uniform(s1, s2, r);
      v := integer(floor(r * real(m + 1)));
      if v > m then v := m; end if;
    end procedure;
    variable g : natural;
  begin
    wait until rising_edge(clk);
    wait until rising_edge(clk);
    while not endfile(f) loop
      readline(f, l);
      if l'length = 0 or (l(l'left) /= 'L' and l(l'left) /= 'V') then
        next;
      end if;
      read(l, c);
      if c = 'L' then
        -- all results of the object before
        if do_rst then
          rnd(120, g);
          for i in 0 to g loop
            wait until rising_edge(clk);
          end loop;
          rst <= '1';
          flush <= '1';
          for i in 1 to G_RST_LEN loop
            wait until rising_edge(clk);
          end loop;
          rst <= '0';
          wait until rising_edge(clk);
          flush <= '0';
          for i in 1 to G_RST_WAIT loop
            wait until rising_edge(clk);
          end loop;
          nrst := nrst + 1;
        else
          while rp /= wp or busy = '1' loop
            wait until rising_edge(clk);
          end loop;
        end if;
        rnd(99, g);
        do_rst := g < G_RST_PCT;
        nobj := nobj + 1;
        o := f_xf_obj_init;
        for i in 0 to 63 loop
          hread(l, w);
          o := f_xf_word(o, i, w);
          if i >= 32 and i <= 55 then
            dl_we((i-32) mod 3) <= '1';
            dl_k((i-32) mod 3)  <= to_unsigned((i-32) / 3, 4);
            dl_d((i-32) mod 3)  <= w;
            wait until rising_edge(clk);
            dl_we <= (others => '0');
          end if;
        end loop;
        if G_LIGHT_SPEC then
          for i in 0 to 63 loop
            hread(l, w);
            o := f_xf_spec_word(o, i, w);
            if i >= 8 and i <= 31 then
              dl_we((i-8) mod 3) <= '1';
              dl_k((i-8) mod 3)  <= to_unsigned(8 + (i-8) / 3, 4);
              dl_d((i-8) mod 3)  <= w;
              wait until rising_edge(clk);
              dl_we <= (others => '0');
            end if;
          end loop;
        end if;
        if G_LIGHT_FULL then
          for k in 0 to 7 loop
            for b in 0 to 7 loop
              hread(l, w);
              ext2_d(31 downto 0) <= w;
              hread(l, w);
              ext2_d(63 downto 32) <= w;
              ext2_we <= '1';
              ext2_k  <= to_unsigned(k, 3);
              ext2_w  <= to_unsigned(b, 3);
              if b = 4 then
                o.full_mask(k) := w(0);
                o.spot_mask(k) := w(1);
              end if;
              wait until rising_edge(clk);
              ext2_we <= '0';
            end loop;
          end loop;
        end if;
        obj <= o;
        wait until rising_edge(clk);
      end if;
      -- the vertex: wait for the place
      if G_LPIPE then
        while ready /= '1' or (wp - rp) >= 3 loop
          wait until rising_edge(clk);
        end loop;
      else
        while rp /= wp or busy = '1' loop
          wait until rising_edge(clk);
        end loop;
      end if;
      if G_GAP > 0 then
        rnd(G_GAP, g);
        for i in 1 to g loop
          wait until rising_edge(clk);
        end loop;
      end if;
      if G_LIGHT_FULL then
        for i in 0 to 2 loop
          hread(l, w);
          p(32*i+31 downto 32*i) <= w;
        end loop;
      end if;
      if c = 'L' then
        hread(l, h4);
        en <= h4(0);
      end if;
      for i in 0 to 2 loop
        hread(l, h16);
        n(16*i+15 downto 16*i) <= h16;
      end loop;
      hread(l, w);
      cv <= w;
      read(l, c);
      read(l, c);   -- " ="
      hread(l, ef);
      hread(l, eb);
      ex(wp mod 64) <= ef & eb;
      wp <= wp + 1;
      start <= '1';
      wait until rising_edge(clk);
      start  <= '0';
      nv := nv + 1;
      wait until rising_edge(clk);
    end loop;
    while rp /= wp loop
      wait until rising_edge(clk);
    end loop;
    for i in 1 to 20 loop
      wait until rising_edge(clk);
    end loop;
    assert nv > 0 report "tb_sgpu_xf_light_seq: no vectors" severity failure;
    assert errors = 0 report "tb_sgpu_xf_light_seq: FAIL " & integer'image(errors) & " errors" severity failure;
    report "tb_sgpu_xf_light_seq: PASS (" & integer'image(nv) & " vertices, " & integer'image(nobj) & " objects, " & integer'image(nrst) & " resets)";
    stop <= true;
    wait;
  end process stim;
end architecture sim;
