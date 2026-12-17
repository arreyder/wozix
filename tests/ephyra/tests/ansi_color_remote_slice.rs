//! A2-1472: ROCK Slice 86 `ansi_color_remote` -- pin the A2-1470
//! (`1cc69b53`) `P2-ANSI-COLOR-REMOTE` contract. The pinned
//! `a2xterm_core.h` SGR parser and `color_gate.h` run in a
//! host-compiled C driver, the pinned mock X11 server answers
//! AllocColor (op 84), and every observable is compared with the
//! independent Rust model: 8-color SGR codes (reset, bold on/off,
//! fg/bg set and clear, combined, empty `ESC[m`, unknown codes
//! consumed, default pen untouched), `--color` gating (auto needs
//! tty + ANSI/VT100/xterm TERM + no NO_COLOR; always wins; never
//! off; invalid parses to -1), and the AllocColor pixel reply.
//! Eight mutations, all killed.

use a2_ephyra_adapter::ansi_color_remote::{
    ANC_MUTATIONS, AncMut, anc_pins, anc_tree, anc_witness_case, run_anc,
};
use a2_ephyra_adapter::case::{AncCase, AncInput, anc_gen};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &AncCase) {
    match run_anc(c, AncMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn sgr(n: u32, codes: [u32; 4], suf: u32, extra: u32) -> AncInput {
    AncInput { kind: 0, p0: n, p1: codes[0], p2: codes[1], p3: codes[2], p4: codes[3], p5: suf, p6: extra, p7: 0 }
}

fn gate(mode: u32, tty: u32, term: u32, nc: u32) -> AncInput {
    AncInput { kind: 1, p0: mode, p1: tty, p2: term, p3: nc, p4: 0, p5: 0, p6: 0, p7: 0 }
}

fn alloc(r: u32, g: u32, b: u32) -> AncInput {
    AncInput { kind: 3, p0: r, p1: g, p2: b, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = anc_tree().expect("pinned tree resolves");
    for (name, ok) in anc_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = anc_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_anc(&case, AncMut::Clean).unwrap();
    let b = run_anc(&case, AncMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = anc_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in ANC_MUTATIONS {
        let r = run_anc(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("anc_cases")
        .seed(0xA2_1472)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, anc_gen(), |case: AncCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "ansi_color_remote property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1472)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("anc_shrink"),
        anc_gen(),
        |c: &AncCase| c.in_support(),
        |c: &AncCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("anc_mutate"),
        anc_gen(),
        |c: &AncCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        sgr(0, [0, 0, 0, 0], 0, 0),
        sgr(1, [32, 0, 0, 0], 0, 0),
        sgr(1, [47, 0, 0, 0], 0, 0),
        sgr(1, [1, 0, 0, 0], 0, 0),
        sgr(3, [1, 32, 44, 0], 0, 0),
        sgr(2, [35, 46, 39, 49], 0, 0),
        sgr(2, [38, 99, 0, 0], 0, 0),
        sgr(1, [37, 0, 0, 0], 1, 0),
        sgr(2, [1, 32, 0, 0], 2, 0),
        sgr(2, [1, 32, 0, 0], 3, 22),
        gate(0, 1, 1, 0),
        gate(0, 1, 1, 1),
        gate(0, 0, 1, 0),
        gate(0, 1, 9, 0),
        gate(0, 1, 16, 0),
        gate(1, 0, 9, 1),
        gate(2, 1, 1, 0),
        alloc(0, 205, 0),
        alloc(229, 229, 229),
    ];
    for c in cases {
        let case = AncCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
