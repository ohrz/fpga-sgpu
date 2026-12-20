-------------------------------------------------------------------------------
-- Extended vertex lighting on prepared eye-space inputs.
-- Vertex and material inputs remain stable until done. Light input is
-- read from the addressed record (one synchronous read cycle). RGB outputs are
-- straight colors; source scaling belongs to the selected render target.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.sgpu_xf_pkg.all;

entity sgpu_xf_light_extended is
  generic (
    G_LIGHTS   : positive range 1 to 8 := 8;
    G_SPEC     : boolean := false;
    G_POS      : boolean := false;
    G_SPOT     : boolean := false;
    G_TWO_SIDE : boolean := false
  );
  port (
    clk_i, rst_i      : in std_logic;
    start_i          : in std_logic;
    two_side_i       : in std_logic;
    vertex_i         : in std_logic_vector(95 downto 0);
    normal_i         : in std_logic_vector(140 downto 0);
    nlights_i        : in natural range 0 to G_LIGHTS;
    light_index_o    : out natural range 0 to G_LIGHTS-1;
    light_i          : in xf_light_eye_t;
    shininess_i      : in unsigned(23 downto 0);
    ambient_material_i, diffuse_material_i : in xf_light_rgb_t;
    global_ambient_i, emission_i : in xf_light_rgb_t;
    busy_o, done_o   : out std_logic;
    front_o, back_o : out std_logic_vector(23 downto 0)
  );
end entity sgpu_xf_light_extended;

architecture rtl of sgpu_xf_light_extended is
  type state_t is (S_IDLE, S_BASE_START, S_BASE_WAIT, S_SELECT, S_LIGHT_ADDR, S_LIGHT_LOAD, S_LIGHT_START, S_LIGHT_WAIT,
                   S_COLOR_WAIT, S_ACCUM, S_QUANTIZE, S_SAVE, S_DONE);
  type accum_t is array (0 to 2) of unsigned(63 downto 0);
  constant C_ONE : unsigned(16 downto 0) := to_unsigned(65536, 17);
  constant C_ZERO : xf_light_rgb_t := (others => '0');
  signal st : state_t := S_IDLE;
  signal index : natural range 0 to G_LIGHTS-1 := 0;
  signal light : xf_light_eye_t;
  signal normal : std_logic_vector(140 downto 0);
  signal accum, initial_color : accum_t;
  signal q : std_logic_vector(23 downto 0);
  signal side : std_logic;
  signal geom_done, geom_start, rgb_done, rgb_start : std_logic;
  signal diffuse, rgb_lambert : unsigned(47 downto 0);
  signal specular, spot, rgb_highlight, rgb_spot : unsigned(16 downto 0);
  signal attenuation, rgb_atten : unsigned(24 downto 0);
  signal rgb_ambient, rgb_diffuse, rgb_spec : xf_light_rgb_t;
  signal rgb : std_logic_vector(179 downto 0);
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';
  light_index_o <= index;
  geom_start <= '1' when st = S_LIGHT_START else '0';
  rgb_start <= '1' when st = S_BASE_START or (st = S_LIGHT_WAIT and geom_done = '1') else '0';
  rgb_ambient <= global_ambient_i when st = S_BASE_START else light.ambient;
  rgb_diffuse <= C_ZERO when st = S_BASE_START else light.diffuse;
  rgb_spec <= C_ZERO when st = S_BASE_START else light.specular_product;
  rgb_lambert <= (others => '0') when st = S_BASE_START else diffuse;
  rgb_highlight <= (others => '0') when st = S_BASE_START else specular;
  rgb_spot <= C_ONE when st = S_BASE_START else spot;
  rgb_atten <= resize(C_ONE, rgb_atten'length) when st = S_BASE_START else attenuation;

  terms : entity work.sgpu_xf_light_terms
    generic map (G_SPEC => G_SPEC, G_POS => G_POS, G_SPOT => G_SPOT)
    port map (clk_i => clk_i, rst_i => rst_i, start_i => geom_start,
              positional_i => light.positional, specular_i => light.specular, spot_i => light.spot,
              normal_i => normal, vertex_i => vertex_i, light_i => light.position_or_dir,
              spot_direction_i => light.spot_direction, spot_cutoff_i => light.cutoff,
              spot_exp_i => light.spot_exp, shininess_i => shininess_i, k0_i => light.k0, k1_i => light.k1,
              k2_i => light.k2, busy_o => open, done_o => geom_done, diffuse_o => diffuse,
              specular_o => specular, spot_o => spot, attenuation_o => attenuation);

  color : entity work.sgpu_xf_light_rgb
    port map (clk_i => clk_i, rst_i => rst_i, start_i => rgb_start, ambient_material_i => ambient_material_i,
              diffuse_material_i => diffuse_material_i, ambient_light_i => rgb_ambient,
              diffuse_light_i => rgb_diffuse, specular_product_i => rgb_spec, diffuse_i => rgb_lambert,
              specular_i => rgb_highlight, spot_i => rgb_spot, attenuation_i => rgb_atten,
              busy_o => open, done_o => rgb_done, rgb_o => rgb);

  process(clk_i)
    variable v : unsigned(24 downto 0);
  begin
    if rising_edge(clk_i) then
      case st is
        when S_IDLE =>
          if start_i = '1' then
            side <= '0';
            index <= 0;
            normal <= normal_i;
            st <= S_BASE_START;
          end if;
        when S_BASE_START =>
          st <= S_BASE_WAIT;
        when S_BASE_WAIT =>
          if rgb_done = '1' then
            for k in 0 to 2 loop
              accum(k) <= resize(unsigned(rgb(60*k+59 downto 60*k)), 64)
                          + resize(unsigned(emission_i(17*k+16 downto 17*k)), 64);
            end loop;
            st <= S_SELECT;
          end if;
        when S_SELECT =>
          initial_color <= accum;
          if nlights_i = 0 then
            st <= S_QUANTIZE;
          else
            st <= S_LIGHT_ADDR;
          end if;
        when S_LIGHT_ADDR =>
          st <= S_LIGHT_LOAD;
        when S_LIGHT_LOAD =>
          light <= light_i;
          st <= S_LIGHT_START;
        when S_LIGHT_START =>
          st <= S_LIGHT_WAIT;
        when S_LIGHT_WAIT =>
          if geom_done = '1' then
            st <= S_COLOR_WAIT;
          end if;
        when S_COLOR_WAIT =>
          if rgb_done = '1' then
            st <= S_ACCUM;
          end if;
        when S_ACCUM =>
          for k in 0 to 2 loop
            accum(k) <= accum(k) + resize(unsigned(rgb(60*k+59 downto 60*k)), 64);
          end loop;
          if index + 1 = nlights_i then
            st <= S_QUANTIZE;
          else
            index <= index + 1;
            st <= S_LIGHT_ADDR;
          end if;
        when S_QUANTIZE =>
          for k in 0 to 2 loop
            if accum(k) >= 65536 then
              q(23-8*k downto 16-8*k) <= x"FF";
            else
              v := unsigned(accum(k)(15 downto 0)) * to_unsigned(255, 9) + 32768;
              q(23-8*k downto 16-8*k) <= std_logic_vector(v(23 downto 16));
            end if;
          end loop;
          st <= S_SAVE;
        when S_SAVE =>
          if side = '0' then
            front_o <= q;
            if G_TWO_SIDE and two_side_i = '1' and nlights_i /= 0 then
              for k in 0 to 2 loop
                normal(47*k+46 downto 47*k) <= std_logic_vector(-signed(normal(47*k+46 downto 47*k)));
              end loop;
              side <= '1';
              index <= 0;
              accum <= initial_color;
              st <= S_LIGHT_ADDR;
            else
              back_o <= q;
              st <= S_DONE;
            end if;
          else
            back_o <= q;
            st <= S_DONE;
          end if;
        when S_DONE =>
          st <= S_IDLE;
      end case;
      if rst_i = '1' then
        st <= S_IDLE;
      end if;
    end if;
  end process;
end architecture rtl;
