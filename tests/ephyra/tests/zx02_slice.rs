//! A2-1130: P3.3/P4.6 ZX02 slice — the real `unzx02_core.h` decoder must
//! round-trip emitted streams byte-for-byte, agree with the reference
//! decoder on truncated/corrupt streams, and fail the two named
//! mutations (off-by-one back-reference offset, dropped literal byte).

use a2_ephyra_adapter::case::{Zx02End, Zx02Plan, Zx02Tok, zx02_gen};
use a2_ephyra_adapter::oracle::assert_zx02_case;
use a2_ephyra_adapter::zx02::{Zx02Mode, decode_model, emit, payload_of, run_zx02, run_zx02_mode};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn lit(bytes: &[u8]) -> Zx02Tok {
    Zx02Tok::Lit { bytes: bytes.to_vec() }
}

fn plan(toks: Vec<Zx02Tok>) -> Zx02Plan {
    Zx02Plan { toks, end: Zx02End::Eos }
}

fn run(p: &Zx02Plan) -> a2_ephyra_adapter::zx02::Zx02Result {
    run_zx02(p, false).expect("clean run")
}

#[test]
fn zx02_roundtrip_pins() {
    // 1-byte payload.
    let one = plan(vec![lit(b"A")]);
    let r = run(&one);
    assert!(r.passed, "{r:?}");
    assert_eq!(r.payload_len, 1);
    assert_eq!(r.out_len, 1);

    // 256-byte literal run (the 8-bit Elias wrap encodes 256).
    let big: Vec<u8> = (0..256).map(|i| (i % 26 + b'a' as usize) as u8).collect();
    let l256 = plan(vec![lit(&big)]);
    let r = run(&l256);
    assert!(r.passed && r.payload_len == 256, "{r:?}");
    assert_eq!(payload_of(&l256).unwrap(), big);

    // Same-offset repeat (initial offset is 1).
    let rep = plan(vec![lit(b"A"), Zx02Tok::Rep { len: 8 }]);
    let r = run(&rep);
    assert!(r.passed && r.out_len == 9, "{r:?}");
    assert_eq!(payload_of(&rep).unwrap(), b"AAAAAAAAA");

    // New offset with a long match (>= 256 bytes) plus a later literal.
    let new = plan(vec![
        lit(b"xy"),
        Zx02Tok::New { len: 256, offset: 2 },
        lit(b"z"),
    ]);
    let r = run(&new);
    let want = payload_of(&new).unwrap();
    assert!(r.passed && r.out_len == want.len() && want.len() == 259, "{r:?}");

    // Window-edge offset (== current dpos) and a >window offset refusal.
    let edge = plan(vec![lit(b"0123456789"), Zx02Tok::New { len: 4, offset: 10 }]);
    assert!(run(&edge).passed);
    let outside = plan(vec![lit(b"a"), Zx02Tok::New { len: 2, offset: 4096 }]);
    let r = run(&outside);
    assert!(r.passed && r.rc < 0, "offset 4096 before output start must be refused: {r:?}");

    // Emit/decode model agreement on the raw stream.
    let stream = emit(&rep).unwrap();
    assert_eq!(decode_model(&stream).unwrap(), payload_of(&rep).unwrap());
}

#[test]
fn zx02_truncated_and_corrupt_agree_with_model() {
    let base = plan(vec![lit(b"hello world"), Zx02Tok::New { len: 6, offset: 11 }]);
    let stream = emit(&base).unwrap();
    assert!(stream.len() > 4, "stream must be long enough to mangle");
    for k in 1..=3u16 {
        let p = Zx02Plan { toks: base.toks.clone(), end: Zx02End::Truncate(k) };
        let r = run(&p);
        assert!(r.passed, "truncate {k}: {r:?}");
    }
    for bit in [0u8, 1, 3, 7] {
        let p = Zx02Plan { toks: base.toks.clone(), end: Zx02End::Flip { index: 1, bit } };
        let r = run(&p);
        assert!(r.passed, "flip bit {bit}: {r:?}");
    }
}

#[test]
fn zx02_shrink_candidates_are_bounded_and_smaller() {
    let c = plan(vec![
        lit(b"abcdefgh"),
        Zx02Tok::New { len: 32, offset: 8 },
        lit(b"tail"),
    ]);
    let cands = zx02_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 8, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate {cand:?} not smaller");
        assert!(cand.in_support(), "candidate {cand:?} out of support");
    }
}

#[test]
fn zx02_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2115A)
        .tests(200)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("zx02_shrink"),
        zx02_gen(),
        |c: &Zx02Plan| c.in_support(),
        |c: &Zx02Plan| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("zx02_mutate"),
        zx02_gen(),
        |c: &Zx02Plan| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn zx02_property() {
    let config = Config::default()
        .name("zx02_contract")
        .seed(0xA2115B)
        .tests(50)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .no_regressions();
    let report = check(&config, zx02_gen(), |p: Zx02Plan| {
        if p.in_support() {
            assert_zx02_case(&p, false);
        }
    });
    assert!(report.passed(), "zx02 property failed:\n{report}");
}

/// Mandatory negative controls: the off-by-one offset must break copies
/// (`zx02:model`) and the dropped-literal mutation must lose output
/// (round-trip); both must replay identically, and the search under the
/// offset mutation shrinks to a plan that still has a back-reference.
#[test]
fn zx02_mutation_negative_control() {
    let pinned = plan(vec![lit(b"abc"), Zx02Tok::New { len: 8, offset: 3 }]);
    let clean = run(&pinned);
    assert!(clean.passed, "unmutated plan must pass: {clean:?}");
    assert_eq!(clean.payload_len, 11);

    let shifted = run_zx02(&pinned, true).expect("offset run");
    assert!(!shifted.passed, "offset mutation must fail");
    // EOS plans fail the round-trip check first under the offset mutation.
    assert_eq!(shifted.failure_signature.as_deref(), Some("zx02:roundtrip"));
    let replay1 = run_zx02(&pinned, true).unwrap();
    let replay2 = run_zx02(&pinned, true).unwrap();
    assert_eq!((replay1.rc, &replay1.out_len), (replay2.rc, &replay2.out_len));
    assert!(shifted.checks.replay_identical);

    let dropped = run_zx02_mode(&plan(vec![lit(b"abcd")]), Zx02Mode::DropLastLiteral).unwrap();
    assert!(!dropped.passed, "dropped-literal mutation must fail");
    assert_eq!(
        dropped.failure_signature.as_deref(),
        Some("zx02:roundtrip"),
        "{dropped:?}"
    );
    // A plan without any literal run of its own? Every stream starts with
    // a literal, so the mutation always diverges; assert EOS clean paths.
    assert!(run_zx02_mode(&plan(vec![lit(b"z")]), Zx02Mode::Clean).unwrap().passed);

    let config = Config::default()
        .name("zx02_mutation_control")
        .seed(0xA2115C)
        .tests(40)
        .budget(Duration::from_secs(300))
        .timeout(Duration::from_secs(600))
        .failures(2)
        .no_regressions();
    let report = check(&config, zx02_gen(), |p: Zx02Plan| {
        if !p.in_support() {
            return;
        }
        let res = run_zx02(&p, true).expect("mutated run");
        if !res.passed {
            assert_zx02_case(&p, true);
        }
    });
    assert!(!report.passed(), "mutated search must fail");
    let failure = report.failure.as_ref().expect("search must report a failure");
    let debug = failure.counterexample().debug.clone();
    assert!(
        debug.contains("New") || debug.contains("Rep"),
        "shrunk counterexample must keep a back-reference, got {debug}"
    );
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| *s == "zx02:model" || *s == "zx02:roundtrip"),
        "expected a zx02 mutation signature, got {signatures:?} (report: {report})"
    );
}
