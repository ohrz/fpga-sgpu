#-----------------------------------------------------------------------------
set_param general.maxThreads 2
# File       : sgpu_ooc.tcl
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Created    : 2026-11-28
#-----------------------------------------------------------------------------
# Description:
# Out-of-context synthesis of one SGPU entity.
#   vivado -mode batch -source syn/sgpu_ooc.tcl -tclargs <top> <out dir> \
#          <part> <file list> [generic=value ...]
# The file list has one VHDL file per line, in analysis order. The script
# writes utilization.rpt, utilization_hier.rpt (each entity), timing.rpt,
# timing_paths.rpt (the 20 worst endpoints) and ram.rpt (block RAM cells and
# their properties) into the out dir. The clocks come from syn/<top>.xdc if it exists.
#-----------------------------------------------------------------------------
lassign $argv top out part flist
set generics [lrange $argv 4 end]
file mkdir $out
set here [file dirname [file normalize [info script]]]
set f [open $flist r]
foreach line [split [read $f] "\n"] {
    set line [string trim $line]
    if {$line eq "" || [string index $line 0] eq "#"} { continue }
    read_vhdl -vhdl2008 $line
}
close $f
set xdc [file join $here $top.xdc]
if {[file exists $xdc]} { read_xdc -mode out_of_context $xdc }
set gopt {}
foreach g $generics { lappend gopt -generic $g }
synth_design -top $top -part $part -mode out_of_context {*}$gopt
report_utilization -file $out/utilization.rpt
report_utilization -hierarchical -hierarchical_depth 3 -file $out/utilization_hier.rpt
report_timing_summary -file $out/timing.rpt
report_timing -max_paths 20 -nworst 1 -unique_pins -file $out/timing_paths.rpt
set rams [get_cells -hier -filter {PRIMITIVE_SUBGROUP == BRAM}]
set r [open $out/ram.rpt w]
foreach c $rams {
    puts $r "$c [get_property REF_NAME $c]"
    foreach p {WRITE_MODE_A WRITE_MODE_B READ_WIDTH_A READ_WIDTH_B WRITE_WIDTH_A WRITE_WIDTH_B RDADDR_COLLISION_HWCONFIG RAM_MODE DOA_REG DOB_REG} {
        if {![catch {get_property $p $c} v]} { puts $r "  $p = $v" }
    }
}
close $r
