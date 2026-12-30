//! A2-1765: ROCK slice `stream_tools_cmp_strings_comm_cycle_contract` --
//! see src/stream_tools.rs.

use a2_ephyra_adapter::case::{StcCase, StcInput, stc_gen};
use a2_ephyra_adapter::stream_tools::{
    STC_MUTATIONS, StcMut, StcMutantAudit, stc_audit_line, stc_clean_shape, stc_mutation_audit,
    stc_pins, stc_tree, stc_witness_case, run_stc, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &StcCase) {
    match run_stc(c, StcMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> StcInput { StcInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = stc_tree().expect("pinned tree resolves");
    for (name, ok) in stc_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

/// A2-1747 branch-polarity truth table: the A2-1759 clean shape, read
/// from the pinned `e05ff28e` statements, must be exactly this -- 4 KiB
/// blocks in all three tools, the pinned scan decisions, the
/// octal/exit-code polarity, the `strings` hot-path store and 8-column
/// prefix, `comm`'s doubling growth / column mask / heap free, and the
/// playbook row 42 provenance.
#[test]
fn clean_shape_truth_table() {
    let shape = stc_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "inblk=4096 stride=1 eof_a=true eof_b=true octal=true rcswap=false printable=0x5e \
         och=true pad=8 minlen=true grow=2 cmp=true shown=7 free=true pb=true test=true",
        "stream-tool shape drifted from the pinned statements"
    );
    let tree = stc_tree().expect("tree");
    for rel in ["apps/maux/cmp.c", "apps/maux/strings.c", "apps/maux/comm.c"] {
        let src = std::fs::read_to_string(tree.join(rel)).expect(rel);
        assert!(src.contains("#define INBLK 4096"), "{rel}: block reads must stay 4 KiB");
    }
    let playbook = std::fs::read_to_string(tree.join("docs/architecture/maux-optimization-playbook.md")).expect("playbook");
    assert!(playbook.contains("88,092,395 → 28,771,656"), "row 42 cmp provenance missing");
    assert!(playbook.contains("host+a2emu65 differential 165 checks ×2 PASS"), "row 42 differential provenance missing");
}

#[test]
fn clean_witness_and_replay() {
    pass(&stc_witness_case());
    let case = stc_witness_case();
    assert!(case.in_support());
    let a = run_stc(&case, StcMut::Clean).unwrap();
    let b = run_stc(&case, StcMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&stc_witness_case());
    let audit = stc_mutation_audit();
    assert_eq!(audit.len(), STC_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", stc_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: build-error kill: {}", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("stc:struct:"), "{}: struct-only kill: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-stc-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<StcMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("stc_cases").seed(0xA2_1765).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, stc_gen(), |case: StcCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "stream_tools_cmp_strings_comm_cycle_contract property failed:\n{report}");
    let base = Config::default().seed(0xA2_1765).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("stc_shrink"), stc_gen(), |c: &StcCase| c.in_support(), |c: &StcCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("stc_mutate"), stc_gen(), |c: &StcCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        StcCase { inputs: vec![inp(0, 4)] },
        StcCase { inputs: vec![inp(0, 5)] },
        StcCase { inputs: vec![inp(1, 1)] },
        StcCase { inputs: vec![inp(1, 6)] },
        StcCase { inputs: vec![inp(1, 3)] },
        StcCase { inputs: vec![inp(2, 1)] },
        StcCase { inputs: vec![inp(2, 4)] },
        StcCase { inputs: vec![inp(3, 0)] },
        StcCase { inputs: vec![inp(4, 2)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
