-------------------------------------------------------------------------------
-- Per-light geometry terms. The caller supplies eye-space inputs, dispatches
-- one request per light/side and applies the terms to the material colors.
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity sgpu_xf_light_terms is
  generic (
    G_SPEC : boolean := false;
    G_POS  : boolean := false;
    G_SPOT : boolean := false
  );
  port (
    clk_i, rst_i      : in std_logic;
    start_i           : in std_logic;
    positional_i      : in std_logic;
    specular_i, spot_i : in std_logic;
    normal_i          : in std_logic_vector(3*47-1 downto 0);
    vertex_i, light_i : in std_logic_vector(95 downto 0); -- eye-space position or normalized L, Q16.16
    spot_direction_i  : in std_logic_vector(53 downto 0); -- normalized, Q2.16
    spot_cutoff_i     : in signed(31 downto 0);          -- cosine, Q16.16
    spot_exp_i, shininess_i : in unsigned(23 downto 0);
    k0_i, k1_i, k2_i : in unsigned(30 downto 0);
    busy_o, done_o : out std_logic;
    diffuse_o      : out unsigned(47 downto 0);
    specular_o, spot_o : out unsigned(16 downto 0);
    attenuation_o  : out unsigned(24 downto 0)
  );
end entity sgpu_xf_light_terms;

architecture rtl of sgpu_xf_light_terms is
  type state_t is (S_IDLE, S_L_START, S_L_WAIT, S_DIFFUSE, S_ATTEN_START,
                   S_H_PREP, S_H_START, S_H_WAIT, S_SPEC, S_SPOT,
                   S_DOT_MUL, S_DOT_ACC, S_DOT_RESULT, S_POW_START,
                   S_POW_WAIT, S_FINISH, S_DONE);
  type dot_kind_t is (D_DIFFUSE, D_SPEC, D_SPOT);
  type vec_t is array (0 to 2) of signed(17 downto 0);
  type wide_t is array (0 to 2) of signed(46 downto 0);
  constant C_ONE : unsigned(16 downto 0) := to_unsigned(65536, 17);
  signal st : state_t := S_IDLE;
  signal kind : dot_kind_t;
  signal dir, half_dir, spot_dir : vec_t;
  signal normal : wide_t;
  signal use_spec, use_spot : boolean;
  signal cutoff : signed(31 downto 0);
  signal shininess, spot_exp, exponent : unsigned(23 downto 0);
  signal k0, k1, k2 : unsigned(30 downto 0);
  signal norm_in : std_logic_vector(140 downto 0);
  signal norm_unit : std_logic_vector(53 downto 0);
  signal norm_length : unsigned(46 downto 0);
  signal distance : unsigned(32 downto 0);
  signal norm_start, norm_done, atten_start, atten_done, pow_start, pow_done : std_logic;
  signal attenuation : unsigned(24 downto 0);
  signal atten_valid : boolean;
  signal pow_result : unsigned(16 downto 0);
  signal pow_base : signed(31 downto 0);
  signal dot_a, dot_b : signed(46 downto 0);
  signal dot_c : signed(17 downto 0);
  signal dot_rhs : vec_t;
  signal dot_lhs : wide_t;
  signal dot_p : signed(64 downto 0);
  signal dot : signed(50 downto 0);
  signal idx : natural range 0 to 2;
begin
  busy_o <= '0' when st = S_IDLE else '1';
  done_o <= '1' when st = S_DONE else '0';
  norm_start <= '1' when st = S_L_START or st = S_H_START else '0';
  atten_start <= '1' when st = S_ATTEN_START else '0';
  pow_start <= '1' when st = S_POW_START else '0';
  dot_a <= dot_lhs(idx);

  norm_g : if G_POS or G_SPEC generate
    normalize : entity work.sgpu_xf_norm
      port map (clk_i, rst_i, norm_start, norm_in, open, norm_done, norm_unit, norm_length);
  else generate
    norm_done <= '0';
    norm_unit <= (others => '0');
    norm_length <= (others => '0');
  end generate norm_g;

  pos_g : if G_POS generate
    attenuate : entity work.sgpu_xf_atten
      port map (clk_i, rst_i, atten_start, distance, k0, k1, k2, open, atten_done, attenuation);
  else generate
    atten_done <= '0';
    attenuation <= to_unsigned(65536, attenuation'length);
  end generate pos_g;

  pow_g : if G_SPEC or G_SPOT generate
    power : entity work.sgpu_xf_pow
      port map (clk_i, rst_i, pow_start, pow_base, exponent, open, pow_done, pow_result);
  else generate
    pow_done <= '0';
    pow_result <= (others => '0');
  end generate pow_g;

  process(clk_i)
    variable v : signed(46 downto 0);
  begin
    if rising_edge(clk_i) then
      dot_b <= dot_a;
      dot_c <= dot_rhs(idx);
      dot_p <= dot_b * dot_c;
      if atten_done = '1' then
        attenuation_o <= attenuation;
        atten_valid <= true;
      end if;
      case st is
        when S_IDLE =>
          if start_i = '1' then
            use_spec <= G_SPEC and specular_i = '1';
            use_spot <= G_SPOT and spot_i = '1';
            cutoff <= spot_cutoff_i;
            shininess <= shininess_i;
            spot_exp <= spot_exp_i;
            k0 <= k0_i;
            k1 <= k1_i;
            k2 <= k2_i;
            attenuation_o <= to_unsigned(65536, attenuation_o'length);
            atten_valid <= not G_POS or positional_i = '0';
            specular_o <= (others => '0');
            spot_o <= C_ONE;
            for i in 0 to 2 loop
              normal(i) <= signed(normal_i(47*i+46 downto 47*i));
              spot_dir(i) <= signed(spot_direction_i(18*i+17 downto 18*i));
              dir(i) <= signed(light_i(32*i+17 downto 32*i));
              v := resize(signed(light_i(32*i+31 downto 32*i)), v'length)
                   - resize(signed(vertex_i(32*i+31 downto 32*i)), v'length);
              norm_in(47*i+46 downto 47*i) <= std_logic_vector(v);
            end loop;
            if G_POS and positional_i = '1' then
              st <= S_L_START;
            else
              st <= S_DIFFUSE;
            end if;
          end if;
        when S_L_START =>
          st <= S_L_WAIT;
        when S_L_WAIT =>
          if norm_done = '1' then
            for i in 0 to 2 loop
              dir(i) <= signed(norm_unit(18*i+17 downto 18*i));
            end loop;
            distance <= resize(norm_length, distance'length);
            st <= S_ATTEN_START;
          end if;
        when S_ATTEN_START =>
          st <= S_DIFFUSE;
        when S_DIFFUSE | S_SPEC | S_SPOT =>
          idx <= 0;
          dot <= (others => '0');
          dot_lhs <= normal;
          if st = S_DIFFUSE then
            dot_rhs <= dir;
            kind <= D_DIFFUSE;
          elsif st = S_SPEC then
            dot_rhs <= half_dir;
            kind <= D_SPEC;
          else
            for i in 0 to 2 loop
              dot_lhs(i) <= resize(-dir(i), 47);
            end loop;
            dot_rhs <= spot_dir;
            kind <= D_SPOT;
          end if;
          st <= S_DOT_MUL;
        when S_DOT_MUL =>
          st <= S_DOT_ACC;
        when S_DOT_ACC =>
          st <= S_DOT_RESULT;
        when S_DOT_RESULT =>
          dot <= dot + resize(shift_right(dot_p + 32768, 16), dot'length);
          if idx = 2 then
            st <= S_H_PREP;
          else
            idx <= idx + 1;
            st <= S_DOT_MUL;
          end if;
        when S_H_PREP =>
          case kind is
            when D_DIFFUSE =>
              diffuse_o <= resize(unsigned(dot), diffuse_o'length) when dot > 0 else (others => '0');
              if use_spec and dot > 0 then
                norm_in <= std_logic_vector(resize(dir(2), 47) + 65536)
                           & std_logic_vector(resize(dir(1), 47)) & std_logic_vector(resize(dir(0), 47));
                st <= S_H_START;
              elsif use_spot then
                st <= S_SPOT;
              else
                st <= S_FINISH;
              end if;
            when D_SPEC | D_SPOT =>
              if kind = D_SPOT and dot < cutoff then
                spot_o <= (others => '0');
                st <= S_FINISH;
              else
                if dot <= 0 then
                  pow_base <= (others => '0');
                elsif dot >= 65536 then
                  pow_base <= to_signed(65536, pow_base'length);
                else
                  pow_base <= resize(dot, pow_base'length);
                end if;
                exponent <= shininess when kind = D_SPEC else spot_exp;
                st <= S_POW_START;
              end if;
          end case;
        when S_H_START =>
          st <= S_H_WAIT;
        when S_H_WAIT =>
          if norm_done = '1' then
            for i in 0 to 2 loop
              half_dir(i) <= signed(norm_unit(18*i+17 downto 18*i));
            end loop;
            st <= S_SPEC;
          end if;
        when S_POW_START =>
          st <= S_POW_WAIT;
        when S_POW_WAIT =>
          if pow_done = '1' then
            if kind = D_SPEC then
              specular_o <= pow_result;
              if use_spot then
                st <= S_SPOT;
              else
                st <= S_FINISH;
              end if;
            else
              spot_o <= pow_result;
              st <= S_FINISH;
            end if;
          end if;
        when S_FINISH =>
          if atten_valid then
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
