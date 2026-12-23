#!/bin/bash
# -----------------------------------------------------------------------------
# File       : list-compare.sh
# Project    : Simple GPU (vhdl-sgpu)
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-12-22
# Description: The sorted lists of two versions of the driver, frame by frame,
#              for all benchmark scenes (back end hwsim with the options of
#              the Zybo bitstream). Each frame must also have the list of the
#              software path. A frame without a list is an error.
#
#   list-compare.sh <old sgpu_gltest> <new sgpu_gltest> [frames]
#     FRONT=1: with the front to back order (SGPU_FRONT=2). Then the sequence
#     differs from the software path: only the set of the entries is compared.
#   Exit code 0: all equal.
# -----------------------------------------------------------------------------
OLD=$1 NEW=$2 N=${3:-20}
[ -x "$OLD" ] && [ -x "$NEW" ] || { echo "usage: list-compare.sh <old sgpu_gltest> <new sgpu_gltest> [frames]" >&2; exit 2; }
W=$(mktemp -d) || exit 2
trap 'rm -r "$W"' EXIT
export SGPU_BACKEND=hwsim SGPU_REF_SIZE=1920x1080 SGPU_LIST_MIB=32
export SGPU_CAPS=${SGPU_CAPS:-0x0800e8df} SGPU_CAPS2=${SGPU_CAPS2:-0xfbf5d820} SGPU_CAPS3=${SGPU_CAPS3:-0x3FFE8007}
[ -n "$FRONT" ] && export SGPU_FRONT=2
bad=0
for t in forest:1 forest:2 forest:3 lights:1 lights:2 lights:3 blend:1 blend:2 blend:3 features:1 features:2 features:3 \
         torus:3; do
    s=${t%:*} l=${t#*:}
    for v in old new; do
        [ $v = old ] && b=$OLD || b=$NEW
        SGPU_LIST_HASH=$W/$v "$b" -m "$s" -l "$l" -f -n "$N" > "$W/$v.log" 2>&1 &
    done
    wait
    r=equal
    for v in old new; do
        [ "$(wc -l < "$W/$v")" = "$N" ] || r="FAIL: $v has $(wc -l < "$W/$v") of $N lists"
        [ -n "$FRONT" ] || grep -q "hwsim total.*(PASS)" "$W/$v.log" || r="FAIL: $v differs from the software path"
    done
    if [ "$r" = equal ]; then
        n=$(paste "$W/old" "$W/new" | awk -v f="$FRONT" 'f ? $4 != $8 : $3 != $7 {n++} END {print n + 0}')
        [ "$n" = 0 ] || r="FAIL: $n of $N frames differ"
    fi
    [ "$r" = equal ] || bad=1
    printf '%-9s L%s  %s\n' "$s" "$l" "$r"
done
[ $bad = 0 ] && echo PASS || echo FAIL
exit $bad
