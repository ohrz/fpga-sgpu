-------------------------------------------------------------------------------
-- Title      : Test bench of sgpu_tri_setup
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : tb_sgpu_tri_setup.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-28
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   sgpu_tri_setup between a list fetcher model and a walker model.
--   G_IN and G_EXP are unit streams (one 32-bit word for each line, 4 lines
--   for each unit, the format of the list .hex files): a sequence of lists,
--   each with an END entry. An entry has min(unit_count, G_UNITS) units.
--   G_IN is the input of the unit, G_EXP the expected output, for example
--   sw/tools/sgpu_tri_vec.c (random TRI and other entries) or a TRI list
--   and the S list of the same triangles (sw/tools/sgpu_tri_gen.c).
--   G_SLOTS (sgpu_tri_vec -c): each entry has all its units (list
--   form) and the test bench puts them into the slots of the configuration
--   G_ZBUFFER, G_GOURAUD as the list fetcher does (f_unit_slot; word 0 of
--   the other slots is C_OP_CONT with bits 23:0 = 0, except side and ym in
--   the switch slot; unit 0 has only the flags of the options, a TRI also
--   keeps Z and G). G_UNITS must be f_units(true, G_ZBUFFER, G_GOURAUD).
--   G_ZFUNC (with G_SLOTS and G_ZBUFFER; sgpu_tri_vec -c CAPS -z): the setup
--   has depth functions; unit 0 also keeps bits 23:21 (as the list fetcher
--   with G_ZFUNC), and the expected TRAP of a TRI with Z has them.
--   G_CNT (optional, from sgpu_tri_vec) has one line for each list: TRI
--   entries, dropped TRI, y0 mismatches. Without G_CNT, the test bench
--   computes the counts (dropped = input entries - output entries).
--   For each list:
--     - The fetcher model shows the entries in sequence, with random gaps
--       (G_GAP, 1/1000). The END entry stays at the head; the model checks
--       that the unit does not read it.
--     - The walker model reads the head with a random rd (G_RD, 1/1000),
--       never the END entry, and compares each entry with G_EXP.
--     - At random clocks (G_FRAME, 1/100000 for each clock, at most 3 times
--       for each list) a frame pulse in the middle of the list: o_valid_o
--       must be 0 in the next clock, and the list starts again (as the
--       fetcher does). The y0 count of the list starts one clock after
--       the pulse: y0err_o counts a result one clock after its write, also
--       a result written in the clock of the pulse.
--     - At the end: the END entry must stay at the head for some clocks,
--       then the counters are checked, then a frame pulse starts the next
--       list.
--   The test bench reports the clocks from the first read of a list to the
--   END at the output (rate, use G_GAP = 0 and G_RD = 1000).
--   G_CNT has 3 numbers for each list: TRI entries, dropped TRI, y0
--   mismatches. The report counts the entries with the reserved op POLY
--   (the polygon setup is retired): they have 1 unit and pass unchanged.
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use std.textio.all;

use work.sgpu_list_pkg.all;

entity tb_sgpu_tri_setup is
  generic (
    G_SEED    : integer  := 7;
    G_OUT_DIR : string   := ".";
    G_IN      : string   := "in.hex";
    G_EXP     : string   := "exp.hex";
    G_CNT     : string   := "";
    G_UNITS   : positive := 3;
    G_W       : positive := 1280;
    G_H       : positive := 720;
    G_DEPTH   : positive := 256;
    G_GAP     : natural  := 300;      -- input gap, 1/1000 for each clock
    G_RD      : natural  := 600;      -- rd of the walker model, 1/1000 for each clock
    G_FRAME   : natural  := 20;       -- frame in the middle of a list, 1/100000 for each clock
    G_SLOTS   : boolean  := false;
    G_ZBUFFER : boolean  := false;
    G_GOURAUD : boolean  := false;
    G_RECIP_PLANES : boolean := false;
    G_MAXU    : positive := 65536;    -- units of one list (a large frame: 262144)
    G_SETUP_FAST : boolean := false;  -- variable steps of the edge dividers
    G_STREAM  : boolean  := false;    -- sgpu_tri_setup_stream (option G_SETUP_STREAM of sgpu_core)
    G_EDGE_DIV  : positive := 4;      -- G_STREAM: edge dividers and plane dividers
    G_PLANE_DIV : positive := 6;
    G_ZFUNC   : boolean  := false;    -- depth functions: bits 23:21 of TRAP and TRI (G_SLOTS)
    G_POLY_OFFSET : boolean := false  -- polygon offset field of the Z unit (G_SLOTS; sgpu_tri_vec -c CAPS -p)
    );
end entity tb_sgpu_tri_setup;

architecture sim of tb_sgpu_tri_setup is

  constant C_T    : time := 6.667 ns;
  constant C_EW   : positive := G_UNITS * C_UNIT_BITS;
  constant C_MAXU : positive := G_MAXU;   -- units of one list

  subtype ent_t is std_logic_vector(C_EW-1 downto 0);
  type unit_arr_t is array (natural range <>) of unit_t;
  type unit_ptr_t is access unit_arr_t;
  type nat_arr_t is array (natural range <>) of natural;
  type nat_ptr_t is access nat_arr_t;

  -- one list: units, start unit and unit count of each entry
  type list_t is record
    u  : unit_ptr_t;
    s  : nat_ptr_t;
    n  : nat_ptr_t;
    ne : natural;          -- entries, with END
    nt : natural;          -- TRI entries
    np : natural;          -- entries with the reserved op POLY
  end record list_t;

  signal clk     : std_logic := '0';
  signal done    : boolean := false;
  signal rst     : std_logic := '1';
  signal frame   : std_logic := '0';
  signal i_valid : std_logic := '0';
  signal i_entry : ent_t := (others => '0');
  signal i_rd    : std_logic;
  signal o_valid : std_logic;
  signal o_entry : ent_t;
  signal o_rd    : std_logic := '0';
  signal busy    : std_logic;
  signal tri_c   : unsigned(31 downto 0);
  signal drop_c  : unsigned(31 downto 0);
  signal y0e_c   : unsigned(15 downto 0);

begin

  clk <= not clk after C_T / 2 when not done;

  dut_g : if G_STREAM generate
    setup : entity work.sgpu_tri_setup_stream
      generic map (G_UNITS => G_UNITS, G_X_BITS => 13, G_WIDTH => G_W, G_HEIGHT => G_H, G_DEPTH => G_DEPTH,
                   G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD, G_ZFUNC => G_ZFUNC,
                   G_POLY_OFFSET => G_POLY_OFFSET, G_EDGE_DIV => G_EDGE_DIV, G_PLANE_DIV => G_PLANE_DIV)
      port map (
        clk_i => clk, rst_i => rst, frame_i => frame,
        i_valid_i => i_valid, i_entry_i => i_entry, i_rd_o => i_rd,
        o_valid_o => o_valid, o_entry_o => o_entry, o_rd_i => o_rd,
        busy_o => busy, clear_i => '0', tri_o => tri_c, drop_o => drop_c, y0err_o => y0e_c);
  else generate
    setup : entity work.sgpu_tri_setup
      generic map (G_UNITS => G_UNITS, G_X_BITS => 13, G_WIDTH => G_W, G_HEIGHT => G_H, G_DEPTH => G_DEPTH,
                   G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD, G_RECIP_PLANES => G_RECIP_PLANES,
                   G_SETUP_FAST => G_SETUP_FAST, G_ZFUNC => G_ZFUNC, G_POLY_OFFSET => G_POLY_OFFSET)
      port map (
        clk_i => clk, rst_i => rst, frame_i => frame,
        i_valid_i => i_valid, i_entry_i => i_entry, i_rd_o => i_rd,
        o_valid_o => o_valid, o_entry_o => o_entry, o_rd_i => o_rd,
        busy_o => busy, clear_i => '0', tri_o => tri_c, drop_o => drop_c, y0err_o => y0e_c);
  end generate dut_g;

  stim : process
    file fi, fe, fc : text;
    variable st     : file_open_status;
    variable li, le : list_t;
    variable s1, s2 : positive := 1;
    variable r      : real;
    variable ip, op : natural;
    variable lst    : natural := 0;
    variable clks   : natural := 0;
    variable idle   : natural := 0;
    variable gap    : natural := 0;
    variable hold   : natural := 0;
    variable c_tri, c_drop, c_y0 : natural;
    variable b_tri, b_drop, b_y0 : natural;
    variable n_poly : natural := 0;
    variable t_first, t_end : natural;
    variable n_tri, n_out, n_frames, n_lists : natural := 0;
    variable sum_clk : natural := 0;
    variable l      : line;
    variable eof    : boolean;
    variable at_end : boolean;
    variable ex     : ent_t;
    variable exi    : ent_t;
    variable ip_last : integer;
    variable l_frames : natural;      -- frames in the middle of this list
    variable rebase   : boolean := false;   -- take the y0 counter again one clock after a frame

    function rnd_pm(x : real) return natural is
    begin
      return natural(floor(x * 1000.0));
    end function rnd_pm;

    -- reads one list (to the END entry) from f; eof if f has no unit
    procedure read_list(file f : text; variable ls : inout list_t; variable at_eof : out boolean) is
      variable ln  : line;
      variable w   : std_logic_vector(31 downto 0);
      variable u   : unit_t;
      variable nu  : natural := 0;
      variable cnt : natural;
      variable opc : std_logic_vector(7 downto 0);
      impure function rd_unit return boolean is
      begin
        for k in 0 to 3 loop
          if endfile(f) then
            return false;
          end if;
          readline(f, ln);
          hread(ln, w);
          u(k*32+31 downto k*32) := w;
        end loop;
        return true;
      end function rd_unit;
    begin
      ls.ne := 0;
      ls.nt := 0;
      ls.np := 0;
      at_eof := false;
      loop
        if not rd_unit then
          assert ls.ne = 0 report "list without END at the end of the file" severity failure;
          at_eof := true;
          return;
        end if;
        assert nu < C_MAXU - 8 report "list too long" severity failure;
        ls.s(ls.ne) := nu;
        ls.u(nu) := u;
        opc := u(31 downto 24);
        cnt := unit_count(u);
        if cnt > G_UNITS and not G_SLOTS then
          cnt := G_UNITS;
        end if;
        ls.n(ls.ne) := cnt;
        nu := nu + 1;
        for k in 1 to cnt - 1 loop
          assert rd_unit report "entry cut at the end of the file" severity failure;
          ls.u(nu) := u;
          nu := nu + 1;
        end loop;
        if opc = C_OP_TRI then
          ls.nt := ls.nt + 1;
        end if;
        if opc = C_OP_POLY then
          ls.np := ls.np + 1;
        end if;
        ls.ne := ls.ne + 1;
        exit when opc = C_OP_END;
      end loop;
    end procedure read_list;

    -- entry i of a list (units above its units are zero)
    procedure entry(variable ls : in list_t; i : natural; variable e : out std_logic_vector) is
      variable t  : ent_t := (others => '0');
      variable u0 : unit_t;
      variable uk : unit_t;
      variable fm : std_logic_vector(7 downto 0);
      variable si : integer;
    begin
      if not G_SLOTS then
        for k in 0 to ls.n(i) - 1 loop
          t(k*C_UNIT_BITS + C_UNIT_BITS-1 downto k*C_UNIT_BITS) := ls.u(ls.s(i) + k);
        end loop;
      else
        u0 := ls.u(ls.s(i));
        fm := (others => '0');
        fm(C_F_S - 16)    := '1';
        fm(C_F_CULL - 16) := '1';
        if G_ZBUFFER then
          fm(C_F_Z - 16)  := '1';
          fm(C_F_ZW - 16) := '1';
        end if;
        if G_GOURAUD then
          fm(C_F_G - 16) := '1';
        end if;
        if u0(31 downto 24) = C_OP_TRI then
          fm(C_F_Z - 16) := '1';
          fm(C_F_G - 16) := '1';
        end if;
        if G_ZFUNC then
          fm(7 downto 5) := "111";   -- bits 23:21, as sgpu_list_fetch with G_ZFUNC
        end if;
        t(C_UNIT_BITS-1 downto 0) := u0;
        if u0(31 downto 24) = C_OP_TRAP or u0(31 downto 24) = C_OP_TRI then
          t(23 downto 16) := u0(23 downto 16) and fm;
        end if;
        for k in 1 to ls.n(i) - 1 loop
          si := f_unit_slot(u0, k, true, G_ZBUFFER, G_GOURAUD);
          if si >= 1 then
            uk := ls.u(ls.s(i) + k);
            uk(31 downto 0) := C_OP_CONT & x"000000";
            if G_POLY_OFFSET and si = f_slot_z(true) then
              uk(23 downto 0) := ls.u(ls.s(i) + k)(23 downto 0);   -- the offset field (sgpu_list_fetch)
            end if;
            if si = C_SLOT_S then
              uk(16) := ls.u(ls.s(i) + k)(16);
              uk(12 downto 0) := ls.u(ls.s(i) + k)(12 downto 0);
            end if;
            t(si*C_UNIT_BITS + C_UNIT_BITS-1 downto si*C_UNIT_BITS) := uk;
          end if;
        end loop;
      end if;
      e := t;
    end procedure entry;

    procedure baseline is
    begin
      b_tri  := to_integer(tri_c);
      b_drop := to_integer(drop_c);
      b_y0   := to_integer(y0e_c);
    end procedure baseline;

  begin
    li.u := new unit_arr_t(0 to C_MAXU-1);
    li.s := new nat_arr_t(0 to C_MAXU-1);
    li.n := new nat_arr_t(0 to C_MAXU-1);
    le.u := new unit_arr_t(0 to C_MAXU-1);
    le.s := new nat_arr_t(0 to C_MAXU-1);
    le.n := new nat_arr_t(0 to C_MAXU-1);
    file_open(st, fi, G_IN, read_mode);
    assert st = open_ok report "cannot open " & G_IN severity failure;
    file_open(st, fe, G_EXP, read_mode);
    assert st = open_ok report "cannot open " & G_EXP severity failure;
    if G_CNT'length > 0 then
      file_open(st, fc, G_CNT, read_mode);
      assert st = open_ok report "cannot open " & G_CNT severity failure;
    end if;
    s1 := G_SEED + 1;
    wait for 10 * C_T;
    wait until rising_edge(clk);
    rst <= '0';
    wait until rising_edge(clk);
    wait for 1 ps;

    lists : loop
      read_list(fi, li, eof);
      exit lists when eof;
      read_list(fe, le, eof);
      assert not eof report "G_EXP has fewer lists than G_IN" severity failure;
      if G_CNT'length > 0 then
        readline(fc, l);
        read(l, c_tri);
        read(l, c_drop);
        read(l, c_y0);
        assert c_tri = li.nt report "G_CNT does not match G_IN" severity failure;
      else
        c_tri  := li.nt;
        c_drop := li.ne - le.ne;
        c_y0   := 0;
      end if;
      baseline;
      ip := 0;
      op := 0;
      ip_last := -1;
      l_frames := 0;
      hold := 0;
      gap := 1 + lst mod 4;
      t_first := 0;
      t_end := 0;
      clks := 0;
      idle := 0;
      run : loop
        -- drive the inputs for the next clock edge
        if gap > 0 then
          i_valid <= '0';
          gap := gap - 1;
        else
          uniform(s1, s2, r);
          i_valid <= '1' when rnd_pm(r) >= G_GAP or ip = li.ne - 1 else '0';
        end if;
        if ip /= ip_last then
          entry(li, ip, exi);
          i_entry <= exi;
          ip_last := ip;
        end if;
        uniform(s1, s2, r);
        o_rd <= '1' when o_valid = '1' and o_entry(31 downto 24) /= C_OP_END and rnd_pm(r) < G_RD else '0';
        frame <= '0';
        at_end := op = le.ne - 1 and o_valid = '1';
        if not at_end and G_FRAME > 0 and l_frames < 3 then
          uniform(s1, s2, r);
          if natural(floor(r * 100000.0)) < G_FRAME then
            frame <= '1';
          end if;
        end if;
        if at_end then
          -- the END entry is at the head; hold, then counters, then the next list
          entry(le, op, ex);
          assert o_entry = ex
            report "list " & integer'image(lst) & ": END entry is " & to_hstring(o_entry) & ", expected "
                   & to_hstring(ex) severity failure;
          if t_end = 0 then
            t_end := clks;
          end if;
          hold := hold + 1;
          if hold = 12 then
            assert busy = '0' report "busy after the END entry" severity failure;
            assert to_integer(tri_c) - b_tri = c_tri
              report "list " & integer'image(lst) & ": tri counter " & integer'image(to_integer(tri_c) - b_tri)
                     & ", expected " & integer'image(c_tri) severity failure;
            assert to_integer(drop_c) - b_drop = c_drop
              report "list " & integer'image(lst) & ": drop counter " & integer'image(to_integer(drop_c) - b_drop)
                     & ", expected " & integer'image(c_drop) severity failure;
            assert to_integer(y0e_c) - b_y0 = c_y0
              report "list " & integer'image(lst) & ": y0 counter " & integer'image(to_integer(y0e_c) - b_y0)
                     & ", expected " & integer'image(c_y0) severity failure;
            frame <= '1';
            o_rd  <= '0';
          end if;
        end if;

        wait until rising_edge(clk);
        -- the transfers at this edge
        clks := clks + 1;
        idle := idle + 1;
        if i_valid = '1' and i_rd = '1' then
          assert ip < li.ne - 1
            report "list " & integer'image(lst) & ": the unit reads the END entry" severity failure;
          if t_first = 0 then
            t_first := clks;
          end if;
          ip := ip + 1;
          idle := 0;
        end if;
        if o_valid = '1' and o_rd = '1' then
          assert op < le.ne - 1 report "test bench reads END" severity failure;
          entry(le, op, ex);
          assert o_entry = ex
            report "list " & integer'image(lst) & ": output entry " & integer'image(op) & " is "
                   & to_hstring(o_entry) & ", expected " & to_hstring(ex) severity failure;
          op := op + 1;
          n_out := n_out + 1;
          idle := 0;
        end if;
        assert idle < 100000 report "list " & integer'image(lst) & ": no progress (input entry "
          & integer'image(ip) & ", output entry " & integer'image(op) & ")" severity failure;
        wait for 1 ps;
        if rebase then
          -- one clock after a frame in the middle: y0err_o counts a result one clock after its
          -- write (y0err_n), thus a wrong y0 written at the edge of the frame counts at this edge.
          -- The other counters count at the edge of the event. No entry of the list that starts
          -- again is in the unit yet (gap).
          b_y0 := to_integer(y0e_c);
          rebase := false;
        end if;
        if frame = '1' then
          assert o_valid = '0' report "o_valid is 1 in the clock after the frame" severity failure;
          exit run when hold >= 12;
          -- frame in the middle: the list starts again
          n_frames := n_frames + 1;
          l_frames := l_frames + 1;
          baseline;
          rebase := true;
          ip := 0;
          op := 0;
          gap := 1 + n_frames mod 5;
          idle := 0;
          t_first := 0;
        end if;
      end loop run;
      n_tri := n_tri + li.nt;
      n_poly := n_poly + li.np;
      sum_clk := sum_clk + t_end - t_first;
      n_lists := n_lists + 1;
      if n_lists <= 4 or n_lists mod 500 = 0 then
        report "list " & integer'image(lst) & ": " & integer'image(li.ne) & " entries (" & integer'image(li.nt)
               & " TRI, " & integer'image(li.np) & " POLY), " & integer'image(le.ne) & " output entries, END after "
               & integer'image(t_end - t_first)
               & " clocks";
      end if;
      lst := lst + 1;
    end loop lists;

    assert n_lists > 0 report "no list" severity failure;
    read_list(fe, le, eof);
    assert eof report "G_EXP has more lists than G_IN" severity failure;
    report "tb_sgpu_tri_setup: PASS (" & integer'image(n_lists) & " lists, " & integer'image(n_tri) & " TRI, "
           & integer'image(n_poly) & " POLY, "
           & integer'image(n_out) & " output entries, " & integer'image(n_frames) & " frames in a list, "
           & integer'image(sum_clk) & " clocks from the first read to END)";
    done <= true;
    wait;
  end process stim;

end architecture sim;
