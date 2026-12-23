-- Random test of sgpu_fill_unit with sgpu_line_buffer and sgpu_zbuf against a sequential pixel
-- model: color over, Gouraud planes, Z test with all functions, Z write, Z line
-- reset, Z_FAIL count, and a check of the Z clear passes (FP1); with G_STENCIL_BITS also stencil, protected bytes and
-- logic operations. make run-fill-rand, run-fill-rand-1920, or with NVC: analyze rtl/pkg/sgpu_pkg.vhd, rtl/linebuf/sgpu_lb_ram.vhd, sgpu_line_buffer.vhd, sgpu_zbuf.vhd,
-- rtl/fill/*.vhd and this file; FP1: -gG_WIDTH=1920 -gG_LINES=6000.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

use work.sgpu_pkg.f_clog2;

entity tb_sgpu_fill_unit_rand is
  generic (
    G_SEED    : integer  := 7;
    G_OUT_DIR : string   := ".";   -- not used (the make flow gives it to each bench)
    G_FILL_W  : positive := 8;
    G_WIDTH   : positive := 64;
    G_ZBUFFER : boolean := true;
    G_GOURAUD : boolean := true;
    G_ZFWD    : boolean := true;
    G_ZFWD2   : boolean := true;
    G_ZFUNC   : boolean := true;
    G_SPLIT   : boolean := true;
    G_HOLD    : boolean := true;
    G_PP      : boolean := true;
    G_LINES   : natural := 2000;
    G_FLUSH   : boolean := false;
    G_MAXWIN  : positive := 4;
    G_ZPACK   : boolean := false;
    G_CHECK_DIV : positive := 1;
    G_BLEND_FULL : boolean := false;
    G_STENCIL_BITS : natural := 0;    -- 1, 8: also stencil, protected bytes and logic operations (random for each span)
    G_CHAIN : boolean := false;       -- in each second line a span starts at the end of the span before (one word, other lanes)
    G_LANE_HAZ : natural := 0;        -- 1: G_LANE_HAZ with the first lanes of the spans, 2: with all lanes (s_fmask_i default)
    -- G_FAST_CLEAR: after each line the pixel port reads and clears its bank, the pixels must be those of the model.
    -- In 3 of 4 lines there is a span with all pixels, mostly the first span and a clear, in some lines later or with
    -- another color, Z, planes, stencil, protected bytes or a logic operation (then it is no clear)
    G_FAST_CLEAR : boolean := false
    );
end entity tb_sgpu_fill_unit_rand;

architecture sim of tb_sgpu_fill_unit_rand is
  constant C_W     : natural := G_FILL_W;
  constant C_WIDTH : natural := G_WIDTH;
  constant C_WORDS : natural := (C_WIDTH + C_W - 1) / C_W;
  constant C_WB    : natural := f_clog2(C_WORDS);
  constant C_T     : time := 10 ns;
  constant C_PL    : boolean := G_ZBUFFER or G_GOURAUD;

  signal clk, pclk : std_logic := '0';
  signal done : boolean := false;
  signal rst : std_logic := '1';
  signal flush, lend : std_logic := '0';
  signal bank, bank_hi : std_logic := '0';
  signal s_valid : std_logic := '0';
  signal s_ready : std_logic;
  signal s_x0, s_x1 : unsigned(12 downto 0) := (others => '0');
  signal s_fm : std_logic_vector(C_W-1 downto 0) := (others => '1');
  signal s_color : std_logic_vector(31 downto 0) := (others => '0');
  signal s_full : std_logic := '0';
  signal key : std_logic_vector(24 downto 0);
  signal p_en, p_kwe : std_logic := '0';
  signal p_bank, p_kbank : std_logic_vector(1 downto 0) := "00";
  signal p_x : unsigned(12 downto 0) := (others => '0');
  signal p_q : std_logic_vector(31 downto 0);
  signal p_key : std_logic_vector(24 downto 0) := (others => '0');
  signal s_z, s_zw, s_g : std_logic := '0';
  signal s_sten : std_logic_vector(10 downto 0) := (others => '0');
  signal s_pres : std_logic_vector(3 downto 0) := (others => '0');
  signal s_logic : std_logic_vector(4 downto 0) := (others => '0');
  signal tab_we, tab_swap : std_logic := '0';
  signal tab_ix : unsigned(3 downto 0) := (others => '0');
  signal tab_d : std_logic_vector(35 downto 0) := (others => '0');
  signal s_zfunc : unsigned(2 downto 0) := (others => '0');
  signal s_p, s_dp : std_logic_vector(127 downto 0) := (others => '0');
  signal zr_bank, zw_bank, zr_bank_m : std_logic;
  signal zr_word, zw_word, zr_word_m : unsigned(C_WB-1 downto 0);
  signal zr_q, zw_d : std_logic_vector(C_W*16-1 downto 0);
  signal zw_en : std_logic_vector(C_W-1 downto 0);
  signal idle : std_logic;
  signal opaque_cnt, blend_cnt, zfail_cnt : unsigned(31 downto 0);
  signal fu_en, fu_we, fu_bank, fu_bank_hi : std_logic;
  signal fu_word : unsigned(C_WB-1 downto 0);
  signal fu_mask : std_logic_vector(C_W-1 downto 0);
  signal fu_data : std_logic_vector(C_W*32-1 downto 0);
  signal fu_read, fu_read_bank, fu_read_bank_hi : std_logic;
  signal fu_read_word : unsigned(C_WB-1 downto 0);
  signal tb_own : boolean := false;
  signal tb_en : std_logic := '0';
  signal tb_bank, tb_hi, tb_zb : std_logic := '0';
  signal tb_word : unsigned(C_WB-1 downto 0) := (others => '0');
  signal lb_en, lb_we, lb_bank, lb_hi : std_logic;
  signal lb_word : unsigned(C_WB-1 downto 0);
  signal lb_mask : std_logic_vector(C_W-1 downto 0);
  signal lb_data, lb_q : std_logic_vector(C_W*32-1 downto 0);
  signal fp_en, pp_en : std_logic_vector(2*C_W-1 downto 0);
  signal fp_we, fp_bank, fp_hi, pp_we, pp_bank, pp_hi : std_logic_vector(1 downto 0);
  signal fp_word, pp_word : unsigned(2*C_WB-1 downto 0);
  signal fp_data : std_logic_vector(2*C_W*32-1 downto 0);
  signal fp_rpar, pp_rpar : std_logic;
  signal lb_read : std_logic;

  subtype px_t is unsigned(31 downto 0);
  type line_t is array (0 to C_WIDTH-1) of px_t;
  type banks_t is array (0 to 3) of line_t;
  type zline_t is array (0 to C_WIDTH-1) of unsigned(15 downto 0);
  type pl_t is array (0 to 3) of unsigned(31 downto 0);
  type sline_t is array (0 to C_WIDTH-1) of natural range 0 to 255;
  type stab_t is array (0 to 15) of std_logic_vector(35 downto 0);

  function blend1(c, v, a : natural) return natural is
    variable r : natural;
  begin
    r := c + (2 * v * (255 - a) + 255) / 510;
    if r > 255 then return 255; end if;
    return r;
  end function;

  function over(src, dst : px_t) return px_t is
    variable a, s, d : natural;
    variable r : px_t;
  begin
    a := to_integer(src(31 downto 24));
    for k in 0 to 3 loop
      s := to_integer(src(8*k+7 downto 8*k));
      d := to_integer(dst(8*k+7 downto 8*k));
      r(8*k+7 downto 8*k) := to_unsigned(blend1(s, d, a), 8);
    end loop;
    return r;
  end function over;

  function clamp8(h : unsigned(15 downto 0)) return unsigned is
  begin
    if h(15) = '1' then return x"00"; elsif h(14 downto 8) /= 0 then return x"FF"; end if;
    return h(7 downto 0);
  end function;

  function dpass(fn : natural; s, d : unsigned(15 downto 0)) return boolean is
  begin
    case fn is
      when 1 => return s <= d;
      when 2 => return s = d;
      when 3 => return s > d;
      when 4 => return s >= d;
      when 5 => return s /= d;
      when 6 => return true;
      when others => return s < d;
    end case;
  end function;
begin
  clk  <= not clk after C_T / 2 when not done;
  pclk <= not pclk after 5.1 ns when not done;

  dut : entity work.sgpu_fill_unit
    generic map (G_FILL_W => C_W, G_MAX_WIDTH => C_WIDTH, G_X_BITS => 13,
                 G_SPLIT_COLOR => G_SPLIT, G_ZBUFFER => G_ZBUFFER, G_GOURAUD => G_GOURAUD,
                 G_ZFUNC => G_ZFUNC, G_Z_FORWARD => G_ZFWD,
                 G_Z_FORWARD_2 => G_ZFWD2, G_COLOR_HOLD => G_HOLD, G_BLEND_FULL => G_BLEND_FULL,
                 G_LANE_HAZ => G_LANE_HAZ > 0, G_STENCIL => G_STENCIL_BITS > 0,
                 G_STENCIL_BITS => maximum(G_STENCIL_BITS, 1), G_COLOR_MASK => G_STENCIL_BITS > 0,
                 G_LOGIC_OP => G_STENCIL_BITS > 0, G_FAST_CLEAR => G_FAST_CLEAR)
    port map (
      clk_i => clk, rst_i => rst, flush_i => flush, bank_i => bank, bank_hi_i => bank_hi,
      s_valid_i => s_valid, s_ready_o => s_ready, s_x0_i => s_x0, s_x1_i => s_x1,
      s_full_i => s_full, key_o => key,
      s_fmask_i => s_fm, s_stencil_i => s_sten, s_preserve_i => s_pres, s_logic_i => s_logic,
      st_tab_we_i => tab_we, st_tab_idx_i => tab_ix, st_tab_data_i => tab_d, st_tab_swap_i => tab_swap,
      s_color_i => s_color, idle_o => idle, opaque_o => opaque_cnt, blend_o => blend_cnt,
      zfail_o => zfail_cnt, clear_i => '0', lend_i => lend,
      lb_en_o => fu_en, lb_we_o => fu_we, lb_bank_o => fu_bank, lb_word_o => fu_word,
      lb_mask_o => fu_mask, lb_data_o => fu_data, lb_q_i => lb_q, lb_bank_hi_o => fu_bank_hi,
      s_z_i => s_z, s_zw_i => s_zw, s_g_i => s_g, s_zfunc_i => s_zfunc, s_p_i => s_p, s_dp_i => s_dp,
      zr_bank_o => zr_bank, zr_word_o => zr_word, zr_q_i => zr_q,
      zw_bank_o => zw_bank, zw_word_o => zw_word, zw_d_o => zw_d, zw_en_o => zw_en,
      lb_read_o => fu_read, lb_read_bank_o => fu_read_bank, lb_read_word_o => fu_read_word,
      lb_read_bank_hi_o => fu_read_bank_hi,
      pp_en_o => fp_en, pp_we_o => fp_we, pp_bank_o => fp_bank, pp_hi_o => fp_hi,
      pp_word_o => fp_word, pp_data_o => fp_data, pp_rpar_o => fp_rpar);

  pp_tb_g : for k in 0 to 1 generate
    pp_en(k*C_W+C_W-1 downto k*C_W) <= (others => tb_en) when tb_own and tb_word(0) = std_logic'val(k+2)
                                       else (others => '0') when tb_own else fp_en(k*C_W+C_W-1 downto k*C_W);
    pp_we(k)   <= '0' when tb_own else fp_we(k);
    pp_bank(k) <= tb_bank when tb_own else fp_bank(k);
    pp_hi(k)   <= tb_hi when tb_own else fp_hi(k);
    pp_word(k*C_WB+C_WB-1 downto k*C_WB) <= tb_word when tb_own else fp_word(k*C_WB+C_WB-1 downto k*C_WB);
  end generate pp_tb_g;
  pp_rpar <= tb_word(0) when tb_own else fp_rpar;

  zr_bank_m <= tb_zb when tb_own else zr_bank;
  zr_word_m <= tb_word when tb_own else zr_word;
  z_g : if G_ZBUFFER generate
    ram : entity work.sgpu_zbuf
      generic map (G_FILL_W => C_W, G_MAX_WIDTH => C_WIDTH, G_PACKED => G_ZPACK)
      port map (clk_i => clk, r_bank_i => zr_bank_m, r_word_i => zr_word_m, r_q_o => zr_q,
                w_bank_i => zw_bank, w_word_i => zw_word, w_d_i => zw_d, w_en_i => zw_en);
  else generate
    zr_q <= (others => '1');
  end generate z_g;

  lb_en   <= tb_en when tb_own else fu_en;
  lb_we   <= '0' when tb_own else fu_we;
  lb_bank <= tb_bank when tb_own else fu_bank;
  lb_hi   <= tb_hi when tb_own else fu_bank_hi;
  lb_word <= tb_word when tb_own else fu_word;
  lb_mask <= (others => '1') when tb_own else fu_mask;
  lb_data <= fu_data;
  lb_read <= '0' when tb_own else fu_read;

  lb : entity work.sgpu_line_buffer
    generic map (G_PPC => 1, G_FILL_W => C_W, G_MAX_WIDTH => C_WIDTH, G_X_BITS => 13,
                 G_SPLIT_COLOR => G_SPLIT, G_FOUR_LINES => G_SPLIT, G_PARITY_PORTS => G_PP,
                 G_FAST_CLEAR => G_FAST_CLEAR)
    port map (
      f_clk_i => clk, f_en_i => lb_en, f_we_i => lb_we, f_bank_i => lb_bank, f_word_i => lb_word,
      f_mask_i => lb_mask, f_data_i => lb_data, f_q_o => lb_q, f_bank_hi_i => lb_hi,
      p_clk_i => pclk, p_en_i => p_en, p_bank_i => p_bank(0), p_x_i => p_x, p_q_o => p_q, p_bank_hi_i => p_bank(1),
      p_key_we_i => p_kwe, p_key_bank_i => p_kbank, p_key_i => p_key,
      f_read_i => lb_read, f_read_bank_i => fu_read_bank, f_read_word_i => fu_read_word,
      f_read_bank_hi_i => fu_read_bank_hi,
      pp_en_i => pp_en, pp_we_i => pp_we, pp_bank_i => pp_bank, pp_hi_i => pp_hi, pp_word_i => pp_word,
      pp_data_i => fp_data, pp_rpar_i => pp_rpar);

  stim : process
    variable s1, s2 : positive := 1;
    variable model : banks_t := (others => (others => (others => '0')));
    variable zm : zline_t := (others => (others => '1'));
    variable zfail_m : natural := 0;
    variable sm : sline_t := (others => 0);               -- stencil line
    variable stab : stab_t := (others => (others => '0'));
    variable sten : std_logic_vector(10 downto 0) := (others => '0');
    variable pres : std_logic_vector(3 downto 0) := (others => '0');
    variable lop : std_logic_vector(4 downto 0) := (others => '0');
    variable px0, px1, pairs : natural := 0;              -- the span before; spans in its word without a common lane
    variable chain : boolean := false;
    variable clears, fulls : natural := 0;
    variable lo2, hi2 : natural;                          -- pixels of the spans of a line without its clear
    variable spans, words, zspans : natural := 0;
    variable flushed : boolean := false;
    variable any_flush : boolean := false;
    variable minx, maxx : natural;
    variable b : natural;
    variable zb_v : std_logic := '0';
    variable line_z : boolean;

    impure function rnd(n : positive) return natural is
      variable r : real;
    begin
      uniform(s1, s2, r);
      return integer(trunc(r * real(n))) mod n;
    end function rnd;

    impure function rnd32 return unsigned is
    begin
      return to_unsigned(rnd(65536), 16) & to_unsigned(rnd(65536), 16);
    end function;

    procedure tick is
    begin
      wait until rising_edge(clk);
    end procedure;

    -- the stencil unit for pixel x: test and operation (GL semantics; 1 bit: the control word has the operations)
    procedure stencil(x : natural; depth_ok : boolean; pass : out boolean) is
      variable op, o, res, ref, vm, wm, av, bv : natural;
      variable st : std_logic_vector(35 downto 0);
      variable p : boolean;
    begin
      pass := true;
      if G_STENCIL_BITS = 0 or sten(9) = '0' then return; end if;
      o := sm(x);
      if G_STENCIL_BITS = 1 then
        p := (o = 0 and sten(6) = '1') or (o = 1 and sten(7) = '1');
        if not p then op := to_integer(unsigned(sten(5 downto 4)));
        elsif not depth_ok then op := to_integer(unsigned(sten(3 downto 2)));
        else op := to_integer(unsigned(sten(1 downto 0))); end if;
        case op is
          when 1 => sm(x) := 0;
          when 2 => if sten(8) = '1' then sm(x) := 1; else sm(x) := 0; end if;
          when 3 => sm(x) := 1 - o;
          when others => null;
        end case;
      else
        st := stab(to_integer(unsigned(sten(3 downto 0))));
        ref := to_integer(unsigned(st(7 downto 0)));
        vm := to_integer(unsigned(st(15 downto 8)));
        wm := to_integer(unsigned(st(23 downto 16)));
        av := to_integer(to_unsigned(ref, 8) and to_unsigned(vm, 8));
        bv := to_integer(to_unsigned(o, 8) and to_unsigned(vm, 8));
        case to_integer(unsigned(st(26 downto 24))) is
          when 0 => p := false;
          when 1 => p := av < bv;
          when 2 => p := av = bv;
          when 3 => p := av <= bv;
          when 4 => p := av > bv;
          when 5 => p := av /= bv;
          when 6 => p := av >= bv;
          when others => p := true;
        end case;
        if not p then op := to_integer(unsigned(st(29 downto 27)));
        elsif not depth_ok then op := to_integer(unsigned(st(32 downto 30)));
        else op := to_integer(unsigned(st(35 downto 33))); end if;
        res := o;
        case op is
          when 1 => res := 0;
          when 2 => res := ref;
          when 3 => if o < 255 then res := o + 1; end if;
          when 4 => if o > 0 then res := o - 1; end if;
          when 5 => res := 255 - o;
          when others => null;
        end case;
        sm(x) := to_integer((to_unsigned(o, 8) and not to_unsigned(wm, 8)) or (to_unsigned(res, 8) and to_unsigned(wm, 8)));
      end if;
      pass := p;
    end procedure stencil;

    function logic(src, dst : px_t; op : std_logic_vector(3 downto 0)) return px_t is
      variable q : px_t;
    begin
      for b in 0 to 31 loop
        if src(b) = '1' and dst(b) = '1' then q(b) := op(0);
        elsif src(b) = '1' then q(b) := op(1);
        elsif dst(b) = '1' then q(b) := op(2);
        else q(b) := op(3); end if;
      end loop;
      return q;
    end function logic;

    procedure send(x0, x1 : natural; c : px_t; z, zw, g : boolean; fn : natural; p, dp : pl_t) is
      variable xw, n : natural;
      variable v : pl_t;
      variable depth : unsigned(15 downto 0);
      variable pass, spass : boolean;
      variable src, res : px_t;
    begin
      s_x0 <= to_unsigned(x0, 13);
      s_x1 <= to_unsigned(x1, 13);
      s_full <= '1' when x0 = 0 and x1 = C_WIDTH else '0';
      for l in 0 to C_W-1 loop
        s_fm(l) <= '1' when G_LANE_HAZ /= 1 or (x0 - x0 mod C_W + l >= x0 and x0 - x0 mod C_W + l < x1) else '0';
      end loop;
      s_color <= std_logic_vector(c);
      s_z <= '1' when z else '0';
      s_zw <= '1' when zw else '0';
      s_g <= '1' when g else '0';
      s_zfunc <= to_unsigned(fn, 3);
      s_sten <= sten;
      s_pres <= pres;
      s_logic <= lop;
      if px0 / C_W = x0 / C_W and (px1 - 1) / C_W = x0 / C_W and (px1 <= x0 or ((x1 - 1) / C_W = x0 / C_W and x1 <= px0)) then
        pairs := pairs + 1;
      end if;
      px0 := x0;
      px1 := x1;
      for k in 0 to 3 loop
        s_p(k*32+31 downto k*32) <= std_logic_vector(p(k));
        s_dp(k*32+31 downto k*32) <= std_logic_vector(dp(k));
      end loop;
      s_valid <= '1';
      loop
        tick;
        exit when s_ready = '1';
      end loop;
      s_valid <= '0';
      xw := x0 - (x0 mod C_W);
      for x in x0 to x1 - 1 loop
        n := x - xw;
        for k in 0 to 3 loop
          v(k) := p(k) + resize(dp(k) * to_unsigned(n, 32), 32);
        end loop;
        depth := v(0)(31 downto 16);
        pass := true;
        if z then
          pass := dpass(fn, depth, zm(x));
        end if;
        if sten(10) = '1' then pass := false; end if;
        stencil(x, pass, spass);
        if pass and spass then
          if z and zw then
            zm(x) := depth;
          end if;
          src := c;
          if g then
            src(23 downto 16) := clamp8(v(1)(31 downto 16));
            src(15 downto 8)  := clamp8(v(2)(31 downto 16));
            src(7 downto 0)   := clamp8(v(3)(31 downto 16));
          end if;
          if lop(4) = '1' then
            res := logic(src, model(b)(x), lop(3 downto 0));
          else
            res := over(src, model(b)(x));
          end if;
          for k in 0 to 3 loop
            if pres(k) = '0' then model(b)(x)(8*k+7 downto 8*k) := res(8*k+7 downto 8*k); end if;
          end loop;
        elsif spass and z then
          zfail_m := zfail_m + 1;
        end if;
      end loop;
      if x0 < minx then minx := x0; end if;
      if x1 > maxx then maxx := x1; end if;
      if z then line_z := true; zspans := zspans + 1; end if;
      spans := spans + 1;
    end procedure send;

    procedure wait_idle is
    begin
      tick;
      while idle = '0' loop
        tick;
      end loop;
    end procedure wait_idle;

    procedure check(bk, lo, hi : natural; chk_z : boolean; what : string) is
      variable v : px_t;
      variable zv : unsigned(15 downto 0);
      variable x : natural;
    begin
      tb_own  <= true;
      tb_bank <= '1' when bk mod 2 = 1 else '0';
      tb_hi   <= '1' when bk / 2 = 1 else '0';
      tb_zb   <= zb_v;
      for w in lo to hi + 1 loop
        if w <= hi then
          tb_en   <= '1';
          tb_word <= to_unsigned(w, C_WB);
        else
          tb_en <= '0';
        end if;
        tick;
        if w > lo then
          for l in 0 to C_W-1 loop
            x := (w-1)*C_W + l;
            if x < C_WIDTH then
              v := unsigned(lb_q(l*32+31 downto l*32));
              if bk = b then                       -- G_FAST_CLEAR: the RAM has pixel XOR key (the other banks are empty)
                v := v xor unsigned(std_logic_vector'((31 downto 24 => key(24)) & key(23 downto 0)));
              end if;
              assert v = model(bk)(x)
                report what & ": color bank " & integer'image(bk) & " pixel " & integer'image(x)
                       & " is " & to_hstring(v) & ", model " & to_hstring(model(bk)(x))
                severity failure;
              if chk_z then
                zv := unsigned(zr_q(l*16+15 downto l*16));
                assert zv = zm(x)
                  report what & ": Z pixel " & integer'image(x)
                         & " is " & to_hstring(zv) & ", model " & to_hstring(zm(x))
                  severity failure;
              end if;
            end if;
          end loop;
          words := words + 1;
        end if;
      end loop;
      tb_en  <= '0';
      tb_own <= false;
      tick;
    end procedure check;

    -- the pixel side: key of the bank (the done event), read and clear of the complete bank. The pixels lo to hi - 1
    -- are not checked
    procedure scan_out(bk, lo, hi : natural; what : string) is
      variable bv : std_logic_vector(1 downto 0);
    begin
      bv := std_logic_vector(to_unsigned(bk, 2));
      p_key <= key;
      wait until rising_edge(pclk);
      p_kwe <= '1'; p_kbank <= bv;
      wait until rising_edge(pclk);
      p_kwe <= '0'; p_kbank <= not bv; p_key <= not key;    -- only the stored key counts
      p_bank <= bv;
      for x in 0 to C_WIDTH + 1 loop
        p_en <= '1' when x < C_WIDTH else '0';
        p_x  <= to_unsigned(x mod C_WIDTH, 13);
        -- the bank changes directly after the last read, as in sgpu_pixel_engine
        if x = C_WIDTH then p_bank <= not bv; end if;
        wait until rising_edge(pclk);
        wait for 1 ns;
        if x >= 1 and x <= C_WIDTH and (x - 1 < lo or x - 1 >= hi) then
          assert unsigned(p_q) = model(bk)(x - 1)
            report what & ": pixel port, bank " & integer'image(bk) & " pixel " & integer'image(x - 1) & " is "
                   & to_hstring(p_q) & ", model " & to_hstring(model(bk)(x - 1)) severity failure;
        end if;
      end loop;
      model(bk) := (others => (others => '0'));
      tick;
    end procedure scan_out;

    variable x0, x1, len, a, typ, mode, wlo, wn, nsp, fn, dbase, fl_at, full_at : natural;
    variable c : px_t;
    variable z, zw, g : boolean;
    variable p, dp : pl_t;
    variable t : integer;
  begin
    s1 := G_SEED + 1;
    wait for 10 * C_T;
    tick;
    rst <= '0';
    tick;
    if G_STENCIL_BITS > 1 then
      for i in 0 to 15 loop
        for k in 0 to 2 loop
          stab(i)(29+3*k downto 27+3*k) := std_logic_vector(to_unsigned(rnd(6), 3));
        end loop;
        stab(i)(26 downto 24) := std_logic_vector(to_unsigned(1 + rnd(7), 3));
        stab(i)(23 downto 16) := x"FF" when rnd(2) = 0 else std_logic_vector(to_unsigned(rnd(256), 8));
        stab(i)(15 downto 8) := x"FF" when rnd(2) = 0 else std_logic_vector(to_unsigned(rnd(256), 8));
        stab(i)(7 downto 0) := std_logic_vector(to_unsigned(rnd(5), 8));
        tab_we <= '1'; tab_ix <= to_unsigned(i, 4); tab_d <= stab(i);
        tick;
      end loop;
      tab_we <= '0';
      tick;
      tab_swap <= '1'; tick; tab_swap <= '0'; tick;
    end if;

    for ln in 0 to G_LINES - 1 loop
      if G_SPLIT then b := rnd(4); else b := rnd(2); end if;
      if flushed then
        null;  -- same color bank b as the flushed line (kept below)
      end if;
      bank <= '1' when b mod 2 = 1 else '0';
      bank_hi <= '1' when b / 2 = 1 else '0';
      minx := C_WIDTH; maxx := 0;
      lo2 := C_WIDTH; hi2 := 0;
      line_z := false;
      mode := rnd(6);
      chain := G_CHAIN and rnd(2) = 0;
      wn := 1 + rnd(G_MAXWIN);
      if rnd(8) = 0 or wn > C_WORDS then wn := C_WORDS; end if;
      wlo := rnd(C_WORDS - wn + 1);
      nsp := 1 + rnd(48);
      full_at := nsp;
      if G_FAST_CLEAR and rnd(4) /= 0 then
        full_at := 0;
        if rnd(8) = 0 then full_at := rnd(nsp); end if;
      end if;
      dbase := 1000 + 100 * rnd(4);
      fl_at := nsp + 1;
      if G_FLUSH and rnd(4) = 0 then fl_at := rnd(nsp); end if;
      for i in 0 to nsp - 1 loop
        x0 := wlo * C_W + rnd(wn * C_W);
        case rnd(4) is
          when 0 => len := 1 + rnd(C_W);
          when 1 => len := 1 + rnd(2 * C_W);
          when 2 => len := 1 + rnd(3);
          when others => len := 1 + rnd(wn * C_W);
        end case;
        if chain and i > 0 and rnd(8) /= 0 then
          x0 := px1;
          len := 1 + rnd(4);
          if x0 >= (wlo + wn) * C_W or x0 >= C_WIDTH then x0 := wlo * C_W; end if;
        end if;
        x1 := x0 + len;
        if x1 > (wlo + wn) * C_W then x1 := (wlo + wn) * C_W; end if;
        if x1 > C_WIDTH then x1 := C_WIDTH; end if;
        if x0 >= x1 then x0 := x1 - 1; end if;
        typ := rnd(10);
        case mode is
          when 1 => typ := 2 + rnd(3);                 -- opaque Z only
          when 2 => typ := 6 + rnd(2);                 -- translucent only
          when 3 => if typ < 5 then typ := 2 + rnd(3); else typ := 8 + rnd(2); end if;  -- Z opaque + Z translucent
          when 4 => if typ < 5 then typ := rnd(2); else typ := 6 + rnd(2); end if;      -- direct + translucent
          when others => null;
        end case;
        if i = full_at then
          x0 := 0;
          x1 := C_WIDTH;
          if rnd(6) /= 0 then typ := 0; end if;
        end if;
        z := false; zw := false; g := false; a := 255;
        case typ is
          when 0 | 1 => null;
          when 2 | 3 | 4 => z := true; zw := rnd(4) /= 0; g := rnd(2) = 0;
          when 5 => g := true;
          when 6 | 7 => a := rnd(256); if a = 255 then a := 128; end if;
          when others => a := rnd(255); z := true; zw := rnd(2) = 0; g := rnd(2) = 0;
        end case;
        if not G_ZBUFFER then z := false; zw := false; end if;
        if not G_GOURAUD then g := false; end if;
        c := to_unsigned(a, 8) & to_unsigned(rnd(a + 1), 8) & to_unsigned(rnd(a + 1), 8) & to_unsigned(rnd(a + 1), 8);
        fn := 0;
        if G_ZFUNC then
          case rnd(4) is
            when 0 => fn := rnd(8);
            when 1 => fn := 1;
            when others => fn := 0;
          end case;
        end if;
        -- planes
        p(0) := to_unsigned(dbase + rnd(8) * 10, 16) & to_unsigned(rnd(65536), 16);
        case rnd(4) is
          when 0 => dp(0) := (others => '0');
          when 1 => dp(0) := unsigned(to_signed((rnd(9) - 4) * 65536, 32));
          when 2 => dp(0) := unsigned(to_signed(rnd(200001) - 100000, 32));
          when others => dp(0) := unsigned(to_signed((rnd(3) - 1) * 65536 * 5, 32));
        end case;
        for k in 1 to 3 loop
          p(k) := unsigned(to_signed((rnd(300) - 20) * 65536 + rnd(65536), 32));
          dp(k) := unsigned(to_signed(rnd(1000001) - 500000, 32));
        end loop;
        if rnd(64) = 0 then
          for k in 0 to 3 loop p(k) := rnd32; dp(k) := rnd32; end loop;
        end if;
        if G_STENCIL_BITS > 0 then
          sten := (others => '0');
          pres := (others => '0');
          lop  := (others => '0');
          if rnd(3) /= 0 then
            sten(8 downto 0) := std_logic_vector(to_unsigned(rnd(512), 9));
            sten(9) := '1';
          end if;
          if rnd(16) = 0 then sten(10) := '1'; end if;
          if rnd(5) = 0 then pres := std_logic_vector(to_unsigned(rnd(16), 4)); end if;
          if rnd(5) = 0 then lop := '1' & std_logic_vector(to_unsigned(rnd(16), 4)); end if;
          if i = full_at and rnd(3) /= 0 then
            sten := (others => '0');
            pres := (others => '0');
            lop  := (others => '0');
          end if;
        end if;
        send(x0, x1, c, z, zw, g, fn, p, dp);
        if i > 0 or i /= full_at then
          if x0 < lo2 then lo2 := x0; end if;
          if x1 > hi2 then hi2 := x1; end if;
        end if;
        if i = full_at then
          fulls := fulls + 1;
          wait for 1 ns;
          if i = 0 and a = 255 and not z and not g and sten(10 downto 9) = "00" and pres = "0000" and lop(4) = '0' then
            clears := clears + 1;
            assert key = '1' & std_logic_vector(c(23 downto 0)) report "no clear of the line" severity failure;
          elsif i = 0 then
            lo2 := 0;
            hi2 := C_WIDTH;
            assert key(24) = '0' report "clear of the line with a span that is no clear" severity failure;
          end if;
        end if;
        -- gap
        case rnd(8) is
          when 0 => for k in 0 to rnd(4) loop tick; end loop;
          when 1 => if rnd(4) = 0 then for k in 0 to rnd(12) loop tick; end loop; end if;
          when others => null;
        end case;
        if i = fl_at then
          for k in 1 to rnd(8) loop tick; end loop;
          flush <= '1';
          tick;
          flush <= '0';
          tick;
          assert idle = '1' report "not idle after the flush" severity failure;
          flushed := true;
          any_flush := true;
          exit;
        end if;
      end loop;

      if flushed then
        -- the line is aborted: Z line free, then an opaque span over the touched pixels (same bank)
        for k in 1 to rnd(3) loop tick; end loop;
        if G_FAST_CLEAR then
          scan_out(b, lo2, hi2, "line " & integer'image(ln) & " (flush)");   -- the clear must be there
        end if;
        lend <= '1'; tick; lend <= '0';
        zb_v := not zb_v;
        zm := (others => (others => '1'));
      sm := (others => 0);
        for k in 1 to rnd(3) loop tick; end loop;
        c := x"FF" & to_unsigned(rnd(256), 8) & to_unsigned(rnd(256), 8) & to_unsigned(rnd(256), 8);
        line_z := false;
        sten := (others => '0');
        pres := (others => '0');
        lop  := (others => '0');
        send(minx, maxx, c, false, false, false, 0, p, dp);
        flushed := false;
      end if;

      wait_idle;
      if G_CHECK_DIV > 1 then
        if rnd(G_CHECK_DIV) = 0 then
          for bk in 0 to 3 loop
            if G_SPLIT or bk < 2 then
              check(bk, 0, C_WORDS - 1, line_z and bk = b, "line " & integer'image(ln));
            end if;
          end loop;
        end if;
      elsif rnd(16) = 0 then
        check(b, 0, C_WORDS - 1, line_z and rnd(2) = 0, "line " & integer'image(ln));
      else
        check(b, minx / C_W, (maxx - 1) / C_W, line_z and rnd(2) = 0, "line " & integer'image(ln));
      end if;
      for k in 1 to rnd(3) loop tick; end loop;
      assert idle = '1' report "not idle" severity failure;
      if G_FAST_CLEAR then
        scan_out(b, 0, 0, "line " & integer'image(ln));
      end if;
      lend <= '1'; tick; lend <= '0';
      zb_v := not zb_v;
      zm := (others => (others => '1'));
      sm := (others => 0);
      for k in 1 to rnd(4) loop tick; end loop;
    end loop;

    for k in 0 to 7 loop tick; end loop;
    if not any_flush and G_ZBUFFER then
      assert to_integer(zfail_cnt) = zfail_m
        report "zfail " & integer'image(to_integer(zfail_cnt)) & " model " & integer'image(zfail_m)
        severity failure;
    end if;
    report "tb_sgpu_fill_unit_rand: PASS seed " & integer'image(G_SEED) & " spans " & integer'image(spans)
           & " zspans " & integer'image(zspans) & " words " & integer'image(words)
           & " zfail " & integer'image(zfail_m) & " opaque " & integer'image(to_integer(opaque_cnt))
           & " blend " & integer'image(to_integer(blend_cnt)) & " pairs " & integer'image(pairs)
           & " full spans " & integer'image(fulls) & " clears " & integer'image(clears);
    done <= true;
    wait;
  end process stim;

  mon : process(clk)
    alias clr_v is <<signal .tb_sgpu_fill_unit_rand.dut.clr_v : std_logic>>;
    alias clr_end is <<signal .tb_sgpu_fill_unit_rand.dut.clr_end : unsigned(C_WB-1 downto 0)>>;
    alias clr_word is <<signal .tb_sgpu_fill_unit_rand.dut.clr_word : unsigned(C_WB-1 downto 0)>>;
  begin
    -- a clear pass covers only words of the line: a dirty Z bank has at least one written word
    -- (visible with a width that is not a power of two times G_FILL_W, for example 1920 / 8)
    if rising_edge(clk) and G_ZBUFFER then
      assert not (clr_v = '1' and clr_word = 0 and clr_end >= C_WORDS)
        report "clear pass of a clear Z bank: clr_end " & integer'image(to_integer(clr_end)) & " (C_WORDS "
               & integer'image(C_WORDS) & ")" severity failure;
    end if;
  end process mon;

  -- watchdog
  wd : process
    variable last_spans : natural := 0;
  begin
    wait for 200 ms * (1 + 4 * boolean'pos(G_FAST_CLEAR));
    assert done report "timeout" severity failure;
    wait;
  end process wd;
end architecture sim;
