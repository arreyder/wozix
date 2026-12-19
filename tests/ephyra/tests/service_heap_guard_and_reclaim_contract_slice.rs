//! A2-1776: ROCK slice `service_heap_guard_and_reclaim_contract` -- see
//! src/service_heap.rs.

use a2_ephyra_adapter::case::{ShgCase, ShgInput, shg_gen};
use a2_ephyra_adapter::service_heap::{
    SHG_MUTATIONS, ShgMut, ShgMutantAudit, shg_audit_line, shg_clean_shape, shg_mutation_audit,
    shg_pins, shg_tree, shg_witness_case, run_shg, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &ShgCase) {
    match run_shg(c, ShgMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> ShgInput { ShgInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = shg_tree().expect("pinned tree resolves");
    for (name, ok) in shg_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1769 shape read from the
/// pinned `34772528` statements -- `fd_slurp`'s bounded loop, full-probe
/// and conditional NUL, `fd_spill`'s truncating open and partial retry,
/// no stdio `FILE` reads in `service.c`, the `llvm-nm` stdio symbol set
/// and defined-type filter, `MIN_STDIO_HEAP 1024`, the 2 KiB reserve and
/// the `limit < MIN_STDIO_HEAP` fail polarity, plus row 59 provenance.
#[test]
fn clean_shape_truth_table() {
    let shape = shg_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "rdonly=true bound=true extra=true nul=true spillflags=true spillloop=true nostdio=true \
         syms=true nm=true minheap=1024 reserve=0x800 expr=true polarity=true pb=true test=true smoke=true",
        "service heap shape drifted from the pinned statements"
    );
    let tree = shg_tree().expect("tree");
    let service = std::fs::read_to_string(tree.join("apps/maux/service.c")).expect("service.c");
    assert!(!service.contains("fread("), "service.c must not read through stdio");
    assert!(service.contains("static int fd_slurp(const char *path, char *buf, size_t cap)"));
    let check = std::fs::read_to_string(tree.join("scripts/check-tool-stack.py")).expect("check");
    assert!(check.contains("MIN_STDIO_HEAP = 1024"), "the A2-1769 stdio floor");
    assert!(check.contains("'fopen', 'fdopen', 'freopen', 'popen', 'tmpfile'"));
}

#[test]
fn clean_witness_and_replay() {
    pass(&shg_witness_case());
    let case = shg_witness_case();
    assert!(case.in_support());
    let a = run_shg(&case, ShgMut::Clean).unwrap();
    let b = run_shg(&case, ShgMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&shg_witness_case());
    let audit = shg_mutation_audit();
    assert_eq!(audit.len(), SHG_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", shg_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("shg:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-shg-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<ShgMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("shg_cases").seed(0xA2_1776).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, shg_gen(), |case: ShgCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "service_heap_guard_and_reclaim_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1776).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("shg_shrink"), shg_gen(), |c: &ShgCase| c.in_support(), |c: &ShgCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("shg_mutate"), shg_gen(), |c: &ShgCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        ShgCase { inputs: vec![inp(0, 0)] },
        ShgCase { inputs: vec![inp(0, 3)] },
        ShgCase { inputs: vec![inp(1, 2)] },
        ShgCase { inputs: vec![inp(2, 1)] },
        ShgCase { inputs: vec![inp(2, 2)] },
        ShgCase { inputs: vec![inp(3, 0)] },
        ShgCase { inputs: vec![inp(3, 1)] },
        ShgCase { inputs: vec![inp(3, 4)] },
        ShgCase { inputs: vec![inp(3, 5)] },
        ShgCase { inputs: vec![inp(4, 0)] },
        ShgCase { inputs: vec![inp(5, 0)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
