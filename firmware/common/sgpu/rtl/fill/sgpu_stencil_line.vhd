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
  type vram_t is array (0 to 2*C_BANK_WORDS-1) of vals_t;
  signal vmem : vram_t;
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
  -- G_BRAM: rd_pres in two clocks (timing: the 512:1 mux of present was -0.50 ns in an earlier build). prg has the 8 bits
  -- of the group of raddr2. One clock later raddr selects one of them. The write and the clear of the clock
  -- between them are in w_v, w_addr and clr_r, clr_bank_r.
  signal prg : std_logic_vector(7 downto 0) := (others => '0');
  signal clr_r, clr_bank_r : std_logic := '0';
  signal w_addr : natural range 0 to 2*C_BANK_WORDS-1 := 0;
  -- G_BITS > 1, G_EARLY_READ: the results for depth pass (w_p) and depth
  -- fail (w_f) and the depth result (d_r) of the request of the last clock;
  -- w_vals is their select. G_BRAM: the third forward (f3) and the read of
  -- the RAM two clocks early (raddr2, rd_q in the RAM, rd_vals its output
  -- register)
  signal res_p, res_f : vals_t;
  signal w_p, w_f, f3_vals, rd_q : vals_t := (others => '0');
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
  -- Clear only validity, so the actual stencil bits can infer distributed
  -- RAM rather than reset FFs. The address is don't-care without update.
  addr <= to_integer(unsigned'(bank_i & resize(word_i, C_AW)));
  raddr <= to_integer(unsigned'(rd_bank_i & resize(rd_word_i, C_AW))) when G_EARLY_READ else 0;
  raddr2 <= to_integer(unsigned'(rd2_bank_i & resize(rd2_word_i, C_AW))) when G_BRAM else 0;
  early_g : if G_EARLY_READ generate
    process(clk_i)
    begin
      if rising_edge(clk_i) then
        if G_BRAM and C_AW >= 3 then
          for i in prg'range loop
            prg(i) <= present((raddr2 / 8) * 8 + i);
          end loop;
          clr_r      <= clear_i;
          clr_bank_r <= clear_bank_i;
          rd_pres <= (prg(raddr mod 8) or (w_v and to_sl(raddr = w_addr)))
                     and not (clr_r and to_sl((raddr >= C_BANK_WORDS) = (clr_bank_r = '1')));
        else
          rd_pres <= present(raddr);
        end if;
        rd_def  <= default_bank(boolean'pos(rd_bank_i = '1'));
        if G_BITS = 1 then
          rd_bits <= mem(raddr);
          w_bits  <= next_bits;
          f2_bits <= w_bits;
        else
          if G_BRAM then
            -- read two clocks early, the RAM output register
            rd_q    <= vmem(raddr2);
            rd_vals <= rd_q;
          else
            rd_vals <= vmem(raddr);
          end if;
          w_p     <= res_p;
          w_f     <= res_f;
          d_r     <= depth_pass_i;
          f2_vals <= w_vals;
          f3_vals <= f2_vals;
        end if;
        w_v    <= update;
        w_addr <= addr;
        fwd1_r <= update and to_sl(raddr = addr);
        fwd2_r <= w_v and to_sl(raddr = w_addr);
        -- G_BRAM: the request of f2 (two clocks before the request of
        -- raddr); a clear of its bank ends its forward (its RAM word is then
        -- not present)
        f2_addr <= w_addr;
        f2_fv   <= w_v and not (clear_i and to_sl((w_addr >= C_BANK_WORDS) = (clear_bank_i = '1')));
        fwd3_r  <= f2_fv and to_sl(raddr = f2_addr) and to_sl(G_BRAM);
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
    old_vals <= w_vals when G_EARLY_READ and fwd1_r = '1' else
                f2_vals when G_EARLY_READ and fwd2_r = '1' else
                f3_vals when G_BRAM and fwd3_r = '1' else
                rd_vals when G_EARLY_READ and rd_pres = '1' else
                (others => '0') when G_EARLY_READ else
                vmem(addr) when present(addr) = '1' else (others => '0');
    process(all)
      variable n, np, nf : vals_t;
      variable pass : lanes_t;
      variable op : std_logic_vector(2 downto 0);
      variable o, res : unsigned(G_BITS-1 downto 0);
      variable ref, wm : unsigned(G_BITS-1 downto 0);
      type cand_t is array (0 to 2) of unsigned(G_BITS-1 downto 0);
      variable cand : cand_t;
      variable cpass, czfail, cfail : unsigned(G_BITS-1 downto 0);
    begin
      n := old_vals;
      np := old_vals;
      nf := old_vals;
      pass := (others => '1');
      ref := resize(unsigned(state_i(7 downto 0)), G_BITS);
      wm := resize(unsigned(state_i(23 downto 16)), G_BITS);
      for lane in lanes_t'range loop
        o := unsigned(old_vals(G_BITS*lane+G_BITS-1 downto G_BITS*lane));
        -- the three results (stencil fail, depth fail, pass) from the old
        -- value and the write mask only; the late inputs (stencil test,
        -- depth result, lane mask) select in the last level
        for j in 0 to 2 loop
          op := state_i(29+3*j downto 27+3*j);
          case op is
            when "001" => res := (others => '0');
            when "010" => res := ref;
            when "011" =>
              res := o;
              if o /= (o'range => '1') then res := o + 1; end if;   -- INCR saturates
            when "100" =>
              res := o;
              if o /= 0 then res := o - 1; end if;                  -- DECR saturates
            when "101" => res := not o;
            when others => res := o;
          end case;
          cand(j) := (o and not wm) or (res and wm);
        end loop;
        -- the stencil test (the compare of the old value, praw) is the
        -- latest input: it selects between the two values for pass and
        -- fail. The lane mask (late, from the texture) selects only in the
        -- last level: without the test all candidates are the old value
        --
        cpass := cand(2);
        czfail := cand(1);
        cfail := cand(0);
        if praw(lane) = '0' then
          cpass := cfail;
          czfail := cfail;
        end if;
        if control_i(9) = '1' and lane_mask_i(lane) = '1' then
          pass(lane) := praw(lane);
        else
          cpass := o;
          czfail := o;
        end if;
        -- the results for depth pass and depth fail; depth_pass_i selects
        -- last (with G_EARLY_READ in the next clock, from registers)
        np(G_BITS*lane+G_BITS-1 downto G_BITS*lane) := std_logic_vector(cpass);
        nf(G_BITS*lane+G_BITS-1 downto G_BITS*lane) := std_logic_vector(czfail);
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
            vmem(w_addr) <= w_vals;
          end if;
        end if;
      elsif update = '1' then
        if G_BITS = 1 then
          mem(addr) <= next_bits;
        else
          vmem(addr) <= next_vals;
        end if;
      end if;
    end if;
  end process;
end architecture;
