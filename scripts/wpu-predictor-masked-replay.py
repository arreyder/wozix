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
import os
import subprocess
import sys

VERSION = 1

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

    __slots__ = ("kind", "symbol", "t", "service", "content", "size")

    def __init__(self, kind, symbol, t=0, service=None, content=None, size=0):
        self.kind = check_feature(kind)
        self.symbol = symbol
        self.t = t
        self.service = service
        self.content = content
        self.size = size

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
                "size": self.size}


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
                 "read_cpu", "copy_cpu", "compute_cpu", "guest_only")

    def __init__(self, tool, cmd, measured, provenance):
        self.tool = tool
        self.cmd = cmd
        self.measured = measured
        self.provenance = provenance
        self.steps = []
        self.read_cpu = 0.0
        self.copy_cpu = 0.0
        self.compute_cpu = 0.0
        self.guest_only = 0.0


class Step(object):
    __slots__ = ("kind", "symbol", "content", "service", "size", "cycles",
                 "note")

    def __init__(self, kind, symbol, content=None, service=None, size=0,
                 cycles=0.0, note=""):
        self.kind = check_feature(kind)   # observable event kind (masked)
        self.symbol = symbol        # ("RUN", tool) / ("OPEN", c) / ...
        self.content = content
        self.service = service      # only for demand steps
        self.size = size
        self.cycles = cycles        # baseline (software) cost
        self.note = note

    @property
    def is_demand(self):
        return self.service is not None

    def to_json(self):
        return {"kind": self.kind, "symbol": list(self.symbol),
                "service": self.service, "content": self.content,
                "size": self.size, "cycles": self.cycles}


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


# --------------------------------------------------------------------------
# 4. Strategies
# --------------------------------------------------------------------------


class Speculation(object):
    __slots__ = ("key", "service", "content", "size", "start", "end")

    def __init__(self, key, service, content, size):
        self.key = key
        self.service = service
        self.content = content
        self.size = size
        self.start = None
        self.end = None


class StrategyState(object):
    """Common per-run state: clock, shadow, result cache, counters."""

    name = "base"

    def __init__(self, overhead_mult=1.0):
        self.overhead_mult = overhead_mult
        self.t = 0.0
        self.shadow = set()               # content ids fully observed
        self.results = {}                 # (service, content) -> True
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
        self.saved = {}                   # service -> saved cycles (float)
        self.per_workload = []
        self.wl = None
        self.wl_start = 0.0
        self.wl_guest = 0.0
        self.wl_refused = 0
        self.wl_spec = 0
        self.wl_mispredicts = 0
        self.wl_wasted = 0.0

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

    def end_workload(self, rnd):
        self.per_workload.append({
            "round": rnd, "tool": self.wl.tool, "measured": self.wl.measured,
            "guest": self.wl_guest, "saved": self.wl.measured - self.wl_guest,
            "demands": self.wl_demands, "ready": self.wl_ready,
            "hits": self.wl_hits, "misses": self.wl_misses,
            "late": self.wl_late, "speculations": self.wl_spec,
            "mispredicts": self.wl_mispredicts, "wasted": self.wl_wasted,
        })

    def _new_speculation(self, service, content, size, trigger_step):
        if len(self.pending) >= MODEL["queue_depth"]:
            self.refused += 1
            self.wl_refused += 1
            return None
        key = (service, content, size)
        for s in self.pending:
            if s.key == key:
                return None
        spec = Speculation(key, service, content, size)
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
                                      and trigger_step.content == content):
            start_speculation(spec, self.t)
        return spec


def start_speculation(spec, now):
    if spec.start is None:
        spec.start = now
        spec.end = now + exec_cycles(spec.service, spec.size)


def begin_stream(state, content, now):
    """A read of *content* starts now: the observer streams it to the worker,
    so deferred speculations for that content may start executing."""
    for spec in state.pending:
        if spec.start is None and spec.content == content:
            start_speculation(spec, now)


def settle_pending(state, now):
    """Start any deferred speculations whose content became visible."""
    for spec in state.pending:
        if spec.start is None and spec.content in state.shadow:
            start_speculation(spec, now)


def flush_pending(state, count_wasted=True):
    """End of round: unmatched speculations are mispredictions (already paid)."""
    for spec in state.pending:
        if count_wasted:
            state.mispredicts += 1
            state.wl_mispredicts += 1
            state.wasted += state.spec_submit_cost()
            state.wl_wasted += state.spec_submit_cost()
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
                and (service, step.content, step.size) in self.results:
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
            self._insert((service, step.content, step.size))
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
    DIGEST_SERVICES = ("crc32", "sha256")

    def __init__(self, overhead_mult=1.0, theta=0.6, learn=True,
                 lookahead=None):
        StrategyState.__init__(self, overhead_mult)
        self.theta = theta
        self.learn = learn
        self.lookahead = self.LOOKAHEAD if lookahead is None else lookahead
        self.hist = []                    # last HISTORY symbols (bounded)
        self.scope = None                 # chain scope = RUN marker tool
        self.table = {}                   # (scope, order) -> {ctx: {sym: n}}

    # -- transition model ------------------------------------------------
    def observe(self, step):
        check_feature(step.kind)          # fail closed on unmasked input
        sym = self._symbol(step)
        if sym[0] == "RUN":
            self.hist = []                # RUN marker scopes the chain
            self.scope = sym[1]
        if self.learn:
            for order in range(1, min(self.HISTORY, len(self.hist)) + 1):
                ctx = tuple(self.hist[-order:])
                tbl = self.table.setdefault((self.scope, order), {})
                if ctx in tbl:
                    tbl[ctx][sym] = tbl[ctx].get(sym, 0) + 1
                elif len(tbl) < self.TABLE_CAP:
                    tbl[ctx] = {sym: 1}
        self.hist.append(sym)
        if len(self.hist) > self.HISTORY:
            del self.hist[0]
        self._speculate(step)

    def _symbol(self, step):
        if step.is_demand:
            # demand identity includes the size: the tar header checksum
            # (512 B) and a whole-file cksum of the same content differ
            return ("DEMAND", step.service, step.content, step.size)
        return step.symbol

    def _next_symbol(self, hist):
        """Argmax next symbol for *hist*; longest context with data wins."""
        for order in range(self.HISTORY, 0, -1):
            if len(hist) < order:
                continue
            ctx = tuple(hist[-order:])
            dist = self.table.get((self.scope, order), {}).get(ctx)
            if not dist:
                continue
            total = sum(dist.values())
            sym, count = max(dist.items(), key=lambda kv: (kv[1], kv[0]))
            if count / float(total) >= self.theta:
                return sym
        return None

    def _predict_demand(self):
        """Roll the most likely transitions forward, return the first digest
        demand within the bounded lookahead (non-digest demands are skipped:
        they are handled reactively without speculation)."""
        hist = list(self.hist)
        for _ in range(self.lookahead):
            sym = self._next_symbol(hist)
            if sym is None:
                return None
            if sym[0] == "DEMAND":
                if sym[1] in self.DIGEST_SERVICES:
                    return sym
            hist.append(sym)
        return None

    def prime(self, workloads, rounds):
        """Learn the transition table from offline passes (no cost model).

        Models a table persisted across boots: the measured replay then runs
        with a cold shadow/result state but a warm chain table.
        """
        for _ in range(rounds):
            for wl in workloads:
                for step in wl.steps:
                    sym = self._symbol(step)
                    if sym[0] == "RUN":
                        self.hist = []
                        self.scope = sym[1]
                    for order in range(1, min(self.HISTORY, len(self.hist)) + 1):
                        ctx = tuple(self.hist[-order:])
                        tbl = self.table.setdefault((self.scope, order), {})
                        if ctx in tbl:
                            tbl[ctx][sym] = tbl[ctx].get(sym, 0) + 1
                        elif len(tbl) < self.TABLE_CAP:
                            tbl[ctx] = {sym: 1}
                    self.hist.append(sym)
                    if len(self.hist) > self.HISTORY:
                        del self.hist[0]
        self.hist = []

    def _speculate(self, step):
        if not self.hist:
            return
        sym = self._predict_demand()
        if sym is None:
            return
        _, service, content, size = sym
        if not size:
            return
        for s in self.pending:
            if s.key == (service, content, size):
                return
        self._new_speculation(service, content, size, step)

    # -- demand handling -------------------------------------------------
    def handle(self, step):
        self.demands += 1
        self.wl_demands += 1
        cpu = step.cycles
        service = step.service
        match = None
        for s in self.pending:
            if s.key == (service, step.content, step.size):
                match = s
                break
        ready_spec = match if (match is not None and match.start is not None
                              and match.end <= self.t + 1e-9) else None
        paid = None
        if service == "read":
            if step.content in self.shadow:
                served = serve_cycles("read", step.size, self.overhead_mult)
                if served < cpu:
                    paid = served
        elif ready_spec is not None:
            paid = self.readback_cost()
        if match is not None:
            self.pending.remove(match)
        if paid is not None:
            self._save(service, cpu, paid)
            cost = self.charge(paid)
            self.ready_count += 1
            self.wl_ready += 1
            self.hits += 1
            self.wl_hits += 1
        else:
            options = [("software", cpu)]
            if service in ("crc32", "sha256", "copy"):
                options.append(("reactive",
                                self.submit_cost()
                                + serve_cycles(service, step.size,
                                               self.overhead_mult)
                                + exec_cycles(service, step.size)
                                + self.readback_cost()))
            if match is not None and match.start is not None:
                options.append(("late", max(0.0, match.end - self.t)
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
               learn=True, lookahead=None, prime=0, prime_workloads=None):
    st = cls(overhead_mult=overhead_mult, theta=theta, learn=learn,
             lookahead=lookahead) if cls is Predictor \
        else cls(overhead_mult=overhead_mult)
    if prime and isinstance(st, Predictor):
        st.prime(prime_workloads if prime_workloads else workloads, prime)
        st.hist = []
    for rnd in range(rounds):
        for wl in workloads:
            st.begin_workload(wl)
            for step in wl.steps:
                ev = ObservableEvent(step.kind, step.symbol, t=st.t,
                                     service=step.service,
                                     content=step.content, size=step.size)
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
        "saved_by_kind": {k: round(v, 3) for k, v in sorted(st.saved.items())},
        "per_workload": st.per_workload,
    }


# --------------------------------------------------------------------------
# 6. Reporting
# --------------------------------------------------------------------------


def format_summary(rows, rounds):
    out = ["A2-1828 masked predictor / A2-1631 replay (HOST/MODEL, rounds=%d)"
           % rounds,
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
    ap.add_argument("--list", action="store_true", help="list the corpus")
    args = ap.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if args.list:
        for tool, cmd, cyc, prov in WINDOWS:
            print("%-10s %12d  %s  (%s)" % (tool, cyc, cmd, prov))
        return 0
    if args.sensitivity:
        print(run_sensitivity(build_corpus(), (0.5, 1.0, 2.0, 4.0)))
        return 0
    workloads = build_corpus()
    chosen = [STRATEGIES[k] for k in ORDER if args.strategy in ("all", k)]
    rows = []
    for cls in chosen:
        st = replay_one(cls, workloads, args.rounds,
                        overhead_mult=args.overhead_mult, theta=args.theta,
                        lookahead=args.lookahead, prime=args.prime)
        rows.append(summarize(st, workloads, args.rounds))
    if args.json:
        print(json.dumps({"version": VERSION, "rounds": args.rounds,
                          "theta": args.theta, "prime": args.prime,
                          "overhead_mult": args.overhead_mult,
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
