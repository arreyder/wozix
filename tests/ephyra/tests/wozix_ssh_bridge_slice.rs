//! A2-1476: ROCK Slice 88 `wozix_ssh_bridge` -- pin the A2-1471
//! (`1a64ab34`) Stage-1 SSH PTY bridge. The pinned bridge module
//! runs under `python3 -I -B`: publickey auth gate, private-target
//! guard, NAWS framing/clamping, session-slot cap + stale reclaim,
//! `bridge()` gate exit codes (4/3/1), JSON audit records, and the
//! IAC/LF byte transforms, all against the independent Rust model.
//! The sshd example's publickey-only anchors are checked on every
//! build copy. Eight mutations, all killed.

use a2_ephyra_adapter::case::{WsbCase, WsbInput, wsb_gen};
use a2_ephyra_adapter::wozix_ssh_bridge::{
    WSB_MUTATIONS, WsbMut, run_wsb, wsb_pins, wsb_tree, wsb_witness_case,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &WsbCase) {
    match run_wsb(c, WsbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn inp(kind: u8, p0: u32, p1: u32, p2: u32) -> WsbInput {
    WsbInput { kind, p0, p1, p2, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = wsb_tree().expect("pinned tree resolves");
    for (name, ok) in wsb_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = wsb_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_wsb(&case, WsbMut::Clean).unwrap();
    let b = run_wsb(&case, WsbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = wsb_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in WSB_MUTATIONS {
        let r = run_wsb(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("wsb_cases")
        .seed(0xA2_1476)
        .tests(24)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let report = check(&cfg, wsb_gen(), |case: WsbCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "wozix_ssh_bridge property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1476)
        .tests(60)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("wsb_shrink"),
        wsb_gen(),
        |c: &WsbCase| c.in_support(),
        |c: &WsbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("wsb_mutate"),
        wsb_gen(),
        |c: &WsbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        inp(0, 0, 0, 0),
        inp(0, 2, 0, 0),
        inp(0, 3, 0, 0),
        inp(0, 4, 0, 0),
        inp(0, 5, 0, 0),
        inp(1, 7, 0, 0),   // 8.8.8.8 public
        inp(1, 0, 0, 0),   // loopback
        inp(1, 4, 0, 0),   // 172.32 boundary
        inp(2, 80, 24, 0),
        inp(2, 70000, 70000, 0),
        inp(3, 2, 0b11, 0),
        inp(3, 2, 0, 0b01),
        inp(3, 0, 0, 0),
        inp(4, 0, 0, 0),
        inp(4, 2, 0, 0),
        inp(4, 4, 0, 0),
        inp(5, 0, 0, 0),
        inp(5, 3, 0, 0),
        inp(6, 0, 1, 0),
        inp(6, 1, 4, 0),
    ];
    for c in cases {
        let case = WsbCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
