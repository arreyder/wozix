#!/usr/bin/env python3
"""A2-3586/A2-3593/A2-3689 zero-copy guest-cycle gate (deterministic, HOST).

This is a real gate, not an estimate dressed as one. It derives the
zero-copy fixed cost from the actual sources under test:

  * include/a2fpga_proactive.h -- the multi-reducer register map must
    exist (SUM/XOR/NL/ZERO/HI contiguous after EPOCH),
    A2F_PRO_CAP_MULTIREDUCE must be defined, and the A2-3689 chained
    continuation map (CTRL ARM_CONTINUE=0x04, TOTAL0..3=0x5D..0x60,
    CAPS2=0x61, A2F_PRO_CAP2_CHAIN) must be present. Deleting either
    feature makes the parse fail and this gate fail.
  * src/a2fpga_proactive_sdk.c -- the ARM, ARM_CONTINUE, TOTAL and
    guarded-query routines are parsed for sdk_wreg/sdk_rreg/
    sdk_rreg16/sdk_rreg32 calls.  Access arithmetic follows those
    helpers exactly:
      sdk_wreg   = IDX write + DATA write            = 2 accesses
      sdk_rreg   = IDX write + DATA read             = 2 accesses
      sdk_rreg16 = 2 x sdk_rreg                      = 4 accesses
      sdk_rreg32 = 1 auto-increment IDX write + 4 DATA reads = 5
    The query's CRC burst (1 IDX write + 4 DATA reads) is counted;
    its dirty-bitmap burst is excluded (a reducer client does not
    read the bitmap). The multi-reducer readback itself has no SDK
    routine yet, so its accesses are counted from the header layout
    using the same helpers: 4 x rreg32 + 1 x rreg = 22 accesses.
    ARM_CONTINUE is counted conservatively over its whole body
    (including the failure-path DISARM guard and page selection).  Since
    A2-3771 it stages BASE_LO..IDTAG and reads LATCH/EPOCH through
    auto-increment bursts, so the count includes raw sdk_wr/sdk_rd byte
    accesses as well as helper calls: 3 wreg + 2 rreg + 8 wr + 2 rd +
    1 page select = 21 accesses (down from 26); TOTAL0..3 is one
    sdk_rreg32 burst = 5 accesses.
  * src/a2fpga_proactive.c -- must handle the multi-reducer, TOTAL and
    CAPS2 register ranges and define the continuation path (features
    present in the model, wired into make test).

Cycles per port access (18) cover the 65C02 side-port store/load plus
loop overhead of the SDK helper shape; it is an estimate, labelled
Trusted in the report. Native (52.6 cyc/B) and framed (334-342 cyc/B)
anchors are the a2emu65-measured A2-3558 values, not re-derived here.
Explicit Slot-1 WPU FIFO copy is modelled at the A2-3687 feed+poll
range (11-14 cyc/B, optimistic: no fixed setup added).

Ratchet: the single-window derived fixed cost must stay <=
RATCHET_MAX_CYCLES (A2-3593, 1422).  Chained 4 KiB / 16 KiB streams
(512 B blocks) are additionally gated at CHAIN_RATCHET_CYCLES, derived
from ARM + (blocks-1)*ARM_CONTINUE + final guarded query/multi-reducer/
TOTAL readback. Raising the API access count or stripping a feature
trips the ratchet. `--negative-control` proves the gate can fail on
mutated inputs (both features stripped, single/chain ratchets
exceeded, inflated SDK accesses).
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
CHAIN_BLOCK_BYTES = 512
CHAIN_SIZES = [4096, 16384]
FIFO_COPY_LOW = 11.0
FIFO_COPY_HIGH = 14.0
# A2-3689/A2-3771 chained derivation: ARM 18 + (blocks-1)*continue 21 +
# query 37 + multi-reducer 22 + poll 2 + TOTAL 5 accesses, x 18 cyc.
CHAIN_RATCHET_CYCLES = {4096: 4158, 16384: 13230}
REG_NAMES = ["SUM0", "SUM3", "XOR", "NL0", "NL3", "ZERO0", "ZERO3",
             "HI0", "HI3"]
CHAIN_REG_NAMES = ["TOTAL0", "TOTAL1", "TOTAL2", "TOTAL3", "CAPS2"]


class GateFail(Exception):
    pass


def parse_header(text):
    if "A2F_PRO_CAP_MULTIREDUCE" not in text:
        raise GateFail("header: A2F_PRO_CAP_MULTIREDUCE missing")
    if "A2F_PRO_CAP2_CHAIN" not in text:
        raise GateFail("header: A2F_PRO_CAP2_CHAIN missing")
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
    chain = {}
    for name in CHAIN_REG_NAMES:
        m = re.search(r"A2F_PRO_REG_%s\s*=\s*(0x[0-9A-Fa-f]+)" % name, text)
        if not m:
            raise GateFail("header: A2F_PRO_REG_%s missing" % name)
        chain[name] = int(m.group(1), 16)
    expect_chain = {"TOTAL0": 0x5D, "TOTAL1": 0x5E, "TOTAL2": 0x5F,
                    "TOTAL3": 0x60, "CAPS2": 0x61}
    if chain != expect_chain:
        raise GateFail("header: chain register layout drifted: %r" % chain)
    m = re.search(r"#define\s+A2F_PRO_CTRL_ARM_CONTINUE\s+0x([0-9A-Fa-f]+)u?",
                  text)
    if not m or int(m.group(1), 16) != 0x04:
        raise GateFail("header: A2F_PRO_CTRL_ARM_CONTINUE missing/drifted")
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
    if "A2F_PRO_REG_CAPS2" not in model_text or \
       "A2F_PRO_REG_TOTAL0" not in model_text or \
       "pro_arm_continue" not in model_text:
        raise GateFail("model: chained continuation/TOTAL/CAPS2 not handled")
    arm = function_body(sdk_text, "int a2fpga_proactive_arm(")
    cont = function_body(sdk_text, "int a2fpga_proactive_arm_continue(")
    total_fn = function_body(sdk_text, "int a2f_pro_sdk_total(")
    query = function_body(sdk_text, "int a2fpga_proactive_query(")
    r32 = function_body(sdk_text, "static uint32_t sdk_rreg32(")
    if "0x80u" not in r32:
        raise GateFail("sdk: sdk_rreg32 auto-increment shape changed")

    def acc_of(body, include_raw=False):
        n = (2 * count_calls(body, "sdk_wreg") +
             2 * count_calls(body, "sdk_rreg") +
             4 * count_calls(body, "sdk_rreg16") +
             5 * count_calls(body, "sdk_rreg32"))
        if include_raw:
            n += count_calls(body, "sdk_wr") + \
                 count_calls(body, "sdk_rd")
            if "sdk_page_pro(" in body:
                n += 1
        return n

    arm_acc = acc_of(arm)
    cont_acc = acc_of(cont, include_raw=True)
    total_read_acc = acc_of(total_fn)
    if total_read_acc != 5:
        raise GateFail("sdk: TOTAL readback shape changed (%d accesses)" %
                       total_read_acc)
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
    chain_readback_acc = query_acc + multired_acc + poll_acc + total_read_acc
    chain_cycles = {}
    chain_accesses = {}
    for n in CHAIN_SIZES:
        blocks = n // CHAIN_BLOCK_BYTES
        acc = arm_acc + (blocks - 1) * cont_acc + chain_readback_acc
        chain_accesses[n] = acc
        chain_cycles[n] = acc * CYC_PER_ACCESS
    return {
        "arm_accesses": arm_acc,
        "continue_accesses": cont_acc,
        "query_accesses": query_acc,
        "multired_accesses": multired_acc,
        "poll_accesses": poll_acc,
        "total_read_accesses": total_read_acc,
        "total_accesses": total_acc,
        "fixed_cycles": total_acc * CYC_PER_ACCESS,
        "chain_readback_accesses": chain_readback_acc,
        "chain_accesses": chain_accesses,
        "chain_cycles": chain_cycles,
    }


def check_derived(d):
    if d["fixed_cycles"] > RATCHET_MAX_CYCLES:
        raise GateFail("ratchet: derived fixed cost %d > %d" %
                       (d["fixed_cycles"], RATCHET_MAX_CYCLES))
    if d["total_accesses"] <= 0:
        raise GateFail("ratchet: no accesses derived (parse broken?)")
    if "chain_cycles" in d:
        if d["continue_accesses"] <= 0:
            raise GateFail("ratchet: no ARM_CONTINUE accesses derived")
        for n, limit in CHAIN_RATCHET_CYCLES.items():
            got = d["chain_cycles"].get(n, 1 << 60)
            if got > limit:
                raise GateFail("chain ratchet: %d B derived %d > %d" %
                               (n, got, limit))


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
    must_fail("chain-feature-stripped header",
              lambda: derive(hdr.replace("A2F_PRO_CAP2_CHAIN", "X"),
                             model, sdk))
    must_fail("chain-feature-stripped model",
              lambda: derive(hdr, model.replace("A2F_PRO_REG_CAPS2", "X"),
                             sdk))
    must_fail("ratchet exceeded",
              lambda: check_derived({"fixed_cycles": RATCHET_MAX_CYCLES + 1,
                                     "total_accesses": 9999}))
    must_fail("chain ratchet exceeded",
              lambda: check_derived({
                  "fixed_cycles": RATCHET_MAX_CYCLES,
                  "total_accesses": 79,
                  "continue_accesses": 26,
                  "chain_cycles": {4096: CHAIN_RATCHET_CYCLES[4096] + 18,
                                   16384: CHAIN_RATCHET_CYCLES[16384]}}))
    fat_sdk = sdk.replace("st = sdk_rreg(s, A2F_PRO_REG_STATUS);",
                          "st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);\n"
                          "    st = sdk_rreg(s, A2F_PRO_REG_STATUS);", 1)
    must_fail("inflated SDK accesses trip ratchet",
              lambda: check_derived(derive(hdr, model, fat_sdk)))
    fat_cont = sdk.replace(
        "    sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);",
        "    sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);\n"
        "    sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);", 1)
    must_fail("inflated ARM_CONTINUE accesses trip chain ratchet",
              lambda: check_derived(derive(hdr, model, fat_cont)))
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

    print("chained 512 B block streaming (A2-3689): arm=%d continue=%d/%d "
          "cycles per block, readback=%d (query=%d multired=%d poll=%d "
          "total=%d) accesses" %
          (d["arm_accesses"], d["continue_accesses"],
           d["continue_accesses"] * CYC_PER_ACCESS,
           d["chain_readback_accesses"], d["query_accesses"],
           d["multired_accesses"], d["poll_accesses"],
           d["total_read_accesses"]))
    print("%6s %5s %12s %12s %12s %12s %12s %12s" %
          ("bytes", "blks", "native", "fifo11", "fifo14", "chained",
           "save_native", "save_fifo14"))
    for n in CHAIN_SIZES:
        blocks = n // CHAIN_BLOCK_BYTES
        native = round(NATIVE_CYC_PER_BYTE * n)
        fifo11 = round(FIFO_COPY_LOW * n)
        fifo14 = round(FIFO_COPY_HIGH * n)
        chain = d["chain_cycles"][n]
        print("%6d %5d %12d %12d %12d %12d %12d %12d" %
              (n, blocks, native, fifo11, fifo14, chain,
               native - chain, fifo14 - chain))
        print("chain_blocks_%d: accesses=%d cycles=%d "
              "continue_cycles_per_512B=%d" %
              (n, d["chain_accesses"][n], chain,
               d["continue_accesses"] * CYC_PER_ACCESS))
    print("chain_ratchet_cycles_4k=%d chain_ratchet_cycles_16k=%d" %
          (CHAIN_RATCHET_CYCLES[4096], CHAIN_RATCHET_CYCLES[16384]))
    print("bench_zero_copy_cycles: PASS")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except GateFail as e:
        print("bench_zero_copy_cycles: FAIL: %s" % e)
        sys.exit(1)
