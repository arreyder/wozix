#!/usr/bin/env python3
"""Generate a ROCK slice integration-test file from a template.

Replaces regex-munging a prior slice's test file (A2-1849 capability
feedback). The generated file follows the standard slice-test shape:
pins, clean shape, truth table, witness/replay, mutation audit,
campaign generation/shrinker, and corner cases.

Usage:
  gen-slice-test.py --prefix fop --module fpga_observability_polarity \
      --title fpga_observability_polarity_contract \
      --shape 'rw[read=1 ...]' \
      --truth '0,0,ReadLevel;1,1,PinToFlags' \
      --corners '0:0,1:0,6:1' --out tests/<title>_slice.rs

  gen-slice-test.py --self-test

Refuses to overwrite an existing output unless --force is given.
Generation is deterministic: identical inputs give identical bytes.

Mutant authoring (A2-1880 feedback, also applies to the hand-written
mutation tables these tests audit): a mutant's replacement literal must
be disjoint from its anchor substring. When the model flag is derived
with `src.contains(ANCHOR)`, a replacement such as `wpu_proto_feedx`
for anchor `wpu_proto_feed` still contains the anchor and the mutant
survives; use a literal that cannot contain the anchor (e.g.
`wpu_prot0_feed`). When the anchor occurs more than once in a file,
replace all occurrences, and check the derived flag cannot still be
set by another spelling or comment containing the anchor.
"""
import argparse
import pathlib
import sys
import tempfile

TEMPLATE = '''//! {task}: ROCK slice `{title}` -- see src/{module}.rs.
use a2_ephyra_adapter::case::{{{Case}Case, {Case}Input, {pfx}_gen}};
use a2_ephyra_adapter::{module}::{{
    {PFX}_MUTATIONS, {Case}Mut, {Case}MutantAudit, {pfx}_audit_line, {pfx}_clean_shape, {pfx}_mutation_audit,
    {pfx}_pins, {pfx}_tree, {pfx}_witness_case, run_{pfx}, write_audit_json,
}};
use ephyra::{{Config, check, check_mutator, check_shrinker}};
use std::time::Duration;

fn pass(c: &{Case}Case) {{
    match run_{pfx}(c, {Case}Mut::Clean) {{
        Ok(r) => assert!(r.passed, "clean case failed: {{:?}}", r.failure_signature),
        Err(e) => panic!("harness error: {{e}}"),
    }}
}}
fn inp(kind: u8, p0: u32) -> {Case}Input {{ {Case}Input {{ kind, p0, p1: 0, p2: 0, p3: 0 }} }}

#[test]
fn pins_hold_on_pinned_tree() {{
    let tree = {pfx}_tree().expect("pinned tree resolves");
    for (name, ok) in {pfx}_pins(&tree) {{ assert!(ok, "pin {{name}} failed on {{}}", tree.display()); }}
}}

#[test]
fn clean_shape_truth_table() {{
    let shape = {pfx}_clean_shape().expect("clean shape");
    assert_eq!(shape, "{shape}");
}}

#[test]
fn truth_table() {{
{truth_lines}
}}

#[test]
fn clean_witness_and_replay() {{
    pass(&{pfx}_witness_case());
    let case = {pfx}_witness_case();
    assert!(case.in_support());
    let a = run_{pfx}(&case, {Case}Mut::Clean).unwrap();
    let b = run_{pfx}(&case, {Case}Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}}

#[test]
fn mutations_all_killed_with_audit_log() {{
    pass(&{pfx}_witness_case());
    let audit = {pfx}_mutation_audit();
    assert_eq!(audit.len(), {PFX}_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {{
        eprintln!("{{}}", {pfx}_audit_line(a));
        assert!(a.killed, "mutation {{}} survived ({{}})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{{}}: {{}}", a.mutant, a.killed_by);
    }}
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-{pfx}-audit-{{}}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<{Case}MutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}}

#[test]
fn campaign_generation_and_shrinker() {{
    let cfg = Config::default().name("{pfx}_cases").seed({seed}).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, {pfx}_gen(), |case: {Case}Case| {{ if case.in_support() {{ pass(&case); }} }});
    assert!(report.passed(), "{title} property failed:\\n{{report}}");
    let base = Config::default().seed({seed}).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("{pfx}_shrink"), {pfx}_gen(), |c: &{Case}Case| c.in_support(), |c: &{Case}Case| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\\n{{shrunk}}");
    let mutated = check_mutator(&base.clone().name("{pfx}_mutate"), {pfx}_gen(), |c: &{Case}Case| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\\n{{mutated}}");
}}

#[test]
fn contract_corners_cover_every_family() {{
    let cases = [
{corners_lines}
    ];
    for case in cases {{ assert!(case.in_support()); pass(&case); }}
}}
'''


def case_name(prefix):
    return prefix[:1].upper() + prefix[1:]


def render(args):
    pfx = args.prefix
    Case = case_name(pfx)
    truth_lines = []
    for entry in args.truth.split(";"):
        entry = entry.strip()
        if not entry:
            continue
        kind, p0, mut = entry.split(",")
        truth_lines.append(
            f"        let r = run_{pfx}(&{Case}Case {{ inputs: vec![inp({kind}, {p0})] }}, {Case}Mut::{mut.strip()}).unwrap();\n"
            f"        assert!(!r.passed, \"kind {kind}/{p0} survived {mut.strip()}\");")
    corners_lines = []
    for entry in args.corners.split(","):
        entry = entry.strip()
        if not entry:
            continue
        kind, p0 = entry.split(":")
        corners_lines.append(f"        {Case}Case {{ inputs: vec![inp({kind}, {p0})] }},")
    return TEMPLATE.format(
        task=args.task, title=args.title, module=args.module, pfx=pfx,
        PFX=pfx.upper(), Case=Case, shape=args.shape,
        truth_lines="\n".join(truth_lines),
        corners_lines="\n".join(corners_lines), seed=args.seed)


def self_test():
    base = argparse.Namespace(
        task="A2-1853 self-test", title="zz_probe_contract", module="zz_probe",
        prefix="zz", shape="probe[on=true]", seed="0xA2_1853",
        truth="0,0,Alpha;1,2,Beta", corners="0:0,1:2")
    with tempfile.TemporaryDirectory() as d:
        out = pathlib.Path(d) / "zz_probe_contract_slice.rs"
        text = render(base)
        out.write_text(text)
        again = render(base)
        assert text == again, "generation is not deterministic"
        for needle in ["zz_probe_contract", "run_zz", "ZzCase", "zz_gen()",
                       "mutations_all_killed_with_audit_log", "probe[on=true]",
                       "ZzMut::Alpha", "inp(1, 2)"]:
            assert needle in text, f"missing marker {needle!r}"
        assert render(base).count("fn pass") == 1
    print("gen-slice-test self-test: PASS (deterministic, markers present)")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--prefix")
    ap.add_argument("--module")
    ap.add_argument("--title")
    ap.add_argument("--shape", default="")
    ap.add_argument("--truth", default="", help="'kind,p0,Mut;...' entries")
    ap.add_argument("--corners", default="", help="'kind:p0,...' entries")
    ap.add_argument("--task", default="A2-1853")
    ap.add_argument("--seed", default="0xA2_1853")
    ap.add_argument("--out")
    ap.add_argument("--force", action="store_true")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    for req in ("prefix", "module", "title", "out"):
        if not getattr(args, req):
            ap.error(f"--{req} is required (or use --self-test)")
    out = pathlib.Path(args.out)
    if out.exists() and not args.force:
        print(f"gen-slice-test: refusing to overwrite {out} (use --force)", file=sys.stderr)
        return 2
    out.write_text(render(args))
    print(f"gen-slice-test: wrote {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
