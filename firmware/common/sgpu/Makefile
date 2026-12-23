# -----------------------------------------------------------------------------
# File       : Makefile
# Project    : Simple GPU (vhdl-sgpu)
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Description: Analysis and unit test flow (NVC or GHDL). Each vhdl_analyze_order file is
#              the source of truth. Its paths are relative to its directory.
#              NVC is the default (about 20 times faster). SIM=ghdl selects GHDL.
#              Each simulator has its own work library.
# -----------------------------------------------------------------------------

.DEFAULT_GOAL := all

ANALYSIS_STAGES := \
	rtl/lib \
	rtl/pkg \
	rtl/linebuf \
	rtl/video \
	rtl/pixel \
	rtl/fill \
	rtl/geometry \
	rtl/list \
	rtl/control \
	rtl/top \
	tb/pkg \
	tb/unit \
	tb/frame

# SIM selects the simulator: nvc (default, faster) or ghdl.
SIM ?= nvc
ifeq ($(filter $(SIM),ghdl nvc),)
$(error SIM must be ghdl or nvc, not '$(SIM)')
endif
SIM_SUFFIX := $(if $(filter nvc,$(SIM)),-nvc,)

SIM_PATH          ?= sim
LIBRARY_WORK      ?= $(SIM_PATH)/work$(SIM_SUFFIX)
ANALYSIS_MANIFEST ?= $(LIBRARY_WORK)/.analysis-manifest
RUN_ROOT          ?= $(SIM_PATH)/runs$(SIM_SUFFIX)
SEED              ?= 7

GHDL          ?= ghdl
NVC           ?= nvc
VHDL_STANDARD ?= 08

GHDL_ANALYZE_OPTIONS ?= -fexplicit -frelaxed-rules --no-vital-checks --warn-binding --mb-comments
GHDL_RUN_OPTIONS     ?= --ieee-asserts=disable-at-0
GHDL_COMMON_OPTIONS   = --std=$(VHDL_STANDARD) --ieee=synopsys
GHDL_PARAMS           = $(GHDL_COMMON_OPTIONS) --workdir=$(LIBRARY_WORK) -P$(LIBRARY_WORK) $(GHDL_ANALYZE_OPTIONS)

NVC_ANALYZE_OPTIONS ?= --relaxed
NVC_ELAB_OPTIONS    ?= --jit --no-save
NVC_RUN_OPTIONS     ?=
NVC_COMMON_OPTIONS   = --std=20$(VHDL_STANDARD) --ieee-warnings=off-at-0 -H 256m

SIM_TOOL := $(if $(filter nvc,$(SIM)),$(NVC),$(GHDL))
ifeq ($(SIM),nvc)
ANALYZE_CMD = "$(NVC)" $(NVC_COMMON_OPTIONS) --work=work:$(LIBRARY_WORK) -a $(NVC_ANALYZE_OPTIONS)
else
ANALYZE_CMD = "$(GHDL)" -a $(GHDL_PARAMS)
endif

SEPARATOR := ------------------------------------------------------------------------------

.PHONY: all compile clean help library check-sim sim test-unit

help:
	@printf 'Targets:\n'
	@printf '  all / compile     analyze all stages (SIM=%s)\n' "$(SIM)"
	@printf '  sim / test-unit   run all unit tests (SIM=%s)\n' "$(SIM)"
	@printf '  SIM=ghdl          use GHDL, not NVC (NVC is the default; each has its own library and runs)\n'
	@printf '  clean             remove $(SIM_PATH)/work and $(SIM_PATH)/runs\n'
	@printf 'Unit tests: %s\n' "$(if $(SIM_UNIT_TARGETS),$(SIM_UNIT_TARGETS),none)"

check-sim:
	@command -v "$(SIM_TOOL)" >/dev/null 2>&1 || { \
		printf 'error: the simulator %s is not available: %s\n' "$(SIM)" "$(SIM_TOOL)" >&2; exit 2; }

library: check-sim
ifeq ($(SIM),nvc)
	@set -eu; test -f "$(LIBRARY_WORK)/_NVC_LIB" || { \
		mkdir -p "$(dir $(LIBRARY_WORK))"; \
		"$(NVC)" $(NVC_COMMON_OPTIONS) --work=work:$(LIBRARY_WORK) --init; }; \
		rm -f "$(ANALYSIS_MANIFEST)"
else
	@set -eu; mkdir -p "$(LIBRARY_WORK)"; rm -f "$(ANALYSIS_MANIFEST)"
endif

# Check the complete order file before the first analysis of the stage.
define ANALYZE_STAGE
@set -eu; \
	stage="$(1)"; order="$$stage/vhdl_analyze_order"; \
	if test ! -r "$$order"; then \
		printf 'error: analysis stage %s has no readable order file %s\n' "$$stage" "$$order" >&2; exit 2; \
	fi; \
	line=0; \
	while IFS= read -r entry || test -n "$$entry"; do \
		line=$$((line + 1)); \
		case "$$entry" in ""|\#*) continue ;; esac; \
		if test ! -r "$$stage/$$entry"; then \
			printf 'error: %s:%s: missing VHDL entry %s\n' "$$order" "$$line" "$$entry" >&2; exit 2; \
		fi; \
	done < "$$order"; \
	printf '%s\n' "$(SEPARATOR)"; \
	printf 'Analyzing stage %s from %s\n' "$$stage" "$$order"; \
	manifest="$(ANALYSIS_MANIFEST)"; \
	line=0; \
	while IFS= read -r entry || test -n "$$entry"; do \
		line=$$((line + 1)); \
		case "$$entry" in ""|\#*) continue ;; esac; \
		source="$$(realpath "$$stage/$$entry")"; \
		printf '  [%s:%s] %s\n' "$$stage" "$$line" "$$stage/$$entry"; \
		if test -f "$$manifest" && grep -qxF "$$source" "$$manifest"; then \
			printf '       reuse analyzed source %s\n' "$$source"; \
		else \
			$(ANALYZE_CMD) "$$source"; \
			printf '%s\n' "$$source" >> "$$manifest"; \
		fi; \
	done < "$$order"
endef

# One target for each stage, in a fixed chain.
STAGE_TARGETS := $(addprefix stage-,$(subst /,-,$(ANALYSIS_STAGES)))
.PHONY: $(STAGE_TARGETS)

define DEFINE_STAGE
stage-$(subst /,-,$(1)): $(2)
	$$(call ANALYZE_STAGE,$(1))
endef

$(foreach i,$(shell seq 1 $(words $(ANALYSIS_STAGES))),$(eval $(call DEFINE_STAGE,$(word $(i),$(ANALYSIS_STAGES)),$(if $(filter 1,$(i)),library,$(word $(shell expr $(i) - 1),$(STAGE_TARGETS))))))

all: $(lastword $(STAGE_TARGETS))
compile: all

# -----------------------------------------------------------------------------
# Test runs. sim-<test> writes a
# wave file, run-<test> does not. Each run has its own copy of the library in
# $(RUN_ROOT)/<test>/<variant>-seed-<SEED>/work, the outputs (wave, PPM, text)
# go to .../out. The test benches find .../out through the generic G_OUT_DIR.
# -----------------------------------------------------------------------------

define RUN_ENTITY_EVAL
@set -eu; \
	run_root="$(RUN_ROOT)/$(1)/$(2)-seed-$(SEED)"; \
	run_work="$$$$run_root/work"; run_out="$$$$run_root/out"; \
	rm -rf "$$$$run_root"; mkdir -p "$$$$run_work" "$$$$run_out"; \
	cp -a "$(LIBRARY_WORK)/." "$$$$run_work/"; \
	printf 'Running $(3) $(4) with $(SIM) in %s\n' "$$$$run_root"; \
	$(if $(filter nvc,$(SIM)),$(call RUN_NVC,$(3),$(4),$(5)),$(call RUN_GHDL,$(3),$(4),$(5)))
endef

# $(1) entity, $(2) generics, $(3) wave file. The callers set run_work and run_out.
define RUN_GHDL
"$(GHDL)" -r $(GHDL_COMMON_OPTIONS) --workdir="$$$$run_work" -P"$$$$run_work" \
		$(GHDL_ANALYZE_OPTIONS) $(1) $(2) -gG_SEED=$(SEED) -gG_OUT_DIR="$$$$run_out" $(GHDL_RUN_OPTIONS) \
		$(if $(3),--wave="$$$$run_out/$(3)",)
endef

define RUN_NVC
"$(NVC)" $(NVC_COMMON_OPTIONS) --work=work:"$$$$run_work" \
		-e $(NVC_ELAB_OPTIONS) $(2) -gG_SEED=$(SEED) -gG_OUT_DIR="$$$$run_out" $(1) \
		-r $(NVC_RUN_OPTIONS) \
		$(if $(3),--format=fst --wave="$$$$run_out/$(patsubst %.ghw,%.fst,$(3))",)
endef

# $(1) test name, $(2) run variant, $(3) entity, $(4) generics, $(5) wave file
define DEFINE_SIM_TARGET
.PHONY: sim-$(1) run-$(1)
sim-$(1): all
	$(call RUN_ENTITY_EVAL,$(1),$(2),$(3),$(4),$(5))
run-$(1): all
	$(call RUN_ENTITY_EVAL,run-$(1),$(2),$(3),$(4),)
endef

$(eval $(call DEFINE_SIM_TARGET,lb-ram,default,tb_sgpu_lb_ram,,tb_sgpu_lb_ram.ghw))
$(eval $(call DEFINE_SIM_TARGET,blend,default,tb_sgpu_blend,,tb_sgpu_blend.ghw))
$(eval $(call DEFINE_SIM_TARGET,blend-factors,default,tb_sgpu_blend_factors,,))
$(eval $(call DEFINE_SIM_TARGET,fill-unit,default,tb_sgpu_fill_unit,,tb_sgpu_fill_unit.ghw))
$(eval $(call DEFINE_SIM_TARGET,stencil-line,default,tb_sgpu_stencil_line,,))
$(eval $(call DEFINE_SIM_TARGET,pattern-eq,default,tb_sgpu_pattern_eq,,))
# shared read port of the list fetcher and the transform unit: one open burst of the unit, and the limit that changes (G_XF_B_DYN)
$(eval $(call DEFINE_SIM_TARGET,rd-share,default,tb_sgpu_axi_rd_share,,))
$(eval $(call DEFINE_SIM_TARGET,rd-share-dyn,dyn,tb_sgpu_axi_rd_share,-gG_B_OPEN=4 -gG_B_DYN=true -gG_OPEN_LOG2=3,))
$(eval $(call DEFINE_SIM_TARGET,s01,small,tb_sgpu_s01,-gG_FORMAT=0,tb_sgpu_s01.ghw))
$(eval $(call DEFINE_SIM_TARGET,s01-720p,720p,tb_sgpu_s01,-gG_FORMAT=1,))

# -----------------------------------------------------------------------------
# Test data of M2: display lists (sw/tools/sgpu_list_gen.py) and the overlay of
# the reference renderer (sw/libsgpu, sw/tools/sgpu_ref_render.c), as text for
# the test benches. The name of a list is <case>-<width>x<height>.
# -----------------------------------------------------------------------------
DATA_DIR   ?= $(SIM_PATH)/data
CC         ?= cc
PYTHON     ?= python3
REF_RENDER := $(DATA_DIR)/sgpu_ref_render
REF_SRC    := sw/libsgpu/sgpu_ref.c sw/libsgpu/sgpu_tri.c sw/tools/sgpu_ref_render.c

$(REF_RENDER): $(REF_SRC) sw/libsgpu/sgpu_ref.h sw/libsgpu/sgpu_list.h sw/libsgpu/sgpu_tri.h
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -Wall -Wextra -std=c11 -Isw/libsgpu $(REF_SRC) -lm -o $@

# $(1) list name, $(2) case, $(3) width, $(4) height
define DEFINE_LIST
$(DATA_DIR)/$(1).hex: sw/tools/sgpu_list_gen.py
	@mkdir -p "$(DATA_DIR)"
	$(PYTHON) sw/tools/sgpu_list_gen.py $(2) $(3) $(4) $(SEED) $(DATA_DIR)/$(1)
$(DATA_DIR)/$(1)_ovl.hex: $(DATA_DIR)/$(1).hex $(REF_RENDER)
	$(REF_RENDER) $(DATA_DIR)/$(1).bin $(3) $(4) $$@ $(DATA_DIR)/$(1)_ovl.ppm
endef

$(eval $(call DEFINE_LIST,s03-64x24,s03,64,24))
$(eval $(call DEFINE_LIST,rand120-1280x720,rand:120,1280,720))
$(eval $(call DEFINE_LIST,small4000-1280x720,small:4000,1280,720))
$(eval $(call DEFINE_LIST,rand40-64x24,rand:40,64,24))
$(eval $(call DEFINE_LIST,s03-1280x720,s03,1280,720))
$(eval $(call DEFINE_LIST,logic-64x24,logic,64,24))
$(eval $(call DEFINE_LIST,scissor-64x24,scissor,64,24))
$(eval $(call DEFINE_LIST,stencil-64x24,stencil,64,24))

# $(1) test name, $(2) list name, $(3) width, $(4) height, $(5) frames
define DEFINE_WALKER_TARGET
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_line_walker,-gG_LIST=$(DATA_DIR)/$(2).hex -gG_REF=$(DATA_DIR)/$(2)_ovl.hex -gG_W=$(3) -gG_H=$(4) -gG_FRAMES=$(5),)
sim-$(1) run-$(1): $(DATA_DIR)/$(2)_ovl.hex
endef

$(eval $(call DEFINE_WALKER_TARGET,walker,s03-64x24,64,24,3))
$(eval $(call DEFINE_WALKER_TARGET,walker-rand,rand120-1280x720,1280,720,2))
$(eval $(call DEFINE_WALKER_TARGET,walker-small,small4000-1280x720,1280,720,1))

$(eval $(call DEFINE_SIM_TARGET,fetch,default,tb_sgpu_list_fetch,-gG_LIST_A=$(DATA_DIR)/s03-64x24.hex -gG_LIST_B=$(DATA_DIR)/small4000-1280x720.hex,))
sim-fetch run-fetch: $(DATA_DIR)/s03-64x24.hex $(DATA_DIR)/small4000-1280x720.hex

# $(1) test name, $(2) format, $(3) list A, $(4) list B
define DEFINE_S03_TARGET
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_s03,-gG_FORMAT=$(2) -gG_LIST_A=$(DATA_DIR)/$(3).hex -gG_REF_A=$(DATA_DIR)/$(3)_ovl.hex -gG_LIST_B=$(DATA_DIR)/$(4).hex -gG_REF_B=$(DATA_DIR)/$(4)_ovl.hex,)
sim-$(1) run-$(1): $(DATA_DIR)/$(3)_ovl.hex $(DATA_DIR)/$(4)_ovl.hex
endef

$(eval $(call DEFINE_S03_TARGET,s03,0,s03-64x24,rand40-64x24))
$(eval $(call DEFINE_S03_TARGET,s03-720p,1,s03-1280x720,small4000-1280x720))

# B4: every logic opcode sees all four source/destination bit combinations.
$(eval $(call DEFINE_SIM_TARGET,s03-logic,2,tb_sgpu_s03,-gG_FORMAT=2 \
	-gG_LIST_A=$(DATA_DIR)/logic-64x24.hex -gG_REF_A=$(DATA_DIR)/logic-64x24_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/logic-64x24.hex -gG_REF_B=$(DATA_DIR)/logic-64x24_ovl.hex \
	-gG_ZBUFFER=true -gG_ZFUNC=true -gG_COLOR_MASK=true -gG_LOGIC_OP=true,))
sim-s03-logic run-s03-logic: $(DATA_DIR)/logic-64x24_ovl.hex
# C3/D1: list A horizontal scissor (switch unit, Z, Gouraud), list B one-bit
# stencil (tests, all operations, depth fail, same-word hazards, line banks).
$(eval $(call DEFINE_SIM_TARGET,s03-raster,2,tb_sgpu_s03,-gG_FORMAT=2 \
	-gG_LIST_A=$(DATA_DIR)/scissor-64x24.hex -gG_REF_A=$(DATA_DIR)/scissor-64x24_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/stencil-64x24.hex -gG_REF_B=$(DATA_DIR)/stencil-64x24_ovl.hex \
	-gG_HW_SETUP=true -gG_ZBUFFER=true -gG_GOURAUD=true -gG_ZFUNC=true \
	-gG_COLOR_MASK=true -gG_LOGIC_OP=true -gG_SCISSOR=true -gG_STENCIL=true \
	-gG_FILL_W=8 -gG_Z_FORWARD=true -gG_SPLIT_COLOR=true -gG_COLOR_HOLD=true -gG_FOUR_LINES=true,))
sim-s03-raster run-s03-raster: $(DATA_DIR)/scissor-64x24_ovl.hex $(DATA_DIR)/stencil-64x24_ovl.hex

# Lists whose reference needs extra sgpu_ref_render options $(5) (texture
# -t/-t4, stencil table -s; the generator writes those files with the list).
define DEFINE_LIST_REF
$(DATA_DIR)/$(1).hex: sw/tools/sgpu_list_gen.py
	@mkdir -p "$(DATA_DIR)"
	$(PYTHON) sw/tools/sgpu_list_gen.py $(2) $(3) $(4) $(SEED) $(DATA_DIR)/$(1)
$(DATA_DIR)/$(1)_ovl.hex: $(DATA_DIR)/$(1).hex $(REF_RENDER)
	$(REF_RENDER) $(5) $(DATA_DIR)/$(1).bin $(3) $(4) $$@ $(DATA_DIR)/$(1)_ovl.ppm
endef
$(eval $(call DEFINE_LIST,blend-64x24,blend,64,24))
$(eval $(call DEFINE_LIST_REF,glyph-64x24,glyph,64,24,-t $(DATA_DIR)/glyph-64x24_tex.bin 8 6))
$(eval $(call DEFINE_LIST_REF,glyph4-64x24,glyph4,64,24,-t4 $(DATA_DIR)/glyph4-64x24_tex.bin 8 6))
$(eval $(call DEFINE_LIST_REF,stencil8-64x24,stencil8,64,24,-s $(DATA_DIR)/stencil8-64x24_stab.bin 8))
$(eval $(call DEFINE_LIST_REF,stencil8f-64x24,stencil8f,64,24,-s $(DATA_DIR)/stencil8f-64x24_stab.bin 8))
$(eval $(call DEFINE_LIST_REF,pattern-64x24,pattern,64,24,-p))

S03_RASTER_ALL := -gG_HW_SETUP=true -gG_ZBUFFER=true -gG_GOURAUD=true -gG_ZFUNC=true \
	-gG_COLOR_MASK=true -gG_LOGIC_OP=true -gG_SCISSOR=true -gG_STENCIL=true -gG_BLEND_FULL=true \
	-gG_FILL_W=8 -gG_Z_FORWARD=true -gG_SPLIT_COLOR=true -gG_COLOR_HOLD=true -gG_FOUR_LINES=true
# C4: all 72 blend factor pairs, byte masks, logic over a code, invalid codes, Gouraud.
$(eval $(call DEFINE_SIM_TARGET,s03-blend,2,tb_sgpu_s03,-gG_FORMAT=2 \
	-gG_LIST_A=$(DATA_DIR)/blend-64x24.hex -gG_REF_A=$(DATA_DIR)/blend-64x24_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/blend-64x24.hex -gG_REF_B=$(DATA_DIR)/blend-64x24_ovl.hex $(S03_RASTER_ALL),))
sim-s03-blend run-s03-blend: $(DATA_DIR)/blend-64x24_ovl.hex
# D3: one-bit and 4-bit glyph textures (scale, rotation, wrap, clip, Z, stencil, blend, mask, logic).
$(eval $(call DEFINE_SIM_TARGET,s03-glyph,2,tb_sgpu_s03,-gG_FORMAT=2 -gG_ZFAIL_A=true \
	-gG_LIST_A=$(DATA_DIR)/glyph-64x24.hex -gG_REF_A=$(DATA_DIR)/glyph-64x24_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/glyph-64x24.hex -gG_REF_B=$(DATA_DIR)/glyph-64x24_ovl.hex \
	-gG_TEXTURE=true -gG_TEX=$(DATA_DIR)/glyph-64x24_tex.hex $(S03_RASTER_ALL),))
sim-s03-glyph run-s03-glyph: $(DATA_DIR)/glyph-64x24_ovl.hex
$(eval $(call DEFINE_SIM_TARGET,s03-glyph4,2,tb_sgpu_s03,-gG_FORMAT=2 -gG_ZFAIL_A=true \
	-gG_LIST_A=$(DATA_DIR)/glyph4-64x24.hex -gG_REF_A=$(DATA_DIR)/glyph4-64x24_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/glyph4-64x24.hex -gG_REF_B=$(DATA_DIR)/glyph4-64x24_ovl.hex \
	-gG_TEXTURE=true -gG_TEX_A4=true -gG_TEX=$(DATA_DIR)/glyph4-64x24_tex.hex $(S03_RASTER_ALL),))
sim-s03-glyph4 run-s03-glyph4: $(DATA_DIR)/glyph4-64x24_ovl.hex
# D1: 8-bit stencil, state tables of list A and B (taken at the list swap).
$(eval $(call DEFINE_SIM_TARGET,s03-stencil8,2,tb_sgpu_s03,-gG_FORMAT=2 -gG_ZFAIL_A=true -gG_STENCIL_BITS=8 \
	-gG_LIST_A=$(DATA_DIR)/stencil8-64x24.hex -gG_REF_A=$(DATA_DIR)/stencil8-64x24_ovl.hex \
	-gG_STAB_A=$(DATA_DIR)/stencil8-64x24_stab.hex \
	-gG_LIST_B=$(DATA_DIR)/stencil8f-64x24.hex -gG_REF_B=$(DATA_DIR)/stencil8f-64x24_ovl.hex \
	-gG_STAB_B=$(DATA_DIR)/stencil8f-64x24_stab.hex $(S03_RASTER_ALL),))
sim-s03-stencil8 run-s03-stencil8: $(DATA_DIR)/stencil8-64x24_ovl.hex $(DATA_DIR)/stencil8f-64x24_ovl.hex
# D2: procedural patterns (each type, phase, clip, scissor, Z, stencil, blend, logic, mode 0).
$(eval $(call DEFINE_SIM_TARGET,s03-pattern,2,tb_sgpu_s03,-gG_FORMAT=2 -gG_ZFAIL_A=true \
	-gG_LIST_A=$(DATA_DIR)/pattern-64x24.hex -gG_REF_A=$(DATA_DIR)/pattern-64x24_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/pattern-64x24.hex -gG_REF_B=$(DATA_DIR)/pattern-64x24_ovl.hex \
	-gG_PATTERN=true $(S03_RASTER_ALL),))
sim-s03-pattern run-s03-pattern: $(DATA_DIR)/pattern-64x24_ovl.hex
test-unit: run-s03-logic run-s03-raster run-stencil-line run-s03-blend run-s03-glyph run-s03-glyph4 run-s03-stencil8 \
	run-s03-pattern run-pattern-eq

# -----------------------------------------------------------------------------
# Test data of M4 (S07): triangle lists from the normative C triangle setup
# (sw/libsgpu/sgpu_tri.c, generator sw/tools/sgpu_tri_gen.c) and the overlay
# of the reference renderer. The names and files are as in DEFINE_LIST:
# $(DATA_DIR)/<name>.hex, .bin, _ovl.hex, _ovl.ppm. check-tri runs the host
# check of the triangle setup (sw/tools/sgpu_tri_check.c).
# -----------------------------------------------------------------------------
TRI_GEN        := $(DATA_DIR)/sgpu_tri_gen
TRI_GEN_SRC    := sw/libsgpu/sgpu_tri.c sw/tools/sgpu_tri_gen.c
TRI_CHECK      := $(DATA_DIR)/sgpu_tri_check
TRI_CHECK_SRC  := sw/libsgpu/sgpu_tri.c sw/libsgpu/sgpu_ref.c sw/tools/sgpu_tri_check.c
TRI_CHECK_ARGS ?= -s 1
TRI_HDR        := sw/libsgpu/sgpu_tri.h sw/libsgpu/sgpu_ref.h sw/libsgpu/sgpu_list.h

$(TRI_GEN): $(TRI_GEN_SRC) $(TRI_HDR)
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -Wall -Wextra -std=c11 -Isw/libsgpu $(TRI_GEN_SRC) -lm -o $@

$(TRI_CHECK): $(TRI_CHECK_SRC) $(TRI_HDR)
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -Wall -Wextra -std=c11 -Isw/libsgpu $(TRI_CHECK_SRC) -lm -o $@

# $(1) list name, $(2) case, $(3) width, $(4) height, $(5) format (empty: v2, s, tri)
define DEFINE_TRI_LIST
$(DATA_DIR)/$(1).hex: $(TRI_GEN)
	@mkdir -p "$(DATA_DIR)"
	$(TRI_GEN) $(2) $(3) $(4) $(SEED) $(DATA_DIR)/$(1) $(5)
$(DATA_DIR)/$(1)_ovl.hex: $(DATA_DIR)/$(1).hex $(REF_RENDER)
	$(REF_RENDER) $(DATA_DIR)/$(1).bin $(3) $(4) $$@ $(DATA_DIR)/$(1)_ovl.ppm
endef

$(eval $(call DEFINE_TRI_LIST,s07-64x24,s07,64,24))
$(eval $(call DEFINE_TRI_LIST,s07-1280x720,s07,1280,720))
$(eval $(call DEFINE_TRI_LIST,mesh-1280x720,mesh:40:36,1280,720))
$(eval $(call DEFINE_TRI_LIST,dense-1280x720,mesh:100:36,1280,720))
# format v3 (M5): the same triangles as one TRAP with the switch unit (s) or as TRI entries (tri)
$(eval $(call DEFINE_TRI_LIST,s07s-64x24,s07,64,24,s))
$(eval $(call DEFINE_TRI_LIST,s07tri-64x24,s07,64,24,tri))
$(eval $(call DEFINE_TRI_LIST,s07s-1280x720,s07,1280,720,s))
$(eval $(call DEFINE_TRI_LIST,s07tri-1280x720,s07,1280,720,tri))
$(eval $(call DEFINE_TRI_LIST,meshs-1280x720,mesh:40:36,1280,720,s))
$(eval $(call DEFINE_TRI_LIST,meshtri-1280x720,mesh:40:36,1280,720,tri))
$(eval $(call DEFINE_TRI_LIST,denses-1280x720,mesh:100:36,1280,720,s))
$(eval $(call DEFINE_TRI_LIST,densetri-1280x720,mesh:100:36,1280,720,tri))

TRI_LISTS := s07-64x24 s07-1280x720 mesh-1280x720 dense-1280x720 \
             s07s-64x24 s07tri-64x24 s07s-1280x720 s07tri-1280x720 meshs-1280x720 meshtri-1280x720 \
             denses-1280x720 densetri-1280x720

# M4 tests with triangle lists: line walker (S07, meshes up to 246 active objects), list fetcher with 2-unit TRAP
# entries, S03 test bench on sgpu_core with a triangle list
$(eval $(call DEFINE_WALKER_TARGET,walker-s07,s07-64x24,64,24,3))
$(eval $(call DEFINE_WALKER_TARGET,walker-s07-720p,s07-1280x720,1280,720,1))
$(eval $(call DEFINE_WALKER_TARGET,walker-mesh,mesh-1280x720,1280,720,1))
$(eval $(call DEFINE_WALKER_TARGET,walker-dense,dense-1280x720,1280,720,1))
$(eval $(call DEFINE_SIM_TARGET,fetch-tri,tri,tb_sgpu_list_fetch,-gG_LIST_A=$(DATA_DIR)/s07-64x24.hex -gG_LIST_B=$(DATA_DIR)/mesh-1280x720.hex,))
sim-fetch-tri run-fetch-tri: $(DATA_DIR)/s07-64x24.hex $(DATA_DIR)/mesh-1280x720.hex
$(eval $(call DEFINE_S03_TARGET,s07,0,s07-64x24,s03-64x24))

.PHONY: tri-lists check-tri
tri-lists: $(patsubst %,$(DATA_DIR)/%_ovl.hex,$(TRI_LISTS))

check-tri: $(TRI_CHECK)
	$(TRI_CHECK) $(TRI_CHECK_ARGS)

.PHONY: sgpu-3d-demo
sgpu-3d-demo:
	OUT="$(abspath $(DATA_DIR))" sh sw/build.sh host lib demos

# Host check of the list builder (sgpu_list_build against the first implementation) and of the
# screen test sgpu_tri_visible (sw/tools/sgpu_list_check.c, optimizations C2 and C5).
LIST_CHECK      := $(DATA_DIR)/sgpu_list_check
LIST_CHECK_ARGS ?= -s 1

$(LIST_CHECK): sw/libsgpu/sgpu_tri.c sw/tools/sgpu_list_check.c $(TRI_HDR)
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -Wall -Wextra -std=c11 -Isw/libsgpu sw/libsgpu/sgpu_tri.c sw/tools/sgpu_list_check.c -o $@

.PHONY: check-list
check-list: $(LIST_CHECK)
	$(LIST_CHECK) $(LIST_CHECK_ARGS)

# -----------------------------------------------------------------------------
# M5 options (sgpu_core G_HW_SETUP, G_ZBUFFER, G_GOURAUD): Z and G test lists,
# references with the caps of a configuration (sgpu_ref_render -c CAPS, file
# <list>_c<caps>_ovl.hex) and tests with the options on. CAPS: 1 G_HW_SETUP,
# 2 G_ZBUFFER, 4 G_GOURAUD. The 64x24 tests are in make sim, the 1280x720
# tests are separate (m5-720p).
# -----------------------------------------------------------------------------
$(eval $(call DEFINE_TRI_LIST,z07s-64x24,z07,64,24,s))
$(eval $(call DEFINE_TRI_LIST,g07s-64x24,g07,64,24,s))
$(eval $(call DEFINE_TRI_LIST,zg07-64x24,zg07,64,24))
$(eval $(call DEFINE_TRI_LIST,zg07s-64x24,zg07,64,24,s))
$(eval $(call DEFINE_TRI_LIST,zg07s-1280x720,zg07,1280,720,s))
$(eval $(call DEFINE_TRI_LIST,zmesh-1280x720,zmesh:24:16,1280,720))
$(eval $(call DEFINE_TRI_LIST,zgmeshs-1280x720,zgmesh:24:16,1280,720,s))

M5_G0 :=
M5_G1 := -gG_HW_SETUP=true
M5_G2 := -gG_ZBUFFER=true
M5_G4 := -gG_GOURAUD=true
M5_G6 := -gG_ZBUFFER=true -gG_GOURAUD=true
M5_G7 := -gG_HW_SETUP=true -gG_ZBUFFER=true -gG_GOURAUD=true

# $(1) list name, $(2) width, $(3) height, $(4) caps
define DEFINE_REF_CAPS
$(DATA_DIR)/$(1)_c$(4)_ovl.hex: $(DATA_DIR)/$(1).hex $(REF_RENDER)
	$(REF_RENDER) -c $(4) $(DATA_DIR)/$(1).bin $(2) $(3) $$@ $(DATA_DIR)/$(1)_c$(4)_ovl.ppm
endef

# $(1) test name, $(2) list name, $(3) width, $(4) height, $(5) frames, $(6) caps
define DEFINE_WALKER_M5
$(call DEFINE_SIM_TARGET,$(1),$(2)-c$(6),tb_sgpu_line_walker,-gG_LIST=$(DATA_DIR)/$(2).hex -gG_REF=$(DATA_DIR)/$(2)_c$(6)_ovl.hex -gG_W=$(3) -gG_H=$(4) -gG_FRAMES=$(5) $(M5_G$(6)),)
sim-$(1) run-$(1): $(DATA_DIR)/$(2)_c$(6)_ovl.hex
endef

# $(1) test name, $(2) format, $(3) list A, $(4) list B, $(5) caps, $(6) more generics
define DEFINE_S03_M5
$(call DEFINE_SIM_TARGET,$(1),$(2)-c$(5),tb_sgpu_s03,-gG_FORMAT=$(2) -gG_LIST_A=$(DATA_DIR)/$(3).hex -gG_REF_A=$(DATA_DIR)/$(3)_c$(5)_ovl.hex -gG_LIST_B=$(DATA_DIR)/$(4).hex -gG_REF_B=$(DATA_DIR)/$(4)_c$(5)_ovl.hex $(M5_G$(5)) $(6),)
sim-$(1) run-$(1): $(DATA_DIR)/$(3)_c$(5)_ovl.hex $(DATA_DIR)/$(4)_c$(5)_ovl.hex
endef

M5_REFS := zg07s-64x24:0 zg07s-64x24:1 zg07s-64x24:2 zg07s-64x24:4 zg07s-64x24:7 \
           zg07-64x24:0 zg07-64x24:2 zg07-64x24:4 zg07-64x24:6 z07s-64x24:7 g07s-64x24:7 \
           s03-64x24:7 s07-64x24:7 s07s-64x24:1 rand40-64x24:7 \
           zg07s-1280x720:7 zmesh-1280x720:2 zgmeshs-1280x720:7 s07s-1280x720:7
$(foreach r,$(M5_REFS),$(eval $(call DEFINE_REF_CAPS,$(word 1,$(subst :, ,$(r))),$(word 1,$(subst x, ,$(lastword $(subst -, ,$(word 1,$(subst :, ,$(r))))))),$(word 2,$(subst x, ,$(lastword $(subst -, ,$(word 1,$(subst :, ,$(r))))))),$(word 2,$(subst :, ,$(r))))))

# line walker with fill unit, line buffer and Z lines: v3 lists in each configuration, v2 lists with all options
$(eval $(call DEFINE_WALKER_M5,walker-m5-all,zg07s-64x24,64,24,3,7))
$(eval $(call DEFINE_WALKER_M5,walker-m5-z,zg07-64x24,64,24,3,2))
$(eval $(call DEFINE_WALKER_M5,walker-m5-g,zg07-64x24,64,24,3,4))
$(eval $(call DEFINE_WALKER_M5,walker-m5-zg,zg07-64x24,64,24,3,6))
$(eval $(call DEFINE_WALKER_M5,walker-m5-hw,zg07s-64x24,64,24,3,1))
$(eval $(call DEFINE_WALKER_M5,walker-m5-off,zg07-64x24,64,24,3,0))
$(eval $(call DEFINE_WALKER_M5,walker-m5-z07,z07s-64x24,64,24,3,7))
$(eval $(call DEFINE_WALKER_M5,walker-m5-g07,g07s-64x24,64,24,3,7))
$(eval $(call DEFINE_WALKER_M5,walker-m5-v2,s07-64x24,64,24,3,7))
$(eval $(call DEFINE_WALKER_M5,walker-m5-zmesh-720p,zmesh-1280x720,1280,720,2,2))
$(eval $(call DEFINE_WALKER_M5,walker-m5-zgmesh-720p,zgmeshs-1280x720,1280,720,2,7))
# list fetcher: entries of 1 to 7 units, slots of each configuration
$(eval $(call DEFINE_SIM_TARGET,fetch-m5,m5,tb_sgpu_list_fetch_m5,,))
# S03 on sgpu_core: LIST_UNSUP (TRAP with the switch unit without G_HW_SETUP), Z_FAIL, CAPS
$(eval $(call DEFINE_S03_M5,s03-m5-all,2,zg07s-64x24,s03-64x24,7,-gG_ZFAIL_A=true))
$(eval $(call DEFINE_S03_M5,s03-m5-z,2,zg07s-64x24,zg07-64x24,2,-gG_UNSUP_A=true))
$(eval $(call DEFINE_S03_M5,s03-m5-g,2,zg07-64x24,zg07s-64x24,4))
$(eval $(call DEFINE_S03_M5,s03-m5-hw,2,s07s-64x24,zg07s-64x24,1))
$(eval $(call DEFINE_S03_M5,s03-m5-v2,2,s07-64x24,rand40-64x24,7))
$(eval $(call DEFINE_S03_M5,s03-m5-720p,1,zgmeshs-1280x720,zg07s-1280x720,7,-gG_MAX_ACTIVE=512 -gG_MAXL=65536 -gG_ZFAIL_A=true))

# M5 F3: TRI lists with Z and G units (format tri) through the hardware setup
$(eval $(call DEFINE_TRI_LIST,zg07tri-64x24,zg07,64,24,tri))
$(eval $(call DEFINE_TRI_LIST,z07tri-64x24,z07,64,24,tri))
$(eval $(call DEFINE_TRI_LIST,g07tri-64x24,g07,64,24,tri))
$(eval $(call DEFINE_TRI_LIST,zgmeshtri-1280x720,zgmesh:24:16,1280,720,tri))
M5_G3 := -gG_HW_SETUP=true -gG_ZBUFFER=true
M5_G5 := -gG_HW_SETUP=true -gG_GOURAUD=true
M5_TRI_REFS := zg07tri-64x24:1 zg07tri-64x24:3 zg07tri-64x24:5 zg07tri-64x24:7 z07tri-64x24:3 \
               g07tri-64x24:5 zgmeshtri-1280x720:7
$(foreach r,$(M5_TRI_REFS),$(eval $(call DEFINE_REF_CAPS,$(word 1,$(subst :, ,$(r))),$(word 1,$(subst x, ,$(lastword $(subst -, ,$(word 1,$(subst :, ,$(r))))))),$(word 2,$(subst x, ,$(lastword $(subst -, ,$(word 1,$(subst :, ,$(r))))))),$(word 2,$(subst :, ,$(r))))))
$(eval $(call DEFINE_S03_M5,s03-m5-tri-all,2,zg07tri-64x24,s03-64x24,7,-gG_ZFAIL_A=true))
$(eval $(call DEFINE_S03_M5,s03-m5-tri-z,2,z07tri-64x24,zg07tri-64x24,3,-gG_ZFAIL_A=true))
$(eval $(call DEFINE_S03_M5,s03-m5-tri-g,2,g07tri-64x24,zg07tri-64x24,5))
$(eval $(call DEFINE_S03_M5,s03-m5-tri-hw,2,zg07tri-64x24,s07s-64x24,1,-gG_UNSUP_A=true))
$(eval $(call DEFINE_S03_M5,s03-m5-tri-720p,1,zgmeshtri-1280x720,zg07s-1280x720,7,-gG_MAX_ACTIVE=512 -gG_MAXL=65536 -gG_ZFAIL_A=true))

M5_SIM_TARGETS := sim-walker-m5-all sim-walker-m5-z sim-walker-m5-g sim-walker-m5-zg sim-walker-m5-hw \
                  sim-walker-m5-off sim-walker-m5-z07 sim-walker-m5-g07 sim-walker-m5-v2 sim-fetch-m5 \
                  sim-s03-m5-all sim-s03-m5-z sim-s03-m5-g sim-s03-m5-hw sim-s03-m5-v2
M5_720P_TARGETS := run-walker-m5-zmesh-720p run-walker-m5-zgmesh-720p run-s03-m5-720p

.PHONY: m5 m5-720p
m5: $(patsubst sim-%,run-%,$(M5_SIM_TARGETS))
m5-720p: $(M5_720P_TARGETS)
m5: run-s03-m5-tri-all run-s03-m5-tri-z run-s03-m5-tri-g run-s03-m5-tri-hw
m5-720p: run-s03-m5-tri-720p

SIM_UNIT_TARGETS := \
	sim-lb-ram \
	sim-blend \
	sim-blend-factors \
	sim-fill-unit \
	sim-rd-share \
	sim-rd-share-dyn \
	sim-walker \
	sim-walker-s07 \
	sim-fetch \
	sim-fetch-tri \
	sim-s01 \
	sim-s03 \
	sim-s07
RUN_UNIT_TARGETS := $(patsubst sim-%,run-%,$(SIM_UNIT_TARGETS))

test-unit: $(RUN_UNIT_TARGETS)
sim: test-unit
# M5 tests at 64x24 are part of make sim
test-unit: m5

clean:
	rm -rf "$(LIBRARY_WORK)" "$(RUN_ROOT)" "$(DATA_DIR)"

# -----------------------------------------------------------------------------
# M5 hardware triangle setup (rtl/geometry/sgpu_tri_setup.vhd, option G_HW_SETUP):
# random test vectors of sw/tools/sgpu_tri_vec.c (input stream, expected output
# of the normative C setup, counts for each list) and the TRI test lists against
# the S lists of the same triangles. TRI_VEC_N sets the TRI entries of the long
# runs (GHDL: about 1000 TRI for each second; SIM=nvc is about 20 times faster).
# -----------------------------------------------------------------------------
TRI_VEC     := $(DATA_DIR)/sgpu_tri_vec
TRI_VEC_SRC := sw/libsgpu/sgpu_tri.c sw/tools/sgpu_tri_vec.c
TRI_VEC_N   ?= 200000

$(TRI_VEC): $(TRI_VEC_SRC) $(TRI_HDR)
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -Wall -Wextra -std=c11 -Isw/libsgpu $(TRI_VEC_SRC) -o $@

# $(1) vector name, $(2) TRI entries, $(3) units, $(4) width, $(5) height
define DEFINE_TRI_VEC
$(DATA_DIR)/trivec-$(1)-seed-$(SEED)_in.hex: $(TRI_VEC)
	$(TRI_VEC) -s $(SEED) -n $(2) -u $(3) -w $(4) -h $(5) $(DATA_DIR)/trivec-$(1)-seed-$(SEED)
endef

# $(1) test name, $(2) vector name, $(3) units, $(4) width, $(5) height, $(6) more generics
define DEFINE_TRI_SETUP_TARGET
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_tri_setup,-gG_IN=$(DATA_DIR)/trivec-$(2)-seed-$(SEED)_in.hex -gG_EXP=$(DATA_DIR)/trivec-$(2)-seed-$(SEED)_exp.hex -gG_CNT=$(DATA_DIR)/trivec-$(2)-seed-$(SEED)_cnt.txt -gG_UNITS=$(3) -gG_W=$(4) -gG_H=$(5) $(6),)
sim-$(1) run-$(1): $(DATA_DIR)/trivec-$(2)-seed-$(SEED)_in.hex
endef

# $(1) test name, $(2) TRI list, $(3) S list, $(4) width, $(5) height, $(6) more generics
define DEFINE_TRI_SETUP_LIST_TARGET
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_tri_setup,-gG_IN=$(DATA_DIR)/$(2).hex -gG_EXP=$(DATA_DIR)/$(3).hex -gG_W=$(4) -gG_H=$(5) $(6),)
sim-$(1) run-$(1): $(DATA_DIR)/$(2).hex $(DATA_DIR)/$(3).hex
endef

$(eval $(call DEFINE_TRI_VEC,short,5000,3,1280,720))
$(eval $(call DEFINE_TRI_VEC,u7,5000,7,1280,720))
$(eval $(call DEFINE_TRI_VEC,small,20000,3,64,24))
$(eval $(call DEFINE_TRI_VEC,long,$(TRI_VEC_N),3,1280,720))
$(eval $(call DEFINE_TRI_VEC,long-u7,$(TRI_VEC_N),7,1280,720))

# Random vectors: 3 units (in make sim), 7 units, 64 x 24 with an output FIFO of 4 entries and
# a slow walker model, long runs.
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup,short,3,1280,720,))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-u7,u7,7,1280,720,))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-small,small,3,64,24,-gG_DEPTH=4 -gG_RD=100 -gG_FRAME=100))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-long,long,3,1280,720,))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-long-u7,long-u7,7,1280,720,))
# TRI lists against the S lists (s07-64x24 in make sim). dense-rate: no gaps, rd always 1, no
# frame in the list: the rate of the setup (clocks from the first read to END).
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-s07,s07tri-64x24,s07s-64x24,64,24,))
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-s07-720p,s07tri-1280x720,s07s-1280x720,1280,720,))
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-mesh,meshtri-1280x720,meshs-1280x720,1280,720,))
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-dense,densetri-1280x720,denses-1280x720,1280,720,))
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-dense-rate,densetri-1280x720,denses-1280x720,1280,720,-gG_GAP=0 -gG_RD=1000 -gG_FRAME=0))

.PHONY: sim-tri-setup-all
sim-tri-setup-all: run-tri-setup run-tri-setup-u7 run-tri-setup-small run-tri-setup-s07 run-tri-setup-s07-720p \
                   run-tri-setup-mesh run-tri-setup-dense run-tri-setup-dense-rate

SIM_UNIT_TARGETS += sim-tri-setup sim-tri-setup-s07
test-unit: run-tri-setup run-tri-setup-s07

# M5 F3: TRI with Z and G units (sgpu_tri_vec -c CAPS, list form; the test bench maps the units
# into the slots). $(1) vector name, $(2) TRI entries, $(3) CAPS, $(4) width, $(5) height
define DEFINE_TRI_VEC_ZG
$(DATA_DIR)/trivec-$(1)-seed-$(SEED)_in.hex: $(TRI_VEC)
	$(TRI_VEC) -s $(SEED) -n $(2) -c $(3) -w $(4) -h $(5) $(DATA_DIR)/trivec-$(1)-seed-$(SEED)
endef

$(eval $(call DEFINE_TRI_VEC_ZG,c3,5000,3,1280,720))
$(eval $(call DEFINE_TRI_VEC_ZG,c5,5000,5,1280,720))
$(eval $(call DEFINE_TRI_VEC_ZG,c7,5000,7,1280,720))
$(eval $(call DEFINE_TRI_VEC_ZG,c7-small,20000,7,64,24))
$(eval $(call DEFINE_TRI_VEC_ZG,c7-long,$(TRI_VEC_N),7,1280,720))

TRI_ZG_Z := -gG_SLOTS=true -gG_ZBUFFER=true
TRI_ZG_G := -gG_SLOTS=true -gG_GOURAUD=true
TRI_ZG_A := -gG_SLOTS=true -gG_ZBUFFER=true -gG_GOURAUD=true
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c3,c3,4,1280,720,$(TRI_ZG_Z)))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c5,c5,6,1280,720,$(TRI_ZG_G)))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c7,c7,7,1280,720,$(TRI_ZG_A)))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c7-small,c7-small,7,64,24,$(TRI_ZG_A) -gG_DEPTH=4 -gG_RD=100 -gG_FRAME=100))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c7-long,c7-long,7,1280,720,$(TRI_ZG_A)))

$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c7-d1,c7-small,7,64,24,$(TRI_ZG_A) -gG_DEPTH=1 -gG_RD=100 -gG_FRAME=100))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-c7-d2,c7-small,7,64,24,$(TRI_ZG_A) -gG_DEPTH=2 -gG_RD=300 -gG_FRAME=100))
# the TRI list zgmeshtri through the setup gives the S list zgmeshs; zgmesh-rate: no gaps, rd always 1
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-zgmesh,zgmeshtri-1280x720,zgmeshs-1280x720,1280,720,-gG_UNITS=7 $(TRI_ZG_A)))
$(eval $(call DEFINE_TRI_SETUP_LIST_TARGET,tri-setup-zgmesh-rate,zgmeshtri-1280x720,zgmeshs-1280x720,1280,720,-gG_UNITS=7 $(TRI_ZG_A) -gG_GAP=0 -gG_RD=1000 -gG_FRAME=0))

# depth functions (G_ZFUNC): TRI with random bits 23:21 (sgpu_tri_vec -z), Z and G as c7; the TRAP
# of a TRI with Z keeps the bits. $(1) vector name, $(2) TRI entries, $(3) CAPS, $(4) width, $(5) height
define DEFINE_TRI_VEC_ZF
$(DATA_DIR)/trivec-$(1)-seed-$(SEED)_in.hex: $(TRI_VEC)
	$(TRI_VEC) -s $(SEED) -n $(2) -c $(3) -z -w $(4) -h $(5) $(DATA_DIR)/trivec-$(1)-seed-$(SEED)
endef

$(eval $(call DEFINE_TRI_VEC_ZF,c7-zfunc,5000,7,1280,720))
$(eval $(call DEFINE_TRI_SETUP_TARGET,tri-setup-zfunc,c7-zfunc,7,1280,720,$(TRI_ZG_A) -gG_ZFUNC=true))

.PHONY: sim-tri-setup-zg
sim-tri-setup-zg: run-tri-setup-c3 run-tri-setup-c5 run-tri-setup-c7 run-tri-setup-c7-small run-tri-setup-c7-d1 \
                  run-tri-setup-c7-d2 run-tri-setup-zgmesh run-tri-setup-zgmesh-rate run-tri-setup-zfunc
sim-tri-setup-all: sim-tri-setup-zg
test-unit: run-tri-setup-c3 run-tri-setup-c5 run-tri-setup-c7 run-tri-setup-c7-small run-tri-setup-zfunc

# -----------------------------------------------------------------------------
# Hardware list sort (rtl/list/sgpu_list_sort.vhd, option G_HW_SORT of
# sgpu_core, doc/ARCHITECTURE.md section 7.7). sw/tools/sgpu_sort_gen.c makes
# the test vectors (random unsorted lists and the result of the C model
# sgpu_list_sort_ref) and the unsorted copies of the test lists; check-sort
# is the host check of the C model against sgpu_list_build. SORT_VEC_N sets
# the cases of the long runs (SIM=nvc recommended).
# -----------------------------------------------------------------------------
SORT_GEN     := $(DATA_DIR)/sgpu_sort_gen
SORT_GEN_SRC := sw/libsgpu/sgpu_tri.c sw/tools/sgpu_sort_gen.c
SORT_VEC_N   ?= 3000

$(SORT_GEN): $(SORT_GEN_SRC) $(TRI_HDR)
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -Wall -Wextra -std=c11 -Isw/libsgpu $(SORT_GEN_SRC) -o $@

.PHONY: check-sort
check-sort: $(SORT_GEN)
	$(SORT_GEN) -c -s $(SEED) -n 20000

# $(1) vector name, $(2) cases, $(3) lines
define DEFINE_SORT_VEC
$(DATA_DIR)/sortvec-$(1)-seed-$(SEED).hex: $(SORT_GEN)
	$(SORT_GEN) -v -s $(SEED) -n $(2) -l $(3) $$@
endef

$(eval $(call DEFINE_SORT_VEC,short,60,24))
$(eval $(call DEFINE_SORT_VEC,720,60,720))
$(eval $(call DEFINE_SORT_VEC,long,$(SORT_VEC_N),720))
$(eval $(call DEFINE_SORT_VEC,long24,$(SORT_VEC_N),24))

# $(1) test name, $(2) vector name, $(3) lines, $(4) more generics
define DEFINE_SORT_TARGET
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_list_sort,-gG_VEC=$(DATA_DIR)/sortvec-$(2)-seed-$(SEED).hex -gG_LINES=$(3) $(4),)
sim-$(1) run-$(1): $(DATA_DIR)/sortvec-$(2)-seed-$(SEED).hex
endef

# sort: 60 cases at 24 lines (in make sim); -720: 720 lines; -fast: a slave without wait states
# (rate); -long, -long24: SORT_VEC_N cases
$(eval $(call DEFINE_SORT_TARGET,sort,short,24,))
$(eval $(call DEFINE_SORT_TARGET,sort-720,720,720,))
$(eval $(call DEFINE_SORT_TARGET,sort-fast,720,720,-gG_FAST=true))
$(eval $(call DEFINE_SORT_TARGET,sort-long,long,720,))
$(eval $(call DEFINE_SORT_TARGET,sort-long24,long24,24,))

# Unsorted copies of the test lists (sgpu_sort_gen -u): <list>-shuf (random order, 3 passes),
# <list>-mono (orders in sequence, 1 pass), each with <copy>_exp.hex, the sorted list of the
# hardware for the lines. $(1) list name, $(2) lines
define DEFINE_SORT_COPY
$(DATA_DIR)/$(1)-shuf.hex: $(DATA_DIR)/$(1).hex $(SORT_GEN)
	$(SORT_GEN) -u -s $(SEED) -l $(2) $(DATA_DIR)/$(1).bin $(DATA_DIR)/$(1)-shuf
$(DATA_DIR)/$(1)-mono.hex: $(DATA_DIR)/$(1).hex $(SORT_GEN)
	$(SORT_GEN) -u -m -s $(SEED) -l $(2) $(DATA_DIR)/$(1).bin $(DATA_DIR)/$(1)-mono
endef

$(eval $(call DEFINE_SORT_COPY,s07-64x24,24))
$(eval $(call DEFINE_SORT_COPY,s03-64x24,24))
$(eval $(call DEFINE_SORT_COPY,zg07s-64x24,24))
$(eval $(call DEFINE_SORT_COPY,s07-1280x720,720))
$(eval $(call DEFINE_SORT_COPY,small4000-1280x720,720))

# System test of sgpu_core with G_HW_SORT (tb/frame/tb_sgpu_sort_sys.vhd): list A = random copy
# (3 passes), list B = copy with orders in sequence (1 pass), the overlays of the sorted lists.
# $(1) test name, $(2) format, $(3) list A, $(4) list B, $(5) overlay suffix, $(6) generics
define DEFINE_SORT_SYS
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_sort_sys,-gG_FORMAT=$(2) -gG_LIST_A=$(DATA_DIR)/$(3)-shuf -gG_REF_A=$(DATA_DIR)/$(3)$(5)_ovl.hex -gG_LIST_B=$(DATA_DIR)/$(4)-mono -gG_REF_B=$(DATA_DIR)/$(4)$(5)_ovl.hex $(6),)
sim-$(1) run-$(1): $(DATA_DIR)/$(3)-shuf.hex $(DATA_DIR)/$(4)-mono.hex $(DATA_DIR)/$(3)$(5)_ovl.hex $(DATA_DIR)/$(4)$(5)_ovl.hex
endef

# sort-sys (in make sim): 64x24, triangles and rectangles; sort-sys-m5: all M5 options;
# sort-sys-720p: 1280x720 (SIM=nvc)
$(eval $(call DEFINE_SORT_SYS,sort-sys,0,s07-64x24,s03-64x24,,))
$(eval $(call DEFINE_SORT_SYS,sort-sys-m5,2,zg07s-64x24,s03-64x24,_c7,$(M5_G7)))
$(eval $(call DEFINE_SORT_SYS,sort-sys-720p,1,s07-1280x720,small4000-1280x720,,-gG_MAXL=65536))

SIM_UNIT_TARGETS += sim-sort sim-sort-sys sim-sort-sys-m5
test-unit: run-sort run-sort-sys run-sort-sys-m5

# -----------------------------------------------------------------------------
# Tests of special cases. They use external names (VHDL-2008).
#   sort-stall, sort-stall-div: indexed entries that all miss the vertex cache, with a W stall (L1)
#   sort-modify: the source list changes while the sort is busy (L2)
#   fill-rand, fill-rand-1920: random spans against a pixel model, with a check of the Z clear
#     passes (FP1; the seeds 61 to 64 showed it at 1920: SEED=61)
#   walker-burst-*: bursts of line events, thus the walker drops line requests (GE1, GE2)
#   walker-skip0-*: the first line events of a frame are missing (GE1, GE2)
# -----------------------------------------------------------------------------
$(eval $(call DEFINE_SIM_TARGET,sort-stall,default,tb_sgpu_list_sort_stall,,))
$(eval $(call DEFINE_SIM_TARGET,sort-stall-div,div8,tb_sgpu_list_sort_stall,-gG_WSTALL_LEN=0 -gG_WDIV=8,))
$(eval $(call DEFINE_SIM_TARGET,sort-modify,variant1,tb_sgpu_list_sort_modify,-gG_VARIANT=1,))
$(eval $(call DEFINE_SIM_TARGET,fill-rand,default,tb_sgpu_fill_unit_rand,,))
$(eval $(call DEFINE_SIM_TARGET,fill-rand-1920,1920,tb_sgpu_fill_unit_rand,-gG_WIDTH=1920 -gG_LINES=6000,))

# $(1) test name, $(2) list name, $(3) overlay suffix, $(4) more generics
define DEFINE_WALKER_BURST
$(call DEFINE_SIM_TARGET,$(1),$(2)-burst,tb_sgpu_line_walker_burst,-gG_LIST=$(DATA_DIR)/$(2).hex -gG_REF=$(DATA_DIR)/$(2)$(3)_ovl.hex -gG_FRAMES=4 -gG_BURST=9 $(4),)
sim-$(1) run-$(1): $(DATA_DIR)/$(2)$(3)_ovl.hex
endef

$(eval $(call DEFINE_WALKER_BURST,walker-burst,rand40-64x24,,))
$(eval $(call DEFINE_WALKER_BURST,walker-burst-four,rand40-64x24,,-gG_FOUR_LINES=true))
$(eval $(call DEFINE_WALKER_BURST,walker-burst-s07s,s07s-64x24,_c1,$(M5_G1) -gG_FOUR_LINES=true))
$(eval $(call DEFINE_WALKER_BURST,walker-burst-m5,zg07s-64x24,_c7,$(M5_G7) -gG_FOUR_LINES=true -gG_FILL_W=8 -gG_Z_FORWARD=true -gG_RDY=6))

# $(1) test name, $(2) list name, $(3) overlay suffix, $(4) more generics
define DEFINE_WALKER_SKIP0
$(call DEFINE_SIM_TARGET,$(1),$(2)-skip0,tb_sgpu_line_walker_burst,-gG_LIST=$(DATA_DIR)/$(2).hex -gG_REF=$(DATA_DIR)/$(2)$(3)_ovl.hex -gG_FRAMES=5 -gG_SKIP0=4 $(4),)
sim-$(1) run-$(1): $(DATA_DIR)/$(2)$(3)_ovl.hex
endef

$(eval $(call DEFINE_WALKER_SKIP0,walker-skip0,rand40-64x24,,))
$(eval $(call DEFINE_WALKER_SKIP0,walker-skip0-four,rand40-64x24,,-gG_FOUR_LINES=true))
$(eval $(call DEFINE_WALKER_SKIP0,walker-skip0-s07s,s07s-64x24,_c1,$(M5_G1) -gG_FOUR_LINES=true))
$(eval $(call DEFINE_WALKER_SKIP0,walker-skip0-m5,zg07s-64x24,_c7,$(M5_G7) -gG_FOUR_LINES=true -gG_FILL_W=8 -gG_Z_FORWARD=true -gG_RDY=6))

REVIEW_TESTS := sort-stall sort-stall-div sort-modify fill-rand fill-rand-1920 \
                walker-burst walker-burst-four walker-burst-s07s walker-burst-m5 \
                walker-skip0 walker-skip0-four walker-skip0-s07s walker-skip0-m5
SIM_UNIT_TARGETS += $(addprefix sim-,$(REVIEW_TESTS))
test-unit: $(addprefix run-,$(REVIEW_TESTS))

# -----------------------------------------------------------------------------
# Tests of special cases of the transform unit
#   axil-xf-done: XF_CTRL reads busy or done in each clock at the end of a job (XS1)
#   xf-light-eye: a vertex with normalization directly after a vertex without (XL4)
#   xf-light-seq: many vertices for each object, no reset
#   xf-light-reset-*: a short reset while the vertices are in the unit (XL1 to XL3)
# The vectors come from the bit-exact model sgpu_xf.c. Their seeds are fixed.
# -----------------------------------------------------------------------------
XF_HWVEC := $(DATA_DIR)/sgpu_xf_hwvec
$(XF_HWVEC): sw/tools/sgpu_xf_hwvec.c sw/libsgpu/sgpu_xf.c sw/libsgpu/sgpu_xf.h
	@mkdir -p "$(DATA_DIR)"
	$(CC) -O2 -ffp-contract=off -Wall -Wextra -std=c11 -Isw/libsgpu sw/tools/sgpu_xf_hwvec.c sw/libsgpu/sgpu_xf.c -lm -o $@

# 6 vertices for each object; two-side: each object with vertex light, EXT, EXT2 and two sides
$(DATA_DIR)/xf-light.txt: $(XF_HWVEC)
	$(XF_HWVEC) -m light -n 300 -s 38 -l 8 -t 1 -f 0 -E 1 -F 1 -K 5 $@
$(DATA_DIR)/xf-light-two-side.txt: $(XF_HWVEC)
	$(XF_HWVEC) -m light -n 300 -s 48 -l 8 -t 1 -f 0 -E 1 -F 1 -K 5 -P 31 $@

# $(1) test name, $(2) vectors, $(3) more generics
define DEFINE_XF_LIGHT_SEQ
$(call DEFINE_SIM_TARGET,$(1),$(2),tb_sgpu_xf_light_seq,-gG_VEC=$(DATA_DIR)/$(2).txt -gG_LMULS=1 -gG_LIGHT_SPEC=true -gG_LIGHT_FULL=true -gG_GAP=2 $(3),)
sim-$(1) run-$(1): $(DATA_DIR)/$(2).txt
endef

$(eval $(call DEFINE_SIM_TARGET,axil-xf-done,default,tb_sgpu_axil_regs_xf_done,,))
$(eval $(call DEFINE_SIM_TARGET,xf-light-eye,default,tb_sgpu_xf_light_eye,,))
$(eval $(call DEFINE_XF_LIGHT_SEQ,xf-light-seq,xf-light,-gG_LPIPE=true -gG_LFAST=true))
$(eval $(call DEFINE_XF_LIGHT_SEQ,xf-light-reset-pipe,xf-light-two-side,-gG_LPIPE=true -gG_RST_PCT=100 -gG_RST_WAIT=0 -gG_RST_LEN=1))
$(eval $(call DEFINE_XF_LIGHT_SEQ,xf-light-reset-fast,xf-light-two-side,-gG_LPIPE=true -gG_LFAST=true -gG_RST_PCT=100 -gG_RST_WAIT=0 -gG_RST_LEN=1))
$(eval $(call DEFINE_XF_LIGHT_SEQ,xf-light-reset-fast5,xf-light,-gG_LPIPE=true -gG_LFAST=true -gG_RST_PCT=100 -gG_RST_WAIT=0 -gG_RST_LEN=5))

# units of the area round 2026-12-22: counter bank, SRT dividers of the setup and of the light unit
$(eval $(call DEFINE_SIM_TARGET,cnt-bank,default,tb_sgpu_cnt_bank,,))
$(eval $(call DEFINE_SIM_TARGET,div-srt,default,tb_sgpu_div_srt,,))
$(eval $(call DEFINE_SIM_TARGET,xf-recip,default,tb_sgpu_xf_recip,,))
XF_TESTS := axil-xf-done xf-light-eye xf-light-seq xf-light-reset-pipe xf-light-reset-fast xf-light-reset-fast5
XF_TESTS += cnt-bank div-srt xf-recip
SIM_UNIT_TARGETS += $(addprefix sim-,$(XF_TESTS))
test-unit: $(addprefix run-,$(XF_TESTS))

# transform unit with the options of the Zybo and G_WMERGE (write bursts of up to 64 bytes): jobs with all features and
# copies. xf-seq-wmerge: AWREADY low for 512 of 1024 clocks; xf-seq-wmerge-reset: a reset in the middle of most jobs
$(DATA_DIR)/xf-job.txt: $(XF_HWVEC)
	$(XF_HWVEC) -m job -n 200 -s 21 -t 1 -S 11 -f 0 -A 1 -Z 1 -T 1 -C 1 -E 1 -F 1 -X 1 -G 1 -Q 1 -O 1 -Y 1 $@
XF_SEQ_ALL := $(foreach g,VPIPE LPIPE LFAST LTAIL LQUEUE LAHEAD FCHASE DPIPE VALPHA ZFUNC ALPHA_TEST CLIP LIGHT_SPEC \
	LIGHT_FULL RASTER FOG FOG_EXP POFS COPY WMERGE,-gG_$(g)=true) -gG_VSTORE_LOG2=11
# $(1) test name, $(2) more generics
define DEFINE_XF_SEQ
$(call DEFINE_SIM_TARGET,$(1),xf-job,tb_sgpu_xf_seq,-gG_VEC=$(DATA_DIR)/xf-job.txt $(XF_SEQ_ALL) $(2),)
sim-$(1) run-$(1): $(DATA_DIR)/xf-job.txt
endef
$(eval $(call DEFINE_XF_SEQ,xf-seq-wmerge,-gG_STALL=1 -gG_GAP=30))
$(eval $(call DEFINE_XF_SEQ,xf-seq-wmerge-reset,-gG_RST_PCT=80 -gG_GAP=40))
XF_SEQ_TESTS := xf-seq-wmerge xf-seq-wmerge-reset
SIM_UNIT_TARGETS += $(addprefix sim-,$(XF_SEQ_TESTS))
test-unit: $(addprefix run-,$(XF_SEQ_TESTS))

# write-back at overload (G_WRITE_BACK): write-back with strips and lines that do not fit, write-back-fit without both
$(eval $(call DEFINE_LIST,s03-192x24,s03,192,24))
$(eval $(call DEFINE_TRI_LIST,zg07s-192x24,zg07,192,24,s))
$(eval $(call DEFINE_REF_CAPS,s03-192x24,192,24,7))
$(eval $(call DEFINE_REF_CAPS,zg07s-192x24,192,24,7))
# $(1) test name, $(2) width, $(3) more generics
define DEFINE_WRITE_BACK
$(call DEFINE_SIM_TARGET,$(1),$(2)x24,tb_sgpu_write_back,-gG_WIDTH=$(2) -gG_LIST_A=$(DATA_DIR)/s03-$(2)x24.hex -gG_REF_A=$(DATA_DIR)/s03-$(2)x24_c7_ovl.hex -gG_LIST_B=$(DATA_DIR)/zg07s-$(2)x24.hex -gG_REF_B=$(DATA_DIR)/zg07s-$(2)x24_c7_ovl.hex $(3),)
sim-$(1) run-$(1): $(addprefix $(DATA_DIR)/,s03-$(2)x24_c7_ovl.hex zg07s-$(2)x24_c7_ovl.hex)
endef
$(eval $(call DEFINE_WRITE_BACK,write-back,192,-gG_STRIPS=true -gG_OVERLOAD=true))
$(eval $(call DEFINE_WRITE_BACK,write-back-fit,64,))
SIM_UNIT_TARGETS += sim-write-back sim-write-back-fit
test-unit: run-write-back run-write-back-fit

# G_FAST_CLEAR: lists with 15 kinds of first objects of a line (case clear), a line that does not fit (clearab), the
# fill unit with random spans, write-back with strips and lines that do not fit
$(foreach w,64 192,$(eval $(call DEFINE_LIST,clear-$(w)x24,clear,$(w),24)))
$(foreach w,64 192,$(eval $(call DEFINE_LIST,clear2-$(w)x24,clear2,$(w),24)))
$(eval $(call DEFINE_LIST,clearab-64x24,clearab,64,24))
$(foreach w,64 192,$(eval $(call DEFINE_REF_CAPS,clear-$(w)x24,$(w),24,0x1027)))
$(foreach w,64 192,$(eval $(call DEFINE_REF_CAPS,clear2-$(w)x24,$(w),24,0x1027)))
CLEAR_LISTS = -gG_LIST_A=$(DATA_DIR)/clear-$(1).hex -gG_REF_A=$(DATA_DIR)/clear-$(1)_c0x1027_ovl.hex \
	-gG_LIST_B=$(DATA_DIR)/clear2-$(1).hex -gG_REF_B=$(DATA_DIR)/clear2-$(1)_c0x1027_ovl.hex -gG_FAST_CLEAR=true
$(eval $(call DEFINE_SIM_TARGET,s03-clear,2,tb_sgpu_s03,-gG_FORMAT=2 $(call CLEAR_LISTS,64x24) $(S03_RASTER_ALL),))
$(eval $(call DEFINE_SIM_TARGET,s03-clear-abort,2,tb_sgpu_s03,-gG_FORMAT=2 -gG_LIST_A=$(DATA_DIR)/clearab-64x24.hex \
	-gG_REF_A=$(DATA_DIR)/clearab-64x24_ovl.hex -gG_LIST_B=$(DATA_DIR)/clearab-64x24.hex \
	-gG_REF_B=$(DATA_DIR)/clearab-64x24_ovl.hex -gG_CHECK_LIST_A_ONLY=true -gG_ABORT_A=true -gG_FAST_MEM=true \
	-gG_FAST_CLEAR=true $(S03_RASTER_ALL),))
$(eval $(call DEFINE_SIM_TARGET,fill-rand-clear,default,tb_sgpu_fill_unit_rand,-gG_FAST_CLEAR=true -gG_BLEND_FULL=true \
	-gG_STENCIL_BITS=8 -gG_LANE_HAZ=1 -gG_FLUSH=true,))
$(eval $(call DEFINE_SIM_TARGET,write-back-clear,192x24,tb_sgpu_write_back,-gG_WIDTH=192 $(call CLEAR_LISTS,192x24) \
	-gG_STRIPS=true -gG_OVERLOAD=true,))
sim-s03-clear run-s03-clear: $(foreach l,clear clear2,$(DATA_DIR)/$(l)-64x24_c0x1027_ovl.hex)
sim-s03-clear-abort run-s03-clear-abort: $(DATA_DIR)/clearab-64x24_ovl.hex
sim-write-back-clear run-write-back-clear: $(foreach l,clear clear2,$(DATA_DIR)/$(l)-192x24_c0x1027_ovl.hex)
CLEAR_TESTS := s03-clear s03-clear-abort fill-rand-clear write-back-clear
SIM_UNIT_TARGETS += $(addprefix sim-,$(CLEAR_TESTS))
test-unit: $(addprefix run-,$(CLEAR_TESTS))
