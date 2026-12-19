//! A2-1462: ROCK Slice 84 `verbose_boot_rc_conf` -- the A2-1385
//! (`15ffc8d0`) verbose-boot contract. The pinned `apps/maux/rc_conf.h`
//! parser is compiled into a host driver and fed crafted `/etc/rc.conf`
//! texts (BOOT_VERBOSE truthy/falsy spellings, whitespace, quotes,
//! comments, unknown keys, malformed lines, CRLF, the 160-byte line
//! limit), and `publish_root_line()` is extracted brace-verbatim from
//! the pinned `os/maux/direct/pdos.c` to pin the `PD_MOUNT` metadata
//! packing (inodes u16 LE, VFS/tmpfs banks, clean flag at parms+6..10).
//! Every verdict is compared against the independent Rust model.
//! Twelve mutations (`Rc*`/`Svc*`), all killed.

use a2_ephyra_adapter::case::{VbCase, VbInput, vb_gen};
use a2_ephyra_adapter::verbose_boot_rc_conf::{
    VB_MUTATIONS, VbMut, run_vb, vb_pins, vb_tree, vb_witness_case,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn pass(c: &VbCase) {
    match run_vb(c, VbMut::Clean) {
        Ok(r) => assert!(r.passed, "clean case failed: {r:?}"),
        Err(e) => panic!("harness error: {e}"),
    }
}

fn rc(idx: u32) -> VbInput {
    VbInput { kind: 0, p0: idx, p1: 0, p2: 0, p3: 0 }
}

fn pm(ninodes: u32, vfs: u32, tmpfs: u32, clean: u32) -> VbInput {
    VbInput { kind: 1, p0: ninodes, p1: vfs, p2: tmpfs, p3: clean }
}

#[test]
fn pins_hold_on_pinned_tree() {
    let tree = vb_tree().expect("pinned tree resolves");
    for (name, ok) in vb_pins(&tree) {
        assert!(ok, "pin {name} failed on {}", tree.display());
    }
}

#[test]
fn clean_witness_and_replay() {
    let case = vb_witness_case();
    assert!(case.in_support());
    pass(&case);
    let a = run_vb(&case, VbMut::Clean).unwrap();
    let b = run_vb(&case, VbMut::Clean).unwrap();
    assert_eq!(a.transcript_sha, b.transcript_sha);
    assert!(!a.transcript_sha.is_empty());
}

#[test]
fn mutations_kill() {
    let case = vb_witness_case();
    let mut sigs = std::collections::BTreeSet::new();
    for m in VB_MUTATIONS {
        let r = run_vb(&case, m).expect("run mutant");
        assert!(!r.passed, "mutation {m:?} survived");
        sigs.insert(r.failure_signature.expect("signature"));
    }
    assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
}

#[test]
fn campaign_generation_and_shrinker() {
    let cfg = Config::default()
        .name("vb_cases")
        .seed(0xA2_1462)
        .tests(24)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let report = check(&cfg, vb_gen(), |case: VbCase| {
        if case.in_support() {
            pass(&case);
        }
    });
    assert!(report.passed(), "verbose_boot_rc_conf property failed:\n{report}");
    let base = Config::default()
        .seed(0xA2_1462)
        .tests(60)
        .budget(Duration::from_secs(240))
        .no_regressions();
    let shrunk = check_shrinker(
        &base.clone().name("vb_shrink"),
        vb_gen(),
        |c: &VbCase| c.in_support(),
        |c: &VbCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &base.clone().name("vb_mutate"),
        vb_gen(),
        |c: &VbCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn contract_corners_cover_every_family() {
    let cases = [
        // BOOT_VERBOSE spellings and forms.
        rc(1), rc(2), rc(3), rc(4), rc(5), rc(6),
        // Comments, quoting edges, bad bools, missing '='.
        rc(7), rc(8), rc(9), rc(10), rc(11), rc(18), rc(20),
        // Whitespace/CRLF/last-wins/line limit.
        rc(12), rc(17), rc(19), rc(21), rc(23),
        // Other config keys the parser still models.
        rc(13), rc(14), rc(15), rc(16),
        // PD_MOUNT metadata: LE bytes, bank pair, clean byte.
        pm(0x1234, 0x53, 0xFF, 1),
        pm(0x00FF, 0x02, 0x00, 0),
        pm(0xFFFF, 0x54, 0x53, 1),
    ];
    for c in cases {
        let case = VbCase { inputs: vec![c] };
        assert!(case.in_support(), "unsupported single op: {case:?}");
        pass(&case);
    }
}
