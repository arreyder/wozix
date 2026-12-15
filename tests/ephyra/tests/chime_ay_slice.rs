//! A2-1183: ROCK-P2 Slice 23 `chime_ay` — the 6522 VIA -> AY-3-8910
//! bus-cycle oracle, differential against the **real**
//! `apps/maux/chime_core.h` from the read-only A2-1134 worktree (the
//! A2-1172/A2-1179 `LATCH -> IDLE` fix). Covers randomized VIA/AY bus
//! states, slot presence/floating-bus responses, `nochime` boot-line
//! positions and register/value sequences; the `MissingLatchIdle`
//! mutation (the pre-fix A2-1161 order) must be caught and shrink to a
//! one-write witness.

use a2_ephyra_adapter::case::{ChimeAyCase, ChimeAyOp, chime_ay_gen};
use a2_ephyra_adapter::chime_ay::{
    AY_ORDER, CHIME_TICKS, ChimeMut, chime_h_path, ref_nochime, ref_play, run_chime_ay,
    run_chime_ay_clean,
};
use ephyra::{Config, Gen as _, check, check_mutator, check_shrinker};
use std::time::Duration;

fn base(op: ChimeAyOp) -> ChimeAyCase {
    ChimeAyCase {
        op,
        card: true,
        t1_saved: 0xA5,
        init_orb: 0x04,
        init_ora: 0x00,
        writes: Vec::new(),
        cmdline: String::new(),
    }
}

fn case(op: ChimeAyOp, card: bool, writes: Vec<(u8, u8)>, cmdline: &str) -> ChimeAyCase {
    ChimeAyCase {
        op,
        card,
        t1_saved: 0xA5,
        init_orb: 0x04,
        init_ora: 0x00,
        writes,
        cmdline: cmdline.into(),
    }
}

fn assert_pass(c: &ChimeAyCase, mode: ChimeMut) {
    match run_chime_ay(c, mode) {
        Ok(r) => assert!(r.passed, "case must pass under {mode:?}: {c:?}\n{r:?}"),
        Err(e) => panic!("chime_ay harness error: {e}"),
    }
}

#[test]
fn chime_ay_artifacts_resolve() {
    assert!(
        chime_h_path().is_ok(),
        "read-only chime_core.h must resolve (set A2_CHIME_H)"
    );
}

#[test]
fn chime_ay_valid_pins() {
    // Presence probe: present (found) and floating (skipped), over the
    // T1L-L bytes the kernel can have armed.
    for t1 in [0u8, 0xA5, 0x5A, 0xFF, 0x80] {
        let mut c = base(ChimeAyOp::Probe);
        c.t1_saved = t1;
        assert_pass(&c, ChimeMut::Clean);
        c.card = false;
        assert_pass(&c, ChimeMut::Clean);
    }
    // Randomized register/value sequences, from both entry bus states.
    for init_orb in [0x00u8, 0x04] {
        for init_ora in [0u8, 0xFF, 0xAA] {
            for writes in [
                vec![(0x00u8, 0x00u8)],
                vec![(0x0F, 0xFF)],
                vec![(0x07, 0x3E), (0x08, 0x0C), (0x09, 0x00)],
                vec![(0x00, 0x01), (0x01, 0x7F), (0x08, 0x0C), (0x0F, 0x80)],
            ] {
                let mut c = base(ChimeAyOp::WriteSeq);
                c.init_orb = init_orb;
                c.init_ora = init_ora;
                c.writes = writes;
                assert_pass(&c, ChimeMut::Clean);
            }
        }
    }
    // The full nine-note sequence.
    assert_pass(&base(ChimeAyOp::Play), ChimeMut::Clean);
    // Boot: probe -> play on a present card, floating-bus skip, and the
    // nochime option in every position.
    assert_pass(&case(ChimeAyOp::Boot, true, vec![], ""), ChimeMut::Clean);
    assert_pass(
        &case(ChimeAyOp::Boot, true, vec![], "nodrv=ssc nochime timer=auto"),
        ChimeMut::Clean,
    );
    assert_pass(
        &case(ChimeAyOp::Boot, false, vec![], "timer=auto nodrv=all"),
        ChimeMut::Clean,
    );
    assert_pass(
        &case(ChimeAyOp::Boot, false, vec![], "nochime"),
        ChimeMut::Clean,
    );
    for line in [
        "nochime",
        " nochime",
        "nochime ",
        "\tnochime\t",
        "x nochime y",
        "a b nochime",
        "nochime quiet",
        "quiet nochime",
    ] {
        assert_pass(&case(ChimeAyOp::Nochime, true, vec![], line), ChimeMut::Clean);
        assert!(ref_nochime(line), "{line:?} must match");
    }
    for line in ["", "nochimex", "xnochime", "NOCHIME", "nochem", "nochime!", "no chime"] {
        assert_pass(&case(ChimeAyOp::Nochime, true, vec![], line), ChimeMut::Clean);
        assert!(!ref_nochime(line), "{line:?} must not match");
    }
}

#[test]
fn chime_ay_spec_pins() {
    // docs/BRANDING.md rows 1-9: 180 ticks, the period table, the bend
    // ramps and the volume decay, straight off the reference stream.
    let raw = ref_play();
    let ticks: usize = raw
        .iter()
        .map(|e| match *e {
            a2_ephyra_adapter::chime_ay::RawEvent::Tick { ticks } => ticks as usize,
            _ => 0,
        })
        .sum();
    assert_eq!(ticks, CHIME_TICKS, "the spec sequence is {CHIME_TICKS} ticks");
    let model = a2_ephyra_adapter::chime_ay::AyModel::run(&raw, 0x04, 0);
    let periods: Vec<u8> = model
        .pairs
        .iter()
        .filter(|(r, _)| *r == 0x00)
        .map(|(_, v)| *v)
        .collect();
    let hi: Vec<u8> = model
        .pairs
        .iter()
        .filter(|(r, _)| *r == 0x01)
        .map(|(_, v)| *v)
        .collect();
    assert_eq!(
        periods,
        vec![77, 97, 77, 69, 69, 67, 65, 63, 61, 61, 61, 61, 63, 65, 67, 69, 69, 77, 92, 103],
        "the nine notes and both bend ramps"
    );
    assert!(hi.iter().all(|v| *v == 0), "all periods are one-byte values");
    // Volume: the initial 12, then 12 down to 1 in five-tick steps, then
    // the silent 0.
    let vols: Vec<u8> = model
        .pairs
        .iter()
        .filter(|(r, _)| *r == 0x08)
        .map(|(_, v)| *v)
        .collect();
    let mut expect_vols = vec![12u8];
    expect_vols.extend((1..=12u8).rev());
    expect_vols.push(0);
    assert_eq!(vols, expect_vols, "the initial volume and the decay steps");
    // Teardown: silence, all channels off, back in reset.
    let mixer = &model.pairs[model.pairs.len() - 2..];
    assert_eq!(mixer, &[(0x08, 0x00), (0x07, 0x3F)]);
    assert_eq!(
        model.regs,
        {
            let mut r = [0u8; 16];
            r[0x00] = 103;
            r[0x07] = 0x3F;
            r
        },
        "the final AY register file"
    );
    assert_eq!(AY_ORDER.split(" -> ").count(), 7, "the seven bus phases");
}

#[test]
fn chime_ay_shrink_candidates_are_bounded_and_smaller() {
    let c = ChimeAyCase {
        op: ChimeAyOp::WriteSeq,
        card: true,
        t1_saved: 0x5A,
        init_orb: 0x04,
        init_ora: 0xAA,
        writes: vec![(0x07, 0x3E), (0x08, 0x0C), (0x09, 0x00)],
        cmdline: "nodrv=ssc nochime timer=auto".into(),
    };
    let cands = chime_ay_gen().shrink_candidates(&c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidate count {} must be bounded", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn chime_ay_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1183)
        .tests(80)
        .budget(Duration::from_secs(300))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("chime_ay_shrink"),
        chime_ay_gen(),
        |c: &ChimeAyCase| c.in_support(),
        |c: &ChimeAyCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("chime_ay_mutate"),
        chime_ay_gen(),
        |c: &ChimeAyCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn chime_ay_property() {
    let config = Config::default()
        .name("chime_ay_cases")
        .seed(0xA2_1184)
        .tests(60)
        .budget(Duration::from_secs(1800))
        .timeout(Duration::from_secs(2400))
        .no_regressions();
    let report = check(&config, chime_ay_gen(), |case: ChimeAyCase| {
        assert_pass(&case, ChimeMut::Clean);
    });
    assert!(report.passed(), "chime_ay property failed:\n{report}");
}

#[test]
fn chime_ay_mutation_negative_controls() {
    // A single AY register write is the minimal witness: the pre-fix
    // order leaves ORA changed inside the latch window, so the strict
    // ordering oracle fires and the AY model latches the data byte as
    // the register address (the real Slot 4 A2FPGA static, A2-1161).
    let w = case(ChimeAyOp::WriteSeq, true, vec![(0x08, 12)], "");
    assert_pass(&w, ChimeMut::Clean);
    let m = run_chime_ay(&w, ChimeMut::MissingLatchIdle).expect("run");
    assert!(!m.passed, "missing-latch-idle must fail: {m:?}");
    assert_eq!(m.failure_signature.as_deref(), Some("chime_ay:order"), "{m:?}");
    assert!(!m.checks.order_ok, "the strict order must fire: {m:?}");
    assert!(!m.checks.latch_ok, "the AY model must see the wrong latch: {m:?}");
    let a = run_chime_ay(&w, ChimeMut::MissingLatchIdle).expect("replay 1");
    let b = run_chime_ay(&w, ChimeMut::MissingLatchIdle).expect("replay 2");
    assert_eq!(a.failure_signature, b.failure_signature);
    assert_eq!(a.events, b.events);

    // The search must find the mutation through the generated cases and
    // shrink it under the slice's own signature family.
    let config = Config::default()
        .name("chime_ay_mutation")
        .seed(0xA2_1185)
        .tests(40)
        .budget(Duration::from_secs(1200))
        .timeout(Duration::from_secs(1800))
        .failures(2)
        .no_regressions();
    let report = check(&config, chime_ay_gen(), |case: ChimeAyCase| {
        let res = run_chime_ay_clean(&case, true).expect("driver run");
        if !res.passed {
            ephyra::signature(
                res.failure_signature
                    .clone()
                    .unwrap_or_else(|| "chime_ay:unknown".into()),
            );
            assert_pass(&case, ChimeMut::MissingLatchIdle);
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("chime_ay:")),
        "expected a chime_ay signature in {signatures:?}"
    );
}
