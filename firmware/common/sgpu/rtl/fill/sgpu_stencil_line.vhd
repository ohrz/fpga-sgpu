-- Two-bank, one-bit stencil line storage.
-- One request addresses one word. The caller supplies depth results
-- per lane; stencil is tested first, then the supplied depth result selects
-- fail, z-fail, or pass operation. Writes commit on the request edge, so a
-- following request to the same word observes the updated bits.
-- G_EARLY_READ: the caller gives the address of the
-- request of the next clock on rd_bank_i/rd_word_i. The unit reads the RAM
-- and the valid bit one clock before the request into a register; a write of
-- the current request to the address of that read is forwarded (the read
-- register then has the written value), so the result is the same as above.
-- The write is a register and goes into the RAM one clock later; a read of
-- that clock gets the value of this register (second forward). The
-- read-modify-write of a request thus starts and ends at a register.
-- G_BITS > 1 with G_EARLY_READ: the write register
-- holds the two results of a request, for depth pass and for depth fail, and
-- the depth result as a register (depth_pass_i comes late from the Z test of
-- the caller and only goes into a flip-flop); the value of the write is the
-- select of these registers in the next clock.
-- G_BRAM (G_BITS > 1, G_EARLY_READ): the values are in a block RAM with its
-- output register. The caller gives the address two clocks before the
-- request on rd2_bank_i/rd2_word_i; the RAM read misses the writes of the
-- three requests before, they are forwarded from registers (w, f2, f3).
-- Validity with G_BRAM: each RAM word has a tag of 8 bits beside its values
-- (with 8 x 8 bits exactly the 72 bits of a RAMB36). A word is valid if its
-- tag is the number of the current line of its bank (gen); a clear only
-- counts gen. So that an old tag never fits again after 256 clears, the
-- clock after each clear (the write port is then free) gives one word of the
-- bank an old tag, in turn: each word is written at least once in G_WORDS
-- clears. This needs G_WORDS <= 240. A reset counts like a clear of both
-- banks and must be active for three clocks or more. Without G_BRAM the
-- validity is one flip flop for each word (present).
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_stencil_line is
  generic (G_WORDS : positive := 240; G_LANES : positive := 8;
           -- G_BITS > 1 (n-bit stencil): state_i holds the
           -- GL state, control_i(9) enable, control_i(10) depth-NEVER
           G_BITS : positive := 1;
           G_EARLY_READ : boolean := false;
           G_BRAM : boolean := false);
  port (
    clk_i       : in std_logic;
    rst_i       : in std_logic;
    valid_i     : in std_logic;
    bank_i      : in std_logic;
    word_i      : in unsigned;
    rd_bank_i   : in std_logic := '0';
    rd_word_i   : in unsigned(31 downto 0) := (others => '0');
    -- G_BRAM: the address of the request two clocks later
    rd2_bank_i  : in std_logic := '0';
    rd2_word_i  : in unsigned(31 downto 0) := (others => '0');
    lane_mask_i : in std_logic_vector(G_LANES-1 downto 0);
    clear_i     : in std_logic;
    clear_bank_i: in std_logic;
    clear_value_i : in std_logic := '0';
    control_i   : in std_logic_vector(10 downto 0);
    depth_pass_i: in std_logic_vector(G_LANES-1 downto 0);
    stencil_pass_o : out std_logic_vector(G_LANES-1 downto 0);
    -- G_BITS > 1: 35:33 zpass, 32:30 zfail, 29:27 sfail (0 KEEP, 1 ZERO,
    -- 2 REPLACE, 3 INCR, 4 DECR, 5 INVERT), 26:24 function (GL order
    -- NEVER .. ALWAYS), 23:16 write mask, 15:8 value mask, 7:0 reference
    state_i     : in std_logic_vector(35 downto 0) := (others => '0')
  );
end entity;

architecture rtl of sgpu_stencil_line is
  function f_bits(n : positive) return natural is
    variable b : natural := 0;
  begin
    while 2**b < n loop b := b + 1; end loop;
    return b;
  end function;
  -- The bank is the top address bit (power-of-two layout): no adder and no
  -- address mux in front of the write decode of the distributed RAM.
  constant C_AW : natural := f_bits(G_WORDS);
  constant C_BANK_WORDS : positive := 2**C_AW;
  subtype lanes_t is std_logic_vector(G_LANES-1 downto 0);
  function to_sl(b : boolean) return std_logic is
  begin
    if b then return '1'; end if;
    return '0';
  end function;
  type ram_t is array (0 to 2*C_BANK_WORDS-1) of lanes_t;
  signal mem : ram_t;
  subtype vals_t is std_logic_vector(G_BITS*G_LANES-1 downto 0);
  function f_tag(b : boolean) return natural is
  begin
    if b then return 8; end if;
    return 0;
  end function;
  constant C_TAG : natural := f_tag(G_BRAM);
  constant C_VALS : positive := G_BITS*G_LANES;
  subtype vword_t is std_logic_vector(C_TAG+C_VALS-1 downto 0);
  type vram_t is array (0 to 2*C_BANK_WORDS-1) of vword_t;
  signal vmem : vram_t := (others => (others => '0'));
  -- distributed RAM: the read data of G_EARLY_READ is a fabric register (a
  -- block RAM without its output register would put its slow output into
  -- the read-modify-write); G_BRAM: block RAM with the output register
  function f_vstyle(b : boolean) return string is
  begin
    if b then return "block"; end if;
    return "distributed";
  end function;
  attribute ram_style : string;
  attribute ram_style of mem : signal is "distributed";
  attribute ram_style of vmem : signal is f_vstyle(G_BRAM);
  signal old_vals, next_vals : vals_t;
  signal present : std_logic_vector(2*C_BANK_WORDS-1 downto 0) := (others => '0');
  signal addr : natural range 0 to 2*C_BANK_WORDS-1;
  signal old_bits, next_bits : lanes_t;
  signal default_bank : std_logic_vector(1 downto 0) := (others => '0');
  signal update : std_logic;
  -- G_EARLY_READ: the read of the next request (raddr) into registers. The
  -- write of a request is a register (w_*) and goes into the RAM one clock
  -- later. Two writes are thus not in the RAM at the read: the write of the
  -- current request (fwd1_r: the value is then w_bits/w_vals) and the
  -- pending write w_* (fwd2_r: the value is then f2_bits/f2_vals).
  signal raddr : natural range 0 to 2*C_BANK_WORDS-1;
  signal rd_bits, w_bits, f2_bits : lanes_t := (others => '0');
  signal rd_vals, w_vals, f2_vals : vals_t := (others => '0');
  signal fwd1_r, fwd2_r, w_v : std_logic := '0';
  -- the validity of the read word and the default of its bank as registers (timing: the mux of present was the
  -- synchronous reset of all read registers, -0.7 ns); the read registers take the RAM word as it is
  signal rd_pres, rd_def : std_logic := '0';
  -- G_BRAM: the number of the current line of each bank, the word that gets
  -- an old tag next, and the banks that wait for this write
  type gen_t is array (0 to 1) of unsigned(7 downto 0);
  signal gen : gen_t := (others => to_unsigned(1, 8));
  type scr_t is array (0 to 1) of unsigned(C_AW-1 downto 0);
  signal scr_word : scr_t := (others => (others => '0'));
  signal scr_pend : std_logic_vector(1 downto 0) := (others => '0');
  signal rst_r : std_logic := '0';
  signal w_addr : natural range 0 to 2*C_BANK_WORDS-1 := 0;
  -- G_BITS > 1, G_EARLY_READ: the results for depth pass (w_p) and depth
  -- fail (w_f) and the depth result (d_r) of the request of the last clock;
  -- w_vals is their select. G_BRAM: the third forward (f3) and the read of
  -- the RAM two clocks early (raddr2, rd_q in the RAM, rd_vals its output
  -- register)
  signal res_p, res_f : vals_t;
  signal w_p, w_f, f3_vals : vals_t := (others => '0');
  signal rd_q : vword_t := (others => '0');
  signal d_r : lanes_t := (others => '0');
  signal raddr2 : natural range 0 to 2*C_BANK_WORDS-1;
  signal f2_addr : natural range 0 to 2*C_BANK_WORDS-1 := 0;
  signal f2_fv, fwd3_r : std_logic := '0';
  -- the stencil test of each lane without the lane mask (G_BITS > 1)
  signal praw : lanes_t;
  attribute keep : string;
  attribute keep of praw : signal is "true";
  -- G_BRAM: rd_vals stays a fabric register (not the output register of the
  -- RAM): the read-modify-write starts beside its logic, the route from the
  -- RAM has a clock of its own
  attribute dont_touch : string;
  attribute dont_touch of rd_vals : signal is "true";
  -- the selects of old_vals drive the mux of all lanes (fanout 64, 1.3 ns of
  -- route in an earlier build): one copy for each lane
  attribute max_fanout : integer;
  attribute max_fanout of rd_pres, fwd1_r, fwd2_r, fwd3_r : signal is 8;
  -- the stencil test drives the pass and fail selects of all bits of its lane and the stencil result (fanout
  -- 18, 1.4 ns of route in an earlier build): copies
  attribute max_fanout of praw : signal is 6;
begin
  assert not G_BRAM or (G_EARLY_READ and G_BITS > 1)
    report "G_BRAM requires G_EARLY_READ and G_BITS > 1" severity failure;
  assert not G_BRAM or G_WORDS <= 240
    report "G_BRAM requires G_WORDS <= 240 (tags of 8 bits)" severity failure;
  -- Clear only validity, so the actual stencil bits can infer distributed
  -- RAM rather than reset FFs. The address is don't-care without update.
  addr <= to_integer(unsigned'(bank_i & resize(word_i, C_AW)));
  raddr <= to_integer(unsigned'(rd_bank_i & resize(rd_word_i, C_AW))) when G_EARLY_READ else 0;
  raddr2 <= to_integer(unsigned'(rd2_bank_i & resize(rd2_word_i, C_AW))) when G_BRAM else 0;
  early_g : if G_EARLY_READ generate
    process(clk_i)
      variable f1, f2, f3, p : std_logic;
    begin
      if rising_edge(clk_i) then
        -- the source of the old value: at most one of fwd1_r (the newest), fwd2_r, fwd3_r and rd_pres is 1, thus the
        -- values are an AND-OR of registers without a priority (timing round 2026-12-22)
        f1 := update and to_sl(raddr = addr);
        f2 := w_v and to_sl(raddr = w_addr);
        -- G_BRAM: the request of f2 (two clocks before the request of raddr)
        f3 := f2_fv and to_sl(raddr = f2_addr) and to_sl(G_BRAM);
        if G_BRAM then
          p := to_sl(unsigned(rd_q(rd_q'high downto rd_q'high-C_TAG+1))
                     = gen(boolean'pos(rd_bank_i = '1')));
        else
          p := present(raddr);
        end if;
        fwd1_r  <= f1;
        fwd2_r  <= f2 and not f1;
        fwd3_r  <= f3 and not f2 and not f1;
        rd_pres <= p and not f3 and not f2 and not f1;
        rd_def  <= default_bank(boolean'pos(rd_bank_i = '1'));
        if G_BITS = 1 then
          rd_bits <= mem(raddr);
          w_bits  <= next_bits;
          f2_bits <= w_bits;
        else
          if G_BRAM then
            -- read two clocks early, the RAM output register
            rd_q    <= vmem(raddr2);
            rd_vals <= rd_q(C_VALS-1 downto 0);
          else
            rd_vals <= vmem(raddr)(C_VALS-1 downto 0);
          end if;
          w_p     <= res_p;
          w_f     <= res_f;
          d_r     <= depth_pass_i;
          f2_vals <= w_vals;
          f3_vals <= f2_vals;
        end if;
        w_v    <= update;
        w_addr <= addr;
        -- G_BRAM: a clear of the bank of f2 ends its forward (its RAM word
        -- is then not present)
        f2_addr <= w_addr;
        f2_fv   <= w_v and not (clear_i and to_sl((w_addr >= C_BANK_WORDS) = (clear_bank_i = '1')));
      end if;
    end process;
    -- n bits: the value of the write is the select of the registers by the
    -- registered depth result
    w_g : if G_BITS > 1 generate
      process(all)
      begin
        for lane in lanes_t'range loop
          if d_r(lane) = '1' then
            w_vals(G_BITS*lane+G_BITS-1 downto G_BITS*lane) <= w_p(G_BITS*lane+G_BITS-1 downto G_BITS*lane);
          else
            w_vals(G_BITS*lane+G_BITS-1 downto G_BITS*lane) <= w_f(G_BITS*lane+G_BITS-1 downto G_BITS*lane);
          end if;
        end loop;
      end process;
    end generate w_g;
  end generate early_g;
  one_g : if G_BITS = 1 generate
    old_bits <= w_bits when G_EARLY_READ and fwd1_r = '1' else
                f2_bits when G_EARLY_READ and fwd2_r = '1' else
                rd_bits when G_EARLY_READ and rd_pres = '1' else
                (others => rd_def) when G_EARLY_READ else
                mem(addr) when present(addr) = '1' else (others => default_bank(boolean'pos(bank_i = '1')));
    process(all)
      variable n, pass : lanes_t;
      variable op : std_logic_vector(1 downto 0);
    begin
      n := old_bits;
      pass := (others => '1');
      for lane in lanes_t'range loop
        if control_i(9) = '1' and lane_mask_i(lane) = '1' then
          if old_bits(lane) = '0' then pass(lane) := control_i(6);
          else pass(lane) := control_i(7); end if;
          if pass(lane) = '0' then op := control_i(5 downto 4);
          elsif depth_pass_i(lane) = '0' then op := control_i(3 downto 2);
          else op := control_i(1 downto 0); end if;
          case op is
            when "01" => n(lane) := '0';
            when "10" => n(lane) := control_i(8);
            when "11" => n(lane) := not old_bits(lane);
            when others => null;
          end case;
        end if;
      end loop;
      next_bits <= n;
      stencil_pass_o <= pass;
    end process;
  end generate one_g;

  n_g : if G_BITS > 1 generate
    subtype code_t is std_logic_vector(2 downto 0);
    constant C_KEEP   : code_t := "000";
    constant C_INVERT : code_t := "001";
    constant C_SET0   : code_t := "010";
    constant C_SET1   : code_t := "011";
    constant C_INC    : code_t := "100";
    constant C_DEC    : code_t := "101";
    type codes_t is array (0 to G_BITS-1) of code_t;
    type code_arr_t is array (0 to 2) of codes_t;
    signal code : code_arr_t;                        -- stencil fail, depth fail, pass
    attribute keep of code : signal is "true";
    function f_test(fn : std_logic_vector(2 downto 0); r, v : unsigned) return std_logic is
      variable p : boolean;
    begin
      case fn is
        when "000" => p := false;
        when "001" => p := r < v;
        when "010" => p := r = v;
        when "011" => p := r <= v;
        when "100" => p := r > v;
        when "101" => p := r /= v;
        when "110" => p := r >= v;
        when others => p := true;
      end case;
      if p then return '1'; end if;
      return '0';
    end function;
  begin
    praw_g : for lane in lanes_t'range generate
      signal o, ref, vm : unsigned(G_BITS-1 downto 0);
    begin
      o   <= unsigned(old_vals(G_BITS*lane+G_BITS-1 downto G_BITS*lane));
      ref <= resize(unsigned(state_i(7 downto 0)), G_BITS);
      vm  <= resize(unsigned(state_i(15 downto 8)), G_BITS);
      -- f_test as two parallel compares and the decoded function
      praw(lane) <= f_test(state_i(26 downto 24), to_unsigned(0, 1), to_unsigned(1, 1))
                      when (ref and vm) < (o and vm) else
                    f_test(state_i(26 downto 24), to_unsigned(1, 1), to_unsigned(0, 1))
                      when (ref and vm) > (o and vm) else
                    f_test(state_i(26 downto 24), to_unsigned(0, 1), to_unsigned(0, 1));
    end generate praw_g;
    old_vals <= (w_vals and (vals_t'range => fwd1_r)) or (f2_vals and (vals_t'range => fwd2_r)) or
                (f3_vals and (vals_t'range => fwd3_r)) or (rd_vals and (vals_t'range => rd_pres)) when G_EARLY_READ else
                vmem(addr)(C_VALS-1 downto 0) when present(addr) = '1' else (others => '0');
    -- the operation and the write mask as a code for each bit, the same for all lanes (state_i is a register of the
    -- span). A result is the old value with some bits inverted: a bit with SET0, SET1 (ZERO, REPLACE) inverts by its old
    -- value, INC and DEC by the bits below. So a bit of a lane needs one LUT for each of the three operations
    -- and no result multiplexer (area round 2026-12-22).
    code_p : process(all)
      variable ref, wm : unsigned(G_BITS-1 downto 0);
    begin
      ref := resize(unsigned(state_i(7 downto 0)), G_BITS);
      wm  := resize(unsigned(state_i(23 downto 16)), G_BITS);
      for j in 0 to 2 loop
        for b in 0 to G_BITS-1 loop
          code(j)(b) <= C_KEEP;
          if wm(b) = '1' then
            case state_i(29+3*j downto 27+3*j) is
              when "001"  => code(j)(b) <= C_SET0;
              when "010"  => code(j)(b) <= C_SET0(2 downto 1) & ref(b);
              when "011"  => code(j)(b) <= C_INC;
              when "100"  => code(j)(b) <= C_DEC;
              when "101"  => code(j)(b) <= C_INVERT;
              when others => null;
            end case;
          end if;
        end loop;
      end loop;
    end process code_p;

    process(all)
      variable n, np, nf : vals_t;
      variable pass : lanes_t;
      variable o, ti, td : unsigned(G_BITS-1 downto 0);
      type inv_t is array (0 to 2) of unsigned(G_BITS-1 downto 0);
      variable inv : inv_t;
      variable en : std_logic;
      variable ip, izf : unsigned(G_BITS-1 downto 0);
    begin
      n := old_vals;
      np := old_vals;
      nf := old_vals;
      pass := (others => '1');
      for lane in lanes_t'range loop
        o := unsigned(old_vals(G_BITS*lane+G_BITS-1 downto G_BITS*lane));
        -- the bits that INCR and DECR invert (none at the maximum and at 0)
        ti := (others => to_sl(o /= (o'range => '1')));
        td := (others => to_sl(o /= 0));
        for b in 1 to G_BITS-1 loop
          ti(b) := ti(b) and to_sl(o(b-1 downto 0) = (b-1 downto 0 => '1'));
          td(b) := td(b) and to_sl(o(b-1 downto 0) = 0);
        end loop;
        -- the inverted bits of the three results (stencil fail, depth fail,
        -- pass) from the old value only; the late inputs (stencil test,
        -- depth result, lane mask) select in the last level
        for j in 0 to 2 loop
          for b in 0 to G_BITS-1 loop
            case code(j)(b) is
              when C_INVERT => inv(j)(b) := '1';
              when C_SET0   => inv(j)(b) := o(b);
              when C_SET1   => inv(j)(b) := not o(b);
              when C_INC    => inv(j)(b) := ti(b);
              when C_DEC    => inv(j)(b) := td(b);
              when others   => inv(j)(b) := '0';
            end case;
          end loop;
        end loop;
        -- the stencil test (the compare of the old value, praw) is the
        -- latest input: it selects between the two values for pass and
        -- fail. Without the test or outside of the lane mask nothing is inverted
        ip := inv(2);
        izf := inv(1);
        if praw(lane) = '0' then
          ip := inv(0);
          izf := inv(0);
        end if;
        en := control_i(9) and lane_mask_i(lane);
        if en = '1' then
          pass(lane) := praw(lane);
        end if;
        -- the results for depth pass and depth fail; depth_pass_i selects
        -- last (with G_EARLY_READ in the next clock, from registers)
        np(G_BITS*lane+G_BITS-1 downto G_BITS*lane) := std_logic_vector(o xor (ip and (o'range => en)));
        nf(G_BITS*lane+G_BITS-1 downto G_BITS*lane) := std_logic_vector(o xor (izf and (o'range => en)));
        if depth_pass_i(lane) = '1' then
          n(G_BITS*lane+G_BITS-1 downto G_BITS*lane) := np(G_BITS*lane+G_BITS-1 downto G_BITS*lane);
        else
          n(G_BITS*lane+G_BITS-1 downto G_BITS*lane) := nf(G_BITS*lane+G_BITS-1 downto G_BITS*lane);
        end if;
      end loop;
      res_p <= np;
      res_f <= nf;
      next_vals <= n;
      stencil_pass_o <= pass;
    end process;
  end generate n_g;
  update <= valid_i and control_i(9) and not clear_i and not rst_i;
  -- synthesis translate_off
  -- the read addresses of the caller: a request has the address of rd_*
  -- one clock before (G_EARLY_READ) and of rd2_* two clocks before (G_BRAM)
  chk_p : process(clk_i)
    variable ra1, ra2a, ra2b : integer := -1;
  begin
    if rising_edge(clk_i) then
      if update = '1' and G_EARLY_READ then
        assert addr = ra1
          report "stencil line: the address of the request is not rd_bank_i/rd_word_i of the clock before"
          severity failure;
        assert not G_BRAM or addr = ra2b
          report "stencil line: the address of the request is not rd2_bank_i/rd2_word_i of two clocks before"
          severity failure;
      end if;
      ra2b := ra2a;
      ra2a := raddr2;
      ra1 := raddr;
    end if;
  end process chk_p;
  -- synthesis translate_on
  tag_g : if G_BRAM generate
    process(clk_i)
      variable p : std_logic_vector(1 downto 0);
      variable a : natural range 0 to 2*C_BANK_WORDS-1;
      variable t : unsigned(7 downto 0);
      variable k : natural range 0 to 1;
    begin
      if rising_edge(clk_i) then
        p := scr_pend;
        k := boolean'pos(scr_pend(0) = '0');
        -- one write port: the write of a request, else an old tag
        if w_v = '1' then
          a := w_addr;
          t := gen(boolean'pos(w_addr >= C_BANK_WORDS));
        else
          a := to_integer(to_unsigned(k, 1) & scr_word(k));
          t := gen(k) - 1;
        end if;
        if w_v = '1' or scr_pend /= "00" then
          vmem(a) <= std_logic_vector(t) & w_vals;
        end if;
        if w_v = '0' and scr_pend /= "00" then
          p(k) := '0';
          if scr_word(k) = G_WORDS-1 then
            scr_word(k) <= (others => '0');
          else
            scr_word(k) <= scr_word(k) + 1;
          end if;
        end if;
        rst_r <= rst_i;
        for b in 0 to 1 loop
          if (rst_i = '1' and rst_r = '0')
             or (rst_i = '0' and clear_i = '1' and (clear_bank_i = '1') = (b = 1)) then
            gen(b) <= gen(b) + 1;
            p(b) := '1';
          end if;
        end loop;
        scr_pend <= p;
      end if;
    end process;
  end generate tag_g;
  present_g : if not G_BRAM generate
  process(clk_i)
  begin
    if rising_edge(clk_i) then
      if rst_i = '1' then
        present <= (others => '0');
        default_bank <= (others => '0');
      elsif clear_i = '1' then
        if clear_bank_i = '0' then
          present(C_BANK_WORDS-1 downto 0) <= (others => '0');
          default_bank(0) <= clear_value_i;
        else
          present(2*C_BANK_WORDS-1 downto C_BANK_WORDS) <= (others => '0');
          default_bank(1) <= clear_value_i;
        end if;
      elsif update = '1' then
        present(addr) <= '1';
      end if;
      -- G_EARLY_READ: the write register of the last clock (see w_v)
      if G_EARLY_READ then
        if w_v = '1' then
          if G_BITS = 1 then
            mem(w_addr) <= w_bits;
          else
            vmem(w_addr)(C_VALS-1 downto 0) <= w_vals;
          end if;
        end if;
      elsif update = '1' then
        if G_BITS = 1 then
          mem(addr) <= next_bits;
        else
          vmem(addr)(C_VALS-1 downto 0) <= next_vals;
        end if;
      end if;
    end if;
  end process;
  end generate present_g;
end architecture;
