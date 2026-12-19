//! A2-1375: ROCK Slice 69 `lsslot_hw_ids` — the A2-1373 `/bin/lsslot`
//! read-only hardware identification invariants: the A2CoGS eight-sample
//! presence test (ID $A2 at +5, VERSION +6, STATUS +1, no DATA FIFO, no
//! CONTROL, absolute `lda`s only), the A2Pico2 SmartPort ROM page (CRC
//! $B67E or an A2Pico/A2retro tag, never the softSP page), and the RamWorks
//! aux RAM summary from SYS_KSTAT (64 KiB a bank, no $C073 probe), against
//! the real guest code and an independent Rust reference model.

use a2_ephyra_adapter::case::{LHI_MAX_INPUTS, LhiCase, LhiInput, lhi_gen};
use a2_ephyra_adapter::lsslot_hw_ids::{
    LHI_A2PICO2_CRC, LHI_AUX_BANK_KIB, LhiMut, diff_report, format_ok, lhi_cogs_addrs,
    lhi_cogs_data_addrs, lhi_pins, lhi_tree, probe_ok, ref_a2pico2, ref_aux_kib, ref_aux_kind,
    ref_aux_line, ref_cogs_ok, ref_cogs_samples, ref_crc16, ref_page, ref_page_rec, ref_softsp,
    run_lhi, run_lhi_clean,
};
use ephyra::{Config, check, check_mutator, check_shrinker};
use std::time::Duration;

fn cogs(a: u8, b: u8, c: u8, d: u8) -> LhiInput {
    LhiInput { kind: 0, a, b, c, d }
}

fn page(a: u8, b: u8, c: u8, d: u8) -> LhiInput {
    LhiInput { kind: 1, a, b, c, d }
}

fn aux(a: u8) -> LhiInput {
    LhiInput { kind: 2, a, b: 0, c: 0, d: 0 }
}

fn case(inputs: Vec<LhiInput>) -> LhiCase {
    LhiCase { inputs }
}

fn pass(c: &LhiCase) {
    match run_lhi(c, LhiMut::Clean) {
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
fn lhi_parity_pins() {
    // The CoGS decision corners: the accepting card, then every rejection
    // the A2-1373 host test names.
    for (a, b, c, d) in [
        (8u8, 4u8, 0x50u8, 0u8),
        (8, 4, 0x50, 1),
        (8, 4, 0x50, 2),
        (8, 4, 0x50, 4),
        (8, 4, 0x50, 8),
        (8, 4, 0x50, 16),
        (8, 4, 0x50, 32),
        (8, 0x00, 0x50, 0),
        (8, 0xFF, 0x50, 0),
        (8, 0xA2, 0x50, 0),
        (8, 4, 0xFF, 0),
        (8, 0xA2, 0xA2, 0),
        (0, 4, 0x50, 0),
        (1, 4, 0x50, 0),
        (7, 1, 0x7F, 0),
    ] {
        pass(&case(vec![cogs(a, b, c, d)]));
    }
    // The page features at the start, middle and both ends.
    for b in 0u8..=9 {
        for c in [0u8, 8, 0x40, 249, 250] {
            pass(&case(vec![page(0x11, b, c, 0)]));
        }
    }
    // The aux table, including the 0/1/63/64/65 boundaries.
    for a in [0u8, 1, 2, 4, 8, 16, 63, 64, 65, 255] {
        pass(&case(vec![aux(a)]));
    }
    // The source pins: the probe/format/gating shape, the host-test
    // witnesses, the two audit scripts and the five sha256 pins.
    let tree = lhi_tree().expect("tree");
    for (name, ok) in lhi_pins(&tree) {
        assert!(ok, "pin {name} failed in {tree:?}");
    }
    let lss = std::fs::read_to_string(tree.join("apps/maux/lsslot.c")).expect("lsslot.c");
    let core = std::fs::read_to_string(tree.join("apps/maux/lsslot_core.h")).expect("core");
    assert!(probe_ok(&lss, &core), "the CoGS probe discipline changed");
    assert!(format_ok(&lss), "the aux line's emit sequence changed");
    // The independent CRC agrees with the standard check value the host
    // test pins for this same function.
    assert_eq!(ref_crc16(b"123456789"), 0x29B1);
}

#[test]
fn lhi_contract_pins() {
    // A2CoGS: eight steady samples accept; a VERSION that moves, a bad
    // sample, and the stuck-bus VERSION $A2 all reject.
    let r = run_lhi(&case(vec![cogs(8, 4, 0x50, 0)]), LhiMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    let d = &r.dut[0];
    assert_eq!(
        (d.cogs_ok, d.id0, d.ver0, d.sta0),
        (1, 0xA2, 4, 0x50),
        "the bench CoGS card: {r:?}"
    );
    assert_eq!(ref_cogs_samples(8, 4, 0x50, 0), *d, "reference agrees");
    for (a, b, c, d) in [(8u8, 4u8, 0x50u8, 1u8), (8, 4, 0x50, 2), (8, 4, 0x50, 4), (8, 0xA2, 0xA2, 0)] {
        let r = run_lhi(&case(vec![cogs(a, b, c, d)]), LhiMut::Clean).expect("run");
        assert!(r.passed, "{r:?}");
        assert_eq!(r.dut[0].cogs_ok, 0, "reject ({a},{b},{c},{d}): {r:?}");
    }
    assert!(!ref_cogs_ok(0x00, 4, 0x50));
    assert!(!ref_cogs_ok(0xFF, 4, 0x50));
    assert!(!ref_cogs_ok(0xA2, 0x00, 0x50));
    assert!(!ref_cogs_ok(0xA2, 0xFF, 0x50));
    assert!(!ref_cogs_ok(0xA2, 0xA2, 0x50));
    assert!(!ref_cogs_ok(0xA2, 4, 0xFF));
    assert!(ref_cogs_ok(0xA2, 4, 0x50));

    // A2Pico2: a solved-$B67E page is the card; one bit off is not; the
    // tags at both ends are; a partial or lowercase tag is not; the bench
    // softSP page is a different card.
    let r = run_lhi(&case(vec![page(0x5A, 4, 0x40, 0)]), LhiMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!((r.dut[0].a2pico2, r.dut[0].crc), (1, LHI_A2PICO2_CRC), "{r:?}");
    let solved = ref_page(0x5A, 4, 0x40, 0);
    assert_eq!(ref_crc16(&solved), LHI_A2PICO2_CRC);
    assert!(ref_a2pico2(&solved));
    let r = run_lhi(&case(vec![page(0x5A, 8, 0x40, 0x00)]), LhiMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!(r.dut[0].a2pico2, 0, "one bit off the CRC: {r:?}");
    for (b, c) in [(1u8, 0x40u8), (2, 0x40), (1, 0), (1, 250), (2, 249)] {
        let r = run_lhi(&case(vec![page(0x33, b, c, 0)]), LhiMut::Clean).expect("run");
        assert!(r.passed, "{r:?}");
        assert_eq!(r.dut[0].a2pico2, 1, "tag {b} at {c}: {r:?}");
    }
    for b in [3u8, 6, 7] {
        let r = run_lhi(&case(vec![page(0x33, b, 0x40, 1)]), LhiMut::Clean).expect("run");
        assert!(r.passed, "{r:?}");
        assert_eq!(r.dut[0].a2pico2, 0, "near miss {b}: {r:?}");
    }
    let bench = ref_page(0, 5, 0, 0);
    assert!(ref_softsp(&bench));
    assert!(!ref_a2pico2(&bench), "the softSP page is not an A2Pico2");
    let overlap = ref_page(0, 9, 8, 0);
    assert!(ref_softsp(&overlap), "the overlap restart finds SoftSP");
    let r = run_lhi(&case(vec![page(0, 9, 8, 0)]), LhiMut::Clean).expect("run");
    assert!(r.passed, "{r:?}");
    assert_eq!((r.dut[0].softsp, r.dut[0].a2pico2), (1, 0), "{r:?}");

    // The aux summary: 64 KiB a bank, 0 unknown, 1 stock, 2..63 expanded,
    // 64+ RamWorks-compatible, and the exact lines main() prints.
    assert_eq!(LHI_AUX_BANK_KIB, 64);
    assert_eq!(ref_aux_kib(64), 4096);
    assert_eq!(ref_aux_kind(0), "stock aux");
    assert_eq!(ref_aux_kind(1), "stock aux");
    assert_eq!(ref_aux_kind(2), "expanded aux");
    assert_eq!(ref_aux_kind(8), "expanded aux");
    assert_eq!(ref_aux_kind(63), "expanded aux");
    assert_eq!(ref_aux_kind(64), "RamWorks-compatible");
    assert_eq!(ref_aux_kind(255), "RamWorks-compatible");
    assert_eq!(ref_aux_line(0), "aux ram  unknown (no aux banks reported)\n");
    assert_eq!(ref_aux_line(1), "aux ram  64 KiB (1 bank, stock aux)\n");
    assert_eq!(ref_aux_line(8), "aux ram  512 KiB (8 banks, expanded aux)\n");
    assert_eq!(
        ref_aux_line(64),
        "aux ram  4096 KiB (64 banks, RamWorks-compatible)\n"
    );

    // The probe's address set longhand: 21 reads, no DATA FIFO.
    let addrs = lhi_cogs_addrs();
    assert_eq!(addrs.len(), 21);
    assert_eq!(addrs[0], 0xC091);
    assert_eq!(addrs[1], 0xC095);
    assert_eq!(addrs[2], 0xC096);
    assert_eq!(addrs[20], 0xC0F6);
    for data in lhi_cogs_data_addrs() {
        assert!(!addrs.contains(&data), "DATA FIFO {data:#06x} must not be read");
    }

    // The clean replay is byte-identical for a mixed multi-input case.
    let multi = case(vec![
        cogs(8, 4, 0x50, 0),
        cogs(8, 4, 0x50, 2),
        page(0x5A, 4, 0x40, 0),
        page(0x33, 9, 8, 0),
        aux(64),
        aux(0),
        aux(8),
        page(0x11, 1, 0x40, 0),
    ]);
    assert!(multi.inputs.len() <= LHI_MAX_INPUTS, "in support");
    let r = run_lhi(&multi, LhiMut::Clean).expect("run");
    assert!(r.passed && r.checks.replay, "{r:?}");
    assert_eq!(r.records, 8, "{r:?}");
}

#[test]
fn lhi_mutation_negative_controls() {
    let expect = |c: &LhiCase, m: LhiMut, sig: &str| {
        let r = run_lhi(c, m).expect("run");
        assert!(!r.passed, "{m:?} must fail: {r:?}");
        assert_eq!(r.failure_signature.as_deref(), Some(sig), "{m:?}: {r:?}");
    };
    let ok_card = case(vec![cogs(8, 4, 0x50, 0)]);
    pass(&ok_card);
    // The CoGS decision.
    expect(&case(vec![cogs(8, 4, 0x50, 1)]), LhiMut::CogsIgnoresId, "lhi:cogs");
    expect(&case(vec![cogs(8, 4, 0xFF, 0)]), LhiMut::CogsAcceptsFfStatus, "lhi:cogs");
    expect(&case(vec![cogs(8, 0x00, 0x50, 0)]), LhiMut::CogsAcceptsZeroVersion, "lhi:cogs");
    expect(&case(vec![cogs(8, 0xA2, 0x50, 0)]), LhiMut::CogsAcceptsIdVersion, "lhi:cogs");
    expect(&case(vec![cogs(8, 4, 0x50, 2)]), LhiMut::CogsVersionMoves, "lhi:cogs");
    expect(&case(vec![cogs(8, 4, 0x50, 2)]), LhiMut::CogsOneSampleOk, "lhi:cogs");
    expect(&case(vec![cogs(0, 4, 0x50, 0)]), LhiMut::CogsEmptyOk, "lhi:cogs");
    // The A2Pico2 page and the softSP scan.
    expect(&case(vec![page(0x5A, 4, 0x40, 0)]), LhiMut::A2picoWrongCrc, "lhi:page");
    expect(&case(vec![page(0x33, 6, 0x40, 0)]), LhiMut::A2picoTagCaseFold, "lhi:page");
    expect(&case(vec![page(0x33, 3, 0x40, 0)]), LhiMut::A2picoTagPartial, "lhi:page");
    expect(&case(vec![page(0x11, 0, 0, 0)]), LhiMut::A2picoCrcInit, "lhi:page");
    expect(&case(vec![page(0x11, 1, 0x40, 0)]), LhiMut::A2picoOnlyCrc, "lhi:page");
    expect(&case(vec![page(0, 9, 8, 0)]), LhiMut::SoftspNoOverlapReset, "lhi:page");
    // The aux table.
    expect(&case(vec![aux(64)]), LhiMut::AuxKib32, "lhi:aux");
    expect(&case(vec![aux(64)]), LhiMut::AuxKindBoundary, "lhi:aux");
    expect(&case(vec![aux(1)]), LhiMut::AuxKindStock, "lhi:aux");
    // The probe's bus discipline and the two identification gates.
    expect(&ok_card, LhiMut::ProbeDataRead, "lhi:probe");
    expect(&ok_card, LhiMut::ProbeControlRead, "lhi:probe");
    expect(&ok_card, LhiMut::ProbeIndexed, "lhi:probe");
    expect(&ok_card, LhiMut::ProbeStore, "lhi:probe");
    expect(&ok_card, LhiMut::ProbeGateDropInternal, "lhi:probe");
    expect(&ok_card, LhiMut::A2picoGateIgnoresCogs, "lhi:probe");
    // The aux line's emit sequence.
    expect(&ok_card, LhiMut::FmtPluralBroken, "lhi:format");
    expect(&ok_card, LhiMut::FmtUnitBroken, "lhi:format");
    expect(&ok_card, LhiMut::FmtZeroUnknown, "lhi:format");
    expect(&ok_card, LhiMut::FmtDropsKib, "lhi:format");
}

#[test]
fn lhi_shrink_candidates_are_bounded_and_smaller() {
    let c = case(vec![
        cogs(8, 4, 0x50, 0),
        page(0x5A, 4, 0x40, 0),
        aux(64),
        cogs(8, 4, 0x50, 2),
        page(0x33, 9, 8, 0),
    ]);
    let cands = ephyra::Gen::shrink_candidates(&lhi_gen(), &c);
    assert!(!cands.is_empty() && cands.len() <= 16, "candidates {}", cands.len());
    for cand in &cands {
        assert!(cand.size() < c.size(), "candidate not smaller");
        assert!(cand.in_support(), "candidate out of support");
    }
}

#[test]
fn lhi_shrinker_and_mutator_verified() {
    let config = Config::default()
        .seed(0xA2_1375)
        .tests(60)
        .budget(Duration::from_secs(120))
        .no_regressions();
    let shrunk = check_shrinker(
        &config.clone().name("lhi_shrink"),
        lhi_gen(),
        |c: &LhiCase| c.in_support(),
        |c: &LhiCase| c.size(),
    );
    assert!(shrunk.passed(), "check_shrinker failed:\n{shrunk}");
    let mutated = check_mutator(
        &config.clone().name("lhi_mutate"),
        lhi_gen(),
        |c: &LhiCase| c.in_support(),
    );
    assert!(mutated.passed(), "check_mutator failed:\n{mutated}");
}

#[test]
fn lhi_property() {
    let config = Config::default()
        .name("lhi_cases")
        .seed(0xA2_1376)
        .tests(80)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .no_regressions();
    let report = check(&config, lhi_gen(), |case: LhiCase| {
        pass(&case);
    });
    assert!(report.passed(), "lsslot_hw_ids property failed:\n{report}");
}

#[test]
fn lhi_mutation_search_finds_the_witness() {
    let config = Config::default()
        .name("lhi_mutation")
        .seed(0xA2_1377)
        .tests(40)
        .budget(Duration::from_secs(600))
        .timeout(Duration::from_secs(900))
        .failures(2)
        .no_regressions();
    let report = check(&config, lhi_gen(), |case: LhiCase| {
        let res = run_lhi_clean(&case, true).expect("driver run");
        if !res.passed {
            let sig = res
                .failure_signature
                .clone()
                .unwrap_or_else(|| "lhi:unknown".into());
            ephyra::signature(sig.clone());
            panic!("mutation killed: {sig} ({res:?})");
        }
    });
    assert!(!report.passed(), "the mutation search must fail");
    let signatures: Vec<&str> = report.failures.iter().map(|f| f.signature.as_str()).collect();
    assert!(
        signatures.iter().any(|s| s.starts_with("lhi:")),
        "expected an lhi signature in {signatures:?}"
    );
}

#[test]
fn lhi_ref_records_match_the_page_builder() {
    // The Rust page builder must reproduce the harness byte for byte; a
    // divergence would make every page case a false mismatch, so pin a few
    // full-page digests independently.
    for (seed, feat, off, delta) in [
        (0u8, 0u8, 0u8, 0u8),
        (0x33, 1, 0x40, 0),
        (0x5A, 4, 0x40, 0),
        (0, 9, 8, 0),
    ] {
        let p = ref_page(seed, feat, off, delta);
        let rec = ref_page_rec(seed, feat, off, delta);
        assert_eq!(rec.crc, ref_crc16(&p));
        assert_eq!((rec.page0, rec.page254, rec.page255), (p[0], p[254], p[255]));
    }
}
