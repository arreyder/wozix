#!/usr/bin/env python3
"""check-probe-labels.py -- GitHub #18 Gate 1 labelling gate (A2-1913).

Every standalone LFSR timing-probe artifact and every gate that reports
its numbers must carry the explicit `NON-DEPLOYABLE-PROBE` label:

  - rtl/tap_pnr_top.v, rtl/coproc_pnr_top.v,
    rtl/proactive_pnr_top.v, rtl/flight_recorder_pnr_top.v (probe tops)
  - test/check_par_fmax.py, test/check_coproc_pnr.py (gate scripts)
  - Makefile                                        (target banners + .fs names)
  - docs/hardware/wpu/a2fpga-passive-tap-synth.md
  - docs/hardware/wpu/a2fpga-slot-register-map.md

The gate output itself must also carry the label: a `par-gate: PASS`
(or FAIL) line without a following `NON-DEPLOYABLE-PROBE` line is
rejected, so a future edit that drops the banner fails this gate.

Usage:
  python3 -I -B test/check-probe-labels.py            # real artifacts
  python3 -I -B test/check-probe-labels.py --selftest # negative fixtures

Exit: 0 pass, 1 a label is missing, 2 usage.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MARK = 'NON-DEPLOYABLE-PROBE'

PROBE_FILES = [
    ROOT / 'rtl/tap_pnr_top.v',
    ROOT / 'rtl/coproc_pnr_top.v',
    ROOT / 'rtl/coproc_raster_pnr_top.v',
    ROOT / 'rtl/coproc_ring9_overlay_pnr_top.v',
    ROOT / 'rtl/a2fpga_hdmi_overlay.v',
    ROOT / 'rtl/a2n20v2_coproc_shim.sv',
    ROOT / 'rtl/a2n20v2_coproc_stub_ifs.sv',
    ROOT / 'rtl/tb_a2n20v2_coproc_shim.sv',
    ROOT / 'rtl/mesh_transform_feasibility_top.v',
    ROOT / 'synth/check_a2n20v2_gowin_report.py',
    ROOT / 'rtl/proactive_pnr_top.v',
    ROOT / 'rtl/flight_recorder_pnr_top.v',
    ROOT / 'test/check_par_fmax.py',
    ROOT / 'test/check_coproc_pnr.py',
    ROOT / 'Makefile',
    ROOT.parent.parent / 'docs/hardware/wpu/a2fpga-passive-tap-synth.md',
    ROOT.parent.parent / 'docs/hardware/wpu/a2fpga-slot-register-map.md',
    ROOT.parent.parent / 'docs/hardware/wpu/a2fpga-flight-recorder.md',
    ROOT.parent.parent / 'docs/hardware/wpu/a2fpga-ring9-fullcard-integration.md',
]


def has_label(text):
    return MARK in text


def gate_output_ok(text):
    """A gate summary line must be followed (in the same output) by an
    explicit NON-DEPLOYABLE-PROBE line."""
    lines = [ln.strip() for ln in text.splitlines()]
    summaries = ('par-gate: PASS', 'par-gate: FAIL',
                 'coproc-pnr: PASS', 'coproc-pnr: FAIL',
                 'coproc-ring9-pnr: PASS', 'coproc-ring9-pnr: FAIL',
                 'a2n20v2-fullcard-synth: SKIP',
                 'a2n20v2-fullcard-synth: PASS',
                 'a2n20v2-fullcard-synth: FAIL')
    has_summary = any(ln.startswith(summaries) for ln in lines)
    # Forbid positive deployable/full-card timing-closure claims in a gate
    # output (bad token counts as a claim only without a negation/probe mark).
    claim = re.compile(r'(?i)(?<!NON-)(?<!non-)\b(?:is|are|now)\s+(?:fully\s+)?'
                       r'(?:deployable|full-card\s+timing\s+closure)\b')
    bad = any(claim.search(ln) for ln in lines)
    return has_summary and has_label(text) and not bad


def check_files(paths):
    ok = True
    for p in paths:
        try:
            text = p.read_text()
        except OSError as e:
            print(f'check-probe-labels: MISSING {p} ({e})')
            ok = False
            continue
        if not has_label(text):
            print(f'check-probe-labels: FAIL {p}: missing {MARK}')
            ok = False
        else:
            print(f'check-probe-labels: ok {p.relative_to(ROOT.parent.parent)}')
    return ok


def selftest(tmp):
    ok = True
    unlabeled = tmp / 'probe_unlabeled.v'
    unlabeled.write_text('module probe; endmodule\n')
    labeled = tmp / 'probe_labeled.v'
    labeled.write_text(f'// {MARK}: fixture\nmodule probe; endmodule\n')
    if has_label(unlabeled.read_text()):
        print('check-probe-labels: selftest FAIL (unlabeled fixture accepted)')
        ok = False
    if not has_label(labeled.read_text()):
        print('check-probe-labels: selftest FAIL (labeled fixture rejected)')
        ok = False
    if gate_output_ok('par-gate: PASS (5 seeds: 120..140 MHz)\n'):
        print('check-probe-labels: selftest FAIL (unlabeled gate output accepted)')
        ok = False
    if not gate_output_ok('par-gate: PASS (5 seeds: 120..140 MHz)\n'
                          f'par-gate: {MARK} (standalone probe)\n'):
        print('check-probe-labels: selftest FAIL (labeled gate output rejected)')
        ok = False
    if gate_output_ok('coproc-ring9-pnr: PASS (8 seeds)\n'):
        print('check-probe-labels: selftest FAIL (unlabeled ring9 gate accepted)')
        ok = False
    if not gate_output_ok('coproc-ring9-pnr: PASS (8 seeds)\n'
                          f'coproc-ring9-pnr: {MARK} (not full-card timing closure; never flash)\n'):
        print('check-probe-labels: selftest FAIL (labeled ring9 gate rejected)')
        ok = False
    if not gate_output_ok('a2n20v2-fullcard-synth: SKIP (NON-DEPLOYABLE-PROBE harness; gw_sh absent; not full-card timing closure)\n'):
        print('check-probe-labels: selftest FAIL (fullcard SKIP label rejected)')
        ok = False
    if gate_output_ok('coproc-ring9-pnr: PASS (8 seeds)\n// is now deployable full-card timing closure\n'
                      f'// {MARK}\n'):
        print('check-probe-labels: selftest FAIL (deployable claim accepted)')
        ok = False
    if ok:
        print('check-probe-labels: selftest PASS (negative fixtures rejected, '
              'labeled fixtures accepted)')
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--selftest', action='store_true')
    args = ap.parse_args()
    import tempfile
    tmp = Path(tempfile.mkdtemp(prefix='a2-1913-probe-labels-'))
    try:
        if args.selftest:
            return 0 if selftest(tmp) else 1
        ok = check_files(PROBE_FILES)
        # The negative cases run every time so the gate proves it can fail.
        ok = selftest(tmp) and ok
    finally:
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)
    if ok:
        print('check-probe-labels: PASS (all probe artifacts labelled)')
        return 0
    print('check-probe-labels: FAIL')
    return 1


if __name__ == '__main__':
    sys.exit(main())
