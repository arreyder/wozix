# A2-4176/A2-4196/A2-4210 full-card a2n20v2 gw_sh synthesis/P&R/timing
# harness.  Deterministic temp tree; NEVER modifies upstream-cache/a2fpga_core.
# The shim defaults to A2-4210 Config 2 (280x192 1-bpp, 36-byte stride, 4x
# 2,048 B banks/buffer = 8 SDPB BSRAMs, RING_AW=10), overlaid 2x2 onto the
# exact 560x384 Apple window; legacy 128x120 stays available via RTL params.
#
# Environment parameters (all validated fail-closed; exported by the .sh):
#   A2_MB4_PROFILE   0 = stock upstream (default); 1 = stripped MB4 profile
#                    (MOCKINGBOARD=1, SUPERSPRITE=0, SUPERSERIAL=0, DEBUG=0)
#   A2_RING_AW       9 or 10; default 10 when A2_MB4_PROFILE=1, else 9
#   A2_ENABLE_RASTER 1 (default) or 0 (compile-time HDMI overlay bypass)
#   BUILD_DATETIME   14-digit YYYYMMDDhhmmss (default 20261229000000)
set fwdir $::env(A2FPGA_WPU_FPGA_DIR)
set upstream [file normalize $::env(A2FPGA_CORE_DIR)]
set work [file normalize $::env(A2N20V2_GOWIN_WORK)]
if {$work eq "/" || $work eq $upstream ||
    [string first "${upstream}/" $work] == 0} {
    error "A2N20V2_GOWIN_WORK must be a fresh tree outside upstream-cache ($work)"
}

proc env_default {name default} {
    if {[info exists ::env($name)] && $::env($name) ne ""} {
        return $::env($name)
    }
    return $default
}

set mb4 [env_default A2_MB4_PROFILE 0]
if {[lsearch -exact {0 1} $mb4] < 0} {
    error "A2_MB4_PROFILE must be 0 or 1 (got '$mb4')"
}
set ring_aw [env_default A2_RING_AW [expr {$mb4 ? 10 : 9}]]
if {[lsearch -exact {9 10} $ring_aw] < 0} {
    error "A2_RING_AW must be 9 or 10 (got '$ring_aw')"
}
set raster [env_default A2_ENABLE_RASTER 1]
if {[lsearch -exact {0 1} $raster] < 0} {
    error "A2_ENABLE_RASTER must be 0 or 1 (got '$raster')"
}
set build_datetime [env_default BUILD_DATETIME 20261229000000]
if {![regexp {^[0-9]{14}$} $build_datetime]} {
    error "BUILD_DATETIME must be 14 digits YYYYMMDDhhmmss (got '$build_datetime')"
}

puts "a2n20v2-fullcard-synth: params MB4_PROFILE=$mb4 RING_AW=$ring_aw ENABLE_RASTER=$raster BUILD_DATETIME=$build_datetime"

# Fresh temporary work tree (upstream is read-only and never touched).
file delete -force $work
file mkdir $work
file copy $upstream/hdl $work/hdl
file mkdir [file join $work boards]
file copy $upstream/boards/a2n20v2 [file join $work boards a2n20v2]
set boarddir [file join $work boards a2n20v2]

# A2-4196: delete ONLY generated pnr/gwsynthesis directories.  Preserve the
# Gowin process-config JSON files in impl/ so SystemVerilog parsing remains
# enabled (deleting impl/ reset to Verilog-2001 and caused EX3863/EX3444).
file delete -force [file join $boarddir impl pnr]
file delete -force [file join $boarddir impl gwsynthesis]
file mkdir [file join $work hdl wpu_coproc]
set wpu_files {a2fpga_passive_tap.v a2fpga_tap_mmio.v a2fpga_proactive.v a2fpga_raster.v a2fpga_hdmi_overlay.v a2fpga_coproc_top.v a2n20v2_coproc_shim.sv}
foreach f $wpu_files {
    file copy [file join $fwdir rtl $f] [file join $work hdl wpu_coproc $f]
}

# A2-4196: MB4 profile override in the temporary copy only.
set profile_path [file join $boarddir hdl a2n20v2_profile.vh]
set pfh [open $profile_path r]; set ptxt [read $pfh]; close $pfh
set pmarkers {
    "`define A2_FEATURE_SUPERSPRITE    1"
    "`define A2_FEATURE_MOCKINGBOARD   1"
    "`define A2_FEATURE_SUPERSERIAL    1"
    "`define A2_INSTR_DEBUG_OVERLAY    1"
}
foreach m $pmarkers {
    if {[string first $m $ptxt] < 0} {
        error "profile marker missing from a2n20v2_profile.vh: $m"
    }
}
if {$mb4 == 1} {
    set ptxt [string map [list \
        "`define A2_FEATURE_SUPERSPRITE    1" "`define A2_FEATURE_SUPERSPRITE    0" \
        "`define A2_FEATURE_MOCKINGBOARD   1" "`define A2_FEATURE_MOCKINGBOARD   1" \
        "`define A2_FEATURE_SUPERSERIAL    1" "`define A2_FEATURE_SUPERSERIAL    0" \
        "`define A2_INSTR_DEBUG_OVERLAY    1" "`define A2_INSTR_DEBUG_OVERLAY    0"] $ptxt]
}
set pfh [open $profile_path w]; puts -nonewline $pfh $ptxt; close $pfh

# Deterministic build timestamp consumed by top.sv via `include "datetime.svh".
set dfh [open [file join $boarddir hdl datetime.svh] w]
puts $dfh "// Generated build timestamp"
puts $dfh "`define BUILD_DATETIME \"$build_datetime\""
close $dfh

# Patch top.sv (applied from boards/a2n20v2; upstream copy only).
if {[catch {exec patch -p0 -d $boarddir -i [file join $fwdir synth a2n20v2_top_ring9.patch]} pres]} {
    puts $pres
    error "a2n20v2_top_ring9.patch failed to apply"
}

# A2-4196: normalize the two parameter hooks introduced by the patch.
set top_path [file join $boarddir hdl top.sv]
set tfh [open $top_path r]; set ttxt [read $tfh]; close $tfh
set rmarker "localparam integer COPROC_RING_AW = 10;"
set emarker "localparam COPROC_ENABLE_RASTER = 1'b1;"
if {[string first $rmarker $ttxt] < 0 || [string first $rmarker $ttxt] != [string last $rmarker $ttxt]} {
    error "top.sv COPROC_RING_AW marker missing or ambiguous"
}
if {[string first $emarker $ttxt] < 0 || [string first $emarker $ttxt] != [string last $emarker $ttxt]} {
    error "top.sv COPROC_ENABLE_RASTER marker missing or ambiguous"
}
if {[string first ".SRC_W(280)," $ttxt] < 0 || [string first ".SRC_H(192)" $ttxt] < 0} {
    error "A2-4210 Config 2 top.sv shim geometry markers .SRC_W(280)/.SRC_H(192) missing"
}
set ttxt [string map [list \
    $rmarker "localparam integer COPROC_RING_AW = $ring_aw;" \
    $emarker "localparam COPROC_ENABLE_RASTER = 1'b$raster;"] $ttxt]
set tfh [open $top_path w]; puts -nonewline $tfh $ttxt; close $tfh

# Register WPU RTL in .gprj immediately BEFORE top.sv (vendor synthesis file
# order matters for the shim/interface compile).
set gprj [file join $boarddir a2n20v2.gprj]
set gfh [open $gprj r]; set gtxt [read $gfh]; close $gfh
set add ""
foreach f $wpu_files {
    append add "        <File path=\"../../hdl/wpu_coproc/$f\" type=\"file.verilog\" enable=\"1\"/>\n"
}
set topmarker {<File path="hdl/top.sv"}
set idx [string first $topmarker $gtxt]
if {$idx < 0 || [string first $topmarker $gtxt [expr {$idx + 1}]] >= 0} {
    error "a2n20v2.gprj top.sv entry missing or ambiguous"
}
set linestart [string last "\n" $gtxt $idx]
if {$linestart < 0} {
    set gtxt "${add}${gtxt}"
} else {
    incr linestart
    set gtxt [string range $gtxt 0 [expr {$linestart - 1}]]$add[string range $gtxt $linestart end]
}
foreach f $wpu_files {
    set rel "../../hdl/wpu_coproc/$f"
    set wi [string first $rel $gtxt]
    set ti [string first $topmarker $gtxt]
    if {$wi < 0 || $wi > $ti} {
        error "WPU RTL $rel not inserted before top.sv in a2n20v2.gprj"
    }
}
set gfh [open $gprj w]; puts -nonewline $gfh $gtxt; close $gfh

# Full vendor flow.  Keep the boarddir as CWD so Gowin writes every report
# (rpt/pin/power/bitstream) relative to boards/a2n20v2.
cd $boarddir
open_project $gprj
set_option -top_module top
run all

set pnr [file join $boarddir impl pnr a2n20v2.rpt.txt]
set tr [file join $boarddir impl pnr a2n20v2_tr_content.html]
if {![file exists $tr]} { set tr [file join $boarddir impl pnr a2n20v2.tr.html] }
set synr [file join $boarddir impl gwsynthesis a2n20v2_syn_resource.html]
if {![file exists $pnr] || ![file exists $tr] || ![file exists $synr]} {
    error "A2-4196 full-card reports missing (pnr=$pnr tr=$tr syn_resource=$synr); fail closed"
}
set checker [file join $fwdir synth check_a2n20v2_gowin_report.py]
set outjson [file join $work report-check.json]
if {[catch {exec python3 -I -B $checker --pnr-report $pnr --timing-report $tr --hierarchy-report $synr --ring-aw $ring_aw --raster-enabled $raster --out $outjson} chk]} {
    puts $chk
    error "A2-4210 full-card report checker FAILED closed"
}
puts $chk
puts "a2n20v2-fullcard-synth: PASS (NON-DEPLOYABLE-PROBE harness; MB4=$mb4 RING_AW=$ring_aw RASTER=$raster Config2=280x192; vendor Gowin EDA reports checked; owner flashing approval still required)"
