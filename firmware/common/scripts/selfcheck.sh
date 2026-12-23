#!/bin/bash
# make test: checks without a board and without Vivado. Exit code 1 if one fails.
#   1. syntax of the shell and Python scripts, help of each flow
#   2. links and pictures of the documents
#   3. driver and C models on the PC
#   4. VHDL test benches (NVC or GHDL)
#   5. register table of the HDMI clock of the ZCU106, with NVC also its test bench
set -u
cd "$(dirname "$0")/../../.."
fail=0
log=$(mktemp); trap 'rm -f "$log"' EXIT
step() {
    local name=$1; shift
    if "$@" > "$log" 2>&1; then echo "PASS  $name"; else echo "FAIL  $name"; tail -n 40 "$log"; fail=1; fi
}

scripts() {
    local f
    for f in $(git ls-files -co --exclude-standard '*.sh' '*sgpu-demo'); do bash -n "$f" || return 1; done
    for f in $(git ls-files -co --exclude-standard '*.py'); do
        python3 -c 'import ast, sys; ast.parse(open(sys.argv[1]).read())' "$f" || return 1
    done
    for f in Makefiles/*/Makefile; do make -s FLOW="$(basename "$(dirname "$f")")" help || return 1; done
}

links() {
    python3 - <<'PY'
import pathlib, re, subprocess, sys
bad = 0
files = subprocess.run(['git', 'ls-files', '-co', '--exclude-standard', '*.md'], capture_output=True, text=True).stdout.split()
for f in files:
    for link in re.findall(r'\]\(([^)#\s]+)[^)]*\)', pathlib.Path(f).read_text()):
        if '://' not in link and not (pathlib.Path(f).parent / link).exists():
            print(f'{f}: {link} does not exist')
            bad = 1
sys.exit(bad)
PY
}

zcu106_hdmi() {
    local t=$PWD/firmware/targets/zcu106 tmp
    python3 "$t/scripts/si5324_regs.py" --selftest || return 1
    command -v nvc > /dev/null || return 0
    tmp=$(mktemp -d)
    ( cd "$tmp" && nvc --std=2008 -a --relaxed "$t"/hdl/{i2c_bit_engine,zcu106_hdmi_ctl}.vhd "$t/tb/zcu106_hdmi_ctl_tb.vhd" \
        -e zcu106_hdmi_ctl_tb && nvc --std=2008 -r zcu106_hdmi_ctl_tb )
    local result=$?
    rm -r "$tmp"
    return $result
}

step "scripts and flows" scripts
step "links of the documents" links
step "driver and C models (2 minutes)" sh firmware/common/sgpu/sw/build.sh host check gltest perf
if command -v nvc > /dev/null; then sim=nvc; elif command -v ghdl > /dev/null; then sim=ghdl; else sim=; fi
if [ -n "$sim" ]; then
    step "VHDL test benches ($sim)" make -j"$(nproc)" -C firmware/common/sgpu SIM=$sim test-unit
else
    echo "SKIP  VHDL test benches: install NVC or GHDL"
fi
step "HDMI clock of the ZCU106" zcu106_hdmi
exit $fail
