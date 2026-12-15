//! A2-1130: P4.7 `/bin/pkg` slice — the real `pkg.c` must parse each
//! cached index, merge `repo0.txt..repoN.txt` in order, and upgrade
//! `installed.txt` exactly as the transcription predicts, with the
//! fail-closed size/SHA-256 verify and a named mutation (NoVerify).

use a2_ephyra_adapter::case::{PkgCase, PkgOrigin, PkgRepo, pkg_gen};
use a2_ephyra_adapter::oracle::assert_pkg_case;
use a2_ephyra_adapter::pkg::{PkgMode, parse_index, pkg_c_path, run_pkg, run_pkg_mode};
use a2_ephyra_adapter::sha256::sha256_hex;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn origin(label: &str, files: &[(&str, &[u8])]) -> PkgOrigin {
    PkgOrigin {
        label: label.into(),
        files: files.iter().map(|(r, d)| (r.to_string(), d.to_vec())).collect(),
    }
}

fn repo(origin_label: Option<&str>, lines: &[String]) -> PkgRepo {
    PkgRepo { origin: origin_label.map(|s| s.to_string()), lines: lines.to_vec() }
}

fn case(
    origins: Vec<PkgOrigin>,
    repos: Vec<PkgRepo>,
    installed: &[String],
    prior: &[(&str, &[u8])],
) -> PkgCase {
    PkgCase {
        origins,
        repos,
        installed: installed.to_vec(),
        prior: prior.iter().map(|(n, d)| (n.to_string(), d.to_vec())).collect(),
    }
}

fn zeros() -> String {
    "0".repeat(64)
}

#[test]
fn pkg_sha256_kats() {
    assert_eq!(
        sha256_hex(b""),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
    );
    assert_eq!(
        sha256_hex(b"abc"),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    );
}

#[test]
fn pkg_artifacts_resolve() {
    let p = pkg_c_path().expect("pkg.c must resolve (A2_PKG_C or sibling a2-1114)");
    assert!(p.exists(), "pkg.c at {}", p.display());
    let z = zeros();
    let c = case(
        vec![origin("o0", &[("files/app.bin", b"hi")])],
        vec![repo(Some("o0"), &[format!("app|1.0|2|{z}|files/app.bin|s")])],
        &[format!("app|0.0|{z}")],
        &[],
    );
    let r = run_pkg(&c, false).expect("pkg run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.rc, 1, "zero hash must fail the verify");
}

#[test]
fn pkg_parse_and_merge_pins() {
    let sha = sha256_hex(b"payload");
    // Model-level parse pins (the same lines go through the driver in
    // run_pkg below): six fields exactly, safe name/relpath, size/sha.
    let ok = parse_index(&[
        "# comment".into(),
        format!("app|1.0|7|{sha}|files/app.bin|a package"),
    ])
    .unwrap();
    assert_eq!(ok.len(), 1);
    assert_eq!(ok[0].size, 7);
    for bad in [
        "short|1.0|3".to_string(),
        format!("tool|1.0|3|{sha}|files/x|sum|extra"),
        format!("../evil|1.0|3|{sha}|files/x|sum"),
        format!("tool|1.0|3|{sha}|../x|sum"),
        format!("tool|1.0|x|{sha}|files/x|sum"),
        "tool|1.0|3|short|files/x|sum".to_string(),
    ] {
        assert!(parse_index(std::slice::from_ref(&bad)).is_err(), "must fail: {bad}");
    }
    assert!(parse_index(&[]).unwrap().is_empty());

    // Multi-repo merge: repo1 is malformed and must be skipped, repo0 and
    // repo2 entries concatenate in file order.
    let c = case(
        vec![origin("o0", &[("files/a.bin", b"aaa")])],
        vec![
            repo(Some("o0"), &[format!("app|1.0|3|{}|files/a.bin|one", sha256_hex(b"aaa"))]),
            repo(None, &[format!("broken|1.0|1|{}", "x".repeat(10))]),
            repo(Some("o0"), &[format!("app|2.0|3|{}|files/a.bin|two", sha256_hex(b"aaa"))]),
        ],
        &[], // no installed lines: merge-only check
        &[],
    );
    let r = run_pkg(&c, false).expect("pkg run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.rc, 0, "no installed lines -> nothing to upgrade");
    // The model checks the merged list; assert the driver agrees by a
    // direct model call through the failure-free run above. Also verify
    // the model itself sees both repos.
    let m = a2_ephyra_adapter::pkg::model(&c, "/tmp/x");
    assert_eq!(m.merged.len(), 2);
    assert_eq!(m.merged[0].version, "1.0");
    assert_eq!(m.merged[1].version, "2.0");
    assert!(m.parses[1].is_err());
}

#[test]
fn pkg_upgrade_pins() {
    // Success: version differs -> payload verified -> lowercase install,
    // database upserted, prior binary replaced.
    let payload = b"hello pkg";
    let sha = sha256_hex(payload);
    let z = zeros();
    let good = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len())])],
        &[format!("app|0.0|{z}")],
        &[("app", b"old bytes")],
    );
    let r = run_pkg(&good, false).expect("pkg run");
    assert!(r.passed && r.rc == 0, "{r:?}");
    assert_eq!(r.db_len, 1);
    assert_eq!(r.bin_files, 1);

    // Already current: no install, no rewrite.
    let current = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len())])],
        &[format!("app|1.0|{sha}")],
        &[],
    );
    let r = run_pkg(&current, false).expect("pkg run");
    assert!(r.passed && r.rc == 0, "{r:?}");
    assert_eq!(r.bin_files, 0);

    // Hash mismatch: fail closed, prior binary preserved, db untouched.
    let bad = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{z}|files/app.bin|s", payload.len())])],
        &[format!("app|0.0|{z}")],
        &[("app", b"old bytes")],
    );
    let r = run_pkg(&bad, false).expect("pkg run");
    assert!(r.passed && r.rc == 1, "{r:?}");
    assert_eq!(r.bin_files, 1, "the prior binary stays");

    // Size mismatch: fail closed too.
    let sized = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len() + 1)])],
        &[format!("app|0.0|{z}")],
        &[],
    );
    let r = run_pkg(&sized, false).expect("pkg run");
    assert!(r.passed && r.rc == 1, "{r:?}");

    // No origin sidecar: an upgrade candidate cannot be fetched.
    let noorigin = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(None, &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len())])],
        &[format!("app|0.0|{z}")],
        &[],
    );
    let r = run_pkg(&noorigin, false).expect("pkg run");
    assert!(r.passed && r.rc == 1, "{r:?}");

    // Missing payload file, and the ProDOS target-name gate.
    let missing = case(
        vec![origin("o0", &[("files/other.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len())])],
        &[format!("app|0.0|{z}")],
        &[],
    );
    let r = run_pkg(&missing, false).expect("pkg run");
    assert!(r.passed && r.rc == 1, "{r:?}");
    let illegal = case(
        vec![origin("o0", &[("files/x.bin", payload)])],
        vec![repo(Some("o0"), &[format!("under_score|1.0|{}|{sha}|files/x.bin|s", payload.len())])],
        &[format!("under_score|0.0|{z}")],
        &[],
    );
    let r = run_pkg(&illegal, false).expect("pkg run");
    assert!(r.passed && r.rc == 1, "{r:?}");

    // Unknown package: silently skipped, rc 0.
    let ghost = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len())])],
        &[format!("ghost|1.0|{z}")],
        &[],
    );
    let r = run_pkg(&ghost, false).expect("pkg run");
    assert!(r.passed && r.rc == 0, "{r:?}");

    // Mixed-case package installs lowercase.
    let upper = case(
        vec![origin("o0", &[("files/up.bin", payload)])],
        vec![repo(Some("o0"), &[format!("Upper|1.0|{}|{sha}|files/up.bin|s", payload.len())])],
        &[format!("Upper|0.0|{z}")],
        &[],
    );
    let r = run_pkg(&upper, false).expect("pkg run");
    assert!(r.passed && r.rc == 0, "{r:?}");
    assert_eq!(r.bin_files, 1);
}

#[test]
fn pkg_shrink_candidates_are_bounded_and_smaller() {
    let z = zeros();
    let c = case(
        vec![origin("o0", &[("files/a.bin", b"aa")])],
        vec![repo(Some("o0"), &[format!("app|1.0|2|{z}|files/a.bin|s")])],
        &[format!("app|0.0|{z}")],
        &[("app", b"old")],
    );
    let cands = pkg_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate {cand:?} not smaller");
        assert!(cand.in_support(), "candidate {cand:?} out of support");
    }
}

#[test]
fn pkg_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2116A)
        .tests(200)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("pkg_shrink"),
        pkg_gen(),
        |c: &PkgCase| c.in_support(),
        |c: &PkgCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("pkg_mutate"),
        pkg_gen(),
        |c: &PkgCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn pkg_property() {
    let config = Config::default()
        .name("pkg_contract")
        .seed(0xA2116B)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, pkg_gen(), |c: PkgCase| {
        if c.in_support() {
            assert_pkg_case(&c, false);
        }
    });
    assert!(report.passed(), "pkg property failed:\n{report}");
}

/// Mandatory negative control: disabling the SHA-256 branch must let the
/// corrupt payload install (rc/db/bin diverge); NoTrack must lose the
/// database update after a successful install; both replay identically.
#[test]
fn pkg_mutation_negative_control() {
    let z = zeros();
    let kill = case(
        vec![origin("o0", &[("files/app.bin", b"hi")])],
        vec![repo(Some("o0"), &[format!("app|1.0|2|{z}|files/app.bin|s")])],
        &[format!("app|0.0|{z}")],
        &[],
    );
    let clean = run_pkg(&kill, false).expect("clean run");
    assert!(clean.passed && clean.rc == 1, "{clean:?}");
    assert_eq!(clean.bin_files, 0, "verified failure must not install");

    let mutated = run_pkg(&kill, true).expect("NoVerify run");
    assert!(!mutated.passed, "NoVerify must diverge");
    assert_eq!(mutated.failure_signature.as_deref(), Some("pkg:rc"), "{mutated:?}");
    assert_eq!(mutated.rc, 0, "the corrupted payload installs without the verify");
    let replay1 = run_pkg(&kill, true).unwrap();
    let replay2 = run_pkg(&kill, true).unwrap();
    assert_eq!((replay1.rc, replay1.bin_files, replay1.db_len), (replay2.rc, replay2.bin_files, replay2.db_len));

    // NoTrack: a clean success installs but does not record it.
    let payload = b"hello pkg";
    let sha = sha256_hex(payload);
    let ok = case(
        vec![origin("o0", &[("files/app.bin", payload)])],
        vec![repo(Some("o0"), &[format!("app|1.0|{}|{sha}|files/app.bin|s", payload.len())])],
        &[format!("app|0.0|{z}")],
        &[],
    );
    assert!(run_pkg(&ok, false).unwrap().passed);
    let nt = run_pkg_mode(&ok, PkgMode::NoTrack).expect("NoTrack run");
    assert!(!nt.passed, "NoTrack must diverge");
    assert_eq!(nt.failure_signature.as_deref(), Some("pkg:db"), "{nt:?}");
    assert_eq!(nt.rc, 0);
    assert_eq!(nt.bin_files, 1, "the install itself still lands");

    // Search under NoVerify: any bad-sha install is a counterexample.
    let config = Config::default()
        .name("pkg_mutation_control")
        .seed(0xA2116C)
        .tests(20)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, pkg_gen(), |c: PkgCase| {
        if !c.in_support() {
            return;
        }
        let res = run_pkg(&c, true).expect("mutated run");
        if !res.passed {
            assert_pkg_case(&c, true);
        }
    });
    assert!(!report.passed(), "NoVerify search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("00") || debug.contains("installed"),
        "shrunk counterexample must keep an index/installed line, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("pkg:")),
        "expected a pkg mutation signature, got {signatures:?} (report: {report})"
    );
}
