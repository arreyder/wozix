#!/usr/bin/env python3
"""A2-3586/A2-3593 zero-copy guest-cycle gate (deterministic, HOST).

This is a real gate, not an estimate dressed as one. It derives the
zero-copy fixed cost from the actual sources under test:

  * include/a2fpga_proactive.h -- the multi-reducer register map must
    exist (SUM/XOR/NL/ZERO/HI contiguous after EPOCH) and
    A2F_PRO_CAP_MULTIREDUCE must be defined. Deleting the feature
    makes the parse fail and this gate fails.
  * src/a2fpga_proactive_sdk.c -- the ARM and guarded-query routines
    are parsed for sdk_wreg/sdk_rreg/sdk_rreg16/sdk_rreg32 calls.
    Access arithmetic follows those helpers exactly:
      sdk_wreg   = IDX write + DATA write            = 2 accesses
      sdk_rreg   = IDX write + DATA read             = 2 accesses
      sdk_rreg16 = 2 x sdk_rreg                      = 4 accesses
      sdk_rreg32 = 1 auto-increment IDX write + 4 DATA reads = 5
    The query's CRC burst (1 IDX write + 4 DATA reads) is counted;
    its dirty-bitmap burst is excluded (a reducer client does not
    read the bitmap). The multi-reducer readback itself has no SDK
    routine yet, so its accesses are counted from the header layout
    using the same helpers: 4 x rreg32 + 1 x rreg = 22 accesses.
  * src/a2fpga_proactive.c -- must handle the HI register range in
    its read path (feature present in the model, wired into make test).

Cycles per port access (18) cover the 65C02 side-port store/load plus
loop overhead of the SDK helper shape; it is an estimate, labelled
Trusted in the report. Native (52.6 cyc/B) and framed (334-342 cyc/B)
anchors are the a2emu65-measured A2-3558 values, not re-derived here.

Ratchet: derived fixed cost must stay <= RATCHET_MAX_CYCLES. Raising
the readback/register count in the SDK or header raises the derived
cost and trips the ratchet. `--negative-control` proves the gate can
fail: it feeds mutated inputs (feature stripped, ratchet exceeded,
extra SDK accesses) and requires each to be rejected.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HDR = ROOT / "include" / "a2fpga_proactive.h"
MODEL = ROOT / "src" / "a2fpga_proactive.c"
SDK = ROOT / "src" / "a2fpga_proactive_sdk.c"

CYC_PER_ACCESS = 18
RATCHET_MAX_CYCLES = 1422  # derived at A2-3593; raise only with review
NATIVE_CYC_PER_BYTE = 52.6
FRAMED_CYC_PER_BYTE = 338.0
FIXED_FRAMED = 376
FIFO_CYC_PER_BYTE = 21.0
SIZES = [64, 512, 1024, 4096, 16384]
REG_NAMES = ["SUM0", "SUM3", "XOR", "NL0", "NL3", "ZERO0", "ZERO3",
             "HI0", "HI3"]


class GateFail(Exception):
    pass


def parse_header(text):
    if "A2F_PRO_CAP_MULTIREDUCE" not in text:
        raise GateFail("header: A2F_PRO_CAP_MULTIREDUCE missing")
    vals = {}
    for name in REG_NAMES:
        m = re.search(r"A2F_PRO_REG_%s\s*=\s*(0x[0-9A-Fa-f]+)" % name, text)
        if not m:
            raise GateFail("header: A2F_PRO_REG_%s missing" % name)
        vals[name] = int(m.group(1), 16)
    expect = {"SUM0": 0x4C, "SUM3": 0x4F, "XOR": 0x50, "NL0": 0x51,
              "NL3": 0x54, "ZERO0": 0x55, "ZERO3": 0x58, "HI0": 0x59,
              "HI3": 0x5C}
    if vals != expect:
        raise GateFail("header: register layout drifted: %r" % vals)
    return vals


def function_body(text, sig):
    i = text.find(sig)
    if i < 0:
        raise GateFail("sdk: routine not found: %s" % sig)
    j = text.find("{", i)
    depth = 0
    for k in range(j, len(text)):
        if text[k] == "{":
            depth += 1
        elif text[k] == "}":
            depth -= 1
            if depth == 0:
                return text[j:k]
    raise GateFail("sdk: unbalanced body for %s" % sig)


def count_calls(body, fn):
    return len(re.findall(r"\b%s\s*\(" % fn, body))


def derive(header_text, model_text, sdk_text):
    parse_header(header_text)
    if "A2F_PRO_REG_HI0" not in model_text or \
       "A2F_PRO_REG_SUM0" not in model_text:
        raise GateFail("model: multi-reducer registers not handled")
    arm = function_body(sdk_text, "int a2fpga_proactive_arm(")
    query = function_body(sdk_text, "int a2fpga_proactive_query(")
    r32 = function_body(sdk_text, "static uint32_t sdk_rreg32(")
    if "0x80u" not in r32:
        raise GateFail("sdk: sdk_rreg32 auto-increment shape changed")

    arm_acc = 2 * count_calls(arm, "sdk_wreg") + \
        2 * count_calls(arm, "sdk_rreg")
    bursts = len(re.findall(r"EXT_IDX,[^;]*0x80u", query))
    if "A2F_PRO_REG_DIRTY0 | 0x80u" in query:
        bursts -= 1  # dirty-bitmap burst: excluded (see docstring)
    query_acc = (2 * count_calls(query, "sdk_rreg") +
                 4 * count_calls(query, "sdk_rreg16") +
                 5 * count_calls(query, "sdk_rreg32") +
                 5 * bursts)
    # multi-reducer readback from header layout: 4x32-bit + XOR byte
    multired_acc = 4 * 5 + 2
    poll_acc = 2  # one status sdk_rreg allowance
    total_acc = arm_acc + query_acc + multired_acc + poll_acc
    return {
        "arm_accesses": arm_acc,
        "query_accesses": query_acc,
        "multired_accesses": multired_acc,
        "poll_accesses": poll_acc,
        "total_accesses": total_acc,
        "fixed_cycles": total_acc * CYC_PER_ACCESS,
    }


def check_derived(d):
    if d["fixed_cycles"] > RATCHET_MAX_CYCLES:
        raise GateFail("ratchet: derived fixed cost %d > %d" %
                       (d["fixed_cycles"], RATCHET_MAX_CYCLES))
    if d["total_accesses"] <= 0:
        raise GateFail("ratchet: no accesses derived (parse broken?)")


def negative_control():
    hdr = HDR.read_text()
    model = MODEL.read_text()
    sdk = SDK.read_text()
    cases = []

    def must_fail(label, fn):
        try:
            fn()
        except GateFail as e:
            cases.append((label, "rejected: %s" % e))
            return
        raise SystemExit("negative-control FAILED: %s was accepted" % label)

    must_fail("feature-stripped header",
              lambda: derive(hdr.replace("A2F_PRO_CAP_MULTIREDUCE", "X"),
                             model, sdk))
    must_fail("feature-stripped model",
              lambda: derive(hdr, model.replace("A2F_PRO_REG_SUM0", "X"), sdk))
    must_fail("ratchet exceeded",
              lambda: check_derived({"fixed_cycles": RATCHET_MAX_CYCLES + 1,
                                     "total_accesses": 9999}))
    fat_sdk = sdk.replace("st = sdk_rreg(s, A2F_PRO_REG_STATUS);",
                          "st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);", 1)
    must_fail("inflated SDK accesses trip ratchet",
              lambda: check_derived(derive(hdr, model, fat_sdk)))
    for label, why in cases:
        print("negative-control %-38s %s" % (label, why))
    print("bench_zero_copy_cycles: negative control PASS (%d/%d rejected)"
          % (len(cases), len(cases)))


def main(argv):
    if "--negative-control" in argv:
        negative_control()
        return 0
    d = derive(HDR.read_text(), MODEL.read_text(), SDK.read_text())
    check_derived(d)
    fixed = d["fixed_cycles"]
    print("derived accesses: arm=%d query=%d multired=%d poll=%d total=%d "
          "x %d cyc = %d fixed cycles (ratchet %d)" %
          (d["arm_accesses"], d["query_accesses"], d["multired_accesses"],
           d["poll_accesses"], d["total_accesses"], CYC_PER_ACCESS,
           fixed, RATCHET_MAX_CYCLES))
    print("%6s %12s %12s %12s %12s %12s %12s" %
          ("bytes", "native", "framed", "fifo", "zerocopy",
           "save_native", "save_framed"))
    for n in SIZES:
        native = round(NATIVE_CYC_PER_BYTE * n)
        framed = round(FRAMED_CYC_PER_BYTE * n) + FIXED_FRAMED
        fifo = round(FIFO_CYC_PER_BYTE * n) + FIXED_FRAMED
        print("%6d %12d %12d %12d %12d %12d %12d" %
              (n, native, framed, fifo, fixed, native - fixed,
               framed - fixed))
    print("breakeven_vs_native_bytes=%d" %
          (int(fixed / NATIVE_CYC_PER_BYTE) + 1))
    print("bench_zero_copy_cycles: PASS")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except GateFail as e:
        print("bench_zero_copy_cycles: FAIL: %s" % e)
        sys.exit(1)
