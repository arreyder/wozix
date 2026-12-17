#!/usr/bin/env python3
"""a2-fold-preflight.py -- deterministic multi-branch fold/merge map (RC3 prep).

    a2-fold-preflight.py --repo DIR --base REF --candidates REF [REF...] [--json]
    a2-fold-preflight.py ... [--annotate-ancestry] [--exclude-subsumed]
    a2-fold-preflight.py ... [--classify-overlaps]
    a2-fold-preflight.py ... [--dry-run-merge] [--conflict-hunks]
    a2-fold-preflight.py ... [--unique-sites]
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
import os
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


def merge_tree(repo, current, candidate_sha):
    """One in-memory merge step. Returns (tree_oid, conflict_files).
    `git merge-tree --write-tree --name-only` never touches the index or
    working tree; exit 1 means conflicts (files listed after the tree
    OID, up to the blank line)."""
    r = git(repo, "merge-tree", "--write-tree", "--name-only",
            current, candidate_sha, check=False)
    lines = r.stdout.splitlines()
    tree = lines[0].strip() if lines else None
    conflicts = []
    for ln in lines[1:]:
        if not ln.strip():
            break
        conflicts.append(ln.strip())
    if r.returncode == 0:
        return tree, []
    if r.returncode == 1:
        return tree, conflicts
    raise FoldError(f"git merge-tree {current} {candidate_sha} failed "
                    f"rc={r.returncode}: {(r.stderr or r.stdout).strip()[:200]}")


def parse_conflict_blocks(text, preview_len=80):
    """[{start,end,preview}] for each <<<<<<< ... >>>>>>> block in a
    conflicted blob (1-based inclusive line numbers; preview is the
    first content line after the opening marker, truncated)."""
    blocks = []
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        if lines[i].startswith("<<<<<<<"):
            start = i + 1
            preview = lines[i + 1][:preview_len] if i + 1 < len(lines) else ""
            j = i + 1
            while j < len(lines) and not lines[j].startswith(">>>>>>>"):
                j += 1
            end = j + 1 if j < len(lines) else len(lines)
            blocks.append({"start": start, "end": end, "preview": preview})
            i = j
        i += 1
    return blocks


def conflict_hunks_for(repo, tree, conflicts, ref):
    """Per-file block summaries from a merge-tree conflicted tree."""
    out = {}
    for f in conflicts:
        r = git(repo, "cat-file", "-p", f"{tree}:{f}", check=False)
        text = r.stdout if r.returncode == 0 else ""
        blocks = parse_conflict_blocks(text)
        out[f] = {"ref": ref, "blocks": blocks, "block_count": len(blocks)}
    return out


def dry_run_merge(repo, base_sha, active, order_refs, want_hunks=False):
    """Simulate merging active candidates onto base in suggested order.
    A conflicting candidate is skipped in the chain (later candidates
    still evaluated against the accumulated clean tree) and separately
    evaluated pairwise against base so its own verdict is still exact."""
    by_ref = {c["ref"]: c for c in active}
    current = base_sha          # a commit; merge-tree needs commits
    steps = []
    all_conflicts = set()
    hunks = {}                  # file -> {candidate ref: block summary}
    for ref in order_refs:
        cand = by_ref[ref]
        tree, conflicts = merge_tree(repo, current, cand["sha"])
        step = {"ref": ref,
                "status": "conflict" if conflicts else "clean",
                "conflicts": sorted(conflicts)}
        if conflicts:
            all_conflicts.update(conflicts)
            if want_hunks and tree:
                for f, summ in conflict_hunks_for(
                        repo, tree, sorted(conflicts), ref).items():
                    hunks.setdefault(f, {})[ref] = summ
            _t, base_conflicts = merge_tree(repo, base_sha, cand["sha"])
            step["vs_base_status"] = "conflict" if base_conflicts else "clean"
            step["vs_base_conflicts"] = sorted(base_conflicts)
            all_conflicts.update(base_conflicts)
        steps.append(step)
        if not conflicts and tree:
            # Chain via an in-memory commit object (object-store write
            # only; index/worktree untouched) so the next merge-tree
            # step gets a real commit + merge-base.
            env = dict(os.environ,
                       GIT_AUTHOR_NAME="a2-fold-preflight",
                       GIT_AUTHOR_EMAIL="a2-fold-preflight@example.invalid",
                       GIT_AUTHOR_DATE="2000-01-01T00:00:00+00:00",
                       GIT_COMMITTER_NAME="a2-fold-preflight",
                       GIT_COMMITTER_EMAIL="a2-fold-preflight@example.invalid",
                       GIT_COMMITTER_DATE="2000-01-01T00:00:00+00:00")
            r = subprocess.run(
                ["git", "-C", str(repo), "commit-tree", tree, "-p", current,
                 "-m", "a2-fold-preflight dry-run merge"],
                capture_output=True, text=True, timeout=120, env=env)
            if r.returncode != 0:
                raise FoldError(f"git commit-tree failed in {repo}: "
                                f"{r.stderr.strip()[:200]}")
            current = r.stdout.strip()
    result = {"steps": steps,
              "conflicting_files": sorted(all_conflicts),
              "conflict_count": len(all_conflicts)}
    if want_hunks:
        files = {}
        total = 0
        for f in sorted(hunks):
            cands = {}
            for ref in sorted(hunks[f]):
                cands[ref] = hunks[f][ref]
                total += hunks[f][ref]["block_count"]
            files[f] = {"total_blocks": sum(
                c["block_count"] for c in cands.values()),
                "candidates": cands}
        result["conflict_hunks"] = {"files": files, "total_blocks": total}
    return result


def unique_sites_from_hunks(conflict_hunks):
    """Collapse blocks by (file, preview) signature: repeated hits on
    the same site across candidates become one entry with the full
    candidate set and a representative (smallest) line range."""
    groups = {}
    total = 0
    for f in sorted(conflict_hunks.get("files", {})):
        info = conflict_hunks["files"][f]
        for ref in sorted(info["candidates"]):
            for b in info["candidates"][ref]["blocks"]:
                total += 1
                key = (f, b["preview"])
                g = groups.setdefault(key, {"file": f, "preview": b["preview"],
                                            "candidates": set(), "blocks": 0,
                                            "rep": None})
                g["candidates"].add(ref)
                g["blocks"] += 1
                cand = {"start": b["start"], "end": b["end"], "ref": ref}
                if g["rep"] is None or (cand["start"], cand["end"], ref) < \
                        (g["rep"]["start"], g["rep"]["end"], g["rep"]["ref"]):
                    g["rep"] = cand
    sites = []
    for (f, preview) in sorted(groups):
        g = groups[(f, preview)]
        sites.append({"file": f, "preview": preview,
                      "candidates": sorted(g["candidates"]),
                      "blocks": g["blocks"],
                      "representative": g["rep"]})
    return {"sites": sites, "unique_count": len(sites),
            "total_blocks": total,
            "files": len(conflict_hunks.get("files", {}))}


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
            exclude_subsumed=False, classify_overlaps=False,
            dry_run_merge_flag=False, conflict_hunks=False,
            unique_sites=False):
    if unique_sites:
        conflict_hunks = True
    if conflict_hunks:
        dry_run_merge_flag = True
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
    if dry_run_merge_flag:
        drm = dry_run_merge(repo, base_sha, active, order,
                            want_hunks=conflict_hunks)
        result["dry_run_merge"] = drm
        if conflict_hunks:
            result["conflict_hunks"] = drm.get("conflict_hunks",
                                               {"files": {}, "total_blocks": 0})
            if unique_sites:
                result["unique_sites"] = unique_sites_from_hunks(
                    result["conflict_hunks"])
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
    drm = result.get("dry_run_merge")
    if drm:
        lines.append("dry-run merge (git merge-tree, in suggested order):")
        for step in drm["steps"]:
            if step["status"] == "clean":
                lines.append(f"  {step['ref']}: clean")
            else:
                extra = ""
                if "vs_base_status" in step:
                    extra = (f" [vs-base: {step['vs_base_status']}"
                             + (f" {step['vs_base_conflicts']}"
                                if step["vs_base_conflicts"] else "")
                             + "]")
                lines.append(f"  {step['ref']}: conflict "
                             f"({len(step['conflicts'])} file(s)): "
                             f"{', '.join(step['conflicts'])}{extra}")
        lines.append(f"real conflicting files ({drm['conflict_count']}):")
        for f in drm["conflicting_files"]:
            lines.append(f"  {f}")
    ch = result.get("conflict_hunks")
    if ch:
        lines.append(f"conflict hunks ({ch['total_blocks']} block(s) "
                     f"in {len(ch['files'])} file(s)):")
        for f in sorted(ch["files"]):
            info = ch["files"][f]
            lines.append(f"  {f} ({info['total_blocks']} block(s)):")
            for ref in sorted(info["candidates"]):
                summ = info["candidates"][ref]
                desc = "; ".join(
                    f"L{b['start']}-{b['end']} \"{b['preview']}\""
                    for b in summ["blocks"]) or "(no markers parsed)"
                lines.append(f"    {ref[:12]}: {desc}")
    us = result.get("unique_sites")
    if us:
        lines.append(f"unique conflict sites ({us['unique_count']} site(s) "
                     f"from {us['total_blocks']} block(s) in "
                     f"{us['files']} file(s)):")
        for s in us["sites"]:
            rep = s["representative"] or {}
            rng = (f"L{rep.get('start')}-{rep.get('end')}"
                   if rep else "L?-?")
            lines.append(f"  {s['file']} {rng} \"{s['preview']}\" "
                         f"x{len(s['candidates'])} block(s) "
                         f"[{', '.join(r[:12] for r in s['candidates'])}]")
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
        commit_file("same.txt", "v0\n", "base-same")
        commit_file("regions.txt",
                    "".join(f"line{i}\n" for i in range(1, 10)),
                    "base-regions")
        base = commit_file("regions2.txt",
                           "".join(f"r{i}\n" for i in range(1, 13)),
                           "base-regions2")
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
        # P/Q/R region candidates (A2-1452 dry-run-merge controls): P and R
        # edit line1 differently; Q edits line9 only.
        def regions(line1="line1", line9="line9"):
            ls = [f"line{i}" for i in range(1, 10)]
            ls[0], ls[8] = line1, line9
            return "".join(x + "\n" for x in ls)
        git("checkout", "-q", "-b", "candP", base)
        sha_p = commit_file("regions.txt", regions("P1"), "p")
        git("checkout", "-q", "-b", "candQ", base)
        sha_q = commit_file("regions.txt", regions(line9="Q9"), "q")
        git("checkout", "-q", "-b", "candR", base)
        sha_r = commit_file("regions.txt", regions("R1"), "r")
        # G/H edit lines 2 and 10 of regions2.txt differently (A2-1454
        # two-block conflict control).
        def regions2(l2="r2", l10="r10"):
            ls = [f"r{i}" for i in range(1, 13)]
            ls[1], ls[9] = l2, l10
            return "".join(x + "\n" for x in ls)
        git("checkout", "-q", "-b", "candG", base)
        sha_g = commit_file("regions2.txt", regions2("G2", "G10"), "g")
        git("checkout", "-q", "-b", "candH", base)
        sha_h = commit_file("regions2.txt", regions2("H2", "H10"), "h")
        # S also edits regions.txt line1 (A2-1456: two later candidates
        # conflict at the same site and must collapse to one unique site).
        git("checkout", "-q", "-b", "candS", base)
        sha_s = commit_file("regions.txt", regions("S1"), "s")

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
        # A2-1452: dry-run merge chain (auto-merge vs real conflict).
        drm_res = analyze(repo, base, [sha_p, sha_q, sha_r],
                          classify_overlaps=True, dry_run_merge_flag=True)
        drm = drm_res.get("dry_run_merge", {})
        steps = {s["ref"]: s for s in drm.get("steps", [])}
        check("dry-run: regions.txt divergent but real conflict listed",
              drm_res["overlap_classification"]["files"]
              .get("regions.txt", {}).get("class") == "divergent"
              and drm.get("conflicting_files") == ["regions.txt"],
              str(drm.get("conflicting_files")))
        check("dry-run: exactly one chain conflict (later of P/R)",
              sum(1 for s in steps.values() if s["status"] == "conflict") == 1
              and steps.get(sha_q, {}).get("status") == "clean")
        check("dry-run: conflicting candidate clean vs base (fallback)",
              all(s.get("vs_base_status") in (None, "clean")
                  for s in steps.values()))
        text2 = render_text(drm_res)
        check("dry-run text section lists real conflicting files",
              "dry-run merge" in text2
              and "real conflicting files (1):" in text2
              and "regions.txt" in text2)
        check("plain analyze has no dry_run_merge key (compat)",
              "dry_run_merge" not in result)
        # A2-1454: --conflict-hunks 1-block and 2-block controls.
        hres = analyze(repo, base, [sha_p, sha_r, sha_g, sha_h],
                       conflict_hunks=True)
        chf = hres.get("conflict_hunks", {}).get("files", {})
        r1 = chf.get("regions.txt", {})
        r2 = chf.get("regions2.txt", {})
        def only_blocks(info):
            cs = list(info.get("candidates", {}).values())
            return cs[0]["blocks"] if len(cs) == 1 else []
        b1, b2 = only_blocks(r1), only_blocks(r2)
        check("hunks: regions.txt exactly 1 block",
              r1.get("total_blocks") == 1 and len(b1) == 1
              and b1[0]["start"] <= 1 <= b1[0]["end"], str(r1))
        check("hunks: regions2.txt exactly 2 blocks with previews",
              r2.get("total_blocks") == 2 and len(b2) == 2
              and {b["preview"] for b in b2} <= {"G2", "G10", "H2", "H10"}
              and b2[0]["start"] <= 2 <= b2[0]["end"]
              and b2[1]["start"] > b2[0]["end"], str(b2))
        check("hunks: omitted in plain and dry-run-only modes (compat)",
              "conflict_hunks" not in result
              and "conflict_hunks" not in drm_res.get("dry_run_merge", {}))
        text3 = render_text(hres)
        check("hunks text section groups by file",
              "conflict hunks" in text3
              and "regions2.txt (2 block(s))" in text3)
        # A2-1456: --unique-sites collapse repeated same-site blocks.
        ures = analyze(repo, base, [sha_p, sha_r, sha_s, sha_g, sha_h],
                       unique_sites=True)
        us = ures.get("unique_sites", {})
        sites = us.get("sites", [])
        reg = [s for s in sites if s["file"] == "regions.txt"]
        reg2 = [s for s in sites if s["file"] == "regions2.txt"]
        check("unique: same-site regions.txt collapses to 1 site x2 cands",
              len(reg) == 1 and len(reg[0]["candidates"]) == 2
              and reg[0]["blocks"] == 2, str(reg))
        check("unique: distinct regions2 previews remain 2 sites",
              len(reg2) == 2 and us.get("unique_count") == 3
              and us.get("total_blocks") == 4 and us.get("files") == 2,
              str(us))
        check("unique: omitted in plain/hunks/dry-run modes (compat)",
              "unique_sites" not in result
              and "unique_sites" not in hres.get("dry_run_merge", {})
              and "unique_sites" not in hres["conflict_hunks"])
        text4 = render_text(ures)
        check("unique text summary line",
              "unique conflict sites (3 site(s) from 4 block(s) "
              "in 2 file(s)):" in text4)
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
    ap.add_argument("--dry-run-merge", action="store_true",
                    help="simulate merges in suggested order via "
                         "git merge-tree --write-tree (read-only)")
    ap.add_argument("--conflict-hunks", action="store_true",
                    help="implies --dry-run-merge; parse conflict blocks "
                         "from each conflicted blob (cat-file, read-only)")
    ap.add_argument("--unique-sites", action="store_true",
                    help="implies --conflict-hunks; collapse repeated "
                         "same-site blocks across candidates")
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
                         classify_overlaps=args.classify_overlaps,
                         dry_run_merge_flag=args.dry_run_merge,
                         conflict_hunks=args.conflict_hunks,
                         unique_sites=args.unique_sites)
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
