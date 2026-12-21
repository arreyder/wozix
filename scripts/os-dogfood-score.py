#!/usr/bin/env python3
"""A2-1928 — score a 4-Pillar Wozix OS dogfood run (HOST, 0 boots).

Reads the harness result.json (mark windows + cpu_clock) and the guest
files extracted by scripts/test-os-dogfood.sh, then prints the executive
scoreboard and the per-command latency table.  ``--strict`` exits nonzero
on any FAIL/SLOW/UNRUN and on any XFAIL row whose issue was not explicitly
allowed with ``--allow-xfail ISSUE`` (repeatable), so the same script works
as a live diagnostic (non-strict always exits 0 but still records every
FAIL/XFAIL verdict in the scoreboard) and as a release gate.

A2-1945 F2: Pillar 4 budgets gate the guest's own ``time -p real`` -- the
true command latency.  The mark window is reported as an EMU diagnostic:
it also carries the harness wrapper (the /bin/time binary load, mkmark,
the shell line), which is why A2-1928 saw a ~9 s window-minus-real gap on
every command.  W15 (``time -p true``, marks 31/32) prices that wrapper in
the same boot; ``est_cmd`` = window - wrapper is the second estimate.

A2-1980: three A2-1928 checks were unsatisfiable as written (``rgrep yes``
searched for text absent from its fixture; ``stderr-null`` expected rc=0
from a command whose whole point is a failing exit; ``strings hello``
scanned a binary containing no "hello").  The gate commands moved with the
fix (``scripts/os-dogfood-tools.msh``); ``--replay-fixed`` re-judges those
checks against a retained pre-fix extract by host-replaying the fixed
commands (0 MAME boots).

A2-2179: Pillar 4 workloads use the shared three-value contract file
``scripts/perf-contracts.json``.  Every gated workload records an
aspirational objective, the last independently qualified measured
baseline, and an enforced regression ceiling derived from the baseline
plus a bounded tolerance (shipped table: 0 < tolerance <= 10%, the maximum
any contract uses; the schema absolute bound remains 25%).  A known XFAIL
hook may only excuse a measurement between the objective and the qualified
baseline; deterioration past that baseline is always a hard FAIL.  The
``--ratchet`` helper only moves a baseline/ceiling down after a qualified
improvement and requires the explicit ``--ratchet-apply`` flag to write.
Required checks never treat SKIP as PASS.

A2-2343: contracts may carry ``recorded_utc`` (ISO-8601 `...Z`) and
``recorded_sha`` (40-hex commit at qualification) provenance.  The
validator rejects malformed values; ``baseline_freshness_warnings``
flags missing/stale/drifted provenance (age beyond the document's
``max_baseline_age_days``, default 180, or a sha that no longer matches
the supplied head sha).  ``--check-contracts`` prints freshness warnings
and ``--require-fresh-baselines`` turns them into a failure.
``--ratchet --ratchet-apply`` stamps fresh provenance on the ratcheted
contract.

A2-2431 hardening: optional provenance must be a complete
``recorded_utc``/``recorded_sha`` pair when present; an in-process
``ratchet_contract(..., apply=True)`` without a fresh pair clears stale
provenance instead of carrying it across the new baseline; a missing or
blank XFAIL issue is never excused by ``--allow-xfail``; and non-finite,
negative or non-numeric guest real values are always FAIL (never PASS or
XFAIL), with malformed latency lines parsed positionally as None.

A2-2448: adds HOST dogfood coverage for the A2-2440 command-option gaps
(rgrep -i/-v/-n/-c, cut -f/-b, tr -d/-s/-c/-t, head/tail -n/-c/default,
tar -tvf/-xf -C, stat -c %n/%F, du -sk) and pins every required invocation
in DOGFOOD_OPTION_COVERAGE so legacy_self_test fails if a dogfood command
form disappears.

A2-2468 hardening: ``time -p`` stderr is aligned as fixed real/user/sys
records by field name so a missing/malformed middle timing line cannot
shift later workloads onto another command's latency; ambiguous record
structure fails all Pillar 4 rows closed. Strict ASCII provenance digits
and numeric timing tokens are enforced (no Unicode digits/underscores).

  scripts/os-dogfood-score.py --run DIR --extract DIR --out DIR [--strict]
      [--allow-xfail ISSUE ...]
  scripts/os-dogfood-score.py --run DIR --extract DIR --out DIR --replay-fixed
  scripts/os-dogfood-score.py --self-test
  scripts/os-dogfood-score.py --check-contracts [--contracts FILE]
  scripts/os-dogfood-score.py --ratchet NAME --measured VALUE --qualified \
      [--ratchet-apply] [--contracts FILE]
"""
import argparse
import copy
import json
import math
import os
import re
import sys
from datetime import datetime, timezone
from decimal import Decimal, InvalidOperation, ROUND_CEILING
from pathlib import Path

# Pillar 1 rc expectations: zero / nonzero (a bare for/if argument kills msh
# scripts, so all labels avoid reserved words -- A2-1928 F1).
P1_ZERO = {
    'cp', 'readdir', 'dot', 'dotdot', 'mv-same', 'mv-cross', 'moved-stat',
    'open-before-unlink', 'unlink', 'rmdir-empty', 'chmod', 'stat', 'lsl',
    'lstat one.copy', 'lstat one.txt', 'lstat sub', 'openread one.copy',
    'openread one.txt',
}
P1_NONZERO = {
    'open-after-unlink', 'rmdir-nonempty', 'enoent', 'eisdir', 'enotdir',
    # A2-1969 F7: cat refuses directory operands with EISDIR.
    'openread sub',
}
P2_CHECKS = {
    # A2-1980: 'stderr-null' moved out -- it needs rc=1 + survival, below.
    'quote', 'arith', 'var', 'loop', 'glob', 'wc',
    'head', 'tail', 'sort', 'grep', 'cmp', 'pipe', 'catbig', 'sort2',
    'comm', 'cut', 'tr', 'tar-cf', 'tar-tf', 'tar-a', 'tar-b', 'du', 'df',
    'ps', 'id', 'which', 'lsslot', 'free', 'date', 'uname', 'uptime',
    'dmesg', 'stat', 'grepc', 'find', 'strings',
    # A2-2249: A2-2233 audit gaps (ls -an/-i/-C/-d/-R, du -s/-a, wc -w,
    # sort -r/-n/-u, grep -i/-v/-n), each rc-checked in the guest scripts.
    'lsi', 'lsC', 'lsd', 'lsR', 'lsan', 'wcw', 'sortr', 'sortn', 'sortu',
    'grepi', 'grepv', 'grepn', 'dus', 'dua',
    # A2-2380: wc -l/-c (A2-2367: only -w had a content assert).
    'wcl', 'wcc',
    # A2-2448: A2-2440 dogfood option gaps (rgrep/cut/tr/head/tail/tar/
    # stat/du) exercised as plain rc-recorded commands in tools2.msh and
    # sys.msh, with content assertions below.
    'rgrepi', 'rgrepv', 'rgrepn', 'rgrepc', 'cutf', 'cutb',
    'trd', 'trs', 'trc', 'trt', 'headn', 'headc', 'headd',
    'tailn', 'tailc', 'taild', 'tarv', 'tarc', 'statn', 'statf', 'dusk',
}
P2_SH_CHECKS = {'sh-for', 'sh-if', 'sh-arith', 'sh-var', 'sh-quote'}
# Pillar 4 window layout: (open mark, close mark, label, rc-name, objective s).
# The tuple's final field is the aspirational objective (kept here because
# the command-option-matrix audit reads it); the authoritative three-value
# contract (objective, qualified baseline, tolerance, derived ceiling) lives
# in scripts/perf-contracts.json and is validated at load time.  Contracts
# gate the guest `time -p real` (true command latency); the window is the
# EMU diagnostic.  W15 prices the harness wrapper (A2-1945 F2).
# A2-2976: the legacy W15 `wraptime` contract name is explicitly documented as
# the retained A2-2926 internal command-only `time -p true` metric
# (internal_command_time_s, 60 Hz tick delta, excludes shell/wrapper/formatting).
# Independent host monotonic external prompt-to-prompt timing and paired
# deterministic cycles are measured by scripts/bench-wraptime-integrity.py and
# ratcheted by scripts/wraptime-ratchet.json (see perf-contracts.json fields).
# A2-2139 adds W13/W14 interactive `ls -a /` and `ls -l /` objectives.
# A2-1949/A2-2179: W4 `du /bin` now uses the qualified A2-1949 saved-card
# baseline 110.5 s with bounded 10% tolerance (derived ceiling 121.55 s),
# replacing the stale hard-coded 130 s gate; `du /bin` walks 212 entries and
# the busy-polling `timeout` wrapper was dropped (A2-1949).
CALIBRATION = (31, 32, 'wraptime', 'W15 wraptime', 0.4)
# A2-2092/A2-2179: compatibility metadata for the known-exceeding interactive
# form.  Its XFAIL exception is now bounded by the contract's qualified
# baseline (16.6 s EMU at qualification; physical 14.53 s): objective <
# real <= baseline is XFAIL, real > baseline is FAIL so XFAIL can never
# conceal deterioration.  The recorded_* values below are provenance at
# qualification time only; the live contract baseline in
# perf-contracts.json is authoritative (validate_windows_binding pins the
# JSON recorded_emu_s to that live baseline after any ratchet).
XFAIL_CEILINGS = {
    'ls -al /': {
        'issue': 'A2-2085',
        'recorded_real_s': 14.53,   # OWNER-cited physical baseline -> A2-2085
        'recorded_emu_s': 16.6,     # A2-1949 MAME fixture baseline
    },
}
# A2-2448: A2-2440 dogfood flag gaps are plain commands in the Pillar 2
# scripts; each required invocation is pinned here so deleting or silently
# skipping an option form fails --self-test (0 MAME boots).
DOGFOOD_OPTION_COVERAGE = {
    'os-dogfood-tools2.msh': (
        'rgrep -i QUOTED p2-quote.out',
        'rgrep -v 2 p2-for.out',
        'rgrep -n quoted p2-quote.out',
        'rgrep -c a p2-unsorted',
        'cut -f 2 -d : p2-colon',
        'cut -b 1-2 p2-quote.out',
        'tr -d a < p2-unsorted',
        'tr -s a < p2-trdup',
        'tr -c a x < p2-trdup',
        'tr -t abc xy < p2-unsorted',
        'head -n 2 p2-for.out',
        'head -c 2 p2-for.out',
        'head p2-for.out',
        'tail -n 2 p2-for.out',
        'tail -c 2 p2-for.out',
        'tail p2-for.out',
        'tar -tvf p2.tar',
        'tar -xf p2.tar -C tarout2',
    ),
    'os-dogfood-sys.msh': (
        'stat -c %n p2-catbig.out',
        'stat -c %F p2-catbig.out',
        'du -sk tarin',
    ),
}
WINDOWS = [
    (1, 2, 'uptime', 'W0 uptime', 3.0),
    (3, 4, 'ls /bin', 'W1 ls', 5.0),
    (5, 6, 'ls -1 /bin', 'W2 ls1', 5.0),
    # A2-2085: objective 9.0 s; qualified baseline 16.6 s (physical 14.53 s)
    # remains XFAIL until a qualified improvement ratchets the contract down.
    (7, 8, 'ls -al /', 'W3 lsal', 9.0),
    # A2-1949 baseline 110.5 s + 10% tolerance -> ceiling 121.55 s.
    (9, 10, 'du /bin', 'W4 du', 75.0),
    (11, 12, 'tar -cf /etc', 'W5 tarcf', 40.0),
    (13, 14, 'tar -tf', 'W6 tartf', 20.0),
    (15, 16, 'lsslot', 'W7 lsslot', 8.0),
    (17, 18, 'cat /etc/hosts', 'W8 hosts', 1.0),
    (19, 20, 'ps', 'W9 ps', 2.0),
    (21, 22, 'df', 'W10 df', 5.0),
    (23, 24, 'free', 'W11 free', 3.0),
    (25, 26, 'id', 'W12 id', 3.0),
    (27, 28, 'ls -a /', 'W13 lsa', 6.0),
    (29, 30, 'ls -l /', 'W14 lsl', 6.0),
]

CONTRACTS_PATH = Path(__file__).resolve().with_name('perf-contracts.json')
CONTRACT_SCHEMA = 'a2-perf-contracts-v1'
ABSOLUTE_MAX_TOLERANCE_PCT = 25.0
# A2-2494: the A2-1949 qualified `du /bin` baseline (110.5 s) is the origin
# of every legitimate ratchet (ratchets only move down), so a contract doc
# whose du baseline exceeds it -- or whose ceiling reaches the stale 130 s
# gate -- is a manual upward edit re-deriving the replaced gate, not a
# ratchet. Reject it in the validator itself (mirrored in
# tests/ephyra/src/perf.rs), not only in shipped-doc self-test assertions.
DU_BIN_CONTRACT_NAME = 'dogfood:du /bin'
DU_BIN_MAX_BASELINE_S = Decimal('110.5')
DU_BIN_STALE_CEILING_S = Decimal('130.0')
UNITS = ('s', 'cycles')
# A2-2195 audit: close the kind/unit/name-prefix gap so a malformed dogfood
# row cannot masquerade as a ROCK guardrail (or vice versa) while both
# parsers read the same shared table.
KIND_UNITS = {
    'dogfood-latency': 's',
    'rock-perf-guardrail': 'cycles',
}
KIND_PREFIXES = {
    'dogfood-latency': 'dogfood:',
    'rock-perf-guardrail': 'rock:',
}
REQUIRED_CONTRACT_FIELDS = ('name', 'kind', 'unit', 'objective', 'baseline',
                            'tolerance_pct', 'ceiling', 'qualified',
                            'qualified_by', 'source')
# A2-2343: optional baseline provenance/freshness fields.  Present values
# must be well-formed; absence is not a validation error (legacy rows)
# but is flagged by baseline_freshness_warnings.
DEFAULT_MAX_BASELINE_AGE_DAYS = 180
RECORDED_UTC_RE = re.compile(
    r'^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$')
RECORDED_SHA_RE = re.compile(r'^[0-9a-f]{40}$')
# A2-2468: `time -p` numeric tokens; reject underscores/non-ASCII while
# keeping nan/inf so latency_verdict() records them as explicit FAILs.
TIME_TOKEN_RE = re.compile(
    r'^[+-]?(?:[Nn][Aa][Nn]|[Ii][Nn][Ff](?:[Ii][Nn][Ii][Tt][Yy])?|'
    r'(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?)$')
TIME_FIELDS = ('real', 'user', 'sys')


class ContractError(ValueError):
    """Malformed perf contract document or refused ratchet operation."""


def _decimal(value, what):
    if isinstance(value, bool) or not isinstance(value, (int, float, Decimal)):
        raise ContractError('%s must be a JSON number, not %r' % (what, value))
    try:
        d = value if isinstance(value, Decimal) else Decimal(str(value))
    except (InvalidOperation, ValueError, TypeError):
        raise ContractError('%s is not numeric: %r' % (what, value))
    if not d.is_finite():
        raise ContractError('%s must be finite: %r' % (what, value))
    return d


def parse_recorded_utc(value, what='recorded_utc'):
    """Parse a strict `YYYY-MM-DDTHH:MM:SSZ` provenance timestamp."""
    if not isinstance(value, str) or not RECORDED_UTC_RE.match(value):
        raise ContractError('%s must be YYYY-MM-DDTHH:MM:SSZ, not %r'
                            % (what, value))
    try:
        return datetime.strptime(value, '%Y-%m-%dT%H:%M:%SZ').replace(
            tzinfo=timezone.utc)
    except ValueError as exc:
        raise ContractError('%s is not a valid UTC date: %r (%s)'
                            % (what, value, exc))


def validate_recorded_sha(value, what='recorded_sha'):
    if not isinstance(value, str) or not RECORDED_SHA_RE.match(value):
        raise ContractError('%s must be a 40-hex commit sha, not %r'
                            % (what, value))
    return value


def qualification_stamp(now=None):
    """Return fresh (recorded_utc, recorded_sha) provenance for a ratchet.

    A2-2400: an applied ratchet replaces the baseline value, so its
    provenance must move with it.  The timestamp is current UTC and the
    sha is the repository HEAD resolved from this script's own checkout
    (independent of the caller's cwd).  Failure to resolve a 40-hex HEAD
    is a ContractError so apply mode fails closed instead of writing a
    half-stamped contract.
    """
    if now is None:
        now = datetime.now(timezone.utc)
    elif now.tzinfo is None:
        now = now.replace(tzinfo=timezone.utc)
    stamp_utc = now.astimezone(timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')
    parse_recorded_utc(stamp_utc, 'recorded_utc')
    repo_root = Path(__file__).resolve().parent.parent
    try:
        import subprocess
        stamp_sha = subprocess.check_output(
            ['git', '-C', str(repo_root), 'rev-parse', 'HEAD'],
            text=True, stderr=subprocess.DEVNULL).strip()
    except Exception as exc:
        raise ContractError(
            'cannot determine git HEAD for ratchet provenance: %s' % exc)
    validate_recorded_sha(stamp_sha, 'recorded_sha')
    return stamp_utc, stamp_sha


def baseline_freshness_warnings(doc, now=None, head_sha=None):
    """Flag stale/missing baseline provenance (A2-2343 rec. 3).

    Returns warning strings; never raises for ordinary staleness so the
    legacy shipped rows (no recorded_utc/recorded_sha) validate, but
    they are visibly flagged.  Malformed present fields are validation
    errors in validate_contract_doc, and are repeated here defensively.
    `now` is an aware datetime; `head_sha` enables sha-drift checks.
    """
    warnings = []
    if not isinstance(doc, dict):
        return ['contracts document must be a JSON object']
    max_age = doc.get('max_baseline_age_days', DEFAULT_MAX_BASELINE_AGE_DAYS)
    try:
        max_age = _decimal(max_age, 'max_baseline_age_days')
        if max_age <= 0:
            warnings.append('max_baseline_age_days must be > 0')
            max_age = Decimal(str(DEFAULT_MAX_BASELINE_AGE_DAYS))
    except ContractError as exc:
        warnings.append(str(exc))
        max_age = Decimal(str(DEFAULT_MAX_BASELINE_AGE_DAYS))
    if now is None:
        now = datetime.now(timezone.utc)
    elif now.tzinfo is None:
        now = now.replace(tzinfo=timezone.utc)
    for c in doc.get('contracts', []):
        if not isinstance(c, dict):
            continue
        name = c.get('name', '<unnamed>')
        recorded_utc = c.get('recorded_utc')
        recorded_sha = c.get('recorded_sha')
        if recorded_utc is None and recorded_sha is None:
            warnings.append('%s: no recorded_utc/recorded_sha baseline '
                            'provenance (freshness unknown)' % name)
            continue
        if recorded_utc is not None:
            try:
                when = parse_recorded_utc(recorded_utc,
                                          '%s.recorded_utc' % name)
            except ContractError as exc:
                warnings.append(str(exc))
            else:
                age_days = Decimal(str((now - when).total_seconds())) / 86400
                if age_days < 0:
                    warnings.append('%s: recorded_utc %s is in the future'
                                    % (name, recorded_utc))
                elif age_days > max_age:
                    warnings.append('%s: baseline recorded_utc %s is stale '
                                    '(%s days > max %s days)'
                                    % (name, recorded_utc,
                                       int(age_days), int(max_age)))
        else:
            warnings.append('%s: recorded_sha present but recorded_utc '
                            'missing (age unknown)' % name)
        if recorded_sha is not None:
            try:
                validate_recorded_sha(recorded_sha,
                                      '%s.recorded_sha' % name)
            except ContractError as exc:
                warnings.append(str(exc))
            else:
                if head_sha is not None and recorded_sha != head_sha:
                    warnings.append('%s: recorded_sha %s != head sha %s '
                                    '(baseline predates current head)'
                                    % (name, recorded_sha, head_sha))
        elif recorded_utc is not None:
            warnings.append('%s: recorded_utc present but recorded_sha '
                            'missing (sha drift unknown)' % name)
    return warnings


def compute_ceiling(baseline, tolerance_pct, unit):
    """Derive the enforced ceiling = baseline + bounded tolerance.

    Seconds round up to 0.01 s; cycles round up to the next whole cycle, so
    the stored ceiling is never below the exact baseline*(1+tol) value.
    """
    if unit not in UNITS:
        raise ContractError('unknown unit %r (want one of %s)' % (unit, UNITS))
    base = _decimal(baseline, 'baseline')
    tol = _decimal(tolerance_pct, 'tolerance_pct')
    if base <= 0:
        raise ContractError('baseline must be > 0')
    if tol <= 0:
        raise ContractError('tolerance_pct must be > 0')
    raw = base * (Decimal(100) + tol) / Decimal(100)
    if unit == 'cycles':
        return int(raw.to_integral_value(rounding=ROUND_CEILING))
    return float(raw.quantize(Decimal('0.01'), rounding=ROUND_CEILING))


def validate_contract_doc(doc):
    """Return a list of validation errors (empty iff the document is valid)."""
    errors = []
    if not isinstance(doc, dict):
        return ['contracts document must be a JSON object']
    if doc.get('schema') != CONTRACT_SCHEMA:
        errors.append('schema: %r != %r' % (doc.get('schema'), CONTRACT_SCHEMA))
    max_tol = None
    if 'max_tolerance_pct' not in doc:
        errors.append('max_tolerance_pct missing')
    else:
        try:
            max_tol = _decimal(doc.get('max_tolerance_pct'), 'max_tolerance_pct')
            if max_tol <= 0:
                errors.append('max_tolerance_pct must be > 0')
            elif max_tol > Decimal(str(ABSOLUTE_MAX_TOLERANCE_PCT)):
                errors.append('max_tolerance_pct %s exceeds absolute bound %s%%'
                              % (max_tol, ABSOLUTE_MAX_TOLERANCE_PCT))
        except ContractError as exc:
            errors.append(str(exc))
    # A2-2343: optional freshness bound; validated when present.
    if 'max_baseline_age_days' in doc:
        try:
            age_bound = _decimal(doc.get('max_baseline_age_days'),
                                 'max_baseline_age_days')
            if age_bound <= 0 or age_bound > 3650:
                errors.append('max_baseline_age_days %s outside (0, 3650]'
                              % age_bound)
        except ContractError as exc:
            errors.append(str(exc))
    contracts = doc.get('contracts')
    if not isinstance(contracts, list) or not contracts:
        errors.append('contracts: missing/empty list')
        return errors
    names = set()
    for idx, c in enumerate(contracts):
        where = 'contract[%d]' % idx
        if not isinstance(c, dict):
            errors.append('%s: must be an object' % where)
            continue
        name = c.get('name')
        name_ok = False
        if not isinstance(name, str) or not name.strip():
            errors.append('%s: name missing' % where)
            name = where
        else:
            name_ok = True
            where = name
            if name in names:
                errors.append('duplicate contract name: %s' % name)
            names.add(name)
        for field in REQUIRED_CONTRACT_FIELDS:
            if field not in c:
                errors.append('%s: missing %s' % (where, field))
        for field in ('name', 'kind', 'unit', 'qualified_by', 'source'):
            if field in c and (not isinstance(c[field], str) or not c[field].strip()):
                errors.append('%s: %s must be a non-empty string' % (where, field))
        kind = c.get('kind')
        if kind not in KIND_UNITS:
            errors.append('%s: kind %r not in %s'
                          % (where, kind, tuple(sorted(KIND_UNITS))))
        else:
            if name_ok and not name.startswith(KIND_PREFIXES[kind]):
                errors.append('%s: name must start with %r for kind %s'
                              % (where, KIND_PREFIXES[kind], kind))
        unit = c.get('unit')
        if unit not in UNITS:
            errors.append('%s: unit %r not in %s' % (where, unit, UNITS))
        elif kind in KIND_UNITS and unit != KIND_UNITS[kind]:
            errors.append('%s: unit %r does not match kind %s (want %r)'
                          % (where, unit, kind, KIND_UNITS[kind]))
        vals = {}
        for field in ('objective', 'baseline', 'tolerance_pct', 'ceiling'):
            if field not in c:
                continue
            try:
                vals[field] = _decimal(c[field], '%s.%s' % (where, field))
            except ContractError as exc:
                errors.append(str(exc))
        if c.get('qualified') is not True:
            errors.append('%s: qualified must be true' % where)
        if len(vals) == 4:
            obj, base, tol, ceil = (vals['objective'], vals['baseline'],
                                    vals['tolerance_pct'], vals['ceiling'])
            if obj <= 0 or base <= 0 or ceil <= 0:
                errors.append('%s: objective/baseline/ceiling must be > 0' % where)
            if obj >= base:
                errors.append('%s: aspirational objective %s must be < baseline %s'
                              % (where, obj, base))
            if base >= ceil:
                errors.append('%s: baseline %s must be < ceiling %s'
                              % (where, base, ceil))
            if not (0 < tol <= Decimal(str(ABSOLUTE_MAX_TOLERANCE_PCT))):
                errors.append('%s: tolerance_pct %s outside bounded range (0, %s]'
                              % (where, tol, ABSOLUTE_MAX_TOLERANCE_PCT))
            if max_tol is not None and tol > max_tol:
                errors.append('%s: tolerance_pct %s exceeds max_tolerance_pct %s'
                              % (where, tol, max_tol))
            if unit in UNITS:
                try:
                    want = _decimal(compute_ceiling(base, tol, unit),
                                    '%s.computed ceiling' % where)
                    if ceil != want:
                        errors.append('%s: ceiling %s != baseline+tolerance %s'
                                      % (where, ceil, want))
                except ContractError as exc:
                    errors.append('%s: %s' % (where, exc))
            if c.get('name') == DU_BIN_CONTRACT_NAME:
                if base > DU_BIN_MAX_BASELINE_S:
                    errors.append(
                        '%s: baseline %s exceeds last qualified baseline '
                        '%s (ratchets only move down; a raised baseline '
                        're-derives the stale 130 s gate)'
                        % (where, base, DU_BIN_MAX_BASELINE_S))
                if ceil >= DU_BIN_STALE_CEILING_S:
                    errors.append(
                        '%s: ceiling %s reaches the stale 130 s du /bin '
                        'gate; ceilings derive from baseline + bounded '
                        'tolerance only' % (where, ceil))
        xfail = c.get('xfail_issue')
        if xfail is not None:
            if kind != 'dogfood-latency':
                errors.append('%s: xfail_issue is only supported for '
                              'dogfood-latency contracts' % where)
            if not isinstance(xfail, str) or not xfail.strip():
                errors.append('%s: xfail_issue must be a non-empty string' % where)
            for field in ('recorded_real_s', 'recorded_emu_s'):
                if field not in c:
                    errors.append('%s: xfail requires %s' % (where, field))
                else:
                    try:
                        v = _decimal(c[field], '%s.%s' % (where, field))
                        if v <= 0:
                            errors.append('%s: %s must be > 0' % (where, field))
                    except ContractError as exc:
                        errors.append(str(exc))
            # A2-2254: the recorded EMU measurement is the evidence behind
            # the qualified baseline, so it may never exceed that baseline.
            # (recorded_real_s is physical provenance from a different
            # environment and is not bound by the EMU baseline.)
            if 'recorded_emu_s' in c and 'baseline' in vals:
                try:
                    emu = _decimal(c['recorded_emu_s'],
                                   '%s.recorded_emu_s' % where)
                    if emu > vals['baseline']:
                        errors.append('%s: recorded_emu_s %s exceeds '
                                      'qualified baseline %s'
                                      % (where, emu, vals['baseline']))
                except ContractError as exc:
                    errors.append(str(exc))
            if 'baseline' in vals and 'objective' in vals and vals['baseline'] <= vals['objective']:
                errors.append('%s: xfail requires baseline > objective' % where)
        elif 'recorded_real_s' in c or 'recorded_emu_s' in c:
            errors.append('%s: recorded baseline fields require xfail_issue' % where)
        # A2-2343/A2-2431: optional provenance is a complete pair when
        # present; absence is flagged by freshness warnings, not here.
        if ('recorded_utc' in c) != ('recorded_sha' in c):
            errors.append('%s: recorded_utc and recorded_sha must be '
                          'present together' % where)
        if 'recorded_utc' in c:
            try:
                parse_recorded_utc(c['recorded_utc'],
                                   '%s.recorded_utc' % where)
            except ContractError as exc:
                errors.append(str(exc))
        if 'recorded_sha' in c:
            try:
                validate_recorded_sha(c['recorded_sha'],
                                      '%s.recorded_sha' % where)
            except ContractError as exc:
                errors.append(str(exc))
    return errors


def validate_windows_binding(doc):
    """Cross-check the scorer table against the dogfood contract entries."""
    errors = []
    if not isinstance(doc, dict):
        return ['contracts document must be a JSON object']
    by_name = {c.get('name'): c for c in doc.get('contracts', [])
               if isinstance(c, dict)}
    seen = set()
    for lo, hi, label, rcname, objective in list(WINDOWS) + [CALIBRATION]:
        name = 'dogfood:' + label
        seen.add(name)
        c = by_name.get(name)
        if c is None:
            errors.append('missing dogfood contract for %s' % label)
            continue
        try:
            if _decimal(c.get('objective'), name + '.objective') != _decimal(objective, name + '.table objective'):
                errors.append('%s: json objective %s != WINDOWS objective %s'
                              % (name, c.get('objective'), objective))
        except ContractError as exc:
            errors.append(str(exc))
        hook = XFAIL_CEILINGS.get(label)
        if hook is not None:
            if c.get('xfail_issue') != hook.get('issue'):
                errors.append('%s: xfail issue %r != hook %r'
                              % (name, c.get('xfail_issue'), hook.get('issue')))
            # recorded_real_s is static physical provenance and must match
            # the hook; recorded_emu_s is checked against the live
            # baseline below (A2-2254).
            try:
                if _decimal(c.get('recorded_real_s'),
                            name + '.recorded_real_s') != _decimal(
                                hook.get('recorded_real_s'),
                                name + '.recorded_real_s'):
                    errors.append('%s: recorded_real_s mismatch with '
                                  'XFAIL_CEILINGS' % name)
            except ContractError as exc:
                errors.append(str(exc))
            # A2-2254: after a qualified ratchet the live recorded_emu_s
            # tracks the new baseline (see ratchet_contract); the static
            # hook keeps the originally recorded value for provenance.
            try:
                if _decimal(c.get('recorded_emu_s'),
                            name + '.recorded_emu_s') != _decimal(
                                c.get('baseline'), name + '.baseline'):
                    errors.append('%s: recorded_emu_s must equal live '
                                  'qualified baseline' % name)
            except ContractError as exc:
                errors.append(str(exc))
        elif c.get('xfail_issue') is not None:
            errors.append('%s: xfail contract missing from XFAIL_CEILINGS' % name)
    dogfood_names = {c.get('name') for c in doc.get('contracts', [])
                     if isinstance(c, dict) and str(c.get('name', '')).startswith('dogfood:')}
    for extra in sorted(dogfood_names - seen):
        errors.append('unlisted dogfood contract: %s' % extra)
    return errors


def load_contracts(path=None):
    p = Path(path) if path else CONTRACTS_PATH
    try:
        doc = json.loads(p.read_text(encoding='utf-8'))
    except OSError as exc:
        raise ContractError('cannot read %s: %s' % (p, exc))
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise ContractError('invalid JSON in %s: %s' % (p, exc))
    errors = validate_contract_doc(doc) + validate_windows_binding(doc)
    if errors:
        raise ContractError('invalid perf contracts: ' + '; '.join(errors))
    return doc


def find_contract(doc, name):
    for c in doc.get('contracts', []):
        if isinstance(c, dict) and c.get('name') == name:
            return c
    if not name.startswith(('dogfood:', 'rock:')):
        for prefix in ('dogfood:', 'rock:'):
            for c in doc.get('contracts', []):
                if isinstance(c, dict) and c.get('name') == prefix + name:
                    return c
    raise ContractError('unknown contract: %s' % name)


def ratchet_contract(doc, name, measured, *, qualified=False, apply=False,
                     evidence='', recorded_utc=None, recorded_sha=None):
    """Plan/apply a downward-only ceiling ratchet for one contract.

    Requires a qualified improvement (measured must be strictly below the
    current qualified baseline), an explicit qualified=True, and apply=True
    to mutate doc.  Ceilings can only move down; objective is never changed.
    """
    errors = validate_contract_doc(doc)
    if errors:
        raise ContractError('invalid perf contracts: ' + '; '.join(errors))
    contract = find_contract(doc, name)
    if not qualified:
        raise ContractError('ratchet refused: explicit --qualified is required')
    if apply and (recorded_utc is None) != (recorded_sha is None):
        raise ContractError(
            'ratchet refused: provenance requires both recorded_utc and '
            'recorded_sha')
    unit = contract['unit']
    m = _decimal(measured, 'measured')
    if m <= 0:
        raise ContractError('ratchet refused: measured value must be > 0')
    if unit == 'cycles':
        if m != m.to_integral_value():
            raise ContractError('ratchet refused: cycle measurement must be integral')
        measured_val = int(m)
    else:
        if m != m.quantize(Decimal('0.01')):
            raise ContractError('ratchet refused: seconds measurement must have <= 2 decimals')
        measured_val = float(m)
    old_base = _decimal(contract['baseline'], 'baseline')
    old_ceil = _decimal(contract['ceiling'], 'ceiling')
    objective = _decimal(contract['objective'], 'objective')
    if m >= old_base:
        raise ContractError(
            'ratchet refused: measured %s is not strictly below qualified baseline %s; '
            'ceilings never move up' % (measured_val, contract['baseline']))
    if m <= objective:
        raise ContractError(
            'ratchet refused: measured %s is at/below aspirational objective %s; '
            'lower the objective explicitly before ratcheting the baseline'
            % (measured_val, contract['objective']))
    new_ceiling = compute_ceiling(measured_val, contract['tolerance_pct'], unit)
    if _decimal(new_ceiling, 'new ceiling') >= old_ceil:
        raise ContractError(
            'ratchet refused: recomputed ceiling %s does not move down from %s'
            % (new_ceiling, contract['ceiling']))
    updated = copy.deepcopy(contract)
    updated['baseline'] = measured_val
    updated['ceiling'] = new_ceiling
    # A2-2254: ratcheting an XFAIL contract moves its recorded EMU
    # evidence with the baseline; recorded_real_s (physical provenance)
    # is left unchanged.
    if updated.get('xfail_issue') is not None:
        updated['recorded_emu_s'] = measured_val
    if evidence:
        if not isinstance(evidence, str):
            raise ContractError('evidence must be a string')
        updated['source'] = '%s; qualified ratchet: %s' % (contract['source'], evidence)
    # A2-2343/A2-2400/A2-2431: an applied ratchet is a fresh qualification;
    # stamp its provenance as a pair when the caller supplies it (CLI and
    # the batch helper supply qualification_stamp()).  Without a fresh pair
    # clear stale provenance so an old stamp can never masquerade as the
    # new baseline's qualification (--require-fresh-baselines rejects it).
    if apply:
        if recorded_utc is None:
            updated.pop('recorded_utc', None)
            updated.pop('recorded_sha', None)
        else:
            parse_recorded_utc(recorded_utc, 'recorded_utc')
            validate_recorded_sha(recorded_sha, 'recorded_sha')
            updated['recorded_utc'] = recorded_utc
            updated['recorded_sha'] = recorded_sha
    new_doc = copy.deepcopy(doc)
    idx = next(i for i, c in enumerate(doc['contracts']) if c is contract)
    new_doc['contracts'][idx] = updated
    errors = validate_contract_doc(new_doc)
    if errors:
        raise ContractError('ratchet produced invalid contract: ' + '; '.join(errors))
    if apply:
        doc['contracts'] = new_doc['contracts']
    return {'name': contract['name'], 'applied': bool(apply),
            'old_baseline': contract['baseline'], 'old_ceiling': contract['ceiling'],
            'new_baseline': updated['baseline'], 'new_ceiling': updated['ceiling'],
            'objective': updated['objective']}


def write_contracts_atomic(path, doc):
    p = Path(path)
    tmp = p.with_name('.' + p.name + '.tmp')
    try:
        tmp.write_text(json.dumps(doc, indent=2) + '\n', encoding='utf-8')
        os.replace(tmp, p)
    finally:
        if tmp.exists():
            tmp.unlink()


def _parse_time_value(token):
    if token is None or not TIME_TOKEN_RE.match(token):
        return None
    try:
        return float(token)
    except ValueError:
        return None


def parse_time_field(text, field):
    """Parse `field value` lines positionally; malformed tokens become None.

    A2-2431: keep one entry per line so later workloads stay aligned while
    latency_verdict() fails an invalid value instead of aborting with
    ValueError during the whole scoreboard run.  A2-2468: restrict tokens
    to plain numeric syntax (no Python underscore separators).
    """
    return [_parse_time_value(raw) for raw in
            re.findall(r'^%s\s+(\S+)' % re.escape(field), text or '', re.M)]


def parse_time_records(text, count=None):
    """Align `time -p` real/user/sys fields into fixed workload records.

    A2-2468: Pillar 4 logs 16 ordered real/user/sys triplets.  If one
    middle field line is missing or malformed, matching fields by name
    leaves that slot None instead of shifting every later workload onto
    its neighbor's latency.  Differing counts in more than one field (for
    example a whole missing triplet) or extra recognized lines are
    ambiguous: return all-None records plus an error so callers fail every
    Pillar 4 row closed.  Unrecognized stderr lines are ignored.
    """
    if count is None:
        count = len(WINDOWS) + 1
    records = [{field: None for field in TIME_FIELDS} for _ in range(count)]
    lines = []
    for raw in (text or '').splitlines():
        match = re.match(
            r'^\s*(real|user|sys)(?:\s+(\S+))?\s*$', raw)
        if not match:
            continue
        lines.append((match.group(1), _parse_time_value(match.group(2))))
    counts = {field: sum(1 for name, _ in lines if name == field)
              for field in TIME_FIELDS}
    error = None
    if any(n > count for n in counts.values()) or len(lines) > 3 * count:
        error = ('extra recognized timing field(s) beyond %d records'
                 % count)
    elif sum(1 for n in counts.values() if n != count) > 1:
        error = ('ambiguous timing record structure (real=%d user=%d sys=%d, '
                 'expected %d each)'
                 % (counts['real'], counts['user'], counts['sys'], count))
    if error is not None:
        return records, error
    expected = [(index, field) for index in range(count)
                for field in TIME_FIELDS]
    slot = 0
    for field, value in lines:
        while slot < len(expected) and expected[slot][1] != field:
            slot += 1
        if slot >= len(expected):
            return ([{field: None for field in TIME_FIELDS}
                     for _ in range(count)],
                    'timing field %s has no matching slot' % field)
        index, expected_field = expected[slot]
        records[index][expected_field] = value
        slot += 1
    return records, None


def _finite_nonneg_real(value):
    """Convert finite non-negative int/float to float, rejecting overflow."""
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    try:
        number = float(value)
    except OverflowError:
        return None
    if not math.isfinite(number) or number < 0:
        return None
    return number


def latency_verdict(contract, rc, wall, real):
    """Return (status, objective_met, reason) for one Pillar 4 row.

    Enforced regression ceiling is the gate.  A known XFAIL contract only
    excuses (objective, baseline]; anything above its qualified baseline is
    deterioration and FAILs so XFAIL can never hide a regression.
    """
    if rc is None and wall is None and real is None:
        return 'UNRUN', None, 'no measurement'
    if rc != 0 or real is None:
        return 'FAIL', False, ('rc=%s' % rc if rc != 0 else 'missing guest real')
    real_val = _finite_nonneg_real(real)
    if real_val is None:
        return 'FAIL', False, ('guest real %r is not a finite non-negative '
                               'number' % (real,))
    try:
        obj = float(contract['objective'])
        base = float(contract['baseline'])
        ceil = float(contract['ceiling'])
    except (OverflowError, ValueError):
        return 'FAIL', False, 'contract bounds are not finite'
    if not all(math.isfinite(value) for value in (obj, base, ceil)):
        return 'FAIL', False, 'contract bounds are not finite'
    xfail = contract.get('xfail_issue')
    if real_val > ceil:
        return 'FAIL', False, ('real %s > enforced ceiling %s (baseline %s, tol %s%%)'
                               % (real, ceil, base, contract['tolerance_pct']))
    if xfail:
        if real_val <= obj:
            return 'PASS', True, 'objective met; XFAIL issue %s cleared' % xfail
        if real_val <= base:
            return 'XFAIL', False, ('known XFAIL %s within qualified baseline %s'
                                    % (xfail, base))
        return 'FAIL', False, ('deterioration past qualified baseline %s; '
                               'XFAIL cannot conceal it' % base)
    if real_val <= obj:
        return 'PASS', True, 'objective met'
    return 'PASS', False, ('within regression ceiling %s; objective %s missed'
                           % (ceil, obj))


def unallowed_xfail_issues(lat_rows, allowed):
    """Sorted XFAIL issues in lat_rows not excused by `allowed` (A2-2339).

    ``--strict`` fails on these: an XFAIL inside (objective, baseline] is
    a known gap, never a silent PASS-equivalent, unless the caller
    explicitly allowed that exact issue via --allow-xfail.  Deterioration
    past baseline never reaches XFAIL (latency_verdict FAILs it first),
    so allowing an issue cannot conceal a regression past baseline.
    """
    allowed = {a for a in (allowed or [])
               if isinstance(a, str) and a.strip()}
    issues = []
    for r in lat_rows:
        if not isinstance(r, dict) or r.get('status') != 'XFAIL':
            continue
        hook = r.get('ceiling_hook')
        issue = hook.get('issue') if isinstance(hook, dict) else None
        if not isinstance(issue, str) or not issue.strip():
            # A2-2431: an unnamed XFAIL is never excused by an allowlist,
            # even if a caller passes --allow-xfail unknown.
            issues.append('unknown')
        elif issue not in allowed:
            issues.append(issue)
    return sorted(set(issues))


class Score:
    def __init__(self):
        self.rows = []        # (pillar, check, status, detail)

    def add(self, pillar, check, status, detail='', required=True):
        if status is True:
            status = 'PASS'
        elif status is False:
            status = 'FAIL'
        elif isinstance(status, str) and status.strip().upper() == 'SKIP':
            # A2-2179: required checks never treat SKIP as PASS.
            if required:
                status = 'FAIL'
                detail = ('required check reported SKIP (SKIP != PASS)'
                          + ('; ' + detail if detail else ''))
            else:
                status = 'SKIP'
        self.rows.append((pillar, check, status, detail))

    def counts(self):
        c = {}
        for _, _, st, _ in self.rows:
            c[st] = c.get(st, 0) + 1
        return c


def read(path):
    try:
        with open(path, 'rb') as f:
            return f.read().decode('utf-8', 'replace')
    except OSError:
        return None


def parse_rc(text):
    out = {}
    for line in (text or '').splitlines():
        m = re.match(r'\s*(?:P1|P2)\s+(.+?)\s+rc=(-?\d+)\s*$', line)
        if m:
            out[m.group(1)] = int(m.group(2))
        m = re.match(r'\s*W(\d+)\s+(\S+)\s+rc=(-?\d+)\s*$', line)
        if m:
            out['W%s %s' % (m.group(1), m.group(2))] = int(m.group(3))
    return out


def string_runs(buf, minrun=4):
    """A2-1980: host model of ``src/bin/strings.s`` -- runs of >= minrun
    bytes that are plain ASCII printable ($20-$7E) or maux high-bit text
    ($A0-$FE), emitted with bit 7 forced (masked back to 7-bit here, as the
    gate's extractor does).  Used only by --replay-fixed."""
    runs, cur = [], bytearray()
    for b in buf:
        if 0x20 <= b <= 0x7e or 0xa0 <= b <= 0xfe:
            cur.append(b)
        else:
            if len(cur) >= minrun:
                runs.append(bytes(cur))
            cur = bytearray()
    if len(cur) >= minrun:
        runs.append(bytes(cur))
    return [bytes(x & 0x7f for x in r).decode('latin-1') for r in runs]


def replay_fixed_checks(s, ex):
    """A2-1980: re-judge the two checks whose gate commands changed, by
    running the *fixed* commands against a retained extract (0 MAME boots).
    The fixtures themselves are unchanged by the fix, so this is
    deterministic; a future booted run must confirm the same verdicts."""
    def set_row(name, status, detail):
        for i, r in enumerate(s.rows):
            if r[1] == name:
                s.rows[i] = (r[0], r[1], status, detail)
                return
        s.add(2, name, status, detail)

    quote = read(os.path.join(ex, 'p2-quote.out'))
    hit = bool(quote) and 'quoted' in quote
    set_row('p2 grep rc=0', 'PASS' if hit else 'FAIL',
            'replay(host): rgrep quoted p2-quote.out -> %s'
            % ('match' if hit else 'no match'))
    raw = None
    try:
        with open(os.path.join(ex, 'p2-catbig.out'), 'rb') as f:
            raw = f.read()
    except OSError:
        pass
    runs = ''.join(string_runs(raw + b'hello\r\n')) if raw is not None else ''
    ok = 'hello' in runs
    set_row('p2 strings hello', 'PASS' if ok else 'FAIL',
            'replay(host): strings p2-catbig.out(+echo hello) -> %s'
            % ('found' if ok else 'missing'))


def _score_dir(run, extract, out, strict=False, replay=False, contracts=None,
               allow_xfail=()):
    """Score one run in-process; return main()'s exit code."""
    import contextlib
    import io
    argv = sys.argv
    argv_xfail = []
    for issue in (allow_xfail or ()):
        argv_xfail += ['--allow-xfail', str(issue)]
    sys.argv = ['os-dogfood-score.py', '--run', str(run), '--extract', str(extract),
                '--out', str(out)] + (['--strict'] if strict else []) + \
               argv_xfail + \
               (['--replay-fixed'] if replay else []) + \
               (['--contracts', str(contracts)] if contracts is not None else [])
    try:
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            return main()
    finally:
        sys.argv = argv


def legacy_self_test(T):
    """Retain the wrapper arithmetic and replay regression tests."""
    import json as _json
    run, ex, out = T / 'run', T / 'extract', T / 'out'
    for d in (run, ex, out):
        d.mkdir(parents=True)
    # W0..W14 + W15: every window wall = real + 9.0 s of harness wrapper,
    # so an inflated window must not fail a command whose real fits the
    # contract ceiling.  A2-2195: derive every fixture real from the live
    # contract baseline so a downward ratchet never makes this self-test
    # stale, while the wrapper arithmetic remains an independent check.
    contracts_doc = load_contracts()
    labels = [w[2] for w in WINDOWS] + [CALIBRATION[2]]
    fixtures = {label: find_contract(contracts_doc, 'dogfood:' + label)
                for label in labels}
    reals = [fixtures[label]['baseline'] for label in labels]
    marks, t = [], 100.0
    for i in range(15):
        wall = reals[i] + 9.0
        marks += [[2 * i + 1, t], [2 * i + 2, t + wall]]
        t += wall + 0.5
    marks += [[31, t], [32, t + 9.0]]
    (run / 'result.json').write_text(_json.dumps(
        {'marks': marks, 'cpu_clock': 1021800}))
    (ex / 'lat-time.log').write_text(''.join(
        'real %s\nuser 0.1\nsys 0.0\n' % v for v in reals))
    rcs = ['W0 uptime rc=0', 'W1 ls rc=0', 'W2 ls1 rc=0', 'W3 lsal rc=0',
           'W4 du rc=0', 'W5 tarcf rc=0', 'W6 tartf rc=0', 'W7 lsslot rc=0',
           'W8 hosts rc=0', 'W9 ps rc=0', 'W10 df rc=0', 'W11 free rc=0',
           'W12 id rc=0', 'W13 lsa rc=0', 'W14 lsl rc=0',
           'W15 wraptime rc=0']
    (ex / 'lat.log').write_text('L-START\n' + '\n'.join(rcs) + '\nL-DONE\n')
    (ex / 'p1.log').write_text('P1-DONE\n')
    (ex / 'p2.log').write_text('P2-TOOLS-DONE\nP2-TAR-DONE\nP2-SYS-DONE\nP2-DONE\n')
    (ex / 'p3-f1.txt').write_text('F1-AFTER\nF1-DONE\n')

    checks = []
    def ck(cond, what):
        checks.append((bool(cond), what))

    rc_score = _score_dir(run, ex, out)
    ck(rc_score == 0, 'non-strict score exits 0')
    sb = _json.loads((out / 'scoreboard.json').read_text())
    lat = {r['label']: r for r in sb['latency']}
    hosts = lat['cat /etc/hosts']
    hosts_c = fixtures['cat /etc/hosts']
    ck(hosts['status'] == 'PASS',
       'wrapper-inflated W8 is PASS at baseline %s within ceiling %s'
       % (hosts_c['baseline'], hosts_c['ceiling']))
    ck(hosts['objective_met'] is False
       and hosts['objective_s'] == hosts_c['objective']
       and hosts['baseline_s'] == hosts_c['baseline']
       and hosts['ceiling_s'] == hosts_c['ceiling']
       and hosts['tolerance_pct'] == hosts_c['tolerance_pct'],
       'W8 row exposes objective/baseline/tolerance/ceiling and objective miss')
    # marks are seconds in the 1,021,800 Hz MAME clock, wall_s divides by the
    # nominal 1,023,000: allow the 0.1% time-base factor in these expectations.
    ratio = 1021800.0 / 1023000.0
    cal_real = fixtures['wraptime']['baseline']
    ck(abs(hosts['overhead_s'] - 9.0 * ratio) < 0.03,
       'W8 overhead (wall - real) ~9.0 * clock ratio')
    ck(abs(hosts['wrapper_s'] - (9.0 * ratio - cal_real)) < 0.03,
       'W15 wrapper = 9.0 * clock ratio - W15 real')
    ck(abs(hosts['command_est_s'] - (hosts_c['baseline'] + cal_real)) < 0.03,
       'W8 est_cmd = wall - wrapper ~ W8 real + W15 real')
    du = lat['du /bin']
    du_c = fixtures['du /bin']
    ck(du['status'] == 'PASS' and du['objective_s'] == du_c['objective']
       and du['baseline_s'] == du_c['baseline']
       and du['ceiling_s'] == du_c['ceiling'],
       'du baseline fixture fits derived contract ceiling')
    ck(du['ceiling_s'] < 130.0 and du['ceiling_s'] != 130.0
       and du['ceiling_s'] == compute_ceiling(du['baseline_s'], du['tolerance_pct'], 's'),
       'du ceiling is baseline + bounded tolerance (<130 s), not stale 130 s')
    # A2-2092/A2-2179: known interactive overrun is XFAIL only through its
    # qualified baseline; ceiling_hook carries all three values + issue.
    w3 = lat['ls -al /']
    w3_c = fixtures['ls -al /']
    hook3 = w3.get('ceiling_hook') or {}
    ck(w3['status'] == 'XFAIL' and w3['objective_met'] is False,
       'ls -al / at qualified baseline > objective is XFAIL (A2-2085)')
    ck(hook3.get('issue') == w3_c['xfail_issue']
       and hook3.get('objective_s') == w3_c['objective']
       and hook3.get('baseline_s') == w3_c['baseline']
       and hook3.get('ceiling_s') == w3_c['ceiling']
       and hook3.get('recorded_real_s') == w3_c['recorded_real_s']
       and hook3.get('recorded_emu_s') == w3_c['recorded_emu_s'],
       'ls -al / ceiling hook retains issue + objective/baseline/ceiling')
    # A2-1949: an rc=124 kill is still FAIL under the contract.
    (ex / 'lat.log').write_text('L-START\n' + '\n'.join(
        rcs[:4] + ['W4 du rc=124'] + rcs[5:]) + '\nL-DONE\n')
    _score_dir(run, ex, out)
    lat2 = {r['label']: r for r in _json.loads(
        (out / 'scoreboard.json').read_text())['latency']}
    ck(lat2['du /bin']['status'] == 'FAIL',
       'rc=124 du is FAIL under the three-value contract')
    (ex / 'lat.log').write_text('L-START\n' + '\n'.join(rcs) + '\nL-DONE\n')
    uptime_c = fixtures['uptime']
    ck(lat['uptime']['status'] == 'PASS' and lat['uptime']['objective_met'] is False,
       'uptime baseline > objective but <= ceiling is PASS (objective miss)')
    ck(lat['wraptime']['status'] == 'PASS'
       and lat['wraptime']['ceiling_s'] == fixtures['wraptime']['ceiling'],
       'W15 calibration row is scored against its contract')
    f1row = [r for r in sb['rows'] if r[1] == 'p3 F1 reserved-word survives']
    ck(f1row and f1row[0][2] == 'PASS', 'F1 proof present is PASS')
    ck(_score_dir(run, ex, out, strict=True) == 1,
       '--strict still rejects the legacy fixture missing P1/P2 rc rows')

    # Known-bad boundaries: regression beyond enforced ceiling fails strict,
    # and XFAIL stops excusing once measurement deteriorates past baseline.
    baseline_times = ''.join('real %s\nuser 0.1\nsys 0.0\n' % v for v in reals)
    uptime_bad = '%.2f' % (float(uptime_c['ceiling']) + 0.01)
    (ex / 'lat-time.log').write_text(
        baseline_times.replace('real %s\n' % uptime_c['baseline'],
                               'real %s\n' % uptime_bad, 1))
    rc_reg = _score_dir(run, ex, out, strict=True)
    reg = {r['label']: r for r in _json.loads(
        (out / 'scoreboard.json').read_text())['latency']}['uptime']
    ck(rc_reg == 1 and reg['status'] == 'FAIL'
       and 'enforced ceiling' in reg.get('verdict_reason', ''),
       'real %s > ceiling %s is FAIL and strict exits 1'
       % (uptime_bad, uptime_c['ceiling']))
    w3_bad = '%.2f' % (float(w3_c['baseline']) + 0.01)
    (ex / 'lat-time.log').write_text(
        baseline_times.replace('real %s\n' % w3_c['baseline'],
                               'real %s\n' % w3_bad, 1))
    rc_det = _score_dir(run, ex, out, strict=True)
    det = {r['label']: r for r in _json.loads(
        (out / 'scoreboard.json').read_text())['latency']}['ls -al /']
    ck(rc_det == 1 and det['status'] == 'FAIL',
       'ls -al / %s past qualified baseline is FAIL, not concealed XFAIL' % w3_bad)
    # A2-2339: non-strict is diagnostic (exit 0) but must not conceal the
    # past-baseline verdict either: the scoreboard still records FAIL.
    _score_dir(run, ex, out)
    det_ns = {r['label']: r for r in _json.loads(
        (out / 'scoreboard.json').read_text())['latency']}['ls -al /']
    ck(det_ns['status'] == 'FAIL',
       'non-strict scoreboard records past-baseline deterioration as FAIL')
    w3_good = max(0.01, float(w3_c['objective']) - 1.0)
    (ex / 'lat-time.log').write_text(
        baseline_times.replace('real %s\n' % w3_c['baseline'],
                               'real %.2f\n' % w3_good, 1))
    _score_dir(run, ex, out)
    w3good = {r['label']: r for r in _json.loads(
        (out / 'scoreboard.json').read_text())['latency']}['ls -al /']
    ck(w3good['status'] == 'PASS' and w3good['objective_met'] is True,
       'ls -al / %.2f <= objective %.2f clears XFAIL to PASS'
       % (w3_good, w3_c['objective']))
    (ex / 'lat-time.log').write_text(baseline_times)
    ck(_score_dir(run, ex, out) == 0,
       'restored baseline legacy fixture scores')
    sc = Score()
    sc.add(1, 'required skip demo', 'SKIP', 'not run')
    ck(sc.rows[-1][2] == 'FAIL' and 'SKIP != PASS' in sc.rows[-1][3],
       'required SKIP is FAIL, never PASS')
    sc_opt = Score()
    sc_opt.add(1, 'optional skip demo', 'SKIP', 'not run', required=False)
    ck(sc_opt.rows[-1][2] == 'SKIP' and sc_opt.counts().get('PASS') is None,
       'optional SKIP is recorded as SKIP, not PASS')
    (ex / 'p3-f1.txt').write_text('for\n')
    _score_dir(run, ex, out)
    sb2 = _json.loads((out / 'scoreboard.json').read_text())
    f1row = [r for r in sb2['rows'] if r[1] == 'p3 F1 reserved-word survives']
    ck(f1row and f1row[0][2] == 'FAIL', 'F1 proof absent (script died) is FAIL')

    # A2-1980: the three unsatisfiable checks.
    base_log = 'P2-TOOLS-DONE\nP2-TAR-DONE\nP2-SYS-DONE\nP2-DONE\n'
    for rcval, want in ((1, 'PASS'), (0, 'FAIL')):
        (ex / 'p2.log').write_text('P2 stderr-null rc=%d\n%s' % (rcval, base_log))
        _score_dir(run, ex, out)
        sn = [r for r in _json.loads((out / 'scoreboard.json').read_text())['rows']
              if r[1] == 'p2 stderr-null rc=1']
        ck(sn and sn[0][2] == want, 'stderr-null rc=%d stands (want %s)' % (rcval, want))
    (ex / 'p2.log').write_text('')
    _score_dir(run, ex, out)
    sn = [r for r in _json.loads((out / 'scoreboard.json').read_text())['rows']
          if r[1] == 'p2 stderr-null rc=1']
    ck(sn and sn[0][2] == 'UNRUN', 'stderr-null in a truncated script is UNRUN')
    ck('hello' in ''.join(string_runs(b'\x00hello\x00')), 'replay: 5-byte run found')
    ck(''.join(string_runs(b'\x00hi\x00')) == '', 'replay: 2-byte run dropped (<4)')
    (ex / 'p2.log').write_text(base_log)
    (ex / 'p2-quote.out').write_text("it's quoted\n")
    (ex / 'p2-catbig.out').write_bytes(b'\x00\x01\x02')
    _score_dir(run, ex, out, replay=True)
    rows = _json.loads((out / 'scoreboard.json').read_text())['rows']
    gr = [r for r in rows if r[1] == 'p2 grep rc=0']
    st = [r for r in rows if r[1] == 'p2 strings hello']
    ck(gr and gr[0][2] == 'PASS' and 'replay' in gr[0][3],
       'replay: grep finds quoted in the fixture')
    ck(st and st[0][2] == 'PASS' and 'replay' in st[0][3],
       'replay: strings finds the appended hello')
    (ex / 'p2-quote.out').write_text('nothing here\n')
    _score_dir(run, ex, out, replay=True)
    gr = [r for r in _json.loads((out / 'scoreboard.json').read_text())['rows']
          if r[1] == 'p2 grep rc=0']
    ck(gr and gr[0][2] == 'FAIL', 'replay: absent pattern is FAIL')
    tools_msh = (Path(__file__).resolve().parent / 'os-dogfood-tools.msh').read_text()
    ck('rgrep quoted p2-quote.out' in tools_msh
       and 'echo "it\'s quoted" > p2-quote.out' in tools_msh,
       'gate fix: grep pattern exists in its fixture')
    ck('echo hello >> p2-catbig.out' in tools_msh,
       'gate fix: strings fixture gets the hello probe')
    for needle in ('ls -i p2-for.out', 'ls -C nest', 'ls -d nest', 'ls -R nest',
                   'ls -an nest', 'wc -w < p2-for.out', 'sort -r p2-unsorted',
                   'sort -n p2-nums', 'sort -u p2-nums', 'grep -i QUOTED',
                   'grep -v 2 p2-for.out', 'grep -n quoted'):
        ck(needle in tools_msh, 'A2-2249 option coverage: tools.msh runs %r' % needle)
    sys_msh = (Path(__file__).resolve().parent / 'os-dogfood-sys.msh').read_text()
    for needle in ('du -s tarin', 'du -a tarin'):
        ck(needle in sys_msh, 'A2-2249 option coverage: sys.msh runs %r' % needle)
    ck('settime 2026-06-15 12:00:00' in sys_msh,
       'A2-2800: sys.msh pins the clock before date (no RTC on target)')
    # A2-2448: A2-2440 dogfood option-gap contract, including tools2.msh.
    script_dir = Path(__file__).resolve().parent
    for script_name, needles in DOGFOOD_OPTION_COVERAGE.items():
        script_text = (script_dir / script_name).read_text()
        for needle in needles:
            ck(needle in script_text,
               'A2-2448 option coverage: %s runs %r' % (script_name, needle))

    bad = sum(1 for ok, _ in checks if not ok)
    for ok, what in checks:
        print('  %s %s' % ('ok  ' if ok else 'FAIL', what))
    if bad:
        print('os-dogfood-score: SELF-TEST FAIL (%d/%d)' % (bad, len(checks)))
        return 1
    print('os-dogfood-score: SELF-TEST PASS (%d checks)' % len(checks))
    return 0


def fixture_self_test(root):
    """Exercise the real strict scorer with one good fixture and one mutation per row."""
    run, ex, out = (root / name for name in ('run', 'extract', 'out'))
    for directory in (run, ex, out):
        directory.mkdir(parents=True)

    # Independent fixture values, including boundary cases. Keep the expected
    # row names explicit so a dropped scorer check fails the coverage check.
    files = {
        'p1-cat.out': ('hello', 'wrong', 'p1 cat content'),
        'p1-eisdir.err': ('Is a directory', 'No such file', 'p1 eisdir message'),
        'p1-stat.out': ('Access: (0755/rwxr-xr-x)', 'Access: (0644/rw-r--r--)',
                        'p1 chmod 755 took effect'),
        'big-4k-plus': ('x' * 4097, 'x' * 4096, 'p1 big-4k-plus >4 KiB'),
        'empty-file': ('', 'x', 'p1 empty-file 0 B'),
        'p2-glob.out': ('a b c d', 'a b c', 'p2 glob lists 4 files'),
        'p2-pipe.out': ('4097', '4096', 'p2 pipe bytes >4096'),
        'p2-sorted': ('a b c', 'c b a', 'p2 sorted a,b,c'),
        'p2-tarlist.out': ('tarin/a.txt', 'tarin/b.txt', 'p2 tarlist paths'),
        'p2-uname.out': ('Wozix', 'maux', 'p2 uname Wozix'),
        'p2-which.out': ('/bin/ls', '/bin/cat', 'p2 which ls'),
        'p2-find.out': ('tarin', 'other', 'p2 find tarin'),
        'p2-strings.out': ('hello', 'other', 'p2 strings hello'),
        'p2-sortr.out': ('c b a', 'a b c', 'p2 sort -r c,b,a'),
        'p2-sortn.out': ('2 10 10', '10 10 2', 'p2 sort -n 2,10,10'),
        'p2-sortu.out': ('10 2', '10 2 10', 'p2 sort -u 2,10'),
        'p2-wcw.out': ('3', '2', 'p2 wc -w == 3'),
        'p2-grepi.out': ("it's quoted", 'nothing', 'p2 grep -i quoted'),
        'p2-grepv.out': ('1 3', '1 2 3', 'p2 grep -v keeps 1,3'),
        'p2-grepn.out': ("1:it's quoted", "it's quoted", 'p2 grep -n quoted'),
        'p2-lsi.out': ('42 p2-for.out', '42 other.out', 'p2 ls -i names file'),
        'p2-lsC.out': ('sub', 'other', 'p2 ls -C lists sub'),
        'p2-lsd.out': ('nest', 'sub', 'p2 ls -d nest'),
        'p2-lsR.out': ('nest/sub/moved.txt', 'nest/sub', 'p2 ls -R finds moved.txt'),
        'p2-lsan.out': ('. .. sub', 'sub', 'p2 ls -an has dots'),
        'p2-dus.out': ('4\ttarin', '4\ttarin\n4\ttarin', 'p2 du -s one tarin line'),
        'p2-dua.out': ('4\ttarin/a.txt', '4\ttarin', 'p2 du -a lists tarin/a.txt'),
        'p2-wcl.out': ('3 p2-for.out', '2 p2-for.out', 'p2 wc -l == 3'),
        'p2-wcc.out': ('6 p2-for.out', '5 p2-for.out', 'p2 wc -c == 6'),
        'p2-rgrepi.out': ("it's quoted", 'nothing', 'p2 rgrep -i quoted'),
        'p2-rgrepv.out': ('1\n3', '1\n2\n3', 'p2 rgrep -v keeps 1,3'),
        'p2-rgrepn.out': ("1:it's quoted", "it's quoted", 'p2 rgrep -n quoted'),
        'p2-rgrepc.out': ('1', '2', 'p2 rgrep -c a == 1'),
        'p2-cutf.out': ('b', 'a', 'p2 cut -f 2 == b'),
        'p2-cutb.out': ('it', 'qu', 'p2 cut -b 1-2 == it'),
        'p2-trd.out': ('b\nc', 'b\nc\na', 'p2 tr -d a == b,c'),
        'p2-trs.out': ('ab', 'aaab', 'p2 tr -s a == ab'),
        'p2-trc.out': ('aaaxx', 'aaab', 'p2 tr -c a == aaaxx'),
        'p2-trt.out': ('y\nc\nx', 'b\nc\na', 'p2 tr -t abc xy == y,c,x'),
        'p2-headn.out': ('1\n2', '1', 'p2 head -n 2 == 1,2'),
        'p2-headc.out': ('1\n', '1\n2', 'p2 head -c 2 == 1'),
        'p2-headd.out': ('1\n2\n3', '1\n2', 'p2 head default == 1,2,3'),
        'p2-tailn.out': ('2\n3', '3', 'p2 tail -n 2 == 2,3'),
        'p2-tailc.out': ('3\n', '3\n2', 'p2 tail -c 2 == 3'),
        'p2-taild.out': ('1\n2\n3', '1\n2', 'p2 tail default == 1,2,3'),
        'p2-tarv.out': ('tarin/a.txt\ntarin/sub/b.txt', 'tarin/a.txt',
                        'p2 tar -tvf lists names'),
        'p2-tarc.out': ('one', 'two', 'p2 tar -xf -C extracted == one'),
        'p2-statn.out': ('p2-catbig.out', 'other.out', 'p2 stat -c %n names file'),
        'p2-statf.out': ('regular file', 'directory', 'p2 stat -c %F regular file'),
        'p2-dusk.out': ('4\ttarin', '4\tother', 'p2 du -sk tarin summary'),
        'p2-grep.out': ("it's quoted", 'nothing', 'p2 grep quoted'),
        'p2-grepc.out': ('1', '2', 'p2 grep -c hello == 1'),
        'p2-cut.out': ('1\n2\n3', '1 2', 'p2 cut -c1 == 1,2,3'),
        'p2-tr.out': ('B\nC\nA', 'b c a', 'p2 tr a-zA-Z == B,C,A'),
        'p2-du.out': ('4\ttarin/a.txt\n4\ttarin', '4\tother', 'p2 du lists tarin'),
        'p2-stat.out': ('p2-catbig.out Access: (0644)', 'other.out',
                        'p2 stat names p2-catbig.out'),
        'p2-catbig.out': ('x' * 4097 + '\nhello\n', 'x' * 4096,
                          'p2 catbig >4096 + hello'),
        'p3-typed.txt': ('p3-typed', 'wrong', 'p3 typed'),
        'p3-col0.txt': ('p3-col0', 'wrong', 'p3 col-0 delete'),
        'p3-eol.txt': ('slot 7', '', 'p3 eol delete ran lsslot'),
        'p3-mid.txt': ('slot 7', '', 'p3 mid-line delete ran lsslot'),
        'p3-ctrlu.txt': ('p3-ctrlu', 'wrong', 'p3 ^U killed line, ran ctrlu'),
        'p3-nokill.txt': (None, 'unexpected', 'p3 ^U nokill absent'),
        'p3-tab.txt': ('slot 7', '', 'p3 tab completion ran lsslot'),
        'p3-wrap.txt': ('0123456789' * 9, '0123456789' * 8, 'p3 90-char line wrap'),
        'p3-hist.txt': ('p3-hist\np3-hist', 'p3-hist', 'p3 history rerun twice'),
        'p3-uptime.txt': ('00:01', '', 'p3 uptime captured'),
        'p3-f1.txt': ('F1-AFTER\nF1-DONE', 'for', 'p3 F1 reserved-word survives'),
    }
    for name in ('less', 'more', 'top', 'ed', 'evi', 'ctrlc'):
        files[f'p3-{name}.txt'] = (f'p3-after-{name}', '', f'p3 {name} clean exit')
    for name, value in (
        ('quote', "it's quoted"), ('arith', '14'), ('var', 'dogfood'),
        ('head', '1'), ('tail', '3'), ('if', 'yes'), ('arith2', '14'),
        ('var2', 'dogfood'), ('quote2', "it's quoted"),
    ):
        filename = f'p2-{name}.out'
        files[filename] = (value, 'wrong', f'p2 {filename} == {value!r}')
    for name in ('for', 'for2'):
        filename = f'p2-{name}.out'
        files[filename] = ('1 2 3', '1 2', f'p2 {filename} == 1,2,3')

    mutations = []

    def write(path, value):
        if value is None:
            path.unlink(missing_ok=True)
        else:
            path.write_text(value)

    for filename, (good, bad, row) in files.items():
        path = ex / filename
        write(path, good)
        mutations.append((path, bad, row, 'FAIL'))

    for name in ('a', 'abcdefghijklmn', 'abcdefghijklmno', 'abcdefghijklmnop',
                 'cogs-ab-bench.msh', 'abcdefghijklmnopqrstuvwxyzabc',
                 'abcdefghijklmnopqrstuvwxyzabcd', 'empty-file', 'big-4k-plus',
                 'MiXeD-Case.Name'):
        path = ex / name
        if not path.exists():
            path.touch()
        mutations.append((path, None, f'p1 exists {name}', 'FAIL'))

    def log_fixture(filename, entries):
        path = ex / filename
        good = '\n'.join(line for line, _, _, _ in entries) + '\n'
        path.write_text(good)
        for line, bad, row, status in entries:
            modified = good.replace(line + '\n', bad + '\n' if bad else '')
            mutations.append((path, modified, row, status))

    # These labels and exit codes come from the guest scripts, independently
    # of the scorer's expectation sets.
    p1_success = (
        'cp', 'readdir', 'dot', 'dotdot', 'mv-same', 'mv-cross', 'moved-stat',
        'open-before-unlink', 'unlink', 'rmdir-empty', 'chmod', 'stat', 'lsl',
        'lstat one.copy', 'lstat one.txt', 'lstat sub', 'openread one.copy',
        'openread one.txt',
    )
    p1_refused = ('open-after-unlink', 'rmdir-nonempty', 'enoent', 'eisdir',
                  'enotdir', 'openread sub')
    p2_success = (
        'quote', 'arith', 'var', 'loop', 'glob', 'wc', 'head', 'tail', 'sort',
        'grep', 'cmp', 'pipe', 'catbig', 'sort2', 'comm', 'cut', 'tr', 'tar-cf',
        'tar-tf', 'tar-a', 'tar-b', 'du', 'df', 'ps', 'id', 'which', 'lsslot',
        'free', 'date', 'uname', 'uptime', 'dmesg', 'stat', 'grepc', 'find', 'strings',
        'lsi', 'lsC', 'lsd', 'lsR', 'lsan', 'wcw', 'sortr', 'sortn', 'sortu',
        'grepi', 'grepv', 'grepn', 'dus', 'dua', 'wcl', 'wcc',
        'rgrepi', 'rgrepv', 'rgrepn', 'rgrepc', 'cutf', 'cutb',
        'trd', 'trs', 'trc', 'trt', 'headn', 'headc', 'headd',
        'tailn', 'tailc', 'taild', 'tarv', 'tarc', 'statn', 'statf', 'dusk',
    )
    p1 = [(f'P1 {name} rc=0', f'P1 {name} rc=1', f'p1 {name} rc=0', 'FAIL')
          for name in p1_success]
    p1 += [(f'P1 {name} rc=1', f'P1 {name} rc=0', f'p1 {name} refused', 'FAIL')
           for name in p1_refused]
    log_fixture('p1.log', p1 + [('P1-DONE', '', 'P1-DONE', 'UNRUN')])
    p2 = [(f'P2 {name} rc=0', f'P2 {name} rc=1', f'p2 {name} rc=0', 'FAIL')
          for name in p2_success]
    p2.append(('P2 stderr-null rc=1', 'P2 stderr-null rc=0',
               'p2 stderr-null rc=1', 'FAIL'))
    p2 += [(name, '', name, 'UNRUN') for name in
           ('P2-TOOLS-DONE', 'P2-TAR-DONE', 'P2-SYS-DONE', 'P2-DONE')]
    log_fixture('p2.log', p2)
    log_fixture('p2-sh.log', [(f'P2 {name} ran', '', f'p2 {name} ran', 'FAIL')
                             for name in ('sh-for', 'sh-if', 'sh-arith',
                                          'sh-var', 'sh-quote')])

    # Independent contract witnesses.  The good fixture sits on each
    # aspirational objective; a regression mutation exceeds the enforced
    # baseline+tolerance ceiling and must FAIL strict.
    windows = [
        (1, 2, 'uptime', 'W0 uptime', 3.0),
        (3, 4, 'ls /bin', 'W1 ls', 5.0),
        (5, 6, 'ls -1 /bin', 'W2 ls1', 5.0),
        (7, 8, 'ls -al /', 'W3 lsal', 9.0),
        (9, 10, 'du /bin', 'W4 du', 75.0),
        (11, 12, 'tar -cf /etc', 'W5 tarcf', 40.0),
        (13, 14, 'tar -tf', 'W6 tartf', 20.0),
        (15, 16, 'lsslot', 'W7 lsslot', 8.0),
        (17, 18, 'cat /etc/hosts', 'W8 hosts', 1.0),
        (19, 20, 'ps', 'W9 ps', 2.0),
        (21, 22, 'df', 'W10 df', 5.0),
        (23, 24, 'free', 'W11 free', 3.0),
        (25, 26, 'id', 'W12 id', 3.0),
        (27, 28, 'ls -a /', 'W13 lsa', 6.0),
        (29, 30, 'ls -l /', 'W14 lsl', 6.0),
        (31, 32, 'wraptime', 'W15 wraptime', 0.4),
    ]
    contracts_doc = load_contracts()
    log_fixture('lat.log', [(f'{rcname} rc=0', f'{rcname} rc=124',
                             f'p4 {label}', 'FAIL')
                            for _, _, label, rcname, _ in windows])
    # Each good command sits exactly on its aspirational objective (which is
    # below baseline and ceiling).  EMU windows include nine seconds of
    # wrapper overhead, which must not count toward the contract.
    times = [f'real {objective}\nuser 0.1\nsys 0.0\n'
             for _, _, _, _, objective in windows]
    timing = ex / 'lat-time.log'
    timing.write_text(''.join(times))
    marks = []
    for i, (lo, hi, label, _, objective) in enumerate(windows):
        start = i * 200
        marks.extend([[lo, start], [hi, start + objective + 9]])
        contract = find_contract(contracts_doc, 'dogfood:' + label)
        regressed = f'real {contract["ceiling"] + 0.1:.2f}\nuser 0.1\nsys 0.0\n'
        slow = times.copy()
        slow[i] = regressed
        mutations.append((timing, ''.join(slow), f'p4 {label}', 'FAIL'))
    (run / 'result.json').write_text(json.dumps({'marks': marks, 'cpu_clock': 1021800}))
    mutations.append((timing, ''.join(times[:-1]), 'p4 wraptime', 'FAIL'))
    # A2-2468: dropping the real line of a middle workload must fail only
    # that workload, never shift later workloads onto neighbor timings.
    missing_du_real = times.copy()
    missing_du_real[4] = 'user 0.1\nsys 0.0\n'
    mutations.append((timing, ''.join(missing_du_real), 'p4 du /bin', 'FAIL'))
    for marker in ('F1-AFTER', 'F1-DONE'):
        mutations.append((ex / 'p3-f1.txt', marker, 'p3 F1 reserved-word survives', 'FAIL'))
    mutations.append((ex / 'p2.log', (ex / 'p2.log').read_text().replace('P2-TOOLS-DONE\n', ''),
                      'p2 stderr-null rc=1', 'FAIL'))

    def score(allow_xfail=()):
        rc = _score_dir(run, ex, out, strict=True, allow_xfail=allow_xfail)
        rows = json.loads((out / 'scoreboard.json').read_text())['rows']
        statuses = {row[1]: row[2] for row in rows}
        if len(rows) != len(statuses):
            raise AssertionError('duplicate scoreboard row')
        return rc, statuses

    rc, rows = score()
    expected = {row for _, _, row, _ in mutations}
    # 219 rows are defined by the guest gate (138 pre-A2-2249 + 14 option
    # rc rows + 14 option content rows + 2 A2-2380 wc rc rows + 9 A2-2380
    # backfilled content rows + 21 A2-2448 option rc rows + 21 A2-2448
    # option content rows). Check the set as well as
    # the count, so accidental missing checks and untested additions fail.
    if rc != 0 or set(rows) != expected or len(rows) != 219 or set(rows.values()) != {'PASS'}:
        print(f'  FAIL known-good: rc={rc}, checks={len(rows)}, '
              f'missing={sorted(expected - rows.keys())}, '
              f'uncovered={sorted(rows.keys() - expected)}, '
              f'nonpass={sorted(k for k, v in rows.items() if v != "PASS")}')
        return 1
    print(f'  ok   known-good strict PASS ({len(rows)} rows)')
    bad_count = 0
    for path, bad, row, status in mutations:
        original = path.read_text() if path.exists() else None
        write(path, bad)
        rc, rows = score()
        write(path, original)
        # A2-2339: --strict rejects XFAIL too unless its issue is allowed.
        expect_rc = 1
        if rc != expect_rc or rows.get(row) != status:
            print(f'  FAIL mutation {row}: rc={rc}, got={rows.get(row)}, want={status}')
            bad_count += 1
        else:
            print(f'  ok   mutation {row}: {status}, strict '
                  + ('rejects unallowed XFAIL' if status == 'XFAIL' else 'rejects'))
    # A2-2092/A2-2179/A2-2195: exercise the three-value ceiling hook directly
    # using the live contract values so a downward ratchet stays testable.
    w3_contract = find_contract(contracts_doc, 'dogfood:ls -al /')
    w3_obj = float(w3_contract['objective'])
    w3_base = float(w3_contract['baseline'])
    w3_ceil = float(w3_contract['ceiling'])
    write(timing, ''.join(times))
    rc, rows = score()
    sb = json.loads((out / 'scoreboard.json').read_text())
    w3 = next(r for r in sb['latency'] if r['label'] == 'ls -al /')
    if (rc != 0 or w3['status'] != 'PASS'
            or w3.get('objective_s') != w3_contract['objective']
            or w3.get('baseline_s') != w3_contract['baseline']
            or w3.get('ceiling_s') != w3_contract['ceiling']
            or not w3.get('ceiling_hook')):
        bad_count += 1
        print('  FAIL ls -al / within objective: PASS with three-value hook')
    else:
        print('  ok   ls -al / within objective: PASS with three-value hook')
    slow = times.copy()
    slow[3] = f'real {w3_base:.2f}\nuser 0.1\nsys 0.0\n'
    write(timing, ''.join(slow))
    rc, rows = score()
    sb = json.loads((out / 'scoreboard.json').read_text())
    w3 = next(r for r in sb['latency'] if r['label'] == 'ls -al /')
    hook = w3.get('ceiling_hook') or {}
    if (rc != 1 or w3['status'] != 'XFAIL'
            or hook.get('issue') != w3_contract['xfail_issue']
            or hook.get('objective_s') != w3_contract['objective']
            or hook.get('baseline_s') != w3_contract['baseline']
            or hook.get('ceiling_s') != w3_contract['ceiling']
            or hook.get('recorded_real_s') != w3_contract.get('recorded_real_s')
            or sb.get('unallowed_xfail') != [w3_contract['xfail_issue']]):
        bad_count += 1
        print('  FAIL ls -al / between objective and baseline XFAIL hook')
    else:
        print('  ok   ls -al / objective<real<=baseline: XFAIL (A2-2085), '
              'strict rejects without --allow-xfail')
    # A2-2339: explicitly allowing the exact issue restores strict PASS,
    # still bounded by baseline (past-baseline FAIL below is unaffected).
    rc, rows = score(allow_xfail=[w3_contract['xfail_issue']])
    if rc != 0 or rows.get('p4 ls -al /') != 'XFAIL':
        bad_count += 1
        print(f'  FAIL ls -al / allowed XFAIL: rc={rc}, row={rows.get("p4 ls -al /")}')
    else:
        print(f'  ok   ls -al / XFAIL allowed by --allow-xfail '
              f'{w3_contract["xfail_issue"]}: strict PASS')
    # XFAIL must not conceal deterioration beyond the qualified baseline.
    slow[3] = f'real {w3_base + 0.01:.2f}\nuser 0.1\nsys 0.0\n'
    write(timing, ''.join(slow))
    rc, rows = score()
    sb = json.loads((out / 'scoreboard.json').read_text())
    w3 = next(r for r in sb['latency'] if r['label'] == 'ls -al /')
    if rc != 1 or w3['status'] != 'FAIL' or w3['objective_met'] is not False:
        bad_count += 1
        print('  FAIL ls -al / deterioration past baseline must FAIL')
    else:
        print('  ok   ls -al / %.2f > baseline %.2f: FAIL (XFAIL not concealed)'
              % (w3_base + 0.01, w3_base))
    write(timing, ''.join(times))
    rc, rows = score()
    if rc != 0 or set(rows.values()) != {'PASS'}:
        bad_count += 1
        print('  FAIL restored fixture')
    # du /bin derived ceiling boundary (replaces the stale hard ceiling).
    du_contract = find_contract(contracts_doc, 'dogfood:du /bin')
    base_times = list(times)
    edge_ok = base_times.copy()
    edge_ok[4] = f'real {du_contract["ceiling"]}\nuser 0.1\nsys 0.0\n'
    write(timing, ''.join(edge_ok))
    rc, rows = score()
    sb = json.loads((out / 'scoreboard.json').read_text())
    du_row = next(r for r in sb['latency'] if r['label'] == 'du /bin')
    if (rc != 0 or du_row['status'] != 'PASS' or du_row['objective_met'] is not False
            or du_row['ceiling_s'] != du_contract['ceiling']
            or du_row['ceiling_s'] >= 130.0):
        bad_count += 1
        print('  FAIL du /bin at derived ceiling %s PASS' % du_contract['ceiling'])
    else:
        print('  ok   du /bin at derived ceiling %s: PASS (objective miss)'
              % du_contract['ceiling'])
    edge_bad = base_times.copy()
    edge_bad[4] = f'real {du_contract["ceiling"] + 0.01:.2f}\nuser 0.1\nsys 0.0\n'
    write(timing, ''.join(edge_bad))
    rc, rows = score()
    if rc != 1 or rows.get('p4 du /bin') != 'FAIL':
        bad_count += 1
        print('  FAIL du /bin above derived ceiling must FAIL')
    else:
        print('  ok   du /bin above derived ceiling %s: FAIL strict'
              % du_contract['ceiling'])
    write(timing, ''.join(times))
    rc, rows = score()
    if rc != 0 or set(rows.values()) != {'PASS'}:
        bad_count += 1
        print('  FAIL final restored fixture')
    print(f'fixture self-test: {len(mutations)} mutations, {bad_count} failures')
    return int(bad_count != 0)


def contract_self_test():
    """A2-2179/A2-2195 known-good/known-bad tests for the 3-value layer."""
    checks = []

    def ck(cond, what):
        checks.append((bool(cond), what))

    try:
        doc = load_contracts()
    except ContractError as exc:
        print('  FAIL contract load: %s' % exc)
        return 1
    contracts = doc['contracts']
    dogfood = [c for c in contracts if c.get('kind') == 'dogfood-latency']
    rock = [c for c in contracts if c.get('kind') == 'rock-perf-guardrail']
    ck(not validate_contract_doc(doc) and not validate_windows_binding(doc),
       'known-good contract document validates (windows + xfail binding)')
    ck(len(dogfood) == len(WINDOWS) + 1 == 16,
       'all 16 dogfood workloads have contracts')
    ck(len(rock) == 8 and {c['name'] for c in rock} == {
        'rock:perf-copyin-ram-0', 'rock:perf-copyin-ram-1',
        'rock:perf-copyin-ram-25', 'rock:perf-copyin-ram-100',
        'rock:perf-copyin-ram-255', 'rock:perf-copyin-ram-256',
        'rock:perf-copyin-ram-600', 'rock:perf-copyin-rom-600'},
       'ROCK perf guardrails track 3 values beyond len=600 (RAM frontier '
       '0/1/25/100/255/256/600 + ROM 600 anchor)')
    ck(all(c['objective'] < c['baseline'] < c['ceiling'] for c in contracts),
       'every contract tracks distinct ordered objective < baseline < ceiling')
    ck(all(c['qualified'] is True and c['qualified_by'] and c['source']
           for c in contracts),
       'every contract records qualification provenance')
    ck(all(0 < c['tolerance_pct'] <= doc['max_tolerance_pct'] <= 25.0
           and c['ceiling'] == compute_ceiling(c['baseline'],
                                               c['tolerance_pct'], c['unit'])
           for c in contracts),
       'every ceiling equals baseline + bounded tolerance (<=25%)')
    ck(0 < doc['max_tolerance_pct'] <= 10.0
       and all(c['tolerance_pct'] <= doc['max_tolerance_pct']
               for c in contracts),
       'shipped tolerance cap remains bounded at <=10%')
    du = find_contract(doc, 'du /bin')
    ck(du['objective'] == 75.0 and du['tolerance_pct'] == 10.0
       and du['baseline'] <= 110.5 and du['ceiling'] < 130.0
       and du['ceiling'] == compute_ceiling(du['baseline'], du['tolerance_pct'], 's'),
       'du /bin ceiling is derived from baseline+tolerance and never the stale 130 s gate')
    w3 = find_contract(doc, 'ls -al /')
    ck(w3['objective'] == 9.0 and w3['tolerance_pct'] == 10.0
       and w3['baseline'] <= 16.6 and w3['ceiling'] <= 18.26
       and w3['ceiling'] == compute_ceiling(w3['baseline'], w3['tolerance_pct'], 's')
       and w3['xfail_issue'] == 'A2-2085'
       and w3['recorded_real_s'] > 0 and w3['recorded_emu_s'] > 0,
       'ls -al / xfail contract carries objective/baseline/ceiling + issue')

    # Verdict boundaries (ratchet-safe: derived from the live contract rows).
    du_base = float(du['baseline'])
    du_ceil = float(du['ceiling'])
    w3_obj = float(w3['objective'])
    w3_base = float(w3['baseline'])
    w3_ceil = float(w3['ceiling'])
    ck(latency_verdict(du, 0, None, du_base)[:2] == ('PASS', False),
       'known-good baseline below ceiling is PASS with objective miss')
    ck(latency_verdict(du, 0, None, du_ceil)[:2] == ('PASS', False),
       'known-good measurement exactly on derived ceiling is PASS')
    ck(latency_verdict(du, 0, None, du_ceil + 0.01)[0] == 'FAIL',
       'known-bad measurement above derived ceiling is FAIL')
    ck(latency_verdict(du, 124, None, None)[0] == 'FAIL',
       'known-bad nonzero rc is FAIL')
    ck(latency_verdict(w3, 0, None, w3_obj)[:2] == ('PASS', True),
       'known-good ls -al / at objective clears XFAIL')
    ck(latency_verdict(w3, 0, None, w3_obj + 0.01)[0] == 'XFAIL'
       and latency_verdict(w3, 0, None, w3_base)[0] == 'XFAIL',
       'known-gap ls -al / objective<real<=baseline is XFAIL')
    ck(latency_verdict(w3, 0, None, w3_base + 0.01)[0] == 'FAIL'
       and latency_verdict(w3, 0, None, w3_ceil)[0] == 'FAIL',
       'known-bad ls -al / deterioration past baseline is FAIL (not XFAIL)')
    invalid_reals = (float('nan'), float('inf'), float('-inf'), -0.01, 'fast')
    ck(all(latency_verdict(du, 0, None, v)[0] == 'FAIL' for v in invalid_reals)
       and all(latency_verdict(w3, 0, None, v)[0] == 'FAIL'
               for v in invalid_reals),
       'known-bad non-finite/negative/non-numeric real is FAIL for PASS and XFAIL')
    parsed = parse_time_field('real ...\nreal nan\nreal 1.25\n', 'real')
    ck(len(parsed) == 3 and parsed[0] is None
       and isinstance(parsed[1], float) and math.isnan(parsed[1])
       and parsed[2] == 1.25,
       'malformed latency line parses as None without shifting later rows')
    missing_xfail = [
        {'status': 'XFAIL', 'ceiling_hook': {}},
        {'status': 'XFAIL'},
        {'status': 'XFAIL', 'ceiling_hook': {'issue': '   '}},
    ]
    ck(unallowed_xfail_issues(missing_xfail, ['unknown', '', '   '])
       == ['unknown'],
       'known-bad missing/blank XFAIL issue cannot be allowlisted')

    def bad_contract(mutator, name='dogfood:du /bin'):
        d = copy.deepcopy(doc)
        mutator(find_contract(d, name))
        return validate_contract_doc(d)

    ck(bad_contract(lambda c: c.__setitem__('tolerance_pct', 30.0)),
       'known-bad tolerance 30% is rejected')
    ck(bad_contract(lambda c: c.__setitem__('ceiling', 130.0)),
       'known-bad stale 130 s du ceiling is rejected')
    ck(bad_contract(lambda c: (c.__setitem__('baseline', 118.18),
                              c.__setitem__('ceiling', 130.0))),
       'known-bad re-derived stale 130 s du ceiling via raised baseline '
       'is rejected by the validator (A2-2494)')
    ck(bad_contract(lambda c: c.__setitem__('objective', c['baseline'])),
       'known-bad objective >= baseline is rejected')
    ck(bad_contract(lambda c: c.__setitem__('baseline', c['ceiling'])),
       'known-bad baseline >= ceiling is rejected')
    ck(bad_contract(lambda c: c.__setitem__('qualified', False)),
       'known-bad unqualified contract is rejected')
    ck(bad_contract(lambda c: c.pop('source')),
       'known-bad missing provenance is rejected')
    ck(bad_contract(lambda c: c.__setitem__('unit', 'parsecs')),
       'known-bad unknown unit is rejected')
    ck(bad_contract(lambda c: c.pop('recorded_real_s'), 'dogfood:ls -al /'),
       'known-bad xfail without recorded baseline is rejected')
    ck(bad_contract(lambda c: c.__setitem__('xfail_issue', 'A2-0')),
       'known-bad xfail without recorded baselines is rejected')
    ck(bad_contract(lambda c: c.__setitem__('kind', 'bogus-kind')),
       'known-bad unknown contract kind is rejected')
    ck(bad_contract(lambda c: c.__setitem__('unit', 'cycles')),
       'known-bad dogfood kind with cycles unit is rejected')
    ck(bad_contract(lambda c: c.__setitem__('unit', 's'),
                    'rock:perf-copyin-ram-600'),
       'known-bad ROCK kind with seconds unit is rejected')
    ck(bad_contract(lambda c: c.__setitem__('name', 'rock:du /bin')),
       'known-bad kind/name prefix mismatch is rejected')
    ck(bad_contract(lambda c: c.__setitem__('baseline', '110.5')),
       'known-bad string numeric value is rejected')
    ck(bad_contract(lambda c: c.__setitem__('baseline', True)),
       'known-bad bool numeric value is rejected')
    ck(bad_contract(lambda c: c.__setitem__('recorded_real_s', -1.0),
                    'dogfood:ls -al /'),
       'known-bad negative xfail recorded baseline is rejected')
    ck(bad_contract(lambda c: c.__setitem__('recorded_emu_s', 0.0),
                    'dogfood:ls -al /'),
       'known-bad zero xfail recorded baseline is rejected')
    ck(bad_contract(lambda c: c.__setitem__('recorded_emu_s',
                                            c['baseline'] + 0.01),
                    'dogfood:ls -al /'),
       'known-bad recorded_emu above qualified baseline is rejected (A2-2254)')
    d = copy.deepcopy(doc)
    d['contracts'].append(copy.deepcopy(find_contract(d, 'dogfood:du /bin')))
    ck(validate_contract_doc(d), 'known-bad duplicate contract name is rejected')
    d = copy.deepcopy(doc)
    d['max_tolerance_pct'] = 26.0
    ck(validate_contract_doc(d), 'known-bad unbounded max tolerance is rejected')
    # A2-2343 freshness: malformed provenance is a validation error;
    # stale/drifted/missing provenance is a warning (legacy rows pass).
    ck(bad_contract(lambda c: c.__setitem__('recorded_utc', '2026-13-40T99:99:99Z')),
       'known-bad malformed recorded_utc is rejected')
    ck(bad_contract(lambda c: c.__setitem__('recorded_utc', '2026-01-01')),
       'known-bad date-only recorded_utc is rejected')
    ck(bad_contract(lambda c: c.__setitem__('recorded_sha', 'deadbeef')),
       'known-bad short recorded_sha is rejected')
    ck(bad_contract(lambda c: c.__setitem__('recorded_sha', 'Z' * 40)),
       'known-bad non-hex recorded_sha is rejected')
    def half_utc(c):
        c['recorded_utc'] = '2026-12-20T00:00:00Z'
        c.pop('recorded_sha', None)

    def half_sha(c):
        c['recorded_sha'] = 'c' * 40
        c.pop('recorded_utc', None)

    ck(bad_contract(half_utc),
       'known-bad half-stamped provenance (utc only) is rejected')
    ck(bad_contract(half_sha),
       'known-bad half-stamped provenance (sha only) is rejected')
    d = copy.deepcopy(doc)
    d['max_baseline_age_days'] = 0
    ck(validate_contract_doc(d), 'known-bad zero max_baseline_age_days is rejected')
    fresh_now = datetime(2026, 12, 20, tzinfo=timezone.utc)
    head = 'a' * 40
    d = copy.deepcopy(doc)
    for c in d['contracts']:
        c['recorded_utc'] = '2026-12-01T00:00:00Z'
        c['recorded_sha'] = head
    ck(not baseline_freshness_warnings(d, now=fresh_now, head_sha=head),
       'fresh recorded_utc/recorded_sha baselines produce no warnings')
    ck(any('is stale' in w for w in
           baseline_freshness_warnings(d, now=fresh_now.replace(year=2028),
                                       head_sha=head)),
       'baseline older than max_baseline_age_days is flagged stale')
    ck(any('!= head sha' in w for w in
           baseline_freshness_warnings(d, now=fresh_now, head_sha='b' * 40)),
       'recorded_sha drift from head sha is flagged')
    ck(any('future' in w for w in
           baseline_freshness_warnings(
               d, now=datetime(2026, 1, 1, tzinfo=timezone.utc),
               head_sha=head)),
       'future recorded_utc is flagged')
    d2 = copy.deepcopy(doc)
    for c in d2['contracts']:
        c.pop('recorded_utc', None)
        c.pop('recorded_sha', None)
    ck(len(baseline_freshness_warnings(d2, now=fresh_now)) == len(doc['contracts']),
       'missing recorded provenance is flagged per contract (legacy rows)')
    ck(not validate_contract_doc(d2),
       'missing recorded provenance still validates (warning, not error)')

    # Stable synthetic copies isolate ratchet-mechanics tests from any future
    # qualified ratchet applied to the live scripts/perf-contracts.json.
    def ratchet_doc():
        d = copy.deepcopy(doc)
        c = find_contract(d, 'dogfood:du /bin')
        c.update(objective=75.0, baseline=110.5, tolerance_pct=10.0,
                 ceiling=121.55)
        r = find_contract(d, 'rock:perf-copyin-ram-600')
        r.update(objective=7800, baseline=8303, tolerance_pct=8.2,
                 ceiling=8984)
        errs = validate_contract_doc(d) + validate_windows_binding(d)
        assert not errs, errs
        return d

    # Ratchet helper: qualified improvement only, explicit apply only, down only.
    d = ratchet_doc()
    before = copy.deepcopy(find_contract(d, 'dogfood:du /bin'))
    refused = False
    try:
        ratchet_contract(d, 'du /bin', 100.0, qualified=False, apply=True)
    except ContractError:
        refused = True
    ck(refused and find_contract(d, 'du /bin') == before,
       'known-bad ratchet without --qualified is refused unchanged')
    proposal = ratchet_contract(d, 'du /bin', 100.0, qualified=True, apply=False)
    ck(not proposal['applied'] and proposal['new_ceiling'] == 110.0
       and find_contract(d, 'du /bin') == before,
       'ratchet without explicit apply flag only proposes, never mutates')
    refused_obj = False
    try:
        ratchet_contract(d, 'du /bin', 70.0, qualified=True, apply=True)
    except ContractError as exc:
        refused_obj = 'aspirational objective' in str(exc)
    ck(refused_obj and find_contract(d, 'du /bin') == before,
       'known-bad ratchet at/below objective is refused unchanged')
    applied = ratchet_contract(d, 'du /bin', 100.0, qualified=True, apply=True,
                               evidence='self-test',
                               recorded_utc='2026-12-20T00:00:00Z',
                               recorded_sha='c' * 40)
    after = find_contract(d, 'dogfood:du /bin')
    ck(applied['applied'] and after['baseline'] == 100.0
       and after['ceiling'] == 110.0 and after['objective'] == 75.0
       and after['ceiling'] < before['ceiling']
       and 'qualified ratchet: self-test' in after['source']
       and after['recorded_utc'] == '2026-12-20T00:00:00Z'
       and after['recorded_sha'] == 'c' * 40
       and not validate_contract_doc(d),
       'qualified improvement ratchets baseline/ceiling down, objective fixed')
    before_pair = copy.deepcopy(find_contract(d, 'dogfood:du /bin'))
    pair_refused = False
    try:
        ratchet_contract(d, 'du /bin', 99.0, qualified=True, apply=True,
                         recorded_utc='2026-12-20T00:00:00Z')
    except ContractError as exc:
        pair_refused = 'both recorded_utc and recorded_sha' in str(exc)
    ck(pair_refused and find_contract(d, 'dogfood:du /bin') == before_pair,
       'known-bad half-stamped ratchet provenance is refused unchanged')
    d_noprov = ratchet_doc()
    ratchet_contract(d_noprov, 'du /bin', 100.0, qualified=True, apply=True)
    noprov = find_contract(d_noprov, 'dogfood:du /bin')
    ck(noprov['baseline'] == 100.0 and noprov['ceiling'] == 110.0
       and 'recorded_utc' not in noprov and 'recorded_sha' not in noprov
       and not validate_contract_doc(d_noprov),
       'applied ratchet without fresh pair clears stale provenance')
    for measured in (100.0, 100.01, 140.0):
        refused = False
        try:
            ratchet_contract(d, 'du /bin', measured, qualified=True, apply=True)
        except ContractError:
            refused = True
        ck(refused and find_contract(d, 'du /bin')['ceiling'] == 110.0,
           'known-bad ratchet at/above baseline %s cannot move ceiling up'
           % measured)
    # A2-2254: ratcheting the XFAIL contract moves recorded_emu_s with the
    # baseline (recorded_real_s physical provenance stays), and the result
    # still passes both validators including the windows/XFAIL binding.
    d = ratchet_doc()
    w3_before = copy.deepcopy(find_contract(d, 'dogfood:ls -al /'))
    w3_measure = round(float(w3_before['baseline']) - 1.0, 2)
    ratchet_contract(d, 'dogfood:ls -al /', w3_measure, qualified=True,
                     apply=True, evidence='self-test')
    w3_after = find_contract(d, 'dogfood:ls -al /')
    ck(w3_after['baseline'] == w3_measure
       and w3_after['recorded_emu_s'] == w3_measure
       and w3_after['recorded_real_s'] == w3_before['recorded_real_s']
       and w3_after['ceiling']
       == compute_ceiling(w3_measure, w3_after['tolerance_pct'], 's')
       and not validate_contract_doc(d)
       and not validate_windows_binding(d),
       'xfail ratchet moves recorded_emu with baseline, doc stays valid')
    d = ratchet_doc()
    rock_old = copy.deepcopy(find_contract(d, 'rock:perf-copyin-ram-600'))
    rock_res = ratchet_contract(d, 'rock:perf-copyin-ram-600', 8000,
                                qualified=True, apply=True)
    rock_new = find_contract(d, 'rock:perf-copyin-ram-600')
    ck(rock_res['applied'] and rock_new['baseline'] == 8000
       and rock_new['ceiling'] == 8656 and rock_new['objective'] == 7800
       and rock_new['ceiling'] < rock_old['ceiling']
       and not validate_contract_doc(d),
       'ROCK cycle contract ratchets down with qualified improvement')
    refused_rock_obj = False
    try:
        ratchet_contract(ratchet_doc(), 'rock:perf-copyin-ram-600', 7800,
                         qualified=True, apply=True)
    except ContractError as exc:
        refused_rock_obj = 'aspirational objective' in str(exc)
    ck(refused_rock_obj,
       'known-bad ROCK ratchet at objective is refused unchanged')

    bad = sum(1 for ok, _ in checks if not ok)
    for ok, what in checks:
        print('  %s %s' % ('ok  ' if ok else 'FAIL', what))
    if bad:
        print('os-dogfood-score: CONTRACT-TEST FAIL (%d/%d)' % (bad, len(checks)))
        return 1
    print('os-dogfood-score: CONTRACT-TEST PASS (%d checks)' % len(checks))
    return 0

def self_test():
    import tempfile

    temp_root = Path(__file__).resolve().parent.parent / 'build/tmp'
    temp_root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='a22179-dogfood-score-',
                                     dir=temp_root) as directory:
        root = Path(directory)
        legacy = legacy_self_test(root / 'legacy')
        fixtures = fixture_self_test(root / 'fixtures')
        contracts = contract_self_test()
        return int(bool(legacy or fixtures or contracts))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--run')
    ap.add_argument('--extract')
    ap.add_argument('--out')
    ap.add_argument('--contracts', default=None,
                    help='three-value perf contract JSON '
                         '(default: scripts/perf-contracts.json)')
    ap.add_argument('--strict', action='store_true')
    ap.add_argument('--allow-xfail', metavar='ISSUE', action='append',
                    default=[],
                    help='A2-2339: explicitly allow this XFAIL issue under '
                         '--strict (repeatable); unlisted XFAIL issues '
                         'fail the strict gate')
    ap.add_argument('--replay-fixed', action='store_true',
                    help='A2-1980: re-judge the two command-changed checks '
                         '(p2 grep, p2 strings) by host-replaying the fixed '
                         'gate commands against a retained extract (0 boots)')
    ap.add_argument('--self-test', action='store_true')
    ap.add_argument('--check-contracts', action='store_true',
                    help='A2-2179: validate objective/baseline/ceiling contracts')
    ap.add_argument('--require-fresh-baselines', action='store_true',
                    help='A2-2343: with --check-contracts, fail on stale '
                         'or missing recorded_utc/recorded_sha provenance')
    ap.add_argument('--ratchet', metavar='NAME',
                    help='A2-2179: propose/apply a downward-only ceiling ratchet')
    ap.add_argument('--measured', type=float, default=None,
                    help='qualified measured value for --ratchet')
    ap.add_argument('--qualified', action='store_true',
                    help='explicitly assert the measured improvement is qualified')
    ap.add_argument('--ratchet-apply', action='store_true',
                    help='explicit flag required to write the ratcheted contract')
    ap.add_argument('--evidence', default='',
                    help='optional qualification evidence recorded by --ratchet')
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if args.check_contracts:
        try:
            doc = load_contracts(args.contracts)
        except ContractError as exc:
            print('perf-contracts: FAIL %s' % exc, file=sys.stderr)
            return 1
        kinds = {}
        for c in doc['contracts']:
            kinds[c['kind']] = kinds.get(c['kind'], 0) + 1
        print('perf-contracts: PASS %d contracts (%s; max_tolerance=%.1f%%; schema=%s)'
              % (len(doc['contracts']),
                 ', '.join('%s=%d' % kv for kv in sorted(kinds.items())),
                 float(doc['max_tolerance_pct']), doc['schema']))
        # A2-2343: freshness is reported (and optionally enforced) here;
        # plain validation passes legacy rows without provenance.
        fresh_warnings = baseline_freshness_warnings(doc)
        for warning in fresh_warnings:
            print('perf-contracts: STALE %s' % warning, file=sys.stderr)
        if fresh_warnings:
            print('perf-contracts: %d baseline(s) stale/missing provenance '
                  '(max_age_days=%s)'
                  % (len(fresh_warnings),
                     doc.get('max_baseline_age_days',
                             DEFAULT_MAX_BASELINE_AGE_DAYS)), file=sys.stderr)
            if args.require_fresh_baselines:
                return 1
        return 0
    if args.ratchet_apply and not args.ratchet:
        ap.error('--ratchet-apply requires --ratchet')
    if args.ratchet:
        contract_path = Path(args.contracts) if args.contracts else CONTRACTS_PATH
        if args.measured is None:
            print('perf-ratchet: --ratchet requires --measured VALUE', file=sys.stderr)
            return 2
        try:
            doc = load_contracts(contract_path)
            stamp_utc = stamp_sha = None
            if args.ratchet_apply:
                stamp_utc, stamp_sha = qualification_stamp()
            res = ratchet_contract(doc, args.ratchet, args.measured,
                                   qualified=args.qualified,
                                   apply=args.ratchet_apply,
                                   evidence=args.evidence,
                                   recorded_utc=stamp_utc,
                                   recorded_sha=stamp_sha)
            if args.ratchet_apply:
                write_contracts_atomic(contract_path, doc)
        except ContractError as exc:
            print('perf-ratchet: REFUSED %s' % exc, file=sys.stderr)
            return 2
        print('perf-ratchet: %s %s baseline %s -> %s ceiling %s -> %s objective %s'
              % (res['name'], 'APPLIED' if res['applied'] else 'PROPOSED',
                 res['old_baseline'], res['new_baseline'],
                 res['old_ceiling'], res['new_ceiling'], res['objective']))
        if not args.ratchet_apply:
            print('perf-ratchet: proposal only; pass --ratchet-apply to write')
        return 0
    if not (args.run and args.extract and args.out):
        ap.error('--run/--extract/--out are required')
    try:
        contracts_doc = load_contracts(args.contracts)
    except ContractError as exc:
        print('os-dogfood-score: FAIL %s' % exc, file=sys.stderr)
        return 2

    s = Score()
    ex = args.extract
    p1 = read(os.path.join(ex, 'p1.log'))
    p2 = read(os.path.join(ex, 'p2.log'))
    p2sh = read(os.path.join(ex, 'p2-sh.log'))
    lat = read(os.path.join(ex, 'lat.log'))
    lat_time = read(os.path.join(ex, 'lat-time.log'))
    rc1 = parse_rc(p1)
    rc2 = parse_rc(p2)
    rcl = parse_rc(lat)
    done1 = 'P1-DONE' in (p1 or '')
    done2 = 'P2-DONE' in (p2 or '')
    done_tools = 'P2-TOOLS-DONE' in (p2 or '')
    done_tar = 'P2-TAR-DONE' in (p2 or '')
    done_sys = 'P2-SYS-DONE' in (p2 or '')
    sect = {}
    for name in ('quote', 'arith', 'var', 'loop', 'glob', 'stderr-null', 'wc', 'head',
                 'tail', 'sort', 'grep', 'cmp', 'pipe', 'catbig', 'sort2', 'comm', 'cut', 'tr',
                 'lsi', 'lsC', 'lsd', 'lsR', 'lsan', 'wcw', 'sortr', 'sortn', 'sortu',
                 'grepi', 'grepv', 'grepn'):
        sect[name] = done_tools
    for name in ('tar-cf', 'tar-tf', 'tar-a', 'tar-b',
                 'rgrepi', 'rgrepv', 'rgrepn', 'rgrepc', 'cutf', 'cutb',
                 'trd', 'trs', 'trc', 'trt', 'headn', 'headc', 'headd',
                 'tailn', 'tailc', 'taild', 'tarv', 'tarc'):
        sect[name] = done_tar
    for name in ('du', 'df', 'ps', 'id', 'which', 'lsslot', 'free', 'date', 'uname',
                 'uptime', 'dmesg', 'stat', 'grepc', 'find', 'strings', 'dus', 'dua',
                 'statn', 'statf', 'dusk'):
        sect[name] = done_sys
    donel = 'L-DONE' in (lat or '')

    def rc_check(pillar, key, text, expect_zero, done, suffix):
        got = text.get(key)
        label = 'p%s %s %s' % (pillar, key, suffix)
        if got is None and not done:
            s.add(pillar, label, 'UNRUN', 'script truncated before it')
            return
        ok = (got == 0) if expect_zero else (got is not None and got != 0)
        s.add(pillar, label, 'PASS' if ok else 'FAIL', 'rc=%s' % got)

    # ---------------- Pillar 1 ----------------
    for name in sorted(P1_ZERO):
        rc_check(1, name, rc1, True, done1, 'rc=0')
    for name in sorted(P1_NONZERO):
        rc_check(1, name, rc1, False, done1, 'refused')
    s.add(1, 'P1-DONE', 'PASS' if done1 else 'UNRUN', '')
    names = set(os.listdir(ex)) if os.path.isdir(ex) else set()
    for n in ('a', 'abcdefghijklmn', 'abcdefghijklmno', 'abcdefghijklmnop',
              'cogs-ab-bench.msh', 'abcdefghijklmnopqrstuvwxyzabc',
              'abcdefghijklmnopqrstuvwxyzabcd', 'empty-file', 'big-4k-plus',
              'MiXeD-Case.Name'):
        s.add(1, 'p1 exists %s' % n, 'PASS' if n in names else 'FAIL')
    big = os.path.join(ex, 'big-4k-plus')
    s.add(1, 'p1 big-4k-plus >4 KiB',
          'PASS' if os.path.exists(big) and os.path.getsize(big) > 4096 else 'FAIL',
          '%s B' % (os.path.getsize(big) if os.path.exists(big) else 'missing'))
    empty = os.path.join(ex, 'empty-file')
    s.add(1, 'p1 empty-file 0 B',
          'PASS' if os.path.exists(empty) and os.path.getsize(empty) == 0 else 'FAIL')
    cat = read(os.path.join(ex, 'p1-cat.out')) or ''
    s.add(1, 'p1 cat content', 'PASS' if cat.strip() == 'hello' else 'FAIL', repr(cat[:40]))
    # A2-1969 F7: the refusal must name EISDIR, not only exit nonzero.
    if 'eisdir' in rc1:
        err = read(os.path.join(ex, 'p1-eisdir.err')) or ''
        s.add(1, 'p1 eisdir message',
              'PASS' if 'Is a directory' in err else 'FAIL', repr(err.strip()[:40]))
    stat = read(os.path.join(ex, 'p1-stat.out')) or ''
    m = re.search(r'Access: \((\d{4})', stat)
    s.add(1, 'p1 chmod 755 took effect', 'PASS' if m and m.group(1) == '0755' else 'FAIL',
          m.group(1) if m else stat.splitlines()[0] if stat else '')

    # ---------------- Pillar 2 ----------------
    for name in sorted(P2_CHECKS):
        rc_check(2, name, rc2, True, sect.get(name, done2), 'rc=0')
    # A2-1980: `ls no-such-file 2>/dev/null` must fail (rc=1, ENOENT) *and*
    # the shell must survive it -- the old rc=0 expectation was unsatisfiable
    # for a command whose whole point is the failing exit.  P2-TOOLS-DONE
    # proves the section continued past it.
    got_sn = rc2.get('stderr-null')
    if got_sn is None and not done_tools:
        s.add(2, 'p2 stderr-null rc=1', 'UNRUN', 'script truncated before it')
    else:
        s.add(2, 'p2 stderr-null rc=1',
              'PASS' if got_sn == 1 and done_tools else 'FAIL',
              'rc=%s tools_done=%s' % (got_sn, done_tools))
    s.add(2, 'P2-TOOLS-DONE', 'PASS' if done_tools else 'UNRUN', '')
    s.add(2, 'P2-TAR-DONE', 'PASS' if done_tar else 'UNRUN', '')
    s.add(2, 'P2-SYS-DONE', 'PASS' if done_sys else 'UNRUN', '')
    for name in sorted(P2_SH_CHECKS):
        ok = ('P2 %s ran' % name) in (p2sh or '')
        if not ok and not done2 and not (p2sh or ''):
            s.add(2, 'p2 %s ran' % name, 'UNRUN', 'shell script did not run')
        else:
            s.add(2, 'p2 %s ran' % name, 'PASS' if ok else 'FAIL',
                  (p2sh or '').strip()[:60])
    s.add(2, 'P2-DONE', 'PASS' if done2 else 'UNRUN', '')
    for f, want in (('p2-quote.out', "it's quoted"), ('p2-arith.out', '14'),
                    ('p2-var.out', 'dogfood'), ('p2-head.out', '1'),
                    ('p2-tail.out', '3'), ('p2-if.out', 'yes'),
                    ('p2-arith2.out', '14'), ('p2-var2.out', 'dogfood'),
                    ('p2-quote2.out', "it's quoted")):
        got = (read(os.path.join(ex, f)) or '').strip()
        s.add(2, 'p2 %s == %r' % (f, want), 'PASS' if got == want else 'FAIL', repr(got[:40]))
    for f, want in (('p2-for.out', ['1', '2', '3']), ('p2-for2.out', ['1', '2', '3'])):
        got = (read(os.path.join(ex, f)) or '').split()
        s.add(2, 'p2 %s == 1,2,3' % f, 'PASS' if got == want else 'FAIL', repr(got[:5]))
    glob = read(os.path.join(ex, 'p2-glob.out')) or ''
    s.add(2, 'p2 glob lists 4 files', len(glob.split()) >= 4, '%d' % len(glob.split()))
    p = (read(os.path.join(ex, 'p2-pipe.out')) or '').strip()
    s.add(2, 'p2 pipe bytes >4096', p.isdigit() and int(p) > 4096, p)
    s.add(2, 'p2 sorted a,b,c', (read(os.path.join(ex, 'p2-sorted')) or '').split() == ['a', 'b', 'c'])
    # A2-2249: content assertions for the option forms above (the A2-2233
    # audit found wc/sort/grep/du scored rc-only; rc alone cannot prove
    # the flag changed the output).
    s.add(2, 'p2 sort -r c,b,a', (read(os.path.join(ex, 'p2-sortr.out')) or '').split() == ['c', 'b', 'a'])
    s.add(2, 'p2 sort -n 2,10,10', (read(os.path.join(ex, 'p2-sortn.out')) or '').split() == ['2', '10', '10'])
    # A2-2800: sort -u is lexical (GNU): 10 before 2; -n -u would be 2,10.
    s.add(2, 'p2 sort -u 2,10', (read(os.path.join(ex, 'p2-sortu.out')) or '').split() == ['10', '2'])
    # A2-2800: wc prints "<count> <name>"; the file name must not be read as
    # a second count (p2-for.out contains a digit).
    wcw = (read(os.path.join(ex, 'p2-wcw.out')) or '').split()[:1]
    s.add(2, 'p2 wc -w == 3', wcw == ['3'], repr(wcw))
    s.add(2, 'p2 grep -i quoted', 'quoted' in (read(os.path.join(ex, 'p2-grepi.out')) or ''))
    s.add(2, 'p2 grep -v keeps 1,3', (read(os.path.join(ex, 'p2-grepv.out')) or '').split() == ['1', '3'])
    s.add(2, 'p2 grep -n quoted', bool(re.search(r'(?m)^\d+:.*quoted',
             read(os.path.join(ex, 'p2-grepn.out')) or '')))
    s.add(2, 'p2 ls -i names file', 'p2-for.out' in (read(os.path.join(ex, 'p2-lsi.out')) or ''))
    s.add(2, 'p2 ls -C lists sub', 'sub' in (read(os.path.join(ex, 'p2-lsC.out')) or '').split())
    s.add(2, 'p2 ls -d nest', (read(os.path.join(ex, 'p2-lsd.out')) or '').strip() == 'nest')
    s.add(2, 'p2 ls -R finds moved.txt', 'moved.txt' in (read(os.path.join(ex, 'p2-lsR.out')) or ''))
    # A2-2800: POSIX ls -a shows both . and .. (lsx synthesizes them when the
    # directory stream, as on the direct kernel, does not yield them).
    lsan = (read(os.path.join(ex, 'p2-lsan.out')) or '').split()
    s.add(2, 'p2 ls -an has dots', '.' in lsan and '..' in lsan)
    dus = [ln for ln in (read(os.path.join(ex, 'p2-dus.out')) or '').splitlines() if ln.strip()]
    s.add(2, 'p2 du -s one tarin line', len(dus) == 1 and 'tarin' in dus[0], repr(dus[:2]))
    s.add(2, 'p2 du -a lists tarin/a.txt', 'tarin/a.txt' in (read(os.path.join(ex, 'p2-dua.out')) or ''))
    # A2-2380: backfill content asserts for pre-A2-2249 forms that were
    # rc-only (A2-2367 cross-cutting finding 1).  rc alone cannot prove
    # the flag/operand produced the right bytes.
    # A2-2800: first token only (GNU wc's count before the file name).
    wcl = (read(os.path.join(ex, 'p2-wcl.out')) or '').split()[:1]
    s.add(2, 'p2 wc -l == 3', wcl == ['3'], repr(wcl))
    wcc = (read(os.path.join(ex, 'p2-wcc.out')) or '').split()[:1]
    s.add(2, 'p2 wc -c == 6', wcc == ['6'], repr(wcc))
    s.add(2, 'p2 grep quoted', 'quoted' in (read(os.path.join(ex, 'p2-grep.out')) or ''))
    grepc = (read(os.path.join(ex, 'p2-grepc.out')) or '').strip()
    s.add(2, 'p2 grep -c hello == 1', grepc == '1', repr(grepc[:40]))
    s.add(2, 'p2 cut -c1 == 1,2,3', (read(os.path.join(ex, 'p2-cut.out')) or '').split() == ['1', '2', '3'])
    s.add(2, 'p2 tr a-zA-Z == B,C,A', (read(os.path.join(ex, 'p2-tr.out')) or '').split() == ['B', 'C', 'A'])
    s.add(2, 'p2 du lists tarin', 'tarin' in (read(os.path.join(ex, 'p2-du.out')) or ''))
    s.add(2, 'p2 stat names p2-catbig.out', 'p2-catbig.out' in (read(os.path.join(ex, 'p2-stat.out')) or ''))
    catbig = read(os.path.join(ex, 'p2-catbig.out')) or ''
    s.add(2, 'p2 catbig >4096 + hello',
          len(catbig.encode('utf-8', 'replace')) > 4096 and catbig.rstrip().endswith('hello'),
          '%d bytes' % len(catbig))
    # A2-2448: content assertions for the A2-2440 dogfood option gaps
    # (rgrep/cut/tr/head/tail/tar/stat/du must emit the option's bytes, not
    # only exit 0).
    s.add(2, 'p2 rgrep -i quoted',
          'quoted' in (read(os.path.join(ex, 'p2-rgrepi.out')) or ''))
    s.add(2, 'p2 rgrep -v keeps 1,3',
          (read(os.path.join(ex, 'p2-rgrepv.out')) or '').split() == ['1', '3'])
    s.add(2, 'p2 rgrep -n quoted',
          bool(re.search(r'(?m)^\d+:.*quoted',
                         read(os.path.join(ex, 'p2-rgrepn.out')) or '')))
    s.add(2, 'p2 rgrep -c a == 1',
          (read(os.path.join(ex, 'p2-rgrepc.out')) or '').strip() == '1')
    s.add(2, 'p2 cut -f 2 == b',
          (read(os.path.join(ex, 'p2-cutf.out')) or '').strip() == 'b')
    s.add(2, 'p2 cut -b 1-2 == it',
          (read(os.path.join(ex, 'p2-cutb.out')) or '').strip() == 'it')
    s.add(2, 'p2 tr -d a == b,c',
          (read(os.path.join(ex, 'p2-trd.out')) or '').split() == ['b', 'c'])
    s.add(2, 'p2 tr -s a == ab',
          (read(os.path.join(ex, 'p2-trs.out')) or '').strip() == 'ab')
    s.add(2, 'p2 tr -c a == aaaxx',
          (read(os.path.join(ex, 'p2-trc.out')) or '').strip() == 'aaaxx')
    s.add(2, 'p2 tr -t abc xy == y,c,x',
          (read(os.path.join(ex, 'p2-trt.out')) or '').split() == ['y', 'c', 'x'])
    s.add(2, 'p2 head -n 2 == 1,2',
          (read(os.path.join(ex, 'p2-headn.out')) or '').split() == ['1', '2'])
    s.add(2, 'p2 head -c 2 == 1',
          (read(os.path.join(ex, 'p2-headc.out')) or '') == '1\n')
    s.add(2, 'p2 head default == 1,2,3',
          (read(os.path.join(ex, 'p2-headd.out')) or '').split() == ['1', '2', '3'])
    s.add(2, 'p2 tail -n 2 == 2,3',
          (read(os.path.join(ex, 'p2-tailn.out')) or '').split() == ['2', '3'])
    s.add(2, 'p2 tail -c 2 == 3',
          (read(os.path.join(ex, 'p2-tailc.out')) or '') == '3\n')
    s.add(2, 'p2 tail default == 1,2,3',
          (read(os.path.join(ex, 'p2-taild.out')) or '').split() == ['1', '2', '3'])
    tarv = read(os.path.join(ex, 'p2-tarv.out')) or ''
    s.add(2, 'p2 tar -tvf lists names',
          'tarin/a.txt' in tarv and 'tarin/sub/b.txt' in tarv)
    s.add(2, 'p2 tar -xf -C extracted == one',
          (read(os.path.join(ex, 'p2-tarc.out')) or '').strip() == 'one')
    s.add(2, 'p2 stat -c %n names file',
          'p2-catbig.out' in (read(os.path.join(ex, 'p2-statn.out')) or ''))
    s.add(2, 'p2 stat -c %F regular file',
          (read(os.path.join(ex, 'p2-statf.out')) or '').strip() == 'regular file')
    dusk = [ln for ln in (read(os.path.join(ex, 'p2-dusk.out')) or '').splitlines()
            if ln.strip()]
    s.add(2, 'p2 du -sk tarin summary',
          len(dusk) == 1 and dusk[0].split()[0].isdigit()
          and 'tarin' in dusk[0])
    s.add(2, 'p2 tarlist paths', 'tarin/a.txt' in (read(os.path.join(ex, 'p2-tarlist.out')) or ''))
    uname = read(os.path.join(ex, 'p2-uname.out')) or ''
    s.add(2, 'p2 uname Wozix', 'Wozix' in uname, uname.strip()[:60])
    s.add(2, 'p2 which ls', 'ls' in (read(os.path.join(ex, 'p2-which.out')) or ''))
    s.add(2, 'p2 find tarin', 'tarin' in (read(os.path.join(ex, 'p2-find.out')) or ''))
    s.add(2, 'p2 strings hello', 'hello' in (read(os.path.join(ex, 'p2-strings.out')) or ''))
    if args.replay_fixed:
        replay_fixed_checks(s, ex)
        sys.stderr.write('os-dogfood-score: --replay-fixed: p2 grep/strings re-judged '
                         'from retained fixtures (host replay, 0 boots)\n')

    # ---------------- Pillar 3 ----------------
    def val(f):
        return (read(os.path.join(ex, f)) or '').strip()
    s.add(3, 'p3 typed', 'PASS' if val('p3-typed.txt') == 'p3-typed' else 'FAIL')
    s.add(3, 'p3 col-0 delete', 'PASS' if val('p3-col0.txt') == 'p3-col0' else 'FAIL')
    s.add(3, 'p3 eol delete ran lsslot', 'PASS' if len(val('p3-eol.txt')) > 0 else 'FAIL')
    s.add(3, 'p3 mid-line delete ran lsslot', 'PASS' if len(val('p3-mid.txt')) > 0 else 'FAIL')
    s.add(3, 'p3 ^U killed line, ran ctrlu', 'PASS' if val('p3-ctrlu.txt') == 'p3-ctrlu' else 'FAIL')
    s.add(3, 'p3 ^U nokill absent', 'PASS' if not os.path.exists(os.path.join(ex, 'p3-nokill.txt')) else 'FAIL')
    s.add(3, 'p3 tab completion ran lsslot', 'PASS' if len(val('p3-tab.txt')) > 0 else 'FAIL')
    wrap = '012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789'
    s.add(3, 'p3 90-char line wrap', 'PASS' if val('p3-wrap.txt') == wrap else 'FAIL',
          repr(val('p3-wrap.txt')[:30]))
    s.add(3, 'p3 history rerun twice', 'PASS' if val('p3-hist.txt').splitlines().count('p3-hist') == 2 else 'FAIL',
          repr(val('p3-hist.txt')[:40]))
    s.add(3, 'p3 uptime captured', 'PASS' if len(val('p3-uptime.txt')) > 0 else 'FAIL',
          val('p3-uptime.txt')[:40])
    for t in ('less', 'more', 'top', 'ed', 'evi', 'ctrlc'):
        ok = val('p3-%s.txt' % t) == 'p3-after-%s' % t
        s.add(3, 'p3 %s clean exit' % t, 'PASS' if ok else 'FAIL', val('p3-%s.txt' % t)[:30])
    # A2-1945 F1: the probe script is separate, so a reserved-word regression
    # fails here cleanly instead of aborting Pillar 2 (A2-1928: 22 UNRUN).
    f1 = val('p3-f1.txt')
    f1_ok = 'F1-AFTER' in f1 and 'F1-DONE' in f1
    s.add(3, 'p3 F1 reserved-word survives', 'PASS' if f1_ok else 'FAIL',
          f1.strip()[:40] or 'script died silently (A2-1928 F1)')

    # ---------------- Pillar 4 ----------------
    try:
        with open(os.path.join(args.run, 'result.json')) as f:
            result = json.load(f)
    except OSError:
        result = {}
    marks = {}
    for entry in result.get('marks', []):
        v = int(entry[0])
        if v not in marks:
            marks[v] = float(entry[1])
    clock = float(result.get('cpu_clock', 1021800))
    records, timing_error = parse_time_records(lat_time)
    if timing_error is not None:
        times = [None] * len(records)
        users = [None] * len(records)
    else:
        times = [record['real'] for record in records]
        users = [record['user'] for record in records]
    lat_rows = []
    for i, (lo, hi, label, rcname, table_objective) in enumerate(
            list(WINDOWS) + [CALIBRATION]):
        contract = find_contract(contracts_doc, 'dogfood:' + label)
        rc = rcl.get(rcname)
        cycles = wall = None
        if lo in marks and hi in marks:
            cycles = round((marks[hi] - marks[lo]) * clock)
            wall = cycles / 1023000.0
        real = times[i] if i < len(times) else None
        user = users[i] if i < len(users) else None
        # A2-1945 F2: status gates the true command latency (guest real);
        # the wrapper-inflated window is reported, not used as the gate.
        # A2-2092/A2-2179: known issue XFAIL is bounded by the qualified
        # baseline; all three contract values are recorded per workload.
        ceiling_hook = None
        if contract.get('xfail_issue'):
            ceiling_hook = {
                'kind': 'xfail',
                'issue': contract['xfail_issue'],
                'objective_s': contract['objective'],
                'baseline_s': contract['baseline'],
                'tolerance_pct': contract['tolerance_pct'],
                'ceiling_s': contract['ceiling'],
                'recorded_real_s': contract.get('recorded_real_s'),
                'recorded_emu_s': contract.get('recorded_emu_s'),
            }
        status, objective_met, reason = latency_verdict(contract, rc, wall, real)
        detail = ('rc=%s wall=%s real=%s objective=%s baseline=%s tol=%s%% ceiling=%s'
                  % (rc,
                     '%.2f' % wall if wall is not None else 'missing',
                     real if real is not None else 'missing',
                     contract['objective'], contract['baseline'],
                     contract['tolerance_pct'], contract['ceiling']))
        if reason:
            detail += ' (%s)' % reason
        if status == 'XFAIL' and ceiling_hook is not None:
            detail += ' xfail=%s recorded_real=%ss recorded_emu=%ss' % (
                ceiling_hook['issue'], ceiling_hook['recorded_real_s'],
                ceiling_hook['recorded_emu_s'])
        metric = contract.get('metric') or (
            'internal_command_time_s' if label == 'wraptime'
            else 'guest_time_p_real')
        metric_semantics = contract.get('metric_semantics') or (
            'guest time -p real')
        lat_rows.append({
            'window': i, 'label': label, 'contract_name': contract['name'],
            'metric': metric, 'metric_semantics': metric_semantics,
            'rc': rc, 'cycles': cycles, 'wall_s': wall,
            'objective_s': contract['objective'],
            'baseline_s': contract['baseline'],
            'tolerance_pct': contract['tolerance_pct'],
            'ceiling_s': contract['ceiling'],
            'budget_s': contract['ceiling'],
            'qualified_by': contract['qualified_by'],
            'guest_real_s': real, 'guest_user_s': user,
            'overhead_s': round(wall - real, 2) if (wall is not None and real is not None) else None,
            'objective_met': objective_met,
            'verdict_reason': reason,
            'ceiling_hook': ceiling_hook,
            'status': status,
        })
        s.add(4, 'p4 %s' % label, status, detail)
    # A2-1945 F2: the W15 window prices the harness wrapper (its guest real
    # is a bare `true`); window-minus-wrapper is the second command estimate.
    cal = lat_rows[-1]
    calibrated = cal['wall_s'] is not None and cal['guest_real_s'] is not None
    wrapper = round(cal['wall_s'] - cal['guest_real_s'], 2) if calibrated else None
    for r in lat_rows:
        r['wrapper_s'] = wrapper
        r['command_est_s'] = (round(r['wall_s'] - wrapper, 2)
                              if r['wall_s'] is not None and wrapper is not None else None)

    counts = s.counts()
    fails = [r for r in s.rows if r[2] == 'FAIL']
    xfailed = sum(1 for r in lat_rows if r['status'] == 'XFAIL')
    # A2-2339: strictness is explicit per issue.  Unallowed XFAIL rows
    # fail --strict; allowed ones are recorded, still bounded by baseline.
    unallowed_xfail = unallowed_xfail_issues(lat_rows, args.allow_xfail)

    lines = []
    lines.append('A2-1928 4-Pillar Wozix OS Dogfood — RC4 scoreboard')
    lines.append('=' * 64)
    lines.append('checks: %d   PASS: %d   FAIL: %d   SLOW: %d   XFAIL: %d   UNRUN: %d   SKIP: %d'
                 % (len(s.rows), counts.get('PASS', 0), len(fails), counts.get('SLOW', 0),
                    xfailed, counts.get('UNRUN', 0), counts.get('SKIP', 0)))
    lines.append('')
    for pillar, title in ((1, 'Pillar 1 VFS/POSIX invariants'),
                          (2, 'Pillar 2 coreutils & shell edges'),
                          (3, 'Pillar 3 local console UX ($C000 -> mshwrap -> msh.real)'),
                          (4, 'Pillar 4 workload latency (guest time -p real; EMU window diagnostic)')):
        rows = [r for r in s.rows if r[0] == pillar]
        p = sum(1 for r in rows if r[2] == 'PASS')
        lines.append('%s: %d/%d PASS' % (title, p, len(rows)))
        if pillar == 4:
            lines.append('  contract: objective = aspirational target; baseline = last qualified measured;')
            lines.append('  ceiling = baseline + bounded tolerance (<=%s%% per contract table); ceiling gates guest_s'
                         % contracts_doc['max_tolerance_pct'])
            lines.append('  XFAIL only for objective < real <= baseline; past baseline is FAIL')
            if xfailed:
                lines.append('  XFAIL under --strict requires --allow-xfail <issue>; '
                             'unallowed: %s' % (', '.join(unallowed_xfail) or 'none'))
            lines.append('  wraps = W15 window - W15 real (the harness wrapper);'
                         ' est_cmd = wall_s - wraps (independent estimate)' if wrapper is not None
                         else '  wraps = n/a (W15 calibration absent)')
            lines.append('  W15 metric: internal_command_time_s (retained A2-2926 '
                         'command-only time -p real; excludes prompt/wrapper); '
                         'external host monotonic prompt-to-prompt and paired '
                         'cycles: scripts/wraptime-ratchet.json')
        for _, name, st, detail in rows:
            if st != 'PASS':
                lines.append('  %-5s %s %s' % (st, name, detail))
    lines.append('')
    lines.append('%-14s %10s %8s %8s %8s %8s %6s %8s %8s %8s %8s %8s  %s' % (
        'command', 'cycles', 'wall_s', 'guest_s', 'objective', 'baseline', 'tol%',
        'ceiling', 'overhd_s', 'wraps', 'est_cmd', 'base', 'status'))
    def f2(v):
        return '%.2f' % v if v is not None else '-'
    for r in lat_rows:
        lines.append('%-14s %10s %8s %8s %8s %8s %6s %8s %8s %8s %8s %8s  %s' % (
            r['label'],
            r['cycles'] if r['cycles'] is not None else 'MISSING',
            f2(r['wall_s']) if r['wall_s'] is not None else 'MISSING',
            r['guest_real_s'] if r['guest_real_s'] is not None else '-',
            f2(r['objective_s']), f2(r['baseline_s']),
            ('%.1f' % r['tolerance_pct']), f2(r['ceiling_s']),
            f2(r['overhead_s']), f2(r['wrapper_s']), f2(r['command_est_s']),
            'miss' if (r['objective_met'] is False and r['status'] == 'PASS') else '-',
            r['status']))
    objective_misses = [r['label'] for r in lat_rows
                        if r['status'] == 'PASS' and r['objective_met'] is False]
    if objective_misses:
        lines.append('within-ceiling objective misses: %s' % ', '.join(objective_misses))
    for r in lat_rows:
        hook = r.get('ceiling_hook')
        if hook is not None:
            lines.append('ceiling hook: %s objective=%.2fs baseline=%.2fs '
                         'tolerance=%.1f%% ceiling=%.2fs recorded_real=%.2fs '
                         'recorded_emu=%.2fs issue=%s status=%s'
                         % (r['label'], hook['objective_s'], hook['baseline_s'],
                            hook['tolerance_pct'], hook['ceiling_s'],
                            hook['recorded_real_s'], hook['recorded_emu_s'],
                            hook['issue'], r['status']))
    lines.append('')
    lines.append('FAILing checks: %d' % len(fails))
    for _, name, st, detail in fails:
        lines.append('  %-5s %s %s' % (st, name, detail))
    text = '\n'.join(lines) + '\n'
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, 'scoreboard.txt'), 'w') as f:
        f.write(text)
    with open(os.path.join(args.out, 'scoreboard.json'), 'w') as f:
        json.dump({'counts': counts, 'rows': s.rows, 'latency': lat_rows,
                   'perf_contract_schema': contracts_doc['schema'],
                   'max_tolerance_pct': contracts_doc['max_tolerance_pct'],
                   'objective_misses': objective_misses,
                   'allowed_xfail': list(args.allow_xfail or []),
                   'unallowed_xfail': unallowed_xfail,
                   'timing_error': timing_error,
                   'mame_boots': 0}, f, indent=1)
    print(text, end='')

    bad = sum(counts.get(status, 0) for status in ('FAIL', 'SLOW', 'UNRUN', 'SKIP'))
    # A2-2339: an XFAIL row is gate-visible under --strict unless its exact
    # issue was allowed; past-baseline deterioration is already FAIL above,
    # so --allow-xfail can never excuse it.  Non-strict stays exit 0
    # (diagnostic mode) but the scoreboard records FAIL/XFAIL verdicts.
    bad += sum(1 for r in lat_rows
               if r['status'] == 'XFAIL'
               and ((r.get('ceiling_hook') or {}).get('issue') or 'unknown')
               in unallowed_xfail)
    return 1 if (args.strict and bad) else 0


if __name__ == '__main__':
    sys.exit(main())
