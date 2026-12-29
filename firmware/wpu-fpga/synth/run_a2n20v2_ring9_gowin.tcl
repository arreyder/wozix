# A2-4176 full-card a2n20v2 gw_sh synthesis/P&R/timing harness.
# Deterministic temp tree; NEVER modifies upstream-cache/a2fpga_core.
set fwdir $::env(A2FPGA_WPU_FPGA_DIR)
set upstream $::env(A2FPGA_CORE_DIR)
set work [file normalize $::env(A2N20V2_GOWIN_WORK)]
file delete -force $work
file mkdir $work
file copy $upstream/hdl $work/hdl
file mkdir [file join $work boards]
file copy $upstream/boards/a2n20v2 [file join $work boards a2n20v2]
file delete -force [file join $work boards a2n20v2 impl]
file mkdir [file join $work hdl wpu_coproc]
foreach f {a2fpga_passive_tap.v a2fpga_tap_mmio.v a2fpga_proactive.v a2fpga_raster.v a2fpga_hdmi_overlay.v a2fpga_coproc_top.v a2n20v2_coproc_shim.sv} {
    file copy [file join $fwdir rtl $f] [file join $work hdl wpu_coproc $f]
}
set boarddir [file join $work boards a2n20v2]
exec patch -p0 -d $boarddir -i [file join $fwdir synth a2n20v2_top_ring9.patch]
set gprj [file join $boarddir a2n20v2.gprj]
set fh [open $gprj r]; set gtxt [read $fh]; close $fh
set add ""
foreach f {a2fpga_passive_tap.v a2fpga_tap_mmio.v a2fpga_proactive.v a2fpga_raster.v a2fpga_hdmi_overlay.v a2fpga_coproc_top.v a2n20v2_coproc_shim.sv} {
    append add "        <File path=\"../../hdl/wpu_coproc/$f\" type=\"file.verilog\" enable=\"1\"/>\n"
}
set gtxt [string map [list "</FileList>" "${add}    </FileList>"] $gtxt]
set fh [open $gprj w]; puts -nonewline $fh $gtxt; close $fh
open_project $gprj
set_option -top_module top
run syn
run place
run route
run timing
set pnr [file join $boarddir impl pnr a2n20v2.rpt.txt]
set tr [file join $boarddir impl pnr a2n20v2.tr.html]
if {![file exists $tr]} { set tr [file join $boarddir impl pnr a2n20v2_tr_content.html] }
if {![file exists $pnr] || ![file exists $tr]} { error "A2-4176 full-card reports missing; fail closed" }
exec python3 -I -B [file join $fwdir synth check_a2n20v2_gowin_report.py] --pnr-report $pnr --timing-report $tr --out [file join $work report-check.json]
puts "a2n20v2-fullcard-synth: PASS (NON-DEPLOYABLE-PROBE harness; vendor Gowin EDA reports checked; owner flashing approval still required)"
