#!/usr/bin/env python3
"""a2-fold-preflight.py -- deterministic multi-branch fold/merge map (RC3 prep).

    a2-fold-preflight.py --repo DIR --base REF --candidates REF [REF...] [--json]
    a2-fold-preflight.py ... [--annotate-ancestry] [--exclude-subsumed]
    a2-fold-preflight.py ... [--classify-overlaps]
    a2-fold-preflight.py --self-test

For each candidate ref: resolve it, check whether the commit is
reachable from at least one named ref (branch/tag --contains), and list
its changed files against `git merge-base <base> <candidate>`.  Then
compute the pairwise overlapping-file matrix: every file touched by
>=2 candidates (the files a fold worker must hand-resolve), plus a
suggested merge order -- smallest total overlap first, disjoint
candidates first, highest-overlap last (ties: fewer changed files,
then ref name).

Exit 0 on clean analysis (overlaps are informational), 2 when any ref
fails to resolve or a git query fails.  Read-only: nothing is fetched,
checked out, or written.  Output is deterministic (sorted keys/files).
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path


class FoldError(ValueError):
    pass


def git(repo, *args, check=True):
    r = subprocess.run(["git", "-C", str(repo), *args],
                       capture_output=True, text=True, timeout=120)
    if check and r.returncode != 0:
        raise FoldError(f"git {' '.join(args)} failed in {repo}: "
                        f"{r.stderr.strip()[:200]}")
    return r


def resolve(repo, ref):
    r = git(repo, "rev-parse", "--verify", f"{ref}^{{commit}}", check=False)
    if r.returncode != 0:
        raise FoldError(f"cannot resolve ref {ref!r} in {repo}")
    return r.stdout.strip()


def containing_refs(repo, sha):
    refs = []
    for kind in ("branch", "tag"):
        r = git(repo, kind, "--contains", sha,
                "--format=%(refname:short)", check=False)
        if r.returncode == 0:
            refs.extend(ln.strip() for ln in r.stdout.splitlines() if ln.strip())
    return sorted(set(refs))


def changed_files(repo, base_sha, cand_sha):
    r = git(repo, "merge-base", base_sha, cand_sha, check=False)
    if r.returncode != 0 or not r.stdout.strip():
        raise FoldError(f"no merge-base for {cand_sha[:12]} against "
                          f"{base_sha[:12]} in {repo}")
    mb = r.stdout.strip()
    r = git(repo, "diff", "--name-only", mb, cand_sha)
    files = sorted(ln for ln in r.stdout.splitlines() if ln.strip())
    return mb, files


def blob_at(repo, sha, path):
    """Blob SHA at path in commit sha, or None when absent/deleted."""
    r = git(repo, "ls-tree", sha, "--", path, check=False)
    if r.returncode != 0 or not r.stdout.strip():
        return None
    parts = r.stdout.split()
    return parts[2] if len(parts) >= 3 else None


def classify_overlap_blobs(repo, active, overlaps):
    """identical: every overlapping candidate has the same blob at the
    path (shared inherited change, merges cleanly); divergent: 2+
    distinct blobs or an add/delete mismatch (true conflict surface)."""
    by_ref = {c["ref"]: c for c in active}
    files = {}
    counts = {"identical": 0, "divergent": 0}
    for f in sorted(overlaps):
        blobs = {}
        for ref in overlaps[f]:
            blobs[ref] = blob_at(repo, by_ref[ref]["sha"], f)
        distinct = len(set(blobs.values()))
        cls = "identical" if distinct == 1 else "divergent"
        counts[cls] += 1
        files[f] = {"class": cls, "distinct_blobs": distinct,
                    "blobs": blobs}
    return {"identical": counts["identical"],
            "divergent": counts["divergent"], "files": files}


def ancestry_pairs(repo, candidates):
    """Strict ancestor/descendant pairs among resolved candidates."""
    pairs = []
    for a in candidates:
        for b in candidates:
            if a["sha"] == b["sha"]:
                continue
            r = git(repo, "merge-base", "--is-ancestor", a["sha"], b["sha"],
                    check=False)
            if r.returncode == 0:
                pairs.append({"ancestor": a["ref"], "descendant": b["ref"],
                              "ancestor_sha": a["sha"],
                              "descendant_sha": b["sha"]})
    pairs.sort(key=lambda p: (p["ancestor"], p["descendant"]))
    return pairs


def analyze(repo, base_ref, candidate_refs, annotate_ancestry=False,
            exclude_subsumed=False, classify_overlaps=False):
    if exclude_subsumed:
        annotate_ancestry = True
    base_sha = resolve(repo, base_ref)
    seen = {}
    unresolved = []
    for ref in candidate_refs:
        try:
            sha = resolve(repo, ref)
        except FoldError:
            unresolved.append(ref)
            continue
        seen.setdefault(sha, ref)
    if unresolved:
        raise FoldError("unresolvable ref(s): " + ", ".join(unresolved))
    candidates = []
    for sha in sorted(seen):
        ref = seen[sha]
        refs = containing_refs(repo, sha)
        mb, files = changed_files(repo, base_sha, sha)
        candidates.append({
            "ref": ref, "sha": sha, "reachable": bool(refs),
            "named_refs": refs, "merge_base": mb, "files": files,
        })
    candidates.sort(key=lambda c: c["ref"])
    ancestry = ancestry_pairs(repo, candidates) if annotate_ancestry else []
    subsumed = sorted({p["ancestor"] for p in ancestry}) \
        if exclude_subsumed else []
    for c in candidates:
        if annotate_ancestry:
            c["subsumed"] = c["ref"] in {p["ancestor"] for p in ancestry}
    active = [c for c in candidates if c["ref"] not in subsumed]
    by_file = {}
    for c in active:
        for f in c["files"]:
            by_file.setdefault(f, []).append(c["ref"])
    overlaps = {f: sorted(rs) for f, rs in sorted(by_file.items())
                if len(rs) >= 2}
    def score(c):
        s = sum(len(by_file[f]) - 1 for f in c["files"] if f in overlaps)
        return (s, len(c["files"]), c["ref"])
    order = [c["ref"] for c in sorted(active, key=score)]
    result = {
        "base": {"ref": base_ref, "sha": base_sha},
        "candidates": candidates,
        "overlaps": overlaps,
        "overlap_count": len(overlaps),
        "suggested_order": order,
    }
    if annotate_ancestry:
        result["ancestry"] = ancestry
    if exclude_subsumed:
        result["excluded_subsumed"] = subsumed
    if classify_overlaps:
        result["overlap_classification"] = classify_overlap_blobs(
            repo, active, overlaps)
    return result


def render_text(result):
    lines = [
        f"base: {result['base']['ref']} ({result['base']['sha'][:12]})",
        f"candidates: {len(result['candidates'])}",
    ]
    for c in result["candidates"]:
        reach = ("reachable via " + ", ".join(c["named_refs"])
                 if c["reachable"] else "NOT reachable from any named ref")
        lines.append(f"  {c['ref'][:12]} {c['sha'][:12]} merge-base "
                     f"{c['merge_base'][:12]} files={len(c['files'])} {reach}")
    for p in result.get("ancestry", []):
        lines.append(f"ancestry: {p['ancestor']} ⊂ {p['descendant']}")
    if result.get("excluded_subsumed"):
        lines.append("excluded subsumed: "
                     + ", ".join(result["excluded_subsumed"]))
    oc = result.get("overlap_classification")
    if oc:
        lines.append(f"overlapping files ({result['overlap_count']}): "
                     f"identical={oc['identical']}, divergent={oc['divergent']}")
        div = [f for f, v in oc["files"].items() if v["class"] == "divergent"]
        ident = [f for f, v in oc["files"].items() if v["class"] == "identical"]
        lines.append(f"divergent files ({len(div)}):")
        for f in div:
            lines.append(f"  {f}: {', '.join(result['overlaps'][f])}")
        lines.append(f"identical files ({len(ident)}):")
        for f in ident:
            lines.append(f"  {f}: {', '.join(result['overlaps'][f])}")
    else:
        lines.append(f"overlapping files ({result['overlap_count']}):")
        if result["overlaps"]:
            for f, refs in result["overlaps"].items():
                lines.append(f"  {f}: {', '.join(refs)}")
        else:
            lines.append("  (none -- all candidates disjoint)")
    lines.append("suggested merge order (smallest overlap first): "
                 + " -> ".join(result["suggested_order"]))
    return "\n".join(lines) + "\n"


def self_test():
    ok = True

    def check(label, cond, detail=""):
        nonlocal ok
        print("  self-test %s: %s %s" % (label, "PASS" if cond else "FAIL", detail))
        ok = ok and cond

    with tempfile.TemporaryDirectory(prefix="a2fold-test-") as td:
        repo = Path(td) / "repo"
        repo.mkdir()

        def git(*a, **kw):
            return subprocess.run(["git", "-C", str(repo), *a],
                                  capture_output=True, text=True, **kw)

        def commit_file(name, content, msg):
            p = repo / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content)
            git("add", "-A")
            git("commit", "-qm", msg)
            return git("rev-parse", "HEAD").stdout.strip()

        git("init", "-q")
        git("config", "user.email", "t@example.com")
        git("config", "user.name", "Tester")
        commit_file("common.txt", "base\n", "base")
        base = commit_file("same.txt", "v0\n", "base-same")
        git("branch", "basebr")
        # Disjoint candidate C (own branch off base).
        git("checkout", "-q", "-b", "candC", base)
        sha_c = commit_file("c-only.txt", "c\n", "c")
        # Overlapping candidates A and B (both touch shared.txt).
        git("checkout", "-q", "-b", "candA", base)
        commit_file("shared.txt", "a\n", "a1")
        commit_file("a-only.txt", "a\n", "a2")
        sha_a = commit_file("same.txt", "v1\n", "a3")
        git("checkout", "-q", "-b", "candB", base)
        commit_file("shared.txt", "b\n", "b1")
        sha_b = commit_file("b-only.txt", "b\n", "b2")
        # Candidate E descends from candA (A2-1450 ancestry controls).
        git("checkout", "-q", "-b", "candE", sha_a)
        sha_e = commit_file("e-only.txt", "e\n", "e1")
        # Candidate F makes byte-identical changes to A on shared.txt and
        # same.txt (A2-1451 classify controls).
        git("checkout", "-q", "-b", "candF", base)
        commit_file("shared.txt", "a\n", "f1")
        commit_file("same.txt", "v1\n", "f2")
        sha_f = commit_file("f-only.txt", "f\n", "f3")

        result = analyze(repo, base, [sha_a, sha_b, sha_c])
        check("overlapping file detected with exact path",
              result["overlaps"] == {"shared.txt": sorted([sha_a, sha_b])},
              str(result["overlaps"]))
        check("disjoint candidate suggested first",
              result["suggested_order"][0] == sha_c,
              str(result["suggested_order"]))
        check("all candidates reachable from named refs",
              all(c["reachable"] for c in result["candidates"]))
        # Disjoint-only set: zero overlaps.
        git("checkout", "-q", "-b", "candD", base)
        sha_d = commit_file("d-only.txt", "d\n", "d")
        result2 = analyze(repo, base, [sha_c, sha_d])
        check("disjoint branches = 0 overlaps",
              result2["overlaps"] == {} and result2["overlap_count"] == 0)
        # JSON deterministic across two runs.
        j1 = json.dumps(result, sort_keys=True)
        j2 = json.dumps(analyze(repo, base, [sha_a, sha_b, sha_c]),
                        sort_keys=True)
        check("JSON output valid & deterministic",
              j1 == j2 and json.loads(j1)["base"]["sha"] == base)
        # A2-1450: ancestry annotation + subsumed exclusion.
        ann = analyze(repo, base, [sha_a, sha_e, sha_c],
                      annotate_ancestry=True)
        pairs = {(p["ancestor"], p["descendant"]) for p in ann["ancestry"]}
        check("ancestry detects A subset E only",
              pairs == {(sha_a, sha_e)}, str(pairs))
        exc = analyze(repo, base, [sha_a, sha_e, sha_c],
                      exclude_subsumed=True)
        check("--exclude-subsumed drops ancestor from overlaps/order",
              exc["excluded_subsumed"] == [sha_a]
              and sha_a not in exc["suggested_order"]
              and all(sha_a not in rs for rs in exc["overlaps"].values())
              and exc["ancestry"] and sha_e in exc["suggested_order"],
              str(exc["suggested_order"]))
        check("plain analyze has no ancestry key (compat)",
              "ancestry" not in result and "excluded_subsumed" not in result)
        # A2-1451: --classify-overlaps identical vs divergent blobs.
        cls = analyze(repo, base, [sha_a, sha_b, sha_f],
                      classify_overlaps=True)
        oc = cls.get("overlap_classification", {})
        check("classify: same.txt identical (1 distinct blob)",
              oc.get("files", {}).get("same.txt", {}).get("class") == "identical"
              and oc["files"]["same.txt"]["distinct_blobs"] == 1,
              str(oc.get("files", {}).get("same.txt")))
        check("classify: shared.txt divergent (2 distinct blobs)",
              oc.get("files", {}).get("shared.txt", {}).get("class") == "divergent"
              and oc["files"]["shared.txt"]["distinct_blobs"] == 2)
        check("classify counts sum to overlap_count; plain mode unchanged",
              oc.get("identical", 0) + oc.get("divergent", 0)
              == cls["overlap_count"]
              and "overlap_classification" not in result)
        text = render_text(cls)
        check("classify text output tags divergent separately",
              "identical=1, divergent=1" in text
              and "divergent files (1):" in text
              and "shared.txt" in text.split("divergent files (1):")[1]
              .split("identical files")[0])
        # CLI subprocess: invalid ref exits 2.
        exe = [sys.executable, str(Path(__file__).resolve())]
        r = subprocess.run(exe + ["--repo", str(repo), "--base", base,
                                  "--candidates", "no-such-ref-xyz"],
                           capture_output=True, text=True)
        check("invalid ref exits 2", r.returncode == 2
              and "no-such-ref-xyz" in r.stderr, f"rc={r.returncode}")
        # CLI JSON smoke.
        r = subprocess.run(exe + ["--repo", str(repo), "--base", base,
                                  "--candidates", sha_a, sha_b, "--json"],
                           capture_output=True, text=True)
        payload = json.loads(r.stdout) if r.returncode == 0 else {}
        check("CLI --json overlaps shared.txt",
              r.returncode == 0
              and payload.get("overlaps", {}).keys() == {"shared.txt"})
        r = subprocess.run(exe + ["--repo", str(repo), "--base", base,
                                  "--candidates", sha_a, sha_b,
                                  "--classify-overlaps", "--json"],
                           capture_output=True, text=True)
        payload = json.loads(r.stdout) if r.returncode == 0 else {}
        oc = payload.get("overlap_classification", {})
        check("CLI --classify-overlaps --json divergent shared.txt",
              r.returncode == 0
              and oc.get("files", {}).get("shared.txt", {}).get("class")
              == "divergent" and oc.get("divergent") == 1)
    print("a2-fold-preflight: SELF-TEST %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--repo", type=Path, default=Path("."),
                    help="repository dir (default: current directory)")
    ap.add_argument("--base", default=None, help="base ref")
    ap.add_argument("--candidates", nargs="+", default=None,
                    help="candidate refs/SHAs to compare")
    ap.add_argument("--annotate-ancestry", action="store_true",
                    help="report strict ancestor/descendant candidate pairs")
    ap.add_argument("--exclude-subsumed", action="store_true",
                    help="implies --annotate-ancestry; omit ancestor "
                         "candidates subsumed by another candidate from "
                         "overlaps and merge order")
    ap.add_argument("--classify-overlaps", action="store_true",
                    help="classify overlaps identical vs divergent by blob SHA")
    ap.add_argument("--json", action="store_true", help="emit JSON only")
    ap.add_argument("--self-test", action="store_true",
                    help="run the temp-repo controls and exit")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if not args.base or not args.candidates:
        ap.error("--base REF and --candidates REF... are required "
                 "(or --self-test)")
    try:
        result = analyze(args.repo, args.base, args.candidates,
                         annotate_ancestry=args.annotate_ancestry,
                         exclude_subsumed=args.exclude_subsumed,
                         classify_overlaps=args.classify_overlaps)
    except FoldError as e:
        print(f"a2-fold-preflight: {e}", file=sys.stderr)
        return 2
    if args.json:
        sys.stdout.write(json.dumps(result, sort_keys=True, indent=1) + "\n")
    else:
        sys.stdout.write(render_text(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
