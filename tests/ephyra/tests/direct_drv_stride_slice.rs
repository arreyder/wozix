//! A2-1967: ROCK slice `direct_drv_stride` -- see src/direct_drv_stride.rs.
use a2_ephyra_adapter::case::{DdsCase, DdsInput, dds_gen, dds_shrink_candidates};
use a2_ephyra_adapter::direct_drv_stride::{
    DDS_MUTATIONS, DdsMut, DdsMutantAudit, dds_audit_line, dds_clean_shape, dds_mutation_audit,
    dds_witness_case, expected_drivers, run_dds, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &DdsCase) {
    match run_dds(c, DdsMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}
fn inp(kind: u8, a: u32) -> DdsInput {
    DdsInput { kind, a, b: 0, c: 0 }
}

#[test]
fn clean_shape_truth_table() {
    let shape = dds_clean_shape().expect("clean shape");
    assert_eq!(
        shape,
        "witness[inputs=14 drivers=43 blocks=15 oob=0 oracle_mismatch=0]"
    );
}

#[test]
fn truth_table() {
    let kills = [
        (inp(1, 0), DdsMut::Stride39),
        (inp(3, 0), DdsMut::Slots13),
        (inp(0, 0), DdsMut::GeomWrongOffset),
        (inp(2, 0), DdsMut::WideContinuationIgnored),
        (inp(4, 0), DdsMut::SuffixCaseFold),
        (inp(5, 0), DdsMut::AnySuffix),
        (inp(0, 0), DdsMut::NameLenHighNibble),
        (inp(3, 0), DdsMut::BoundShort),
        (inp(6, 0), DdsMut::SentinelIgnored),
        (inp(7, 0), DdsMut::NextLinkIgnored),
    ];
    for (case, m) in kills {
        let c = DdsCase { inputs: vec![case] };
        assert!(c.in_support());
        let r = run_dds(&c, m).unwrap();
        assert!(!r.passed, "{} survived on kind {}", m.tag(), case.kind);
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&dds_witness_case());
    let case = dds_witness_case();
    assert!(case.in_support());
    let a = run_dds(&case, DdsMut::Clean).unwrap();
    let b = run_dds(&case, DdsMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    pass(&dds_witness_case());
    let audit = dds_mutation_audit();
    assert_eq!(audit.len(), DDS_MUTATIONS.len());
    assert!(audit.len() >= 8);
    for a in &audit {
        eprintln!("{}", dds_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-dds-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<DdsMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("dds_cases").seed(0xA2_1967).tests(24).budget(Duration::from_secs(300)).no_regressions();
    let report = check(&cfg, dds_gen(), |case: DdsCase| { if case.in_support() { pass(&case); } });
    assert!(report.passed(), "direct_drv_stride property failed:\n{report}");
    let base = Config::default().seed(0xA2_1967).tests(60).budget(Duration::from_secs(300)).no_regressions();
    let shrunk = check_shrinker(&base.clone().name("dds_shrink"), dds_gen(), |c: &DdsCase| c.in_support(), |c: &DdsCase| c.size());
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(&base.clone().name("dds_mutate"), dds_gen(), |c: &DdsCase| c.in_support());
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn shrink_candidates_are_bounded_and_smaller() {
    let c = DdsCase { inputs: vec![inp(1, 3), inp(3, 0)] };
    let cands = dds_shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn oracle_matches_source_order() {
    // Wide block: header + two drivers + a non-driver, source order.
    let c = DdsCase { inputs: vec![inp(1, 0)] };
    pass(&c);
    let r = run_dds(&c, DdsMut::Clean).unwrap();
    let _ = r;
    // The oracle for the wide normal fixture is wdrv0 then wfile1.
    let src = vec![a2_ephyra_adapter::direct_drv_stride::DdsBlock {
        stride: 56,
        slots: 9,
        next: 0,
        entries: vec![
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 1, name: "DIR".into() },
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 0x200, name: "wdrv0.drv".into() },
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 0x201, name: "wfile1.txt".into() },
        ],
    }];
    assert_eq!(expected_drivers(&src), vec!["wdrv0".to_string()]);
    // A driver after a free slot is not a source entry.
    let src2 = vec![a2_ephyra_adapter::direct_drv_stride::DdsBlock {
        stride: 56,
        slots: 9,
        next: 0,
        entries: vec![
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 1, name: "DIR".into() },
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 0, name: String::new() },
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 0x700, name: "ghost.drv".into() },
        ],
    }];
    assert!(expected_drivers(&src2).is_empty());
    // Case-exact suffix: uppercase is not a driver.
    let src3 = vec![a2_ephyra_adapter::direct_drv_stride::DdsBlock {
        stride: 56,
        slots: 9,
        next: 0,
        entries: vec![
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 1, name: "DIR".into() },
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 0x500, name: "UPPER.DRV".into() },
            a2_ephyra_adapter::direct_drv_stride::DdsEntry { ino: 0x501, name: "lower.drv".into() },
        ],
    }];
    assert_eq!(expected_drivers(&src3), vec!["lower".to_string()]);
}
