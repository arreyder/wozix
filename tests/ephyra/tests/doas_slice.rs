//! A2-1128: P4.6 doas slice — the real `doas_core.h` parser and matcher
//! are driven over generated `/etc/doas.conf` cases: per-line parse,
//! first-match precedence (the shipping contract; the A2-1128 dispatch
//! text's "last-match" is reproduced by the mutation), user/group/target/
//! cmd matching, malformed-line fail-closed, shrinker, and 2x identical
//! concrete replay.

use a2_ephyra_adapter::case::{DoasCase, DoasLine, DoasRuleCase, doas_gen};
use a2_ephyra_adapter::doas::{BAD_LINES, doas_core_path, model, parse_line, run_doas};
use a2_ephyra_adapter::oracle::assert_doas_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn rule(action: u8, nopass: bool, is_group: bool, subject: &str, target: &str, cmd: &str) -> DoasLine {
    DoasLine::Rule(DoasRuleCase {
        action,
        nopass,
        is_group,
        subject: subject.into(),
        target: target.into(),
        cmd: cmd.into(),
    })
}

fn case(lines: Vec<DoasLine>, user: &str, groups: &[&str], target: &str, cmd: &str) -> DoasCase {
    DoasCase {
        lines,
        user: user.into(),
        groups: groups.iter().map(|g| g.to_string()).collect(),
        target: target.into(),
        cmd: cmd.into(),
    }
}

fn run(c: &DoasCase) -> a2_ephyra_adapter::doas::DoasResult {
    run_doas(c, false).expect("doas driver run")
}

#[test]
fn doas_artifacts_resolve() {
    let p = doas_core_path().expect("doas_core.h must resolve (A2_DOAS_CORE or sibling a2-1114)");
    assert!(p.exists(), "doas_core.h at {}", p.display());
    let r = run(&case(vec![rule(1, false, false, "alice", "", "")], "alice", &[], "root", "/bin/ls"));
    assert!(r.passed, "{r:?}");
    assert_eq!(r.action, "permit");
}

#[test]
fn doas_parse_and_match_pins() {
    // The model rejects every malformed pattern the header documents.
    for bad in BAD_LINES {
        assert!(parse_line(bad).is_err(), "must be malformed: {bad:?}");
    }
    // Comments/blanks are skipped, not rules.
    assert_eq!(parse_line("# comment").unwrap(), None);
    assert_eq!(parse_line("").unwrap(), None);
    assert_eq!(parse_line("   \t").unwrap(), None);

    // :wheel matches a member, not a non-member.
    let wheel = case(
        vec![rule(1, false, true, "wheel", "", "")],
        "apple",
        &["wheel"],
        "root",
        "/bin/ls",
    );
    assert!(run(&wheel).passed);
    let nonmember = case(
        vec![rule(1, false, true, "wheel", "", "")],
        "bob",
        &[],
        "root",
        "/bin/ls",
    );
    let r = run(&nonmember);
    assert!(r.passed && r.action == "deny" && r.matched.is_none(), "{r:?}");

    // as/cmd restrictions: full path or base name, target exact.
    let restricted = vec![rule(1, true, false, "alice", "root", "ls")];
    let ok = run(&case(restricted.clone(), "alice", &[], "root", "/bin/ls"));
    assert!(ok.passed && ok.action == "permit" && ok.nopass, "{ok:?}");
    let base = run(&case(restricted.clone(), "alice", &[], "root", "ls"));
    assert!(base.passed && base.action == "permit");
    for (target, cmd) in [("root", "/bin/cat"), ("bin", "/bin/ls")] {
        let r = run(&case(restricted.clone(), "alice", &[], target, cmd));
        assert!(r.passed && r.action == "deny", "{target} {cmd}: {r:?}");
    }

    // FIRST match wins, in both orders (the shipping contract).
    let deny_then_permit = case(
        vec![
            rule(0, false, false, "bob", "", ""),
            rule(1, false, false, "bob", "", ""),
        ],
        "bob",
        &[],
        "root",
        "/bin/ls",
    );
    let a = run(&deny_then_permit);
    assert!(a.passed && a.matched == Some(0) && a.action == "deny" && a.nmatch == 2, "{a:?}");
    let permit_then_deny = case(
        vec![
            rule(1, false, false, "bob", "", ""),
            rule(0, false, false, "bob", "", ""),
        ],
        "bob",
        &[],
        "root",
        "/bin/ls",
    );
    let b = run(&permit_then_deny);
    assert!(b.passed && b.matched == Some(0) && b.action == "permit", "{b:?}");

    // A malformed line is not a rule and cannot grant anything; with no
    // valid rule the request is denied (fail closed).
    let malformed_only = case(
        vec![DoasLine::Bad(3), DoasLine::Skip],
        "bob",
        &[],
        "root",
        "/bin/ls",
    );
    let m = run(&malformed_only);
    assert!(m.passed && m.matched.is_none() && m.action == "deny" && m.rules.is_empty(), "{m:?}");
    // A valid permit still works when a malformed line precedes it.
    let mixed = case(
        vec![DoasLine::Bad(0), rule(1, true, false, "bob", "", "")],
        "bob",
        &[],
        "root",
        "/bin/ls",
    );
    let x = run(&mixed);
    assert!(x.passed && x.matched == Some(0) && x.action == "permit", "{x:?}");
}

#[test]
fn doas_shrink_candidates_are_bounded_and_smaller() {
    let c = case(
        vec![
            rule(1, false, false, "alice", "root", "/bin/ls"),
            rule(0, false, true, "wheel", "", "ls"),
            DoasLine::Bad(4),
        ],
        "alice",
        &["wheel"],
        "root",
        "/bin/ls",
    );
    let cands = doas_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate {cand:?} not smaller");
        assert!(cand.in_support(), "candidate {cand:?} out of support");
    }
}

#[test]
fn doas_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2114A)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("doas_shrink"),
        doas_gen(),
        |c: &DoasCase| c.in_support(),
        |c: &DoasCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("doas_mutate"),
        doas_gen(),
        |c: &DoasCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn doas_property() {
    let config = Config::default()
        .name("doas_contract")
        .seed(0xA2114B)
        .tests(30)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, doas_gen(), |c: DoasCase| {
        if c.in_support() {
            assert_doas_case(&c, false);
        }
    });
    assert!(report.passed(), "doas property failed:\n{report}");
}

/// Mandatory negative control: flipping `doas_first` to last-match must
/// fail `doas:first_match` (and the decision) on a two-rule precedence
/// case, reproduce identically, and shrink to exactly the two matching
/// rules; the unmutated header passes the same input.
#[test]
fn doas_mutation_negative_control() {
    let pinned = case(
        vec![
            rule(1, false, false, "alice", "", ""),
            rule(0, false, false, "alice", "", ""),
        ],
        "alice",
        &[],
        "root",
        "/bin/ls",
    );

    let clean = run(&pinned);
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert_eq!(clean.matched, Some(0));
    assert_eq!(clean.action, "permit");
    assert_eq!(clean.nmatch, 2);

    let mutated = run_doas(&pinned, true).expect("mutated doas run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("doas:first_match"),
        "mutated signature: {mutated:?}"
    );
    assert_eq!(mutated.matched, Some(1), "the mutated header picks the last match");
    assert_eq!(mutated.action, "deny");
    assert!(mutated.checks.nmatch, "the match predicate is unchanged");

    // 2x identical concrete replay of the mutated header.
    let replay1 = run_doas(&pinned, true).expect("replay 1");
    let replay2 = run_doas(&pinned, true).expect("replay 2");
    assert_eq!(replay1.matched, replay2.matched);
    assert_eq!(replay1.action, replay2.action);
    assert_eq!(replay1.nmatch, replay2.nmatch);
    assert!(mutated.checks.replay_identical);

    // With a single matching rule the direction cannot be observed.
    let single = case(
        vec![rule(1, false, false, "alice", "", "")],
        "alice",
        &[],
        "root",
        "/bin/ls",
    );
    assert!(run(&single).passed);
    assert!(run_doas(&single, true).unwrap().passed);

    // Search under mutation: shrinks to exactly the two matching rules.
    let config = Config::default()
        .name("doas_mutation_control")
        .seed(0xA2114C)
        .tests(30)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, doas_gen(), |d: DoasCase| {
        if !d.in_support() {
            return;
        }
        let res = run_doas(&d, true).expect("driver run");
        if !res.passed {
            assert_doas_case(&d, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert_eq!(
        debug.matches("Rule(DoasRuleCase").count(),
        2,
        "shrunk counterexample must keep exactly two rules, got {debug}"
    );
    assert!(
        debug.contains("target: \"\"") && debug.contains("cmd: \"\""),
        "shrink must clear the optional clauses, got {debug}"
    );
    let m = model(&pinned);
    assert_eq!(m.nmatch, 2);
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"doas:first_match"),
        "expected doas:first_match signature, got {signatures:?} (report: {report})"
    );
}
