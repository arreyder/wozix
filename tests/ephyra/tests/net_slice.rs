//! A2-1096: ROCK-P2d `#8` socket/SSC/net slice — SLIP framing,
//! byte-stuffing, CRC and fragmented/corrupted-frame recovery against
//! production `os/maux/netd/slip_crc.c` (host-gcc build), checked
//! against a Rust port of the encoder + `slip_rx_byte` receiver.
//! Mutation control: credit byte ($16) no longer escaped, temp copy.

use a2_ephyra_adapter::case::{NetCase, Seg, net_gen};
use a2_ephyra_adapter::net::{RxModel, run_net, seg_wire, slip_encode_model};
use a2_ephyra_adapter::oracle::assert_net_case;
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn fixed_case() -> NetCase {
    NetCase {
        segs: vec![
            Seg::Frame { ty: 0x40, body: b"hello\x7e\x7d\x11\x13\x16world".to_vec() },
            Seg::Corrupt { ty: 0x01, body: b"credit".to_vec(), flip_at: 3, xor: 0xFF },
            Seg::Truncated { ty: 0x70, body: b"partial-frame".to_vec(), keep: 4 },
            Seg::Frame { ty: 0x80, body: vec![] },
            Seg::Oversize,
            Seg::Frame { ty: 0x40, body: b"after".to_vec() },
        ],
    }
}

#[test]
fn net_artifacts_resolve() {
    assert!(
        a2_ephyra_adapter::net::net_artifact_map().contains_key("net_harness"),
        "gcc slip harness build must resolve"
    );
}

#[test]
fn net_model_known_vectors() {
    // Empty frame body: type + CRC only.
    let w = slip_encode_model(0x01, b"").expect("encodes");
    assert_eq!(w.first(), Some(&0x7E));
    assert_eq!(w.last(), Some(&0x7E));
    let mut rx = RxModel::default();
    let evs = rx.feed(&w);
    assert_eq!(evs, vec![(1, Some((0x01, vec![])))]);
    assert_eq!(rx.frames, 1);
    // Stray FLAGs produce no events.
    let mut rx2 = RxModel::default();
    assert!(rx2.feed(&[0x7E, 0x7E, 0x7E]).is_empty());
    // seg_wire for Oversize is FLAG + 600 + FLAG.
    assert_eq!(seg_wire(&Seg::Oversize).len(), 602);
}

#[test]
fn net_shrink_candidates_are_bounded_and_smaller() {
    let case = NetCase {
        segs: vec![
            Seg::Frame { ty: 0x40, body: vec![0x16; 100] },
            Seg::Corrupt { ty: 0x01, body: vec![1, 2, 3], flip_at: 2, xor: 0xFF },
            Seg::Raw(vec![0x7E; 20]),
            Seg::Truncated { ty: 0x70, body: vec![9; 20], keep: 5 },
            Seg::Oversize,
            Seg::Frame { ty: 0x80, body: vec![0x7D; 50] },
        ],
    };
    let cands = net_gen().shrink_candidates(&case);
    assert!(!cands.is_empty() && cands.len() <= 60, "candidate count {} must be bounded", cands.len());
    for c in &cands {
        assert!(c.size() < case.size(), "candidate not smaller");
        assert!(c.in_support(), "candidate out of support");
    }
}

#[test]
fn net_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2109E)
        .tests(150)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("net_shrink"),
        net_gen(),
        |c: &NetCase| c.in_support(),
        |c: &NetCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("net_mutate"),
        net_gen(),
        |c: &NetCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn net_property() {
    let config = Config::default()
        .name("slip_framing_recovery")
        .seed(0xA2109F)
        .tests(30)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, net_gen(), |case: NetCase| {
        assert_net_case(&case, false);
    });
    assert!(report.passed(), "SLIP property failed:\n{report}");
}

/// Mandatory negative control: credit-escape mutation must fail
/// `net:encode_mismatch`, reproduce 2x byte-identically, shrink to a
/// single $16-bearing frame, and pass unmutated at the same case.
#[test]
fn net_mutation_negative_control() {
    let case = fixed_case();

    let clean = run_net(&case, false).expect("clean net run");
    assert!(clean.passed, "unmutated case must pass: {clean:?}");
    assert!(clean.frames >= 3 && clean.crc_errors >= 1 && clean.oversize >= 1,
        "fixed case must exercise good/crc/oversize paths: {clean:?}");

    let mutated = run_net(&case, true).expect("mutated net run");
    assert!(!mutated.passed, "mutated case must fail");
    assert_eq!(
        mutated.failure_signature.as_deref(),
        Some("net:encode_mismatch"),
        "mutated signature: {mutated:?}"
    );
    assert!(mutated.checks.rx_events_ok && mutated.checks.counters_ok,
        "rx side uses the clean build and must still match: {mutated:?}");

    let replay1 = run_net(&case, true).expect("replay 1");
    let replay2 = run_net(&case, true).expect("replay 2");
    assert_eq!(replay1.failure_signature, mutated.failure_signature);
    assert_eq!(replay1.failure_signature, replay2.failure_signature);
    assert_eq!(replay1.wire_len, replay2.wire_len);
    assert_eq!(
        (replay1.frames, replay1.crc_errors, replay1.oversize, replay1.resyncs),
        (replay2.frames, replay2.crc_errors, replay2.oversize, replay2.resyncs)
    );

    let config = Config::default()
        .name("net_mutation_control")
        .seed(0xA210A0)
        .tests(25)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, net_gen(), |c: NetCase| {
        let res = run_net(&c, true).expect("driver run");
        if !res.passed {
            assert_net_case(&c, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    // Minimal: one frame whose body is the single credit byte (or a
    // one-byte body containing it), possibly with the type carrying it.
    let n_frames = debug.matches("Frame {").count()
        + debug.matches("Corrupt {").count()
        + debug.matches("Truncated {").count();
    assert!(n_frames <= 1, "shrunk counterexample must have <=1 frame seg: {debug}");
    assert!(debug.contains("22") || debug.contains("0x16") || debug.contains(", 22"),
        "shrunk counterexample must involve the $16 credit byte: {debug}");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.contains(&"net:encode_mismatch"),
        "expected net:encode_mismatch signature, got {signatures:?} (report: {report})"
    );
}
