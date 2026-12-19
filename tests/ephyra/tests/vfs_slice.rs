//! A2-1095 (deepened by A2-1145): ROCK-P2c `#9` Minix VFS + simulated-
//! crash slice — generated create/mkdir/write/truncate/unlink/rmdir/
//! rename sequences against the production `minix_rw` core (host-gcc
//! build) over a temp `mkfs.minix -2` image, with a sync-per-op crash
//! cut, an independent Rust image invariant checker, and `fsck.minix -f
//! -n`. A2-1145 adds mixed Minix + Bank-58 `/tmp`/`/var/run` cases, a
//! crash-reset check for the volatile tmpfs namespace, and a leak
//! mutation (`vfs:tmpfs_isolation`). The Minix mutation control is still
//! the flipped zmap bit in the temp final image.

use a2_ephyra_adapter::case::{VfsCase, VfsKind, VfsOp, VfsSync, vfs_gen};
use a2_ephyra_adapter::oracle::assert_vfs_case;
use a2_ephyra_adapter::vfs::{run_vfs, vfs_artifact_map};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn op(kind: VfsKind, path: &str) -> VfsOp {
    VfsOp { kind, path: path.into(), path2: String::new(), offset: 0, data: vec![], size: 0 }
}

fn fixed_case() -> VfsCase {
    let mut w = op(VfsKind::Write, "/d1/a");
    w.offset = 0;
    w.data = b"123456789".to_vec();
    let mut w2 = op(VfsKind::Write, "/a");
    w2.offset = 3;
    w2.data = b"XY".to_vec();
    let mut rn = op(VfsKind::Rename, "/a");
    rn.path2 = "/b".into();
    VfsCase {
        ops: vec![
            op(VfsKind::Mkdir, "/d1"),
            op(VfsKind::Create, "/a"),
            op(VfsKind::Create, "/d1/a"),
            w,
            w2,
            rn,
            op(VfsKind::Truncate, "/b"),
        ],
        cut: Some(4),
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: false,
        mixed: false,
    }
}

#[test]
fn vfs_artifacts_resolve() {
    let m = vfs_artifact_map();
    assert!(m.contains_key("vfs_harness"), "gcc harness build must resolve: {m:?}");
    assert!(m.contains_key("vfs_template"), "mkfs.minix template must build: {m:?}");
}

#[test]
fn vfs_shrink_candidates_are_bounded_and_smaller() {
    let case = VfsCase {
        ops: (0..14)
            .map(|i| {
                let mut o = op(VfsKind::Write, "/a");
                o.offset = 100 + i;
                o.data = vec![7; 50];
                o
            })
            .collect(),
        cut: Some(7),
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: false,
        mixed: false,
    };
    let cands = vfs_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 80, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate not smaller");
        assert!(c.in_support(), "candidate out of support");
    }
}

#[test]
fn vfs_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2109B)
        .tests(150)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("vfs_shrink"),
        vfs_gen(),
        |c: &VfsCase| c.in_support(),
        |c: &VfsCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("vfs_mutate"),
        vfs_gen(),
        |c: &VfsCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn vfs_property() {
    let config = Config::default()
        .name("minix_vfs_sequences")
        .seed(0xA2109C)
        .tests(25)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, vfs_gen(), |case: VfsCase| {
        assert_vfs_case(&case, false);
    });
    assert!(report.passed(), "VFS property failed:\n{report}");
}

#[test]
fn vfs_fixed_case_with_crash_cut() {
    let case = fixed_case();
    let r = run_vfs(&case, false).expect("fixed vfs run");
    assert!(r.passed, "fixed case must pass: {r:?}");
    assert_eq!(r.op_rcs, vec![0, 0, 0, 9, 2, 0, 0]);
}

/// Mandatory negative control: flipped zmap bit must fail
/// `vfs:zmap_inconsistent`, reproduce 2x byte-identically (rcs,
/// signature, tree hash), shrink to <=1 op, pass unmutated same case.
#[test]
fn vfs_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_vfs(&case, false).expect("clean vfs run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");

    let mutated = run_vfs(&case, true).expect("mutated vfs run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("vfs:zmap_inconsistent"),
        "mutated signature: {mutated:?}"
    );
    assert!(mutated.checks.op_rcs_ok, "mutation is post-run; op rcs must still match: {mutated:?}");

    let replay1 = run_vfs(&case, true).expect("replay 1");
    let replay2 = run_vfs(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.op_rcs, replay2.op_rcs);
    assert_eq!(replay1.tree_hash, replay2.tree_hash);

    let config = Config::default()
        .name("vfs_mutation_control")
        .seed(0xA2109D)
        .tests(20)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, vfs_gen(), |c: VfsCase| {
        let res = run_vfs(&c, true).expect("driver run");
        if !res.passed {
            assert_vfs_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    let n_ops = debug.matches("kind:").count();
    assert!(n_ops <= 1, "shrunk counterexample must have <=1 op, got {n_ops}: {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"vfs:zmap_inconsistent"),
        "expected vfs:zmap_inconsistent signature, got {signatures:?} (report: {report})"
    );
}

/// A2-1137 #9: buffered (unsynced) crash loses the dirty tail; the
/// mutation is the missing barrier (crash flushes the tail anyway).
#[test]
fn vfs_unsynced_crash_durability() {
    let mut x = op(VfsKind::Create, "/a");
    x.data = b"first".to_vec();
    let case = VfsCase {
        ops: vec![
            op(VfsKind::Create, "/a"),
            op(VfsKind::Mkdir, "/d"),
            op(VfsKind::Create, "/d/b"),
            op(VfsKind::Write, "/a"),
        ],
        cut: Some(4),
        sync: VfsSync::Buffered,
        barrier: Some(2),
        tmpfs: false,
        mixed: false,
    };
    let _ = x;
    let r = run_vfs(&case, false).expect("buffered run");
    assert!(r.passed, "unsynced buffered crash must keep only the barrier prefix: {r:?}");
    assert!(r.checks.unsynced_ok && r.checks.cut_state_ok);
    let m = run_vfs(&case, true).expect("mutated buffered run");
    assert!(!m.passed, "missing-barrier mutation must fail: {m:?}");
    assert!(
        m.failure_signature.as_deref().map_or(false, |s| s.starts_with("vfs:")),
        "missing-barrier mutation signature: {:?}",
        m.failure_signature
    );
    let r1 = run_vfs(&case, true).expect("replay1");
    let r2 = run_vfs(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

/// A2-1137 #9: Bank-58 /tmp & /var/run isolation (no image writes,
/// volatile across reboot, root cache untouched) + leak mutation.
#[test]
fn vfs_bank58_tmpfs_isolation() {
    let case = VfsCase {
        ops: vec![
            op(VfsKind::Create, "/tmp/a"),
            op(VfsKind::Write, "/tmp/a"),
            op(VfsKind::Create, "/var/run/b"),
            op(VfsKind::Truncate, "/var/run/b"),
            op(VfsKind::Unlink, "/tmp/a"),
        ],
        cut: None,
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: true,
        mixed: false,
    };
    let r = run_vfs(&case, false).expect("tmpfs run");
    assert!(r.passed && r.checks.tmpfs_ok, "tmpfs isolation: {r:?}");
    let m = run_vfs(&case, true).expect("tmpfs mutated");
    assert!(!m.passed);
    assert_eq!(m.failure_signature.as_deref(), Some("vfs:tmpfs_isolation"));
}

/// A2-1145 #9: a pure Bank-58 case that crashes mid-sequence must reset
/// to an empty namespace on reboot (0 image writes); the mutation keeps
/// the pre-crash nodes past the reboot (`vfs:tmpfs_isolation`).
#[test]
fn vfs_tmpfs_crash_resets_cleanly() {
    let mut w = op(VfsKind::Write, "/tmp/a");
    w.data = b"z".to_vec();
    let case = VfsCase {
        ops: vec![op(VfsKind::Create, "/tmp/a"), w, op(VfsKind::Unlink, "/tmp/a")],
        cut: Some(2),
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: true,
        mixed: false,
    };
    let r = run_vfs(&case, false).expect("tmpfs crash run");
    assert!(r.passed && r.checks.tmpfs_ok, "crash must reset tmpfs: {r:?}");
    let m = run_vfs(&case, true).expect("tmpfs crash mutated");
    assert!(!m.passed);
    assert_eq!(m.failure_signature.as_deref(), Some("vfs:tmpfs_isolation"));
    let r1 = run_vfs(&case, true).expect("replay1");
    let r2 = run_vfs(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

/// A2-1145 #9: mixed Minix `/` + Bank-58 ops across a crash cut. The
/// Minix side persists exactly its durable prefix, the tmpfs side
/// reboots empty, the op return codes stay exact, and the leak mutation
/// fails `vfs:tmpfs_isolation` deterministically twice.
#[test]
fn vfs_mixed_namespace_crash_and_reboot() {
    let mut w = op(VfsKind::Write, "/a");
    w.data = b"abc".to_vec();
    let mut w2 = op(VfsKind::Write, "/tmp/t");
    w2.data = b"xyz".to_vec();
    let mut rn = op(VfsKind::Rename, "/a");
    rn.path2 = "/b".into();
    let mut rn2 = op(VfsKind::Rename, "/tmp/t");
    rn2.path2 = "/tmp/u".into();
    let case = VfsCase {
        ops: vec![
            op(VfsKind::Create, "/a"),
            w,
            op(VfsKind::Mkdir, "/d"),
            op(VfsKind::Create, "/tmp/t"),
            w2,
            rn,
            rn2,
            op(VfsKind::Unlink, "/b"),
            op(VfsKind::Create, "/var/run/v"),
            op(VfsKind::Truncate, "/var/run/v"),
        ],
        cut: Some(7),
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: false,
        mixed: true,
    };
    let r = run_vfs(&case, false).expect("mixed run");
    assert!(r.passed, "mixed case must pass: {r:?}");
    assert!(r.checks.op_rcs_ok && r.checks.tmpfs_ok && r.checks.unsynced_ok);
    assert_eq!(r.op_rcs, case.expected_rcs(), "exact op value contract");
    let m = run_vfs(&case, true).expect("mixed mutated");
    assert!(!m.passed, "mixed leak mutation must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("vfs:tmpfs_isolation"));
    let r1 = run_vfs(&case, true).expect("replay1");
    let r2 = run_vfs(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

/// A2-1145 #9: with buffered (unsynced) sync, rename/unlink/truncate
/// after the last barrier are lost, and the synced prefix is never
/// corrupted; the missing-barrier mutation fails.
#[test]
fn vfs_unsynced_metadata_never_corrupts_synced_prefix() {
    let mut w = op(VfsKind::Write, "/a");
    w.data = b"keep".to_vec();
    let mut rn = op(VfsKind::Rename, "/a");
    rn.path2 = "/b".into();
    let mut rn2 = op(VfsKind::Rename, "/b");
    rn2.path2 = "/c".into();
    let case = VfsCase {
        ops: vec![
            op(VfsKind::Create, "/a"),
            w,
            rn,
            rn2,
            op(VfsKind::Unlink, "/a"),
            op(VfsKind::Truncate, "/a"),
        ],
        cut: Some(6),
        sync: VfsSync::Buffered,
        barrier: Some(2),
        tmpfs: false,
        mixed: false,
    };
    let r = run_vfs(&case, false).expect("buffered metadata run");
    assert!(r.passed, "only the barrier prefix may survive: {r:?}");
    assert!(r.checks.unsynced_ok && r.checks.cut_state_ok);
    let m = run_vfs(&case, true).expect("mutated");
    assert!(!m.passed, "missing-barrier mutation must fail: {m:?}");
    let r1 = run_vfs(&case, true).expect("replay1");
    let r2 = run_vfs(&case, true).expect("replay2");
    assert_eq!(serde_json::to_value(&r1).ok(), serde_json::to_value(&r2).ok());
}

/// A2-1145 #9: `VfsCase::in_support` audit — mixed requires both
/// namespaces, rename targets must stay in their source namespace, and
/// `tmpfs`/`mixed` are mutually exclusive.
#[test]
fn vfs_mixed_in_support_preconditions() {
    let mut rn = op(VfsKind::Rename, "/a");
    rn.path2 = "/tmp/b".into();
    let cross = VfsCase {
        ops: vec![op(VfsKind::Create, "/a"), op(VfsKind::Create, "/tmp/t"), rn],
        cut: None,
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: false,
        mixed: true,
    };
    assert!(!cross.in_support(), "cross-namespace rename must be rejected");
    let only_minix = VfsCase {
        ops: vec![op(VfsKind::Create, "/a")],
        cut: None,
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: false,
        mixed: true,
    };
    assert!(!only_minix.in_support(), "mixed needs both namespaces");
    let both = VfsCase {
        ops: vec![op(VfsKind::Create, "/a"), op(VfsKind::Create, "/tmp/t")],
        cut: None,
        sync: VfsSync::PerOp,
        barrier: None,
        tmpfs: false,
        mixed: true,
    };
    assert!(both.in_support());
    let exclusive = VfsCase { tmpfs: true, mixed: true, ..both.clone() };
    assert!(!exclusive.in_support(), "tmpfs and mixed are exclusive");
}
