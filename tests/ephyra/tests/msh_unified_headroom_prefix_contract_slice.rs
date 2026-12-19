//! A2-1765: ROCK slice `msh_unified_headroom_prefix_contract` -- see
//! src/msh_unified.rs.

use a2_ephyra_adapter::case::{MuhCase, MuhInput, muh_gen};
use a2_ephyra_adapter::msh_unified::{
    MUH_MUTATIONS, MuhMut, MuhMutantAudit, muh_audit_line, muh_clean_shape, muh_mutation_audit,
    muh_pins, muh_tree, muh_witness_case, run_muh, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MuhCase) {
    match run_muh(c, MuhMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> MuhInput { MuhInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = muh_tree().expect("pinned tree resolves");
    for (name, ok) in muh_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the merged A2-1760 shape, read
/// from the pinned `8d3058c1` statements, must be exactly this -- the
/// front copy in order (the A2-1741 reversed front insert is *absent*),
/// the tail copy in order, the exported filter with its 55 cap, the
/// terminator, `sb_init` out of line, the shared `bi_read` tail, all
/// three zero-page promotions, `SCR_MAX 4096`, and both smoke probes.
#[test]
fn clean_shape_truth_table() {
    let shape = muh_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "front=ordered tail=ordered filter=true cap=true term=true sb=true bi=true zp=3/3 \
         scr=4096 smoke=true prefix=true",
        "merged msh shape drifted from the pinned statements"
    );
    // The A2-1741 front-insert form must be gone from the pinned file.
    let tree = muh_tree().expect("tree");
    let msh = std::fs::read_to_string(tree.join("apps/maux/msh.c")).expect("msh.c");
    assert!(!msh.contains("env_tab[0] = sc->assigns[k]; ++i;"), "A2-1741 front insert present");
    assert!(msh.contains("for (k = 0; k < sc->na; ++k) env_tab[i++] = sc->assigns[k];"));
    assert!(msh.contains("static NOINLINE void sb_init"), "sb_init must stay out of line");
}

#[test]
fn clean_witness_and_replay() {
    pass(&muh_witness_case());
    let case = muh_witness_case();
    assert!(case.in_support());
    let a = run_muh(&case, MuhMut::Clean).unwrap();
    let b = run_muh(&case, MuhMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&muh_witness_case());
    let audit = muh_mutation_audit();
    assert_eq!(audit.len(), MUH_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", muh_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("muh:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-muh-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<MuhMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("muh_cases").seed(0xA2_1765).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, muh_gen(), |case: MuhCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "msh_unified_headroom_prefix_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1765).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("muh_shrink"), muh_gen(), |c: &MuhCase| c.in_support(), |c: &MuhCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("muh_mutate"), muh_gen(), |c: &MuhCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        MuhCase { inputs: vec![inp(0, 1)] },
        MuhCase { inputs: vec![MuhInput { kind: 0, p0: 4, p1: 3, p2: 0, p3: 0 }] },
        MuhCase { inputs: vec![MuhInput { kind: 1, p0: 1, p1: 3, p2: 3, p3: 0 }] },
        MuhCase { inputs: vec![inp(2, 1)] },
        MuhCase { inputs: vec![inp(3, 1)] },
        MuhCase { inputs: vec![inp(4, 2)] },
        MuhCase { inputs: vec![inp(5, 1)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
