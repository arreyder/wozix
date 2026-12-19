#!/usr/bin/env python3
"""Anchor-based ROCK slice fold helper (A2-1324).

Promotes the procedure proven by the A2-1311 and A2-1320 folds:
cherry-picking a settled ROCK slice onto a diverged base conflicts
only in the six shared wiring files, while the new slice payload
files apply cleanly. This script performs that resolution
deterministically:

* pre-flight: valid source commit, clean worktree (skipped for
  --dry-run), no slice-name collision in SLICES, payload files
  present in the source commit;
* payload files (`src/<slice>.rs`, `src/<slice>/**`,
  `tests/<slice>_slice.rs` when the source commits one) extracted from the
  source commit and verified byte-identical after writing; slices whose
  coverage is in-file (`#[cfg(test)] mod tests` in `src/<slice>.rs`) plus the
  generic campaign test are valid without a per-slice integration test;
* anchor wiring of `src/case.rs` (context-anchored application
  of any non-additive source hunks against unique anchors, then
  the appended additive block), `src/campaign.rs` (imports incl.
  combined-line pair recovery, find-arms entry, SLICES entry +
  count, slice fn inserted after the previous slice's fn),
  `src/lib.rs`, `tests/campaign_slice.rs`,
  `scripts/check-campaign-manifest.py`, and `README.md`, with
  slice counts bumped N -> N+1;
* README slice block: a `## ... <slice>` section or, for a sibling
  slice that documents itself as a `- **`<slice>`**` bullet inside
  an existing section (A2-1331), that bullet block; a `## ` section
  is trimmed at the next top-level heading so a source README that
  places its `## Pin index` after the slice section (A2-1344/A2-1327)
  never embeds a duplicate pin table; inserted before an existing
  `## Pin index` so the pin table stays last, and the fold refuses if
  it would change the number of `## Pin index` headings (A2-1354);
* pin-index coherence (A2-1346): every `*_SHA`/`*_SHA256` constant
  in the folded `src/<slice>.rs` must be represented by its 8-hex
  prefix in the target `## Pin index`; each missing entry prints a
  ready-to-paste `pin hint:` row (reusing the source README row
  when one exists and renumbering it to the folded slice index).
  The standalone `--pin <slice>` mode re-checks a folded slice
  after the rows are added and exits 2 while any prefix is missing;
* an honest fold trailer recording target base SHA, source
  commit SHA, and the renumbered slice index in this tree.

Usage:
    fold-rock-slice.py --src-commit <sha> --slice <name>
                       [--repo <path>] [--dry-run | --apply]
    fold-rock-slice.py --pin <name> [--repo <path>]

With neither fold flag the script is a dry run. It never commits;
print the emitted message where your commit needs it.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

EPHYRA_PREFIX = "tests/ephyra"


class FoldError(Exception):
    pass


def git(repo, *args, check=True, text=True):
    r = subprocess.run(["git", "-C", str(repo), *args],
                       capture_output=True, text=text)
    if check and r.returncode != 0:
        raise FoldError("git %s failed: %s" % (" ".join(args[:2]), (r.stderr or "").strip()[:300]))
    return r


def resolve_ephyra(repo_arg):
    """Return (git_root, ephyra_dir) for a worktree root or ephyra dir."""
    here = Path(repo_arg).resolve() if repo_arg else Path(__file__).resolve().parent.parent
    if (here / "src/campaign.rs").is_file():
        ephyra = here
    elif (here / EPHYRA_PREFIX / "src/campaign.rs").is_file():
        ephyra = here / EPHYRA_PREFIX
    elif (here.parent / "src/campaign.rs").is_file() and here.name == "scripts":
        ephyra = here.parent
    else:
        raise FoldError("cannot locate tests/ephyra under %s" % here)
    top = git(ephyra, "rev-parse", "--show-toplevel").stdout.strip()
    return Path(top), ephyra


def show(repo, sha, path):
    return git(repo, "show", "%s:%s" % (sha, path)).stdout


def added_lines(repo, sha, path, strict=True):
    diff = git(repo, "show", sha, "--", path).stdout
    out = []
    for line in diff.splitlines():
        if line.startswith("+++"):
            continue
        if line.startswith("-") and not line.startswith("---"):
            if strict:
                raise FoldError("source diff for %s has deletions; refusing non-additive fold" % path)
            continue
        if line.startswith("+"):
            out.append(line[1:])
    return out


def removed_lines(repo, sha, path):
    diff = git(repo, "show", sha, "--", path).stdout
    return [line[1:] for line in diff.splitlines()
            if line.startswith("-") and not line.startswith("---")]


def import_line(diff_camp):
    """Return the source's `XCase[, XInput...], x_gen,` import line(s).

    The plain pair (`XCase, x_gen,`) and a pair carrying intermediate
    type imports (`LhiCase, LhiInput, lhi_gen,`, A2-1375) match. A
    combined line that appends a second pair to an existing one
    (`XCase, x_gen, YCase, y_gen,`, A2-1327) does not, so the caller's
    pair-diff recovery still handles it.
    """
    return [l.strip() for l in diff_camp
            if re.match(r"\s*\w+Case, (?:[A-Z]\w*, )*\w+_gen,\s*$", l)]


def diff_hunks(diff_text):
    """Split single-file unified diff output into per-hunk line lists."""
    hunks, cur = [], None
    for line in diff_text.splitlines():
        if line.startswith("@@"):
            if cur is not None:
                hunks.append(cur)
            cur = []
        elif cur is not None and not line.startswith("\\ "):
            cur.append(line)
    if cur is not None:
        hunks.append(cur)
    return hunks


def extract_fn(text, fn_name, where):
    m = re.search(r"\nfn %s\(" % re.escape(fn_name), text)
    if not m:
        raise FoldError("missing anchor: fn %s in %s" % (fn_name, where))
    start = m.start() + 1
    nxt = text.find("\nfn ", start + 1)
    end = nxt if nxt != -1 else len(text)
    return text[start:end].strip("\n"), start, end


def replace_once(text, old, new, where):
    n = text.count(old)
    if n != 1:
        raise FoldError("anchor not unique (%d hits) in %s: %r" % (n, where, old[:70]))
    return text.replace(old, new)


def sub_one(text, pattern, repl, where):
    """Replace the single regex match; repl may use \\1 backrefs."""
    hits = re.findall(pattern, text)
    if len(hits) != 1:
        raise FoldError("count anchor %r not unique (%d hits) in %s" % (pattern[:50], len(hits), where))
    return re.sub(pattern, repl, text, count=1)


HEX_PIN_RE = re.compile(r'"([0-9a-f]{40,64})"')
SHA_CONST_RE = re.compile(r"(?m)^\s*(?:pub\s+)?const\s+([A-Za-z0-9_]*_SHA(?:256)?)\b")


def initializer_end(text, start):
    """Return the index just past the `;` ending a const initializer at `start`."""
    i, depth, in_str = start, 0, False
    while i < len(text):
        c = text[i]
        if in_str:
            if c == "\\":
                i += 2
                continue
            if c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth = max(0, depth - 1)
        elif c == ";" and depth == 0:
            return i + 1
        i += 1
    return len(text)


def sha_constants(text):
    """[(const_name, 8-hex prefix)] for every *_SHA/*_SHA256 constant.

    Handles `&str` values and array initializers (A2-1331 `ACU_SHA:
    [&str; 4]`); only hex literals inside the initializer are
    reported and duplicate (name, prefix) pairs collapse.
    """
    out, seen = [], set()
    for m in SHA_CONST_RE.finditer(text):
        eq = text.find("=", m.end())
        if eq == -1:
            continue
        seg = text[eq:initializer_end(text, eq)]
        for h in HEX_PIN_RE.findall(seg):
            pair = (m.group(1), h[:8])
            if pair not in seen:
                seen.add(pair)
                out.append(pair)
    return out


def pin_index_section(readme):
    """Text of the `## Pin index ...` section (up to the next `## `)."""
    m = re.search(r"(?m)^## Pin index[^\n]*\n", readme)
    if not m:
        return ""
    rest = readme[m.end():]
    nxt = re.search(r"(?m)^## ", rest)
    return rest[:nxt.start()] if nxt else rest


def missing_pins(readme, constants):
    """[(name, prefix)] whose prefix is absent from the README pin index."""
    section = pin_index_section(readme)
    return [(n, p) for n, p in constants if p not in section]


def pin_rows(readme):
    """prefix8 -> first verbatim pin table row carrying that prefix."""
    rows = {}
    for line in pin_index_section(readme).splitlines():
        if not line.startswith("|"):
            continue
        for p in re.findall(r"`([0-9a-f]{8})`", line):
            rows.setdefault(p, line)
    return rows


def pin_hint_rows(src_readme, missing, slice_name, count):
    """Ready-to-paste `## Pin index` rows for the missing constants.

    Reuses the source commit's own pin row when one exists, updating
    the folded slice's index and appending its ownership when the
    source row does not list it yet.
    """
    src_rows = pin_rows(src_readme or "")
    hints = []
    for name, prefix in missing:
        row = src_rows.get(prefix)
        if not row:
            hints.append("(no source pin row for %s `%s`; add one manually)" % (name, prefix))
            continue
        row = re.sub(r"(`%s`)\s*\(\d+\)" % re.escape(slice_name),
                     r"\1 (%d)" % count, row.strip())
        if not re.search(r"`%s`\s*\(%d\)" % (re.escape(slice_name), count), row):
            row = row.rstrip().rstrip("|").rstrip() + ", `%s` (%d) |" % (slice_name, count)
        hints.append(row)
    return hints


def run_pin_check(ephyra, slice_name):
    """Verify a folded slice's *_SHA constants against `## Pin index`."""
    rel = "src/%s.rs" % slice_name
    path = ephyra / rel
    if not path.is_file():
        raise FoldError("slice source not found: %s" % rel)
    readme_path = ephyra / "README.md"
    if not readme_path.is_file():
        raise FoldError("missing README.md next to %s" % rel)
    constants = sha_constants(path.read_text(encoding="utf-8"))
    if not constants:
        print("pin check: no *_SHA constants in %s" % rel)
        return 0
    missing = missing_pins(readme_path.read_text(encoding="utf-8"), constants)
    for name, prefix in constants:
        mark = "MISSING" if (name, prefix) in missing else "OK"
        print("pin %s %s `%s`" % (mark, name, prefix))
    print("pin check: slice=%s constants=%d represented=%d missing=%d"
          % (slice_name, len(constants), len(constants) - len(missing), len(missing)))
    return 2 if missing else 0


def plan_fold(git_root, ephyra, src, slice_name):
    """Compute {relative_path: new_bytes} for payloads+wiring. No writes."""
    # --- pre-flight: source commit valid, payloads present ---
    full_src = git(git_root, "rev-parse", src + "^{commit}").stdout.strip()
    listed = git(git_root, "ls-tree", "-r", "--name-only", full_src, "--",
                 "%s/src/%s.rs" % (EPHYRA_PREFIX, slice_name),
                 "%s/src/%s" % (EPHYRA_PREFIX, slice_name),
                 "%s/tests/%s_slice.rs" % (EPHYRA_PREFIX, slice_name)).stdout.split()
    slice_test = "%s/tests/%s_slice.rs" % (EPHYRA_PREFIX, slice_name)
    need = {"%s/src/%s.rs" % (EPHYRA_PREFIX, slice_name)}
    missing = need - set(listed)
    if missing:
        raise FoldError("payload files missing in %s: %s" % (src, ", ".join(sorted(missing))))
    payloads = {}
    for rel in listed:
        if rel.startswith("%s/src/%s" % (EPHYRA_PREFIX, slice_name)) or rel.endswith("_slice.rs"):
            payloads[rel] = git(git_root, "show", "%s:%s" % (full_src, rel), check=True, text=False).stdout

    def read(rel):
        return (ephyra / rel).read_text(encoding="utf-8")

    # --- collision + current count from SLICES ---
    camp = read("src/campaign.rs")
    m = re.search(r"const SLICES: \[\(.*?SliceFn\); (\d+)\] = \[(.*?)\];", camp, re.S)
    if not m:
        raise FoldError("missing anchor: const SLICES in src/campaign.rs")
    count = int(m.group(1))
    entries = re.findall(r'\("([^"]+)", (\w+)\)', m.group(2))
    names = [n for n, _ in entries]
    if slice_name in names:
        raise FoldError("slice name collision: %r already in SLICES (%d slices)" % (slice_name, count))
    if entries and (ephyra / ("src/%s.rs" % slice_name)).exists():
        raise FoldError("slice name collision: src/%s.rs already exists" % slice_name)
    prev_name, prev_fn = entries[-1]

    new_texts = {}

    # --- src/case.rs: apply non-additive hunks, append the additive block ---
    raw_case = git(git_root, "show", full_src, "--", "%s/src/case.rs" % EPHYRA_PREFIX).stdout
    case_text = read("src/case.rs")
    case_add = []
    for hunk in diff_hunks(raw_case):
        if not any(l.startswith("-") for l in hunk):
            case_add.extend(l[1:] for l in hunk if l.startswith("+"))
            continue
        if not any(l.startswith("+") for l in hunk):
            raise FoldError("case.rs source diff has a pure deletion; refusing non-additive fold")
        before = "\n".join(l[1:] for l in hunk if l[:1] in (" ", "-"))
        after = "\n".join(l[1:] for l in hunk if l[:1] in (" ", "+"))
        hits = case_text.count(before)
        if hits != 1:
            raise FoldError("non-additive case.rs hunk does not apply to target (anchor hits=%d): %r"
                            % (hits, before.splitlines()[0][:60]))
        case_text = case_text.replace(before, after)
    case_block = "\n".join(case_add).strip("\n")
    case_types = set(re.findall(r"pub struct (\w+Case)", case_block))
    clash = case_types & set(re.findall(r"pub struct (\w+Case)", case_text))
    if clash:
        raise FoldError("case type collision: %s" % ", ".join(sorted(clash)))
    if not case_block:
        raise FoldError("missing anchor: no additive case.rs block in source diff")
    new_texts["src/case.rs"] = case_text.rstrip("\n") + "\n\n" + case_block + "\n"

    # --- src/campaign.rs ---
    diff_camp = added_lines(git_root, full_src, "%s/src/campaign.rs" % EPHYRA_PREFIX, strict=False)
    imp = import_line(diff_camp)
    if not imp:
        # The source appended its pair to a combined import line rather than
        # adding a line of its own (A2-1327). Recover the new pair(s) by
        # diffing the Case/gen pairs across the removed and added lines.
        def pairs(lines):
            return [m.groups() for l in lines
                    for m in re.finditer(r"(\w+Case), (\w+_gen),", l)]
        old_pairs = pairs(removed_lines(git_root, full_src, "%s/src/campaign.rs" % EPHYRA_PREFIX))
        seen, uniq = set(), []
        for p in pairs(diff_camp):
            if p not in old_pairs and p not in seen:
                seen.add(p)
                uniq.append(p)
        if len(uniq) == 1:
            imp = ["%s, %s," % uniq[0]]
    arm = [l.strip() for l in diff_camp if l.strip().startswith('"%s" =>' % slice_name)]
    entry = [l.strip() for l in diff_camp if re.match(r'\s*\("%s", \w+\),' % slice_name, l)]
    if len(imp) != 1 or len(arm) != 1 or len(entry) != 1:
        raise FoldError("source campaign.rs diff anchors not found (imp=%d arm=%d entry=%d)"
                        % (len(imp), len(arm), len(entry)))
    fn_name = re.match(r'\("%s", (\w+)\),' % slice_name, entry[0]).group(1)
    # imports: after last "<X>_gen," line inside the use crate::case block
    use_m = re.search(r"use crate::case::\{(.*?)\};", camp, re.S)
    if not use_m:
        raise FoldError("missing anchor: use crate::case block in src/campaign.rs")
    gen_lines = list(re.finditer(r"\n([ \t]*)[^\n]*_gen,\n", use_m.group(1)))
    if not gen_lines:
        raise FoldError("missing anchor: *_gen import line in src/campaign.rs")
    at = use_m.start(1) + gen_lines[-1].end()
    camp = camp[:at] + gen_lines[-1].group(1) + imp[0] + "\n" + camp[at:]
    # find-arms: before the closing brace of find_arms! { ... }
    fa = re.search(r"find_arms! \{\n(.*?)\n\}", camp, re.S)
    if not fa:
        raise FoldError("missing anchor: find_arms! block in src/campaign.rs")
    camp = camp[:fa.end(1)] + "\n    " + arm[0] + camp[fa.end(1):]
    # SLICES count + entry (after previous slice entry line)
    camp = sub_one(camp, r"const SLICES: \[\(.*?SliceFn\); %d\]" % count,
                   "const SLICES: [(&str, SliceFn); %d]" % (count + 1), "src/campaign.rs")
    camp = replace_once(camp, '    ("%s", %s),' % (prev_name, prev_fn),
                        '    ("%s", %s),\n    %s' % (prev_name, prev_fn, entry[0]), "src/campaign.rs")
    # slice fn from source tree, inserted after previous slice's fn
    src_camp = show(git_root, full_src, "%s/src/campaign.rs" % EPHYRA_PREFIX)
    fn_text, _, _ = extract_fn(src_camp, fn_name, "source src/campaign.rs")
    _, _, prev_end = extract_fn(camp, prev_fn, "src/campaign.rs")
    camp = camp[:prev_end] + "\n\n" + fn_text + camp[prev_end:]
    new_texts["src/campaign.rs"] = camp

    # --- src/lib.rs ---
    lib = read("src/lib.rs")
    mods = list(re.finditer(r"\npub mod \w+;\n", lib))
    if not mods:
        raise FoldError("missing anchor: pub mod lines in src/lib.rs")
    at = mods[-1].end()
    new_texts["src/lib.rs"] = lib[:at] + "pub mod %s;\n" % slice_name + lib[at:]

    # --- tests/campaign_slice.rs ---
    cs = read("tests/campaign_slice.rs")
    cs = sub_one(cs, r"bounded 2-seed run over all %d" % count,
                 "bounded 2-seed run over all %d" % (count + 1), "tests/campaign_slice.rs")
    cs = sub_one(cs, r"slices\.len\(\), %d," % count,
                 "slices.len(), %d," % (count + 1), "tests/campaign_slice.rs")
    cs = sub_one(cs, r"all %d ROCK slices must be present" % count,
                 "all %d ROCK slices must be present" % (count + 1), "tests/campaign_slice.rs")
    cs = sub_one(cs, r"Some\(%d\)" % count, "Some(%d)" % (count + 1), "tests/campaign_slice.rs")
    cs = sub_one(cs, r'"%s"\]' % re.escape(prev_name), '"%s", "%s"]' % (prev_name, slice_name),
                 "tests/campaign_slice.rs")
    new_texts["tests/campaign_slice.rs"] = cs

    # --- scripts/check-campaign-manifest.py required tuple ---
    man = read("scripts/check-campaign-manifest.py")
    if '"%s"' % slice_name in man:
        raise FoldError("slice name collision: %r already in manifest script" % slice_name)
    anchor = re.search(r"for required in \(", man)
    if not anchor:
        raise FoldError("missing anchor: required-slices tuple in check-campaign-manifest.py")
    close = man.find("):", anchor.end())
    prev_q = man.rfind('"', anchor.end(), close)
    if close == -1 or prev_q == -1:
        raise FoldError("missing anchor: required-slices tuple close in check-campaign-manifest.py")
    at = prev_q + 1
    new_texts["scripts/check-campaign-manifest.py"] = man[:at] + ', "%s"' % slice_name + man[at:]

    # --- README.md: count line, new entry, appended source section ---
    readme = read("README.md")
    readme = sub_one(readme, r"# %d slices;" % count, "# %d slices;" % (count + 1), "README.md")
    diff_readme = added_lines(git_root, full_src, "%s/README.md" % EPHYRA_PREFIX, strict=False)
    frag_m = re.search(r", (%s \(A2-\d+\))" % re.escape(slice_name), "\n".join(diff_readme))
    frag = frag_m.group(1) if frag_m else slice_name
    lines = readme.splitlines(keepends=True)
    li = next((i for i, l in enumerate(lines) if "# %d slices;" % (count + 1) in l), None)
    if li is None:
        raise FoldError("missing anchor: slice-count line in README.md")
    stripped = lines[li].rstrip("\n")
    lines[li] = stripped + ", " + frag + "\n"
    readme = "".join(lines)
    src_readme = show(git_root, full_src, "%s/README.md" % EPHYRA_PREFIX)
    heads = [mm.start() for mm in re.finditer(r"\n## [^\n]*%s" % re.escape(slice_name), src_readme)]
    if heads:
        # Stop the extracted block at the next top-level `## ` heading. A
        # source README may place its `## Pin index` table after the slice
        # section (A2-1344); without this trim the whole tail (including a
        # duplicate pin table) would be embedded into the folded block.
        tail = src_readme[heads[-1]:]
        nxt = re.search(r"\n## ", tail[1:])
        section = (tail[:1 + nxt.start()] if nxt else tail).strip("\n")
    else:
        # A sibling slice may document itself as a bullet inside an existing
        # `##` section instead of starting its own heading (A2-1331). Extract
        # the bullet block up to the next top-level bullet or heading.
        bm = re.search(r"\n- \*\*`%s`" % re.escape(slice_name), src_readme)
        if not bm:
            raise FoldError("missing anchor: README section for %s in source commit" % slice_name)
        tail = src_readme[bm.start():]
        endm = re.search(r"\n(?=- \*\*|## )", tail[1:])
        section = (tail[:1 + endm.start()] if endm else tail).strip("\n")
    # Keep an existing pin index last: insert the slice block before it when
    # the target README has one, otherwise append (pre-pin-index targets).
    pin = re.search(r"\n## Pin index[^\n]*\n", readme)
    pin_headings = len(re.findall(r"(?m)^## Pin index", readme))
    if pin:
        new_readme = (readme[:pin.start()].rstrip("\n") + "\n\n" + section
                      + "\n" + readme[pin.start():])
    else:
        new_readme = readme.rstrip("\n") + "\n\n" + section + "\n"
    # The fold must never add or remove a pin-table heading: the trimmed
    # source section plus the pre-existing authoritative table leave the
    # heading count unchanged, so a target that has one retains exactly one
    # (A2-1354). An embedded duplicate would bump this count.
    if len(re.findall(r"(?m)^## Pin index", new_readme)) != pin_headings:
        raise FoldError("fold changed the ## Pin index heading count (%d -> %d); "
                        "source section likely embeds its own pin table"
                        % (pin_headings, len(re.findall(r"(?m)^## Pin index", new_readme))))
    if pin and pin_headings != 1:
        raise FoldError("target README has %d ## Pin index headings; expected exactly 1"
                        % pin_headings)
    new_texts["README.md"] = new_readme

    # --- pin-index coherence (A2-1346): every *_SHA constant of the
    # folded slice must appear in the target ## Pin index by its
    # 8-hex prefix; missing entries are reported as pasteable hints.
    pins = sha_constants(show(git_root, full_src, "%s/src/%s.rs" % (EPHYRA_PREFIX, slice_name)))
    src_readme = show(git_root, full_src, "%s/README.md" % EPHYRA_PREFIX)
    pin_missing = missing_pins(new_texts["README.md"], pins)

    return {"count": count, "full_src": full_src, "payloads": payloads, "texts": new_texts,
            "has_slice_test": slice_test in set(listed),
            "pins": pins, "pin_missing": pin_missing,
            "pin_hints": pin_hint_rows(src_readme, pin_missing, slice_name, count + 1)}


def trailer(base_sha, src_sha, slice_name, count):
    return ("Fold %s onto %s (slice %d of %d)\n"
            "ROCK-Fold-Base: %s\n"
            "ROCK-Fold-Source: %s\n"
            "ROCK-Fold-Slice: %s (slice %d of %d)\n"
            % (slice_name, base_sha[:12], count + 1, count + 1,
               base_sha, src_sha, slice_name, count + 1, count + 1))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--src-commit", help="source slice commit (full or short SHA); required for a fold")
    ap.add_argument("--slice", help="slice name being folded, e.g. a2benchctl_wire")
    ap.add_argument("--pin", metavar="SLICE",
                    help="check mode: verify every *_SHA constant in src/SLICE.rs appears in the README ## Pin index")
    ap.add_argument("--repo", default=None, help="worktree root or tests/ephyra dir (default: this script's tree)")
    ap.add_argument("--dry-run", action="store_true", help="plan only, write nothing (default)")
    ap.add_argument("--apply", action="store_true", help="write payloads and wiring into --repo")
    args = ap.parse_args(argv)
    apply = args.apply and not args.dry_run
    try:
        git_root, ephyra = resolve_ephyra(args.repo)
        if args.pin:
            if args.src_commit or args.slice or args.apply or args.dry_run:
                raise FoldError("--pin is a standalone check; do not combine it with fold arguments")
            return run_pin_check(ephyra, args.pin)
        if not args.src_commit or not args.slice:
            raise FoldError("--src-commit and --slice are required for a fold; use --pin SLICE for the check")
        base_sha = git(git_root, "rev-parse", "HEAD").stdout.strip()
        if apply:
            dirty = git(git_root, "status", "--porcelain", "--", EPHYRA_PREFIX).stdout.strip()
            if dirty:
                raise FoldError("dirty worktree under %s (commit or stash first):\n%s"
                                % (EPHYRA_PREFIX, dirty[:400]))
        plan = plan_fold(git_root, ephyra, args.src_commit, args.slice)
        count = plan["count"]
        msg = trailer(base_sha, plan["full_src"], args.slice, count)
        mode = "APPLY" if apply else "DRY-RUN"
        print("fold-rock-slice: %s slice=%s %d -> %d slices, base=%s source=%s"
              % (mode, args.slice, count, count + 1, base_sha[:12], plan["full_src"][:12]))
        for rel in sorted(plan["payloads"]):
            print("  payload %s (%d bytes)" % (rel, len(plan["payloads"][rel])))
        if not plan["has_slice_test"]:
            print("  note: source has no tests/%s_slice.rs; expecting in-file coverage in src/%s.rs"
                  % (args.slice, args.slice))
        for rel in sorted(plan["texts"]):
            print("  wire    %s/%s" % (EPHYRA_PREFIX, rel))
        print("--- fold commit message ---")
        print(msg, end="")
        print("--- end fold commit message ---")
        if plan["pins"]:
            print("pin check: %d *_SHA constant(s) in src/%s.rs, %d missing from ## Pin index"
                  % (len(plan["pins"]), args.slice, len(plan["pin_missing"])))
        else:
            print("pin check: no *_SHA constants in src/%s.rs" % args.slice)
        for hint in plan["pin_hints"]:
            print("pin hint: %s" % hint)
        if apply:
            for rel, data in plan["payloads"].items():
                dest = git_root / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
                if dest.read_bytes() != data:
                    raise FoldError("byte-identity check failed for %s" % rel)
            for rel, text in plan["texts"].items():
                (ephyra / rel).write_text(text, encoding="utf-8")
            # verify counts after write
            camp = (ephyra / "src/campaign.rs").read_text(encoding="utf-8")
            m = re.search(r"const SLICES: \[\(.*?SliceFn\); (\d+)\]", camp)
            if not m or int(m.group(1)) != count + 1:
                raise FoldError("post-write SLICES count is not %d" % (count + 1))
            print("fold-rock-slice: applied; payloads verified byte-identical")
        return 0
    except FoldError as e:
        print("fold-rock-slice: error: %s" % e, file=sys.stderr)
        return 2
    except Exception as e:  # never leak a traceback from the tool surface
        print("fold-rock-slice: error: %s: %s" % (type(e).__name__, e), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
