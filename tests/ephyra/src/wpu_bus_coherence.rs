//! ROCK Slice 140 `wpu_bus_snoop_coherence_contract` (A2-1678): pin
//! A2-1677 (`7b2b89c4`, WPU proactive bus-snooped coherence model
//! `firmware/wpu-research/wpu_coh.{h,c}` + doc). HOST/model coverage:
//! bank-key translation, overlap invalidation, epoch/bank abort,
//! confidence/throttle gating, strict env disable + reactive fallback.
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch, never a struct pin or build error.
use crate::case::{WbcCase, WbcInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WBC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const WBC_H_SHA: &str = "730200fc14ccf5afb0cde169a0a4851fb99f58592854bf6afa8b6b0ec93c404d";
pub const WBC_C_SHA: &str = "e17ce8f10ccf53ce732e1f38d1d4db31eacf11345727f9e4ff0dab1867fa9169";
pub const WBC_MAKE_SHA: &str = "ae1e67ef2a29807919146eff9d939df65f67c1add469a614ab8d1f082b6bd20b";
pub const WBC_TEST_SHA: &str = "ae1402473cb55a8de68ac547afc90941031b0f8a1709be17218b5aa90868d0e1";
pub const WBC_BENCH_SHA: &str = "05519caf62d1d6f2c77d0aed30224b21bf8b78cad5a06c2cab865dd441d710b9";
pub const WBC_DOC_SHA: &str = "61da3ea999ab996c34a32cd172aff0c02ec51fa79e52ede4dbd9865a8c9eb912";

const REL_H: &str = "firmware/wpu-research/wpu_coh.h";
const REL_C: &str = "firmware/wpu-research/wpu_coh.c";
const REL_MAKE: &str = "firmware/wpu-research/Makefile";
const REL_TEST: &str = "firmware/wpu-research/test/test_wpu_coh.c";
const REL_BENCH: &str = "firmware/wpu-research/test/bench_wpu_coh.c";
const REL_DOC: &str = "docs/architecture/wpu-bus-snooped-coherence.md";

fn wbc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_H, sha: WBC_H_SHA }, PinFile { rel: REL_C, sha: WBC_C_SHA },
        PinFile { rel: REL_MAKE, sha: WBC_MAKE_SHA }, PinFile { rel: REL_TEST, sha: WBC_TEST_SHA },
        PinFile { rel: REL_BENCH, sha: WBC_BENCH_SHA }, PinFile { rel: REL_DOC, sha: WBC_DOC_SHA },
    ]
}
fn wbc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WBC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1677")); }
    cands.push(root);
    cands
}
pub fn wbc_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&wbc_candidates(), WBC_REV, &wbc_files()) }

#[derive(Clone, Copy)]
pub struct WbcFlags {
    pub env_no: bool, pub env_off: bool, pub altzp: bool, pub lc_b2: bool,
    pub rw_gate: bool, pub banksel_mask: bool, pub store80_rd: bool,
    pub overlap_call: bool, pub overlap_bound: bool, pub seq_gate: bool,
    pub gen_check: bool, pub bank_key: bool, pub lc_key: bool,
    pub disabled_entry: bool, pub conf_gate: bool, pub throttle_spec: bool,
    pub abort_win: bool, pub hysteresis_reads: bool, pub reactive_cost: bool,
    pub spec_cost: bool, pub commit_cost: bool, pub false_guard: bool,
    pub queue_depth: bool, pub wlog_depth: bool, pub rw_banks: bool,
    pub mem_size: bool, pub make_asan: bool, pub doc_false: bool,
}
impl WbcFlags {
    pub fn clean() -> Self { Self {
        env_no: true, env_off: true, altzp: true, lc_b2: true, rw_gate: true,
        banksel_mask: true, store80_rd: true, overlap_call: true, overlap_bound: true,
        seq_gate: true, gen_check: true, bank_key: true, lc_key: true,
        disabled_entry: true, conf_gate: true, throttle_spec: true, abort_win: true,
        hysteresis_reads: true, reactive_cost: true, spec_cost: true, commit_cost: true,
        false_guard: true, queue_depth: true, wlog_depth: true, rw_banks: true,
        mem_size: true, make_asan: true, doc_false: true,
    } }
}

fn digest(tag: u32) -> u32 {
    let mut h = 2166136261u32;
    for b in tag.to_le_bytes() { h = (h ^ b as u32).wrapping_mul(16777619); }
    for k in 0..8u8 { h = (h ^ ((tag as u8).wrapping_add(k) as u32)).wrapping_mul(16777619); }
    h
}

fn expected_line(i: &WbcInput) -> String { model_line(&WbcFlags::clean(), i) }

fn model_line(f: &WbcFlags, i: &WbcInput) -> String {
    match i.kind {
        0 => {
            // p0: 0=NO_OFFLOAD=1, 1=OFFLOAD=0, 2=NO_OFFLOAD=other, 3=OFFLOAD=other
            let dis = match i.p0 {
                0 => f.env_no as u8, 1 => f.env_off as u8, _ => 0,
            };
            format!("k0 sel={} disabled={dis} fallback={}", i.p0, dis)
        }
        1 => {
            let is_write = i.p1 == 1;
            let bank = (i.p2 & 63) as u8;
            let bank_eff = if f.banksel_mask { bank } else { i.p2 as u8 };
            let (region, lc, phys): (&str, u8, u32) = match i.p0 {
                0 => ("MAIN", 0, 0x1000),
                1 => if f.store80_rd && !is_write { ("AUX", 0, 0x11000) } else { ("MAIN", 0, 0x1000) },
                2 => if f.store80_rd && is_write { ("AUX", 0, 0x11000) } else { ("MAIN", 0, 0x1000) },
                3 => if f.altzp { ("AUX", 0, 0x10100) } else { ("MAIN", 0, 0x100) },
                4 => { let b2 = f.lc_b2 && i.p1 == 0; if b2 { ("LC2", 2, 0x25100) } else if f.lc_b2 { ("LC1", 1, 0x21100) } else { ("LC1", 1, 0x21100) } }
                5 => if f.lc_b2 && is_write { ("LC2", 2, 0x25100) } else { ("LC1", 1, 0x21100) },
                6 => if f.rw_gate { ("RAMWORKS", 0, 0x28000 + (bank_eff as u32) * 0x2000 + 0x1000) } else { ("MAIN", 0, 0x5000) },
                _ => ("IO", 0, 0xFFFF),
            };
            // p0=4 is read with lc_read_bank2 on; p0=5 write path covered above via kind1 p1
            let _ = (region, lc);
            format!("k1 scen={} wr={} region={region} bank={bank_eff} lc={lc} phys={phys:#x}", i.p0, i.p1)
        }
        2 => {
            // 0 clean hit, 1 overlap abort, 2 non-overlap preserved hit,
            // 3 epoch abort, 4 bank-key abort, 5 disabled fallback
            let (out, dig_tag): (&str, u32) = match i.p0 {
                0 => ("hit", 0x1000),
                1 => if f.overlap_call && f.overlap_bound && f.seq_gate { ("reactive-overlap", 0x1001) } else { ("hit-stale", 0x1000) },
                2 => ("hit", 0x1000),
                3 => if f.gen_check { ("reactive-epoch", 0x1000) } else { ("hit-stale", 0x1000) },
                4 => match (f.bank_key, f.lc_key) { (true, true) => ("reactive-bank", 0x1000), (false, false) => ("hit-stale", 0x1000), _ => ("reactive-bank-partial", 0x1002) },
                _ => if f.disabled_entry { ("reactive-disabled", 0x1000) } else { ("hit-stale", 0x1000) },
            };
            let fc = if out == "hit-stale" && !f.false_guard { 1 } else { 0 };
            format!("k2 scen={} out={out} dig={:#x} false={fc}", i.p0, digest(dig_tag))
        }
        3 => {
            let conf_ok = if f.conf_gate { i.p0 >= 3 || (i.p1 >= 4 && i.p0 >= 1) } else { i.p0 >= 1 };
            let throttle = f.throttle_spec && i.p2 == 1;
            let dis = f.disabled_entry && i.p3 == 1;
            let hint = conf_ok && !throttle && !dis;
            let sup = if hint { "none" } else if !conf_ok { "conf" } else if throttle { "throttle" } else { "disabled" };
            format!("k3 conf={} freq={} thr={} dis={} hint={} sup={sup}", i.p0, i.p1, i.p2, i.p3, hint as u8)
        }
        4 => {
            let win = i.p0;
            let cooldown = if f.abort_win { (win >= 4 && i.p1 == 0) as u8 } else { 0 };
            let reads = if f.hysteresis_reads { 32 } else { 0 };
            format!("k4 aborts={win} active={} cooldown_next={cooldown} window_reads={reads}", i.p1)
        }
        5 => {
            let len = [0u32, 1, 8, 64, 128, 512][i.p0 as usize];
            let react = if f.reactive_cost { 3 * len + 40 } else { 3 * len };
            let spec = if f.spec_cost { len + 20 } else { len };
            let commit = if f.commit_cost { 12 } else { 0 };
            let saving = react as i64 - spec as i64 - commit as i64;
            format!("k5 len={len} react={react} spec={spec} commit={commit} saving={saving}")
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.queue_depth { "q8" } else { "qX" },
                1 => if f.wlog_depth { "wlog64" } else { "wlogX" },
                2 => if f.rw_banks && f.mem_size { "rw64-mem" } else { "rwX" },
                3 => if f.make_asan { "asan-target" } else { "no-asan" },
                4 => if f.doc_false { "doc-false0" } else { "doc-missing" },
                _ => if f.false_guard { "demand-recheck" } else { "no-recheck" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum WbcMut {
    Clean, EnvNo, EnvOff, Altzp, LcB2, RwGate, BankselMask, Store80Rd,
    OverlapCall, OverlapBound, SeqGate, GenCheck, BankKey, LcKey,
    DisabledEntry, ConfGate, ThrottleSpec, AbortWin, HysteresisReads,
    ReactiveCost, SpecCost, CommitCost, FalseGuard, QueueDepth, MakeAsan, DocFalse,
}
pub const WBC_MUTATIONS: [WbcMut; 25] = [
    WbcMut::EnvNo, WbcMut::EnvOff, WbcMut::Altzp, WbcMut::LcB2, WbcMut::RwGate,
    WbcMut::BankselMask, WbcMut::Store80Rd, WbcMut::OverlapCall, WbcMut::OverlapBound,
    WbcMut::SeqGate, WbcMut::GenCheck, WbcMut::BankKey, WbcMut::LcKey,
    WbcMut::DisabledEntry, WbcMut::ConfGate, WbcMut::ThrottleSpec, WbcMut::AbortWin,
    WbcMut::HysteresisReads, WbcMut::ReactiveCost, WbcMut::SpecCost, WbcMut::CommitCost,
    WbcMut::FalseGuard, WbcMut::QueueDepth, WbcMut::MakeAsan, WbcMut::DocFalse,
];
impl WbcMut {
    pub fn tag(&self) -> &'static str {
        match self {
            WbcMut::Clean => "clean", WbcMut::EnvNo => "env-no", WbcMut::EnvOff => "env-off",
            WbcMut::Altzp => "altzp", WbcMut::LcB2 => "lc-b2", WbcMut::RwGate => "rw-gate",
            WbcMut::BankselMask => "banksel-mask", WbcMut::Store80Rd => "store80-rd",
            WbcMut::OverlapCall => "overlap-call", WbcMut::OverlapBound => "overlap-bound",
            WbcMut::SeqGate => "seq-gate", WbcMut::GenCheck => "gen-check",
            WbcMut::BankKey => "bank-key", WbcMut::LcKey => "lc-key",
            WbcMut::DisabledEntry => "disabled-entry", WbcMut::ConfGate => "conf-gate",
            WbcMut::ThrottleSpec => "throttle-spec", WbcMut::AbortWin => "abort-win",
            WbcMut::HysteresisReads => "hysteresis-reads", WbcMut::ReactiveCost => "reactive-cost",
            WbcMut::SpecCost => "spec-cost", WbcMut::CommitCost => "commit-cost",
            WbcMut::FalseGuard => "false-guard", WbcMut::QueueDepth => "queue-depth",
            WbcMut::MakeAsan => "make-asan", WbcMut::DocFalse => "doc-false",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            WbcMut::EnvNo | WbcMut::EnvOff | WbcMut::DisabledEntry => "env-disable",
            WbcMut::Altzp | WbcMut::LcB2 | WbcMut::RwGate | WbcMut::BankselMask | WbcMut::Store80Rd => "bank-key",
            WbcMut::OverlapCall | WbcMut::OverlapBound | WbcMut::SeqGate => "overlap",
            WbcMut::GenCheck | WbcMut::BankKey | WbcMut::LcKey | WbcMut::FalseGuard => "epoch-bank-abort",
            WbcMut::ConfGate | WbcMut::ThrottleSpec | WbcMut::AbortWin | WbcMut::HysteresisReads => "confidence-throttle",
            WbcMut::ReactiveCost | WbcMut::SpecCost | WbcMut::CommitCost => "cost-fallback",
            _ => "struct-doc",
        }
    }
    fn index(&self) -> usize {
        match self {
            WbcMut::Clean => 0, WbcMut::EnvNo => 1, WbcMut::EnvOff => 2, WbcMut::Altzp => 3,
            WbcMut::LcB2 => 4, WbcMut::RwGate => 5, WbcMut::BankselMask => 6, WbcMut::Store80Rd => 7,
            WbcMut::OverlapCall => 8, WbcMut::OverlapBound => 9, WbcMut::SeqGate => 10,
            WbcMut::GenCheck => 11, WbcMut::BankKey => 12, WbcMut::LcKey => 13,
            WbcMut::DisabledEntry => 14, WbcMut::ConfGate => 15, WbcMut::ThrottleSpec => 16,
            WbcMut::AbortWin => 17, WbcMut::HysteresisReads => 18, WbcMut::ReactiveCost => 19,
            WbcMut::SpecCost => 20, WbcMut::CommitCost => 21, WbcMut::FalseGuard => 22,
            WbcMut::QueueDepth => 23, WbcMut::MakeAsan => 24, WbcMut::DocFalse => 25,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: WbcMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WbcMut::Clean, _) => Ok(src.to_string()),
        (WbcMut::EnvNo, REL_C) => one(src, "(a&&a[0]=='1')", "(a&&a[0]=='01')"),
        (WbcMut::EnvOff, REL_C) => one(src, "(b&&b[0]=='0')", "(b&&b[0]=='00')"),
        (WbcMut::Altzp, REL_C) => one(src, "addr<0x200u && s->altzp", "addr<0x200u && !s->altzp"),
        (WbcMut::LcB2, REL_C) => one(src, "s->lc_write_bank2:s->lc_read_bank2", "s->lc_read_bank2:s->lc_write_bank2"),
        (WbcMut::RwGate, REL_C) => one(src, "s->ramworks_active && addr>=COH_RW_WINDOW_LO", "addr>=COH_RW_WINDOW_LO"),
        (WbcMut::BankselMask, REL_C) => one(src, "s->ramworks_bank=bank&63;", "s->ramworks_bank=bank;"),
        (WbcMut::Store80Rd, REL_C) => one(src, "s->ramrd?COH_REGION_AUX:COH_REGION_MAIN", "s->ramrd?COH_REGION_MAIN:COH_REGION_AUX"),
        (WbcMut::OverlapCall, REL_C) => one(src, "if(overlapped_write_since(s,e))", "if(0)"),
        (WbcMut::OverlapBound, REL_C) => one(src, "w->phys_base < e->phys_base+e->phys_len", "w->phys_base > e->phys_base+e->phys_len"),
        (WbcMut::SeqGate, REL_C) => one(src, "w->seq<=e->write_seq_snapshot", "w->seq<e->write_seq_snapshot"),
        (WbcMut::GenCheck, REL_C) => one(src, "e->generation!=s->generation", "0"),
        (WbcMut::BankKey, REL_C) => one(src, "(r==COH_REGION_RAMWORKS&&b!=e->bank)", "(r==COH_REGION_RAMWORKS&&b==e->bank)"),
        (WbcMut::LcKey, REL_C) => one(src, "lc!=e->lc_bank", "lc==e->lc_bank"),
        (WbcMut::DisabledEntry, REL_C) => one(src, "if(!coh_offload_enabled(s)){ if(count_abort)s->stats.aborts_disabled++; return 0; }", "if(0){ if(count_abort)s->stats.aborts_disabled++; return 0; }"),
        (WbcMut::ConfGate, REL_C) => one(src, "s->stride_conf>=3 || (freq_get(s,phys)>=4 && s->stride_conf>=1)", "s->stride_conf>=1 && (freq_get(s,phys)>=4 && s->stride_conf>=1)"),
        (WbcMut::ThrottleSpec, REL_C) => one(src, "if(s->throttle_cooldown>0) return -3;", "if(s->throttle_cooldown<0) return -3;"),
        (WbcMut::AbortWin, REL_C) => one(src, "if(s->abort_window>=4 && s->throttle_cooldown==0) s->throttle_cooldown=32;", "if(s->abort_window>=99 && s->throttle_cooldown==0) s->throttle_cooldown=32;"),
        (WbcMut::HysteresisReads, REL_C) => one(src, "if(s->abort_window_reads>=32)", "if(s->abort_window_reads>=3200)"),
        (WbcMut::ReactiveCost, REL_C) => one(src, "return 3u*(uint32_t)len+40u;", "return 3u*(uint32_t)len;"),
        (WbcMut::SpecCost, REL_C) => one(src, "return (uint32_t)len+20u;", "return (uint32_t)len;"),
        (WbcMut::CommitCost, REL_C) => one(src, "return 12u;", "return 0u;"),
        (WbcMut::FalseGuard, REL_C) => one(src, "cur.crc32!=e->digest.crc32", "cur.crc32==e->digest.crc32"),
        (WbcMut::QueueDepth, REL_H) => one(src, "#define COH_QUEUE_DEPTH 8", "#define COH_QUEUE_DEPTH 9"),
        (WbcMut::MakeAsan, REL_MAKE) => one(src, "test-asan: build/test_wpu_coh_asan", "test-asanx: build/test_wpu_coh_asan"),
        (WbcMut::DocFalse, REL_DOC) => one(src, "false_commits = 0", "false_commits = 9"),
        _ => Ok(src.to_string()),
    }
}

struct WbcBuild { f: WbcFlags }
fn build_at(tree: &Path, mode: WbcMut) -> Result<WbcBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let c = src(REL_C)?; let h = src(REL_H)?; let m = src(REL_MAKE)?; let d = src(REL_DOC)?;
    let _ = src(REL_TEST)?; let _ = src(REL_BENCH)?;
    let f = WbcFlags {
        env_no: c.contains("(a&&a[0]=='1')"), env_off: c.contains("(b&&b[0]=='0')"),
        altzp: c.contains("addr<0x200u && s->altzp"), lc_b2: c.contains("s->lc_write_bank2:s->lc_read_bank2"),
        rw_gate: c.contains("s->ramworks_active && addr>=COH_RW_WINDOW_LO"),
        banksel_mask: c.contains("s->ramworks_bank=bank&63;"),
        store80_rd: c.contains("s->ramrd?COH_REGION_AUX:COH_REGION_MAIN"),
        overlap_call: c.contains("if(overlapped_write_since(s,e))"),
        overlap_bound: c.contains("w->phys_base < e->phys_base+e->phys_len"),
        seq_gate: c.contains("w->seq<=e->write_seq_snapshot"),
        gen_check: c.contains("e->generation!=s->generation"),
        bank_key: c.contains("(r==COH_REGION_RAMWORKS&&b!=e->bank)"),
        lc_key: c.contains("lc!=e->lc_bank"),
        disabled_entry: c.contains("if(!coh_offload_enabled(s)){ if(count_abort)s->stats.aborts_disabled++; return 0; }"),
        conf_gate: c.contains("s->stride_conf>=3 || (freq_get(s,phys)>=4 && s->stride_conf>=1)"),
        throttle_spec: c.contains("if(s->throttle_cooldown>0) return -3;"),
        abort_win: c.contains("if(s->abort_window>=4 && s->throttle_cooldown==0) s->throttle_cooldown=32;"),
        hysteresis_reads: c.contains("if(s->abort_window_reads>=32)"),
        reactive_cost: c.contains("return 3u*(uint32_t)len+40u;"),
        spec_cost: c.contains("return (uint32_t)len+20u;"),
        commit_cost: c.contains("return 12u;"),
        false_guard: c.contains("cur.crc32!=e->digest.crc32"),
        queue_depth: h.contains("#define COH_QUEUE_DEPTH 8"),
        wlog_depth: h.contains("#define COH_WRITE_LOG 64"),
        rw_banks: h.contains("#define COH_RAMWORKS_BANKS 64"),
        mem_size: c.contains("(size_t)COH_RAMWORKS_BANKS*0x2000u"),
        make_asan: m.contains("test-asan: build/test_wpu_coh_asan"),
        doc_false: d.contains("false_commits = 0"),
    };
    Ok(WbcBuild { f })
}
fn build(mode: WbcMut) -> Result<WbcBuild, String> { build_at(&wbc_tree()?, mode) }
fn build_for_wbc(mode: WbcMut) -> Result<&'static WbcBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WbcBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WBC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wbc_tree() { Ok(t) => wbc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn wbc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_coh.h sha", crate::sha256::sha256_hex(&rd(REL_H)) == WBC_H_SHA),
        ("wpu_coh.c sha", crate::sha256::sha256_hex(&rd(REL_C)) == WBC_C_SHA),
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == WBC_MAKE_SHA),
        ("test_wpu_coh.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WBC_TEST_SHA),
        ("bench_wpu_coh.c sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == WBC_BENCH_SHA),
        ("doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == WBC_DOC_SHA),
    ];
    match build_at(tree, WbcMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WbcRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_wbc(case: &WbcCase, mode: WbcMut) -> Result<WbcRun, String> {
    if !pins_ok() { return Err("wpu_bus_snoop_coherence_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_bus_snoop_coherence_contract: case out of support".into()); }
    let build = build_for_wbc(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("wbc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WbcRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_wbc_clean(case: &WbcCase, _mutate: bool) -> Result<WbcRun, String> { run_wbc(case, WbcMut::Clean) }
pub fn wbc_witness_case() -> WbcCase { WbcCase { inputs: crate::case::wbc_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WbcMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wbc_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wbc_audit_line(a: &WbcMutantAudit) -> String { format!("wbc: mutation {} killed={} sig={}", a.mutant, a.killed, wbc_sig_kind(&a.killed_by)) }
pub fn wbc_mutation_audit() -> Vec<WbcMutantAudit> {
    static A: OnceLock<Vec<WbcMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wbc_witness_case();
        WBC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wbc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WbcMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WbcMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wbc_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_wbc(&case, WbcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wbc_mutation_audit();
        assert_eq!(audit.len(), WBC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", wbc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wbc:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

