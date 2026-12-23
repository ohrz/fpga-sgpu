# Options of the SGPU

Each option is a generic of `sgpu_core` (`firmware/common/sgpu/rtl/top/sgpu_core.vhd`) and is off by default. The
column Zybo is the value in `firmware/targets/zybo-z7-20/scripts/2025.2/sgpu_config.tcl`. The wrapper
`zybo_sgpu_video.vhd` always sets `G_HW_SETUP`, `G_ZBUFFER`, `G_GOURAUD` and `G_HW_SORT`.

- The wrappers of the other boards have the same values with these exceptions: `G_XF_B_OPEN` is 1, and `G_FAST_CLEAR`,
  `G_XF_B_DYN` and `G_XF_WMERGE` are off.
- An assertion stops the elaboration if a necessary option (column Needs) is missing.
- The driver reads the registers `CAPS`, `CAPS2` and `CAPS3` and uses only the options of the bitstream. The CPU does the
  work of a missing option, or the driver counts the draw call as unsupported ([GL_PROFILE.md](GL_PROFILE.md)
  section 4.11). Thus a small FPGA can use a small configuration with the same program.
- An option without a CAPS bit changes the speed or the area, not the function.

| Generic | Zybo | Needs | CAPS bit | Function |
|---|---|---|---|---|
| `G_HW_SETUP` | on | – | CAPS 0 | triangle setup in hardware |
| `G_ZBUFFER` | on | – | CAPS 1 | Z16 line buffer, Z plane |
| `G_GOURAUD` | on | – | CAPS 2 | three color planes |
| `G_HW_SORT` | on | – | CAPS 3 | list sort |
| `G_HW_INDEX` | on | `G_HW_SORT`, `G_HW_SETUP` | CAPS 6 | indexed units, vertex banks |
| `G_HW_XFORM` | on | `G_HW_INDEX` | CAPS 7 | transform and light unit |
| `G_FILL_W` | 8 | – | CAPS 11:8 | pixels per fill clock |
| `G_MAX_ACTIVE` | 2048 | – | CAPS 31:16 | objects on one line |
| `G_HUD` | on | `G_PPC` 1 | CAPS 13 | HUD mask |
| `G_Z_FORWARD` | on | `G_ZBUFFER` | CAPS 14 | issue a Z word while an older write of the same word commits |
| `G_XF_PROFILE` | on | `G_HW_XFORM` | CAPS 15 | V-pass wait and compute counters |
| `G_Z_PACKED` | on | `G_ZBUFFER` | – | Z RAM as two 512 × 72 RAMB36 |
| `G_XF_SHARE_MUL` | on | `G_HW_XFORM` | – | projection shares a matrix lane |
| `G_XF_VALPHA` | on | `G_HW_XFORM` | CAPS2 21 | one blend alpha per triangle from the vertices |
| `G_XF_VPIPE` | on | `G_HW_XFORM` | – | pipelined V-pass |
| `G_XF_LPIPE` | on | `G_XF_VPIPE` | – | light of two vertices overlaps |
| `G_XF_DPIPE` | on | `G_HW_XFORM` | – | V-pass of a descriptor overlaps the F-pass before |
| `G_XF_LFAST` | on | `G_XF_LPIPE` | – | shorter light schedule |
| `G_XF_LTAIL` | on | `G_XF_LPIPE` | – | the next vertex starts while the end stage of the light works |
| `G_XF_LQUEUE` | on | `G_XF_LFAST`, `G_XF_LTAIL` | – | up to 4 vertices in the light unit: positional lights of consecutive vertices overlap, shorter schedule |
| `G_XF_LAHEAD` | on | `G_XF_LQUEUE` | – | the dot products and the specular power of the next vertex use the lane clocks that the end stage of the vertex before does not need |
| `G_XF_FCHASE` | on | `G_XF_DPIPE` | – | the F-pass follows the V-pass of its own descriptor and waits for the vertices of each triangle |
| `G_XF_COPY` | on | `G_HW_XFORM` | CAPS3 27 | copy descriptors: the unit copies entries of the CPU into its output list at their place in the frame (ARCHITECTURE.md 7.10) |
| `G_XF_PORT` | on | `G_HW_XFORM` | CAPS3 28 | own AXI port of the transform unit: a job runs while the sort of the frame before runs (ARCHITECTURE.md 7.10) |
| `G_XF_SHARE` | on | `G_XF_PORT` | CAPS3 29 | the list fetcher reads through the port of the transform unit (`sgpu_axi_rd_share`) |
| `G_XF_B_OPEN` | 4 | `G_XF_SHARE` | – | open read bursts of the transform unit at the shared port (default 1, 0: no limit) |
| `G_XF_B_DYN` | on | `G_XF_SHARE`, `G_XF_B_OPEN` > 1 | – | only 1 open burst while the FIFO of the list fetcher has less than 16 units (ARCHITECTURE.md 7.10) |
| `G_XF_WMERGE` | on | `G_HW_XFORM` | – | write bursts of the transform unit of up to 64 bytes, not 16 (ARCHITECTURE.md 7.10) |
| `G_XF_ALPHA_TEST` | on | `G_HW_XFORM` | CAPS2 29 | alpha test per triangle in the F-pass |
| `G_XF_CLIPX`, `G_XF_CLIPLIST` | on | `G_HW_XFORM` (LIST needs CLIPX) | CAPS2 23, 15 | clip codes, list of triangles for the CPU clip |
| `G_XF_LIGHT_SPEC` | on | `G_HW_XFORM` | CAPS2 14 | specular term |
| `G_XF_LIGHT_FULL` | on | `G_XF_LIGHT_SPEC` | CAPS2 28 | positional and spot lights |
| `G_XF_RASTER` | on | `G_HW_XFORM` | CAPS3 19 | raster fields of the T&L entries: each ITRI with a raster unit (logic, factor code, stencil, protected bytes) |
| `G_XF_FOG` | on | `G_XF_LIGHT_SPEC` | CAPS3 20 | GL_LINEAR fog: fifth matrix row (eye z), factor with one product, mix in the light end stage |
| `G_XF_FOG_EXP` | on | `G_XF_FOG` | CAPS3 21 | GL_EXP and GL_EXP2: the factor product indexes a table of 1,024 × 18 bits (one RAMB18) |
| `G_POLY_OFFSET` | on | `G_HW_SETUP`, `G_ZBUFFER` | CAPS3 22, 23 | `GL_POLYGON_OFFSET_FILL` in the setup: factor × max depth slope + units, limited to the depth range of the vertices. The transform unit passes the field (descriptor word 55) |
| `G_PACK_TRI` | on | `G_HW_INDEX`, `G_HW_SETUP` | CAPS3 24 | the sort writes packed triangles (3 units for Z and G, not 7), the fetcher unpacks them |
| `G_PACK_FLAT` | on | `G_PACK_TRI`, `G_HW_XFORM` | – | small triangles with Z and one color have 2 units in the sorted list, not 3 (ARCHITECTURE.md 7.9) |
| `G_LATE_LIMIT` | on | `G_FOUR_LINES` | CAPS3 25 | register `WALK_LIMIT`: while the line walker is late, a line keeps only the first n active objects (ARCHITECTURE.md 16.4) |
| `G_LINE_SKIP` | on | `G_HW_SORT` | CAPS3 26 | `WALK_LIMIT` bit 16: when the active list is full, the list fetcher jumps to the first entry of the next line (ARCHITECTURE.md 16.4). Bit 17: also when the list or the setup is too slow for a line |
| `G_XF_TWO_SIDE` | on | `G_HW_XFORM` | CAPS2 16 | two-sided light (two banks) |
| `G_Z_FORWARD_2` | on | `G_ZBUFFER` | CAPS 14 | forwarding of the youngest Z write per lane |
| `G_SPLIT_COLOR` | on | – | – | color RAM in two parity banks, two ports |
| `G_FOUR_LINES` | on | `G_SPLIT_COLOR` | – | four color lines: a long line can borrow time |
| `G_ZFUNC` | on | `G_ZBUFFER` | CAPS2 22 | all eight depth functions |
| `G_COLOR_MASK` | on | `G_ZFUNC` | CAPS2 30 | TRAP byte protection |
| `G_LOGIC_OP` | on | `G_COLOR_MASK` | CAPS2 31 | all 16 color logic operations. Logic replaces blending |
| `G_SCISSOR` | on | `G_HW_SETUP`, `G_COLOR_MASK` | CAPS3 0 | 11-bit horizontal bounds in the TRAP switch unit |
| `G_STENCIL` | on | `G_COLOR_MASK` | CAPS3 1 | one-bit stencil compare, clear, KEEP/ZERO/REPLACE/INVERT |
| `G_STENCIL_BITS` | 8 | `G_STENCIL` | CAPS3 15:12 | n-bit stencil: all 8 functions, value and write masks, KEEP/ZERO/REPLACE/INCR/DECR/INVERT. 16 GL states per frame in a table (0x290 .. 0x298, taken at the list swap) |
| `G_STENCIL_BRAM` (fill unit) | on | `G_STENCIL_BITS` > 1 | – | the n-bit stencil line in one RAMB36 (read two clocks early, three forwards) instead of distributed RAM |
| `G_BLEND_FULL` | on | – | CAPS3 2 | all GL blend factor pairs per TRAP (code in continuation bits 11:5), two multipliers per channel |
| `G_TEXTURE` | off | `G_GOURAUD` | CAPS3 3, 7:4, 11:8 | one-bit glyph texture (256 × 64) per fill lane, TRAP continuation bit 12, u/v from the G planes, upload 0x0B0/0x0B4 |
| `G_TEX_A4` | off | `G_TEXTURE`, `G_BLEND_FULL` | CAPS3 16 | 4-bit coverage per texel (4 × the texture RAM). A textured TRAP with a blend code takes A·t·17/255 as source alpha (antialiased text) |
| `G_PATTERN` | on | `G_GOURAUD` | CAPS3 17 | procedural screen patterns (checker, stripes, grid, hatch, dots, Bayer, gradient) on textured TRAPs with a mode word in G plane 2, no RAM, a function of u/v per lane |
| `G_COLOR_HOLD` | on | `G_SPLIT_COLOR` | – | hold register for a color write that collides with a blend read |
| `G_LANE_HAZ` | on | `G_ZBUFFER` or `G_GOURAUD` | – | a word of the fill unit waits for an older word of the same address only if both write a common pixel |
| `G_FAST_CLEAR` | on | – | – | the clear of a complete line takes one clock of the fill unit, not one for each word (ARCHITECTURE.md 8.1) |
| `G_WRITE_BACK` | off | `G_FOUR_LINES`, `G_SCISSOR` | CAPS3 30 | complete pictures through the DDR memory at overload, with a lower frame rate (ARCHITECTURE.md 23). Only the wrapper of the Zybo has it |
| `G_LB_QREG` | on | – | – | the read data of the fill port from the output registers of the line buffer RAMs (two clocks), no read register in the fill unit |
| `G_SETUP_STREAM` | 5 | `G_HW_SETUP` | – | number of plane dividers of the streaming setup (5 or 6), 0: the setup with 3 stages. Useful with `G_PACK_TRI` |
| `G_SETUP_FAST` | on | `G_HW_SETUP` | – | dividers skip leading zero digits |
| `G_XF_COORD_W` | 32 | `G_HW_XFORM` | CAPS2 7:0 | input coordinates 25 or 32 bits |
| `G_XF_LIGHTS` | 8 | `G_HW_XFORM` | CAPS2 11:8 | lights 1 to 8 |
| `G_XF_MULS` | 3 | `G_HW_XFORM` | CAPS2 19:18 | matrix products per clock: 1, 3, 12 |
| `G_XF_LMULS` | 3 | `G_HW_XFORM` | CAPS2 20 | light products per clock: 1, 3 |
| `G_XF_VSTORE` | 2048 | `G_HW_XFORM` | CAPS2 27:24 | vertex store records (power of 2) |
| `G_DIAGNOSTICS` | off | not with `G_FOUR_LINES` | – | test rectangles, video pattern, input CRC |

The generics for the size and the video timing are in [ARCHITECTURE.md](ARCHITECTURE.md) section 18.

## Useful configurations

| Configuration | Generics | Work of the CPU |
|---|---|---|
| Span renderer | none | setup, sort, transform, light |
| Setup | `G_HW_SETUP` | sort, transform, light (flat triangles without depth) |
| Depth and color | + `G_ZBUFFER`, `G_GOURAUD` | sort, transform, light |
| Sort | + `G_HW_SORT` | transform, light, list |
| Index | + `G_HW_INDEX` | transform, light, indexed list |
| Transform | + `G_HW_XFORM` | GL state, descriptors, light set-up, clip |
| Zybo Z7-20, ZCU106, KR260, RK7100 | all options with the value "on" in the table (exceptions of the other boards: see above) | the same, and no fall back for fog, stencil, logic operation, color mask, blend factors and polygon offset |
