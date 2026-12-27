#!/usr/bin/env python3
"""a2gpmark -- HDK game-port timing marker host reference (gh#53).

HOST-only reference and analyzer for the Apple IIe game I/O timing-marker
proposal in docs/architecture/a2hdk-gameport-markers.md (GitHub issue #53,
"HDK game-port timing markers and optional GPIO SDK").

It does four deterministic things with no guest, emulator, socket or hardware:

  * audits the game-port signals and their conflicts (board, video, keyboard,
    paddles, strobe, existing source uses);
  * selects a non-conflicting marker plan (default AN0/AN1 on an Enhanced //e);
  * emits the exact 65C02 instruction bytes and timing for inline marker
    sites, including a wrapper window's calibrated cycle delta; and
  * parses MAME ``A2_PROFILE_MEM=io`` ``@R``/``@W`` traces to extract marker
    windows and strobe events.

No MMIO is ever performed and no guest/kernel bytes are produced by this
tool.  Run tests: ``python3 -I -B tools/test-a2gpmark.py``.
"""
from __future__ import annotations

import argparse
import bisect
import json
import os
import re
import sys
from dataclasses import dataclass
from typing import Any, Iterable, Optional

__all__ = [
    "A2GPError", "MarkerConflict", "TraceError",
    "BoardSpec", "MarkerSpec", "MarkerOp", "MarkerPlan",
    "BOARDS", "MARKERS", "INPUTS", "VIDEO_MODES", "CPU_HZ",
    "MARKER_STORE_CYCLES", "WRAPPER_ADDED_CYCLES",
    "get_board", "marker_op", "emit_wrapper", "window_timing", "GamePortModel",
    "select_marker_plan", "decode_gameport_access", "parse_mame_trace",
    "repo_audit", "render_plan_text", "render_trace_text",
    "PLAN_SCHEMA", "TRACE_SCHEMA", "AUDIT_SCHEMA",
]

PLAN_SCHEMA = "a2gpmark-plan/1"
TRACE_SCHEMA = "a2gpmark-trace/1"
AUDIT_SCHEMA = "a2gpmark-audit/1"

# MAME 0.285 -listxml apple2ee maincpu clock (emulator/mame/harness.lua).
CPU_HZ = 1_021_800
MARKER_STORE_CYCLES = 4          # STA absolute
MARKER_STORE_BYTES = 3
WRAPPER_ADDED_CYCLES = 2 * MARKER_STORE_CYCLES   # set store + clear store
WRAPPER_ADDED_BYTES = 2 * MARKER_STORE_BYTES
WRAPPER_EVENT_DELTA_OVERHEAD = MARKER_STORE_CYCLES

VIDEO_MODES = ("text", "hires", "dhgr")


class A2GPError(ValueError):
    """Invalid input or unsupported marker request (fail closed)."""


class MarkerConflict(A2GPError):
    """The requested marker conflicts with the board/video/firmware contract."""


class TraceError(A2GPError):
    """Malformed MAME trace event line."""


@dataclass(frozen=True)
class MarkerSpec:
    name: str
    index: int
    set_addr: int
    clear_addr: int
    pin: int
    idle_level: int = 0


@dataclass(frozen=True)
class BoardSpec:
    name: str
    title: str
    annunciators: bool
    strobe: bool
    an3_video_conflict: bool
    keyboard_modifiers: bool
    pb2_shift_mod: bool
    ioudis_switches: bool
    connector: str


MARKERS = {
    "AN0": MarkerSpec("AN0", 0, 0xC059, 0xC058, 15),
    "AN1": MarkerSpec("AN1", 1, 0xC05B, 0xC05A, 14),
    "AN2": MarkerSpec("AN2", 2, 0xC05D, 0xC05C, 13),
    "AN3": MarkerSpec("AN3", 3, 0xC05F, 0xC05E, 12),
}

# Game I/O connector: 16-pin internal DIP (pin numbers below) and, on IIe
# revisions/IIc/IIgs, a DE-9 subset that omits the annunciators and strobe.
# Pin map reviewed against MAME 0.285 src/devices/bus/a2gameio/gameio.cpp and
# the Apple IIe Technical Reference (see docs/references/INDEX.md).
INPUTS = {
    "PB0": {
        "alias": "SW0", "addr": 0xC061, "bit": 7, "pin": 2,
        "direction": "in", "active": "high",
        "note": "IIe: game button 0 OR Open-Apple; no pull-up when disconnected",
    },
    "PB1": {
        "alias": "SW1", "addr": 0xC062, "bit": 7, "pin": 3,
        "direction": "in", "active": "high",
        "note": "IIe: game button 1 OR Solid/Closed-Apple; no pull-up when disconnected",
    },
    "PB2": {
        "alias": "SW2", "addr": 0xC063, "bit": 7, "pin": 4,
        "direction": "in", "active": "high (game switch); active-low when IIe shift-key mod fitted",
        "note": "IIe shift-key mod/Pt. connects Shift to PB2 (1 at rest, 0 when Shift); "
                "pressing Shift and paddle button 2 together can short the PSU on a modded IIe",
    },
    "PDL0": {
        "alias": "PAD0", "addr": 0xC064, "bit": 7, "pin": 6,
        "direction": "in", "active": "high while NE558 one-shot runs",
        "note": "trigger at $C070; value is pulse width from 0-150K paddle",
    },
    "PDL1": {
        "alias": "PAD1", "addr": 0xC065, "bit": 7, "pin": 10,
        "direction": "in", "active": "high while NE558 one-shot runs",
        "note": "trigger at $C070; pin 10 on the 16-pin connector",
    },
    "PDL2": {
        "alias": "PAD2", "addr": 0xC066, "bit": 7, "pin": 7,
        "direction": "in", "active": "high while NE558 one-shot runs",
        "note": "trigger at $C070",
    },
    "PDL3": {
        "alias": "PAD3", "addr": 0xC067, "bit": 7, "pin": 11,
        "direction": "in", "active": "high while NE558 one-shot runs",
        "note": "trigger at $C070",
    },
    "STROBE": {
        "alias": "/STB", "addr": 0xC040, "bit": None, "pin": 5,
        "direction": "out", "active": "active-low narrow pulse on any access",
        "note": "not on IIc/IIgs; read data is the floating bus, STA preserves A/P",
    },
}

BOARDS = {
    "apple-iie": BoardSpec(
        "apple-iie", "Enhanced Apple //e (primary 65C02 target; Rev B video)",
        annunciators=True, strobe=True, an3_video_conflict=True,
        keyboard_modifiers=True, pb2_shift_mod=True, ioudis_switches=False,
        connector="internal 16-pin game I/O carries AN0-AN3 and /STB; "
                  "DE-9 subset omits annunciators and strobe",
    ),
    "apple-ii": BoardSpec(
        "apple-ii", "Apple II / II+ (NMOS; internal 16-pin game I/O)",
        annunciators=True, strobe=True, an3_video_conflict=False,
        keyboard_modifiers=False, pb2_shift_mod=False, ioudis_switches=False,
        connector="internal 16-pin DIP game I/O",
    ),
    "apple-iic": BoardSpec(
        "apple-iic", "Apple //c (external DE-9 subset; no game I/O annunciators)",
        annunciators=False, strobe=False, an3_video_conflict=False,
        keyboard_modifiers=True, pb2_shift_mod=False, ioudis_switches=True,
        connector="DE-9 subset (no annunciators or strobe); $C058-$C05F are "
                  "IOUDIS-gated mouse/VBL switches or reserved",
    ),
    "apple-iigs": BoardSpec(
        "apple-iigs", "Apple IIgs (out of primary scope; external DE-9 subset)",
        annunciators=False, strobe=False, an3_video_conflict=False,
        keyboard_modifiers=True, pb2_shift_mod=False, ioudis_switches=False,
        connector="DE-9 subset; $C068 STATE differs; no marker allocation "
                  "without a separate audit",
    ),
}

KNOWN_SYMBOL_ALIASES = {
    "SETAN3": ("AN3 set (DHGR off)", 0xC05F),
    "CLRAN3": ("AN3 clear (DHGR on)", 0xC05E),
    "AN3DHGR": ("AN3 clear (DHGR on)", 0xC05E),
    "AN3HGR": ("AN3 set (DHGR off)", 0xC05F),
    "CB_PB_OPEN": ("PB0 input", 0xC061),
    "CB_PB_CLOSED": ("PB1 input", 0xC062),
    "CB_PB_SHIFT": ("PB2 input", 0xC063),
    "RWBANK": ("RamWorks bank select (also paddle-trigger range)", 0xC073),
    "BANKSEL": ("RamWorks bank select (also paddle-trigger range)", 0xC073),
}

def _validate_board(board: str) -> BoardSpec:
    if not isinstance(board, str) or board not in BOARDS:
        raise A2GPError("unknown board %r (expected one of %s)" %
                        (board, ", ".join(sorted(BOARDS))))
    return BOARDS[board]


def _validate_video_mode(video_mode: str) -> str:
    if video_mode not in VIDEO_MODES:
        raise A2GPError("invalid video mode %r (expected one of %s)" %
                        (video_mode, ", ".join(VIDEO_MODES)))
    return video_mode


def _validate_marker(marker: str) -> str:
    name = marker.upper() if isinstance(marker, str) else marker
    if name == "STROBE":
        return name
    if name not in MARKERS:
        raise A2GPError("unknown marker %r (expected AN0..AN3 or STROBE)" % marker)
    return name


def get_board(name: str = "apple-iie") -> BoardSpec:
    return _validate_board(name)


@dataclass(frozen=True)
class MarkerOp:
    marker: str
    action: str
    address: int
    level: Optional[int]
    size: int
    cycles: int
    bytes: bytes
    asm: str
    preserves: tuple = ("A", "X", "Y", "SP", "P")
    clobbers: tuple = ()
    writes: tuple = ()

    @property
    def bytes_hex(self) -> str:
        return self.bytes.hex().upper()

    def to_dict(self) -> dict:
        return {
            "marker": self.marker,
            "action": self.action,
            "address": "$%04X" % self.address,
            "level": self.level,
            "size": self.size,
            "cycles": self.cycles,
            "bytes_hex": self.bytes_hex,
            "asm": self.asm,
            "preserves": list(self.preserves),
            "clobbers": list(self.clobbers),
            "writes": ["$%04X" % a for a in self.writes],
        }


def _check_marker_allowed(marker: str, board: BoardSpec, video_mode: str) -> None:
    if marker == "STROBE":
        if not board.strobe:
            raise MarkerConflict(
                "STROBE is not available on %s (%s)" % (board.name, board.connector))
        return
    if not board.annunciators:
        raise MarkerConflict(
            "%s is not available on %s (%s)" % (marker, board.name, board.connector))
    if marker == "AN3" and board.an3_video_conflict:
        raise MarkerConflict(
            "AN3 is reserved on %s: $C05E/$C05F also select DHGR on Rev B "
            "(AN3 low with 80COL+HIRES) and A2FPGA video may react; video_mode=%s"
            % (board.name, video_mode))


def marker_op(marker: str, action: str, board: str = "apple-iie",
              video_mode: str = "text") -> MarkerOp:
    """Emit the exact 65C02 inline instruction for one marker operation."""
    name = _validate_marker(marker)
    board_spec = _validate_board(board)
    _validate_video_mode(video_mode)
    _check_marker_allowed(name, board_spec, video_mode)

    if action == "toggle":
        raise A2GPError(
            "toggle is refused: $C058-$C05F have no readback (and reads act as "
            "writes in MAME); use an explicit set/clear pair")
    if action not in ("set", "clear", "pulse"):
        raise A2GPError("invalid marker action %r (expected set, clear or pulse)" % action)

    if name == "STROBE":
        if action != "pulse":
            raise A2GPError("STROBE only supports the 'pulse' action")
        addr = 0xC040
        return MarkerOp(
            marker="STROBE", action="pulse", address=addr, level=None,
            size=3, cycles=4, bytes=bytes((0x8D, addr & 0xFF, addr >> 8)),
            asm="sta $C040", writes=(addr,),
        )

    spec = MARKERS[name]
    if action == "set":
        addr, level = spec.set_addr, 1
    elif action == "clear":
        addr, level = spec.clear_addr, 0
    else:
        raise A2GPError("STROBE is the only pulse-only output; %s needs set/clear" % name)
    return MarkerOp(
        marker=name, action=action, address=addr, level=level,
        size=3, cycles=4, bytes=bytes((0x8D, addr & 0xFF, addr >> 8)),
        asm="sta $%04X" % addr, writes=(addr,),
    )


def emit_wrapper(marker: str = "AN0", board: str = "apple-iie",
                 video_mode: str = "text",
                 routine_cycles: Optional[int] = None) -> dict:
    """Emit the set/clear pair around a routine and its calibrated overhead."""
    name = _validate_marker(marker)
    if name == "STROBE":
        raise A2GPError("STROBE is a narrow pulse, not a level window; use a level AN marker")
    if routine_cycles is not None:
        if (isinstance(routine_cycles, bool) or not isinstance(routine_cycles, int)
                or routine_cycles < 0 or routine_cycles > 0xFFFFFFFF):
            raise A2GPError("routine_cycles must be a non-negative 32-bit integer")
    start = marker_op(name, "set", board, video_mode)
    end = marker_op(name, "clear", board, video_mode)
    raw = start.bytes + end.bytes
    result = {
        "schema": PLAN_SCHEMA,
        "marker": name,
        "board": board,
        "video_mode": video_mode,
        "ops": {"start": start.to_dict(), "end": end.to_dict()},
        "bytes_hex": raw.hex().upper(),
        "size": len(raw),
        "added_cpu_cycles": WRAPPER_ADDED_CYCLES,
        "level_width_overhead_cycles": WRAPPER_EVENT_DELTA_OVERHEAD,
        "calibration": {
            "marker_store_cycles": MARKER_STORE_CYCLES,
            "event_timestamp": "instruction-start totalcycles (@W/@R cycle field)",
            "routine_cycles_formula": "event_delta_cycles - %d" % MARKER_STORE_CYCLES,
        },
        "preserves": list(start.preserves),
        "clobbers": list(start.clobbers),
    }
    if routine_cycles is not None:
        result["routine_cycles"] = routine_cycles
        result["expected_event_delta_cycles"] = routine_cycles + WRAPPER_EVENT_DELTA_OVERHEAD
        result["expected_level_high_cycles"] = routine_cycles + MARKER_STORE_CYCLES
        result["expected_total_cpu_cycles"] = routine_cycles + WRAPPER_ADDED_CYCLES
        result["calibrated_routine_cycles"] = routine_cycles
    return result


def window_timing(routine_cycles: int, irq_cycles: int = 0,
                  marker: str = "AN0", board: str = "apple-iie",
                  video_mode: str = "text") -> dict:
    """Model a marked routine's widths, including optional IRQ cycles inside."""
    wrapper = emit_wrapper(marker, board, video_mode, routine_cycles)
    if (isinstance(irq_cycles, bool) or not isinstance(irq_cycles, int)
            or irq_cycles < 0 or irq_cycles > 0xFFFFFFFF):
        raise A2GPError("irq_cycles must be a non-negative 32-bit integer")
    high = routine_cycles + MARKER_STORE_CYCLES + irq_cycles
    return {
        "schema": PLAN_SCHEMA,
        "marker": wrapper["marker"],
        "routine_cycles": routine_cycles,
        "irq_cycles_within_window": irq_cycles,
        "expected_level_high_cycles": high,
        "expected_event_delta_cycles": high,
        "calibrated_routine_cycles": high - MARKER_STORE_CYCLES - irq_cycles,
        "expected_total_cpu_cycles": routine_cycles + WRAPPER_ADDED_CYCLES + irq_cycles,
        "note": "IRQ cycles between set and clear extend the level window; "
                "count them (or mask IRQs) before calibrating",
    }


@dataclass(frozen=True)
class MarkerPlan:
    data: dict

    def to_dict(self) -> dict:
        return self.data


def select_marker_plan(board: str = "apple-iie", video_mode: str = "text",
                       marker: str = "AN0", shift_mod: bool = False) -> MarkerPlan:
    """Select a non-conflicting marker pair and document ownership/wiring."""
    board_spec = _validate_board(board)
    _validate_video_mode(video_mode)
    name = _validate_marker(marker)
    if shift_mod and not board_spec.pb2_shift_mod:
        raise A2GPError("shift_mod is not applicable on board %s" % board_spec.name)
    _check_marker_allowed(name, board_spec, video_mode)
    if name == "STROBE":
        raise A2GPError(
            "STROBE is a narrow pulse, not a level window; use a level AN marker")
    wrapper = emit_wrapper(name, board, video_mode)

    safe = []
    for candidate in ("AN0", "AN1", "AN2", "AN3"):
        try:
            _check_marker_allowed(candidate, board_spec, video_mode)
        except MarkerConflict:
            continue
        safe.append(candidate)
    pair = [name]
    for candidate in safe:
        if candidate != name and len(pair) < 2:
            pair.append(candidate)

    rejected = []
    for candidate in ("AN0", "AN1", "AN2", "AN3"):
        try:
            _check_marker_allowed(candidate, board_spec, video_mode)
        except MarkerConflict as exc:
            rejected.append({"marker": candidate, "reason": str(exc)})
    for candidate in ("STROBE",):
        try:
            _check_marker_allowed(candidate, board_spec, video_mode)
            rejected.append({
                "marker": candidate,
                "reason": "narrow pulse (active-low) with no level; useful as an "
                          "event strobe at 2 MHz sampling but not as a level window",
            })
        except MarkerConflict as exc:
            rejected.append({"marker": candidate, "reason": str(exc)})

    plan = {
        "schema": PLAN_SCHEMA,
        "board": board_spec.name,
        "board_title": board_spec.title,
        "video_mode": video_mode,
        "shift_mod": bool(shift_mod),
        "selected_marker": name,
        "selected_pair": pair,
        "known_routine": {
            "name": "SCH_SWITCH",
            "suggested_use": "wrap the context switch (sched.s) with the level "
                             "window; AN1 remains available as a second channel",
        },
        "window": wrapper,
        "overhead": {
            "set_bytes": MARKER_STORE_BYTES,
            "set_cycles": MARKER_STORE_CYCLES,
            "clear_bytes": MARKER_STORE_BYTES,
            "clear_cycles": MARKER_STORE_CYCLES,
            "wrapper_bytes": WRAPPER_ADDED_BYTES,
            "wrapper_cycles": WRAPPER_ADDED_CYCLES,
            "event_delta_overhead_cycles": WRAPPER_EVENT_DELTA_OVERHEAD,
        },
        "ownership": {
            "reset_state": "AN0-AN3 off/low after reset",
            "readback": "none: $C058-$C05F are write-style softswitches; MAME "
                        "also changes state on a read, so never read back",
            "owner": "reserve the chosen line statically for one trace role",
            "restore": "clear low at every routine exit and on abort/panic paths",
            "preserves": ["A", "X", "Y", "SP", "P"],
            "forbidden": [
                "RMW instructions (INC/DEC/ASL/ROL) on softswitches (65C02 writes twice)",
                "readback of $C058-$C05F to recover the current marker level",
                "sharing AN3 with DHGR/video",
                "PB2/Shift simultaneous with game button 2 on a shift-mod IIe (PSU short risk)",
                "using $C073 as a paddle trigger (it is the RamWorks bank select)",
            ],
        },
        "wiring": {
            "logic_level": "5V TTL output; use a 5V->3.3V buffer (e.g. 74LVC245/"
                           "74AHCT125) and common ground before a 3.3V analyzer, "
                           "Pico or Pi input",
            "connector": board_spec.connector,
            "analyzer": "Zeroplus LAP-C 16032 (32K samples/ch): 2 MHz sampling "
                        "resolves ~1 cycle over ~16 ms; 200 kHz gives ~160 ms but "
                        "can miss a ~1 us strobe pulse; trigger on the marker edge",
            "physical_plan": "owner-authorized bench only: verify reset-low, wire "
                             "GND + AN0 to the analyzer, run a marker build of the "
                             "chosen routine, compare level width to the MAME trace",
        },
        "rejected": rejected,
    }
    return MarkerPlan(plan)


# ---------------------------------------------------------------------------
# MAME trace parsing


@dataclass(frozen=True)
class TraceEffect:
    signal: str
    kind: str                    # "marker" | "strobe"
    level: Optional[int] = None


def decode_gameport_access(board: str, addr: int, write: bool,
                           data: int = 0) -> list:
    """Return game-port effects of one MMIO access (MAME 0.285 apple2e semantics).

    The caller supplies the full 16-bit address.  On II/II+/IIe any access to
    $C058-$C05F changes the addressed annunciator level; $C040 pulses /STB on
    any access.  On IIc/IIgs those ranges are not marker outputs.
    """
    spec = _validate_board(board)
    effects = []
    if not 0 <= addr <= 0xFFFF:
        raise A2GPError("address out of range: %r" % addr)
    if 0xC058 <= addr <= 0xC05F and spec.annunciators:
        idx = (addr - 0xC058) // 2
        level = 1 if (addr - 0xC058) & 1 else 0
        effects.append(TraceEffect("AN%d" % idx, "marker", level))
    elif addr == 0xC040 and spec.strobe:
        effects.append(TraceEffect("STROBE", "strobe"))
    return effects


@dataclass(frozen=True)
class MarkerEvent:
    cycle: int
    addr: int
    write: bool
    data: int
    effect: TraceEffect


_EVENT_RE = re.compile(r"^@([RW])\s+(\d+)\s+([0-9A-Fa-f]+)\s+([0-9A-Fa-f]+)\s*$")
_INSTR_RE = re.compile(r"^(\d+)\|")


def _validate_signals(signals: Optional[Iterable[str]], board: BoardSpec) -> list:
    if signals is None:
        names = [m for m in ("AN0", "AN1", "AN2", "AN3") if board.annunciators]
        if board.strobe:
            names.append("STROBE")
        if not names:
            raise A2GPError("board %s has no game-port marker signals" % board.name)
        return names
    if isinstance(signals, str):
        raise A2GPError("signals must be a sequence, not a string")
    names = []
    for raw in signals:
        if not isinstance(raw, str):
            raise A2GPError("invalid signal %r" % (raw,))
        name = raw.upper()
        if name not in MARKERS and name != "STROBE":
            raise A2GPError("unknown signal %r" % raw)
        if name == "STROBE":
            if not board.strobe:
                raise A2GPError("signal STROBE is unavailable on board %s" % board.name)
        elif not board.annunciators:
            raise A2GPError("signal %s is unavailable on board %s" % (name, board.name))
        if name not in names:
            names.append(name)
    if not names:
        raise A2GPError("at least one signal is required")
    return names


def parse_mame_trace(path: str, board: str = "apple-iie",
                     signals: Optional[Iterable[str]] = None) -> dict:
    """Stream a MAME A2_PROFILE_MEM=io trace and summarize marker windows."""
    spec = _validate_board(board)
    wanted = _validate_signals(signals, spec)
    wanted_set = set(wanted)

    windows: dict = {}
    strobe_cycles: dict = {}
    levels = {}
    open_cycle = {}
    unmatched_clears = {name: 0 for name in wanted}
    redundant_sets = {name: 0 for name in wanted}
    transitions = {name: 0 for name in wanted}
    for name in wanted:
        windows[name] = []
        if name == "STROBE":
            strobe_cycles[name] = []
        else:
            levels[name] = 0
            open_cycle[name] = None

    irq_cycles = []
    pending_irq = False
    events_seen = 0
    try:
        fh = open(path, "r", encoding="utf-8", errors="replace")
    except OSError as exc:
        raise A2GPError("cannot read trace %s: %s" % (path, exc)) from exc

    with fh:
        for lineno, raw in enumerate(fh, 1):
            line = raw.strip()
            if not line:
                continue
            if "interrupted at" in line:
                pending_irq = True
                continue
            m = _INSTR_RE.match(line)
            if m:
                if pending_irq:
                    irq_cycles.append(int(m.group(1)))
                    pending_irq = False
                continue
            if not line.startswith("@"):
                continue
            if line.startswith("@S"):
                continue
            m = _EVENT_RE.match(line)
            if not m:
                raise TraceError("malformed trace event at %s:%d: %s" %
                                 (path, lineno, line[:80]))
            write = m.group(1) == "W"
            cycle = int(m.group(2))
            addr = int(m.group(3), 16)
            data = int(m.group(4), 16) & 0xFF
            effects = decode_gameport_access(spec.name, addr, write, data)
            if not effects:
                continue
            events_seen += 1
            for effect in effects:
                name = effect.signal
                if name not in wanted_set:
                    continue
                if effect.kind == "strobe":
                    strobe_cycles[name].append(cycle)
                    transitions[name] += 1
                    continue
                level = effect.level
                if level == 1:
                    if levels[name] == 1:
                        redundant_sets[name] += 1
                    else:
                        levels[name] = 1
                        open_cycle[name] = cycle
                else:
                    if levels[name] == 0:
                        unmatched_clears[name] += 1
                    else:
                        start = open_cycle[name]
                        levels[name] = 0
                        open_cycle[name] = None
                        raw_cycles = cycle - start
                        irq_count = (bisect.bisect_right(irq_cycles, cycle)
                                     - bisect.bisect_right(irq_cycles, start))
                        windows[name].append({
                            "start_cycle": start,
                            "end_cycle": cycle,
                            "raw_cycles": raw_cycles,
                            "calibrated_cycles": raw_cycles - MARKER_STORE_CYCLES,
                            "irq_count": irq_count,
                        })
                transitions[name] += 1

    per_signal = {}
    for name in wanted:
        if name == "STROBE":
            cycles = strobe_cycles[name]
            per_signal[name] = {
                "kind": "pulse",
                "pulses": len(cycles),
                "cycles": cycles,
            }
            continue
        wins = windows[name]
        raws = sorted(w["raw_cycles"] for w in wins)
        cal = sorted(w["calibrated_cycles"] for w in wins)
        per_signal[name] = {
            "kind": "level",
            "transitions": transitions[name],
            "window_count": len(wins),
            "unmatched_clears": unmatched_clears[name],
            "redundant_sets": redundant_sets[name],
            "open_at_end": levels[name] == 1,
            "total_raw_cycles": sum(raws),
            "total_calibrated_cycles": sum(cal),
            "raw_min_cycles": raws[0] if raws else None,
            "raw_max_cycles": raws[-1] if raws else None,
            "calibrated_min_cycles": cal[0] if cal else None,
            "calibrated_max_cycles": cal[-1] if cal else None,
            "windows": wins,
        }

    return {
        "schema": TRACE_SCHEMA,
        "board": spec.name,
        "signals": wanted,
        "cpu_clock_hz": CPU_HZ,
        "gameport_events_seen": events_seen,
        "irq_annotations": len(irq_cycles),
        "calibration": {
            "marker_store_cycles": MARKER_STORE_CYCLES,
            "event_timestamp": "instruction-start totalcycles (@W/@R cycle field)",
            "routine_cycles_formula": "raw_cycles - %d" % MARKER_STORE_CYCLES,
        },
        "per_signal": per_signal,
    }


def render_plan_text(plan: dict) -> str:
    w = plan["window"]
    lines = [
        "a2gpmark plan: board=%s video_mode=%s selected=%s pair=%s" % (
            plan["board"], plan["video_mode"], plan["selected_marker"],
            ",".join(plan["selected_pair"])),
        "  window: %s (%s) -> %s (%s)" % (
            w["ops"]["start"]["asm"], w["ops"]["start"]["bytes_hex"],
            w["ops"]["end"]["asm"], w["ops"]["end"]["bytes_hex"]),
        "  overhead: %d B, +%d cycles total, event-delta overhead %d cycles" % (
            w["size"], w["added_cpu_cycles"], w["level_width_overhead_cycles"]),
        "  preserves: %s" % ", ".join(w["preserves"]),
        "  routine: %s (%s)" % (plan["known_routine"]["name"],
                                plan["known_routine"]["suggested_use"]),
    ]
    for item in plan["rejected"]:
        lines.append("  rejected %s: %s" % (item["marker"], item["reason"]))
    return "\n".join(lines)


def render_trace_text(report: dict) -> str:
    lines = [
        "a2gpmark trace: board=%s events=%d irq_annotations=%d calibration=-%d" % (
            report["board"], report["gameport_events_seen"],
            report["irq_annotations"], report["calibration"]["marker_store_cycles"]),
    ]
    for name in report["signals"]:
        info = report["per_signal"][name]
        if info["kind"] == "pulse":
            lines.append("  %s: %d pulse(s)" % (name, info["pulses"]))
            for cycle in info["cycles"][:20]:
                lines.append("    pulse @%d" % cycle)
        else:
            lines.append(
                "  %s: %d window(s), raw %s..%s, calibrated %s..%s, "
                "unmatched_clears=%d redundant_sets=%d open_at_end=%s" % (
                    name, info["window_count"], info["raw_min_cycles"],
                    info["raw_max_cycles"], info["calibrated_min_cycles"],
                    info["calibrated_max_cycles"], info["unmatched_clears"],
                    info["redundant_sets"], info["open_at_end"]))
            for win in info["windows"][:20]:
                lines.append(
                    "    %d..%d raw=%d calibrated=%d irq=%d" % (
                        win["start_cycle"], win["end_cycle"], win["raw_cycles"],
                        win["calibrated_cycles"], win["irq_count"]))
    return "\n".join(lines)


def render_wrapper_asm(wrapper: dict, syntax: str = "asm") -> str:
    start = wrapper["ops"]["start"]
    end = wrapper["ops"]["end"]
    marker = wrapper["marker"]
    lines = []
    if syntax == "merlin":
        lines.append("        DO TRACE_MARKS")
        lines.append("        %s   ; %s high: 3 B, 4 cyc; A/X/Y/SP/P unchanged"
                     % (start["asm"], marker))
        lines.append("        FIN")
        lines.append("; ... marked routine ...")
        lines.append("        DO TRACE_MARKS")
        lines.append("        %s   ; %s low: 3 B, 4 cyc; A/X/Y/SP/P unchanged"
                     % (end["asm"], marker))
        lines.append("        FIN")
    elif syntax == "ca65":
        lines.append(".ifdef TRACE_MARKS")
        lines.append("        %s   ; %s high: 3 B, 4 cyc; A/X/Y/SP/P unchanged"
                     % (start["asm"], marker))
        lines.append(".endif")
        lines.append("; ... marked routine ...")
        lines.append(".ifdef TRACE_MARKS")
        lines.append("        %s   ; %s low: 3 B, 4 cyc; A/X/Y/SP/P unchanged"
                     % (end["asm"], marker))
        lines.append(".endif")
    else:
        lines.append("%s        ; %s high: 3 B, 4 cyc; preserves A/X/Y/SP/P" %
                     (start["asm"], marker))
        lines.append("; ... marked routine ...")
        lines.append("%s        ; %s low: 3 B, 4 cyc; preserves A/X/Y/SP/P" %
                     (end["asm"], marker))
    return "\n".join(lines)


class GamePortModel:
    """Small deterministic state model for marker ownership/restoration.

    Tracks the four annunciator levels and strobe pulses from MMIO accesses,
    as MAME 0.285's ``apple2e`` driver decodes them.  Reads are treated as
    accesses to $C058-$C05F too (the hardware/MAME write-style decode); the
    model never offers a readback of marker state.
    """

    def __init__(self, board: str = "apple-iie", video_mode: str = "text"):
        self.board_spec = _validate_board(board)
        self.video_mode = _validate_video_mode(video_mode)
        self.levels = {
            name: spec.idle_level for name, spec in MARKERS.items()
            if self.board_spec.annunciators
        }
        self.owners = {}
        self.events = []
        self.strobe_events = []

    def reserve(self, marker: str, owner: str) -> MarkerOp:
        """Assign one marker line to a named owner or fail closed."""
        if not isinstance(owner, str) or not owner.strip():
            raise A2GPError("owner must be a non-empty string")
        name = _validate_marker(marker)
        if name == "STROBE":
            _check_marker_allowed(name, self.board_spec, self.video_mode)
            if name in self.owners and self.owners[name] != owner:
                raise MarkerConflict(
                    "%s already owned by %r" % (name, self.owners[name]))
            self.owners[name] = owner
            return marker_op(name, "pulse", self.board_spec.name, self.video_mode)
        _check_marker_allowed(name, self.board_spec, self.video_mode)
        if name in self.owners and self.owners[name] != owner:
            raise MarkerConflict(
                "%s already owned by %r" % (name, self.owners[name]))
        self.owners[name] = owner
        op = marker_op(name, "clear", self.board_spec.name, self.video_mode)
        # A fresh owner starts from the reset-low state.
        if self.levels.get(name, 0) != 0:
            self.access(op.address, True, 0, 0)
        return op

    def access(self, addr: int, write: bool, cycle: int = 0, data: int = 0) -> list:
        if (isinstance(cycle, bool) or not isinstance(cycle, int)
                or cycle < 0):
            raise A2GPError("cycle must be a non-negative integer")
        if isinstance(data, bool) or not isinstance(data, int) or not 0 <= data <= 0xFF:
            raise A2GPError("data must be a byte")
        effects = decode_gameport_access(self.board_spec.name, addr, write, data)
        for effect in effects:
            if effect.kind == "marker" and effect.signal in self.levels:
                self.levels[effect.signal] = effect.level
                self.events.append({
                    "cycle": cycle,
                    "addr": "$%04X" % addr,
                    "write": bool(write),
                    "signal": effect.signal,
                    "level": effect.level,
                })
            elif effect.kind == "strobe":
                self.strobe_events.append(cycle)
                self.events.append({
                    "cycle": cycle,
                    "addr": "$%04X" % addr,
                    "write": bool(write),
                    "signal": "STROBE",
                    "pulse": True,
                })
        return effects

    def apply(self, op: MarkerOp, cycle: int = 0) -> list:
        if not isinstance(op, MarkerOp):
            raise A2GPError("expected a MarkerOp")
        if op.address not in (0xC040,) and op.marker not in self.levels:
            raise MarkerConflict("marker %s unavailable on %s" %
                                 (op.marker, self.board_spec.name))
        return self.access(op.address, True, cycle, 0)

    def restore_all(self, cycle: int = 0) -> list:
        """Clear every high marker line to its reset/idle low state."""
        ops = []
        for name in sorted(self.levels):
            if self.levels[name] == 1:
                op = marker_op(name, "clear", self.board_spec.name, self.video_mode)
                self.apply(op, cycle)
                ops.append(op)
        return ops

    @property
    def high_markers(self) -> list:
        return sorted(name for name, level in self.levels.items() if level)


# ---------------------------------------------------------------------------
# Existing-source audit


_AUDIT_EXCLUDE_DIRS = {
    ".git", "build", "docs", "tests", "third_party", "toolchains", "worktrees",
    "tools", "scripts", "roms", "benchmarks", "coordination", "node_modules",
    "__pycache__", "target", ".cargo-target", "vendor",
}
_AUDIT_EXTS = {".s", ".asm", ".inc", ".h", ".c", ".lua", ".py", ".go"}
_HEX_ADDR_RE = re.compile(r"(?:\$|0[xX])([0-9A-Fa-f]{2,4})\b")
_ALIAS_RE = re.compile(r"\b(" + "|".join(sorted(KNOWN_SYMBOL_ALIASES)) + r")\b")


def _classify_address(addr: int) -> Optional[tuple]:
    if 0xC058 <= addr <= 0xC05F:
        idx = (addr - 0xC058) // 2
        on = bool((addr - 0xC058) & 1)
        return ("AN%d" % idx, "marker-output",
                "AN%d %s" % (idx, "on/set" if on else "off/clear"))
    if 0xC061 <= addr <= 0xC063:
        return ("PB%d" % (addr - 0xC061), "input", "PB%d input" % (addr - 0xC061))
    if 0xC064 <= addr <= 0xC067:
        return ("PDL%d" % (addr - 0xC064), "input", "paddle input")
    if addr == 0xC073:
        return ("RAMWORKS_BANK", "trigger",
                "paddle trigger range alias / RamWorks bank select")
    if 0xC070 <= addr <= 0xC07F:
        return ("PDL_TRIGGER", "trigger", "paddle trigger")
    if addr == 0xC040:
        return ("STROBE", "pulse-output", "utility strobe")
    return None


def repo_audit(root: str) -> list:
    """Return deterministic findings for watched game-port addresses/labels."""
    findings = []
    if not os.path.isdir(root):
        raise A2GPError("audit root is not a directory: %s" % root)
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in _AUDIT_EXCLUDE_DIRS)
        for fname in sorted(filenames):
            ext = os.path.splitext(fname)[1].lower()
            if ext not in _AUDIT_EXTS:
                continue
            path = os.path.join(dirpath, fname)
            rel = os.path.relpath(path, root)
            try:
                with open(path, "r", encoding="utf-8", errors="replace") as fh:
                    for lineno, line in enumerate(fh, 1):
                        seen = set()
                        for m in _HEX_ADDR_RE.finditer(line):
                            addr = int(m.group(1), 16)
                            info = _classify_address(addr)
                            if not info:
                                continue
                            token = m.group(0)
                            key = (token, info[0])
                            if key in seen:
                                continue
                            seen.add(key)
                            findings.append({
                                "path": rel,
                                "line": lineno,
                                "token": token,
                                "signal": info[0],
                                "kind": info[1],
                                "detail": info[2],
                            })
                        for m in _ALIAS_RE.finditer(line):
                            token = m.group(1)
                            detail, addr = KNOWN_SYMBOL_ALIASES[token]
                            info = _classify_address(addr)
                            if not info:
                                continue
                            key = (token, info[0])
                            if key in seen:
                                continue
                            seen.add(key)
                            findings.append({
                                "path": rel,
                                "line": lineno,
                                "token": token,
                                "signal": info[0],
                                "kind": info[1],
                                "detail": detail,
                            })
            except OSError as exc:
                raise A2GPError("cannot read %s: %s" % (path, exc)) from exc
    findings.sort(key=lambda x: (x["path"], x["line"], x["token"], x["signal"]))
    return findings


def audit_report(board: str = "apple-iie", repo: Optional[str] = None) -> dict:
    spec = _validate_board(board)
    report = {
        "schema": AUDIT_SCHEMA,
        "board": spec.name,
        "board_title": spec.title,
        "connector": spec.connector,
        "markers": {
            name: {
                "set_addr": "$%04X" % m.set_addr,
                "clear_addr": "$%04X" % m.clear_addr,
                "pin": m.pin,
                "idle_level": m.idle_level,
            }
            for name, m in sorted(MARKERS.items())
        },
        "inputs": {name: dict(info) for name, info in sorted(INPUTS.items())},
        "video_modes": list(VIDEO_MODES),
        "cpu_clock_hz": CPU_HZ,
    }
    if repo is not None:
        findings = repo_audit(repo)
        report["repo"] = os.path.abspath(repo)
        report["findings"] = findings
        report["finding_count"] = len(findings)
    return report


# ---------------------------------------------------------------------------
# CLI


def _cmd_audit(args) -> int:
    report = audit_report(args.board, args.repo)
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print("a2gpmark audit: board=%s connector=%s" %
              (report["board"], report["connector"]))
        for name in sorted(report["markers"]):
            m = report["markers"][name]
            print("  %s: set=%s clear=%s pin=%d idle=%d" % (
                name, m["set_addr"], m["clear_addr"], m["pin"], m["idle_level"]))
        for name in sorted(report["inputs"]):
            info = report["inputs"][name]
            bit = "bit %d " % info["bit"] if info["bit"] is not None else ""
            print("  %s ($%04X %spin %d): %s" % (
                name, info["addr"], bit, info["pin"], info["note"]))
        if args.repo is not None:
            print("  repo findings: %d in %s" %
                  (report["finding_count"], report["repo"]))
            for item in report.get("findings", []):
                print("    %s:%d %s -> %s (%s)" % (
                    item["path"], item["line"], item["token"], item["signal"],
                    item["detail"]))
    return 0


def _cmd_plan(args) -> int:
    plan = select_marker_plan(args.board, args.video_mode, args.marker,
                              args.shift_mod).to_dict()
    if args.json:
        print(json.dumps(plan, indent=2, sort_keys=True))
    else:
        print(render_plan_text(plan))
    return 0


def _cmd_emit(args) -> int:
    if args.op == "wrapper":
        wrapper = emit_wrapper(args.marker, args.board, args.video_mode,
                               args.routine_cycles)
        if args.json:
            print(json.dumps(wrapper, indent=2, sort_keys=True))
        else:
            print(render_wrapper_asm(wrapper, args.syntax))
            print("; %d B, +%d CPU cycles; event delta = routine + %d cycles" % (
                wrapper["size"], wrapper["added_cpu_cycles"],
                wrapper["level_width_overhead_cycles"]))
            if args.routine_cycles is not None:
                print("; routine=%d -> expected level high=%d, total=%d cycles" % (
                    args.routine_cycles, wrapper["expected_level_high_cycles"],
                    wrapper["expected_total_cpu_cycles"]))
        return 0
    op = marker_op(args.marker, args.op, args.board, args.video_mode)
    if args.json:
        print(json.dumps(op.to_dict(), indent=2, sort_keys=True))
    else:
        print("%s        ; %s %s: %d B, %d cycles; preserves A/X/Y/SP/P" % (
            op.asm, op.marker, op.action, op.size, op.cycles))
    return 0


def _cmd_trace(args) -> int:
    signals = None
    if args.signals is not None:
        signals = [s.strip() for s in args.signals.split(",") if s.strip()]
    report = parse_mame_trace(args.trace, args.board, signals)
    if args.json:
        print(json.dumps(report, indent=2, sort_keys=True))
    else:
        print(render_trace_text(report))
    return 0


def _build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="a2gpmark.py",
        description="HDK game-port timing marker host reference (gh#53)",
    )
    sub = p.add_subparsers(dest="command", required=True)

    pa = sub.add_parser("audit", help="show signal/board audit and repo source uses")
    pa.add_argument("--board", default="apple-iie")
    pa.add_argument("--repo", default=None, help="scan source tree for game-port addresses")
    pa.add_argument("--json", action="store_true")
    pa.set_defaults(func=_cmd_audit)

    pp = sub.add_parser("plan", help="select a non-conflicting marker pair")
    pp.add_argument("--board", default="apple-iie")
    pp.add_argument("--video-mode", default="text", choices=VIDEO_MODES)
    pp.add_argument("--marker", default="AN0")
    pp.add_argument("--shift-mod", action="store_true")
    pp.add_argument("--json", action="store_true")
    pp.set_defaults(func=_cmd_plan)

    pe = sub.add_parser("emit", help="emit marker instruction bytes/timing")
    pe.add_argument("--marker", required=True)
    pe.add_argument("--op", required=True, choices=("set", "clear", "pulse", "wrapper"))
    pe.add_argument("--board", default="apple-iie")
    pe.add_argument("--video-mode", default="text", choices=VIDEO_MODES)
    pe.add_argument("--routine-cycles", type=int, default=None)
    pe.add_argument("--syntax", default="asm", choices=("asm", "merlin", "ca65"))
    pe.add_argument("--json", action="store_true")
    pe.set_defaults(func=_cmd_emit)

    pt = sub.add_parser("trace", help="parse a MAME A2_PROFILE_MEM=io trace")
    pt.add_argument("trace")
    pt.add_argument("--board", default="apple-iie")
    pt.add_argument("--signals", default=None,
                    help="comma-separated subset: AN0..AN3,STROBE")
    pt.add_argument("--json", action="store_true")
    pt.set_defaults(func=_cmd_trace)
    return p


def main(argv: Optional[list] = None) -> int:
    parser = _build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except A2GPError as exc:
        print("a2gpmark: %s" % exc, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
