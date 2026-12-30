#!/usr/bin/env python3
"""Deterministic self-test for gen-bin-hotspot-map.py (HOST-only)."""
import importlib.util
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location(
    "gen_bin_hotspot_map", HERE / "gen-bin-hotspot-map.py")
G = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = G
spec.loader.exec_module(G)

CHECKS = 0
FAILURES = []


def check(label, cond):
    global CHECKS
    CHECKS += 1
    if not cond:
        FAILURES.append(label)
        print(f"FAIL: {label}")


LLD_MAP = HE_FIRST = """     VMA      LMA     Size Align Out     In      Symbol
       0        0        0     1 PROVIDE(__rc0 = 0x00)
     800      800        3     1 .maux_entry
     8b0      8b0       10     1         /x/crt0.o:(.text.maux_syscall_a)
     8bf      8bf       0d     1         /x/libmaux.a(crc16.o):(.text.maux__crc16)
     8cf      8cf        0     1                 maux__crc16
     900      900       40     1         /x/httpget.bin.lto.o:(.text.chip_dns)
     940      940       2c     1         /x/httpget.bin.lto.o:(.text.memcpy)
     950      950        0     1                 memcpy
     960      960       18     1         /x/libc.a(sha256.o):(.text)
     960      960        0     1                 sha256_init
     970      970       20     1         /x/libc.a(qsort.o):(.text.qsort)
"""

LBL = """al 00E149 .tmpfs_bulk_bank
al 00E100 .bulk_irq_entry
al 00E100 .bulk_irq_entry
garbage line
al ZZ nothex
"""

NM = """00000800 00000010 T maux_syscall
00000810 00000020 t helper_local
00000830 00000040 U undefined_sym
not a symbol line
"""

entries = G.parse_map_text(LLD_MAP)
by_sym = {e["symbol"]: e for e in entries}
check("lld: section-embedded symbol sized", by_sym.get("maux_syscall_a", {}).get("size") == 0x10)
check("lld: bare symbol inherits input-section size", by_sym.get("maux__crc16", {}).get("size") == 0x0D)
check("lld: generic .text + bare symbol", by_sym.get("sha256_init", {}).get("size") == 0x18)
check("lld: memcpy sized", by_sym.get("memcpy", {}).get("size") == 0x2C)
check("lld: PROVIDE/assignment skipped", not any(e["symbol"].startswith("__rc") for e in entries))
check("lld: empty map -> []", G.parse_map_text("") == [])
check("lld: garbage map -> []", G.parse_map_text("hello\nworld\n") == [])

cc65 = G.parse_cc65_map_text(
    "hell: \n".replace("hell:", "/x/chello.c.1.0.o:")
    + "    CODE              Offs=000000  Size=000153  Align=00001  Fill=0000\n"
    + "/x/maux.lib(_printf.o):\n"
    + "    CODE              Offs=00016D  Size=0003A2  Align=00001  Fill=0000\n")
check("cc65-map: module symbol", any(e["symbol"] == "_printf" and e["size"] == 0x3A2 for e in cc65))
check("cc65-map: empty -> []", G.parse_cc65_map_text("") == [])

lbl = G.parse_lbl_text(LBL)
check("lbl: dedup + parse", len(lbl) == 2 and lbl[0]["symbol"] == ".tmpfs_bulk_bank")
check("lbl: empty -> []", G.parse_lbl_text("") == [])

nm = G.parse_nm_text(NM)
check("nm: sized T symbols only", [e["symbol"] for e in nm] == ["maux_syscall", "helper_local"])
check("nm: empty -> []", G.parse_nm_text("") == [])

check("classify sha256", G.classify("sha256_transform") == "crypto-sha256")
check("classify crc32", G.classify("crc32_update") == "crc32-checksum")
check("classify crc16 maux", G.classify("maux__crc16") == "crc32-checksum")
check("classify zx02", G.classify("unZX02") == "compression")
check("classify divsi", G.classify("__divsi3") == "math32-div-mul")
check("classify mulsi", G.classify("__mulsi3") == "math32-div-mul")
check("classify regex", G.classify("regexec") == "regex")
check("classify json", G.classify("json_get") == "json")
check("classify dns", G.classify("chip_dns") == "dns-network")
check("classify resolve", G.classify("rc_dns_first_a") == "dns-network")
check("classify qsort", G.classify("qsort") == "sort")
check("classify memcpy", G.classify("memcpy") == "string-memory")
check("classify strcpy", G.classify("strcpy") == "string-memory")
check("classify syscall", G.classify("maux_syscall") == "syscalls")
check("classify SYS_", G.classify("SYS_SPAWN") == "syscalls")
check("classify GLOBAL mangled not regex",
      G.classify("_ZN12_GLOBAL__N_15printEPKcP6Status") == "other")
check("classify other", G.classify("main") == "other")
check("classify empty-ish", G.classify("_") == "other")

prof = G.extract_profile_hotspots(
    {"hotspots": [{"symbol": "sha256_block", "cycles": 1200},
                  {"name": "memcpy", "cycles": 50}, {"symbol": "x"}],
     "nested": {"symbols": [{"function": "qsort", "cycle_count": 9}]}})
check("profile: extracts symbol/cycles forms",
      prof == [{"symbol": "sha256_block", "cycles": 1200},
               {"symbol": "memcpy", "cycles": 50},
               {"symbol": "qsort", "cycles": 9}])
check("profile: non-dict -> []", G.extract_profile_hotspots(42) == [])
check("profile: empty dict -> []", G.extract_profile_hotspots({}) == [])

# A2-1618: a real a2prof summary uses `functions[].flat_cycles`; the
# mark_windows top lists are the same cycles in another view and must not be
# counted again.  Older hotspot-shaped exports keep going through the walker.
a2prof = G.extract_profile_hotspots({
    "cpu_model": "65C02", "cycles": 400,
    "functions": [{"name": "aux.b04:crc16", "flat_cycles": 100,
                   "cum_cycles": 120, "calls": 7},
                  {"name": "aux.b04:memcpy", "flat_cycles": 300}],
    "mark_windows": [{"kernel": 0,
                      "top_functions": [{"name": "crc16", "cycles": 100}]}],
})
check("a2prof: functions flat_cycles read",
      {h["symbol"]: h["cycles"] for h in a2prof} ==
      {"crc16": 100, "memcpy": 300})
check("a2prof: aux context prefix stripped, kernel kept",
      G.profile_symbol("aux.b11:expand_into") == "expand_into"
      and G.profile_symbol("lc.main:copy") == "lc.main:copy")
check("a2prof: mark_windows not double counted", len(a2prof) == 2)
win_only = G.extract_profile_hotspots({"mark_windows": [
    {"kernel": 0, "top_functions": [{"name": "__mulsi3", "cycles": 40}]},
    {"kernel": 1, "top_functions": [{"name": "__mulsi3", "cycles": 60}]}]})
check("a2prof: window fallback kept as window rows",
      win_only == [{"symbol": "__mulsi3", "cycles": 40},
                   {"symbol": "__mulsi3", "cycles": 60}])

binaries = {
    "httpget": {"kind": "lld-map", "symbols": [
        {"symbol": "chip_dns", "size": 0x40, "addr": "900"},
        {"symbol": "memcpy", "size": 0x2C, "addr": "940"},
        {"symbol": "sha256_init", "size": 0x18, "addr": "960"}]},
    "jq": {"kind": "lld-map", "symbols": [
        {"symbol": "memcpy", "size": 0x30, "addr": "100"},
        {"symbol": "json_get", "size": 0x99, "addr": "200"}]},
}
report = G.build_report(binaries, {"bulkio": []}, ["p.json"],
                        {"chip_dns": 777})
syms = {r["symbol"]: r for r in report["symbols"]}
check("agg: total bytes across callers", syms["memcpy"]["total_bytes"] == 0x2C + 0x30)
check("agg: caller_count", syms["memcpy"]["caller_count"] == 2)
check("agg: per-binary breakdown", syms["memcpy"]["callers"] == {"httpget": 0x2C, "jq": 0x30})
check("agg: profile cycles joined", syms["chip_dns"]["cycles"] == 777)
check("agg: category totals", report["categories"]["string-memory"]["total_bytes"] == 0x2C + 0x30)
check("agg: offload top is json/crypto/dns class",
      report["recommendations"]["a2cogs_rp2350_offload_top5"][0]["category"] in
      G.OFFLOAD_CATEGORIES)
check("agg: libmaux top present",
      len(report["recommendations"]["libmaux_optimization_top5"]) >= 1)

# A2-1618: % cycles and the cycle-weighted table.
# `chip_dns` holds all 777 profiled cycles; the underscores are stripped the
# way load_profiles stores them.
repc = G.build_report(binaries, {"bulkio": []}, ["p.json"], {"chip_dns": 777},
                      total_cycles=777)
csym = {r["symbol"]: r for r in repc["symbols"]}
check("pct: symbol share", csym["chip_dns"]["cycles_pct"] == 100.0)
check("pct: category share",
      repc["categories"]["dns-network"]["cycles_pct"] == 100.0)
check("pct: zero without a profile",
      all(r["cycles_pct"] == 0.0 for r in report["symbols"]))
check("cycle-weighted table built",
      [r["symbol"] for r in repc["cycle_weighted_top15"]][:1] == ["chip_dns"])
check("cycle-weighted empty without a profile",
      G.build_report(binaries, {"bulkio": []}, [], {})["cycle_weighted_top15"] == [])
check("profile total exposed", repc["profile_total_cycles"] == 777
      and report["profile_total_cycles"] == 0)
check("md: % cycles column present", "% cycles" in G.render_md(repc))

raw1 = json.dumps(report, sort_keys=True, indent=2) + "\n"
report2 = G.build_report(binaries, {"bulkio": []}, ["p.json"], {"chip_dns": 777})
raw2 = json.dumps(report2, sort_keys=True, indent=2) + "\n"
check("deterministic: identical JSON twice", raw1 == raw2)
check("deterministic: identical MD twice",
      G.render_md(report) == G.render_md(report2))
check("md: contains ranked tables",
      "A2CoGS/RP2350 offload candidates (top 5)" in G.render_md(report)
      and "libmaux size/cycle optimization" in G.render_md(report))
check("bin_name strips suffixes",
      G.bin_name(Path("httpget.bin.elf")) == "httpget"
      and G.bin_name(Path("jq.map")) == "jq")

# Missing-input grace: no binaries, no profiles still builds a report.
empty = G.build_report({}, {}, [], {})
check("grace: empty inputs build", empty["binary_count"] == 0 and empty["symbols"] == [])
check("grace: nonexistent root excluded",
      all(p.is_dir() for p in G.default_roots(["/nonexistent/a2-none"])))

print(f"PASS {CHECKS - len(FAILURES)}/{CHECKS} checks, {len(FAILURES)} failures"
      if not FAILURES else f"FAIL {len(FAILURES)}/{CHECKS} checks failed")
sys.exit(1 if FAILURES else 0)
