library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- G_WORDS, G_USED, G_CLR, G_N, G_REQ: line size, number of words that are used, one clear in G_CLR clocks, number of
-- clocks and requests (one in G_REQ clocks is a request, 0: 7 of 8). With many clears and few requests a word is read
-- again after 256 clears and more: the tags of G_BRAM must not fit again.
entity tb_sgpu_stencil_line is
  generic (G_WORDS : positive := 4; G_USED : positive := 2; G_CLR : positive := 64;
           G_N : positive := 4000; G_REQ : natural := 0;
           G_SEED : natural := 1; G_OUT_DIR : string := ".");   -- G_OUT_DIR: not used
end entity;
architecture test of tb_sgpu_stencil_line is
  signal clk : std_logic := '0';
  signal done : boolean := false;
  signal rst, valid, bank, clear, clear_bank : std_logic := '0';
  signal word : unsigned(7 downto 0) := (others => '0');
  signal lanes, depth_pass, stencil_pass : std_logic_vector(7 downto 0) := (others => '0');
  signal control : std_logic_vector(10 downto 0) := (others => '0');
  -- G_EARLY_READ against the reference (the same 8-bit requests, random,
  -- with many requests to the same word in consecutive clocks)
  signal e_valid, e_bank, e_rbank, e_clear, e_cbank : std_logic := '0';
  signal e_word, e_rword, e_rword2 : unsigned(7 downto 0) := (others => '0');
  signal e_rbank2 : std_logic := '0';
  signal e_lanes, e_depth, e_pass_ref, e_pass_dut, e_pass_bram : std_logic_vector(7 downto 0) := (others => '0');
  signal e_control : std_logic_vector(10 downto 0) := (others => '0');
  signal e_state : std_logic_vector(35 downto 0) := (others => '0');
  signal e_done : boolean := false;
  signal e1_control : std_logic_vector(10 downto 0) := (others => '0');
  signal e1_pass_ref, e1_pass_dut : std_logic_vector(7 downto 0);
begin
  clk <= not clk after 5 ns when not done;
  dut: entity work.sgpu_stencil_line
    generic map (G_WORDS => 4)
    port map (clk_i => clk, rst_i => rst, valid_i => valid, bank_i => bank,
      word_i => word, lane_mask_i => lanes, clear_i => clear, clear_bank_i => clear_bank,
      clear_value_i => '0', control_i => control, depth_pass_i => depth_pass,
      stencil_pass_o => stencil_pass);
  e_ref : entity work.sgpu_stencil_line
    generic map (G_WORDS => G_WORDS, G_BITS => 8)
    port map (clk_i => clk, rst_i => rst, valid_i => e_valid, bank_i => e_bank, word_i => e_word,
      lane_mask_i => e_lanes, clear_i => e_clear, clear_bank_i => e_cbank, control_i => e_control,
      depth_pass_i => e_depth, stencil_pass_o => e_pass_ref, state_i => e_state);
  e_dut : entity work.sgpu_stencil_line
    generic map (G_WORDS => G_WORDS, G_BITS => 8, G_EARLY_READ => true)
    port map (clk_i => clk, rst_i => rst, valid_i => e_valid, bank_i => e_bank, word_i => e_word,
      rd_bank_i => e_rbank, rd_word_i => resize(e_rword, 32),
      lane_mask_i => e_lanes, clear_i => e_clear, clear_bank_i => e_cbank, control_i => e_control,
      depth_pass_i => e_depth, stencil_pass_o => e_pass_dut, state_i => e_state);
  -- G_BRAM: block RAM read two clocks early (address of the request i+2)
  e_bram : entity work.sgpu_stencil_line
    generic map (G_WORDS => G_WORDS, G_BITS => 8, G_EARLY_READ => true, G_BRAM => true)
    port map (clk_i => clk, rst_i => rst, valid_i => e_valid, bank_i => e_bank, word_i => e_word,
      rd_bank_i => e_rbank, rd_word_i => resize(e_rword, 32),
      rd2_bank_i => e_rbank2, rd2_word_i => resize(e_rword2, 32),
      lane_mask_i => e_lanes, clear_i => e_clear, clear_bank_i => e_cbank, control_i => e_control,
      depth_pass_i => e_depth, stencil_pass_o => e_pass_bram, state_i => e_state);
  e1_ref : entity work.sgpu_stencil_line
    generic map (G_WORDS => G_WORDS)
    port map (clk_i => clk, rst_i => rst, valid_i => e_valid, bank_i => e_bank, word_i => e_word,
      lane_mask_i => e_lanes, clear_i => e_clear, clear_bank_i => e_cbank, control_i => e1_control,
      depth_pass_i => e_depth, stencil_pass_o => e1_pass_ref);
  e1_dut : entity work.sgpu_stencil_line
    generic map (G_WORDS => G_WORDS, G_EARLY_READ => true)
    port map (clk_i => clk, rst_i => rst, valid_i => e_valid, bank_i => e_bank, word_i => e_word,
      rd_bank_i => e_rbank, rd_word_i => resize(e_rword, 32),
      lane_mask_i => e_lanes, clear_i => e_clear, clear_bank_i => e_cbank, control_i => e1_control,
      depth_pass_i => e_depth, stencil_pass_o => e1_pass_dut);
  early_p : process
    constant N : natural := G_N;
    type req_t is record
      v, b, clr : std_logic;
      w : unsigned(7 downto 0);
      lanes, depth : std_logic_vector(7 downto 0);
      st : std_logic_vector(35 downto 0);
    end record;
    type reqs_t is array (0 to N+1) of req_t;
    variable q : reqs_t;
    variable lfsr : unsigned(31 downto 0) := x"1D872B41" xor to_unsigned(G_SEED, 32);
    variable fwd : natural := 0;
    impure function rnd(n : natural) return natural is
    begin
      for i in 0 to 7 loop
        lfsr := lfsr(30 downto 0) & (lfsr(31) xor lfsr(21) xor lfsr(1) xor lfsr(0));
      end loop;
      return to_integer(lfsr(15 downto 0)) mod n;
    end function;
  begin
    for i in 0 to N+1 loop
      q(i).v := '1';
      q(i).clr := '0';
      q(i).b := '0';
      if rnd(4) = 0 then q(i).b := '1'; end if;
      q(i).w := to_unsigned(rnd(G_USED), 8);          -- two words: many repeats
      q(i).lanes := std_logic_vector(to_unsigned(rnd(256), 8));
      q(i).depth := std_logic_vector(to_unsigned(rnd(256), 8));
      -- ops 0 .. 5 (KEEP .. INVERT), mostly INCR and DECR; function, masks, reference
      for j in 0 to 2 loop
        q(i).st(29+3*j downto 27+3*j) := std_logic_vector(to_unsigned(3 + rnd(2), 3));
        if rnd(3) = 0 then q(i).st(29+3*j downto 27+3*j) := std_logic_vector(to_unsigned(rnd(6), 3)); end if;
      end loop;
      q(i).st(26 downto 24) := std_logic_vector(to_unsigned(rnd(8), 3));
      q(i).st(23 downto 16) := x"FF";
      if rnd(4) = 0 then q(i).st(23 downto 16) := std_logic_vector(to_unsigned(rnd(256), 8)); end if;
      q(i).st(15 downto 8) := x"FF";
      if rnd(4) = 0 then q(i).st(15 downto 8) := std_logic_vector(to_unsigned(rnd(256), 8)); end if;
      q(i).st(7 downto 0) := std_logic_vector(to_unsigned(rnd(8), 8));
      if rnd(8) = 0 then q(i).v := '0'; end if;
      if G_REQ > 0 and rnd(maximum(G_REQ, 1)) /= 0 then q(i).v := '0'; end if;
      -- a clear only when idle: no request in its clock and the next
      if i >= 1 and i < N and rnd(G_CLR) = 0 then
        q(i).v := '0'; q(i).clr := '1';
      end if;
      if i >= 1 and q(i-1).clr = '1' then q(i).v := '0'; end if;
    end loop;
    wait until rst = '0';
    -- the read addresses of the first two requests (one and two clocks before)
    wait until rising_edge(clk);
    wait for 1 ns;
    e_rbank2 <= q(0).b; e_rword2 <= q(0).w;
    wait until rising_edge(clk);
    wait for 1 ns;
    e_rbank <= q(0).b; e_rword <= q(0).w;
    e_rbank2 <= q(1).b; e_rword2 <= q(1).w;
    for i in 0 to N-1 loop
      wait until rising_edge(clk);
      wait for 1 ns;
      e_valid <= q(i).v; e_bank <= q(i).b; e_word <= q(i).w; e_clear <= q(i).clr; e_cbank <= q(i).b;
      e_lanes <= q(i).lanes; e_depth <= q(i).depth; e_state <= q(i).st;
      e_control <= (9 => '1', others => '0');
      e1_control <= '0' & '1' & q(i).st(8 downto 0);   -- 1 bit: random tests and operations
      e_rbank <= q(i+1).b; e_rword <= q(i+1).w;
      e_rbank2 <= q(i+2).b; e_rword2 <= q(i+2).w;
      if i > 0 and q(i).v = '1' and q(i-1).v = '1' and q(i).b = q(i-1).b and q(i).w = q(i-1).w then
        fwd := fwd + 1;
      end if;
      wait for 1 ns;
      if not (e_pass_ref = e_pass_dut or e_valid = '0') then
        for k in i-3 to i loop
          report "req " & integer'image(k) & " v" & std_logic'image(q(k).v) & " clr" & std_logic'image(q(k).clr)
                 & " b" & std_logic'image(q(k).b) & " w" & integer'image(to_integer(q(k).w))
                 & " lanes " & to_hstring(q(k).lanes) & " st " & to_hstring(q(k).st);
        end loop;
        report "ref " & to_hstring(e_pass_ref) & " dut " & to_hstring(e_pass_dut);
      end if;
      assert e_pass_ref = e_pass_dut or e_valid = '0'
        report "early read: stencil result differs at request " & integer'image(i) severity failure;
      assert e_valid = '0' or << signal .tb_sgpu_stencil_line.e_ref.next_vals : std_logic_vector >> =
                              << signal .tb_sgpu_stencil_line.e_dut.next_vals : std_logic_vector >>
        report "early read: stencil write differs at request " & integer'image(i) severity failure;
      assert e_pass_ref = e_pass_bram or e_valid = '0'
        report "block RAM: stencil result differs at request " & integer'image(i) severity failure;
      assert e_valid = '0' or << signal .tb_sgpu_stencil_line.e_ref.next_vals : std_logic_vector >> =
                              << signal .tb_sgpu_stencil_line.e_bram.next_vals : std_logic_vector >>
        report "block RAM: stencil write differs at request " & integer'image(i) severity failure;
      assert e_valid = '0' or (e1_pass_ref = e1_pass_dut and
             << signal .tb_sgpu_stencil_line.e1_ref.next_bits : std_logic_vector >> =
             << signal .tb_sgpu_stencil_line.e1_dut.next_bits : std_logic_vector >>)
        report "early read (1 bit): stencil differs at request " & integer'image(i) severity failure;
    end loop;
    report "tb_sgpu_stencil_line early read PASS (" & integer'image(fwd) & " forwarded requests)" severity note;
    e_done <= true;
    wait;
  end process early_p;

  process
    procedure tick is
    begin wait until rising_edge(clk); wait for 1 ns; end procedure;
  begin
    rst <= '1'; tick; rst <= '0';
    valid <= '1'; lanes <= x"FF"; depth_pass <= x"FF";
    control <= (9 => '1', 8 => '1', 7 downto 6 => "11", 1 downto 0 => "10",
                others => '0'); tick;
    -- Both banks start at zero; REPLACE writes one in bank 0.
    control <= (9 => '1', 8 => '0', 7 downto 6 => "11", 1 downto 0 => "10",
                others => '0');
    bank <= '1'; tick;
    bank <= '0';
    control <= (9 => '1', 8 => '1', 7 downto 6 => "11", others => '0'); tick;
    assert stencil_pass = x"FF" report "replace failed" severity failure;
    -- INVERT only selected lanes; test the state through the next comparison.
    lanes <= x"05";
    control <= (9 => '1', 8 => '1', 7 downto 6 => "11", 1 downto 0 => "11",
                others => '0'); tick;
    lanes <= x"FF";
    control <= (9 => '1', 8 => '0', 7 downto 6 => "01", others => '0');
    wait for 1 ns;
    assert stencil_pass = x"05" report "partial invert failed" severity failure;
    -- A failed stencil test selects ZERO, while a passing stencil test with
    -- failed depth selects INVERT.
    lanes <= x"02"; depth_pass <= x"FF";
    control <= (9 => '1', 8 => '0', 7 downto 6 => "01", 5 downto 4 => "01",
                others => '0'); tick;
    control <= (9 => '1', 8 => '0', 7 downto 6 => "11", others => '0');
    wait for 1 ns;
    assert stencil_pass(1) = '1' report "stencil fail ZERO operation failed" severity failure;
    lanes <= x"01"; depth_pass <= x"00";
    control <= (9 => '1', 8 => '0', 7 downto 6 => "11", 3 downto 2 => "11",
                others => '0'); tick;
    control <= (9 => '1', 8 => '0', 7 downto 6 => "01", others => '0');
    wait for 1 ns;
    assert stencil_pass(0) = '0' report "depth-fail INVERT operation failed" severity failure;
    -- Clearing one bank to one changes its default without touching bank 1.
    clear <= '1'; clear_bank <= '0'; -- clear value is fixed to zero on this DUT
    tick; clear <= '0'; lanes <= x"FF";
    control <= (9 => '1', 8 => '0', 7 downto 6 => "01", others => '0');
    wait for 1 ns;
    assert stencil_pass = x"FF" report "bank clear failed" severity failure;
    bank <= '1'; wait for 1 ns;
    control <= (9 => '1', 8 => '1', 7 downto 6 => "01", others => '0');
    wait for 1 ns;
    assert stencil_pass = x"FF" report "other bank changed" severity failure;
    report "tb_sgpu_stencil_line PASS" severity note;
    wait until e_done;
    done <= true;
    wait;
  end process;
end architecture;
