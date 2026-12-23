-------------------------------------------------------------------------------
-- Title      : Sequencer of the transform and light unit (G_HW_XFORM)
-- Project    : Simple GPU (vhdl-sgpu)
-------------------------------------------------------------------------------
-- File       : sgpu_xf_seq.vhd
-- Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
-- Company    : OHRZ
-- Created    : 2026-11-29
-- Platform   : Vendor independent
-- Standard   : VHDL'08
-------------------------------------------------------------------------------
-- Description:
--   The job of the transform and light unit: sgpu_xf_job of
--   sw/libsgpu/sgpu_xf.c (doc/GL_PROFILE.md section 5), with the V-pass
--   (sgpu_xf_vpass), the F-pass (sgpu_xf_fpass), the light unit
--   (sgpu_xf_light) and an AXI4 master (64 bits, one ID) that sgpu_core
--   shares with the list sort (req_o, grant_i).
--   For each descriptor of the chain from job_i (in this order):
--     D  read 64 words (32 beats), the checks of sgpu_xf_desc_unpack: with
--        an error XF_ERR + 1 and the next descriptor;
--     V  read the vertex records, for each record the V-pass, the vertex
--        store of the F-pass and the OUT16 record at word 61 + 16 i (with
--        two banks also the back record at word 61 + 16 (nrec + i));
--     F  read the index stream (u8, u16, face records), the F-pass, the
--        ITRI n_units at out_i + 16 n_units (XF_LOST if n_units + 2 > out_len_i);
--   then the next descriptor (word 62, 0: the end; at most 65536). At the
--   end the END unit (if n_units < out_len_i), then the unit waits for all
--   write responses, releases the bus, sets done_o (one clock) and, with
--   chain, chain_o (one clock: the start of the list sort).
--   G_COPY: a copy descriptor (SGPU_XF_D0_COPY) waits for the F-pass before
--   it, then S_COPY reads nidx units of 16 bytes from vaddr and writes them
--   behind the units of the list (XF_LOST without room). The records
--   register rec collects the two beats of a unit. Nothing else is written
--   in this state, thus the write data has only one more source.
--   Read engine: INCR bursts of at most 16 beats, not over a 4 KiB
--   boundary, open bursts while the data FIFO (64 beats) has space for
--   them. Write engine: one burst of 2 beats for each unit, at most 32
--   bursts without a response.
--   G_WMERGE: write bursts of up to 64 bytes. The units go into blocks of 4
--   units (64 bytes, aligned) in LUTRAM in place of the write FIFO: a ring of
--   4 blocks for the OUT16 records (stream 1) and one for the output list and
--   the clip records (stream 0). A block has consecutive addresses. It is
--   closed at its last unit, by a unit of its stream at another address, or
--   in S_DRAIN, and goes out as one burst of 2 to 8 beats. A block at the end
--   of the job is thus sent before done_o, as all other writes. The blocks of
--   a stream stay in order; the two streams have no common address.
--   G_DPIPE: the F-pass of a descriptor works on its own copy of the object
--   (fobj) while D and V of the next descriptor run; the F-passes stay in
--   order, and F starts after the V of its descriptor. The vertex store is a
--   ring (vbase, fbase): V waits for the end of the F before when the records
--   of both do not fit. The index stream has its own requests, FIFO (32
--   beats) and the ring of the burst owners (own); with face records (the
--   colors go through the light unit) the next descriptor waits for the end
--   of F. G_FCHASE (needs G_DPIPE): F starts during the V of its descriptor,
--   as soon as the F before is complete, and waits for the records of each
--   triangle (f_open, rout). cnt 19 and cnt 20 (clocks of V and F) overlap, their sum can be
--   larger than cnt 2.
--   Timing (150 MHz on the XC7Z020-1): the length of the next burst and the
--   reserved FIFO space are registers (len_r, resv, valid with lv), and
--   rem_z is rem_b = 0; the data FIFO has a registered output (G_QREG).
--   busy_o is a register (busy_r, the same clocks as st /= S_IDLE). The
--   write addresses of the
--   units (fa_r, ba_r, ua_r) and the rules with n_units (lost_r, end_r) are
--   registers, one clock after their inputs; the next unit comes later. The
--   descriptor words go into the object with a one-hot word select (wsel),
--   and the check of the descriptor is a register (e_r, state S_DWAIT).
-------------------------------------------------------------------------------
-- Copyright (c) 2026 by OHRZ
-------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.sgpu_xf_pkg.all;

entity sgpu_xf_seq is
  generic (
    G_COORD_W     : positive := 32;
    G_LIGHTS      : positive := 8;
    G_LIGHT_V     : boolean  := true;
    G_TWO_SIDE    : boolean  := false;
    G_CLIPLIST    : boolean  := false;   -- clip list for the CPU (needs G_CLIPX)
    G_MULS        : positive := 3;
    G_LMULS       : positive := 3;
    G_VSTORE_LOG2 : positive := 11;
    G_LAT         : positive := 3;
    G_PROFILE     : boolean := false;
    G_SHARE_MUL   : boolean := false;
    G_VALPHA      : boolean := false;
    G_VPIPE       : boolean := false;
    G_LPIPE       : boolean := false;       -- the light unit works on two vertices (needs G_VPIPE)
    G_LFAST       : boolean := false;       -- the shorter schedule of the light unit (needs G_LPIPE)
    G_LTAIL       : boolean := false;       -- the next vertex starts while the end stage of the light works (needs G_LPIPE)
    G_LQUEUE      : boolean := false;     -- up to 4 vertices in the light unit (needs G_LFAST, G_LTAIL)
    G_LAHEAD      : boolean := false;     -- the dot products of the next vertex overlap (needs G_LQUEUE)
    G_DPIPE       : boolean := false;       -- the V-pass of a descriptor overlaps the F-pass of the one before
    G_ZFUNC       : boolean := false;
    G_ALPHA_TEST  : boolean := false;
    G_CLIPX       : boolean := false;
    G_LIGHT_SPEC  : boolean := false;
    G_LIGHT_FULL  : boolean := false;     -- positional and spot lights, EXT2 block (needs G_LIGHT_SPEC)
    G_RASTER      : boolean := false;     -- SGPU_XF_D0_RASTER: each ITRI with its raster unit (2 units)
    G_FOG         : boolean := false;     -- SGPU_XF_D0_FOG: fog of the V-pass (EXT words 40 .. 46, needs G_LIGHT_SPEC)
    G_FOG_EXP     : boolean := false;     -- SGPU_XF_D0_FOGM: GL_EXP and GL_EXP2 by the fog table (needs G_FOG)
    G_POFS        : boolean := false;     -- word 55: the polygon offset field into word 2 of the raster unit (needs G_RASTER)
    G_FCHASE      : boolean := false;     -- the F-pass follows the V-pass of the same descriptor (needs G_DPIPE)
    G_COPY        : boolean := false;     -- copy descriptors: units from the memory into the output list
    G_PACK_FLAT   : boolean := false;   -- the F-pass writes IFLAT in place of ITRI for a small flat triangle
    G_WMERGE      : boolean := false    -- write bursts of up to 4 units (64 bytes) in place of one burst for each unit
    );
  port (
    clk_i     : in  std_logic;
    rst_i     : in  std_logic;
    -- control (XF_* registers)
    start_i   : in  std_logic;
    chain_i   : in  std_logic;
    job_i     : in  unsigned(31 downto 0);
    out_i     : in  unsigned(31 downto 0);
    out_len_i : in  unsigned(31 downto 0);
    busy_o    : out std_logic;
    done_o    : out std_logic;
    chain_o   : out std_logic;
    clip_base_i, clip_len_i : in unsigned(31 downto 0) := (others => '0');
    clip_hold_i : in std_logic := '0';
    clip_held_o : out std_logic := '0';
    axi_err_o : out std_logic_vector(7 downto 0);
    -- counters of the last job: 0 units, 1 clip units, 2 clks, 3 .. 14 sgpu_xf_stat, 15 err, 16 idx_bad,
    -- 17 lost, 18 objects, 19 vclks, 20 fclks, 21 .. 24 profile of the V-pass (G_PROFILE: wait for the input, work,
    -- wait for the output, bus transfer during the work). Counter k is read with cnt_a_i = 5 + k (as the
    -- addresses of sgpu_axil_regs) and cnt_rd_i = 1; cnt_o is valid one clock later
    cnt_rd_i  : in  std_logic;
    cnt_a_i   : in  unsigned(4 downto 0);
    cnt_o     : out std_logic_vector(31 downto 0);
    -- bus
    req_o     : out std_logic;
    grant_i   : in  std_logic;
    m_araddr_o  : out std_logic_vector(31 downto 0);
    m_arlen_o   : out std_logic_vector(7 downto 0);
    m_arsize_o  : out std_logic_vector(2 downto 0);
    m_arburst_o : out std_logic_vector(1 downto 0);
    m_arcache_o : out std_logic_vector(3 downto 0);
    m_arprot_o  : out std_logic_vector(2 downto 0);
    m_arvalid_o : out std_logic;
    m_arready_i : in  std_logic;
    m_rdata_i   : in  std_logic_vector(63 downto 0);
    m_rresp_i   : in  std_logic_vector(1 downto 0);
    m_rlast_i   : in  std_logic;
    m_rvalid_i  : in  std_logic;
    m_rready_o  : out std_logic;
    m_awaddr_o  : out std_logic_vector(31 downto 0);
    m_awlen_o   : out std_logic_vector(7 downto 0);
    m_awsize_o  : out std_logic_vector(2 downto 0);
    m_awburst_o : out std_logic_vector(1 downto 0);
    m_awcache_o : out std_logic_vector(3 downto 0);
    m_awprot_o  : out std_logic_vector(2 downto 0);
    m_awvalid_o : out std_logic;
    m_awready_i : in  std_logic;
    m_wdata_o   : out std_logic_vector(63 downto 0);
    m_wstrb_o   : out std_logic_vector(7 downto 0);
    m_wlast_o   : out std_logic;
    m_wvalid_o  : out std_logic;
    m_wready_i  : in  std_logic;
    m_bresp_i   : in  std_logic_vector(1 downto 0);
    m_bvalid_i  : in  std_logic;
    m_bready_o  : out std_logic
    );
end entity sgpu_xf_seq;

architecture rtl of sgpu_xf_seq is

  constant C_RFIFO : positive := 64;
  constant C_WFIFO : positive := 16;
  constant C_MAX_B : positive := 32;

  type st_t is (S_IDLE, S_GRANT, S_DESC, S_DREAD, S_DWAIT, S_DCHK, S_EXT_READ, S_EXT_CHECK, S_EXT2_READ, S_EXT2_CHECK, S_CSTART, S_COPY, S_V, S_VRUN, S_F, S_FRUN, S_FWAIT, S_END,
                S_DRAIN, S_DONE);
  signal st : st_t := S_IDLE;
  attribute fsm_encoding : string;
  attribute fsm_encoding of st : signal is "one_hot";   -- timing: 1 LUT for a state decode

  signal obj      : xf_obj_t := f_xf_obj_init;
  signal addr     : unsigned(31 downto 0) := (others => '0');
  signal nobj     : unsigned(16 downto 0) := (others => '0');
  signal chain    : std_logic := '0';
  signal n_units    : unsigned(31 downto 0) := (others => '0');
  -- the check of the reserved fields of a beat of EXT or EXT2 as a register (it was the longest path); obj.rsv
  -- collects it with the next beat, the state after the last beat reads both
  signal rsv_p : std_logic_vector(7 downto 0) := (others => '0');
  signal wsel     : std_logic_vector(0 to 31) := (others => '0');   -- word pair of the next beat
  signal dl_we    : std_logic_vector(0 to 2) := (others => '0');    -- light words (descriptor 32 .. 55, EXT 8 .. 31) to sgpu_xf_light
  signal dl_k     : xf_u4_arr(0 to 2) := (others => (others => '0'));
  signal dl_d     : xf_w32_arr(0 to 2) := (others => (others => '0'));
  signal mw_we    : std_logic_vector(0 to 3) := (others => '0');    -- matrix columns (words 4 .. 19)
  signal mw_row   : unsigned(1 downto 0) := (others => '0');
  signal mw_d     : xf_w32_arr(0 to 3) := (others => (others => '0'));
  signal ext2_we  : std_logic := '0';                               -- EXT2 beats to sgpu_xf_light_full
  signal ext2_k, ext2_w : unsigned(2 downto 0) := (others => '0');
  signal ext2_d   : std_logic_vector(63 downto 0) := (others => '0');
  signal ext2_c   : unsigned(5 downto 0) := (others => '0');        -- beat: light 5:3, pair 2:0
  signal ext2_any, ext2_s : std_logic := '0';                        -- a word of the light /= 0, words 6, 7 /= 0
  signal l_p      : std_logic_vector(95 downto 0);
  signal e_r      : std_logic_vector(4 downto 0) := (others => '0');
  signal nrec_m1  : unsigned(31 downto 0) := (others => '0');
  signal done     : std_logic := '0';
  signal chain_p  : std_logic := '0';
  signal req      : std_logic := '0';
  signal axi_err  : std_logic_vector(7 downto 0) := (others => '0');

  -- counters 2 .. 24 in sgpu_cnt_bank (its entry 5 + k): the increments of the clock before. Counters 0 and 1 are
  -- n_units and clip_units
  type inc_arr is array (0 to 24) of unsigned(2 downto 0);
  signal inc      : inc_arr := (others => (others => '0'));
  signal cnt_inc  : std_logic_vector(3*32-1 downto 0) := (others => '0');
  signal cnt_clr  : std_logic;
  signal cnt_q    : std_logic_vector(31 downto 0);
  signal cnt_sel  : std_logic_vector(1 downto 0) := "00";            -- read of n_units, clip_units
  signal lost_any : std_logic := '0';                                -- counter 17 is not 0

  -- read engine
  -- streams: 0 (descriptors, records; the indices too without G_DPIPE), 1 (G_DPIPE: the indices)
  constant C_S    : natural := boolean'pos(G_DPIPE);
  constant C_XFIFO : positive := 32;
  type s32_arr is array (0 to C_S) of unsigned(31 downto 0);
  type s5_arr is array (0 to C_S) of unsigned(4 downto 0);
  type sn_arr is array (0 to C_S) of natural range 0 to 2*C_RFIFO;
  signal rd_req   : std_logic_vector(0 to C_S) := (others => '0');
  signal rd_addr  : s32_arr := (others => (others => '0'));
  signal rd_beats : s32_arr := (others => (others => '0'));
  signal ra       : s32_arr := (others => (others => '0'));
  signal rem_b    : s32_arr := (others => (others => '0'));
  signal rem_z    : std_logic_vector(0 to C_S) := (others => '1');   -- rem_b = 0 (a register, set with rem_b)
  signal busy_r   : std_logic := '0';   -- st /= S_IDLE (a register for busy_o: XF_CTRL and the pending flag)
  signal infl     : sn_arr := (others => 0);
  signal len_r    : s5_arr := (others => (others => '0'));
  signal resv     : sn_arr := (others => 0);
  signal lv       : std_logic_vector(0 to C_S) := (others => '0');
  -- G_DPIPE: the space rule is a register (fit, valid with lvf). The sum of the level and the open beats only
  -- becomes larger with a new burst, and this clears lvf: the value of the clock before is never too small
  signal fit, lvf : std_logic_vector(0 to C_S) := (others => '0');
  signal lvl      : sn_arr;
  signal arvalid  : std_logic := '0';
  signal ar_s     : natural range 0 to C_S := 0;                    -- stream of the open address
  -- streams of the open bursts (G_DPIPE), at most 16
  signal own      : std_logic_vector(0 to 15) := (others => '0');
  signal own_wp, own_rp : unsigned(3 downto 0) := (others => '0');
  signal own_q    : std_logic := '0';   -- own(own_rp), a register: a beat comes two clocks after the entry or later
  signal own_n    : natural range 0 to 16 := 0;
  signal own_s    : natural range 0 to C_S;
  signal arlen    : unsigned(4 downto 0) := (others => '0');
  signal araddr   : unsigned(31 downto 0) := (others => '0');
  signal rf_wr, rf_rd, rf_v, rf_full : std_logic;
  signal rf_q     : std_logic_vector(63 downto 0);
  signal rf_level : natural range 0 to C_RFIFO;
  signal rd_idle  : std_logic;                                       -- no beat of a stream is open
  signal xd_idle  : std_logic;
  signal ix_v     : std_logic;                                       -- index beats for the F-pass
  signal ix_q     : std_logic_vector(63 downto 0);

  -- write engine
  signal wf_wr, wf_rd, wf_v, wf_full : std_logic;
  signal wf_d, wf_q : std_logic_vector(159 downto 0);
  -- G_RASTER: the raster unit after an ITRI unit (51 flag, 50:27 word 0 bits 23:0, 26:0 word 1; G_POFS: 75:52
  -- word 2 bits 23:0)
  constant C_WX   : natural := (52 + 24 * boolean'pos(G_POFS)) * boolean'pos(G_RASTER);
  signal wf_x, wf_qx : std_logic_vector(75 downto 0) := (others => '0');
  signal wf_fd, wf_fq : std_logic_vector(159 + C_WX downto 0);
  signal wf_level : natural range 0 to C_WFIFO;
  signal wf_room : std_logic;            -- wf_level < C_WFIFO - 1
  -- room for a write of the V-pass, of the F-pass or a copy. The END unit: room_f, or a free place of the write FIFO
  signal room_v, room_f : std_logic;
  signal w_open  : std_logic;            -- G_WMERGE: a block or a beat waits
  signal aw_len  : std_logic_vector(2 downto 0);                     -- beats of the burst - 1
  signal wu       : std_logic_vector(159 downto 0) := (others => '0');
  signal r_pend   : std_logic := '0';
  signal l_fog, vl_fog, fog_we : std_logic := '0';                   -- G_FOG: fog of the vertex, fog factor
  signal fog_f    : unsigned(8 downto 0) := (others => '0');                                -- G_RASTER: the raster unit is the next burst
  signal r_unit   : std_logic_vector(74 downto 0) := (others => '0');
  signal aw_pend  : std_logic := '0';
  signal w_cnt    : natural range 0 to 2 := 0;
  signal bo       : natural range 0 to C_MAX_B := 0;
  signal wr_idle  : std_logic;
  signal fa_r, ba_r, ua_r, ca_r : unsigned(31 downto 0) := (others => '0');
  signal lost_r, lost3_r, end_r : std_logic := '0';
  signal clip_room     : std_logic := '0';   -- clip_units < clip_len_r (a register, a clip record has a distance of some clocks)

  -- V-pass
  signal rec      : std_logic_vector(255 downto 0) := (others => '0');
  signal rec_full : std_logic := '0';
  signal v_in_valid : std_logic;                          -- rec_full, but not in S_COPY
  signal cp_take, cp_wr : std_logic;                      -- G_COPY: a unit of a copy descriptor is taken, is written
  signal out_r, out_len_r, clip_base_r, clip_len_r : unsigned(31 downto 0) := (others => '0');
  signal rec_b    : natural range 0 to 3 := 0;
  signal rin, rout : unsigned(31 downto 0) := (others => '0');
  signal v_in_ready, v_out_valid, v_out_ready, v_bad, v_far : std_logic;
  signal v_busy : std_logic;
  signal v_x, v_y, v_z : std_logic_vector(31 downto 0);
  signal v_cf, v_cb : std_logic_vector(23 downto 0);
  signal v_ovf_in : unsigned(1 downto 0);
  signal v_ovf_mat : unsigned(2 downto 0);
  signal v_why    : unsigned(1 downto 0);
  signal back_ph  : std_logic := '0';
  signal vs_we    : std_logic;

  -- F-pass
  signal f_start, f_busy, f_ix_ready, f_it_valid, f_it_ready : std_logic;
  signal f_it     : std_logic_vector(127 downto 0);
  signal f_face, f_idx_bad, f_clip, f_outside, f_cull, f_oovf : std_logic;
  signal clip_ready, clip_write, clip_hold, clip_held : std_logic := '0';
  signal clip_tri, clip_units : unsigned(31 downto 0) := (others => '0');
  signal f_start_r : std_logic := '0';
  signal f_run     : std_logic;                                      -- ITRI units of the F-pass may come
  -- G_DPIPE: the object of the F-pass and its address; the vertex store is a ring
  type fst_t is (FP_IDLE, FP_START, FP_RUN1, FP_RUN);
  signal fst       : fst_t := FP_IDLE;
  signal fobj, fobj_r : xf_obj_t := f_xf_obj_init;
  signal faddr, faddr_r : unsigned(31 downto 0) := (others => '0');
  signal vbase, fbase : unsigned(G_VSTORE_LOG2-1 downto 0) := (others => '0');
  signal vs_addr   : unsigned(G_VSTORE_LOG2-1 downto 0);
  signal v_go      : std_logic;                                      -- take the output of the V-pass
  signal v_req     : std_logic;                                      -- v_go without the G_DPIPE exclusions
  signal v_wait    : std_logic;                                      -- the vertex store has no space yet
  signal v_big     : std_logic := '0';                               -- see ua_p
  signal it_wr     : std_logic;
  -- G_FCHASE: the F-pass of the object in the V-pass is started; the V-pass of the object of the F-pass still runs
  signal chased, f_open : std_logic := '0';

  -- light unit
  signal l_start, l_en, l_done, l_busy, l_ready, vl_done : std_logic;
  signal l_n      : std_logic_vector(47 downto 0);
  signal l_cv     : std_logic_vector(31 downto 0);
  signal l_front, l_back : std_logic_vector(23 downto 0);
  signal vl_start, vl_en, fl_start, fl_en : std_logic;
  signal vl_n, fl_n : std_logic_vector(47 downto 0);
  signal vl_cv, fl_cv : std_logic_vector(31 downto 0);
  signal v_alpha : unsigned(7 downto 0) := (others => '0');

  signal two_banks : boolean;
  signal it_take  : std_logic;
  signal it_lost  : std_logic;

begin

  assert not G_CLIPLIST or G_CLIPX report "sgpu_xf_seq: clip list needs outcodes" severity failure;
  assert G_LIGHTS <= 8 report "sgpu_xf_seq: G_LIGHTS must be 1 .. 8" severity failure;

  assert not G_FOG or G_LIGHT_SPEC report "sgpu_xf_seq: G_FOG needs G_LIGHT_SPEC (the EXT block)" severity failure;
  assert not G_FOG_EXP or G_FOG report "sgpu_xf_seq: G_FOG_EXP needs G_FOG" severity failure;
  assert not G_FCHASE or G_DPIPE report "sgpu_xf_seq: G_FCHASE needs G_DPIPE" severity failure;
  assert not G_POFS or G_RASTER report "sgpu_xf_seq: G_POFS needs G_RASTER" severity failure;
  two_banks <= G_TWO_SIDE and f_xf_two_banks(obj);

  ---------------------------------------------------------------------------
  -- blocks
  ---------------------------------------------------------------------------
  light : entity work.sgpu_xf_light
    generic map (G_LIGHTS => G_LIGHTS, G_LMULS => G_LMULS, G_TWO_SIDE => G_TWO_SIDE, G_LAT => G_LAT,
                 G_VALPHA => G_VALPHA, G_LIGHT_SPEC => G_LIGHT_SPEC, G_LIGHT_FULL => G_LIGHT_FULL,
                 G_LPIPE => G_LPIPE, G_LFAST => G_LFAST, G_LTAIL => G_LTAIL, G_LQUEUE => G_LQUEUE, G_LAHEAD => G_LAHEAD, G_FOG => G_FOG)
    port map (clk_i => clk_i, rst_i => rst_i, obj_i => obj, start_i => l_start, en_i => l_en, n_i => l_n,
              fog_i => l_fog, fog_we_i => fog_we, fog_f_i => fog_f,
              dl_we_i => dl_we, dl_k_i => dl_k, dl_d_i => dl_d,
              p_i => l_p, ext2_we_i => ext2_we, ext2_k_i => ext2_k, ext2_w_i => ext2_w, ext2_d_i => ext2_d,
              cv_i => l_cv, busy_o => l_busy, ready_o => l_ready, done_o => l_done, front_o => l_front, back_o => l_back);

  fobj    <= fobj_r when G_DPIPE else obj;
  faddr   <= faddr_r when G_DPIPE else addr;
  vs_addr <= rout(G_VSTORE_LOG2-1 downto 0) + vbase when G_DPIPE else rout(G_VSTORE_LOG2-1 downto 0);

  -- the V-pass and an F-pass with face records do not run at the same time
  l_start <= vl_start or fl_start;
  vl_done <= l_done when st = S_VRUN else '0';
  l_en    <= vl_en when st = S_VRUN else fl_en;
  l_n     <= vl_n when st = S_VRUN else fl_n;
  l_cv    <= vl_cv when st = S_VRUN else fl_cv;
  l_fog   <= vl_fog when st = S_VRUN else '0';

  vpass : entity work.sgpu_xf_vpass
    generic map (G_COORD_W => G_COORD_W, G_MULS => G_MULS, G_LAT => G_LAT, G_SHARE_MUL => G_SHARE_MUL,
                 G_VPIPE => G_VPIPE, G_LPIPE => G_LPIPE, G_VALPHA => G_VALPHA, G_CLIPX => G_CLIPX,
                 G_LIGHT_FULL => G_LIGHT_FULL, G_FOG => G_FOG, G_FOG_EXP => G_FOG_EXP)
    port map (
      clk_i => clk_i, rst_i => rst_i, obj_i => obj,
      l_fog_o => vl_fog, fog_v_o => fog_we, fog_f_o => fog_f,
      mw_we_i => mw_we, mw_row_i => mw_row, mw_d_i => mw_d,
      in_valid_i => v_in_valid, in_rec_i => rec, in_ready_o => v_in_ready,
      l_start_o => vl_start, l_en_o => vl_en, l_n_o => vl_n, l_cv_o => vl_cv, l_p_o => l_p,
      l_ready_i => l_ready, l_done_i => vl_done, l_front_i => l_front, l_back_i => l_back,
      out_valid_o => v_out_valid, out_ready_i => v_out_ready,
      out_x_o => v_x, out_y_o => v_y, out_z_o => v_z, out_cf_o => v_cf, out_cb_o => v_cb, out_bad_o => v_bad,
      st_ovf_in_o => v_ovf_in, st_ovf_mat_o => v_ovf_mat, st_why_o => v_why, st_far_o => v_far,
      out_alpha_o => v_alpha, busy_o => v_busy);

  fpass : entity work.sgpu_xf_fpass
    generic map (G_VSTORE_LOG2 => G_VSTORE_LOG2, G_TWO_SIDE => G_TWO_SIDE, G_VALPHA => G_VALPHA,
                 G_ZFUNC => G_ZFUNC, G_ALPHA_TEST => G_ALPHA_TEST, G_CLIPX => G_CLIPX, G_FCHASE => G_FCHASE,
                 G_PACK_FLAT => G_PACK_FLAT)
    port map (
      clk_i => clk_i, rst_i => rst_i, obj_i => fobj, start_i => f_start_r, busy_o => f_busy,
      vs_base_i => fbase, vs_open_i => f_open, vs_n_i => rout(G_VSTORE_LOG2 downto 0), vs_we_i => vs_we, vs_addr_i => vs_addr, vs_valid_i => not v_bad,
      vs_x_i => v_x, vs_y_i => v_y, vs_z_i => v_z, vs_cf_i => v_cf, vs_cb_i => v_cb, vs_alpha_i => v_alpha,
      ix_valid_i => ix_v, ix_data_i => ix_q, ix_ready_o => f_ix_ready,
      l_start_o => fl_start, l_en_o => fl_en, l_n_o => fl_n, l_cv_o => fl_cv,
      l_done_i => l_done, l_front_i => l_front, l_back_i => l_back,
      it_valid_o => f_it_valid, it_o => f_it, it_ready_i => f_it_ready,
      st_face_o => f_face, st_idx_bad_o => f_idx_bad, st_clip_o => f_clip, st_outside_o => f_outside,
      st_cull_o => f_cull, st_oovf_o => f_oovf, clip_ready_i => clip_ready, clip_tri_o => clip_tri);

  rfifo : entity work.sgpu_fifo
    generic map (G_WIDTH => 64, G_DEPTH => C_RFIFO, G_QREG => true)
    port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => rf_wr, d_i => m_rdata_i, full_o => rf_full,
              rd_i => rf_rd, valid_o => rf_v, q_o => rf_q, level_o => rf_level);
  lvl(0) <= rf_level;

  ix_g : if G_DPIPE generate
    signal ix_wr    : std_logic;
    signal ix_level : natural range 0 to C_XFIFO;
  begin
    ix_wr  <= m_rvalid_i when own_s = 1 else '0';
    ixfifo : entity work.sgpu_fifo
      generic map (G_WIDTH => 64, G_DEPTH => C_XFIFO, G_QREG => true)
      port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => ix_wr, d_i => m_rdata_i, full_o => open,
                rd_i => f_ix_ready, valid_o => ix_v, q_o => ix_q, level_o => ix_level);
    lvl(C_S) <= ix_level;
    own_s <= 1 when own_q = '1' else 0;
  else generate
    ix_v  <= rf_v;
    ix_q  <= rf_q;
    own_s <= 0;
  end generate ix_g;

  ---------------------------------------------------------------------------
  -- read engine
  ---------------------------------------------------------------------------
  rf_wr <= m_rvalid_i when own_s = 0 else '0';

  rd_p : process(clk_i)
    variable len  : unsigned(31 downto 0);
    variable to4k : unsigned(31 downto 0);
    variable inc, dec : natural range 0 to 16;
    variable inc_s : natural range 0 to C_S;
    variable v_own : integer range -1 to 17;
    variable v_rp  : unsigned(3 downto 0);
    variable go   : boolean;
  begin
    if rising_edge(clk_i) then
      inc   := 0;
      inc_s := 0;
      dec   := 0;
      v_own := own_n;
      go    := arvalid = '0';
      if arvalid = '1' and m_arready_i = '1' then
        arvalid <= '0';
      end if;
      for i in C_S downto 0 loop            -- the indices first (few beats)
        -- the length of the next burst and the reserved space (beats in the FIFO and open): registers, valid
        -- with lv = 1 (one clock after a change of ra, rem_b, infl)
        to4k := resize(shift_right(to_unsigned(4096, 32) - resize(ra(i)(11 downto 0), 32), 3), 32);
        len  := to_unsigned(16, 32);
        if rem_b(i) < len then
          len := rem_b(i);
        end if;
        if to4k < len then
          len := to4k;
        end if;
        len_r(i) <= len(4 downto 0);
        resv(i)  <= lvl(i) + infl(i);
        lv(i)    <= '1';
        lvf(i)   <= lv(i);
        fit(i)   <= '0';
        if (i = 0 and resv(i) + to_integer(len_r(i)) <= C_RFIFO)
          or (i = 1 and resv(i) + to_integer(len_r(i)) <= C_XFIFO) then
          fit(i) <= '1';
        end if;
        if rd_req(i) = '1' then
          ra(i)    <= rd_addr(i);
          rem_b(i) <= rd_beats(i);
          rem_z(i) <= '0';
          if rd_beats(i) = 0 then
            rem_z(i) <= '1';
          end if;
          lv(i)    <= '0';
          lvf(i)   <= '0';
          if C_S = 0 then
            go := false;
          end if;
        elsif go and rem_z(i) = '0' and grant_i = '1' and lv(i) = '1' and (C_S = 0 or own_n < 16) then
          if (C_S = 1 and lvf(i) = '1' and fit(i) = '1')
            or (C_S = 0 and resv(i) + to_integer(len_r(i)) <= C_RFIFO) then
            arvalid  <= '1';
            ar_s     <= i;
            araddr   <= ra(i);
            arlen    <= len_r(i) - 1;
            ra(i)    <= ra(i) + shift_left(resize(len_r(i), 32), 3);
            rem_b(i) <= rem_b(i) - len_r(i);
            if rem_b(i) = len_r(i) then
              rem_z(i) <= '1';
            end if;
            inc      := to_integer(len_r(i));
            inc_s    := i;
            lv(i)    <= '0';
            lvf(i)   <= '0';
            go       := false;
            own(to_integer(own_wp)) <= '0';
            if i = 1 then
              own(to_integer(own_wp)) <= '1';
            end if;
            own_wp <= own_wp + 1;
            v_own  := v_own + 1;
          end if;
        end if;
      end loop;
      if m_rvalid_i = '1' then
        dec := 1;
        if m_rresp_i /= "00" then
          axi_err(0) <= '1';
        end if;
      end if;
      if m_rvalid_i = '1' and m_rlast_i = '1' then
        own_rp <= own_rp + 1;
        v_own  := v_own - 1;
      end if;
      v_rp := own_rp;
      if m_rvalid_i = '1' and m_rlast_i = '1' then
        v_rp := own_rp + 1;
      end if;
      own_q <= '0';
      if C_S = 1 then
        own_q <= own(to_integer(v_rp));
      end if;
      -- pragma translate_off
      assert C_S = 0 or m_rvalid_i = '0' or own_q = own(to_integer(own_rp))
        report "sgpu_xf_seq: owner register" severity failure;
      -- pragma translate_on
      own_n <= 0;
      if C_S = 1 then
        own_n <= v_own;
      end if;
      for i in 0 to C_S loop
        if inc_s = i and own_s = i then
          infl(i) <= infl(i) + inc - dec;
        elsif inc_s = i then
          infl(i) <= infl(i) + inc;
        elsif own_s = i then
          infl(i) <= infl(i) - dec;
        end if;
      end loop;
      if start_i = '1' and st = S_IDLE then
        axi_err <= (others => '0');
      end if;
      if m_bvalid_i = '1' and m_bresp_i /= "00" then
        axi_err(1) <= '1';
      end if;
      if rst_i = '1' then
        arvalid <= '0';
        rem_b   <= (others => (others => '0'));
        rem_z   <= (others => '1');
        infl    <= (others => 0);
        lv      <= (others => '0');
        lvf     <= (others => '0');
        own_wp  <= (others => '0');
        own_rp  <= (others => '0');
        own_n   <= 0;
      end if;
    end if;
  end process rd_p;

  rd_idle <= '1' when rem_z(0) = '1' and not (arvalid = '1' and ar_s = 0) and infl(0) = 0 and rd_req(0) = '0' else '0';
  xd_idle <= '1' when rem_z(C_S) = '1' and not (arvalid = '1' and ar_s = C_S) and infl(C_S) = 0
                      and rd_req(C_S) = '0' else '0';

  m_araddr_o  <= std_logic_vector(araddr);
  m_arlen_o   <= "000" & std_logic_vector(arlen);
  m_arsize_o  <= "011";
  m_arburst_o <= "01";
  m_arcache_o <= "0011";
  m_arprot_o  <= "000";
  m_arvalid_o <= arvalid;
  m_rready_o  <= '1';

  ---------------------------------------------------------------------------
  -- write engine
  ---------------------------------------------------------------------------
  units_g : if not G_WMERGE generate
    wfifo : entity work.sgpu_fifo
      generic map (G_WIDTH => 160 + C_WX, G_DEPTH => C_WFIFO)
      port map (clk_i => clk_i, rst_i => rst_i, clr_i => '0', wr_i => wf_wr, d_i => wf_fd, full_o => wf_full,
                rd_i => wf_rd, valid_o => wf_v, q_o => wf_fq, level_o => wf_level, room_o => wf_room);
    wf_fd <= wf_x(C_WX - 1 downto 0) & wf_d when G_RASTER else wf_d;
    wf_q  <= wf_fq(159 downto 0);
    wf_qx_g : if G_RASTER generate
      wf_qx(C_WX - 1 downto 0) <= wf_fq(159 + C_WX downto 160);
    end generate wf_qx_g;
    room_v <= wf_room;
    room_f <= wf_room;

    wf_rd <= '1' when wf_v = '1' and aw_pend = '0' and w_cnt = 0 and r_pend = '0' and bo < C_MAX_B and grant_i = '1'
             else '0';

    wr_p : process(clk_i)
      variable inc, dec : natural range 0 to 1;
    begin
      if rising_edge(clk_i) then
        inc := 0;
        dec := 0;
        if wf_rd = '1' then
          wu      <= wf_q;
          aw_pend <= '1';
          w_cnt   <= 2;
          inc     := 1;
          if G_RASTER then
            r_pend <= wf_qx(51);
            r_unit <= wf_qx(75 downto 52) & wf_qx(50 downto 0);
          end if;
        elsif G_RASTER and r_pend = '1' and aw_pend = '0' and w_cnt = 0 and bo < C_MAX_B and grant_i = '1' then
          -- the raster unit at the next unit (a burst of its own: no 4 KiB crossing)
          wu(159 downto 128) <= std_logic_vector(unsigned(wu(159 downto 128)) + 16);
          wu(127 downto 0)   <= x"00000000" & x"00" & r_unit(74 downto 51) & "00000" & r_unit(26 downto 0)
                                & x"FF" & r_unit(50 downto 27);
          r_pend  <= '0';
          aw_pend <= '1';
          w_cnt   <= 2;
          inc     := 1;
        else
          if aw_pend = '1' and m_awready_i = '1' then
            aw_pend <= '0';
          end if;
          if w_cnt /= 0 and m_wready_i = '1' then
            w_cnt <= w_cnt - 1;
          end if;
        end if;
        if m_bvalid_i = '1' then
          dec := 1;
        end if;
        bo <= bo + inc - dec;
        if rst_i = '1' then
          aw_pend <= '0';
          w_cnt   <= 0;
          bo      <= 0;
          r_pend  <= '0';
        end if;
      end if;
    end process wr_p;

    wr_idle     <= '1' when wf_v = '0' and aw_pend = '0' and w_cnt = 0 and bo = 0 and r_pend = '0' else '0';
    aw_len      <= "001";
    m_wdata_o   <= wu(63 downto 0) when w_cnt = 2 else wu(127 downto 64);
    m_wlast_o   <= '1' when w_cnt = 1 else '0';
    m_wvalid_o  <= '1' when w_cnt /= 0 else '0';
  end generate units_g;

  blocks_g : if G_WMERGE generate
    -- block 0 .. 3: stream 0, 4 .. 7: stream 1
    type unit_ram_t is array (0 to 31) of std_logic_vector(127 downto 0);
    type first_ram_t is array (0 to 7) of std_logic_vector(27 downto 0);
    type last_ram_t is array (0 to 7) of std_logic_vector(1 downto 0);
    type u2_arr is array (0 to 1) of unsigned(1 downto 0);
    type u28_arr is array (0 to 1) of unsigned(27 downto 0);
    signal unit_ram  : unit_ram_t := (others => (others => '0'));
    signal first_ram : first_ram_t := (others => (others => '0'));   -- unit address of the first unit of a block
    signal last_ram  : last_ram_t := (others => (others => '0'));    -- place of its last unit
    attribute ram_style : string;
    attribute ram_style of unit_ram, first_ram, last_ram : signal is "distributed";
    signal wp, rp    : u2_arr := (others => "00");                   -- the block to fill, to send
    signal next_a    : u28_arr := (others => (others => '0'));       -- unit address after the last unit of a stream
    signal opened    : std_logic_vector(0 to 1) := "00";             -- block wp has a unit and is not closed
    signal closed    : std_logic_vector(0 to 7) := x"00";            -- to send, or its beats are in work
    signal room      : std_logic_vector(0 to 1) := "00";
    -- the unit to store (a register: timing)
    signal in_v, in_r : std_logic := '0';                            -- in_r: its raster unit comes next
    signal in_d      : std_logic_vector(159 downto 0) := (others => '0');
    signal in_s      : natural range 0 to 1;
    signal in_new    : std_logic;                                    -- it starts a block
    signal in_b      : unsigned(1 downto 0);                         -- its block
    -- the burst
    signal go, step  : std_logic;
    signal run       : std_logic := '0';                             -- beats to read from the block
    signal sel, cur  : natural range 0 to 1 := 0;                    -- stream of the next burst, of this burst
    signal pos, lpos : unsigned(1 downto 0) := "00";
    signal high      : std_logic := '0';                             -- second beat of a unit
    signal beat_v, beat_l : std_logic := '0';
    signal beat      : std_logic_vector(63 downto 0) := (others => '0');
    signal len_u     : unsigned(1 downto 0) := "00";                 -- units of the burst - 1
  begin
    in_s   <= 1 when in_d(128) = '1' else 0;
    in_new <= '1' when opened(in_s) = '0' or unsigned(in_d(159 downto 132)) /= next_a(in_s) else '0';
    in_b   <= wp(in_s) + 1 when opened(in_s) = '1' and in_new = '1' else wp(in_s);

    step <= not beat_v or m_wready_i;
    -- the streams in turns when both have a block
    sel  <= 0 when closed(to_integer(rp(0))) = '1' and (closed(4 + to_integer(rp(1))) = '0' or cur = 1) else 1;
    go   <= '1' when run = '0' and closed(4 * sel + to_integer(rp(sel))) = '1' and grant_i = '1' and bo < C_MAX_B
                     and (aw_pend = '0' or m_awready_i = '1') else '0';

    wr_p : process(clk_i)
      variable inc, dec : natural range 0 to 1;
      variable u        : std_logic_vector(127 downto 0);
      variable first    : unsigned(27 downto 0);
      variable last     : unsigned(1 downto 0);
    begin
      if rising_edge(clk_i) then
        inc := 0;
        dec := 0;
        -- the input register, then the raster unit at the next address (room is 0 in this clock)
        in_v <= wf_wr or in_r;
        in_r <= '0';
        in_d <= wf_d;
        if G_RASTER then
          in_r   <= wf_wr and wf_x(51);
          r_unit <= wf_x(75 downto 52) & wf_x(50 downto 0);
          if in_r = '1' then
            in_d <= std_logic_vector(unsigned(in_d(159 downto 132)) + 1) & "0000"
                    & x"00000000" & x"00" & r_unit(74 downto 51) & "00000" & r_unit(26 downto 0)
                    & x"FF" & r_unit(50 downto 27);
          end if;
        end if;

        -- store it
        if in_v = '1' then
          unit_ram(16 * in_s + 4 * to_integer(in_b) + to_integer(unsigned(in_d(133 downto 132)))) <= in_d(127 downto 0);
          last_ram(4 * in_s + to_integer(in_b)) <= in_d(133 downto 132);
          if in_new = '1' then
            first_ram(4 * in_s + to_integer(in_b)) <= in_d(159 downto 132);
            if opened(in_s) = '1' then
              closed(4 * in_s + to_integer(wp(in_s))) <= '1';
            end if;
          end if;
          next_a(in_s) <= unsigned(in_d(159 downto 132)) + 1;
          if in_d(133 downto 132) = "11" then
            opened(in_s) <= '0';
            closed(4 * in_s + to_integer(in_b)) <= '1';
            wp(in_s)     <= in_b + 1;
          else
            opened(in_s) <= '1';
            wp(in_s)     <= in_b;
          end if;
        elsif st = S_DRAIN then
          -- the end of the job: no other unit comes, send the open blocks
          for k in 0 to 1 loop
            if opened(k) = '1' then
              opened(k) <= '0';
              closed(4 * k + to_integer(wp(k))) <= '1';
              wp(k)     <= wp(k) + 1;
            end if;
          end loop;
        end if;
        -- Room: two free blocks after wp are enough for two writes in consecutive clocks. After a stored unit the
        -- values are one clock late, thus no room then
        for k in 0 to 1 loop
          room(k) <= not closed(4 * k + to_integer(wp(k) + 1)) and not closed(4 * k + to_integer(wp(k) + 2)) and not in_v;
          if G_RASTER and wf_wr = '1' and wf_x(51) = '1' then
            room(k) <= '0';
          end if;
        end loop;

        -- the bursts
        if aw_pend = '1' and m_awready_i = '1' then
          aw_pend <= '0';
        end if;
        if step = '1' then
          beat_v <= run;
          beat_l <= '0';
          u      := unit_ram(16 * cur + 4 * to_integer(rp(cur)) + to_integer(pos));
          beat   <= u(63 downto 0);
          if high = '1' then
            beat <= u(127 downto 64);
          end if;
          if run = '1' then
            high <= not high;
            if high = '1' then
              pos <= pos + 1;
              if pos = lpos then
                beat_l  <= '1';
                run     <= '0';
                closed(4 * cur + to_integer(rp(cur))) <= '0';
                rp(cur) <= rp(cur) + 1;
              end if;
            end if;
          end if;
        end if;
        if go = '1' then
          first := unsigned(first_ram(4 * sel + to_integer(rp(sel))));
          last  := unsigned(last_ram(4 * sel + to_integer(rp(sel))));
          wu(159 downto 128) <= std_logic_vector(first) & "0000";
          len_u   <= last - first(1 downto 0);
          pos     <= first(1 downto 0);
          lpos    <= last;
          cur     <= sel;
          run     <= '1';
          high    <= '0';
          aw_pend <= '1';
          inc     := 1;
        end if;
        if m_bvalid_i = '1' then
          dec := 1;
        end if;
        bo <= bo + inc - dec;
        if rst_i = '1' then
          in_v    <= '0';
          in_r    <= '0';
          opened  <= "00";
          closed  <= x"00";
          wp      <= (others => "00");
          rp      <= (others => "00");
          run     <= '0';
          beat_v  <= '0';
          aw_pend <= '0';
          bo      <= 0;
        end if;
      end if;
    end process wr_p;

    -- pragma translate_off
    chk_p : process(clk_i)
    begin
      if rising_edge(clk_i) and rst_i = '0' then
        assert not (wf_wr = '1' and in_r = '1') report "sgpu_xf_seq: a write in the clock of a raster unit" severity failure;
        assert not (in_v = '1' and closed(4 * in_s + to_integer(in_b)) = '1')
          report "sgpu_xf_seq: a write into a closed block" severity failure;
        assert not (st = S_DONE and w_open = '1') report "sgpu_xf_seq: done with an open block" severity failure;
      end if;
    end process chk_p;
    -- pragma translate_on

    room_v     <= room(1);
    room_f     <= room(0);
    w_open     <= '1' when in_v = '1' or opened /= "00" or closed /= x"00" or beat_v = '1' else '0';
    wr_idle    <= '1' when w_open = '0' and aw_pend = '0' and bo = 0 else '0';
    aw_len     <= std_logic_vector(len_u) & '1';
    m_wdata_o  <= beat;
    m_wlast_o  <= beat_l;
    m_wvalid_o <= beat_v;
  end generate blocks_g;

  m_awaddr_o  <= wu(159 downto 128);
  m_awlen_o   <= "00000" & aw_len;
  m_awsize_o  <= "011";
  m_awburst_o <= "01";
  m_awcache_o <= "0011";
  m_awprot_o  <= "000";
  m_awvalid_o <= aw_pend;
  m_wstrb_o   <= x"FF";
  m_bready_o  <= '1';

  ---------------------------------------------------------------------------
  -- n_units into the write FIFO: OUT16 records (V), ITRI n_units (F), END
  ---------------------------------------------------------------------------
  -- V: the front record, then (two banks) the back record; the store with the front record
  -- (G_DPIPE: the write of an ITRI unit or of a clip record first)
  v_go        <= '1' when st = S_VRUN and v_out_valid = '1' and room_v = '1'
                          and (not G_DPIPE or (clip_write = '0' and it_wr = '0')) else '0';
  v_out_ready <= '1' when v_go = '1' and (not two_banks or back_ph = '1') else '0';
  vs_we       <= '1' when v_go = '1' and back_ph = '0' else '0';

  -- F: take an ITRI unit (write or lost)
  it_lost    <= lost3_r when G_RASTER and fobj.raster = '1' else lost_r;
  f_run      <= '1' when (not G_DPIPE and (st = S_FRUN or st = S_FWAIT)) or (G_DPIPE and fst /= FP_IDLE) else '0';
  it_take    <= '1' when f_run = '1' and f_it_valid = '1' and (it_lost = '1' or room_f = '1') else '0';
  it_wr      <= it_take and not it_lost;
  f_it_ready <= it_take;
  clip_ready <= '1' when clip_room = '0' or room_f = '1' else '0';
  clip_write <= '1' when G_CLIPLIST and fobj.clip = '1' and f_clip = '1'
                 and clip_room = '1' else '0';
  clip_held_o <= clip_held when G_CLIPLIST else '0';

  -- addresses of the units and the rules with n_units: registers (one clock after rout, n_units)
  ua_p : process(clk_i)
    variable a : unsigned(31 downto 0);
  begin
    if rising_edge(clk_i) then
      a := obj.oaddr + shift_left(rout, 4);
      fa_r <= a;
      a := obj.oaddr + shift_left(obj.nrec + rout, 4);
      ba_r <= a;
      a := out_r + shift_left(n_units, 4);
      ua_r <= a;
      clip_room <= '0';
      if clip_units < clip_len_r then
        clip_room <= '1';
      end if;
      ca_r <= clip_base_r + shift_left(clip_units, 4);   -- clip records have a distance of some clocks
      lost_r <= '0';
      if resize(n_units, 33) + 2 > resize(out_len_r, 33) then
        lost_r <= '1';
      end if;
      lost3_r <= '0';
      if resize(n_units, 33) + 3 > resize(out_len_r, 33) then
        lost3_r <= '1';
      end if;
      end_r <= '0';
      if resize(n_units, 33) < resize(out_len_r, 33) then
        end_r <= '1';
      end if;
      nrec_m1 <= obj.nrec - 1;
      -- the records of the F-pass and of the object do not fit (v_wait); a register: obj changes in S_DREAD,
      -- S_EXT_READ (and EXT2, not nrec), fobj_r in S_F, each at least one clock before S_V
      v_big <= '0';
      if resize(fobj_r.nrec(G_VSTORE_LOG2 downto 0), G_VSTORE_LOG2+2)
         + resize(obj.nrec(G_VSTORE_LOG2 downto 0), G_VSTORE_LOG2+2) > 2**G_VSTORE_LOG2 then
        v_big <= '1';
      end if;
      e_r <= f_xf_check(obj, G_LIGHT_V, G_TWO_SIDE, G_CLIPLIST, G_LIGHTS, G_VSTORE_LOG2,
                        G_VALPHA, G_ZFUNC, G_ALPHA_TEST, G_RASTER, G_FOG, G_FOG_EXP, G_POFS, G_COPY);
    end if;
  end process ua_p;

  -- the records of the F-pass and of the next object do not fit into the vertex store
  -- (the add and the compare drove the state and the read requests)
  v_wait <= '1' when G_DPIPE and fst /= FP_IDLE and v_big = '1' else '0';

  -- With G_DPIPE, v_go is 0 while a clip record or an ITRI unit is written. The writes of the three
  -- sources are then mutually exclusive by v_req and its two exclusions, and the choice of the data
  -- can test the clip record and the ITRI unit first: the same result, but the data and the write
  -- enable do not wait for v_go (which waits for it_wr, the F-pass state and the FIFO level).
  v_req <= '1' when st = S_VRUN and v_out_valid = '1' and room_v = '1' else '0';

  -- a unit of a copy descriptor is complete: write it, or count it as lost
  cp_take <= '1' when G_COPY and st = S_COPY and rec_full = '1' and (lost_r = '1' or room_f = '1') else '0';
  cp_wr   <= cp_take and not lost_r;
  v_in_valid <= '0' when G_COPY and st = S_COPY else rec_full;

  wf_p : process(all)
  begin
    wf_wr <= '0';
    wf_d  <= (others => '0');
    wf_x  <= (others => '0');
    if G_DPIPE then
      if clip_write = '1' then
        wf_wr <= '1';
        wf_d <= std_logic_vector(ca_r)
                & x"00000000" & std_logic_vector(clip_tri) & std_logic_vector(faddr) & std_logic_vector(n_units);
      elsif it_take = '1' and it_lost = '0' then
        wf_wr <= '1';
        wf_d <= std_logic_vector(ua_r) & f_it;
        if G_RASTER and fobj.raster = '1' then
          wf_x <= fobj.rpofs & '1' & fobj.rcont & fobj.rword;
        end if;
      elsif v_req = '1' then
        wf_wr <= '1';
        if back_ph = '0' then
          wf_d <= std_logic_vector(fa_r) & std_logic_vector(v_alpha) & v_cf & v_z & v_y & v_x;
        else
          wf_d <= std_logic_vector(ba_r) & std_logic_vector(v_alpha) & v_cb & v_z & v_y & v_x;
        end if;
        if G_WMERGE then
          wf_d(128) <= '1';   -- the address bits 3:0 are 0: here the stream of the records
        end if;
      elsif cp_wr = '1' then
        wf_wr <= '1';
        wf_d <= std_logic_vector(ua_r) & rec(127 downto 0);
      elsif st = S_END and end_r = '1' and ((G_WMERGE and room_f = '1') or (not G_WMERGE and wf_level < C_WFIFO)) then
        wf_wr <= '1';
        wf_d <= std_logic_vector(ua_r) & x"00000000000000000000000000000000";
      end if;
    elsif v_go = '1' then
      wf_wr <= '1';
      if back_ph = '0' then
        wf_d <= std_logic_vector(fa_r) & std_logic_vector(v_alpha) & v_cf & v_z & v_y & v_x;
      else
        wf_d <= std_logic_vector(ba_r) & std_logic_vector(v_alpha) & v_cb & v_z & v_y & v_x;
      end if;
      if G_WMERGE then
        wf_d(128) <= '1';   -- the address bits 3:0 are 0: here the stream of the records
      end if;
    elsif clip_write = '1' then
      wf_wr <= '1';
      wf_d <= std_logic_vector(ca_r)
              & x"00000000" & std_logic_vector(clip_tri) & std_logic_vector(faddr) & std_logic_vector(n_units);
    elsif it_take = '1' and it_lost = '0' then
      wf_wr <= '1';
      wf_d <= std_logic_vector(ua_r) & f_it;
      if G_RASTER and fobj.raster = '1' then
        wf_x <= fobj.rpofs & '1' & fobj.rcont & fobj.rword;
      end if;
    elsif cp_wr = '1' then
      wf_wr <= '1';
      wf_d <= std_logic_vector(ua_r) & rec(127 downto 0);
    elsif st = S_END and end_r = '1' and ((G_WMERGE and room_f = '1') or (not G_WMERGE and wf_level < C_WFIFO)) then
      wf_wr <= '1';
      wf_d <= std_logic_vector(ua_r) & x"00000000000000000000000000000000";
    end if;
  end process wf_p;

  -- pragma translate_off
  -- the registers give the values of the direct computation (simulation check)
  chk_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      if v_go = '1' then
        assert fa_r = obj.oaddr + shift_left(rout, 4) and ba_r = obj.oaddr + shift_left(obj.nrec + rout, 4)
          report "sgpu_xf_seq: record address register" severity failure;
      end if;
      if (wf_wr = '1' and st /= S_VRUN) or it_take = '1' or st = S_END then
        assert ua_r = out_r + shift_left(n_units, 4)
          and (lost_r = '1') = (resize(n_units, 33) + 2 > resize(out_len_r, 33))
          and (lost3_r = '1') = (resize(n_units, 33) + 3 > resize(out_len_r, 33))
          and (end_r = '1') = (resize(n_units, 33) < resize(out_len_r, 33))
          report "sgpu_xf_seq: unit address or rule register" severity failure;
      end if;
      if G_CLIPLIST and fobj.clip = '1' and f_clip = '1' then
        assert (clip_room = '1') = (clip_units < clip_len_r) report "sgpu_xf_seq: clip room register" severity failure;
      end if;
      if clip_write = '1' then
        assert ca_r = clip_base_r + shift_left(clip_units, 4) and clip_units < clip_len_r
          report "sgpu_xf_seq: clip record address register" severity failure;
      end if;
      if st = S_VRUN then
        assert nrec_m1 = obj.nrec - 1 report "sgpu_xf_seq: nrec_m1" severity failure;
      end if;
      assert (rem_z(0) = '1') = (rem_b(0) = 0) report "sgpu_xf_seq: rem_z" severity failure;
      assert (busy_r = '1') = (st /= S_IDLE) report "sgpu_xf_seq: busy_r" severity failure;
      -- the reservation of the read FIFO: words in the FIFO and words in flight
      assert rf_level + infl(0) <= C_RFIFO and lvl(C_S) + infl(C_S) <= C_RFIFO - (C_RFIFO - C_XFIFO) * C_S report "sgpu_xf_seq: read FIFO reservation" severity failure;
      if st = S_DCHK then
        assert e_r = f_xf_check(obj, G_LIGHT_V, G_TWO_SIDE, G_CLIPLIST, G_LIGHTS,
                                G_VSTORE_LOG2, G_VALPHA, G_ZFUNC, G_ALPHA_TEST, G_RASTER, G_FOG, G_FOG_EXP, G_POFS, G_COPY)
          report "sgpu_xf_seq: check register" severity failure;
      end if;
    end if;
  end process chk_p;
  -- pragma translate_on

  ---------------------------------------------------------------------------
  -- records into the V-pass
  ---------------------------------------------------------------------------
  rf_rd <= '1' when ((st = S_DREAD or st = S_EXT_READ or st = S_EXT2_READ) and rf_v = '1')
                    or ((st = S_VRUN or (G_COPY and st = S_COPY)) and rf_v = '1' and rec_full = '0')
                    or (not G_DPIPE and f_ix_ready = '1') else '0';

  ---------------------------------------------------------------------------
  -- sequencer
  ---------------------------------------------------------------------------
  seq_p : process(clk_i)
    variable o, ot : xf_obj_t;
    variable kx    : natural range 0 to 7;
    variable any_v : std_logic;
    variable bytes : unsigned(35 downto 0);
    variable nb    : unsigned(3 downto 0);
    variable vi    : natural;

    -- the request of the index stream of obj
    procedure index_request is
    begin
      if obj.itype /= C_XF_IDX_NONE then
        case obj.itype is
          when "01"   => bytes := resize(obj.nidx, 36);
          when "10"   => bytes := shift_left(resize(obj.nidx, 36), 1);
          when others => bytes := shift_left(resize(obj.nidx, 36), 4);
        end case;
        bytes    := bytes + resize(obj.iaddr(2 downto 0), 36) + 7;
        rd_req(C_S)   <= '1';
        rd_addr(C_S)  <= obj.iaddr(31 downto 3) & "000";
        rd_beats(C_S) <= resize(shift_right(bytes, 3), 32);
      end if;
    end procedure index_request;
  begin
    if rising_edge(clk_i) then
      rd_req    <= (others => '0');
      done      <= '0';
      chain_p   <= '0';
      f_start_r <= '0';
      dl_we     <= (others => '0');
      mw_we     <= (others => '0');
      ext2_we   <= '0';

      inc(2 to 20) <= (others => "000");
      if st /= S_IDLE then
        inc(2) <= "001";
      end if;
      if (st = S_V and v_wait = '0') or st = S_VRUN then
        inc(19) <= "001";
      end if;
      if st = S_F or st = S_FRUN or st = S_FWAIT or (G_DPIPE and fst /= FP_IDLE) then
        inc(20) <= "001";
      end if;

      -- V-pass records: assemble the beats
      if st = S_VRUN and rf_v = '1' and rec_full = '0' then
        rec(64*rec_b+63 downto 64*rec_b) <= rf_q;
        if (obj.rtype = "00" and rec_b = 3) or (obj.rtype /= "00" and rec_b = 1) then
          rec_b    <= 0;
          rec_full <= '1';
        else
          rec_b <= rec_b + 1;
        end if;
      end if;
      if G_COPY and st = S_COPY then
        -- two beats are a unit; ua_r and lost_r have the value of n_units again when the next unit is complete
        if rf_v = '1' and rec_full = '0' then
          rec(64*(rec_b mod 2)+63 downto 64*(rec_b mod 2)) <= rf_q;
          rec_b <= (rec_b + 1) mod 2;
          if rec_b = 1 then
            rec_full <= '1';
          end if;
        end if;
        if cp_take = '1' then
          rec_full <= '0';
          rin      <= rin - 1;             -- the units to copy
          if lost_r = '1' then
            inc(17)  <= "001";
            lost_any <= '1';
          else
            n_units <= n_units + 1;
          end if;
        end if;
      end if;
      if v_in_valid = '1' and v_in_ready = '1' then
        rec_full <= '0';
        rin      <= rin + 1;
      end if;

      -- V-pass output
      if v_go = '1' then
        if two_banks and back_ph = '0' then
          back_ph <= '1';
        else
          back_ph <= '0';
        end if;
        if v_out_ready = '1' then
          rout   <= rout + 1;
        end if;
      end if;
      -- the counters of the V-pass output
      if v_out_ready = '1' then
        inc(3) <= "001";
        inc(4) <= '0' & v_ovf_in;
        inc(5) <= v_ovf_mat;
        if v_why = "01" then inc(6) <= "001"; end if;
        if v_why = "10" then inc(7) <= "001"; end if;
        if v_why = "11" then inc(8) <= "001"; end if;
        if v_far = '1' then inc(9) <= "001"; end if;
      end if;

      -- F-pass counters
      if f_face = '1' then inc(10) <= "001"; end if;
      if f_cull = '1' then inc(11) <= "001"; end if;
      if f_outside = '1' then inc(12) <= "001"; end if;
      if f_clip = '1' then inc(13) <= "001"; end if;
      if G_CLIPLIST and fobj.clip = '1' and f_clip = '1' then
        clip_units <= clip_units + 1;
      end if;
      if f_oovf = '1' then inc(14) <= "001"; end if;
      if f_idx_bad = '1' then inc(16) <= "001"; end if;
      if it_take = '1' then
        if it_lost = '1' then
          inc(17)  <= "001";
          lost_any <= '1';
        elsif G_RASTER and fobj.raster = '1' then
          n_units <= n_units + 2;
        else
          n_units <= n_units + 1;
        end if;
      end if;

      case st is
        when S_IDLE =>
          if start_i = '1' then
            lost_any <= '0';
            n_units <= (others => '0');
            addr  <= job_i(31 downto 6) & "000000";
            chain <= chain_i;
            -- The output and clip areas are taken at the start: the
            -- registers can be written for the next job while busy.
            out_r       <= out_i;
            out_len_r   <= out_len_i;
            clip_base_r <= clip_base_i;
            clip_len_r  <= clip_len_i;
            clip_units <= (others => '0');
            clip_hold <= clip_hold_i;
            clip_held <= '0';
            nobj  <= (others => '0');
            req   <= '1';
            busy_r <= '1';
            st    <= S_GRANT;
          end if;

        when S_GRANT =>
          if grant_i = '1' then
            st <= S_DESC;
          end if;

        when S_DESC =>
          -- (the object is not used after the end)
          rd_addr(0)  <= addr;
          rd_beats(0) <= to_unsigned(32, 32);
          wsel     <= (0 => '1', others => '0');
          obj      <= f_xf_obj_init;
          if addr = 0 or nobj = 65536 then
            if not G_DPIPE or fst = FP_IDLE then
              st <= S_END;
            end if;
          else
            rd_req(0) <= '1';
            nobj     <= nobj + 1;
            st       <= S_DREAD;
          end if;

        when S_DREAD =>
          if rf_v = '1' then
            o := obj;
            for j in 0 to 31 loop
              if wsel(j) = '1' then
                o := f_xf_word(o, 2*j, rf_q(31 downto 0));
                o := f_xf_word(o, 2*j+1, rf_q(63 downto 32));
                if j >= 2 and j <= 9 then
                  mw_row <= to_unsigned((2*j-4) / 4, 2);
                  for h in 0 to 1 loop
                    mw_we((2*j+h) mod 4) <= '1';
                    mw_d((2*j+h) mod 4)  <= rf_q(32*h+31 downto 32*h);
                  end loop;
                end if;
                if j >= 16 and j <= 27 then
                  for h in 0 to 1 loop
                    dl_we((2*j+h-32) mod 3) <= '1';
                    dl_k((2*j+h-32) mod 3)  <= to_unsigned((2*j+h-32) / 3, 4);
                    dl_d((2*j+h-32) mod 3)  <= rf_q(32*h+31 downto 32*h);
                  end loop;
                end if;
              end if;
            end loop;
            obj  <= o;
            wsel <= '0' & wsel(0 to 30);
            if wsel(31) = '1' then
              st <= S_DWAIT;
            end if;
          end if;

        when S_DWAIT =>
          -- the check of the complete object into e_r
          st <= S_DCHK;

        when S_DCHK =>
          inc(18) <= "001";
          rd_addr(0)  <= addr + 256;        -- the request of EXT (only rd_req waits for the checks)
          rd_beats(0) <= to_unsigned(32, 32);
          if axi_err(0) = '1' then
            -- a read error: the descriptor data is not used, the job ends (S_DESC with the address 0)
            inc(15) <= "001";
            addr    <= (others => '0');
            st      <= S_DESC;
          elsif e_r /= "00000" or (obj.ext = '1' and (not G_LIGHT_SPEC or
                                                     (obj.flags(C_XF_LIGHT_V) = '0' and not (G_FOG and obj.fog = '1'))))
            or (obj.ext2 = '1' and (not G_LIGHT_FULL or obj.ext = '0' or obj.flags(C_XF_LIGHT_F) = '1')) then
            inc(15) <= "001";
            addr    <= obj.nxt;
            st      <= S_DESC;
          elsif G_COPY and obj.copy = '1' then
            st <= S_CSTART;
          elsif G_LIGHT_SPEC and obj.ext = '1' then
            rd_req(0) <= '1';
            wsel <= (0 => '1', others => '0');
            rsv_p <= (others => '0');
            st <= S_EXT_READ;
          else
            st <= S_V;
          end if;

        when S_EXT_READ =>
          if rf_v = '1' then
            o := obj;
            rsv_p <= (others => '0');
            for j in 0 to 31 loop
              if wsel(j) = '1' then
                for h in 0 to 1 loop
                  ot := obj;
                  ot.rsv := '0';
                  ot := f_xf_spec_word(ot, 2*j+h, rf_q(32*h+31 downto 32*h));
                  if ot.rsv = '1' then rsv_p(4*h + j/8) <= '1'; end if;
                end loop;
                o := f_xf_spec_word(o, 2*j, rf_q(31 downto 0));
                o := f_xf_spec_word(o, 2*j+1, rf_q(63 downto 32));
                if j >= 4 and j <= 15 then
                  for h in 0 to 1 loop
                    dl_we((2*j+h-8) mod 3) <= '1';
                    dl_k((2*j+h-8) mod 3)  <= to_unsigned(8 + (2*j+h-8) / 3, 4);
                    dl_d((2*j+h-8) mod 3)  <= rf_q(32*h+31 downto 32*h);
                  end loop;
                end if;
              end if;
            end loop;
            o.rsv := obj.rsv or (or rsv_p);
            obj <= o;
            wsel <= '0' & wsel(0 to 30);
            if wsel(31) = '1' then st <= S_EXT_CHECK; end if;
          end if;

        when S_EXT_CHECK =>
          rd_addr(0)  <= addr + 512;        -- the request of EXT2 (only rd_req waits for the checks)
          rd_beats(0) <= to_unsigned(64, 32);
          if obj.rsv = '1' or rsv_p /= x"00" then
            inc(15) <= "001";
            addr <= obj.nxt;
            st <= S_DESC;
          elsif G_LIGHT_FULL and obj.ext2 = '1' then
            rd_req(0) <= '1';
            ext2_c   <= (others => '0');
            st       <= S_EXT2_READ;
          else
            st <= S_V;
          end if;

        when S_EXT2_READ =>
          if rf_v = '1' then
            -- sgpu_xf_ext2_unpack: word pair ext2_c(2:0) of light ext2_c(5:3)
            kx := to_integer(ext2_c(5 downto 3));
            any_v := ext2_any;
            if ext2_c(2 downto 0) = 0 then
              any_v := '0';
              ext2_s <= '0';
            end if;
            if rf_q /= (63 downto 0 => '0') then
              any_v := '1';
            end if;
            ext2_any <= any_v;
            rsv_p <= (others => '0');
            obj.rsv <= obj.rsv or (or rsv_p);
            case to_integer(ext2_c(2 downto 0)) is
              when 1 =>                    -- w2, w3
                if rf_q(63) = '1' then rsv_p(0) <= '1'; end if;
              when 2 =>                    -- w4, w5
                if rf_q(31) = '1' or rf_q(63) = '1' then rsv_p(0) <= '1'; end if;
              when 3 =>                    -- w6, w7
                if rf_q(63) = '1' then rsv_p(0) <= '1'; end if;
                if rf_q /= (63 downto 0 => '0') then ext2_s <= '1'; end if;
              when 4 =>                    -- w8, w9
                obj.full_mask(kx) <= rf_q(32);
                obj.spot_mask(kx) <= rf_q(33);
                if unsigned(rf_q(31 downto 0)) > 128*65536 or rf_q(63 downto 34) /= (63 downto 34 => '0')
                  or (rf_q(33) = '0' and (ext2_s = '1' or rf_q(31 downto 0) /= x"00000000")) then
                  rsv_p(0) <= '1';
                end if;
              when 5 =>                    -- w10, w11
                if rf_q(63 downto 48) /= x"0000" then rsv_p(0) <= '1'; end if;
              when 6 =>                    -- w12, w13
                if rf_q /= (63 downto 0 => '0') then rsv_p(0) <= '1'; end if;
              when 7 =>                    -- w14, w15
                if rf_q /= (63 downto 0 => '0') then rsv_p(0) <= '1'; end if;
                if any_v = '1' and (obj.full_mask(kx) = '0' or kx >= to_integer(obj.nl)) then rsv_p(0) <= '1'; end if;
              when others => null;
            end case;
            ext2_we <= '1';
            ext2_k  <= ext2_c(5 downto 3);
            ext2_w  <= ext2_c(2 downto 0);
            ext2_d  <= rf_q;
            ext2_c  <= ext2_c + 1;
            if ext2_c = 63 then
              st <= S_EXT2_CHECK;
            end if;
          end if;

        when S_EXT2_CHECK =>
          if obj.rsv = '1' or rsv_p /= x"00" then
            inc(15) <= "001";
            addr <= obj.nxt;
            st <= S_DESC;
          else
            st <= S_V;
          end if;

        when S_V =>
          rec_full <= '0';
          rin     <= (others => '0');
          rout    <= (others => '0');
          rec_b   <= 0;
          back_ph <= '0';
          rd_addr(0) <= obj.vaddr;
          if obj.rtype = "00" then
            rd_beats(0) <= shift_left(obj.nrec, 2);
          else
            rd_beats(0) <= shift_left(obj.nrec, 1);
          end if;
          if v_wait = '1' then
            null;
          elsif obj.nrec = 0 then
            st <= S_F;
          else
            rd_req(0)  <= '1';
            st <= S_VRUN;
          end if;

        when S_VRUN =>
          if v_out_ready = '1' and rout = nrec_m1 then
            st <= S_F;
            if G_FCHASE and chased = '1' then
              -- the F-pass of this object runs or is complete
              chased <= '0';
              f_open <= '0';
              vbase  <= vbase + obj.nrec(G_VSTORE_LOG2-1 downto 0);
              addr   <= obj.nxt;
              st     <= S_DESC;
            end if;
          elsif G_FCHASE and chased = '0' and fst = FP_IDLE and obj.nidx /= 0 and obj.itype /= "11" then
            index_request;
            fobj_r  <= obj;
            faddr_r <= addr;
            fbase   <= vbase;
            fst     <= FP_START;
            chased  <= '1';
            f_open  <= '1';
          end if;

        when S_F =>
          if G_DPIPE and fst /= FP_IDLE then
            null;                          -- the F-pass before
          elsif obj.nidx = 0 then
            addr <= obj.nxt;
            st   <= S_DESC;
          else
            index_request;
            if G_DPIPE then
              fobj_r  <= obj;
              faddr_r <= addr;
              fbase   <= vbase;
              vbase   <= vbase + obj.nrec(G_VSTORE_LOG2-1 downto 0);
              fst     <= FP_START;
              addr    <= obj.nxt;
              st      <= S_DESC;
              if obj.itype = "11" then     -- face records need the light unit and its object
                st <= S_FWAIT;
              end if;
            else
              f_start_r <= '1';
              st        <= S_FRUN;
            end if;
          end if;

        when S_CSTART =>
          -- copy descriptor: after the units of the F-pass before
          rec_full <= '0';
          rin      <= obj.nidx;
          rec_b    <= 0;
          rd_addr(0)  <= obj.vaddr;
          rd_beats(0) <= shift_left(obj.nidx, 1);
          if not G_DPIPE or fst = FP_IDLE then
            addr <= obj.nxt;
            if obj.nidx = 0 then
              st <= S_DESC;
            else
              rd_req(0) <= '1';
              st        <= S_COPY;
            end if;
          end if;

        when S_COPY =>
          if cp_take = '1' and rin = 1 then
            st <= S_DESC;
          end if;

        when S_FRUN =>
          -- the F-pass is busy from the clock after the start
          st <= S_FWAIT;

        when S_FWAIT =>
          if G_DPIPE then
            if fst = FP_IDLE then
              st <= S_DESC;
            end if;
          elsif f_busy = '0' and rd_idle = '1' and rf_v = '0' then
            addr <= obj.nxt;
            st   <= S_DESC;
          end if;

        when S_END =>
          if end_r = '0' or ((G_WMERGE and room_f = '1') or (not G_WMERGE and wf_level < C_WFIFO)) then
            st <= S_DRAIN;
          end if;

        when S_DRAIN =>
          if wr_idle = '1' and rd_idle = '1' and xd_idle = '1' then
            st <= S_DONE;
          end if;

        when S_DONE =>
          req     <= '0';
          done    <= '1';
          if G_CLIPLIST and clip_hold = '1' and clip_units /= 0 then
            clip_held <= '1';
          elsif axi_err = x"00" and (not G_CLIPLIST or lost_any = '0') then
            chain_p <= chain;
          end if;
          busy_r  <= '0';
          st      <= S_IDLE;
      end case;

      -- G_DPIPE: the F-pass of the object fobj
      if G_DPIPE then
        case fst is
          when FP_IDLE  => null;
          when FP_START =>                  -- (the object values of the F-pass are ready)
            f_start_r <= '1';
            fst       <= FP_RUN1;
          when FP_RUN1  => fst <= FP_RUN;    -- the F-pass is busy from the clock after the start
          when FP_RUN   =>
            if f_busy = '0' and xd_idle = '1' and ix_v = '0' and f_start_r = '0' then
              fst <= FP_IDLE;
            end if;
        end case;
      end if;

      if rst_i = '1' then
        chased    <= '0';
        f_open    <= '0';
        fst       <= FP_IDLE;
        clip_held <= '0';
        rec_full  <= '0';
        st  <= S_IDLE;
        req <= '0';
        busy_r <= '0';
      end if;
    end if;
  end process seq_p;

  busy_o    <= busy_r;
  done_o    <= done;
  chain_o   <= chain_p;
  req_o     <= req;
  axi_err_o <= axi_err;

  -- the counters (n_units and clip_units are also addresses, thus they stay registers)
  cnt_clr <= '1' when rst_i = '1' or (st = S_IDLE and start_i = '1') else '0';
  cnt_g : for k in 2 to 24 generate
    cnt_inc(3*(k+5)+2 downto 3*(k+5)) <= std_logic_vector(inc(k));
  end generate cnt_g;
  bank : entity work.sgpu_cnt_bank
    generic map (G_FIRST => 7, G_LAST => 25 + 4 * boolean'pos(G_PROFILE))
    port map (clk_i => clk_i, clr_i => cnt_clr, inc_i => cnt_inc, rd_i => cnt_rd_i, a_i => cnt_a_i, q_o => cnt_q);
  cnt_p : process(clk_i)
  begin
    if rising_edge(clk_i) then
      cnt_sel(0) <= '1' when cnt_a_i = 5 else '0';
      cnt_sel(1) <= '1' when cnt_a_i = 6 else '0';
    end if;
  end process cnt_p;
  cnt_o <= std_logic_vector(n_units) when cnt_sel(0) = '1' else
           std_logic_vector(clip_units) when cnt_sel(1) = '1' else cnt_q;

  profile_g : if G_PROFILE generate
    profile_p : process(clk_i)
    begin
      if rising_edge(clk_i) then
        inc(21 to 24) <= (others => "000");
        if st = S_VRUN then
          if v_in_ready = '1' and rec_full = '0' and rin < obj.nrec and rf_v = '0'
             and (not G_VPIPE or v_busy = '0') then
            inc(21) <= "001";                -- wait for the input
          elsif v_busy = '1' and v_out_valid = '0' then
            inc(22) <= "001";                -- work
            inc(24)(0) <= m_rvalid_i or (m_wvalid_o and m_wready_i);   -- and a bus transfer
          elsif v_out_valid = '1' and room_v = '0' then
            inc(23) <= "001";                -- wait for the output
          end if;
        end if;
        if rst_i = '1' then
          inc(21 to 24) <= (others => "000");
        end if;
      end if;
    end process profile_p;
  end generate profile_g;

end architecture rtl;
