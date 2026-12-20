#-----------------------------------------------------------------------------
# File       : lib.mk
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-10-24
#-----------------------------------------------------------------------------
# Description:
# Recipes several flow Makefiles share, included by Makefiles/common.mk:
#   $(call apply_patches_once,<git tree>,<patch files>)      recipe lines: apply each
#        patch unless the tree already carries it (git apply --reverse --check)
#   $(call merge_fragment,<tree>,<make env>,<fragments>)     recipe lines: merge the
#        Kconfig fragments into .config, olddefconfig, every fragment line must be in .config
#-----------------------------------------------------------------------------
# Copyright (c) 2026 by OHRZ
#-----------------------------------------------------------------------------

define apply_patches_once
for p in $(2); do																\
	if git -C $(1) apply --reverse --check "$$p" 2>/dev/null; then				\
		echo "    applied:  $$(basename $$p)";									\
	else																		\
		git -C $(1) apply "$$p" && echo "    applying: $$(basename $$p)" || exit 1;	\
	fi;																			\
done
endef

define merge_fragment
cd $(1) && scripts/kconfig/merge_config.sh -m .config $(abspath $(3))
$(2) make olddefconfig -C $(1)
cat $(3) | while read -r line; do											\
	case "$$line" in "# CONFIG_"*" is not set") ;; ""|"#"*) continue ;; esac;	\
	grep -qxF "$$line" $(1)/.config || { echo "ERROR: '$$line' from $(3) is not in .config"; exit 1; };	\
done
endef

# Makefile ends here
