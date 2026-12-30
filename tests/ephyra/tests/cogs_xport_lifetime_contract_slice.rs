//! A2-1504: ROCK Slice 96 `cogs_xport_lifetime_contract` -- pin the
//! A2-1499 (`2dac8dea`) dangling-stack-transport fix. The pinned
//! `cogs_async.c` + `cogs_open.c` compile verbatim with the
//! `default_xport` block and port-xport functions extracted verbatim
//! from the pinned `cogs_port.c`; the driver opens from sibling
//! frames, clobbers the popped stack (ASan use-after-return when
//! clang is present), and checks pointer identity, ops integrity,
//! and poll/submit/close after the opener returned. Twelve
//! mutations, all killed with a per-mutant audit log.

use a2_ephyra_adapter::case::{XtCase, XtInput, xt_gen};
use a2_ephyra_adapter::cogs_xport_lifetime::{
    XT_MUTATIONS, XtMut, XtMutantAudit, xt_mutation_audit, xt_pins, xt_tree,
    xt_witness_case, run_xt, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &XtCase) {
    match run_xt(c, XtMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32) -> XtInput {
    XtInput { kind, p0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = xt_tree().expect("pinned tree resolves");
    for (name, ok) in xt_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = xt_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_xt(&case, XtMut::Clean).unwrap();
    let b = run_xt(&case, XtMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = xt_mutation_audit();
    assert_eq!(audit.len(), XT_MUTATIONS.len(), "one audit row per mutant");
    assert!(audit.len() >= 8, "need >=8 targeted mutants");
    for a in &audit {
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["default_xport", "port_xport", "open_default", "aq_open", "cogsfetch"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-xt-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<XtMutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("xt_cases")
        .seed(0xA2_1504)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, xt_gen(), |case: XtCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "cogs_xport_lifetime_contract property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1504)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("xt_shrink"),
        xt_gen(),
        |c: &XtCase| c.in_support(),
        |c: &XtCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("xt_mutate"),
        xt_gen(),
        |c: &XtCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // default xport identity, incl. across a clobbered nested frame
        XtCase { inputs: vec![inp(0, 0), inp(0, 1)] },
        // open_default lifetime: sibling-frame open, poll after pop; EBUSY on
        // second open; ENODEV on a bad slot leaves aq.x null
        XtCase { inputs: vec![inp(1, 0), inp(1, 1), inp(1, 2)] },
        // port_xport copy equals the default instance; NULL args are EINVAL
        XtCase { inputs: vec![inp(2, 0), inp(2, 1), inp(2, 2)] },
        // aq_open stores the pointer verbatim; NULL xport and double-open refused
        XtCase { inputs: vec![inp(3, 0), inp(3, 1), inp(3, 2)] },
        // submit+poll through aq->x after the opener's frame popped
        XtCase { inputs: vec![inp(4, 0)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
