//! A2-1380: ROCK-72 `maux_resolve_route` -- the A2-1374 shared
//! Linux-style resolver and route table pinned against independent
//! Rust models, on the sha256-pinned `route_core.h` / `resolve_core.h`
//! closure compiled by host `gcc` and driven over a transcript
//! protocol; the two A2-1374 flat-gcc host suites (111 + 93 checks)
//! stay the oracle of record.

use a2_ephyra_adapter::case::{MrrCase, MrrInput, mrr_gen};
use a2_ephyra_adapter::maux_resolve_route::{
    MRR_MUTATIONS, MrrMut, mrr_pins, mrr_tree, mrr_witness_case, run_mrr,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &MrrCase) {
    match run_mrr(c, MrrMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = mrr_tree().expect("pinned tree resolves");
    for (name, ok) in mrr_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = mrr_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_mrr(&case, MrrMut::Clean).unwrap();
    let b = run_mrr(&case, MrrMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn all_mutations_kill_on_witness() {
    let case = mrr_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in MRR_MUTATIONS {
        let r = run_mrr(&case, m).expect("run mutant");
        eprintln!("mrr mutation {} killed={} sig={:?}", m.tag(), !r.passed, r.failure_signature);
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 6, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default().name("mrr_cases").seed(0xA2_1380).tests(16).budget(Duration::from_secs(120)).no_regressions();
    let report = check(&cfg, mrr_gen(), |case: MrrCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "maux_resolve_route property failed:\n{report}");
    let base = Config::default().seed(0xA2_1380).tests(40).budget(Duration::from_secs(120)).no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("mrr_shrink"),
        mrr_gen(),
        |c: &MrrCase| c.in_support(),
        |c: &MrrCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("mrr_mutate"),
        mrr_gen(),
        |c: &MrrCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn single_inputs_cover_each_kind() {
    let reply = vec![
        0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0, 1, b'a', 3, b'c', b'o', b'm', 0, 0, 1,
        0, 1, 0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 1, 2, 3, 4,
    ];
    let mk = |kind: u8, a: u32, b: u32, c: u32, d: u32, text: &str, name: &str| MrrInput {
        kind,
        a,
        b,
        c,
        d,
        text: text.as_bytes().to_vec(),
        name: name.as_bytes().to_vec(),
    };
    for inp in [
        mk(0, 8, 0, 0, 0, "10.42.0.0/24 dev w5100\n", ""),
        mk(1, 2, 0x08080808, 8, 0, "10.42.0.0/24 dev w5100\ndefault dev w5100 via 10.42.0.1\n", ""),
        mk(2, 3, 600, 0, 0, "10.42.0.0/24 dev w5100\ndefault dev w5100 via 10.42.0.1 metric 100\n", ""),
        mk(3, 0x08080808, 3, 128, 0, "10.42.0.0/24 dev w5100 src 10.42.0.2\ndefault dev w5100 via 10.42.0.1 metric 100\n", ""),
        mk(4, 0, 8, 0, 0, "ip 10.77.0.2\nmask 255.255.255.0\ngw 10.77.0.1\n", ""),
        mk(5, 0, 0, 0, 0, "Driver w5100: W5100 slot 3\n", ""),
        mk(6, 520, 0, 0, 0, "203.0.113.5 lab-host\n", "lab-host"),
        mk(7, 0, 0, 0, 0, "nameserver 203.0.113.1\nsearch a.com\n", ""),
        mk(8, 0, 200, 0, 0, "search a.com\n", "host"),
        mk(9, 0x1234, 64, 0, 0, "", "example.com"),
        mk(10, 0x1234, 64, 0, 0, "", "example.com"),
        MrrInput { kind: 11, a: 0x1234, b: 0, c: 0, d: 0, text: reply, name: b"a.com".to_vec() },
    ] {
        let case = MrrCase { inputs: vec![inp] };
        assert!(case.in_support());
        pass(&case);
    }
}
