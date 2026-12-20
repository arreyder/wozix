#!/usr/bin/env python3
"""wozix-ota-fsm -- HOST reference A/B OTA lifecycle state machine (A2-2192).

This is the executable host oracle for the guest ``sysupdate`` / boot-selector
lifecycle described in docs/architecture/wozix-ota-guest.md.  The manifest/2
format, Ed25519 verification, BCB byte layout and per-boot selector remain
owned by the canonical ``wozix-sysupdate.py`` tool; this module calls those
functions rather than duplicating crypto or wire formats.

It models the persistent 512-byte BCB across whole update cycles:

  init -> stage (verified image -> inactive slot pending, tries=3)
       -> boot (pending tries decrement; automatic rollback after 3)
       -> commit (booted slot good/active, min_rollback raised)
       -> recovery (no bootable slot; corrupt BCB rejected)

CLI:
    wozix-ota-fsm.py simulate --scenario FILE [--out FILE]

Scenario schema (``wozix-ota-sim/1``, paths relative to the scenario file):

    {"schema":"wozix-ota-sim/1","name":"...","active":"A",
     "steps":[
       {"op":"stage","manifest":"m.json","image":"i.hdv","slot":"B",
        "pubkey":"release.pub","expect":"ok"},
       {"op":"boot","expect":"B"},
       {"op":"commit","expect":"ok"}
     ]}

Exit: 0 scenario expectations met, 1 mismatch/refusal, 2 usage/schema error.
``simulate --out`` writes atomically and refuses to overwrite the scenario
file (A2-2484); ``Device.boot`` validates BCB metadata atomically before
committing its selection.
HOST only: never touches a card, serial device, MAME or Docker.
"""
import argparse
import copy
import importlib.util
import json
import os
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def _load_canonical():
    path = HERE / "wozix-sysupdate.py"
    spec = importlib.util.spec_from_file_location("wozix_sysupdate", path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


su = _load_canonical()
SLOTS = su.SLOTS
ST_EMPTY, ST_PENDING, ST_GOOD, ST_BAD = (
    su.ST_EMPTY, su.ST_PENDING, su.ST_GOOD, su.ST_BAD)
ST_NAMES = su.ST_NAMES
SCENARIO_SCHEMA = "wozix-ota-sim/1"
MAX_SCENARIO_BYTES = 1 << 20
RESULT_SCHEMA = "wozix-ota-sim-result/1"


def _json_no_duplicates(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise ValueError("duplicate JSON key %r" % key)
        out[key] = value
    return out


def _json_reject_constant(name):
    raise ValueError("non-finite JSON constant %s" % name)


class FsmError(Exception):
    """A refused state-machine operation."""


def initial_bcb(active="A"):
    """Fresh BCB exactly matching canonical ``wozix-sysupdate bcb-init``."""
    try:
        act = SLOTS.index(su.check_slot(active))
    except su.Fail as exc:
        raise FsmError(str(exc))
    slots = [{"state": ST_EMPTY, "tries": 0, "rbi": 0,
              "sha256": "00" * 32} for _ in SLOTS]
    slots[act] = {"state": ST_GOOD, "tries": 0, "rbi": 0, "sha256": "00" * 32}
    return {"active": act, "booted": su.BOOTED_NONE,
            "min_rollback": 0, "slots": slots}


class Device:
    """One A/B OTA device with a persistent canonical BCB."""

    def __init__(self, bcb=None, trace=None):
        self.bcb = copy.deepcopy(bcb) if bcb is not None else initial_bcb()
        self.trace = list(trace) if trace else []
        self._check_bcb()

    @classmethod
    def initial(cls, active="A"):
        return cls(initial_bcb(active))

    @classmethod
    def from_bcb_bytes(cls, raw):
        try:
            b = su.bcb_unpack(raw)
        except su.Fail as exc:
            raise FsmError("invalid BCB: %s" % exc)
        dev = cls(b)
        dev._check_metadata()
        return dev

    def _check_bcb(self, bcb=None):
        """Canonical round-trip check (closed state, CRC, field ranges)."""
        obj = self.bcb if bcb is None else bcb
        try:
            raw = su.bcb_pack(obj)
            back = su.bcb_unpack(raw)
        except (su.Fail, KeyError, TypeError, ValueError, struct.error) as exc:
            raise FsmError("invalid BCB: %s" % exc)
        if back != obj:
            raise FsmError("BCB does not round-trip through canonical format")

    def _check_metadata(self, bcb=None):
        """Check canonical rollback/boot metadata invariants."""
        obj = self.bcb if bcb is None else bcb
        try:
            su.validate_bcb_metadata(obj)
        except su.Fail as exc:
            raise FsmError(str(exc))

    def bcb_bytes(self):
        return su.bcb_pack(self.bcb)

    def bcb_hex(self):
        return self.bcb_bytes().hex()

    def view(self):
        return su.bcb_view(self.bcb)

    def invariants(self):
        """Return reachable-state invariant violations (empty list is good)."""
        bad = []
        b = self.bcb
        if b["active"] not in (0, 1):
            bad.append("active slot out of range")
        for i, s in enumerate(b["slots"]):
            name = SLOTS[i]
            if s["state"] not in ST_NAMES:
                bad.append("%s state invalid" % name)
            if not 0 <= s["tries"] <= su.MAX_TRIES:
                bad.append("%s tries out of range" % name)
            if s["state"] in (ST_EMPTY, ST_GOOD, ST_BAD) and s["tries"] != 0:
                bad.append("%s tries must be 0 in %s state" % (name, ST_NAMES[s["state"]]))
        pending = [s for s in b["slots"] if s["state"] == ST_PENDING]
        if len(pending) > 1:
            bad.append("more than one pending slot")
        if b["active"] in (0, 1):
            act = b["slots"][b["active"]]
            if act["state"] != ST_GOOD or act["tries"] != 0:
                bad.append("active slot %s is not good/tries=0" % SLOTS[b["active"]])
            if act["rbi"] != b["min_rollback"]:
                bad.append("min_rollback %d != active rbi %d"
                           % (b["min_rollback"], act["rbi"]))
        for i, s in enumerate(b["slots"]):
            if s["state"] == ST_PENDING and s["rbi"] < b["min_rollback"]:
                bad.append("pending slot %s rbi %d < min_rollback %d"
                           % (SLOTS[i], s["rbi"], b["min_rollback"]))
        if b["booted"] != su.BOOTED_NONE:
            if b["booted"] not in (0, 1):
                bad.append("booted slot out of range")
            elif b["slots"][b["booted"]]["state"] not in (ST_PENDING, ST_GOOD):
                bad.append("booted slot %s is %s"
                           % (SLOTS[b["booted"]],
                              ST_NAMES.get(b["slots"][b["booted"]]["state"],
                                           b["slots"][b["booted"]]["state"])))
        return bad

    def stage(self, manifest_path, image_path, slot, pub=None, keyring=None):
        """Verify a signed manifest/image and mark the inactive slot pending.

        Failure is atomic: the BCB is unchanged and FsmError is raised.
        """
        try:
            m = su.load_manifest(str(manifest_path))
            kr = None
            if keyring is not None:
                kr = keyring if isinstance(keyring, dict) else su.load_keyring(str(keyring))
            whole = su.verify_manifest(m, str(image_path), slot, pub=pub,
                                       bcb=self.bcb, keyring=kr)
            idx = SLOTS.index(su.check_slot(slot))
        except (su.Fail, OSError) as exc:
            self.trace.append({"op": "stage", "slot": slot,
                               "result": "refused", "error": str(exc)})
            raise FsmError(str(exc))
        new_bcb = copy.deepcopy(self.bcb)
        new_bcb["slots"][idx] = {
            "state": ST_PENDING, "tries": su.MAX_TRIES,
            "rbi": m["release"]["rollback_index"], "sha256": whole}
        self._check_bcb(new_bcb)
        self._check_metadata(new_bcb)
        self.bcb = new_bcb
        event = {
            "op": "stage", "slot": slot, "result": "ok",
            "rbi": m["release"]["rollback_index"], "sha256": whole,
            "tries": su.MAX_TRIES,
            "state": su.bcb_view(self.bcb)["slots"][slot]["state"],
        }
        self.trace.append(event)
        return event

    def boot(self):
        """Run one boot-selector decision, persisting writes like bcb-boot.

        Failure is atomic: invalid rollback/boot metadata is refused before
        and after selection, and the BCB is unchanged on refusal.
        """
        self._check_metadata()
        new_bcb = copy.deepcopy(self.bcb)
        selected = su.boot_select(new_bcb)
        self._check_bcb(new_bcb)
        self._check_metadata(new_bcb)
        self.bcb = new_bcb
        event = {
            "op": "boot",
            "selected": None if selected is None else SLOTS[selected],
            "recovery": selected is None,
            "active": SLOTS[self.bcb["active"]],
            "booted": None if self.bcb["booted"] == su.BOOTED_NONE else SLOTS[self.bcb["booted"]],
            "tries": {SLOTS[i]: self.bcb["slots"][i]["tries"] for i in (0, 1)},
            "states": {SLOTS[i]: ST_NAMES[self.bcb["slots"][i]["state"]]
                       for i in (0, 1)},
        }
        self.trace.append(event)
        return event

    def commit(self):
        """Commit the booted slot as good/active and raise min_rollback.

        Failure is atomic: the BCB is unchanged and FsmError is raised.
        """
        self._check_metadata()
        i = self.bcb["booted"]
        if i == su.BOOTED_NONE or self.bcb["slots"][i]["state"] not in (ST_PENDING, ST_GOOD):
            msg = "nothing booted to commit"
            self.trace.append({"op": "commit", "result": "refused", "error": msg})
            raise FsmError(msg)
        new_bcb = copy.deepcopy(self.bcb)
        s = new_bcb["slots"][i]
        s["state"], s["tries"] = ST_GOOD, 0
        new_bcb["active"] = i
        new_bcb["min_rollback"] = max(new_bcb["min_rollback"], s["rbi"])
        self._check_bcb(new_bcb)
        self._check_metadata(new_bcb)
        self.bcb = new_bcb
        event = {
            "op": "commit", "result": "ok", "active": SLOTS[i],
            "booted": SLOTS[i], "min_rollback": self.bcb["min_rollback"],
            "rbi": s["rbi"],
        }
        self.trace.append(event)
        return event


# --- scenario runner / CLI ----------------------------------------------------

def _schema_error(msg):
    raise FsmError("scenario: %s" % msg)


def validate_scenario(doc):
    if not isinstance(doc, dict):
        _schema_error("not an object")
    allowed = {"schema", "name", "active", "steps"}
    extra = set(doc) - allowed
    if extra:
        _schema_error("unknown keys %s" % sorted(extra))
    if doc.get("schema") != SCENARIO_SCHEMA:
        _schema_error("schema must be %s" % SCENARIO_SCHEMA)
    if not isinstance(doc.get("name"), str) or not doc["name"]:
        _schema_error("name must be a non-empty string")
    if doc.get("active", "A") not in SLOTS:
        _schema_error("active must be A or B")
    steps = doc.get("steps")
    if not isinstance(steps, list) or not steps:
        _schema_error("steps must be a non-empty list")
    for n, st in enumerate(steps):
        where = "steps[%d]" % n
        if not isinstance(st, dict):
            _schema_error("%s is not an object" % where)
        op = st.get("op")
        if op == "stage":
            keys = {"op", "manifest", "image", "slot", "pubkey", "keyring", "expect"}
            if set(st) - keys or not {"manifest", "image", "slot"} <= set(st):
                _schema_error("%s has wrong fields" % where)
            for k in ("manifest", "image"):
                if not isinstance(st[k], str) or not st[k]:
                    _schema_error("%s.%s must be a non-empty path" % (where, k))
            if st["slot"] not in SLOTS:
                _schema_error("%s.slot must be A or B" % where)
            if ("pubkey" in st) == ("keyring" in st):
                _schema_error("%s requires exactly one of pubkey/keyring" % where)
            for k in ("pubkey", "keyring"):
                if k in st and (not isinstance(st[k], str) or not st[k]):
                    _schema_error("%s.%s must be a non-empty path" % (where, k))
            if st.get("expect", "ok") not in ("ok", "refused"):
                _schema_error("%s.expect must be ok or refused" % where)
        elif op == "boot":
            keys = {"op", "expect"}
            if set(st) != keys or st.get("expect") not in ("A", "B", "recovery"):
                _schema_error("%s requires expect A|B|recovery" % where)
        elif op == "commit":
            keys = {"op", "expect"}
            if set(st) - keys or not {"op"} <= set(st):
                _schema_error("%s has wrong fields" % where)
            if st.get("expect", "ok") not in ("ok", "refused"):
                _schema_error("%s.expect must be ok or refused" % where)
        else:
            _schema_error("%s.op must be stage, boot or commit" % where)
    return doc


def run_scenario(doc, base_dir):
    validate_scenario(doc)
    base = Path(base_dir)
    dev = Device.initial(doc.get("active", "A"))
    steps = []
    failed = None
    for n, st in enumerate(doc["steps"]):
        where = "steps[%d]" % n
        op = st["op"]
        try:
            if op == "stage":
                kwargs = {}
                if "pubkey" in st:
                    kwargs["pub"] = str(base / st["pubkey"])
                if "keyring" in st:
                    kwargs["keyring"] = str(base / st["keyring"])
                try:
                    ev = dev.stage(str(base / st["manifest"]),
                                   str(base / st["image"]), st["slot"], **kwargs)
                    actual = "ok"
                    rec = dict(ev)
                except FsmError as exc:
                    actual = "refused"
                    rec = {"op": "stage", "slot": st["slot"],
                           "result": "refused", "error": str(exc)}
                want = st.get("expect", "ok")
                rec.update({"step": n, "expect": want, "actual": actual})
                ok = actual == want
            elif op == "boot":
                ev = dev.boot()
                actual = ev["selected"] if ev["selected"] is not None else "recovery"
                rec = dict(ev, step=n, expect=st["expect"], actual=actual)
                ok = actual == st["expect"]
            else:  # commit
                try:
                    ev = dev.commit()
                    actual = "ok"
                    rec = dict(ev)
                except FsmError as exc:
                    actual = "refused"
                    rec = {"op": "commit", "result": "refused", "error": str(exc)}
                want = st.get("expect", "ok")
                rec.update({"step": n, "expect": want, "actual": actual})
                ok = actual == want
            rec["passed"] = ok
            steps.append(rec)
            if not ok and failed is None:
                failed = n
                break
        except FsmError as exc:
            steps.append({"step": n, "op": op, "passed": False,
                          "error": str(exc)})
            failed = n
            break
    inv = dev.invariants()
    if inv and failed is None:
        failed = len(steps)
    result = {
        "schema": RESULT_SCHEMA,
        "name": doc["name"],
        "passed": failed is None,
        "failed_step": failed,
        "steps": steps,
        "trace": dev.trace,
        "final": {"bcb_hex": dev.bcb_hex(), "view": dev.view(),
                  "invariants": inv},
    }
    return result


def main(argv=None):
    ap = argparse.ArgumentParser(prog="wozix-ota-fsm")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sp = sub.add_parser("simulate", help="run a wozix-ota-sim/1 scenario")
    sp.add_argument("--scenario", required=True)
    sp.add_argument("--out")
    a = ap.parse_args(argv)
    try:
        with open(a.scenario, "rb") as fh:
            raw_bytes = fh.read(MAX_SCENARIO_BYTES + 1)
        if len(raw_bytes) > MAX_SCENARIO_BYTES:
            raise FsmError("scenario exceeds %d bytes" % MAX_SCENARIO_BYTES)
        raw = raw_bytes.decode("utf-8")
        doc = json.loads(raw, object_pairs_hook=_json_no_duplicates,
                         parse_constant=_json_reject_constant)
        validate_scenario(doc)
    except (OSError, ValueError, FsmError) as exc:
        print("wozix-ota-fsm: %s" % exc, file=sys.stderr)
        return 2
    result = run_scenario(doc, Path(a.scenario).resolve().parent)
    payload = (json.dumps(result, sort_keys=True, separators=(",", ":"),
                          ensure_ascii=True) + "\n").encode("ascii")
    if a.out is not None:
        try:
            if su.same_path(a.out, a.scenario):
                raise FsmError("refusing to overwrite --scenario with --out")
            su.atomic_write_bytes(a.out, payload)
        except (OSError, su.Fail, FsmError) as exc:
            print("wozix-ota-fsm: %s" % exc, file=sys.stderr)
            return 2
    else:
        sys.stdout.buffer.write(payload)
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
