#!/usr/bin/env python3
"""A2-1828 (GitHub #20): masked-feature trace-driven service-chain
predictor and A2-1631 workload replay oracle — HOST / MODEL only.

This is a *model*, not an emulator: it replays the measured A2-1631
workload corpus (``docs/architecture/coproc-offload-plan.md``) as a
deterministic trace of service-chain events and compares three matched
offload strategies on the exact same corpus:

  1. ``reactive``   — on-demand slot offload, no cache, no prediction;
  2. ``memo``       — content/result memoization only (cache-first);
  3. ``predictor``  — explicit observable markers + a bounded-history
                      transition (Markov / bigram) table that speculates
                      service work before the demand arrives.

Everything the predictor may consume is restricted to *physically
observable* events: explicit guest software markers, slot-I/O service
submissions and readbacks, observed address/data bus activity, and the
service-call history.  CPU-only state (``cpu_pc``, ``cpu_regs``,
``cpu_sync``, ...) is refused at construction and by
:func:`ObservableEvent.observe` (fail closed); see ``FORBIDDEN_FEATURES``
and the ``--self-test`` negative vectors.

A2-1864 (GitHub #20 follow-up) extends this with:

  * independent held-out workload trace families (``http-get``,
    ``vfs-walk``, ``svc-mix``) trained only on a disjoint train split, so
    generalization is measured with zero train/test leakage;
  * multi-stage chains with context-sensitive result identity
    (``result_key``) and context-aware memoization;
  * top-K speculative candidate preparation and confidence gating
    (``--topk``, ``--theta``);
  * explicit hints vs transparent bus-only observation (``--mode``);
  * a correctness-independent validation contract (identity, ownership,
    input generation/freshness) that refuses stale/wrong-owner tickets
    under adversarial mispredictions (``--adversary`` test hook).

Costs (all guest 65C02 cycles; model parameters, documented in
``docs/architecture/wpu-predictor-masked-replay.md``):

  * slot submission = 10 fast-MMIO accesses x 5 cycles  (plan section 3);
  * demand readback  = 70 cycles (wpu-e2e section 3: 70-90);
  * speculation      = 10-cycle marker store per speculative job;
  * WPU stream       = 200 setup + 6 cyc/B             (plan section 3.3);
  * CoGS SHA trans.  = 100 setup + 11.5 cyc/B          (plan section 3.4);
  * A2FPGA DMA       = 131 + 2.06 cyc/B                (A2-1652 exact).

Usage::

  python3 scripts/wpu-predictor-masked-replay.py --replay
  python3 scripts/wpu-predictor-masked-replay.py --replay --rounds 2 --json
  python3 scripts/wpu-predictor-masked-replay.py --sensitivity
  python3 scripts/wpu-predictor-masked-replay.py --self-test
"""

import argparse
import json
import math
import os
import subprocess
import sys

VERSION = 2

# --------------------------------------------------------------------------
# 1. Strict feature masking (fail closed on any CPU-only feature)
# --------------------------------------------------------------------------

#: Physically observable at the Apple //e expansion slot (passive observer
#: tap) or explicit guest software markers.  These are the *only* inputs the
#: predictor accepts.
OBSERVABLE_FEATURES = (
    "marker",           # explicit guest software marker (MMIO marker register)
    "slot_submit",      # slot-I/O service submission (WPU fast-MMIO op write)
    "slot_readback",    # slot result readback
    "bus_read",         # observed address/data bus read (watched window)
    "bus_write",        # observed address/data bus write (watched window)
    "service_history",  # history of completed service calls (submit/readback)
)

#: CPU-only / unobservable expansion-slot features.  There is no slot CPU
#: ``SYNC`` opcode-fetch pin and no CPU PC/register snooping in the contract;
#: feeding any of these must fail closed.
FORBIDDEN_FEATURES = (
    "cpu_sync",               # CPU SYNC pin / opcode-fetch marker
    "cpu_pc",                 # program counter snooping
    "cpu_regs",               # register-file snooping
    "cpu_flags",              # P/flag snooping
    "cpu_sp",                 # stack-pointer snooping
    "cpu_instruction_fetch",  # per-opcode fetch stream
    "cpu_interrupt_latency",  # inferred IRQ latency
    "cpu_write_buffer",       # write-buffer contents
)

#: Transparent bus-only observation mode may consume *only* these physically
#: observable events (A2-1827 matrix: slot bus cycles and slot I/O writes).
#: Explicit software hints (the semantic ``marker`` feature) are invisible to
#: it -- that is the point of the hints-vs-observation comparison.
OBSERVATION_FEATURES = ("bus_read", "bus_write", "slot_submit",
                        "slot_readback")

#: Valid predictor input modes: explicit software hints (all observable
#: features) or transparent bus-only observation (no ``marker`` events).
PREDICTOR_MODES = ("hints", "observation")

#: Transition-table eviction policies for the bounded-capacity predictor
#: (A2-1869/A2-1873).  ``none`` drops new contexts once full; ``lru`` evicts
#: the least-recently-touched context; ``decay`` halves every count, drops
#: empty contexts, then evicts the smallest total; ``pinned-lru`` protects
#: primed and high-confidence contexts (best-symbol share >= ``PIN_Q8``/256)
#: and evicts the least-recently-touched unpinned context, falling back to
#: plain LRU only when every context is pinned.  Ties break on the touch
#: tick and then on insertion order, so every policy is deterministic.
EVICTION_POLICIES = ("none", "lru", "decay", "pinned-lru")

#: A context whose best follower holds at least this share (q8) of its
#: observations becomes pinned; contexts created while priming are pinned
#: from birth.  The flag is monotone (never cleared) in both
#: implementations.
PIN_Q8 = 205

#: Queue admission policy when the eight-slot speculation queue is full:
#: ``refuse`` counts the new speculation as refused (A2-1869 behaviour);
#: ``replace`` cancels the oldest pending speculation (charged like a
#: misprediction plus the cancellation cost) and admits the new one.
ADMISSION_POLICIES = ("refuse", "replace")


def fnv1a64(data, h=14695981039346656037):
    """Deterministic 64-bit FNV-1a digest used by the A2-1873 .a2tr decode
    summary (mirrored bit-for-bit by the C99 tool)."""
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


class FeatureMaskError(ValueError):
    """Raised when an unmasked/CPU-only feature reaches the predictor."""


def check_feature(kind):
    """Return *kind* iff it is observable, else raise FeatureMaskError.

    Unknown names are rejected too (fail closed), so a caller cannot smuggle
    an unmasked feature in under a new spelling.
    """
    if kind in OBSERVABLE_FEATURES:
        return kind
    if kind in FORBIDDEN_FEATURES:
        raise FeatureMaskError(
            "feature %r is CPU-only/unobservable and must never reach the "
            "predictor (masked replay rejects it)" % (kind,))
    raise FeatureMaskError(
        "unknown feature %r: not in the observable set, rejecting (fail "
        "closed)" % (kind,))


class ObservableEvent(object):
    """A single masked predictor input.

    Construction validates ``kind``; the predictor observes events only
    through :meth:`observe`, which re-checks the mask so a hostile caller
    cannot mutate the event list behind the predictor's back.
    """

    __slots__ = ("kind", "symbol", "t", "service", "content", "size",
                 "context", "stage", "role", "proto")

    def __init__(self, kind, symbol, t=0, service=None, content=None, size=0,
                 context=None, stage=None, role=None, proto=False):
        self.kind = check_feature(kind)
        self.symbol = symbol
        self.t = t
        self.service = service
        self.content = content
        self.size = size
        self.context = context
        self.stage = stage
        self.role = role
        self.proto = proto

    @property
    def is_demand(self):
        return self.service is not None

    def observe(self, predictor):
        """Feed this event to *predictor* under a fresh mask check."""
        check_feature(self.kind)
        return predictor.observe(self)

    def to_json(self):
        return {"kind": self.kind, "symbol": self.symbol, "t": self.t,
                "service": self.service, "content": self.content,
                "size": self.size, "context": self.context,
                "stage": self.stage, "role": self.role}


# --------------------------------------------------------------------------
# 2. Service / slot cost model
# --------------------------------------------------------------------------

MODEL = {
    # provenance: coproc-offload-plan.md section 3 (WPU fast MMIO 4-6 cyc per
    # access, ~10 accesses per 32-bit op) and wpu-e2e-predictive-offload.md
    # section 3 (guest-visible demand = 4 register stores + poll + 4 loads
    # = 70-90 cycles).
    "submit_cycles": 50,
    "readback_cycles": 70,
    # a speculative job is triggered by an already-observed marker, so the
    # guest pays only the marker store (~10 cycles), not a full op submit
    "spec_submit_cycles": 10,
    "queue_depth": 8,
    "services": {
        # crc32: WPU streaming at 200 setup + 6 cyc/B (plan 3.3); worker
        # execution modelled at 2 guest-cycle-equivalents per byte.
        "crc32": {"blob": False, "serve_setup": 200, "serve_per_b": 6.0,
                  "exec_per_b": 2.0, "sw_per_b": 20.0, "sw_fixed": 0.0},
        # sha256: CoGS HASH transport 11.5 cyc/B (plan 3.4) + 100 setup;
        # software core modelled at 64 cyc/B (model parameter, bounded below
        # by the plan's >15 cyc/B break-even statement).
        "sha256": {"blob": False, "serve_setup": 100, "serve_per_b": 11.5,
                   "exec_per_b": 4.0, "sw_per_b": 64.0, "sw_fixed": 0.0},
        # copy: A2FPGA DMA exact engine 2.06 cyc/B + 131 wall (A2-1652).
        "copy": {"blob": True, "serve_setup": 131, "serve_per_b": 2.06,
                 "exec_per_b": 0.0, "sw_per_b": 15.0, "sw_fixed": 177.0},
        # read: VFS/SmartPort read served from the worker shadow over the
        # WPU stream model (conservative vs DMA); the *un*cached cost is
        # calibrated per workload from the A2-1631 window totals.
        "read": {"blob": True, "serve_setup": 200, "serve_per_b": 6.0,
                 "exec_per_b": 2.06, "sw_per_b": 0.0, "sw_fixed": 0.0},
    },
}

SERVICES = MODEL["services"]


def serve_cycles(service, size, overhead_mult=1.0):
    s = SERVICES[service]
    return overhead_mult * (s["serve_setup"] + s["serve_per_b"] * size)


def exec_cycles(service, size):
    return SERVICES[service]["exec_per_b"] * size


def sw_cycles(service, size):
    s = SERVICES[service]
    return s["sw_fixed"] + s["sw_per_b"] * size


#: Expected producer (worker/core) for each service class.  A completed result
#: whose owner differs from the demand's expected owner is *never* accepted,
#: no matter how confident the predictor was.
OWNER_BY_SERVICE = {
    "crc32": "wpu0",
    "sha256": "cogs0",
    "copy": "dma0",
    "read": "wpu0",
}

#: Validation refusal classes.  Acceptance requires identity (which result,
#: including stage context), ownership (which producer) and input generation
#: (freshness: the input was not superseded after the result was computed) to
#: all match, independent of predictor confidence.
VALIDATION_REASONS = ("identity", "owner", "generation")


def result_key(service, content, size, context=None):
    """Result identity.  Context-sensitive memoization: the same
    ``(service, content, size)`` computed for two different upstream stages
    is *not* the same result.  The measured A2-1631 corpus carries no context
    (``None``), so its keys keep the historical 3-tuple shape."""
    if context is None:
        return (service, content, size)
    return (service, content, size, context)


def validate_ticket(ticket, service, content, size, context, generation,
                    owner):
    """Correctness-independent acceptance check.

    Returns ``(True, None)`` or ``(False, reason)``.  This runs at demand
    time for every pending ticket and never consults predictor confidence or
    the transition-table probability that created it.
    """
    if ticket.key != result_key(service, content, size, context):
        return False, "identity"
    if ticket.owner != owner:
        return False, "owner"
    if ticket.generation != generation:
        return False, "generation"
    return True, None


# --------------------------------------------------------------------------
# 3. A2-1631 workload corpus (measured; see coproc-offload-plan.md section 1)
# --------------------------------------------------------------------------

#: (tool, command, measured window cycles, provenance).  Windows 0-6 are the
#: A2-1631 closed windows (98,884,811 cycles total, every rc=0 and verified
#: against a host oracle); windows 7-9 carry the A2-1618 totals cited by the
#: plan because that boot's wall cap stopped after `cksum`.
WINDOWS = (
    ("rgrep", "rgrep -c e /root/a1618-data/w64.txt", 14532551, "A2-1631 w0"),
    ("bsort", "bsort w64.txt", 11188553, "A2-1631 w1"),
    ("awk", "awk '/e/{n++} END{print n}' w64.txt", 14473542, "A2-1631 w2"),
    ("tar-cf", "tar -cf w3.tar w64.txt", 11515767, "A2-1631 w3"),
    ("tar-tf", "tar -tf w3.tar", 10310340, "A2-1631 w4"),
    ("sha256sum", "sha256sum r512.bin r4k.bin", 24542542, "A2-1631 w5"),
    ("cksum", "cksum r512.bin r4k.bin w64.txt", 12321516, "A2-1631 w6"),
    ("lsx", "lsx -l /root/a1618-data", 10078675,
     "A2-1618 w7 (A2-1631 opening mark only)"),
    ("df", "df", 5134145, "A2-1618 w8"),
    ("diff", "diff w64.txt w64b.txt", 3489164, "A2-1618 w9"),
)

A2_1631_SEVEN_WINDOW_TOTAL = 98884811          # measured (windows 0-6)
CORPUS_TOTAL = sum(w[2] for w in WINDOWS)      # 117,586,795

#: Fixture content ids and sizes (bytes) from the A2-1631 capture:
#: w64.txt = 64 lines / 1,528 B text; r512.bin = 512 B; r4k.bin = 4,096 B;
#: w64b.txt a modified copy; w3.tar the tar archive built in window 3.
W64 = "w64.txt"
W64B = "w64b.txt"
R512 = "r512.bin"
R4K = "r4k.bin"
W3TAR = "w3.tar"
DIR = "/root/a1618-data"
W3TAR_BYTES = 512 + 512 + 1528          # header + block padding + payload

CONTENT_SIZES = {
    W64: 1528, W64B: 1528, R512: 512, R4K: 4096, W3TAR: W3TAR_BYTES,
    DIR: 512,
}

#: Offloadable-work allocation per workload, as a share of the measured
#: window: ``read`` is the VFS/SmartPort read path (anchor: sha256sum's
#: measured processblock 10,089,431 = 41.1% of its window) and ``copy`` is
#: the lc.main bulkio copy wallet (plan section 2: 18.50% across A2-1631).
#: ``compute`` bytes/rates are the documented software cost of the tool's
#: hash/CRC demands, not a share.  The remainder is guest-only work
#: (startup, stdio, regex/qsort/formatting) and is never offloadable.
BUDGET_SHARES = {
    # tool:       read   copy
    "rgrep": (0.280, 0.150),
    "bsort": (0.280, 0.150),
    "awk": (0.250, 0.150),
    "tar-cf": (0.300, 0.200),
    "tar-tf": (0.350, 0.200),
    "sha256sum": (0.411, 0.150),   # 0.411 = measured 10.09M/24.54M (reads)
    "cksum": (0.450, 0.150),
    "lsx": (0.100, 0.050),
    "df": (0.020, 0.010),
    "diff": (0.350, 0.100),
}


class Workload(object):
    """One measured window replayed as a deterministic service-chain trace."""

    __slots__ = ("tool", "cmd", "measured", "provenance", "steps",
                 "read_cpu", "copy_cpu", "compute_cpu", "guest_only",
                 "family", "stage_count")

    def __init__(self, tool, cmd, measured, provenance):
        self.tool = tool
        self.cmd = cmd
        self.measured = measured
        self.provenance = provenance
        self.family = "training"
        self.stage_count = 0
        self.steps = []
        self.read_cpu = 0.0
        self.copy_cpu = 0.0
        self.compute_cpu = 0.0
        self.guest_only = 0.0


class Step(object):
    __slots__ = ("kind", "symbol", "content", "service", "size", "cycles",
                 "note", "context", "stage", "role", "proto")

    def __init__(self, kind, symbol, content=None, service=None, size=0,
                 cycles=0.0, note="", context=None, stage=None, role=None,
                 proto=False):
        self.kind = check_feature(kind)   # observable event kind (masked)
        self.symbol = symbol        # ("RUN", tool) / ("OPEN", c) / ...
        self.content = content
        self.service = service      # only for demand steps
        self.size = size
        self.cycles = cycles        # baseline (software) cost
        self.note = note
        self.context = context      # stage identity (context-sensitive key)
        self.stage = stage          # stage index within a multi-stage chain
        self.role = role            # abstract type for held-out generalization
        self.proto = proto          # .a2tr protocol step (submit/readback)

    @property
    def is_demand(self):
        return self.service is not None

    def to_json(self):
        return {"kind": self.kind, "symbol": list(self.symbol),
                "service": self.service, "content": self.content,
                "size": self.size, "cycles": self.cycles,
                "context": self.context, "stage": self.stage,
                "role": self.role, "proto": self.proto}


def _guest_step(cycles, note):
    return Step("marker", ("GUEST", note), cycles=cycles, note=note)


def _mk_step(symbol, note, content=None):
    return Step("marker", symbol, content=content, note=note)


def build_workload(tool, cmd, measured, provenance):
    """Expand one measured window into observable steps.

    The demand byte counts are the real fixture sizes; the read/copy CPU
    budget is calibrated so ``read + copy + compute + guest_only == measured``
    exactly (asserted by the unit suite).  Guest-only work is placed after the
    service chain: its position does not affect readiness except through the
    read durations the replay models.
    """
    read_share, copy_share = BUDGET_SHARES[tool]
    w = Workload(tool, cmd, measured, provenance)

    def read(content, size):
        w.steps.append(Step("bus_read", ("READ", content), content=content,
                            service="read", size=size,
                            note="VFS/SmartPort block read"))

    def copy(content, size):
        w.steps.append(Step("bus_read", ("COPY", content), content=content,
                            service="copy", size=size,
                            note="lc.main bulkio copy"))

    def compute(service, content, size):
        w.steps.append(Step("marker", ("DEMAND", service, content),
                            content=content, service=service, size=size,
                            note="%s demand" % service))

    def run():
        w.steps.append(_mk_step(("RUN", tool), "tool start marker"))

    def open_(content):
        w.steps.append(_mk_step(("OPEN", content), "file open marker",
                                content=content))

    def write(content, size):
        w.steps.append(Step("bus_write", ("WRITE", content), content=content,
                            size=size, note="content becoming visible"))

    def close(content):
        w.steps.append(_mk_step(("CLOSE", content), "file close marker",
                                content=content))

    if tool == "rgrep":
        run(); open_(W64); read(W64, 1528); close(W64)
    elif tool == "bsort":
        run(); open_(W64); read(W64, 1528); close(W64)
    elif tool == "awk":
        run(); open_(W64); read(W64, 1528); close(W64)
    elif tool == "tar-cf":
        run(); open_(W64); read(W64, 1528)
        copy(W64, 1528)
        write(W3TAR, W3TAR_BYTES)
        compute("crc32", W64, 512)          # tar header checksum (12 cyc/B)
        close(W64)
    elif tool == "tar-tf":
        run(); open_(W3TAR); read(W3TAR, W3TAR_BYTES)
        copy(W3TAR, W3TAR_BYTES); close(W3TAR)
    elif tool == "sha256sum":
        run()
        for c, n in ((R512, 512), (R4K, 4096)):
            open_(c); read(c, n); compute("sha256", c, n); close(c)
    elif tool == "cksum":
        run()
        for c, n in ((R512, 512), (R4K, 4096), (W64, 1528)):
            open_(c); read(c, n); compute("crc32", c, n); close(c)
    elif tool == "lsx":
        run(); open_(DIR); read(DIR, 512); close(DIR)
    elif tool == "df":
        run()
    elif tool == "diff":
        run(); open_(W64); read(W64, 1528); close(W64)
        open_(W64B); read(W64B, 1528); close(W64B)
    else:                                    # pragma: no cover - registry gate
        raise ValueError("unknown workload %r" % (tool,))

    # Compute demand CPU cost from the documented software rates.
    for st in w.steps:
        if st.service in ("crc32", "sha256"):
            st.cycles = sw_cycles(st.service, st.size)
            w.compute_cpu += st.cycles
    # Calibrate read/copy CPU budgets against the measured window.
    read_bytes = sum(s.size for s in w.steps if s.service == "read")
    copy_bytes = sum(s.size for s in w.steps if s.service == "copy")
    w.read_cpu = read_share * measured if read_bytes else 0.0
    w.copy_cpu = copy_share * measured if copy_bytes else 0.0
    for st in w.steps:
        if st.service == "read":
            st.cycles = w.read_cpu * st.size / read_bytes
        elif st.service == "copy":
            st.cycles = w.copy_cpu * st.size / copy_bytes
    w.guest_only = measured - w.read_cpu - w.copy_cpu - w.compute_cpu
    if w.guest_only < 0:                     # pragma: no cover - suite gates
        raise ValueError("%s: budget shares exceed the measured window" % tool)
    w.steps.append(_guest_step(w.guest_only, "guest-only work"))
    return w


def build_corpus():
    return [build_workload(*spec) for spec in WINDOWS]


def baseline_cycles(workload):
    """Software-path reconstruction: must equal the measured window."""
    return sum(s.cycles for s in workload.steps)


def project_slot_submits(workloads):
    """A2-1869: deterministic, strictly masked *slot_submit projection* of a
    trace whose service demands were only recorded as explicit software
    markers (the measured A2-1631 corpus).

    Immediately before every non-read demand the projection inserts the
    observable fast-MMIO submission traffic for that service (a slot I/O op
    write carrying the service, content id and size in its register
    writes).  The semantic demand/dispatch markers themselves stay
    marker-only: in ``hints`` mode the predictor sees both, in
    ``observation`` mode only the submit is visible -- which is exactly what
    makes the two modes comparable on the measured corpus.  The projection
    adds no cycles (the service cost stays on the demand step), consumes no
    CPU-only feature, and is a pure function of the input (deterministic).
    """
    out = []
    for wl in workloads:
        nw = Workload(wl.tool, wl.cmd, wl.measured, wl.provenance)
        nw.family = wl.family
        nw.stage_count = wl.stage_count
        nw.read_cpu = wl.read_cpu
        nw.copy_cpu = wl.copy_cpu
        nw.compute_cpu = wl.compute_cpu
        nw.guest_only = wl.guest_only
        for st in wl.steps:
            if st.is_demand and st.service != "read":
                nw.steps.append(Step("slot_submit",
                                     ("SUBMIT", st.service, st.content),
                                     content=st.content, size=st.size,
                                     cycles=0.0, context=st.context,
                                     stage=st.stage, role=st.role,
                                     note="projected observable submit"))
            nw.steps.append(st)
        out.append(nw)
    return out


# --------------------------------------------------------------------------
# 3c. Masked .a2tr passive-bus ingestion (A2-1873)
# --------------------------------------------------------------------------

A2TR_MAGIC = 0x32525441
A2TR_HEADER_SIZE = 48
A2TR_RECORD_SIZE = 8
#: Watched window for the passive bus bridge (default: the $C0xx slot I/O
#: page).  Records outside it are counted, never fed to the predictor.
A2TR_WINDOW_BASE = 0xC000
A2TR_WINDOW_LEN = 0x100

#: Raw slot R/W pin level per A2-1827: HIGH = READ, LOW = WRITE.  The
#: .a2tr dialect read here stores the *raw pin* in bit 0 (1 = READ).
A2TR_PIN_READ = 0x01
A2TR_FLAG_SYNC = 0x02      # opcode fetch: emu-oracle-only -> MASKED
A2TR_FLAG_IRQ = 0x04       # observable
A2TR_FLAG_RESET = 0x08     # observable
A2TR_FLAG_IOSEL = 0x10     # observable
A2TR_FLAG_DEVSEL = 0x20    # observable
A2TR_FLAG_MARKER = 0x40    # host-synthesized marker -> MASKED
A2TR_FLAG_RESERVED = 0x80  # malformed: fail closed
A2TR_MASKED = A2TR_FLAG_SYNC | A2TR_FLAG_MARKER
A2TR_KNOWN = (A2TR_PIN_READ | A2TR_FLAG_SYNC | A2TR_FLAG_IRQ |
              A2TR_FLAG_RESET | A2TR_FLAG_IOSEL | A2TR_FLAG_DEVSEL |
              A2TR_FLAG_MARKER)

# A2-1876 capture protocol (all records are passive bus cycles; no
# hand-edited files).  A service submission is a 7-byte descriptor write
# burst and the result demand is the matching 7-byte readback burst:
#   descriptor (writes $C0C0..$C0C6):
#     [op][addr_lo][addr_hi][hash_lo][hash_hi][size_lo][size_hi]
#   readback  (reads  $C0C8..$C0CE): same seven fields.
# op: 1 = crc32, 2 = sha256, 3 = copy.  The addr field is the role-stable
# content address (learning) and the hash field is the concrete content
# identity (validation); the reader emits role-abstracted steps so the
# predictor learns the chain on roles and validates on the hash.
A2TR_DESC_LO = 0xC0C0
A2TR_DESC_HI = 0xC0C6
A2TR_RB_LO = 0xC0C8
A2TR_RB_HI = 0xC0CE
A2TR_OP_CRC32 = 1
A2TR_OP_SHA256 = 2
A2TR_OP_COPY = 3
A2TR_OP_BY_SERVICE = {"crc32": A2TR_OP_CRC32, "sha256": A2TR_OP_SHA256,
                      "copy": A2TR_OP_COPY}
A2TR_SERVICE_BY_OP = {v: k for k, v in A2TR_OP_BY_SERVICE.items()}


def _a2tr_proto_step(kind, addr, content, svc, size, cycles, demand):
    """Build one decoded protocol step (role = role-stable address)."""
    role = "a2tr-addr:%04X" % addr
    return Step(kind, ("SUBMIT" if not demand else "DEMAND", svc, content),
                content=content, service=(svc if demand else None),
                size=size, cycles=cycles, role=role, proto=True,
                note=("a2tr readback demand" if demand
                      else "a2tr descriptor submit"))


def write_a2tr(path, events):
    """Write a v0.1 .a2tr file (48-byte header + 8-byte records):
    [delta u32][address u16][data u8][flags u8], little-endian."""
    import struct
    total = sum(e[0] for e in events)
    out = bytearray()
    out += struct.pack("<IHHHHIQQQQ", A2TR_MAGIC, 1, A2TR_HEADER_SIZE,
                       A2TR_RECORD_SIZE, 0, len(events), total, len(events),
                       0, 0)
    for delta, addr, data, flags in events:
        out += struct.pack("<IHBB", delta, addr, data, flags)
    with open(path, "wb") as f:
        f.write(out)


def _a2tr_digest_feed(h, *vals):
    for v in vals:
        h ^= v & 0xFF
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def read_a2tr(path, base=A2TR_WINDOW_BASE, length=A2TR_WINDOW_LEN):
    """Decode a raw-pin .a2tr file into observation-mode steps.

    Returns ``(steps, masked, dropped, digest)`` or raises ``ValueError`` for
    a malformed container/record.  Masking is strict: SYNC (opcode fetch) and
    MARKER (host-synthesized) records are counted and never reach the
    predictor; records outside the watched window are dropped; a reserved or
    unknown flag bit, a bad magic/version/geometry or a truncated payload
    fails closed.  The digest is FNV-1a 64 over ``kind,address,data`` per
    emitted step (mirrored by the C99 tool).
    """
    import struct
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < A2TR_HEADER_SIZE:
        raise ValueError("a2tr: short header")
    magic, version, hlen, rsize, resv = struct.unpack_from("<IHHHH", data, 0)
    if magic != A2TR_MAGIC:
        raise ValueError("a2tr: bad magic")
    if version != 1 or hlen != A2TR_HEADER_SIZE or rsize != A2TR_RECORD_SIZE:
        raise ValueError("a2tr: bad version/geometry")
    recorded = struct.unpack_from("<Q", data, 24)[0]
    if len(data) != A2TR_HEADER_SIZE + recorded * A2TR_RECORD_SIZE:
        raise ValueError("a2tr: truncated payload")
    steps = []
    masked = dropped = 0
    digest = 14695981039346656037
    desc = []          # descriptor accumulator (bus writes)
    desc_cycles = 0.0
    rb = []            # readback accumulator (bus reads)
    rb_cycles = 0.0
    for i in range(recorded):
        delta, addr, dat, flags = struct.unpack_from(
            "<IHBB", data, A2TR_HEADER_SIZE + i * A2TR_RECORD_SIZE)
        if flags & A2TR_FLAG_RESERVED or (flags & ~A2TR_KNOWN):
            raise ValueError("a2tr: bad flags 0x%02x" % flags)
        if flags & A2TR_MASKED:
            masked += 1
            continue
        if not (base <= addr < base + length):
            dropped += 1
            continue
        is_read = bool(flags & A2TR_PIN_READ)
        if (not is_read) and A2TR_DESC_LO <= addr <= A2TR_DESC_HI:
            desc.append(dat)
            desc_cycles += delta
            if len(desc) == 7:
                op, a = desc[0], desc[1] | (desc[2] << 8)
                h = desc[3] | (desc[4] << 8)
                n = desc[5] | (desc[6] << 8)
                svc = A2TR_SERVICE_BY_OP.get(op)
                if svc is not None and a:
                    steps.append(_a2tr_proto_step(
                        "slot_submit", a, "a2tr-op:%04X" % h, svc, n,
                        desc_cycles, False))
                    digest = _a2tr_digest_feed(
                        digest, 2, a & 0xFF, a >> 8, h & 0xFF, h >> 8)
                desc = []
                desc_cycles = 0.0
            continue
        if is_read and A2TR_RB_LO <= addr <= A2TR_RB_HI:
            rb.append(dat)
            rb_cycles += delta
            if len(rb) == 7:
                op, a = rb[0], rb[1] | (rb[2] << 8)
                h = rb[3] | (rb[4] << 8)
                n = rb[5] | (rb[6] << 8)
                svc = A2TR_SERVICE_BY_OP.get(op)
                if svc is not None and a:
                    steps.append(_a2tr_proto_step(
                        "marker", a, "a2tr-op:%04X" % h, svc, n,
                        rb_cycles, True))
                    digest = _a2tr_digest_feed(
                        digest, 3, a & 0xFF, a >> 8, h & 0xFF, h >> 8)
                rb = []
                rb_cycles = 0.0
            continue
        content = "a2tr:%04X" % addr
        if is_read:
            steps.append(Step("bus_read", ("READ", content),
                              content=content, size=dat,
                              cycles=float(delta),
                              role="a2tr-addr:%04X" % addr,
                              note=".a2tr passive bus read"))
        else:
            steps.append(Step("bus_write", ("WRITE", content),
                              content=content, size=dat,
                              cycles=float(delta),
                              role="a2tr-addr:%04X" % addr,
                              note=".a2tr passive bus write"))
        digest = _a2tr_digest_feed(
            digest, 1 if is_read else 0, addr & 0xFF, addr >> 8, dat)
    return steps, masked, dropped, digest


PHASE4_FAMILIES = ("vfs-walk", "http-get", "burst-mix")


def phase4_role_addrs(workloads):
    """Deterministic role -> watched-window address allocator (linear
    probing over $C020-$C0FF so distinct roles never collide)."""
    table = {}
    used = set()
    for wl in workloads:
        for step in wl.steps:
            role = step.role
            if role is None or role in table:
                continue
            addr = 0xC020 + (fnv1a64(role.encode("ascii")) % 0xE0)
            while addr in used:
                addr += 1
                if addr > 0xC0FF:
                    addr = 0xC020
            used.add(addr)
            table[role] = addr
    return table


def _phase4_hash16(text):
    return fnv1a64(text.encode("ascii")) & 0xFFFF


def phase4_gen_capture(wl, addrs, path):
    """Emit the passive-bus record stream for one held-out workload
    (A2-1876 capture protocol; no hand-edited records)."""
    recs = []
    idx = 0
    for step in wl.steps:
        idx += 1
        cyc = int(step.cycles)
        if step.is_demand and step.service == "read":
            recs.append((cyc, addrs[step.role],
                         _phase4_hash16(step.content) & 0xFF,
                         A2TR_PIN_READ | A2TR_FLAG_IOSEL))
        elif step.kind == "slot_submit":
            op = A2TR_OP_BY_SERVICE[step.symbol[1]]
            a = addrs[step.role]
            h = _phase4_hash16(step.content)
            fields = (op, a & 0xFF, a >> 8, h & 0xFF, h >> 8,
                      step.size & 0xFF, step.size >> 8)
            for k, val in enumerate(fields):
                recs.append((cyc if k == 0 else 0, A2TR_DESC_LO + k, val,
                             A2TR_FLAG_DEVSEL))
        elif step.is_demand and step.service != "read":
            op = A2TR_OP_BY_SERVICE[step.service]
            a = addrs[step.role]
            h = _phase4_hash16(step.content)
            fields = (op, a & 0xFF, a >> 8, h & 0xFF, h >> 8,
                      step.size & 0xFF, step.size >> 8)
            for k, val in enumerate(fields):
                recs.append((cyc if k == 0 else 0, A2TR_RB_LO + k, val,
                             A2TR_PIN_READ | A2TR_FLAG_IOSEL))
        elif step.kind == "bus_write":
            recs.append((cyc, addrs[step.role],
                         _phase4_hash16(step.content) & 0xFF,
                         A2TR_FLAG_DEVSEL))
        elif step.kind == "marker" and step.symbol[0] == "RUN":
            recs.append((0, 0xC000, 0x00,
                         A2TR_PIN_READ | A2TR_FLAG_SYNC))
        elif step.kind == "marker" and step.symbol[0] == "GUEST":
            recs.append((0, 0x0000, 0x01, A2TR_FLAG_MARKER))
        if idx % 17 == 0:
            recs.append((0, 0x0200 + (idx % 0x40), idx & 0xFF,
                         A2TR_PIN_READ))
    write_a2tr(path, recs)
    return len(recs)


def phase4_captures(outdir):
    """Write the deterministic train/eval captures for the three held-out
    families; returns the manifest records (also written as JSON)."""
    os.makedirs(outdir, exist_ok=True)
    manifest = []
    for fam in PHASE4_FAMILIES:
        train = build_heldout(fam, "train")
        ev = build_heldout(fam, "eval")
        addrs = phase4_role_addrs([train, ev])
        for split, wl in (("train", train), ("eval", ev)):
            name = "%s-%s.a2tr" % (split, fam)
            path = os.path.join(outdir, name)
            n = phase4_gen_capture(wl, addrs, path)
            steps, masked, dropped, digest = read_a2tr(path)
            manifest.append({"file": name, "family": fam, "split": split,
                             "records": n, "steps": len(steps),
                             "masked": masked, "dropped": dropped,
                             "digest": "%016x" % digest,
                             "measured": round(sum(x.cycles
                                                   for x in steps), 3)})
    with open(os.path.join(outdir, "manifest.json"), "w") as f:
        json.dump({"captures": manifest}, f, indent=2, sort_keys=True)
    return manifest


def a2tr_fixtures():
    """Deterministic Phase-3 fixtures (raw-pin dialect).

    ``a2tr-basic`` exercises both polarities, in-window and out-of-window
    records and both masked classes; ``a2tr-window`` repeats a short pattern
    at the window edges so the predictor has observable structure to learn.
    """
    pin, irq, res, io, dev = (A2TR_PIN_READ, A2TR_FLAG_IRQ,
                              A2TR_FLAG_RESET, A2TR_FLAG_IOSEL,
                              A2TR_FLAG_DEVSEL)
    basic = [
        (10, 0xC000, 0x01, pin | io),
        (5, 0xC001, 0x02, dev),
        (7, 0xC002, 0x03, pin),
        (3, 0xC003, 0x04, pin | A2TR_FLAG_SYNC),      # masked
        (4, 0xC004, 0x02, A2TR_FLAG_MARKER),          # masked
        (6, 0x0300, 0x05, pin),                       # outside window
        (8, 0xC080, 0x06, pin | io | irq),
        (9, 0xC081, 0x07, dev | io),
        (2, 0xC082, 0x08, pin | res),
    ]
    window = []
    for r in range(4):
        window.append((3 + r, 0xC0F0, 0x10 + r, pin | io))
        window.append((5 + r, 0xC0F1, 0x20 + r, dev))
        window.append((7 + r, 0xC0F2, 0x30 + r, pin | io | dev))
        window.append((2 + r, 0xBF00, 0x40 + r, pin))   # outside window
    window.append((9, 0xC0F0, 0x50, A2TR_FLAG_MARKER))  # masked
    return {"a2tr-basic": basic, "a2tr-window": window}


def build_a2tr_workload(path):
    """Decode a fixture into a Workload (steps + measured cycle sum)."""
    steps, masked, dropped, digest = read_a2tr(path)
    w = Workload("a2tr", path, 0.0, "A2-1873 .a2tr fixture")
    w.steps = steps
    w.measured = sum(s.cycles for s in steps)
    return w, masked, dropped, digest


#: A2-1869 parity matrix: the exact runs the C99 tool and the reference must
#: agree on, bit for bit.  Every held-out combination, the capacity/eviction
#: sweep, top-K x fixed-point theta, the adversarial validation classes, the
#: cancellation-cost model and the projected measured corpus (both input
#: modes, rounds 1 and 2).  The list is written to ``runs.txt`` and read by
#: the C driver, so both sides execute the identical matrix.
def parity_specs():
    specs = []

    def add(**kw):
        kw.setdefault("kind", "heldout")
        kw.setdefault("mode", "hints")
        kw.setdefault("abstraction", "role")
        kw.setdefault("capacity", 64)
        kw.setdefault("eviction", "none")
        kw.setdefault("topk", 1)
        kw.setdefault("theta_q8", 153)
        kw.setdefault("prime", 1)
        kw.setdefault("adversary", None)
        kw.setdefault("cancel_cycles", 0)
        kw.setdefault("admission", "refuse")
        kw.setdefault("file", None)
        kw.setdefault("primefile", None)
        kw.setdefault("rounds", 1)
        kw["label"] = "r%02d-%s%s%s%s%s-k%d-tq%d-pr%d-%s-c%d-%s-r%d" % (
            len(specs), (kw.get("file") or kw.get("family", "measured"))[:9],
            kw["mode"][:5], kw["abstraction"][:4], "c%s" % kw["capacity"],
            kw["eviction"][:3], kw["topk"], kw["theta_q8"], kw["prime"],
            (kw["adversary"] or "none")[:8], kw["cancel_cycles"],
            kw["admission"][:3], kw["rounds"])
        specs.append(kw)

    for fam in HELDOUT_FAMILIES:
        for mode in PREDICTOR_MODES:
            for abst in ("concrete", "role"):
                add(family=fam, mode=mode, abstraction=abst)
    for cap in (16, 32, 64):
        for ev in EVICTION_POLICIES:
            add(family="http-get", capacity=cap, eviction=ev)
    for k in (1, 2, 3, 4):
        for tq in (77, 153, 230):
            add(family="svc-mix", topk=k, theta_q8=tq)
    for adv in (None, "wrong_owner", "wrong_identity", "stale", "all"):
        add(family="http-get", topk=4, theta_q8=0, adversary=adv)
    add(family="http-get", topk=2, cancel_cycles=6)
    for mode in PREDICTOR_MODES:
        add(kind="measured", mode=mode, abstraction="concrete")
        add(kind="measured", mode=mode, abstraction="concrete", capacity=64,
            eviction="lru", topk=2, theta_q8=77, rounds=2)
    # A2-1873: bursty queue contention and admission control.
    for mode in PREDICTOR_MODES:
        for adm in ADMISSION_POLICIES:
            add(family="burst-mix", mode=mode, admission=adm)
    for mode in PREDICTOR_MODES:
        add(family="burst-mix", mode=mode, topk=4, theta_q8=77)
    # A2-1873: masked .a2tr passive-bus ingestion (observation mode).
    for name in a2tr_fixtures():
        add(kind="a2tr", file=name, mode="observation",
            abstraction="concrete")
    # A2-1876: held-out captures with a strict prime/eval split -- the eval
    # capture is primed on the train capture only (never on itself).
    for fam in PHASE4_FAMILIES:
        for ev in EVICTION_POLICIES:
            add(kind="a2tr", file="eval-%s" % fam,
                primefile="train-%s" % fam, mode="observation",
                abstraction="role", capacity=64, eviction=ev)
        for adm in ("refuse", "replace"):
            add(kind="a2tr", file="eval-%s" % fam,
                primefile="train-%s" % fam, mode="observation",
                abstraction="role", capacity=64, eviction="pinned-lru",
                admission=adm)
    return specs


def _parity_milli(x):
    return int(math.floor(x * 1000.0 + 0.5))


def parity_line(label, r):
    rv = r["refused_validation"]
    return ("%s specs=%d ready=%d accepted=%d misp=%d late=%d hits=%d "
            "ref_identity=%d ref_owner=%d ref_generation=%d refused_queue=%d "
            "replaced=%d table=%d guest_milli=%d net_milli=%d "
            "wasted_milli=%d" %
            (label, r["speculations"], r["ready"], r["accepted"],
             r["mispredicts"], r["late"], r["hits"], rv["identity"],
             rv["owner"], rv["generation"], r["refused"], r["replaced"],
             r["table_entries"], _parity_milli(r["guest"]),
             _parity_milli(r["net_saved"]), _parity_milli(r["wasted"])))


def _trace_token(value):
    return "_" if value is None else str(value).replace(" ", "_")


def write_trace(path, wl):
    with open(path, "w") as f:
        f.write("# A2-1869 projected trace v1 (%s)\n" % wl.tool)
        f.write("WORKLOAD %s %d\n" % (wl.tool, len(wl.steps)))
        for st in wl.steps:
            head = st.symbol[0] if st.symbol else "-"
            svc = st.service
            if svc is None and st.symbol and st.symbol[0] == "SUBMIT":
                svc = st.symbol[1]   # the observable op's service
            content = st.content
            if st.symbol and len(st.symbol) > 1 and \
                    st.symbol[0] in ("RUN", "OPEN", "CLOSE", "GUEST"):
                content = st.symbol[1]
            f.write("%s %s %s %s %d %s %s %s %s\n" % (
                st.kind, _trace_token(head), _trace_token(svc),
                _trace_token(content), st.size, float.hex(st.cycles),
                _trace_token(st.context), _trace_token(st.stage),
                _trace_token(st.role)))


def run_parity(outdir):
    """Run the A2-1873 parity matrix and write runs.txt, the projected
    measured traces, the .a2tr fixtures and parity-py.txt into *outdir*.
    Returns the lines."""
    specs = parity_specs()
    traces = os.path.join(outdir, "traces")
    os.makedirs(traces, exist_ok=True)
    measured = project_slot_submits(build_corpus())
    for i, wl in enumerate(measured):
        write_trace(os.path.join(traces,
                                 "measured-%02d-%s.trace" % (i, wl.tool)),
                    wl)
    a2tr_dir = os.path.join(outdir, "a2tr")
    os.makedirs(a2tr_dir, exist_ok=True)
    fixtures = a2tr_fixtures()
    for name, events in sorted(fixtures.items()):
        write_a2tr(os.path.join(a2tr_dir, name + ".a2tr"), events)
    phase4_captures(a2tr_dir)
    with open(os.path.join(outdir, "runs.txt"), "w") as f:
        f.write("# A2-1873 parity runs (label kind family file mode "
                "abstraction cap ev k tq prime adv cancel adm rounds)\n")
        for spec in specs:
            f.write("RUN %s kind=%s family=%s file=%s primefile=%s "
                    "mode=%s abst=%s cap=%s ev=%s k=%d tq=%d prime=%d "
                    "adv=%s cancel=%d adm=%s rounds=%d\n" %
                    (spec["label"], spec["kind"],
                     spec.get("family", "-"), spec.get("file", "-"),
                     spec.get("primefile") or "-",
                     spec["mode"], spec["abstraction"], spec["capacity"],
                     spec["eviction"], spec["topk"], spec["theta_q8"],
                     spec["prime"], spec["adversary"] or "none",
                     spec["cancel_cycles"], spec["admission"],
                     spec["rounds"]))
    lines = []
    printed_a2tr = set()
    for spec in specs:
        if spec["kind"] == "a2tr":
            wl, masked, dropped, digest = build_a2tr_workload(
                os.path.join(a2tr_dir, spec["file"] + ".a2tr"))
            if spec["file"] not in printed_a2tr:
                printed_a2tr.add(spec["file"])
                lines.append("A2TR %s steps=%d masked=%d dropped=%d "
                             "digest=%016x" %
                             (spec["file"], len(wl.steps), masked, dropped,
                              digest))
            workloads = [wl]
            if spec.get("primefile"):
                pwl, _, _, _ = build_a2tr_workload(
                    os.path.join(a2tr_dir, spec["primefile"] + ".a2tr"))
            elif spec["prime"]:
                pwl = wl
            else:
                pwl = None
            prime_wls = [pwl] if pwl is not None else None
        elif spec["kind"] == "heldout":
            workloads = [build_heldout(spec["family"], "eval")]
            prime_wls = [build_heldout(spec["family"], "train")] \
                if spec["prime"] else None
        else:
            workloads = measured
            prime_wls = None
        st = replay_one(Predictor, workloads, spec["rounds"],
                        prime=spec["prime"], prime_workloads=prime_wls,
                        mode=spec["mode"], topk=spec["topk"],
                        theta_q8=spec["theta_q8"],
                        abstraction=spec["abstraction"],
                        capacity=spec["capacity"],
                        eviction=spec["eviction"],
                        adversary=spec["adversary"],
                        cancel_cycles=spec["cancel_cycles"],
                        admission=spec["admission"],
                        spec_services=Predictor.SPECULATABLE_SERVICES)
        lines.append(parity_line(spec["label"],
                                 summarize(st, workloads, spec["rounds"])))
    with open(os.path.join(outdir, "parity-py.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    return lines


# --------------------------------------------------------------------------
# 3b. Held-out workload trace families (A2-1864)
# --------------------------------------------------------------------------

#: Two held-out families, disjoint from the measured A2-1631 *training*
#: corpus:
#:
#:   ``http-get``  request-handling chains -- read the request body, sha256
#:                 it (etag), then copy the response body into the socket
#:                 buffer;
#:   ``vfs-walk``  VFS/syscall access chains -- read the directory, then per
#:                 file: read, crc32, copy the block to the tool buffer.
#:
#: Each family is built twice, a *train* split and an *eval* split, with
#: disjoint content ids (``*-T*`` vs ``*-E*``) and byte-identical structure.
#: The predictor may be primed only on a train split; every eval content id
#: is new, so there is zero train/test leakage.  These are documented
#: deterministic *model* traces, not measured windows.
HELDOUT_FAMILIES = ("http-get", "vfs-walk", "svc-mix", "burst-mix")
HELDOUT_SPLITS = ("train", "eval")
HELDOUT_GUEST_TAIL = 250000.0

#: ``svc-mix`` is the *ambiguity* probe: all its jobs share one role, so the
#: observable context is identical while the service that follows alternates
#: by occurrence (train: crc32, crc32, sha256; eval: sha256, crc32, sha256).
#: A confidence gate above 1/3 can only pick the majority; top-K candidate
#: preparation is what recovers the minority stage.
SVC_MIX_SERVICES = {"train": ("crc32", "crc32", "sha256"),
                    "eval": ("sha256", "crc32", "sha256")}


def _heldout_marker(w, sym, content=None, role=None):
    w.steps.append(Step("marker", sym, content=content, role=role,
                        note="held-out marker"))


def _heldout_read(w, content, size, role):
    w.steps.append(Step("bus_read", ("READ", content), content=content,
                        service="read", size=size,
                        cycles=250.0 + 35.0 * size, role=role,
                        note="held-out content read"))


def _heldout_submit(w, service, content, size, role, context, stage):
    # A service submission is a slot I/O op write: physically observable in
    # both predictor modes (A2-1827 physical layer).  It carries no cost of
    # its own; the demand step carries the software cost.
    w.steps.append(Step("slot_submit", ("SUBMIT", service, content),
                        content=content, size=size, cycles=0.0, role=role,
                        context=context, stage=stage,
                        note="observable slot submit"))


def _heldout_demand(w, service, content, size, role, context, stage):
    w.steps.append(Step("marker", ("DEMAND", service, content),
                        content=content, service=service, size=size,
                        cycles=sw_cycles(service, size), role=role,
                        context=context, stage=stage,
                        note="held-out %s demand" % service))


def _build_http(w, ids):
    """ids: [(body_id, resp_id), ...] -- one request chain per pair."""
    w.steps.append(Step("marker", ("RUN", "http-get"),
                        note="request goroutine start"))
    for body, resp in ids:
        _heldout_marker(w, ("OPEN", body), content=body, role="req-body")
        _heldout_read(w, body, 1528, "req-body")
        _heldout_submit(w, "sha256", body, 1528, "req-body", "http:etag", 1)
        _heldout_demand(w, "sha256", body, 1528, "req-body", "http:etag", 1)
        _heldout_marker(w, ("CLOSE", body), content=body, role="req-body")
        _heldout_marker(w, ("OPEN", resp), content=resp, role="resp-body")
        # the response body becomes visible on the watched window
        w.steps.append(Step("bus_write", ("WRITE", resp), content=resp,
                            role="resp-body", note="response visible"))
        _heldout_submit(w, "copy", resp, 512, "resp-body", "http:resp", 2)
        _heldout_demand(w, "copy", resp, 512, "resp-body", "http:resp", 2)
        _heldout_marker(w, ("CLOSE", resp), content=resp, role="resp-body")


def _build_vfs(w, tree, files):
    """tree: directory id; files: [(file_id, size), ...]."""
    w.steps.append(Step("marker", ("RUN", "vfs-walk"),
                        note="tree walk start"))
    _heldout_marker(w, ("OPEN", tree), content=tree, role="vfs-dir")
    _heldout_read(w, tree, 512, "vfs-dir")
    _heldout_marker(w, ("CLOSE", tree), content=tree, role="vfs-dir")
    for role, (fid, size) in zip(("vfs-file-1", "vfs-file-2", "vfs-file-3"),
                                 files):
        _heldout_marker(w, ("OPEN", fid), content=fid, role=role)
        _heldout_read(w, fid, size, role)
        _heldout_submit(w, "crc32", fid, size, role, "vfs:crc", 1)
        _heldout_demand(w, "crc32", fid, size, role, "vfs:crc", 1)
        _heldout_submit(w, "copy", fid, size, role, "vfs:copy", 2)
        _heldout_demand(w, "copy", fid, size, role, "vfs:copy", 2)
        _heldout_marker(w, ("CLOSE", fid), content=fid, role=role)


def _build_svc_mix(w, tag, services):
    w.steps.append(Step("marker", ("RUN", "svc-mix"),
                        note="mixed-service job start"))
    for i, service in enumerate(services):
        job = "%s-mix-%d" % (tag, i + 1)
        _heldout_marker(w, ("OPEN", job), content=job, role="mix-job")
        _heldout_read(w, job, 1024, "mix-job")
        _heldout_submit(w, service, job, 1024, "mix-job", "mix:dig", i + 1)
        _heldout_demand(w, service, job, 1024, "mix-job", "mix:dig", i + 1)
        _heldout_marker(w, ("CLOSE", job), content=job, role="mix-job")


#: Service pattern of the burst family (shared by both splits): crc32
#: holds 8/12 of the shared follow-up context, sha256 4/12.
BURST_SERVICES = ("crc32", "crc32", "sha256", "crc32", "sha256", "crc32",
                  "crc32", "crc32", "sha256", "crc32", "sha256", "crc32")


def _build_burst(w, tag):
    """Deterministic bursty/high-fanout contention family (A2-1873).

    Two bursts of twelve jobs.  Each burst has a *scan* phase (twelve file
    opens + reads with no demands between them) and a *drain* phase (submit
    + demand + close per file).  Every scan read anticipates the job's
    digest (one candidate at theta_q8=153, two at 77 -- sha256 holds 4/12
    of the shared context, 4*256/12 = 85 >= 77), so with twelve scans the
    eight-slot queue fills and queue admission control is exercised; the
    drain consumes the anticipations.
    """
    w.steps.append(Step("marker", ("RUN", "burst-mix"),
                        note="burst chain start"))
    for b in range(1, 3):
        files = ["%s-burst-%d-%02d" % (tag, b, i) for i in range(1, 13)]
        # scan: open + read + submit each file with no demands between, so
        # every read anticipates its own digest and the queue accumulates.
        for i, fid in enumerate(files):
            _heldout_marker(w, ("OPEN", fid), content=fid, role="burst-file")
            _heldout_read(w, fid, 1024, "burst-file")
            _heldout_submit(w, BURST_SERVICES[i], fid, 1024, "burst-file",
                            "burst:dig", i + 1)
        # drain: the demands arrive after the whole burst has been scanned.
        for i, fid in enumerate(files):
            _heldout_demand(w, BURST_SERVICES[i], fid, 1024, "burst-file",
                            "burst:dig", i + 1)
            _heldout_marker(w, ("CLOSE", fid), content=fid,
                            role="burst-file")


def build_heldout(family, split):
    """Build one held-out workload: *split* is ``train`` or ``eval``."""
    if family not in HELDOUT_FAMILIES:
        raise ValueError("unknown held-out family %r" % (family,))
    if split not in HELDOUT_SPLITS:
        raise ValueError("unknown held-out split %r" % (split,))
    tag = "T" if split == "train" else "E"
    w = Workload(family, "held-out %s chain (%s)" % (family, split), 0,
                 "A2-1864 held-out model trace (%s split)" % split)
    if family == "http-get":
        _build_http(w, [("%s-body-%d" % (tag, i), "%s-resp-%d" % (tag, i))
                        for i in (1, 2, 3)])
        w.stage_count = 2
    elif family == "svc-mix":
        _build_svc_mix(w, tag, SVC_MIX_SERVICES[split])
        w.stage_count = 1
    elif family == "burst-mix":
        _build_burst(w, tag)
        w.stage_count = 2
    else:
        _build_vfs(w, "%s-tree" % tag,
                   [("%s-file-%d" % (tag, i), size)
                    for i, size in ((1, 512), (2, 4096), (3, 1528))])
        w.stage_count = 2
    w.family = family
    w.steps.append(_guest_step(HELDOUT_GUEST_TAIL, "held-out guest-only work"))
    w.measured = sum(s.cycles for s in w.steps)
    return w


def heldout_content_ids(family):
    """Every content id a family can ever mention (both splits)."""
    ids = set()
    for split in HELDOUT_SPLITS:
        for step in build_heldout(family, split).steps:
            if step.content:
                ids.add(step.content)
    return ids


# --------------------------------------------------------------------------
# 4. Strategies
# --------------------------------------------------------------------------


class Speculation(object):
    __slots__ = ("key", "service", "content", "size", "context", "owner",
                 "generation", "start", "end", "rejected", "poisoned")

    def __init__(self, key, service, content, size, context=None,
                 owner=None, generation=0):
        self.key = key
        self.service = service
        self.content = content
        self.size = size
        self.context = context
        self.owner = owner
        self.generation = generation
        self.start = None
        self.end = None
        self.rejected = False
        self.poisoned = False


class StrategyState(object):
    """Common per-run state: clock, shadow, result cache, counters."""

    name = "base"

    def __init__(self, overhead_mult=1.0, adversary=None):
        self.overhead_mult = overhead_mult
        self.adversary = adversary
        self.cancel_cycles = 0
        self.t = 0.0
        self.shadow = set()               # content ids fully observed
        self.results = {}                 # result_key -> True
        self.gen = {}                     # content -> input generation
        self.pending = []                 # open Speculation objects
        self.guest_cycles = 0.0
        self.demands = 0
        self.ready_count = 0
        self.hits = 0
        self.misses = 0
        self.late = 0
        self.speculations = 0
        self.refused = 0
        self.mispredicts = 0
        self.wasted = 0.0
        self.accepted = 0                 # tickets that passed validation
        self.refused_identity = 0
        self.refused_owner = 0
        self.refused_generation = 0
        self.saved = {}                   # service -> saved cycles (float)
        self.per_workload = []
        self.wl = None
        self.wl_start = 0.0
        self.wl_guest = 0.0
        self.wl_refused = 0
        self.wl_spec = 0
        self.wl_mispredicts = 0
        self.wl_wasted = 0.0
        self.wl_accepted = 0
        self.wl_refused_identity = 0
        self.wl_refused_owner = 0
        self.wl_refused_generation = 0

    # -- helpers ---------------------------------------------------------
    def charge(self, cycles):
        self.guest_cycles += cycles
        self.t += cycles
        self.wl_guest += cycles
        return cycles

    def submit_cost(self):
        return self.overhead_mult * MODEL["submit_cycles"]

    def readback_cost(self):
        return self.overhead_mult * MODEL["readback_cycles"]

    def spec_submit_cost(self):
        return self.overhead_mult * MODEL["spec_submit_cycles"]

    def expected_owner(self, service):
        """The producer a result for *service* must come from."""
        return OWNER_BY_SERVICE.get(service, "unknown")

    def note_write(self, content):
        """A watched-window write to *content*: any result computed from an
        earlier generation is stale from this moment on."""
        if content:
            self.gen[content] = self.gen.get(content, 0) + 1

    def _refuse(self, reason):
        if reason == "identity":
            self.refused_identity += 1
            self.wl_refused_identity += 1
        elif reason == "owner":
            self.refused_owner += 1
            self.wl_refused_owner += 1
        else:
            self.refused_generation += 1
            self.wl_refused_generation += 1

    def _save(self, service, cpu, paid):
        self.saved[service] = self.saved.get(service, 0.0) + (cpu - paid)

    # -- event entry points ---------------------------------------------
    def observe(self, step):
        """Observe an event before its cost is accounted (predictor hook)."""

    def begin_workload(self, workload):
        self.wl = workload
        self.wl_start = self.t
        self.wl_guest = 0.0
        self.wl_demands = 0
        self.wl_ready = 0
        self.wl_hits = 0
        self.wl_misses = 0
        self.wl_late = 0
        self.wl_spec = 0
        self.wl_wasted = 0.0
        self.wl_mispredicts = 0
        self.wl_refused = 0
        self.wl_accepted = 0
        self.wl_refused_identity = 0
        self.wl_refused_owner = 0
        self.wl_refused_generation = 0

    def end_workload(self, rnd):
        self.per_workload.append({
            "round": rnd, "tool": self.wl.tool, "measured": self.wl.measured,
            "guest": self.wl_guest, "saved": self.wl.measured - self.wl_guest,
            "demands": self.wl_demands, "ready": self.wl_ready,
            "hits": self.wl_hits, "misses": self.wl_misses,
            "late": self.wl_late, "speculations": self.wl_spec,
            "mispredicts": self.wl_mispredicts, "wasted": self.wl_wasted,
            "accepted": self.wl_accepted,
            "refused": {"identity": self.wl_refused_identity,
                        "owner": self.wl_refused_owner,
                        "generation": self.wl_refused_generation},
        })

    def _new_speculation(self, service, content, size, trigger_step,
                         context=None):
        if len(self.pending) >= MODEL["queue_depth"]:
            if self.admission == "refuse":
                self.refused += 1
                self.wl_refused += 1
                return None
            # replace: cancel the oldest pending speculation (it already
            # paid its marker store) and admit the newer, fresher one.
            old = self.pending.pop(0)
            self.replaced += 1
            self.mispredicts += 1
            self.wl_mispredicts += 1
            self.wasted += self.spec_submit_cost()
            self.wl_wasted += self.spec_submit_cost()
            if self.cancel_cycles:
                self.charge(self.cancel_cycles)
        key = result_key(service, content, size, context)
        for s in self.pending:
            if s.key == key:
                return None
        spec = Speculation(key, service, content, size, context=context,
                           owner=self.expected_owner(service),
                           generation=self.gen.get(content, 0))
        self._poison(spec)
        self.pending.append(spec)
        self.speculations += 1
        self.wl_spec += 1
        # The guest pays the marker/submit cost of the speculative op now.
        self.charge(self.spec_submit_cost())
        # Start the worker now when the content is already in the shadow, or
        # when this very step starts streaming it (snoop consumes along the
        # read).  Otherwise the exec is deferred to shadow onset.
        if content in self.shadow or (trigger_step is not None
                                      and trigger_step.service == "read"
                                      and trigger_step.content == content) \
                or (trigger_step is not None and trigger_step.proto
                    and not trigger_step.is_demand
                    and trigger_step.content == content):
            # A .a2tr protocol descriptor makes the op fully observable at
            # submission time, so the worker starts there; the concrete
            # content only ever appears in protocol steps, never in shadow.
            start_speculation(spec, self.t, self.gen.get(content, 0))
        return spec

    def _poison(self, spec):
        """Adversarial test hook: corrupt a ticket *before* guest-side
        validation sees it.  ``adversary`` is None in every production run;
        the unit suite sets it to prove that no permissive path accepts a
        stale, wrong-owner or wrong-identity result just because the
        predictor was confident (or because ``theta`` was lowered)."""
        if spec is None:
            return spec
        if self.adversary is None:
            return spec
        spec.poisoned = True
        if self.adversary == "wrong_owner":
            spec.owner = "rogue0"
        elif self.adversary == "wrong_identity":
            spec.content = str(spec.content) + "?"
            spec.key = result_key(spec.service, spec.content, spec.size,
                                  spec.context)
        elif self.adversary == "stale":
            # a genuinely older generation: never equal to a real one
            spec.generation = self.gen.get(spec.content, 0) - 1
        elif self.adversary == "all":
            spec.owner = "rogue0"
            spec.generation = self.gen.get(spec.content, 0) - 1
        return spec


def start_speculation(spec, now, generation=None):
    """Start the worker.  Freshness is recorded from the input generation at
    *start* -- the moment the worker actually consumes the streamed input --
    so an anticipation created before its input became visible (e.g. at an
    OPEN hint) records the post-write generation it really consumed."""
    if spec.start is None:
        spec.start = now
        spec.end = now + exec_cycles(spec.service, spec.size)
        if generation is not None and not spec.poisoned:
            spec.generation = generation


def begin_stream(state, content, now):
    """A read of *content* starts now: the observer streams it to the worker,
    so deferred speculations for that content may start executing."""
    for spec in state.pending:
        if spec.start is None and spec.content == content:
            start_speculation(spec, now, state.gen.get(spec.content, 0))


def settle_pending(state, now):
    """Start any deferred speculations whose content became visible."""
    for spec in state.pending:
        if spec.start is None and spec.content in state.shadow:
            start_speculation(spec, now, state.gen.get(spec.content, 0))


def flush_pending(state, count_wasted=True):
    """End of round: unmatched speculations are mispredictions (already paid).
    Each cancellation may also cost the modelled abort cost."""
    for spec in state.pending:
        if count_wasted:
            state.mispredicts += 1
            state.wl_mispredicts += 1
            state.wasted += state.spec_submit_cost()
            state.wl_wasted += state.spec_submit_cost()
            if state.cancel_cycles:
                state.charge(state.cancel_cycles)
    state.pending = []


class Reactive(StrategyState):
    """On-demand slot offload; no cache, no prediction."""

    name = "reactive"

    def handle(self, step):
        cpu = step.cycles
        if step.service in ("crc32", "sha256", "copy"):
            paid = (self.submit_cost()
                    + serve_cycles(step.service, step.size, self.overhead_mult)
                    + exec_cycles(step.service, step.size)
                    + self.readback_cost())
            if paid < cpu:
                self._save(step.service, cpu, paid)
                cost = self.charge(paid)
            else:
                cost = self.charge(cpu)
        else:                                    # reads: no cache, no help
            cost = self.charge(cpu)
        self.demands += 1
        self.wl_demands += 1
        self.misses += 1
        self.wl_misses += 1
        return cost


class Memo(StrategyState):
    """Cache/reuse prior service results; misses run in software."""

    name = "memo"

    def __init__(self, overhead_mult=1.0, capacity=None):
        StrategyState.__init__(self, overhead_mult)
        self.capacity = capacity

    def _insert(self, key):
        self.results[key] = True
        if self.capacity is not None and len(self.results) > self.capacity:
            del self.results[next(iter(self.results))]

    def handle(self, step):
        cpu = step.cycles
        service = step.service
        self.demands += 1
        self.wl_demands += 1
        paid = None
        if service == "read":
            if step.content in self.shadow:
                served = serve_cycles("read", step.size, self.overhead_mult)
                if served < cpu:
                    paid = served
        elif service in ("crc32", "sha256") \
                and result_key(service, step.content, step.size,
                               step.context) in self.results:
            if self.readback_cost() < cpu:
                paid = self.readback_cost()
        if paid is not None:
            self._save(service, cpu, paid)
            cost = self.charge(paid)
            self.ready_count += 1
            self.wl_ready += 1
            self.hits += 1
            self.wl_hits += 1
        else:
            cost = self.charge(cpu)
            self.misses += 1
            self.wl_misses += 1
        if service in ("crc32", "sha256"):
            # Context-sensitive memoization: the same (service, content, size)
            # computed for a different upstream stage is a different result.
            self._insert(result_key(service, step.content, step.size,
                                    step.context))
        return cost


class Predictor(StrategyState):
    """Explicit markers + bounded-history transition (Markov) predictor.

    The observable chain is *scoped* by the explicit ``RUN`` marker (a new
    tool invocation starts a new chain), transitions are learned online for
    context orders 1..``HISTORY``, and a bounded ``LOOKAHEAD`` rollout of the
    most likely transitions is used to find the next *digest* demand to
    speculate.  Only masked, observable symbols are ever consulted.
    """

    name = "predictor"
    HISTORY = 3
    LOOKAHEAD = 6
    TABLE_CAP = 4096
    #: A2-1828 default: precompute only hash/CRC digests (the historical
    #: pinned comparison).  ``spec_services`` can widen the candidate set:
    #: the held-out multi-stage study also speculates the copy stage.
    DIGEST_SERVICES = ("crc32", "sha256")
    SPECULATABLE_SERVICES = ("crc32", "sha256", "copy")

    def __init__(self, overhead_mult=1.0, theta=0.6, learn=True,
                 lookahead=None, mode="hints", topk=1, adversary=None,
                 abstraction="concrete", spec_services=None, capacity=None,
                 eviction="none", theta_q8=None, cancel_cycles=0,
                 admission="refuse"):
        StrategyState.__init__(self, overhead_mult, adversary=adversary)
        if mode not in PREDICTOR_MODES:
            raise ValueError("unknown predictor mode %r" % (mode,))
        if abstraction not in ("concrete", "role"):
            raise ValueError("unknown abstraction %r" % (abstraction,))
        if eviction not in EVICTION_POLICIES:
            raise ValueError("unknown eviction policy %r" % (eviction,))
        self.theta = theta
        self.learn = learn
        self.lookahead = self.LOOKAHEAD if lookahead is None else lookahead
        self.mode = mode
        self.topk = max(1, int(topk))
        self.abstraction = abstraction
        self.spec_services = tuple(spec_services) if spec_services \
            else self.DIGEST_SERVICES
        if admission not in ADMISSION_POLICIES:
            raise ValueError("unknown admission policy %r" % (admission,))
        self.capacity = capacity          # context entries (None = unbounded)
        self.eviction = eviction
        self.theta_q8 = theta_q8          # fixed-point confidence (A2-1869)
        self.cancel_cycles = cancel_cycles
        self.admission = admission
        self.replaced = 0                 # queue admissions after eviction
        self.pinned = set()               # context keys protected from churn
        self.priming = False              # set during offline table passes
        self.hist = []                    # last HISTORY symbols (bounded)
        self.scope = None                 # chain scope = RUN marker tool
        self.table = {}                   # (scope, order) -> {ctx: {sym: n}}
        self.entries = []                 # context keys, insertion order
        self.last_used = {}               # context key -> touch tick
        self.tick = 0
        self.bind = {}                    # role -> most recent concrete id
        self.served = set()               # result_keys already demanded

    # -- transition model ------------------------------------------------
    def _visible(self, step):
        """Transparent observation mode sees only slot bus traffic and I/O
        (A2-1827 physical layer); explicit software marker hints are
        invisible to it.  Both modes still refuse CPU-only features."""
        if self.mode == "observation" \
                and step.kind not in OBSERVATION_FEATURES:
            return False
        return True

    def observe(self, step):
        check_feature(step.kind)          # fail closed on unmasked input
        if not self._visible(step):
            return
        if step.role is not None and step.content is not None:
            self.bind[step.role] = step.content
        sym = self._symbol(step)
        if sym[0] == "RUN":
            self.hist = []                # RUN marker scopes the chain
            self.scope = sym[1]
            self.served = set()           # a new chain may demand it again
        if self.learn:
            self._learn(sym)
        self.hist.append(sym)
        if len(self.hist) > self.HISTORY:
            del self.hist[0]
        self._speculate(step)

    def _learn(self, sym):
        for order in range(1, min(self.HISTORY, len(self.hist)) + 1):
            self._table_add(order, tuple(self.hist[-order:]), sym)

    def _table_add(self, order, ctx, sym):
        """Add one observed transition, honoring the bounded capacity and
        the eviction policy.  Deterministic by construction (insertion-order
        entries list + monotone touch tick); the A2-1869 C tool mirrors this
        function exactly."""
        key = (self.scope, order, ctx)
        tbl = self.table.setdefault((self.scope, order), {})
        if ctx in tbl:
            if sym in tbl[ctx]:
                tbl[ctx][sym] += 1
            elif len(tbl[ctx]) < 8:
                tbl[ctx][sym] = 1
            self.tick += 1
            self.last_used[key] = self.tick
            self._maybe_pin(key)
            return
        if self.capacity is None:
            if len(tbl) < self.TABLE_CAP:
                tbl[ctx] = {sym: 1}
                self.entries.append(key)
                self.tick += 1
                self.last_used[key] = self.tick
                if self.priming:
                    self.pinned.add(key)
                self._maybe_pin(key)
            return
        if len(self.entries) >= self.capacity and not self._evict():
            return
        tbl = self.table.setdefault((self.scope, order), {})
        tbl[ctx] = {sym: 1}
        self.entries.append(key)
        self.tick += 1
        self.last_used[key] = self.tick
        if self.priming:
            self.pinned.add(key)
        self._maybe_pin(key)

    def _maybe_pin(self, key):
        """Pin a context once its best follower holds >= PIN_Q8 of its
        observations (monotone); primed contexts are pinned at birth."""
        scope, order, ctx = key
        dist = self.table.get((scope, order), {}).get(ctx)
        if not dist:
            return
        total = sum(dist.values())
        best = max(dist.values())
        if total and (best * 256) // total >= PIN_Q8:
            self.pinned.add(key)

    def _drop_entry(self, key, purge_bucket=False):
        scope, order, ctx = key
        bucket = self.table.get((scope, order))
        if bucket is not None and ctx in bucket:
            del bucket[ctx]
        if purge_bucket and bucket is not None and not bucket:
            self.table.pop((scope, order), None)
        self.entries.remove(key)
        self.last_used.pop(key, None)
        self.pinned.discard(key)

    def _evict(self):
        """Free one capacity slot; return True iff a slot is now free."""
        if self.eviction == "none":
            return False
        if self.eviction == "lru":
            victim = min(self.entries,
                         key=lambda k: (self.last_used.get(k, 0),
                                        self.entries.index(k)))
            self._drop_entry(victim)
            return True
        if self.eviction == "pinned-lru":
            # Protect primed/high-confidence contexts: evict the LRU
            # *unpinned* context; if every context is pinned, refuse the new
            # one (drop-new admission) rather than churn a protected entry.
            unpinned = [k for k in self.entries if k not in self.pinned]
            if not unpinned:
                return False
            victim = min(unpinned,
                         key=lambda k: (self.last_used.get(k, 0),
                                        self.entries.index(k)))
            self._drop_entry(victim)
            return True
        for key in list(self.entries):          # decay: halve every count
            scope, order, ctx = key
            dist = self.table.get((scope, order), {}).get(ctx)
            if dist is None:
                continue
            for s in list(dist):
                dist[s] //= 2
                if dist[s] <= 0:
                    del dist[s]
            if not dist:
                self._drop_entry(key, purge_bucket=True)
        if len(self.entries) >= self.capacity:
            victim = min(self.entries,
                         key=lambda k: (
                             sum(self.table.get((k[0], k[1]), {})
                                 .get(k[2], {}).values()),
                             self.last_used.get(k, 0),
                             self.entries.index(k)))
            self._drop_entry(victim)
        return len(self.entries) < self.capacity

    def _sym_content(self, step):
        if self.abstraction == "role" and step.role is not None:
            return ("ROLE", step.role)
        return step.content

    def _symbol(self, step):
        content = self._sym_content(step)
        if step.is_demand:
            # demand identity includes the size: the tar header checksum
            # (512 B) and a whole-file cksum of the same content differ
            sym = ("DEMAND", step.service, content, step.size)
            if step.context is not None:
                return sym + (step.context,)
            return sym
        if step.kind == "slot_submit" and len(step.symbol) >= 2:
            sym = ("SUBMIT", step.symbol[1], content, step.size)
            if step.context is not None:
                return sym + (step.context,)
            return sym
        if self.abstraction == "role" and step.role is not None and \
                step.content is not None and step.symbol:
            return (step.symbol[0], content)
        return step.symbol

    def _pass_theta(self, count, total):
        """Confidence test.  With ``theta_q8`` set (A2-1869) both the
        reference and the C tool compare the *integer* floor
        ``count * 256 / total`` against the fixed-point threshold, so the
        decision is exact and platform-independent."""
        if self.theta_q8 is not None:
            return (count * 256) // total >= self.theta_q8
        return count / float(total) >= self.theta

    def _ranked_symbols(self, hist, k):
        """Top-*k* next symbols for *hist* above ``theta``; the longest
        context with data wins.  For k == 1 this is the historical argmax
        (ties broken like ``max(..., key=(count, sym))``)."""
        for order in range(self.HISTORY, 0, -1):
            if len(hist) < order:
                continue
            ctx = tuple(hist[-order:])
            dist = self.table.get((self.scope, order), {}).get(ctx)
            if not dist:
                continue
            total = sum(dist.values())
            ranked = sorted(dist.items(), key=lambda kv: (kv[1], kv[0]))
            out = [sym for sym, count in reversed(ranked)
                   if self._pass_theta(count, total)]
            if out:
                return out[:k]
        return []

    def _next_symbol(self, hist):
        """Argmax next symbol for *hist*; longest context with data wins."""
        ranked = self._ranked_symbols(hist, 1)
        return ranked[0] if ranked else None

    def _as_demand(self, sym):
        """Extract a speculatable (service, content, size, context) from a
        DEMAND or SUBMIT symbol, else None."""
        if sym and len(sym) >= 4 and sym[0] in ("DEMAND", "SUBMIT") \
                and sym[1] in self.spec_services:
            context = sym[4] if len(sym) > 4 else None
            return (sym[1], sym[2], sym[3], context)
        return None

    def _predict_demands(self):
        """Roll the most likely transitions forward and return up to
        ``topk`` distinct digest demands/submissions within the bounded
        lookahead (non-digest demands are skipped: they are handled
        reactively without speculation).  Candidate 1 is the historical
        single-path result."""
        out = []
        seen = set()
        for sym0 in self._ranked_symbols(self.hist, self.topk):
            hist = list(self.hist)
            sym = sym0
            for _ in range(self.lookahead):
                dem = self._as_demand(sym)
                if dem is not None and dem not in seen:
                    seen.add(dem)
                    out.append(dem)
                    break
                hist.append(sym)
                nxt = self._ranked_symbols(hist, 1)
                if not nxt:
                    break
                sym = nxt[0]
            if len(out) >= self.topk:
                break
        return out

    def prime(self, workloads, rounds):
        """Learn the transition table from offline passes (no cost model).

        Models a table persisted across boots: the measured replay then runs
        with a cold shadow/result state but a warm chain table.  Contexts
        learned here are *pinned* (pinned-lru never churns them while an
        unpinned context exists).
        """
        self.priming = True
        try:
            self._prime_pass(workloads, rounds)
        finally:
            self.priming = False

    def _prime_pass(self, workloads, rounds):
        for _ in range(rounds):
            for wl in workloads:
                for step in wl.steps:
                    if not self._visible(step):
                        continue
                    sym = self._symbol(step)
                    if sym[0] == "RUN":
                        self.hist = []
                        self.scope = sym[1]
                    if self.learn:
                        self._learn(sym)
                    self.hist.append(sym)
                    if len(self.hist) > self.HISTORY:
                        del self.hist[0]
        self.hist = []

    def _bind_content(self, content):
        """Resolve a role-abstracted candidate to the most recent concrete
        content id observed for that role in the current chain."""
        if isinstance(content, tuple) and content and content[0] == "ROLE":
            return self.bind.get(content[1])
        return content

    def _speculate(self, step):
        if not self.hist:
            return
        for service, content, size, context in self._predict_demands():
            if not size:
                continue
            content = self._bind_content(content)
            if content is None:
                continue
            key = result_key(service, content, size, context)
            if key in self.served:
                continue                  # already demanded in this chain
            if any(s.key == key for s in self.pending):
                continue
            self._new_speculation(service, content, size, step,
                                  context=context)

    # -- demand handling -------------------------------------------------
    def handle(self, step):
        self.demands += 1
        self.wl_demands += 1
        cpu = step.cycles
        service = step.service
        key = result_key(service, step.content, step.size, step.context)
        self.served.add(key)              # this identity has been demanded
        match = None
        for s in self.pending:
            if s.key == key:
                match = s
                break
        ready_spec = None
        pending_match = None              # validated ticket, maybe not ready
        if match is not None:
            ok, reason = validate_ticket(
                match, service, step.content, step.size, step.context,
                self.gen.get(step.content, 0), self.expected_owner(service))
            if ok:
                pending_match = match
                if match.start is not None and match.end <= self.t + 1e-9:
                    ready_spec = match
            else:
                # Validation is independent of confidence: a wrong-owner,
                # stale or wrong-identity ticket is refused even when it was
                # the top-ranked candidate, and it is charged as a miss.
                self._refuse(reason)
                self.pending.remove(match)
                self.mispredicts += 1
                self.wl_mispredicts += 1
                self.wasted += self.spec_submit_cost()
                self.wl_wasted += self.spec_submit_cost()
                if self.cancel_cycles:
                    self.charge(self.cancel_cycles)
                match = None
        paid = None
        if service == "read":
            if step.content in self.shadow:
                served = serve_cycles("read", step.size, self.overhead_mult)
                if served < cpu:
                    paid = served
        elif ready_spec is not None:
            paid = self.readback_cost()
        if pending_match is not None:
            self.pending.remove(pending_match)
        if paid is not None:
            self._save(service, cpu, paid)
            cost = self.charge(paid)
            self.ready_count += 1
            self.wl_ready += 1
            self.hits += 1
            self.wl_hits += 1
            if ready_spec is not None:
                self.accepted += 1
                self.wl_accepted += 1
        else:
            options = [("software", cpu)]
            if service in ("crc32", "sha256", "copy"):
                options.append(("reactive",
                                self.submit_cost()
                                + serve_cycles(service, step.size,
                                               self.overhead_mult)
                                + exec_cycles(service, step.size)
                                + self.readback_cost()))
            if pending_match is not None and pending_match.start is not None:
                options.append(("late", max(0.0, pending_match.end - self.t)
                                + self.readback_cost()))
            kind, paid = min(options, key=lambda kv: (kv[1], kv[0]))
            if kind == "late":
                self.late += 1
                self.wl_late += 1
            self._save(service, cpu, paid)
            cost = self.charge(paid)
            self.misses += 1
            self.wl_misses += 1
        return cost


# --------------------------------------------------------------------------
# 5. Replay engine
# --------------------------------------------------------------------------

STRATEGIES = {"reactive": Reactive, "memo": Memo, "predictor": Predictor}
ORDER = ("reactive", "memo", "predictor")


def replay_one(cls, workloads, rounds=1, overhead_mult=1.0, theta=0.6,
               learn=True, lookahead=None, prime=0, prime_workloads=None,
               mode="hints", topk=1, adversary=None, abstraction="concrete",
               spec_services=None, capacity=None, eviction="none",
               theta_q8=None, cancel_cycles=0, admission="refuse"):
    if cls is Predictor:
        st = cls(overhead_mult=overhead_mult, theta=theta, learn=learn,
                 lookahead=lookahead, mode=mode, topk=topk,
                 adversary=adversary, abstraction=abstraction,
                 spec_services=spec_services, capacity=capacity,
                 eviction=eviction, theta_q8=theta_q8,
                 cancel_cycles=cancel_cycles, admission=admission)
    else:
        st = cls(overhead_mult=overhead_mult)
    if prime and isinstance(st, Predictor):
        st.prime(prime_workloads if prime_workloads else workloads, prime)
        st.hist = []
    for rnd in range(rounds):
        for wl in workloads:
            st.begin_workload(wl)
            for step in wl.steps:
                # A watched-window write establishes the new input
                # generation *as it is observed*: an anticipation triggered
                # by the write consumes the post-write generation.
                if step.content and step.kind == "bus_write":
                    st.note_write(step.content)
                ev = ObservableEvent(step.kind, step.symbol, t=st.t,
                                     service=step.service,
                                     content=step.content, size=step.size,
                                     context=step.context, stage=step.stage,
                                     role=step.role, proto=step.proto)
                st.observe(ev)
                if step.service == "read":
                    begin_stream(st, step.content, st.t)
                if step.is_demand:
                    st.handle(step)
                else:
                    st.charge(step.cycles)
                if step.content and step.kind in ("bus_read", "bus_write"):
                    st.shadow.add(step.content)
                settle_pending(st, st.t)
            flush_pending(st)
            st.end_workload(rnd)
    return st


def summarize(st, workloads, rounds):
    baseline = sum(w.measured for w in workloads) * rounds
    return {
        "strategy": st.name,
        "rounds": rounds,
        "baseline": baseline,
        "guest": round(st.guest_cycles, 3),
        "net_saved": round(baseline - st.guest_cycles, 3),
        "net_saved_pct": round(100.0 * (baseline - st.guest_cycles) / baseline,
                               3),
        "demands": st.demands,
        "ready": st.ready_count,
        "ready_pct": round(100.0 * st.ready_count / st.demands, 3)
        if st.demands else 0.0,
        "hits": st.hits,
        "misses": st.misses,
        "late": st.late,
        "speculations": st.speculations,
        "refused": st.refused,
        "mispredicts": st.mispredicts,
        "wasted": round(st.wasted, 3),
        "accepted": st.accepted,
        "refused_validation": {
            "identity": st.refused_identity,
            "owner": st.refused_owner,
            "generation": st.refused_generation,
        },
        "mode": st.mode if isinstance(st, Predictor) else None,
        "topk": st.topk if isinstance(st, Predictor) else None,
        "abstraction": st.abstraction if isinstance(st, Predictor) else None,
        "spec_services": list(st.spec_services) if isinstance(st, Predictor)
        else None,
        "capacity": st.capacity if isinstance(st, Predictor) else None,
        "admission": st.admission if isinstance(st, Predictor) else None,
        "replaced": st.replaced if isinstance(st, Predictor) else None,
        "eviction": st.eviction if isinstance(st, Predictor) else None,
        "table_entries": len(st.entries) if isinstance(st, Predictor)
        else None,
        "theta_q8": st.theta_q8 if isinstance(st, Predictor) else None,
        "cancel_cycles": st.cancel_cycles if isinstance(st, Predictor)
        else None,
        "saved_by_kind": {k: round(v, 3) for k, v in sorted(st.saved.items())},
        "per_workload": st.per_workload,
    }


# --------------------------------------------------------------------------
# 6. Reporting
# --------------------------------------------------------------------------


def format_summary(rows, rounds):
    out = ["A2-1828/1864 masked predictor / A2-1631 replay (HOST/MODEL,"
           " rounds=%d)" % rounds,
           "%-10s %14s %9s %8s %7s %7s %6s %7s %6s" %
           ("strategy", "net_saved", "saved%", "ready%", "hits", "misses",
            "late", "misp", "spec")]
    for r in rows:
        out.append("%-10s %14.0f %8.2f%% %7.2f%% %7d %7d %6d %7d %6d" %
                   (r["strategy"], r["net_saved"], r["net_saved_pct"],
                    r["ready_pct"], r["hits"], r["misses"], r["late"],
                    r["mispredicts"], r["speculations"]))
    return "\n".join(out)


def format_per_workload(rows):
    out = ["per-workload net saved cycles (measured window -> strategy):"]
    head = "%-10s %12s" % ("workload", "measured")
    for r in rows:
        head += " %12s" % r["strategy"]
    out.append(head)
    tools = [w["tool"] for w in rows[0]["per_workload"]] if rows else []
    for i, tool in enumerate(tools):
        line = "%-10s %12d" % (tool, rows[0]["per_workload"][i]["measured"])
        for r in rows:
            line += " %12.0f" % r["per_workload"][i]["saved"]
        out.append(line)
    return "\n".join(out)


def drifted_corpus():
    """The measured corpus with one service demand drifted: cksum's first
    digest becomes sha256 (the predictor's table was learned on crc32)."""
    workloads = build_corpus()
    for wl in workloads:
        if wl.tool == "cksum":
            for st in wl.steps:
                if st.service == "crc32":
                    st.service = "sha256"
                    st.cycles = sw_cycles("sha256", st.size)
            wl.compute_cpu = sum(x.cycles for x in wl.steps
                                 if x.service in ("crc32", "sha256"))
            break
    return workloads


def run_sensitivity(workloads, overheads):
    lines = ["break-even sensitivity (net_saved cycles, HOST/MODEL)",
             "",
             "A) slot-cost multiplier vs rounds (theta=0.6, predictor prime=1)",
             "%-10s %6s %14s %14s %14s" %
             ("strategy", "mult", "rounds=1", "rounds=2", "rounds=3")]
    for strat in (Reactive, Memo):
        for mult in overheads:
            cells = []
            for n in (1, 2, 3):
                st = replay_one(strat, workloads, n, overhead_mult=mult)
                cells.append(summarize(st, workloads, n)["net_saved"])
            lines.append("%-10s %6.2f %14.0f %14.0f %14.0f" %
                         (strat.name, mult, cells[0], cells[1], cells[2]))
    for mult in overheads:
        cells = []
        for n in (1, 2, 3):
            st = replay_one(Predictor, workloads, n, overhead_mult=mult,
                            theta=0.6, prime=1)
            cells.append(summarize(st, workloads, n)["net_saved"])
        lines.append("%-10s %6.2f %14.0f %14.0f %14.0f" %
                     ("predictor", mult, cells[0], cells[1], cells[2]))
    lines += ["",
              "B) predictor lookahead (prime=1, rounds=1): ready% / specs /"
              " mispredicts / net",
              "%-10s %16s %8s %8s %14s" %
              ("lookahead", "ready%", "specs", "misp", "net_saved")]
    for look in (1, 2, 4, 6, 10):
        st = replay_one(Predictor, workloads, 1, lookahead=look,
                        theta=0.6, prime=1)
        r = summarize(st, workloads, 1)
        lines.append("%-10d %15.2f%% %8d %8d %14.0f" %
                     (look, r["ready_pct"], r["speculations"],
                      r["mispredicts"], r["net_saved"]))
    lines += ["",
              "C) chain drift: predictor table primed on the measured chains,"
              " replay with cksum's digests drifted crc32->sha256",
              "%-10s %10s %10s %8s %8s %14s %14s" %
              ("strategy", "hits", "misses", "late", "misp", "wasted",
               "net_saved")]
    drift = drifted_corpus()
    for strat, cls in (("reactive", Reactive), ("memo", Memo)):
        st = replay_one(cls, drift, 1)
        r = summarize(st, drift, 1)
        lines.append("%-10s %10d %10d %8d %8d %14.0f %14.0f" %
                     (strat, r["hits"], r["misses"], r["late"],
                      r["mispredicts"], r["wasted"], r["net_saved"]))
    st = replay_one(Predictor, drift, 1, theta=0.6, prime=1,
                    prime_workloads=workloads)
    r = summarize(st, drift, 1)
    lines.append("%-10s %10d %10d %8d %8d %14.0f %14.0f" %
                 ("predictor", r["hits"], r["misses"], r["late"],
                  r["mispredicts"], r["wasted"], r["net_saved"]))
    return "\n".join(lines)


# --------------------------------------------------------------------------
# 6b. Held-out generalization, confidence gating & validation (A2-1864)
# --------------------------------------------------------------------------


def _heldout_row(family, trained_on, mode, abstraction, st, wl):
    r = summarize(st, [wl], 1)
    return {
        "family": family,
        "trained_on": trained_on,
        "mode": mode,
        "abstraction": abstraction,
        "spec_services": r["spec_services"],
        "topk": st.topk,
        "theta": st.theta,
        "adversary": st.adversary,
        "speculations": r["speculations"],
        "hits": r["hits"],
        "misses": r["misses"],
        "ready_pct": r["ready_pct"],
        "mispredicts": r["mispredicts"],
        "wasted": r["wasted"],
        "accepted": r["accepted"],
        "refused_validation": r["refused_validation"],
        "net_saved": r["net_saved"],
        "net_saved_pct": r["net_saved_pct"],
    }


def run_heldout(rounds=1, theta=0.6, topk=1):
    """Generalization on the held-out families, zero train/test leakage.

    Prime sources: the family's own *train* split (the honest generalization
    case), the *other* family's train split, and the measured A2-1631 corpus.
    Every eval content id is new in all three cases.
    """
    rows = []
    corpus = build_corpus()
    for fam in HELDOUT_FAMILIES:
        train = build_heldout(fam, "train")
        ev = build_heldout(fam, "eval")
        other = build_heldout(
            [f for f in HELDOUT_FAMILIES if f != fam][0], "train")
        sources = (("same-family train split", [train]),
                   ("other-family train split", [other]),
                   ("A2-1631 measured corpus", corpus),
                   ("none (cold)", None))
        for trained_on, prime_wls in sources:
            for mode in PREDICTOR_MODES:
                for abst in ("concrete", "role"):
                    if prime_wls is None and abst != "role":
                        continue
                    st = replay_one(Predictor, [ev], rounds,
                                    prime=(1 if prime_wls else 0),
                                    prime_workloads=prime_wls, mode=mode,
                                    topk=topk, abstraction=abst, theta=theta,
                                    spec_services=Predictor
                                    .SPECULATABLE_SERVICES)
                    rows.append(_heldout_row(fam, trained_on, mode, abst, st,
                                             ev))
    return rows


def run_heldout_sweep(rounds=1):
    """Confidence gating and top-K candidate preparation on the held-out
    eval split, primed on the family train split."""
    rows = []
    for fam in HELDOUT_FAMILIES:
        train = build_heldout(fam, "train")
        ev = build_heldout(fam, "eval")
        for mode in PREDICTOR_MODES:
            for topk in (1, 2, 4):
                for theta in (0.3, 0.6, 0.9):
                    st = replay_one(Predictor, [ev], rounds, prime=1,
                                    prime_workloads=[train], mode=mode,
                                    topk=topk, theta=theta,
                                    abstraction="role",
                                    spec_services=Predictor
                                    .SPECULATABLE_SERVICES)
                    rows.append(_heldout_row(fam, "same-family train split",
                                             mode, "role", st, ev))
    return rows


def run_validation(rounds=1):
    """Correctness-independent validation contract study.

    Runs the held-out HTTP eval split with a deliberately eager predictor
    (``topk=4``, ``theta=0.0``: every candidate is speculated) and poisons
    each ticket class in turn.  Result identity, ownership and input
    generation/freshness must hold for every accepted ticket, no matter how
    confident the predictor was; a poisoned class must accept exactly zero.
    """
    train = build_heldout("http-get", "train")
    ev = build_heldout("http-get", "eval")
    rows = []
    for adv in (None, "wrong_owner", "wrong_identity", "stale", "all"):
        st = replay_one(Predictor, [ev], rounds, prime=1,
                        prime_workloads=[train], mode="hints", topk=4,
                        theta=0.0, adversary=adv, abstraction="role",
                        spec_services=Predictor.SPECULATABLE_SERVICES)
        r = _heldout_row("http-get", "same-family train split", "hints",
                         "role", st, ev)
        r["adversary"] = adv
        rows.append(r)
    return rows


def format_heldout(rows):
    out = ["A2-1864 held-out generalization (HOST/MODEL; every eval content"
           " id is new)",
           "%-9s %-24s %-11s %-8s %5s %7s %6s %6s %4s %6s %12s" %
           ("family", "trained-on", "mode", "abstr", "specs", "hits",
            "ready%", "misp", "acc", "ref", "net_saved")]
    for r in rows:
        ref = sum(r["refused_validation"].values())
        out.append("%-9s %-24s %-11s %-8s %5d %7d %5.1f%% %6d %4d %6d %12.0f"
                   % (r["family"], r["trained_on"], r["mode"],
                      r["abstraction"], r["speculations"], r["hits"],
                      r["ready_pct"], r["mispredicts"], r["accepted"],
                      ref, r["net_saved"]))
    return "\n".join(out)


def format_sweep(rows):
    out = ["A2-1864 confidence gating / top-K sweep (held-out eval split,"
           " primed on the train split)",
           "%-9s %-11s %4s %5s %7s %6s %4s %6s %12s" %
           ("family", "mode", "K", "theta", "specs", "ready%", "misp",
            "waste", "net_saved")]
    for r in rows:
        out.append("%-9s %-11s %4d %5.2f %7d %5.1f%% %4d %6.0f %12.0f"
                   % (r["family"], r["mode"], r["topk"], r["theta"],
                      r["speculations"], r["ready_pct"],
                      r["mispredicts"], r["wasted"], r["net_saved"]))
    return "\n".join(out)


def format_validation(rows):
    out = ["A2-1864 validation contract (held-out HTTP eval; topk=4,"
           " theta=0.0 -- every candidate is speculated)",
           "%-16s %6s %8s %8s %8s %8s %12s" %
           ("adversary", "specs", "accepted", "id-ref", "own-ref",
            "gen-ref", "net_saved")]
    for r in rows:
        rv = r["refused_validation"]
        out.append("%-16s %6d %8d %8d %8d %8d %12.0f" %
                   (r["adversary"] or "none", r["speculations"],
                    r["accepted"], rv["identity"], rv["owner"],
                    rv["generation"], r["net_saved"]))
    return "\n".join(out)


# --------------------------------------------------------------------------
# 7. CLI
# --------------------------------------------------------------------------


def main(argv):
    ap = argparse.ArgumentParser(
        prog="wpu-predictor-masked-replay.py",
        description="Masked-feature trace-driven service-chain predictor and "
                    "A2-1631 masked replay oracle (HOST/MODEL).")
    ap.add_argument("--replay", action="store_true",
                    help="run the masked replay comparison")
    ap.add_argument("--self-test", action="store_true",
                    help="run the sibling unit suite")
    ap.add_argument("--json", action="store_true",
                    help="machine-readable output")
    ap.add_argument("--rounds", type=int, default=1,
                    help="replay the workload sequence N times (default 1)")
    ap.add_argument("--strategy", default="all",
                    choices=("all", "reactive", "memo", "predictor"))
    ap.add_argument("--theta", type=float, default=0.6,
                    help="predictor confidence threshold (default 0.6)")
    ap.add_argument("--lookahead", type=int, default=None,
                    help="predictor rollout depth in observable symbols")
    ap.add_argument("--prime", type=int, default=0,
                    help="offline table-learning passes before the replay "
                         "(models a table persisted across boots)")
    ap.add_argument("--overhead-mult", type=float, default=1.0,
                    help="scale slot submission/serve costs (sensitivity)")
    ap.add_argument("--sensitivity", action="store_true",
                    help="overhead/confidence/rounds sweep")
    ap.add_argument("--held-out", action="store_true", dest="held_out",
                    help="held-out generalization, confidence/top-K sweep and "
                         "the validation contract study")
    ap.add_argument("--mode", default="hints", choices=PREDICTOR_MODES,
                    help="predictor input mode: hints (explicit markers) or "
                         "observation (transparent bus-only tap)")
    ap.add_argument("--topk", type=int, default=1,
                    help="speculative candidates per prediction (default 1)")
    ap.add_argument("--adversary", default=None,
                    choices=("wrong_owner", "wrong_identity", "stale",
                             "all"),
                    help="test hook: corrupt speculative tickets")
    ap.add_argument("--abstraction", default="concrete",
                    choices=("concrete", "role"),
                    help="symbol abstraction: concrete ids or abstract roles")
    ap.add_argument("--list", action="store_true", help="list the corpus")
    ap.add_argument("--parity", action="store_true",
                    help="write/run the A2-1869 C-vs-reference parity "
                         "matrix (runs.txt + traces + parity-py.txt)")
    ap.add_argument("--parity-out", default="build/a21869-parity",
                    help="parity output directory (default "
                         "build/a21869-parity)")
    ap.add_argument("--project-submits", action="store_true",
                    help="replay the measured corpus through the A2-1869 "
                         "slot_submit projection")
    args = ap.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if args.parity:
        print("\n".join(run_parity(args.parity_out)))
        return 0
    if args.list:
        for tool, cmd, cyc, prov in WINDOWS:
            print("%-10s %12d  %s  (%s)" % (tool, cyc, cmd, prov))
        return 0
    if args.sensitivity:
        print(run_sensitivity(build_corpus(), (0.5, 1.0, 2.0, 4.0)))
        return 0
    if args.held_out:
        heldout = run_heldout(args.rounds, theta=args.theta, topk=args.topk)
        sweep = run_heldout_sweep(args.rounds)
        validation = run_validation(args.rounds)
        if args.json:
            print(json.dumps({"version": VERSION, "rounds": args.rounds,
                              "heldout": heldout, "sweep": sweep,
                              "validation": validation},
                             indent=2, sort_keys=True))
        else:
            print(format_heldout(heldout))
            print()
            print(format_sweep(sweep))
            print()
            print(format_validation(validation))
        return 0
    workloads = project_slot_submits(build_corpus()) \
        if args.project_submits else build_corpus()
    chosen = [STRATEGIES[k] for k in ORDER if args.strategy in ("all", k)]
    rows = []
    for cls in chosen:
        if cls is Predictor:
            st = replay_one(cls, workloads, args.rounds,
                            overhead_mult=args.overhead_mult,
                            theta=args.theta, lookahead=args.lookahead,
                            prime=args.prime, mode=args.mode,
                            topk=args.topk, adversary=args.adversary,
                            abstraction=args.abstraction)
        else:
            st = replay_one(cls, workloads, args.rounds,
                            overhead_mult=args.overhead_mult,
                            theta=args.theta, lookahead=args.lookahead,
                            prime=args.prime)
        rows.append(summarize(st, workloads, args.rounds))
    if args.json:
        print(json.dumps({"version": VERSION, "rounds": args.rounds,
                          "theta": args.theta, "prime": args.prime,
                          "overhead_mult": args.overhead_mult,
                          "mode": args.mode, "topk": args.topk,
                          "abstraction": args.abstraction,
                          "corpus_total": CORPUS_TOTAL,
                          "a2_1631_seven_window_total":
                              A2_1631_SEVEN_WINDOW_TOTAL,
                          "results": rows}, indent=2, sort_keys=True))
    else:
        print(format_summary(rows, args.rounds))
        print()
        print(format_per_workload(rows))
    return 0


def run_self_test():
    here = os.path.dirname(os.path.abspath(__file__))
    suite = os.path.join(here, "test-wpu-predictor-masked-replay.py")
    if not os.path.exists(suite):
        sys.stderr.write("self-test: %s not found\n" % suite)
        return 2
    return subprocess.call([sys.executable, "-I", "-B", suite])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
