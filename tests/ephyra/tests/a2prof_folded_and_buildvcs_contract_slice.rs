//! A2-1536: ROCK Slice 104 `a2prof_folded_and_buildvcs_contract` --
//! pin A2-1529 (`9300655f`): deterministic `a2prof -folded`
//! `region:$PC cycles` export (sorted by region then PC; nil,
//! zero-cycle and synthetic `[…]` locations skipped) with the
//! `-folded` CLI flag feeding `a2zp-advisor.py --profile`, and the
//! widened `check-go-buildvcs.py` scan over every `*.go` file
//! flagging `go build`/`go test` sites without `-buildvcs=false`.
//! Ten mutants, all killed behaviourally with an audit log.

use a2_ephyra_adapter::case::{AfbCase, AfbInput, afb_gen};
use a2_ephyra_adapter::a2prof_folded_buildvcs::{
    AFB_MUTATIONS, AfbMut, AfbMutantAudit, afb_audit_line, afb_mutation_audit, afb_pins,
    afb_tree, afb_witness_case, run_afb, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AfbCase) {
    match run_afb(c, AfbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> AfbInput {
    AfbInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = afb_tree().expect("pinned tree resolves");
    for (name, ok) in afb_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    pass(&afb_witness_case());
    let case = afb_witness_case();
    assert!(case.in_support());
    let a = run_afb(&case, AfbMut::Clean).unwrap();
    let b = run_afb(&case, AfbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    // Clean witness first (SKILL rule), then the audit; every kill
    // must be behavioural (0 sig=build-error).
    pass(&afb_witness_case());
    let audit = afb_mutation_audit();
    assert_eq!(audit.len(), AFB_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        eprintln!("{}", afb_audit_line(a));
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
        assert!(
            !a.killed_by.starts_with("build-error:"),
            "{}: killed by build error, not behaviour: {}",
            a.mutant, a.killed_by
        );
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["sort_order", "skip_rules", "line_format", "cli_wiring", "buildvcs_scan", "advisor_roundtrip"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-afb-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<AfbMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 5, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("afb_cases")
        .seed(0xA2_1536)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, afb_gen(), |case: AfbCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "a2prof_folded_and_buildvcs_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1536)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("afb_shrink"),
        afb_gen(),
        |c: &AfbCase| c.in_support(),
        |c: &AfbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("afb_mutate"),
        afb_gen(),
        |c: &AfbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // folded fixtures: full sort/skip set, all-skipped, nil-only, single location
        AfbCase { inputs: vec![inp(0, 0), inp(0, 1), inp(0, 2), inp(0, 3)] },
        // buildvcs scan probes: widened go_files, flag regex, noqa/window, self-test case
        AfbCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2), inp(1, 3), inp(1, 4)] },
        // folded.go + CLI + advisor round-trip probes
        AfbCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2), inp(2, 3), inp(2, 4), inp(2, 5), inp(2, 6), inp(2, 7)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
