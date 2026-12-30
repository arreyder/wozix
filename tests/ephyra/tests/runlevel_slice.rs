//! A2-1127: P5.1 Unix runlevels slice — property search over generated
//! rc.conf/cmdline cases through the **real** a2-1114 `rc_conf.h` host
//! build, fixed preset/override/fallback pins, and the deliberate
//! mutation negative control (patched dmesg preset) with 2x identical
//! replay and a shrinker search.

use a2_ephyra_adapter::case::{Cmd, RunlevelCase, runlevel_gen};
use a2_ephyra_adapter::oracle::assert_runlevel_case;
use a2_ephyra_adapter::runlevel::{rc_conf_path, run_runlevel};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(level: u8, overrides: &[(usize, i8)], cmdline: &[Cmd]) -> RunlevelCase {
    let mut enable = [-1i8; 7];
    for (i, v) in overrides {
        enable[*i] = *v;
    }
    RunlevelCase { default_runlevel: level, enable, cmdline: cmdline.to_vec() }
}

fn run(c: &RunlevelCase) -> a2_ephyra_adapter::runlevel::RunlevelResult {
    run_runlevel(c, false).expect("runlevel driver run")
}

#[test]
fn runlevel_artifacts_resolve() {
    let p = rc_conf_path().expect("rc_conf.h must resolve (A2_RUNLEVEL_RC_CONF or sibling a2-1114)");
    assert!(p.exists(), "rc_conf.h at {}", p.display());
    // Compiles the real header once for the whole test process.
    let r = run(&case(2, &[], &[]));
    assert!(r.passed, "{r:?}");
}

#[test]
fn runlevel_shrink_candidates_are_bounded_and_smaller() {
    let c = case(3, &[(0, 1), (3, 0)], &[Cmd::Other, Cmd::Single, Cmd::Bad]);
    let cands = runlevel_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate {cand:?} not smaller");
        assert!(cand.in_support(), "candidate {cand:?} out of support");
    }
}

#[test]
fn runlevel_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2112A)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("runlevel_shrink"),
        runlevel_gen(),
        |c: &RunlevelCase| c.in_support(),
        |c: &RunlevelCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("runlevel_mutate"),
        runlevel_gen(),
        |c: &RunlevelCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn runlevel_property() {
    let config = Config::default()
        .name("runlevel_contract")
        .seed(0xA2112B)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, runlevel_gen(), |c: RunlevelCase| {
        if c.in_support() {
            assert_runlevel_case(&c, false);
        }
    });
    assert!(report.passed(), "runlevel property failed:\n{report}");
}

#[test]
fn runlevel_presets_overrides_and_boot_args() {
    // Presets: 1 = vidmode only, 2 = + dmesg, 3 = everything.
    let l1 = run(&case(1, &[], &[]));
    let l2 = run(&case(2, &[], &[]));
    let l3 = run(&case(3, &[], &[]));
    assert_eq!(l1.enables, vec![false; 7], "level 1 is vidmode only");
    assert_eq!(l2.enables, vec![true, false, false, false, false, false, false], "level 2 = dmesg");
    assert_eq!(l3.enables, vec![true; 7], "level 3 = all");
    assert_eq!((l1.level, l2.level, l3.level), (1, 2, 3));

    // Explicit ENABLE_* always wins over the preset.
    let win = run(&case(3, &[(0, 0), (5, 1)], &[]));
    assert_eq!(win.enables[0], false, "ENABLE_DMESG=no wins at level 3");
    assert_eq!(win.enables[5], true, "ENABLE_HTTPD=yes wins");
    let single = run(&case(1, &[(4, 1)], &[]));
    assert_eq!(single.enables[4], true, "ENABLE_NETD=yes wins at level 1");

    // Boot args: single = 1; runlevel=N overrides; later words win; a
    // malformed word falls back to DEFAULT_RUNLEVEL.
    let s = run(&case(2, &[], &[Cmd::Single]));
    assert_eq!(s.level, 1);
    let r3 = run(&case(2, &[], &[Cmd::Runlevel(3)]));
    assert_eq!(r3.level, 3);
    assert_eq!(r3.enables, vec![true; 7]);
    let later = run(&case(1, &[], &[Cmd::Runlevel(1), Cmd::Runlevel(3)]));
    assert_eq!(later.level, 3, "later runlevel words win");
    let bad = run(&case(2, &[], &[Cmd::Bad]));
    assert_eq!(bad.level, 2, "malformed runlevel= falls back to DEFAULT_RUNLEVEL");
    let bad_after = run(&case(3, &[], &[Cmd::Runlevel(1), Cmd::Bad]));
    assert_eq!(bad_after.level, 3, "any malformed word forces the fallback");
}

/// Mandatory negative control: the patched dmesg preset must fail
/// `runlevel:enables` at level 2, reproduce identically on two concrete
/// replays, shrink to the minimal no-override case, and pass unmutated.
#[test]
fn runlevel_mutation_negative_control() {
    let c = case(2, &[], &[]);

    let clean = run_runlevel(&c, false).expect("clean runlevel run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert_eq!(clean.enables[0], true, "level 2 preset enables dmesg");

    let mutated = run_runlevel(&c, true).expect("mutated runlevel run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("runlevel:enables"),
        "mutated signature: {mutated:?}"
    );
    assert_eq!(mutated.enables[0], false, "the patched preset disables dmesg at level 2");

    let replay1 = run_runlevel(&c, true).expect("replay 1");
    let replay2 = run_runlevel(&c, true).expect("replay 2");
    assert_eq!(replay1.status_line, replay2.status_line);
    assert_eq!(replay1.status_line, mutated.status_line);
    assert!(mutated.checks.replay_identical);

    // Search under mutation: shrinks to the minimal no-override case.
    let config = Config::default()
        .name("runlevel_mutation_control")
        .seed(0xA2112C)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, runlevel_gen(), |rc: RunlevelCase| {
        if !rc.in_support() {
            return;
        }
        let res = run_runlevel(&rc, true).expect("driver run");
        if !res.passed {
            assert_runlevel_case(&rc, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("default_runlevel: 2") && debug.contains("cmdline: []"),
        "shrunk counterexample must be the minimal level-2 case, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"runlevel:enables"),
        "expected runlevel:enables signature, got {signatures:?} (report: {report})"
    );
}
