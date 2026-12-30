#!/usr/bin/env python3
"""A2-1876 (GitHub #20 Phase 4): deterministic `.a2tr` captures for the
held-out families and the strict prime/eval evaluation.

The captures are generated, never hand-edited, from the A2-1864 held-out
workloads: every model step becomes passive-bus records in the A2-1827
raw-pin dialect (high = READ, low = WRITE), and service work is expressed
with the A2-1876 capture protocol (7-byte descriptor writes at
``$C0C0-$C0C6`` and the matching 7-byte readback reads at ``$C0C8-$C0CE``;
the addr field is the role-stable content address used for learning and the
hash field is the concrete identity used for validation).  Dispatch markers
are emitted as masked SYNC/MARKER records, and a few out-of-window records
exercise the window filter, matching the A2-1871 passive-tap semantics.

  python3 scripts/a21876-phase4.py --gen DIR     # write captures + manifest
  python3 scripts/a21876-phase4.py --table       # strict prime/eval table
  python3 scripts/a21876-phase4.py --json        # machine-readable table
"""

import argparse
import importlib.util
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REF = os.path.join(HERE, "wpu-predictor-masked-replay.py")

FAMILIES = ("vfs-walk", "http-get", "burst-mix")


def load_ref():
    spec = importlib.util.spec_from_file_location("wpu_ref", REF)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


W = load_ref()


def _hash16(text):
    return W.fnv1a64(text.encode("ascii")) & 0xFFFF


def gen_all(outdir):
    """Delegates to the reference so --parity and --gen write the exact
    same bytes (single generator, no drift)."""
    return W.phase4_captures(outdir)


def eval_table(capturedir):
    """Strict prime/eval split: prime on the train capture only, replay the
    eval capture.  Sweeps every eviction x admission combination."""
    rows = []
    for fam in FAMILIES:
        train, _, _, _ = W.build_a2tr_workload(
            os.path.join(capturedir, "train-%s.a2tr" % fam))
        ev, _, _, _ = W.build_a2tr_workload(
            os.path.join(capturedir, "eval-%s.a2tr" % fam))
        for eviction in W.EVICTION_POLICIES:
            for admission in W.ADMISSION_POLICIES:
                st = W.replay_one(
                    W.Predictor, [ev], 1, prime=1, prime_workloads=[train],
                    mode="observation", abstraction="role", capacity=64,
                    eviction=eviction, admission=admission, theta_q8=153,
                    spec_services=W.Predictor.SPECULATABLE_SERVICES)
                r = W.summarize(st, [ev], 1)
                rows.append({
                    "family": fam, "eviction": eviction,
                    "admission": admission,
                    "specs": r["speculations"], "ready": r["ready"],
                    "accepted": r["accepted"], "mispredicts": r["mispredicts"],
                    "refused": r["refused"], "replaced": r["replaced"],
                    "guest": r["guest"], "net": r["net_saved"],
                    "table_entries": r["table_entries"],
                })
    return rows


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--gen", default=None, metavar="DIR",
                    help="write the deterministic captures into DIR")
    ap.add_argument("--capturedir", default="build/a21876-captures",
                    help="capture directory for --table/--json")
    ap.add_argument("--table", action="store_true")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)
    if args.gen:
        man = gen_all(args.gen)
        for m in man:
            print("%-22s steps=%-3d masked=%-2d dropped=%-2d digest=%s "
                  "measured=%.0f" %
                  (m["file"], m["steps"], m["masked"], m["dropped"],
                   m["digest"], m["measured"]))
        return 0
    rows = eval_table(args.capturedir)
    if args.json:
        print(json.dumps({"rounds": 1, "rows": rows}, indent=2,
                         sort_keys=True))
        return 0
    print("A2-1876 held-out .a2tr captures (HOST/MODEL; prime=train "
          "capture, eval=eval capture)")
    print("%-9s %-10s %-8s %6s %5s %5s %5s %5s %5s %12s" %
          ("family", "eviction", "admission", "specs", "ready", "acc",
           "misp", "ref", "repl", "net"))
    for r in rows:
        print("%-9s %-10s %-8s %6d %5d %5d %5d %5d %5d %12.0f" %
              (r["family"], r["eviction"], r["admission"], r["specs"],
               r["ready"], r["accepted"], r["mispredicts"], r["refused"],
               r["replaced"], r["net"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
