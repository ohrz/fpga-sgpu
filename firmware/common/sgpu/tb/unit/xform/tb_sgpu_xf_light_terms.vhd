library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.sgpu_xf_pkg.all;

entity tb_sgpu_xf_light_terms is
end entity tb_sgpu_xf_light_terms;

architecture sim of tb_sgpu_xf_light_terms is
  signal clk : std_logic := '0';
  signal start, busy, done : std_logic := '0';
  signal positional, specular, spot : std_logic := '0';
  signal normal : std_logic_vector(140 downto 0);
  signal light : std_logic_vector(95 downto 0);
  signal spot_dir : std_logic_vector(53 downto 0);
  signal shininess, spot_exp : unsigned(23 downto 0);
  signal diffuse : unsigned(47 downto 0);
  signal spec_result, spot_result : unsigned(16 downto 0);
  signal attenuation : unsigned(24 downto 0);
  signal rgb_done : std_logic;
  signal rgb : std_logic_vector(179 downto 0);
  constant C_ONE : natural := 65536;
  signal ext_start, ext_done : std_logic := '0';
  signal front, back : std_logic_vector(23 downto 0);
  signal light_index : natural range 0 to 1;
  signal ext_light : xf_light_eye_t;
  signal eye_start, eye_done, eye_overflow : std_logic := '0';
  signal eye_vertex : std_logic_vector(95 downto 0);
  signal eye_normal : std_logic_vector(140 downto 0);

  function xyz(x, y, z : integer; width : positive) return std_logic_vector is
  begin
    if width = 17 then
      return std_logic_vector(to_unsigned(z, width)) & std_logic_vector(to_unsigned(y, width))
             & std_logic_vector(to_unsigned(x, width));
    end if;
    return std_logic_vector(to_signed(z, width)) & std_logic_vector(to_signed(y, width))
           & std_logic_vector(to_signed(x, width));
  end function xyz;

  function m16(a, b : natural) return natural is
  begin
    return to_integer(shift_right(to_unsigned(a, 32) * to_unsigned(b, 32) + 32768, 16));
  end function m16;

  function directional(z, r, g, b : integer) return xf_light_eye_t is
  begin
    return (position_or_dir => xyz(0, 0, z, 32), spot_direction => (others => '0'),
            cutoff => (others => '0'), spot_exp => (others => '0'),
            k0 => (others => '0'), k1 => (others => '0'), k2 => (others => '0'),
            ambient => (others => '0'), diffuse => xyz(r, g, b, 17), specular_product => (others => '0'),
            positional => '0', specular => '0', spot => '0');
  end function directional;
  constant C_LIGHTS : xf_light_eye_arr(0 to 1) :=
    (directional(C_ONE, C_ONE, 0, 0), directional(-C_ONE, 0, 0, 32768));
  constant C_NZ : std_logic_vector(140 downto 0) := xyz(0, 0, C_ONE, 47);
  constant C_MV : xf_s32_arr(0 to 11) :=
    (0 => to_signed(2*C_ONE, 32), 3 => to_signed(C_ONE, 32), 5 => to_signed(C_ONE, 32),
     7 => to_signed(-3*C_ONE, 32), 10 => to_signed(4*C_ONE, 32), others => (others => '0'));
  constant C_NMAT : xf_s32_arr(0 to 8) :=
    (0 => to_signed(C_ONE/2, 32), 4 => to_signed(C_ONE, 32), 8 => to_signed(C_ONE/4, 32),
     others => (others => '0'));
begin
  clk <= not clk after 3.333 ns;
  dut : entity work.sgpu_xf_light_terms
    generic map (G_SPEC => true, G_POS => true, G_SPOT => true)
    port map (clk, '0', start, positional, specular, spot, normal, (95 downto 0 => '0'), light,
              spot_dir, to_signed(32768, 32), spot_exp, shininess, to_unsigned(65536, 31),
              to_unsigned(32768, 31), to_unsigned(16384, 31), busy, done, diffuse, spec_result,
              spot_result, attenuation);

  color : entity work.sgpu_xf_light_rgb
    port map (clk, '0', done, xyz(C_ONE, C_ONE, C_ONE, 17), xyz(32768, 16384, C_ONE, 17),
              xyz(8192, 8192, 8192, 17), xyz(C_ONE, C_ONE, C_ONE, 17), xyz(16384, 32768, 0, 17),
              diffuse, spec_result, spot_result, attenuation, open, rgb_done, rgb);

  extended : entity work.sgpu_xf_light_extended
    generic map (G_LIGHTS => 2, G_SPEC => true, G_POS => true, G_SPOT => true, G_TWO_SIDE => true)
    port map (clk, '0', ext_start, '1', eye_vertex, eye_normal, 2, light_index, ext_light, to_unsigned(0, 24),
              xyz(C_ONE, C_ONE, C_ONE, 17), xyz(C_ONE, C_ONE, C_ONE, 17), xyz(8192, 8192, 8192, 17),
              xyz(4096, 0, 0, 17), open, ext_done, front, back);
  ext_light <= C_LIGHTS(light_index) when rising_edge(clk);

  eye : entity work.sgpu_xf_light_eye
    port map (clk, '0', eye_start, '1', C_MV, C_NMAT,
              (to_signed(C_ONE, 32), to_signed(2*C_ONE, 32), to_signed(-C_ONE, 32)),
              (to_signed(0, 32), to_signed(0, 32), to_signed(C_ONE, 32)),
              open, eye_done, eye_overflow, eye_vertex, eye_normal);

  stim : process
    procedure run(tag : string; p, s, t : std_logic;
                  n, l, sd : std_logic_vector; sh, se, nd, sp, st, atn : natural) is
      type channels_t is array (0 to 2) of natural;
      constant dm : channels_t := (32768, 16384, C_ONE);
      constant sm : channels_t := (16384, 32768, 0);
      variable expected : natural;
    begin
      wait until falling_edge(clk);
      assert busy = '0' severity failure;
      positional <= p;
      specular <= s;
      spot <= t;
      normal <= n;
      light <= l;
      spot_dir <= sd;
      shininess <= to_unsigned(sh, shininess'length);
      spot_exp <= to_unsigned(se, spot_exp'length);
      start <= '1';
      wait until falling_edge(clk);
      start <= '0';
      for i in 1 to 550 loop
        exit when done = '1';
        wait until falling_edge(clk);
      end loop;
      assert done = '1' and diffuse = nd and spec_result = sp and spot_result = st and attenuation = atn
        report tag & ": got diffuse " & integer'image(to_integer(diffuse))
          & ", specular " & integer'image(to_integer(spec_result)) & ", spot " & integer'image(to_integer(spot_result))
          & ", attenuation " & integer'image(to_integer(attenuation))
        severity failure;
      for i in 1 to 75 loop
        exit when rgb_done = '1';
        wait until falling_edge(clk);
      end loop;
      assert rgb_done = '1' report "light RGB timeout" severity failure;
      for k in 0 to 2 loop
        expected := m16(m16(atn, st), 8192 + m16(nd, dm(k)) + m16(sp, sm(k)));
        assert unsigned(rgb(60*k+59 downto 60*k)) = expected
          report tag & ": light RGB mismatch" severity failure;
      end loop;
    end procedure run;
    constant C_NEG_Z : std_logic_vector(53 downto 0) := xyz(0, 0, -C_ONE, 18);
  begin
    run("directional", '0', '1', '0', C_NZ, xyz(0, 0, C_ONE, 32), C_NEG_Z, 31*C_ONE, 0,
        C_ONE, C_ONE, C_ONE, C_ONE);
    run("back-facing", '0', '1', '0', C_NZ, xyz(0, 0, -C_ONE, 32), C_NEG_Z, 0, 0,
        0, 0, C_ONE, C_ONE);
    run("attenuated spotlight", '1', '1', '1', C_NZ, xyz(0, 0, 2*C_ONE, 32), C_NEG_Z, 20*C_ONE, 5*C_ONE,
        C_ONE, C_ONE, C_ONE, 21845);
    run("outside cone", '1', '0', '1', C_NZ, xyz(0, 0, 2*C_ONE, 32), xyz(0, 0, C_ONE, 18), 0, 0,
        C_ONE, 0, 0, 21845);
    run("spot cutoff equality", '0', '0', '1', C_NZ, xyz(0, 0, C_ONE, 32), xyz(56756, 0, -32768, 18),
        0, 2*C_ONE, C_ONE, 0, 16384, C_ONE);
    run("non-axis positional", '1', '1', '0', xyz(C_ONE, 0, 0, 47), xyz(3*C_ONE, 4*C_ONE, 0, 32),
        C_NEG_Z, 0, 0, 39322, C_ONE, C_ONE, 6722);
    wait until falling_edge(clk);
    eye_start <= '1';
    wait until falling_edge(clk);
    eye_start <= '0';
    for i in 1 to 250 loop
      exit when eye_done = '1';
      wait until falling_edge(clk);
    end loop;
    assert eye_done = '1' and eye_overflow = '0' and eye_normal = C_NZ
           and eye_vertex = xyz(3*C_ONE, -C_ONE, -4*C_ONE, 32)
      report "affine eye-space light preparation mismatch" severity failure;
    ext_start <= '1';
    wait until falling_edge(clk);
    ext_start <= '0';
    for i in 1 to 900 loop
      exit when ext_done = '1';
      wait until falling_edge(clk);
    end loop;
    assert ext_done = '1' and front = x"FF2020" and back = x"30209F"
      report "two-sided accumulation: front " & to_hstring(front) & ", back " & to_hstring(back)
      severity failure;
    report "tb_sgpu_xf_light_terms: PASS";
    std.env.finish;
    wait;
  end process stim;
end architecture sim;
