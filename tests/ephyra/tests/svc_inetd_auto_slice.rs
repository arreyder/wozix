//! A2-1259: ROCK Slice 33 `svc_inetd_auto` — the A2-1246 `ENABLE_INETD=AUTO`
//! boot predicate, the `inetd_conf.h` high-bit/CR parser, the `service inetd`
//! argv contract and the W5100 `ksock_listen(0) == EINVAL` guard, driven
//! through the real guest-branch code and checked against an independent Rust
//! reference model.

use a2_ephyra_adapter::case::{
    SiaCase, SiaInput, SIA_CMDLINE_POOL, SIA_CONF_POOL, SIA_ICONF_POOL, sia_gen,
};
use a2_ephyra_adapter::svc_inetd_auto::{
    SIA_PROBE_PORT, SiaMut, cmdline_pool, conf_pool, diff_report, iconf_pool, ref_inetd,
    run_sia, run_sia_clean, sia_driver_pin, sia_tree,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn case(inputs: &[(u8, u8, u8, u8, u8)]) -> SiaCase {
    SiaCase {
        inputs: inputs
            .iter()
            .map(|&(banks, chip, conf, cmdline, iconf)| SiaInput { banks, chip, conf, cmdline, iconf })
            .collect(),
    }
}

fn pass(c: &SiaCase) {
    match run_sia(c, SiaMut::Clean) {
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
fn sia_pools_match_the_case_model() {
    // the generator draws indices, so the pools cannot drift
    assert_eq!(conf_pool().len(), SIA_CONF_POOL);
    assert_eq!(cmdline_pool().len(), SIA_CMDLINE_POOL);
    assert_eq!(iconf_pool().len(), SIA_ICONF_POOL);
}

#[test]
fn sia_parity_pins() {
    // The AUTO corner: an 8-bank chipped machine with ENABLE_INETD=AUTO or
    // unset starts inetd at runlevel 1/2; without a chip, below 8 banks, with
    // noinetd or with ENABLE_INETD=NO it does not.
    pass(&case(&[
        (8, 1, 4, 0, 0),
        (8, 1, 0, 0, 0),
        (8, 1, 4, 5, 0),
        (8, 1, 4, 6, 0),
        (8, 1, 4, 7, 0),
        (8, 1, 6, 0, 0),
        (8, 1, 5, 0, 0),
        (8, 1, 7, 0, 0),
    ]));
    // The bank floor and chip presence.
    pass(&case(&[(6, 1, 4, 0, 0), (7, 1, 4, 0, 0), (8, 0, 4, 0, 0)]));
    // The runlevel axis and the cmdline overrides.
    pass(&case(&[
        (8, 1, 1, 0, 0),
        (8, 1, 2, 0, 0),
        (8, 1, 3, 0, 0),
        (8, 1, 4, 1, 0),
        (8, 1, 4, 3, 0),
        (8, 1, 4, 8, 0),
        (8, 1, 4, 9, 0),
        (8, 1, 10, 0, 0),
    ]));
    pass(&case(&[(8, 1, 11, 0, 0), (8, 1, 5, 0, 0), (8, 1, 9, 0, 0)]));
    // Every inetd.conf pool entry: valid LF/CR/CRLF/high-bit files and the
    // whole reject ladder.
    for iconf in 0..18u8 {
        pass(&case(&[(8, 1, 4, 0, iconf)]));
    }
}

#[test]
fn sia_contract_pins() {
    // the probe port is the pinned non-zero one the driver accepts
    let r = run_sia(&case(&[(8, 1, 4, 0, 0)]), SiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].probe, (1, SIA_PROBE_PORT, true), "{r:?}");
    assert_eq!(r.dut[0].p0, (-1, 22, 0, false), "listen(0) is EINVAL: {r:?}");
    assert_eq!(r.dut[0].q, (7, 0, SIA_PROBE_PORT), "{r:?}");
    // the boot sequence is vidmode,dmesg then the AUTO inetd
    assert_eq!(
        r.dut[0].boot,
        vec![
            vec!["/bin/vidmode", "vidmode", "80"],
            vec!["/bin/dmesg", "dmesg"],
            vec!["/bin/inetd"],
        ],
        "{r:?}"
    );
    // service inetd gets no name marker; netd gets -t; httpd/gopherd their port
    let argv = &r.dut[0].argv;
    let get = |n: &str| argv.iter().find(|(k, _)| k == n).unwrap().1.clone();
    assert_eq!(get("inetd"), vec!["/bin/inetd"], "{r:?}");
    assert_eq!(get("netd"), vec!["/bin/netd", "-t"], "{r:?}");
    assert_eq!(get("httpd"), vec!["/bin/httpd", "-p", "80"], "{r:?}");
    assert_eq!(get("gopherd"), vec!["/bin/gopherd", "-p", "70"], "{r:?}");
    assert_eq!(get("crond"), vec!["/bin/crond", "crond"], "{r:?}");
    // no double start when the runlevel already enabled inetd
    let r = run_sia(&case(&[(8, 1, 3, 0, 1)]), SiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    let inetd_spawns = r.dut[0].boot.iter().filter(|a| a[0] == "/bin/inetd").count();
    assert_eq!(inetd_spawns, 1, "{r:?}");
    // the high-bit CR-only conf parses two services
    let r = run_sia(&case(&[(8, 1, 4, 0, 3)]), SiaMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].conf_rc, 0, "{r:?}");
    assert_eq!(r.dut[0].svcs.len(), 2, "{r:?}");
    // every valid pool entry parses, and every reject verdict is the real one
    for iconf in [0u8, 1, 2, 3, 4, 5, 16, 17] {
        let r = run_sia(&case(&[(8, 1, 4, 0, iconf)]), SiaMut::Clean).expect("run");
        assert!(r.passed, "{r:?}");
        assert_eq!(r.dut[0].conf_rc, 0, "iconf {iconf}: {r:?}");
    }
    let bad = [
        (6u8, "unsupported proto (only tcp)"),
        (7, "program must be an absolute path"),
        (8, "duplicate port"),
        (9, "bad port"),
        (10, "bad port"),
        (11, "too many args"),
        (12, "too many services"),
        (13, "arg too long"),
        (14, "too many fields"),
        (15, "line too long"),
    ];
    for (iconf, err) in bad {
        let r = run_sia(&case(&[(8, 1, 4, 0, iconf)]), SiaMut::Clean).expect("run");
        assert!(r.passed, "{r:?}");
        assert_eq!(r.dut[0].conf_rc, -1, "iconf {iconf}: {r:?}");
        assert_eq!(r.dut[0].conf_err, err, "iconf {iconf}: {r:?}");
    }
    assert_eq!(ref_inetd(b"0 tcp /bin/a\n"), Err("bad port".into()));
    // the driver guard is in the pinned w5100.s
    let tree = sia_tree().expect("tree");
    assert!(sia_driver_pin(&tree), "w5100.s ls_listen guard missing in {tree:?}");
}

#[test]
fn sia_mutation_negative_controls() {
    let auto8 = case(&[(8, 1, 4, 0, 0)]);
    pass(&auto8);
    let expect = |c: &SiaCase, m: SiaMut, sig: &str| {
        let r = run_sia(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        assert_eq!(r.failure_signature.as_deref(), Some(sig), "{m:?}: {r:?}");
    };
    // the AUTO predicate terms
    expect(&case(&[(7, 1, 4, 0, 0)]), SiaMut::AutoBankFloor, "sia:boot");
    expect(&case(&[(8, 1, 4, 5, 0)]), SiaMut::AutoOptOut, "sia:boot");
    expect(&case(&[(8, 1, 6, 0, 0)]), SiaMut::AutoExplicitNo, "sia:boot");
    // the service argv contract (the A2-1246 bug)
    expect(&auto8, SiaMut::ArgvNameMarker, "sia:argv");
    // the probe and the driver guard
    expect(&auto8, SiaMut::ProbeZero, "sia:probe");
    expect(&auto8, SiaMut::GuardDropped, "sia:probe");
    expect(&case(&[(8, 0, 4, 0, 0)]), SiaMut::ChipAlways, "sia:probe");
    // the high-bit/CR parser
    expect(&case(&[(8, 1, 4, 0, 3)]), SiaMut::CrNotLine, "sia:conf");
    expect(&case(&[(8, 1, 4, 0, 4)]), SiaMut::HighBitMask, "sia:conf");
    expect(&case(&[(8, 1, 4, 0, 4)]), SiaMut::StoreUnmasked, "sia:conf");
    // the clean replay is byte-identical for a multi-input case
    let multi = case(&[
        (8, 1, 4, 0, 0),
        (7, 1, 4, 0, 3),
        (8, 0, 4, 0, 4),
        (8, 1, 6, 0, 0),
        (16, 1, 3, 0, 1),
        (8, 1, 4, 5, 15),
    ]);
    let r = run_sia(&multi, SiaMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
    assert_eq!(r.records, 6, "{r:?}");
}

#[test]
fn sia_shrink_candidates_are_bounded_and_smaller() {
    let c = case(&[(8, 1, 4, 0, 0), (7, 1, 4, 0, 3), (8, 0, 4, 0, 9), (16, 1, 3, 0, 12)]);
    let cands = ephyra::Gen::shrink_candidates(&sia_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 64, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn sia_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1259)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("sia_shrink"),
        sia_gen(),
        |c: &SiaCase| c.in_support(),
        |c: &SiaCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("sia_mutate"),
        sia_gen(),
        |c: &SiaCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn sia_property() {
    let config = Config::default()
        .name("sia_cases")
        .seed(0xA2_125A)
        .tests(60)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, sia_gen(), |case: SiaCase| {
        pass(&case);
    });
    assert!(report.passed(), "svc_inetd_auto property failed:\n{report}");
}

#[test]
fn sia_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("sia_mutation")
        .seed(0xA2_125B)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, sia_gen(), |case: SiaCase| {
        let res = run_sia_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res.failure_signature.clone().unwrap_or_else(|| "sia:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("sia:")),
        "expected a sia signature in {signatures:?}"
    );
}
