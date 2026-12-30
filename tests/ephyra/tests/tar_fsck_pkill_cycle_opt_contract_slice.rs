//! A2-1815: ROCK slice `tar_fsck_pkill_cycle_opt_contract` -- see
//! src/tar_fsck_pkill_cycle_opt.rs.
use a2_ephyra_adapter::case::{TfpCase, TfpInput, tfp_gen};
use a2_ephyra_adapter::tar_fsck_pkill_cycle_opt::{
    TFP_MUTATIONS, TfpMut, TfpMutantAudit, tfp_audit_line, tfp_clean_shape, tfp_mutation_audit,
    tfp_pins, tfp_tree, tfp_witness_case, run_tfp, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &TfpCase) {
    match run_tfp(c, TfpMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, p0: u32) -> TfpInput { TfpInput { kind, p0, p1: 0, p2: 0, p3: 0 } }

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = tfp_tree().expect("pinned tree resolves");
    for (name, ok) in tfp_pins(&tree) { assert!(ok, "pin {name} failed on {}", tree.display()); }
}

#[test]
fn clean_shape_truth_table() {
    let shape = tfp_clean_shape().expect("clean shape");
    assert_eq!(shape,
        "fsck[single=true single_clr=true double=true double_clr=true sub=true inv_inode=true inv_count=true inv_hole=true inv_dirread=true reset=true] pkill[gate=true f_pgname=false] tar[blk4k=true chunk4k=true wcap=true rcap=true pad512=true]");
    let tree = tfp_tree().expect("tree");
    let tar = std::fs::read_to_string(tree.join("apps/maux/tar.c")).unwrap();
    assert!(tar.contains("static unsigned char tar_blk[4096];"));
    assert!(tar.contains("left > 4096UL ? 4096U"));
    assert!(!tar.contains("n > 512 ? 512U"));
    let fsck = std::fs::read_to_string(tree.join("apps/maux/fsck_core.h")).unwrap();
    assert!(fsck.contains("if (c->ind_key != in->zone[7]) {"));
    let pkill = std::fs::read_to_string(tree.join("apps/maux/pkill.c")).unwrap();
    assert!(pkill.contains("if (!strstr(cmd, pat))"));
}

#[test]
fn cache_and_tar_truth_table() {
    for (kind, p0, m) in [(0u8, 0u32, TfpMut::SingleCache), (0, 0, TfpMut::InvInode),
                          (1, 0, TfpMut::DoubleCache), (1, 0, TfpMut::SubCache),
                          (1, 0, TfpMut::InvDirRead), (1, 1, TfpMut::SingleClrKey2),
                          (1, 1, TfpMut::DoubleClrKey), (2, 0, TfpMut::RunReset),
                          (2, 1, TfpMut::InvCount), (3, 1, TfpMut::PkillStrstr),
                          (3, 2, TfpMut::PkillFName), (4, 0, TfpMut::ReadCap),
                          (4, 1, TfpMut::WriteCap), (5, 6, TfpMut::TarChunk),
                          (5, 6, TfpMut::TarBlk)] {
        let r = run_tfp(&TfpCase { inputs: vec![inp(kind, p0)] }, m).unwrap();
        assert!(!r.passed, "kind {kind}/{p0} survived {}", m.tag());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&tfp_witness_case());
    let case = tfp_witness_case();
    assert!(case.in_support());
    let a = run_tfp(&case, TfpMut::Clean).unwrap();
    let b = run_tfp(&case, TfpMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&tfp_witness_case());
    let audit = tfp_mutation_audit();
    assert_eq!(audit.len(), TFP_MUTATIONS.len());
    assert!(audit.len() >= 12);
    for a in &audit {
        eprintln!("{}", tfp_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-tfp-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<TfpMutantAudit> = serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("tfp_cases").seed(0xA2_1816).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, tfp_gen(), |case: TfpCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "tar_fsck_pkill property failed:\n{report}");
    let base = Config::default().seed(0xA2_1816).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("tfp_shrink"), tfp_gen(), |c: &TfpCase| c.in_support(), |c: &TfpCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("tfp_mutate"), tfp_gen(), |c: &TfpCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        TfpCase { inputs: vec![inp(0, 0)] }, TfpCase { inputs: vec![inp(1, 0)] },
        TfpCase { inputs: vec![inp(1, 1)] }, TfpCase { inputs: vec![inp(2, 0)] },
        TfpCase { inputs: vec![inp(2, 1)] }, TfpCase { inputs: vec![inp(3, 0)] },
        TfpCase { inputs: vec![inp(3, 2)] }, TfpCase { inputs: vec![inp(3, 3)] },
        TfpCase { inputs: vec![inp(4, 0)] }, TfpCase { inputs: vec![inp(5, 4)] },
        TfpCase { inputs: vec![inp(5, 6)] }, TfpCase { inputs: vec![inp(6, 0)] },
    ];
    for case in cases { assert!(case.in_support()); pass(&case); }
}
