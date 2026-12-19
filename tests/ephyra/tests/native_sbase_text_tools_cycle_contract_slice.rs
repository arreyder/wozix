//! A2-1776: ROCK slice `native_sbase_text_tools_cycle_contract` -- see
//! src/native_text_tools.rs.

use a2_ephyra_adapter::case::{NstCase, NstInput, nst_gen};
use a2_ephyra_adapter::native_text_tools::{
    NST_MUTATIONS, NstMut, NstMutantAudit, nst_audit_line, nst_clean_shape, nst_mutation_audit,
    nst_pins, nst_tree, nst_witness_case, run_nst, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &NstCase) {
    match run_nst(c, NstMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> NstInput { NstInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = nst_tree().expect("pinned tree resolves");
    for (name, ok) in nst_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1757+A2-1771 shape read
/// from the pinned `28b26d77` statements -- `tr`'s 256-entry set cap and
/// 1 KiB chunk with the table lookup, `cut`'s 64-range list and
/// one-`memchr` field pass, `uniq`'s once-computed key and buffer swap,
/// `wc`'s 1 KiB chunk and whitespace test, `fold`'s 1 KiB read buffer
/// and `-s` blank rewind, `paste`'s 512-byte reader and shared stdin
/// reader, plus rows 42-47 provenance.
#[test]
fn clean_shape_truth_table() {
    let shape = nst_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "tr[setmax=256 ibuf=1024 lookup=true] cut[maxr=64 ibuf=1024 memchr=true] \
         uniq[key=true swap=true] wc[ibuf=1024 space=true] fold[rbuf=1024 rewind=true] \
         paste[rbuf=512 shared=true] pb=true test=true",
        "native text-tool shape drifted from the pinned statements"
    );
    let tree = nst_tree().expect("tree");
    for (rel, anchor) in [
        ("apps/maux/tr.c", "#define SETMAX 256"),
        ("apps/maux/cut.c", "#define MAXR 64"),
        ("apps/maux/paste.c", "#define RBUF 512"),
    ] {
        let src = std::fs::read_to_string(tree.join(rel)).expect(rel);
        assert!(src.contains(anchor), "{rel}: {anchor} missing");
    }
    let pb = std::fs::read_to_string(tree.join("docs/architecture/maux-optimization-playbook.md")).expect("playbook");
    for row in ["7,995,850 → 1,416,172 cyc", "2,754,229 → 1,647,435 cyc",
                "3,218,978 → 1,712,523 cyc", "2,904,252 → 811,980 cyc",
                "3,737,039 → 1,977,866 cyc", "4,879,963 → 1,992,359 cyc"] {
        assert!(pb.contains(row), "row provenance missing: {row}");
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&nst_witness_case());
    let case = nst_witness_case();
    assert!(case.in_support());
    let a = run_nst(&case, NstMut::Clean).unwrap();
    let b = run_nst(&case, NstMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&nst_witness_case());
    let audit = nst_mutation_audit();
    assert_eq!(audit.len(), NST_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", nst_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("nst:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-nst-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<NstMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("nst_cases").seed(0xA2_1776).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, nst_gen(), |case: NstCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "native_sbase_text_tools_cycle_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1776).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("nst_shrink"), nst_gen(), |c: &NstCase| c.in_support(), |c: &NstCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("nst_mutate"), nst_gen(), |c: &NstCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        NstCase { inputs: vec![inp(0, 0)] },
        NstCase { inputs: vec![inp(0, 3)] },
        NstCase { inputs: vec![inp(1, 1)] },
        NstCase { inputs: vec![inp(1, 2)] },
        NstCase { inputs: vec![inp(2, 0)] },
        NstCase { inputs: vec![inp(3, 0)] },
        NstCase { inputs: vec![inp(4, 1)] },
        NstCase { inputs: vec![inp(5, 0)] },
        NstCase { inputs: vec![inp(5, 2)] },
        NstCase { inputs: vec![inp(6, 5)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
