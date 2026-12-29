#!/usr/bin/env python3
"""Fail-closed parser for full-card a2n20v2 gw_sh synthesis/P&R/timing
reports (A2-4176). NON-DEPLOYABLE-PROBE harness.  This never fabricates a PASS: missing/unparseable
resource or timing evidence exits 1."""
import argparse, html, json, re, sys

def load(p):
    try:
        t = open(p, errors="replace").read()
    except OSError as e:
        raise SystemExit("FAIL: cannot read report %s: %s" % (p, e))
    if p.endswith((".html", ".htm")):
        t = re.sub(r"<[^>]+>", " ", t)
        t = html.unescape(t)
    return t

def parse_resources(t):
    out = {}
    # Gowin's report prints the total LUT4-consuming cell count before the
    # parenthesized breakdown, e.g.
    #   --LUT,ALU,ROM16 | 7690(6515 LUT, 1151 ALU, 24 ROM16)
    # ALU and ROM16 share LUT4 sites, so the total (7690) is what must be
    # gated against the 20,736-LUT4 device cap, not the inner 6515 LUT count.
    m = re.search(r"--?\s*LUT,ALU,ROM16\s*\|\s*(\d+)", t)
    if not m:
        m = re.search(
            r"\b(\d+)\s*\(\s*\d+\s+LUT,\s*\d+\s+ALU,\s*\d+\s+ROM16", t)
    if m:
        out["lut"] = int(m.group(1))
    else:
        m = re.search(r"\bLUTs?\b[^0-9\n]*(\d+)", t)
        if m: out["lut"] = int(m.group(1))
    for key, pat in [("dff", r"Register[^0-9\n]*(\d+)\s*/\s*(\d+)"),
                     ("bsram", r"BSRAM[^0-9\n]*(\d+)\s*/\s*(\d+)"),
                     ("dsp", r"DSP[^0-9\n]*(\d+)\s*/\s*(\d+)")]:
        m = re.search(pat, t)
        if m: out[key] = int(m.group(1))
    return out

def parse_clocks(t):
    clks = {}
    for m in re.finditer(r"Max frequency for clock\s*['\"]?([A-Za-z0-9_]+)['\"]?\s*:\s*([0-9.]+)\s*MHz", t):
        clks[m.group(1)] = float(m.group(2))
    for m in re.finditer(r"([A-Za-z0-9_]+)\s*\|\s*([0-9.]+)\s*MHz", t):
        clks.setdefault(m.group(1), float(m.group(2)))
    return clks

def run(pnr, tr, limits, out_path=None):
    rt = load(pnr); tt = load(tr)
    res = parse_resources(rt); clks = parse_clocks(tt)
    fails = []
    for k, lim in [("lut", limits["max_lut"]), ("dff", limits["max_dff"]),
                   ("bsram", limits["max_bsram"]), ("dsp", limits["max_dsp"])]:
        if k not in res:
            fails.append("missing %s usage" % k.upper())
        elif res[k] > lim:
            fails.append("%s %d > %d" % (k.upper(), res[k], lim))
    for name, lim in [("clk_logic", limits["min_logic"]),
                      ("clk_pixel", limits["min_pixel"]),
                      ("clk_hdmi", limits["min_hdmi"])]:
        if name not in clks:
            fails.append("missing %s timing" % name)
        elif clks[name] < lim:
            fails.append("%s %.2f < %.2f MHz" % (name, clks[name], lim))
    result = {"ok": not fails, "resources": res, "clocks_mhz": clks,
              "limits": limits, "failures": fails}
    js = json.dumps(result, sort_keys=True)
    print(js)
    if out_path:
        open(out_path, "w").write(js + "\n")
    return 0 if not fails else 1

def selftest():
    import contextlib, io, tempfile, os
    p = tempfile.NamedTemporaryFile("w", suffix=".rpt.txt", delete=False)
    p.write("3. Resource Usage Summary\n --LUT,ALU,ROM16 | 7690(6515 LUT, 1151 ALU, 24 ROM16) | -\n Register | 4227/15750 | 27%\n BSRAM | 45/46 | 98%\n DSP | 14/24 | 59%\n"); p.close()
    t = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
    t.write("Max frequency for clock 'clk_logic': 139.16 MHz\nMax frequency for clock 'clk_pixel': 150.0 MHz\nMax frequency for clock 'clk_hdmi': 140.0 MHz\n"); t.close()
    badt = badr = badl = None
    try:
        lim = dict(max_lut=20736, max_dff=15750, max_bsram=46, max_dsp=24,
                   min_logic=54.0, min_pixel=27.0, min_hdmi=135.0)
        ok = run(p.name, t.name, lim) == 0
        ok = ok and parse_resources(open(p.name).read()).get("lut") == 7690
        # negative fixtures: timing below, BSRAM over, total LUT+ALU+ROM16
        # over max_lut while inner LUT stays under the cap, parse missing
        badt = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
        badt.write("Max frequency for clock 'clk_logic': 139.16 MHz\nMax frequency for clock 'clk_pixel': 150.0 MHz\nMax frequency for clock 'clk_hdmi': 120.0 MHz\n"); badt.close()
        badr = tempfile.NamedTemporaryFile("w", suffix=".rpt.txt", delete=False)
        badr.write("--LUT,ALU,ROM16 | 9000(8000 LUT, 1 ALU, 0 ROM16)\nRegister | 4227/15750\nBSRAM | 47/46\nDSP | 14/24\n"); badr.close()
        badl = tempfile.NamedTemporaryFile("w", suffix=".rpt.txt", delete=False)
        badl.write("--LUT,ALU,ROM16 | 20737(15000 LUT, 5000 ALU, 737 ROM16)\nRegister | 4227/15750\nBSRAM | 45/46\nDSP | 14/24\n"); badl.close()
        ok = ok and run(p.name, badt.name, lim) == 1
        ok = ok and run(badr.name, t.name, lim) == 1
        ok = ok and run(badl.name, t.name, lim) == 1
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                missing_rc = run("/nonexistent-report", t.name, lim)
        except SystemExit:
            missing_rc = 1
        ok = ok and missing_rc != 0
    finally:
        for f in (p.name, t.name, badt.name if badt else None,
                  badr.name if badr else None,
                  badl.name if badl else None):
            if f:
                os.unlink(f)
    print("check_a2n20v2_gowin_report: SELFTEST %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1

ap = argparse.ArgumentParser()
ap.add_argument("--pnr-report"); ap.add_argument("--timing-report"); ap.add_argument("--out"); ap.add_argument("--selftest", action="store_true")
a = ap.parse_args()
if a.selftest: sys.exit(selftest())
if not a.pnr_report or not a.timing_report:
    ap.error("need --pnr-report and --timing-report")
sys.exit(run(a.pnr_report, a.timing_report, dict(
    max_lut=20736, max_dff=15750, max_bsram=46, max_dsp=24,
    min_logic=54.0, min_pixel=27.0, min_hdmi=135.0), a.out))
