//! A2-1226: ROCK Slice 29 `dirty_mount_fsck` — the P6.8 Minix v2 boot
//! dirty-superblock policy: `rc_conf.h` knobs, the `service fsck` decision
//! table, the guest fsck's clean/dirty/repair verdicts, fail-closed bad
//! magic/short images, and the never-write/un-authorized-write guarantees,
//! differential against an independent Rust reference specification.

use a2_ephyra_adapter::case::{DMF_SB_END, DmfCase, DmfOp, dmf_gen};
use a2_ephyra_adapter::dmf::{DmfMode, diff_report, run_dmf, run_dmf_clean};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(ops: Vec<DmfOp>) -> DmfCase {
    DmfCase { ops }
}

fn conf(text: &str) -> DmfOp {
    DmfOp::Conf { text: text.to_string() }
}

fn on_dirty(auto: bool) -> DmfOp {
    conf(&format!(
        "FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR={}\nFSCK_IMAGE=/mnt/MINIX",
        if auto { "YES" } else { "NO" }
    ))
}

fn pass(c: &DmfCase) {
    match run_dmf(c, DmfMode::Clean) {
        Ok(r) => {
            if !r.passed {
                panic!(
                    "clean case failed: {r:?}\n{}",
                    diff_report(c).unwrap_or_default()
                );
            }
        }
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn dmf_parity_pins() {
    // A clean volume, hook on, read-only: silent and inert.
    pass(&case(vec![
        on_dirty(false),
        DmfOp::Reset,
        DmfOp::Run,
    ]));
    // Dirty s_state: warn and exit 1, never write, no `-p`.
    for v in [0u16, 2, 0x8000, 0xFFFF] {
        pass(&case(vec![on_dirty(false), DmfOp::SetState(v), DmfOp::Run]));
    }
    // Authorized auto-repair: repaired, s_state becomes 1, the follow-up
    // runs are quiet and write nothing.
    pass(&case(vec![
        on_dirty(true),
        DmfOp::SetState(0),
        DmfOp::Run,
        DmfOp::Run,
        DmfOp::Run,
    ]));
    pass(&case(vec![
        on_dirty(true),
        DmfOp::SetState(0x8000),
        DmfOp::Run,
        DmfOp::Run,
    ]));
    // Bad magic: fail closed, zero writes in both modes.
    for m in [0u16, 0x1234, 0xFFFF, 0x2479] {
        pass(&case(vec![on_dirty(false), DmfOp::SetMagic(m), DmfOp::Run]));
        pass(&case(vec![on_dirty(true), DmfOp::SetMagic(m), DmfOp::SetState(0), DmfOp::Run]));
    }
    // A volume too short for the superblock read: operational rc.
    for len in [0u32, 1, 1024, 1500, 2047] {
        pass(&case(vec![on_dirty(true), DmfOp::Truncate(len), DmfOp::Run]));
    }
    // The hook off: no spawn and no writes whatever the image says.
    pass(&case(vec![
        conf("FSCK_ON_DIRTY=NO\nFSCK_AUTO_REPAIR=YES\nFSCK_IMAGE=/mnt/MINIX"),
        DmfOp::SetState(0),
        DmfOp::Run,
    ]));
    pass(&case(vec![
        conf("FSCK_IMAGE=/mnt/MINIX"),
        DmfOp::SetMagic(0),
        DmfOp::Run,
    ]));
    // An empty FSCK_IMAGE is refused before spawning.
    pass(&case(vec![
        conf("FSCK_ON_DIRTY=YES\nFSCK_AUTO_REPAIR=YES\nFSCK_IMAGE="),
        DmfOp::SetState(0),
        DmfOp::Run,
    ]));
    // Canary pokes outside the metadata survive every operation.
    pass(&case(vec![
        on_dirty(true),
        DmfOp::Poke { off: 7, val: 0x5A },
        DmfOp::Poke { off: 900, val: 0xA5 },
        DmfOp::Poke { off: 1100, val: 0x11 },
        DmfOp::Poke { off: 2000, val: 0x22 },
        DmfOp::SetState(0),
        DmfOp::Run,
        DmfOp::Run,
    ]));
    // rc.conf hostility: the parsed FSCK fields and the parse verdict.
    for text in [
        "FSCK_ON_DIRTY=maybe",
        "FSCK_ON_DIRTY=YES\nFSCK_ON_DIRTY",
        "FSCK_IMAGE=x\nFSCK_IMAGE=yyyy",
        "fsck_on_dirty=On\nFsck_Auto_Repair=TRUE\nFSck_Image=\"/tmp/a b\"",
        "  FSCK_ON_DIRTY  =  1  \n# c\nFSCK_IMAGE='/x'",
        "FSCK_ON_DIRTY=YES\nFSCK_IMAGE=",
        "UNKNOWN=1\nFSCK_ON_DIRTY=no\nFSCK_AUTO_REPAIR=off",
        "FSCK_ON_DIRTY=YES\nFSCK_IMAGE=/mnt/MINIX",
        "",
    ] {
        pass(&case(vec![conf(text), DmfOp::Reset, DmfOp::Run]));
    }
    // A long FSCK_IMAGE is a parse error, leaving the earlier fields set.
    let long = "i".repeat(70);
    pass(&case(vec![
        DmfOp::Conf { text: format!("FSCK_ON_DIRTY=YES\nFSCK_IMAGE={long}") },
        DmfOp::SetState(0),
        DmfOp::Run,
    ]));
}

#[test]
fn dmf_mutation_negative_controls() {
    // Dirty means clean.
    let dirty = case(vec![on_dirty(false), DmfOp::SetState(0), DmfOp::Run]);
    pass(&dirty);
    let r = run_dmf(&dirty, DmfMode::StateClean).expect("run");
    assert!(!r.passed, "StateClean must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dmf:fsckrc"), "{r:?}");

    // Always preen, even when FSCK_AUTO_REPAIR=0.
    let readonly = case(vec![on_dirty(false), DmfOp::SetState(0), DmfOp::Run]);
    let r = run_dmf(&readonly, DmfMode::AlwaysPreen).expect("run");
    assert!(!r.passed, "AlwaysPreen must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dmf:argv"), "{r:?}");

    // Fail-closed dropped: a bad-magic dirty image gets marked clean.
    let bad = case(vec![on_dirty(true), DmfOp::SetMagic(0x1234), DmfOp::SetState(0), DmfOp::Run]);
    pass(&bad);
    let r = run_dmf(&bad, DmfMode::UnfixDropped).expect("run");
    assert!(!r.passed, "UnfixDropped must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dmf:guard"), "{r:?}");

    // `no` is no longer a boolean.
    let nobool = case(vec![conf("FSCK_ON_DIRTY=no\nFSCK_IMAGE=/mnt/MINIX"), DmfOp::Run]);
    pass(&nobool);
    let r = run_dmf(&nobool, DmfMode::NoBool).expect("run");
    assert!(!r.passed, "NoBool must fail: {r:?}");
    assert_eq!(r.failure_signature.as_deref(), Some("dmf:conf"), "{r:?}");

    // The clean replay is byte-identical.
    let multi = case(vec![on_dirty(true), DmfOp::SetState(0), DmfOp::Run, DmfOp::Run]);
    let r = run_dmf(&multi, DmfMode::Clean).expect("run");
    assert!(r.passed && r.checks.replay_ok, "{r:?}");
}

#[test]
fn dmf_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        on_dirty(true),
        DmfOp::Poke { off: 10, val: 7 },
        DmfOp::SetState(0),
        DmfOp::Run,
        DmfOp::Run,
    ]);
    let cands = dmf_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn dmf_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1226)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("dmf_shrink"),
        dmf_gen(),
        |c: &DmfCase| c.in_support(),
        |c: &DmfCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("dmf_mutate"),
        dmf_gen(),
        |c: &DmfCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn dmf_property() {
    let config = Config::default()
        .name("dmf_cases")
        .seed(0xA2_1227)
        .tests(100)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .no_regressions();
    let report = check(&config, dmf_gen(), |case: DmfCase| {
        pass(&case);
    });
    assert!(report.passed(), "dirty_mount_fsck property failed:\n{report}");
}

#[test]
fn dmf_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("dmf_mutation")
        .seed(0xA2_1228)
        .tests(40)
        .budget(Duration::from_secs(900))
        .timeout(Duration::from_secs(1200))
        .failures(2)
        .no_regressions();
    let report = check(&config, dmf_gen(), |case: DmfCase| {
        let res = run_dmf_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "dmf:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("dmf:")),
        "expected a dmf signature in {signatures:?}"
    );
}
