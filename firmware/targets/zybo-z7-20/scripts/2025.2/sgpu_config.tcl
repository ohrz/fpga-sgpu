# Options of the SGPU for the Zybo Z7-20 (generics of hdl/zybo_sgpu_video.vhd, the names are those of sgpu_core).
# doc/OPTIONS.md tells what each one does.

set sgpu_config {
  G_MAX_WIDTH 1920
  G_H_ACTIVE 1920  G_H_FP 88  G_H_SYNC 44  G_H_BP 148
  G_V_ACTIVE 1080  G_V_FP 4   G_V_SYNC 5   G_V_BP 36

  G_FILL_W 8
  G_MAX_ACTIVE 2048
  G_STENCIL_BITS 8
  G_SETUP_STREAM 5
  G_HUD true

  G_HW_INDEX true
  G_HW_XFORM true
  G_Z_FORWARD true
  G_XF_PROFILE true
  G_Z_PACKED true
  G_XF_SHARE_MUL true
  G_XF_VALPHA true
  G_XF_VPIPE true
  G_XF_LPIPE true
  G_XF_DPIPE true
  G_Z_FORWARD_2 true
  G_ZFUNC true
  G_SPLIT_COLOR true
  G_FOUR_LINES true
  G_COLOR_HOLD true
  G_XF_ALPHA_TEST true
  G_XF_CLIP true
  G_XF_LIGHT_SPEC true
  G_XF_LIGHT_FULL true
  G_XF_TWO_SIDE true
  G_SETUP_FAST true
  G_XF_LFAST true
  G_XF_LTAIL true
  G_XF_COPY true
  G_XF_LQUEUE true
  G_XF_LAHEAD true
  G_XF_FCHASE true
  G_BLEND_FULL true
  G_COLOR_MASK true
  G_LOGIC_OP true
  G_SCISSOR true
  G_STENCIL true
  G_PATTERN true
  G_XF_RASTER true
  G_XF_FOG true
  G_XF_FOG_EXP true
  G_POLY_OFFSET true
  G_PACK_TRI true
  G_PACK_FLAT true
  G_FAST_CLEAR true
  G_LATE_LIMIT true
  G_LINE_SKIP true
  G_LANE_HAZ true
  G_XF_PORT true
  G_XF_SHARE true
  G_XF_B_OPEN 4
  G_XF_B_DYN true
  G_XF_WMERGE true
}

# block RAM and DSP places (file in constraints/, empty: free placement)
set sgpu_macro_loc zybo-z7-20_sgpu_macros.tcl
