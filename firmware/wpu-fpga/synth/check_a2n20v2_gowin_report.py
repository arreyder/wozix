#!/usr/bin/env python3
"""Fail-closed parser for full-card a2n20v2 gw_sh synthesis/P&R/timing
reports (A2-4176/A2-4196/A2-4210).  NON-DEPLOYABLE-PROBE harness.  This
never fabricates a PASS: missing/unparseable resource, timing, TNS, or
hierarchy evidence exits 1.

Supports:
  - Real Gowin EDA 1.9.11.03 timing HTML:
      Max Frequency Summary table rows:
        clk_logic 54.000(MHz) 76.625(MHz) 11 TOP
      explicit `No timing paths to get frequency of clk_hdmi!` handling,
      combined with Total Negative Slack Summary verification (0.000 TNS
      and 0 endpoints for Setup and Hold; all reported rows must be clean).
  - Legacy synthetic timing format (`Max frequency for clock '...': N MHz`
    and `clock | N MHz`) for backward compatibility.
  - Real Gowin hierarchy resource HTML (`a2n20v2_syn_resource.html`):
    fail-closed preservation assertions for u_coproc_shim, u_tap BSRAM
    >= 4 with RING_AW=10 (>= 2 with legacy RING_AW=9), u_pro REG > 0,
    and u_raster BSRAM >= 8 for A2-4210 Config 2 (280x192 1-bpp, 4 x
    2,048 B banks/buffer = 8 SDPB BSRAMs) when ENABLE_RASTER=1; bypass
    builds (ENABLE_RASTER=0) must have u_raster absent or BSRAM == 0.
    This catches the A2-4191 phi0-gating prune and any silent Gowin
    raster-framebuffer block pruning.
"""
import argparse, html, json, os, re, sys

MARK = "NON-DEPLOYABLE-PROBE"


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
        if m:
            out["lut"] = int(m.group(1))
    for key, pat in [("dff", r"Register[^0-9\n]*(\d+)\s*/\s*(\d+)"),
                     ("bsram", r"BSRAM[^0-9\n]*(\d+)\s*/\s*(\d+)"),
                     ("dsp", r"DSP[^0-9\n]*(\d+)\s*/\s*(\d+)")]:
        m = re.search(pat, t)
        if m:
            out[key] = int(m.group(1))
    return out


def parse_timing(t):
    """Return clocks, no-timing-path clocks, TNS summary, and format."""
    clocks = {}
    legacy = False
    for m in re.finditer(
            r"Max frequency for clock\s*['\"]?([A-Za-z0-9_]+)['\"]?\s*:\s*"
            r"([0-9.]+)\s*MHz", t):
        clocks[m.group(1)] = float(m.group(2))
        legacy = True
    for m in re.finditer(r"([A-Za-z0-9_]+)\s*\|\s*([0-9.]+)\s*MHz", t):
        clocks.setdefault(m.group(1), float(m.group(2)))
        legacy = True

    real_table = False
    m_real = re.search(
        r"Max Frequency Summary\s*:\s*(.*?)(?=(?:No timing paths to get "
        r"frequency|Total Negative Slack Summary|Timing Details|$))",
        t, re.S)
    if m_real:
        real_table = True
        body = m_real.group(1)
        # Real Gowin 1.9.11.03 table after tag stripping:
        #   1 clk_logic 54.000(MHz) 76.625(MHz) 11 TOP
        for row in re.finditer(
                r"([A-Za-z0-9_/\.]+)\s+([0-9.]+)\s*\(MHz\)\s*"
                r"([0-9.]+)\s*\(MHz\)", body):
            clocks[row.group(1)] = float(row.group(3))

    no_paths = set()
    for m in re.finditer(
            r"No timing paths to get frequency of\s+([^!\s]+)!", t):
        no_paths.add(m.group(1))

    tns = {}
    tns_section = False
    m_tns = re.search(
        r"Total Negative Slack Summary\s*:\s*(.*?)(?=(?:Timing Details|"
        r"Path Slacks Table|$))", t, re.S)
    if m_tns:
        tns_section = True
        body = m_tns.group(1)
        # Real flattened rows: clk_logic Setup 0.000 0
        for row in re.finditer(
                r"([A-Za-z0-9_/\.]+)\s+(Setup|Hold)\s+"
                r"(-?[0-9.]+)\s+(\d+)", body):
            name, typ = row.group(1), row.group(2)
            tns.setdefault(name, {})[typ] = {
                "endpoints_tns": float(row.group(3)),
                "num_endpoints": int(row.group(4)),
            }

    if real_table or no_paths or tns_section:
        fmt = "gowin_1_9_11" if (real_table or tns_section) else "mixed"
    elif legacy:
        fmt = "legacy"
    else:
        fmt = "unknown"
    return {
        "clocks_mhz": clocks,
        "no_timing_paths_clocks": sorted(no_paths),
        "tns_summary": tns,
        "timing_format": fmt,
        "legacy_format": legacy,
        "real_format": bool(real_table or no_paths or tns_section),
    }


def parse_hierarchy(t):
    """Parse Gowin's Hierarchy Module Resource HTML table.

    Real table columns (order): MODULE NAME, REG NUMBER, ALU NUMBER, LUT
    NUMBER, DSP NUMBER, BSRAM NUMBER, SSRAM NUMBER, ROM16 NUMBER.
    Rows in Gowin HTML are sibling `<td class="label">...` cells followed
    by seven centered value cells (some rows omit a `<tr>` wrapper).
    """
    rows = []
    pat = re.compile(
        r"<td[^>]*class\s*=\s*[\"']?label[\"']?[^>]*>(.*?)</td>(.*?)"
        r"(?=<td[^>]*class\s*=\s*[\"']?label[\"']?[^>]*>|</table>|$)",
        re.S | re.I)
    for m in pat.finditer(t):
        label_html, rest = m.group(1), m.group(2)
        vals = []
        for v in re.findall(
                r"<td[^>]*align\s*=\s*[\"']?center[\"']?[^>]*>(.*?)</td>",
                rest, re.S | re.I):
            vt = html.unescape(re.sub(r"<[^>]+>", " ", v)).strip()
            vals.append(vt)
        if len(vals) != 7:
            continue
        label = html.unescape(re.sub(r"<[^>]+>", " ", label_html))
        label = label.replace("\xa0", " ")
        label = re.sub(r"\s+", " ", label).strip()
        mm = re.match(r"^(.*?)\s*\(([^()]*)\)\s*$", label)
        if mm:
            name_raw, source = mm.group(1), mm.group(2)
        else:
            name_raw, source = label, ""
        name = re.sub(r"^[\s|`\-+]+", "", name_raw).strip()
        if not name or name == "MODULE NAME":
            continue

        def num(x, col):
            x = x.strip()
            if x in ("-", ""):
                return 0
            if not re.fullmatch(r"\d+", x):
                raise ValueError("bad %s value %r for %s" % (col, x, name))
            return int(x)

        try:
            row = {
                "name": name,
                "source": source,
                "reg": num(vals[0], "REG"),
                "alu": num(vals[1], "ALU"),
                "lut": num(vals[2], "LUT"),
                "dsp": num(vals[3], "DSP"),
                "bsram": num(vals[4], "BSRAM"),
                "ssram": num(vals[5], "SSRAM"),
                "rom16": num(vals[6], "ROM16"),
            }
        except ValueError:
            raise
        rows.append(row)
    return rows


def component_matches(name, leaf):
    return (name == leaf or name.endswith("." + leaf) or
            name.endswith("/" + leaf))


def check_hierarchy(rows, ring_aw=10, raster_enabled=1):
    """Fail-closed A2-4191/A2-4210 prune guard.  Returns (hits, failures)."""
    fails = []
    if not rows:
        return {}, ["hierarchy resource table empty/missing"]
    shim_rows = [r for r in rows if component_matches(r["name"], "u_coproc_shim")]
    tap_rows = [r for r in rows if component_matches(r["name"], "u_tap")]
    pro_rows = [r for r in rows if component_matches(r["name"], "u_pro")]
    raster_rows = [r for r in rows if component_matches(r["name"], "u_raster")]
    tap_min = 4 if ring_aw >= 10 else 2
    raster_bsram = max((r["bsram"] for r in raster_rows), default=0)
    hit = {
        "rows_parsed": len(rows),
        "ring_aw": ring_aw,
        "raster_enabled": raster_enabled,
        "u_coproc_shim_found": bool(shim_rows),
        "u_coproc_shim_reg": max((r["reg"] for r in shim_rows), default=0),
        "u_coproc_shim_lut": max((r["lut"] for r in shim_rows), default=0),
        "u_tap_rows": len(tap_rows),
        "u_tap_bsram_max": max((r["bsram"] for r in tap_rows), default=0),
        "u_tap_bsram_min_required": tap_min,
        "u_pro_rows": len(pro_rows),
        "u_pro_reg_max": max((r["reg"] for r in pro_rows), default=0),
        "u_raster_rows": len(raster_rows),
        "u_raster_bsram_max": raster_bsram,
        "u_raster_reg_max": max((r["reg"] for r in raster_rows), default=0),
        "u_raster_lut_max": max((r["lut"] for r in raster_rows), default=0),
    }
    if not shim_rows:
        fails.append("hierarchy missing u_coproc_shim (synthesis pruned shim)")
    elif hit["u_coproc_shim_reg"] <= 0 and hit["u_coproc_shim_lut"] <= 0:
        fails.append("hierarchy u_coproc_shim has no retained REG/LUT")
    if not tap_rows:
        fails.append("hierarchy missing u_tap")
    elif hit["u_tap_bsram_max"] < tap_min:
        fails.append("hierarchy u_tap BSRAM %d < %d (tap pruned or RING_AW mismatch)"
                     % (hit["u_tap_bsram_max"], tap_min))
    if not pro_rows:
        fails.append("hierarchy missing u_pro")
    elif hit["u_pro_reg_max"] <= 0:
        fails.append("hierarchy u_pro REG %d <= 0 (proactive pruned)"
                     % hit["u_pro_reg_max"])
    if raster_enabled:
        if not raster_rows:
            fails.append("hierarchy missing u_raster (Config 2 rasterizer pruned)")
        elif raster_bsram < 8:
            fails.append("hierarchy u_raster BSRAM %d < 8 (Config 2 4 bank/buf x2 "
                         "framebuffer must map to 8 SDPB BSRAMs)" % raster_bsram)
    else:
        if raster_bsram > 0:
            fails.append("hierarchy u_raster BSRAM %d > 0 in ENABLE_RASTER=0 "
                         "bypass (raster not compiled out)" % raster_bsram)
    return hit, fails


def discover_hierarchy(pnr_path):
    p = os.path.abspath(pnr_path)
    d = os.path.dirname(p)
    candidates = [
        os.path.join(os.path.dirname(d), "gwsynthesis",
                     "a2n20v2_syn_resource.html"),
        os.path.join(d, "a2n20v2_syn_resource.html"),
    ]
    for c in candidates:
        if os.path.isfile(c):
            return c
    return candidates[0]


def run(pnr, tr, limits, out_path=None, hierarchy_report=None,
        ring_aw=10, raster_enabled=1):
    rt = load(pnr)
    tt = load(tr)
    res = parse_resources(rt)
    timing = parse_timing(tt)
    clks = timing["clocks_mhz"]
    fails = []

    for k, lim in [("lut", limits["max_lut"]), ("dff", limits["max_dff"]),
                   ("bsram", limits["max_bsram"]), ("dsp", limits["max_dsp"])]:
        if k not in res:
            fails.append("missing %s usage" % k.upper())
        elif res[k] > lim:
            fails.append("%s %d > %d" % (k.upper(), res[k], lim))

    real = timing["real_format"]
    for name, lim in [("clk_logic", limits["min_logic"]),
                      ("clk_pixel", limits["min_pixel"])]:
        if name not in clks:
            fails.append("missing %s timing" % name)
        elif clks[name] < lim:
            fails.append("%s %.2f < %.2f MHz" % (name, clks[name], lim))

    hdmi_no_paths = "clk_hdmi" in timing["no_timing_paths_clocks"]
    if "clk_hdmi" in clks:
        if clks["clk_hdmi"] < limits["min_hdmi"]:
            fails.append("clk_hdmi %.2f < %.2f MHz"
                         % (clks["clk_hdmi"], limits["min_hdmi"]))
    elif real and hdmi_no_paths:
        # Explicit real-Gowin handling: no timed paths means no Fmax can be
        # fabricated; PASS only if the TNS summary proves 0.000/0 violations
        # for clk_hdmi Setup and Hold (checked below).
        pass
    else:
        fails.append("missing clk_hdmi timing")

    tns = timing["tns_summary"]
    if real:
        if not tns:
            fails.append("missing Total Negative Slack Summary (TNS) in "
                         "real Gowin timing report")
        else:
            for name in ("clk_logic", "clk_pixel", "clk_hdmi"):
                for typ in ("Setup", "Hold"):
                    row = tns.get(name, {}).get(typ)
                    if row is None:
                        fails.append("missing TNS %s %s" % (name, typ))
                    elif row["endpoints_tns"] != 0.0 or \
                            row["num_endpoints"] != 0:
                        fails.append(
                            "TNS %s %s %.3f endpoints %d (must be 0.000/0)"
                            % (name, typ, row["endpoints_tns"],
                               row["num_endpoints"]))
            # Stricter fail-closed: every clock row printed in the real TNS
            # summary must be clean (0.000 TNS, 0 negative endpoints).
            for name, entries in sorted(tns.items()):
                for typ, row in sorted(entries.items()):
                    if row["endpoints_tns"] != 0.0 or \
                            row["num_endpoints"] != 0:
                        msg = ("TNS summary %s %s %.3f endpoints %d "
                               "(must be 0.000/0)" %
                               (name, typ, row["endpoints_tns"],
                                row["num_endpoints"]))
                        if msg not in fails:
                            fails.append(msg)

    # Hierarchy preservation gate (A2-4196; catches silent Gowin pruning).
    hier_path = hierarchy_report or discover_hierarchy(pnr)
    hier_rows = []
    hier_hit = {}
    if not os.path.isfile(hier_path):
        fails.append("missing hierarchy report %s" % hier_path)
    else:
        try:
            ht = open(hier_path, errors="replace").read()
        except OSError as e:
            fails.append("cannot read hierarchy report %s: %s"
                         % (hier_path, e))
            ht = ""
        try:
            hier_rows = parse_hierarchy(ht)
        except ValueError as e:
            fails.append("hierarchy parse error: %s" % e)
            hier_rows = []
        hier_hit, hfails = check_hierarchy(hier_rows, ring_aw, raster_enabled)
        fails.extend(hfails)

    result = {
        "ok": not fails,
        "resources": res,
        "clocks_mhz": clks,
        "clk_hdmi_no_timing_paths": hdmi_no_paths,
        "no_timing_paths_clocks": timing["no_timing_paths_clocks"],
        "tns_summary": tns,
        "timing_format": timing["timing_format"],
        "hierarchy": hier_hit,
        "hierarchy_rows": hier_rows,
        "limits": limits,
        "ring_aw": ring_aw,
        "raster_enabled": raster_enabled,
        "failures": fails,
        "marker": MARK,
    }
    js = json.dumps(result, sort_keys=True)
    print(js)
    if out_path:
        with open(out_path, "w") as f:
            f.write(js + "\n")
    return 0 if not fails else 1


def selftest():
    import contextlib, io, tempfile, os
    p = tempfile.NamedTemporaryFile("w", suffix=".rpt.txt", delete=False)
    p.write("3. Resource Usage Summary\n"
            " --LUT,ALU,ROM16 | 8113(6676 LUT, 1413 ALU, 24 ROM16) | -\n"
            " Register | 4228/15750 | 27%\n"
            " BSRAM | 35/46 | 77%\n"
            " DSP | 13/24 | 55%\n")
    p.close()
    # Real Gowin EDA V1.9.11.03 timing HTML format fixture (flattened text
    # matching the actual report generator, including clk_hdmi no-paths).
    treal = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
    treal.write(
        "Timing Analysis Report\nTool Version V1.9.11.03 Education\n"
        "Max Frequency Summary:\n"
        "NO. Clock Name Constraint Actual Fmax Logic Level Entity\n"
        "1 clk_logic 54.000(MHz) 76.625(MHz) 11 TOP\n"
        "2 clk_pixel 27.000(MHz) 46.208(MHz) 14 TOP\n"
        "No timing paths to get frequency of clk!\n"
        "No timing paths to get frequency of clk_hdmi!\n"
        "Total Negative Slack Summary:\n"
        "Clock Name Analysis Type Endpoints TNS Number of Endpoints\n"
        "clk_logic Setup 0.000 0\n"
        "clk_logic Hold 0.000 0\n"
        "clk_pixel Setup 0.000 0\n"
        "clk_pixel Hold 0.000 0\n"
        "clk_hdmi Setup 0.000 0\n"
        "clk_hdmi Hold 0.000 0\n"
    )
    treal.close()
    # Real Gowin hierarchy module resource fixture (genuine GB10 rows plus
    # the A2-4210 Config 2 rasterizer row with 8 BSRAM).
    raster_row_snip = (
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_raster\n"
        " (/tmp/x/hdl/wpu_coproc/a2fpga_raster.v)</td>"
        "<td align = \"center\">140</td><td align = \"center\">190</td>"
        "<td align = \"center\">700</td><td align = \"center\">-</td>"
        "<td align = \"center\">8</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n")
    hgood = tempfile.NamedTemporaryFile("w", suffix=".html", delete=False)
    hgood.write(
        "<html><body><h1>Hierarchy Module Resource</h1><table>\n"
        "<tr><th class=\"label\">MODULE NAME</th>"
        "<th class=\"label\">REG NUMBER</th><th class=\"label\">ALU NUMBER</th>"
        "<th class=\"label\">LUT NUMBER</th><th class=\"label\">DSP NUMBER</th>"
        "<th class=\"label\">BSRAM NUMBER</th>"
        "<th class=\"label\">SSRAM NUMBER</th><th class=\"label\">ROM16 NUMBER</th></tr>\n"
        "<tr><td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--gen_pixel_stream_video.u_coproc_shim\n"
        " (/tmp/x/boards/a2n20v2/hdl/top.sv)</td>"
        "<td align = \"center\">10</td><td align = \"center\">-</td>"
        "<td align = \"center\">12</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n"
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_coproc\n"
        " (/tmp/x/hdl/wpu_coproc/a2n20v2_coproc_shim.sv)</td>"
        "<td align = \"center\">2</td><td align = \"center\">-</td>"
        "<td align = \"center\">240</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n"
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_tap\n"
        " (/tmp/x/hdl/wpu_coproc/a2fpga_coproc_top.v)</td>"
        "<td align = \"center\">163</td><td align = \"center\">10</td>"
        "<td align = \"center\">306</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n"
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_tap\n"
        " (/tmp/x/hdl/wpu_coproc/a2fpga_tap_mmio.v)</td>"
        "<td align = \"center\">169</td><td align = \"center\">171</td>"
        "<td align = \"center\">176</td><td align = \"center\">-</td>"
        "<td align = \"center\">4</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n"
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_pro\n"
        " (/tmp/x/hdl/wpu_coproc/a2fpga_coproc_top.v)</td>"
        "<td align = \"center\">870</td><td align = \"center\">234</td>"
        "<td align = \"center\">1500</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td><td align = \"center\">8</td>"
        "<td align = \"center\">-</td></tr>\n"
        + raster_row_snip +
        "</table></body></html>\n")
    hgood.close()
    # Pruned negative control: shim still present, tap/pro resources gone.
    hbad = tempfile.NamedTemporaryFile("w", suffix=".html", delete=False)
    hgood_text = open(hgood.name).read()
    hbad.write(hgood_text
               .replace(">4</td><td align = \"center\">-</td>",
                        ">-</td><td align = \"center\">-</td>")
               .replace(">870</td>", ">-</td>"))
    hbad.close()
    # Raster negative/positive fixtures derived from the valid hierarchy.
    hrasterbad = tempfile.NamedTemporaryFile("w", suffix=".html", delete=False)
    hrasterbad.write(hgood_text.replace(
        raster_row_snip,
        raster_row_snip.replace(">8</td>", ">0</td>")))
    hrasterbad.close()
    hnoraster = tempfile.NamedTemporaryFile("w", suffix=".html", delete=False)
    hnoraster.write(hgood_text.replace(raster_row_snip, ""))
    hnoraster.close()
    hring9 = tempfile.NamedTemporaryFile("w", suffix=".html", delete=False)
    hring9.write(hgood_text.replace(
        ">4</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n"
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_pro\n",
        ">2</td><td align = \"center\">-</td>"
        "<td align = \"center\">-</td></tr>\n"
        "<td class=\"label\">&nbsp;&nbsp;&nbsp;&nbsp|--u_pro\n"))
    hring9.close()
    # Legacy format compatibility fixture.
    tlegacy = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
    tlegacy.write("Max frequency for clock 'clk_logic': 139.16 MHz\n"
                  "Max frequency for clock 'clk_pixel': 150.0 MHz\n"
                  "Max frequency for clock 'clk_hdmi': 140.0 MHz\n")
    tlegacy.close()
    # Real-format negative fixtures: slow clk_logic and nonzero TNS.
    tslow = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
    tslow.write(open(treal.name).read().replace(
        "54.000(MHz) 76.625(MHz)", "54.000(MHz) 50.000(MHz)"))
    tslow.close()
    ttns = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
    ttns.write(open(treal.name).read().replace(
        "clk_hdmi Setup 0.000 0", "clk_hdmi Setup -0.100 1"))
    ttns.close()
    # Legacy resource negative fixtures.
    badr = tempfile.NamedTemporaryFile("w", suffix=".rpt.txt", delete=False)
    badr.write("--LUT,ALU,ROM16 | 9000(8000 LUT, 1 ALU, 0 ROM16)\n"
               "Register | 4227/15750\nBSRAM | 47/46\nDSP | 14/24\n")
    badr.close()
    badl = tempfile.NamedTemporaryFile("w", suffix=".rpt.txt", delete=False)
    badl.write("--LUT,ALU,ROM16 | 20737(15000 LUT, 5000 ALU, 737 ROM16)\n"
               "Register | 4227/15750\nBSRAM | 45/46\nDSP | 14/24\n")
    badl.close()
    # Legacy timing negative fixture (clk_hdmi below 135 MHz).
    badt = tempfile.NamedTemporaryFile("w", suffix=".tr.html", delete=False)
    badt.write("Max frequency for clock 'clk_logic': 139.16 MHz\n"
               "Max frequency for clock 'clk_pixel': 150.0 MHz\n"
               "Max frequency for clock 'clk_hdmi': 120.0 MHz\n")
    badt.close()
    ok = True
    try:
        lim = dict(max_lut=20736, max_dff=15750, max_bsram=46, max_dsp=24,
                   min_logic=54.0, min_pixel=27.0, min_hdmi=135.0)
        # Real Gowin 1.9.11.03 timing+PnR fixture PASS (silence JSON noise).
        with contextlib.redirect_stdout(io.StringIO()):
            rc = run(p.name, treal.name, lim, hierarchy_report=hgood.name)
        ok = ok and rc == 0
        # Legacy format compatibility PASS.
        with contextlib.redirect_stdout(io.StringIO()):
            rc = run(p.name, tlegacy.name, lim, hierarchy_report=hgood.name)
        ok = ok and rc == 0
        # Parse-level assertions.
        res = parse_resources(open(p.name).read())
        tim = parse_timing(open(treal.name).read())
        rows = parse_hierarchy(open(hgood.name).read())
        ok = ok and res.get("lut") == 8113
        ok = ok and tim["clocks_mhz"].get("clk_logic") == 76.625
        ok = ok and tim["clocks_mhz"].get("clk_pixel") == 46.208
        ok = ok and "clk_hdmi" in tim["no_timing_paths_clocks"]
        ok = ok and len(rows) == 6
        # Negative: pruned hierarchy MUST fail closed (real resources and
        # timing still PASS, only hierarchy preservation fails).
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            rc = run(p.name, treal.name, lim, hierarchy_report=hbad.name)
        ok = ok and rc == 1 and "u_tap BSRAM" in buf.getvalue() and \
            "u_pro REG" in buf.getvalue()
        # Config 2 raster preservation: missing/zero-BSRAM raster fails
        # when ENABLE_RASTER=1, passes when ENABLE_RASTER=0 (bypass).
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            rc = run(p.name, treal.name, lim,
                     hierarchy_report=hrasterbad.name)
        ok = ok and rc == 1 and "u_raster BSRAM" in buf.getvalue()
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            rc = run(p.name, treal.name, lim,
                     hierarchy_report=hnoraster.name)
        ok = ok and rc == 1 and "u_raster" in buf.getvalue()
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(p.name, treal.name, lim,
                            hierarchy_report=hnoraster.name,
                            raster_enabled=0) == 0
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            rc = run(p.name, treal.name, lim, hierarchy_report=hgood.name,
                     raster_enabled=0)
        ok = ok and rc == 1 and "bypass" in buf.getvalue()
        # RING_AW=10 requires tap BSRAM >=4; the RING_AW=9 fixture
        # (tap child 2) passes only with ring_aw=9.
        with contextlib.redirect_stdout(io.StringIO()) as buf:
            rc = run(p.name, treal.name, lim,
                     hierarchy_report=hring9.name, ring_aw=10)
        ok = ok and rc == 1 and "u_tap BSRAM" in buf.getvalue()
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(p.name, treal.name, lim,
                            hierarchy_report=hring9.name, ring_aw=9) == 0
        # Negative: real-format slow clk_logic and nonzero TNS must fail.
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(p.name, tslow.name, lim,
                            hierarchy_report=hgood.name) == 1
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(p.name, ttns.name, lim,
                            hierarchy_report=hgood.name) == 1
        # Legacy negative fixtures still fail.
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(p.name, badt.name, lim,
                            hierarchy_report=hgood.name) == 1
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(badr.name, treal.name, lim,
                            hierarchy_report=hgood.name) == 1
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(badl.name, treal.name, lim,
                            hierarchy_report=hgood.name) == 1
        # Missing timing/failure files fail closed.
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                missing_rc = run("/nonexistent-report", treal.name, lim,
                                 hierarchy_report=hgood.name)
        except SystemExit:
            missing_rc = 1
        ok = ok and missing_rc != 0
        with contextlib.redirect_stdout(io.StringIO()):
            ok = ok and run(p.name, treal.name, lim,
                            hierarchy_report="/nonexistent-hierarchy.html") == 1
    finally:
        for f in (p.name, treal.name, hgood.name, hbad.name,
                  hrasterbad.name, hnoraster.name, hring9.name,
                  tlegacy.name, tslow.name, ttns.name, badr.name,
                  badl.name, badt.name):
            if f:
                os.unlink(f)
    print("check_a2n20v2_gowin_report: SELFTEST %s" %
          ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


ap = argparse.ArgumentParser()
ap.add_argument("--pnr-report")
ap.add_argument("--timing-report")
ap.add_argument("--hierarchy-report")
ap.add_argument("--out")
ap.add_argument("--ring-aw", type=int, choices=(9, 10), default=10,
                help="expected Bank-0 tap RING_AW (Config 2 default 10)")
ap.add_argument("--raster-enabled", type=int, choices=(0, 1), default=1,
                help="1 expects Config 2 u_raster 8 BSRAM; 0 expects bypass")
ap.add_argument("--selftest", action="store_true")
a = ap.parse_args()
if a.selftest:
    sys.exit(selftest())
if not a.pnr_report or not a.timing_report:
    ap.error("need --pnr-report and --timing-report")
sys.exit(run(a.pnr_report, a.timing_report, dict(
    max_lut=20736, max_dff=15750, max_bsram=46, max_dsp=24,
    min_logic=54.0, min_pixel=27.0, min_hdmi=135.0), a.out,
    a.hierarchy_report, a.ring_aw, a.raster_enabled))
