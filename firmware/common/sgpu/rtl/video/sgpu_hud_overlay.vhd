library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- Diagnostic overlay after the SGPU rasterizer, one pixel per video clock.
-- Two 384 x 80 masks, 16 pixels per 32-bit word, least-significant pixel first.
entity sgpu_hud_overlay is
  port (
    core_clk_i, core_rst_i : in std_logic;
    wr_i                   : in std_logic;
    addr_i                 : in std_logic_vector(11 downto 0);
    data_i                 : in std_logic_vector(31 downto 0);
    busy_o                 : out std_logic;
    vid_clk_i, vid_rst_i   : in std_logic;
    de_i, hs_i, vs_i        : in std_logic;
    rgb_i                  : in std_logic_vector(23 downto 0);
    de_o, hs_o, vs_o        : out std_logic;
    rgb_o                  : out std_logic_vector(23 downto 0)
  );
end entity;

architecture rtl of sgpu_hud_overlay is
  constant C_WORDS : natural := 1920;
  type mask_ram_t is array (0 to 4095) of std_logic_vector(31 downto 0);
  signal mask_ram : mask_ram_t;
  signal cursor : natural range 0 to C_WORDS := 0;
  signal mw_v : std_logic := '0';                     -- write of a mask word (registered)
  signal mw_addr : natural range 0 to 4095 := 0;
  signal mw_data : std_logic_vector(31 downto 0) := (others => '0');
  signal origin : std_logic_vector(25 downto 0) := (others => '0');
  signal enable, request, ack : std_logic := '0';
  signal ack_sync, req_sync : std_logic_vector(1 downto 0) := "00";
  signal reset_sync : std_logic_vector(1 downto 0) := "11";
  attribute ASYNC_REG : string;
  attribute ASYNC_REG of ack_sync, req_sync, reset_sync : signal is "TRUE";
  signal px, py, ox, oy : unsigned(12 downto 0) := (others => '0');
  signal de, hs, vs, sof, visible, enabled : std_logic := '0';
  signal rgb, rgb_d : std_logic_vector(23 downto 0);
  signal side_d : std_logic_vector(2 downto 0);
  signal word_d : std_logic_vector(31 downto 0);
  signal lane : natural range 0 to 15;
  signal mask_valid : std_logic := '0';
  signal rx, ry : unsigned(13 downto 0);
  signal bank, draw : std_logic;
  signal rgb_q : std_logic_vector(23 downto 0);
  signal side_q : std_logic_vector(2 downto 0);
  signal word_q : std_logic_vector(31 downto 0);
  signal lane_q : natural range 0 to 15;
  signal mask_valid_q : std_logic := '0';
  signal code : std_logic_vector(1 downto 0);
begin
  busy_o <= request xor ack_sync(1);
  process(core_clk_i)
  begin
    if rising_edge(core_clk_i) then
      ack_sync <= ack_sync(0) & ack;
      if core_rst_i = '1' then
        cursor <= 0;
        origin <= (others => '0');
        enable <= '0';
        request <= '0';
        ack_sync <= "00";
      elsif wr_i = '1' and busy_o = '0' then
        case addr_i is
          when x"280" =>
            if data_i(1) = '1' then
              enable <= data_i(0);
              request <= not request;
            end if;
          when x"284" => origin <= data_i(28 downto 16) & data_i(12 downto 0);
          when x"288" =>
            if unsigned(data_i(10 downto 0)) < C_WORDS then
              cursor <= to_integer(unsigned(data_i(10 downto 0)));
            else
              cursor <= C_WORDS;
            end if;
          when x"28C" =>
            if cursor < C_WORDS then
              cursor <= cursor + 1;
            end if;
          when others => null;
        end case;
      end if;
    end if;
  end process;

  -- The write of a mask word goes through a register (one clock later): the AXI write and its
  -- address decode then do not drive the block RAM directly. The next AXI write (also a change of
  -- request) comes several clocks later.
  write_mask : process(core_clk_i)
    variable address : natural range 0 to 4095;
  begin
    if rising_edge(core_clk_i) then
      mw_v <= '0';
      if core_rst_i = '0' and wr_i = '1' and busy_o = '0' and addr_i = x"28C" and cursor < C_WORDS then
        address := cursor;
        if request = '0' then
          address := address + 2048;
        end if;
        mw_v    <= '1';
        mw_addr <= address;
        mw_data <= data_i;
      end if;
      if mw_v = '1' then
        mask_ram(mw_addr) <= mw_data;
      end if;
    end if;
  end process;

  process(vid_clk_i, core_rst_i)
  begin
    if core_rst_i = '1' then
      reset_sync <= "11";
    elsif rising_edge(vid_clk_i) then
      reset_sync <= reset_sync(0) & '0';
    end if;
  end process;

  timing : entity work.sgpu_video_timing
    port map (clk_i => vid_clk_i, rst_i => vid_rst_i, de_i => de_i, hs_i => hs_i, vs_i => vs_i, data_i => rgb_i,
              de_o => de, hs_o => hs, vs_o => vs, data_o => rgb, x_o => px, y_o => py, sof_o => sof,
              sol_o => open, eol_o => open, h_active_o => open, h_total_o => open, v_active_o => open,
              frame_clks_o => open);

  -- The origin and enable remain stable until acknowledgement returns.
  -- On SOF use the new bank for pixel zero as well as the rest of the frame.
  bank <= req_sync(1) when sof = '1' else ack;
  rx <= ('0' & px) - ('0' & unsigned(origin(12 downto 0))) when sof = '1' and bank /= ack else ('0' & px) - ox;
  ry <= ('0' & py) - ('0' & unsigned(origin(25 downto 13))) when sof = '1' and bank /= ack else ('0' & py) - oy;
  draw <= enable when sof = '1' and bank /= ack else enabled;
  visible <= '1' when draw = '1' and de = '1' and rx < 384 and ry < 80 else '0';

  read_mask : process(vid_clk_i)
    variable offset : unsigned(10 downto 0);
  begin
    if rising_edge(vid_clk_i) then
      req_sync <= req_sync(0) & request;
      if reset_sync(1) = '1' then
        ack <= '0';
        enabled <= '0';
        req_sync <= "00";
      elsif sof = '1' and bank /= ack and vid_rst_i = '0' then
        ack <= bank;
        ox <= unsigned(origin(12 downto 0));
        oy <= unsigned(origin(25 downto 13));
        enabled <= enable;
      end if;
      if visible = '1' then
        offset := shift_left(resize(ry, 11), 4) + shift_left(resize(ry, 11), 3) + resize(rx(8 downto 4), 11);
        word_d <= mask_ram(to_integer(unsigned'(bank & offset)));
      end if;
      lane <= to_integer(rx(3 downto 0));
      mask_valid <= visible and not reset_sync(1) and not vid_rst_i;
      rgb_d <= rgb;
      side_d <= vs & hs & de;
    end if;
  end process;

  -- Block RAM output register: word_q has no enable and no reset, so that it fits into the RAM.
  pipe : process(vid_clk_i)
  begin
    if rising_edge(vid_clk_i) then
      word_q <= word_d;
      lane_q <= lane;
      mask_valid_q <= mask_valid;
      rgb_q <= rgb_d;
      side_q <= side_d;
    end if;
  end process;

  code <= word_q(2 * lane_q + 1 downto 2 * lane_q) when mask_valid_q = '1' else "00";

  -- Registered output: the next stage (TMDS encoder) has logic before its first register.
  mix : process(vid_clk_i)
  begin
    if rising_edge(vid_clk_i) then
      de_o <= side_q(0);
      hs_o <= side_q(1);
      vs_o <= side_q(2);
      case code is
        when "01"   => rgb_o <= '0' & rgb_q(23 downto 17) & '0' & rgb_q(15 downto 9) & '0' & rgb_q(7 downto 1);
        when "10"   => rgb_o <= x"FFFFFF";
        when "11"   => rgb_o <= x"80FFFF";
        when others => rgb_o <= rgb_q;
      end case;
    end if;
  end process;
end architecture;
