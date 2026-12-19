//! A2-1496: ROCK Slice 94 `rc3_p0_fixes` -- pin the four A2-1492
//! (`6b16c194`) physical RC3 P0 fixes. The pinned cogs engine
//! (`cogs_open.c` + `cogs_async.c`) and the lease statements
//! extracted verbatim from `cogs_port.c` run as generated host
//! drivers; the pinned `inetd_conf.h` parser runs behind the window
//! taken from `inetd.c`'s `main()`; the 0043 patch and the
//! `direct.s` banner are text-model checks. Eleven mutations, all
//! killed with a per-mutant audit log.

use a2_ephyra_adapter::case::{Rc3Case, Rc3Input, rc3_gen};
use a2_ephyra_adapter::rc3_p0_fixes::{
    RC3_MUTATIONS, Rc3Mut, Rc3MutantAudit, rc3_mutation_audit, rc3_pins, rc3_tree,
    rc3_witness_case, run_rc3, write_audit_json,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &Rc3Case) {
    match run_rc3(c, Rc3Mut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {:?}", r.failure_signature),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32, p2: u32, p3: u32, p4: u32, p5: u32, p6: u32, p7: u32) -> Rc3Input {
    Rc3Input { kind, p0, p1, p2, p3, p4, p5, p6, p7 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = rc3_tree().expect("pinned tree resolves");
    for (name, ok) in rc3_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = rc3_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_rc3(&case, Rc3Mut::Clean).unwrap();
    let b = run_rc3(&case, Rc3Mut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_all_killed_with_audit_log() {
    let audit = rc3_mutation_audit();
    assert_eq!(audit.len(), RC3_MUTATIONS.len(), "one audit row per mutant");
    for a in &audit {
        assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        assert!(!a.killed_by.is_empty(), "{}: kill reason required", a.mutant);
    }
    let families: std::collections::BTreeSet<&str> =
        audit.iter().map(|a| a.family.as_str()).collect();
    for want in ["cogs_open", "cogs_lease", "mount_patch", "inetd_conf", "banner"] {
        assert!(families.contains(want), "missing family {want}: {families:?}");
    }
    // Durable per-mutant audit log outside the reserved /tmp prefix.
    let path = a2_ephyra_adapter::tmp::track_path(std::env::temp_dir().join(format!("a2-rc3-audit-{}.json", std::process::id())));
    write_audit_json(&audit, &path).expect("audit write");
    let back: Vec<Rc3MutantAudit> =
        serde_json::from_str(&std::fs::read_to_string(&path).unwrap()).expect("audit parse");
    assert_eq!(back, audit);
    let sigs: std::collections::BTreeSet<&str> = audit.iter().map(|a| a.killed_by.as_str()).collect();
    assert!(sigs.len() >= 4, "distinct kill reasons: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("rc3_cases")
        .seed(0xA2_1496)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, rc3_gen(), |case: Rc3Case| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "rc3_p0_fixes property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1496)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("rc3_shrink"),
        rc3_gen(),
        |c: &Rc3Case| c.in_support(),
        |c: &Rc3Case| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("rc3_mutate"),
        rc3_gen(),
        |c: &Rc3Case| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // garbage open, second opener EBUSY, close frees, reopen works
        Rc3Case {
            inputs: vec![
                inp(0, 0, 0, 0, 0, 0, 0, 0, 0),
                inp(0, 3, 0, 0, 0, 0, 0, 0, 0),
                inp(0, 2, 0, 0, 0, 0, 0, 0, 0),
                inp(0, 3, 0, 0, 0, 0, 0, 0, 0),
            ],
        },
        // lease acquire/EBUSY/release/re-acquire/break/break-absent
        Rc3Case {
            inputs: vec![
                inp(1, 0, 0, 0, 0, 0, 0, 0, 0),
                inp(1, 1, 0, 0, 0, 0, 0, 0, 0),
                inp(1, 2, 0, 0, 0, 0, 0, 0, 0),
                inp(1, 4, 0, 0, 0, 0, 0, 0, 0),
                inp(1, 3, 0, 0, 0, 0, 0, 0, 0),
                inp(1, 5, 0, 0, 0, 0, 0, 0, 0),
            ],
        },
        // the shipped-conf shape: a service past byte 1200
        Rc3Case { inputs: vec![inp(2, 1500, 1, 0, 0, 0, 2323, 2, 0)] },
        // exactly the 1200-byte boundary
        Rc3Case { inputs: vec![inp(2, 1200, 1, 0, 0, 0, 80, 1, 0)] },
        // high-bit CRLF + inline comment + trailing comments
        Rc3Case { inputs: vec![inp(2, 200, 2, 1, 1, 1, 23, 3, 100)] },
    ];
    for case in cases {
        assert!(case.in_support(), "unsupported corner: {case:?}");
        pass(&case);
    }
}
