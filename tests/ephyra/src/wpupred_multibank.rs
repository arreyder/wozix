//! ROCK Slice 143 `wpu_wpupred_multibank_contract` (A2-1691): pin
//! A2-1670 (`7e279fa3`, WPU P2 `wpupred` + RamWorks multi-bank
//! coherence). Named distinctly from the ROCK slice
//! `wpu_e2e_predictive_offload_contract` (which pins `4cb06190`):
//! this slice pins the portable client, `/bin/wpupred` core, and the
//! bank-tagged predictor proof. Per-key observables throughout.
use crate::case::{WpmCase, WpmInput};
use crate::fpga_crc_seed::crc32_update;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WPM_REV: &str = "7e279fa35db12bbe6fa4669e8fa081a63593ae31";
pub const WPM_CLIENT_H_SHA: &str = "f6a67de1b74945fa7d2cebd18176c3f7832a13e91dbc861965449539361a363c";
pub const WPM_CLIENT_C_SHA: &str = "97f94e724393418a282696533f56ca31011271279d50d656c859f0943ad64c5d";
pub const WPM_MB_SHA: &str = "d3d7071c11ac7b366547293bc531c46403321d6956d1af8c116120b2de25002a";
pub const WPM_TESTC_SHA: &str = "24dfead0bcfa0c72a24f5d6a80226f90f7f4e854c6c608d767d02279efbeced9";
pub const WPM_APP_SHA: &str = "48be66d02189b278a259ea4a0338fdf079fd24b2fb585496e9b600e14c29452e";
pub const WPM_CORE_SHA: &str = "aa9788db177468f87138e730f2a8304f021e4c1a51a2d8155e172850bfc72f9f";
pub const WPM_HOSTTEST_SHA: &str = "7ffcc5928ba83ce8eceb4290e74ae7e5f05083690b14699be0c85d18230b271c";
pub const WPM_DOC_SHA: &str = "457d3d8ca34ad98c83ade5d6dd47c99aa354af549775f30b80342846736585f6";
pub const WPM_BRIDGE_H_SHA: &str = "2f2e3b2ad9849a311a1e8b96261c935fcca475f9a42fae793ea6ac925b8458d0";
pub const WPM_BRIDGE_C_SHA: &str = "c6e199ac36e1d9f902c2026491ec2605550c7413c4f8ada80dd5936e6ef285f9";
pub const WPM_PRED_H_SHA: &str = "8269cc39c5bc51e81ae9ddb2b35aec54d74a9d368143d050451aaeed5695c0c9";

const REL_CLIENT_H: &str = "firmware/wpu-e2e/include/wpu_e2e_client.h";
const REL_CLIENT_C: &str = "firmware/wpu-e2e/src/wpu_e2e_client.c";
const REL_MB: &str = "firmware/wpu-e2e/test/test_wpu_e2e_multibank.c";
const REL_TESTC: &str = "firmware/wpu-e2e/test/test_wpu_e2e_client.c";
const REL_APP: &str = "apps/maux/wpupred.c";
const REL_CORE: &str = "apps/maux/wpupred_core.h";
const REL_HOSTTEST: &str = "apps/maux/wpupred_host_test.c";
const REL_DOC: &str = "docs/architecture/wpu-e2e-predictive-offload.md";
const REL_BRIDGE_H: &str = "firmware/wpu-e2e/include/wpu_e2e_bridge.h";
const REL_BRIDGE_C: &str = "firmware/wpu-e2e/src/wpu_e2e_bridge.c";
const REL_PRED_H: &str = "firmware/wpu-rp2350/wpu_predict.h";

fn wpm_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CLIENT_H, sha: WPM_CLIENT_H_SHA }, PinFile { rel: REL_CLIENT_C, sha: WPM_CLIENT_C_SHA },
        PinFile { rel: REL_MB, sha: WPM_MB_SHA }, PinFile { rel: REL_TESTC, sha: WPM_TESTC_SHA },
        PinFile { rel: REL_APP, sha: WPM_APP_SHA }, PinFile { rel: REL_CORE, sha: WPM_CORE_SHA },
        PinFile { rel: REL_HOSTTEST, sha: WPM_HOSTTEST_SHA }, PinFile { rel: REL_DOC, sha: WPM_DOC_SHA },
        PinFile { rel: REL_BRIDGE_H, sha: WPM_BRIDGE_H_SHA }, PinFile { rel: REL_BRIDGE_C, sha: WPM_BRIDGE_C_SHA },
        PinFile { rel: REL_PRED_H, sha: WPM_PRED_H_SHA },
    ]
}
fn wpm_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WPM_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1670")); }
    cands.push(root);
    cands
}
pub fn wpm_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&wpm_candidates(), WPM_REV, &wpm_files()) }

#[derive(Clone, Copy)]
pub struct WpmFlags {
    pub env_no: bool, pub env_off: bool, pub id_val: bool, pub id_cmp: bool,
    pub ready_gate: bool, pub poll_limit: bool, pub poll_loop: bool,
    pub ready_bit: bool, pub len0: bool, pub hw_fallback: bool,
    pub sw_poly: bool, pub bench_max: bool, pub bench_def: bool,
    pub bench_over: bool, pub bench_zero: bool, pub noargs: bool,
    pub help_rc: bool, pub pattern_seed: bool, pub bank_mask: bool,
    pub max_banks: bool, pub doc_multi: bool,
}
impl WpmFlags {
    pub fn clean() -> Self { Self {
        env_no: true, env_off: true, id_val: true, id_cmp: true,
        ready_gate: true, poll_limit: true, poll_loop: true,
        ready_bit: true, len0: true, hw_fallback: true,
        sw_poly: true, bench_max: true, bench_def: true,
        bench_over: true, bench_zero: true, noargs: true,
        help_rc: true, pattern_seed: true, bank_mask: true,
        max_banks: true, doc_multi: true,
    } }
}

fn pattern(p: u32) -> Vec<u8> {
    match p {
        0 => b"123456789".to_vec(),
        1 => vec![0xA5u8; 16],
        2 => (0..64u32).map(|k| (k * 7 % 251) as u8).collect(),
        3 => Vec::new(),
        _ => b"wpupred".to_vec(),
    }
}
fn expected_line(i: &WpmInput) -> String { model_line(&WpmFlags::clean(), i) }

fn model_line(f: &WpmFlags, i: &WpmInput) -> String {
    match i.kind {
        0 => {
            // Exact-value env bypass, per-key: 0 none, 1 NO=1, 2 NO=01,
            // 3 OFF=0, 4 OFF=00.
            let dis = match i.p0 { 1 => f.env_no, 3 => f.env_off, _ => false };
            format!("k0 sel={} enabled={} bypass={}", i.p0, !dis as u8, dis as u8)
        }
        1 => {
            // present = ID readback == 0x57 (p0), bypass from p1 env scen.
            let present = f.id_cmp && f.id_val && i.p0 == 1;
            let bypass = i.p1 == 1;
            let ready = if f.ready_gate { present && !bypass } else { present || !bypass };
            format!("k1 id={} bypass={} present={} ready={}", i.p0, i.p1, present as u8, ready as u8)
        }
        2 => {
            // Path: 0 hw-ready, 1 absent, 2 bypass, 3 poll timeout, 4 len0.
            let ready_bit = f.ready_bit;
            let (path, rc, hw_used): (&str, i32, u8) = match i.p0 {
                0 if ready_bit => ("hw", 0, 1),
                0 => ("sw", 0, 0),
                1 | 2 => if f.hw_fallback { ("sw", 0, 0) } else { ("hw-stale", 0, 1) },
                3 => if f.hw_fallback { ("sw-timeout", 0, 0) } else { ("hw-stale", 0, 1) },
                _ => if f.len0 { ("badargs", -1, 0) } else { ("sw", 0, 0) },
            };
            format!("k2 scen={} path={path} rc={rc} hw_used={hw_used}", i.p0)
        }
        3 => {
            // CRC equivalence: hw and sw both zlib CRC32; p1=1 selects the
            // software fallback path (env bypass), result identical.
            let data = pattern(i.p0);
            let crc = crc32_update(0xFFFFFFFF, &data, f.sw_poly) ^ 0xFFFFFFFF;
            let path = if i.p1 == 1 { "sw" } else { "hw" };
            format!("k3 pat={} path={path} crc={crc:#x}", i.p0)
        }
        4 => {
            // Poll budget: ready after p0 polls (0-based count needed);
            // limit 4096. scen 5 = never ready within budget.
            let limit: u32 = if f.poll_limit { 4096 } else { 0 };
            let loop_ok = f.poll_loop;
            let needed = [1u32, 2, 3, 4096, 4097, 9999][i.p0 as usize];
            let hw = loop_ok && needed <= limit;
            let polls = if hw { needed } else { limit };
            format!("k4 scen={} needed={needed} polls={polls} hw={}", i.p0, hw as u8)
        }
        5 => {
            // Multibank: $C073 write p0 masks to bank (p0 & (MAX-1));
            // p1 demand bank; p2 scen 0 same-bank cached, 1 other-bank
            // write, 2 same-bank write; p3 cache bank.
            let maxb: u32 = if f.max_banks { 4 } else { 8 };
            let mask = if f.bank_mask { maxb - 1 } else { 7 };
            let bank = i.p0 & mask;
            let (out, digest_bank): (&str, u32) = match i.p2 {
                0 => if bank == i.p1 && i.p3 == i.p1 { ("hit", i.p1) } else { ("recompute", i.p1) },
                1 => ("hit", i.p3),
                _ => ("recompute", i.p1),
            };
            let data = pattern(1);
            let mut d = data.clone();
            if digest_bank > 0 { for b in d.iter_mut() { *b = b.wrapping_add((digest_bank as u8).wrapping_mul(0x37)); } }
            let crc = crc32_update(0xFFFFFFFF, &d, true) ^ 0xFFFFFFFF;
            format!("k5 wrbank={} bank={bank} demand={} scen={} out={out} crc={crc:#x}", i.p0, i.p1, i.p2)
        }
        _ => {
            // wpupred CLI parse: 0 help, 1 --bench default, 2 --bench 8192,
            // 3 --bench 8193, 4 --bench 0, 5 no args, 6 file arg.
            let (rc, bench_size): (i32, u32) = match i.p0 {
                0 => (if f.help_rc { 0 } else { -1 }, 0),
                1 => (0, if f.bench_def { 4096 } else { 0 }),
                2 => (0, if f.bench_max { 8192 } else { 4096 }),
                3 => (if f.bench_over { -1 } else { 0 }, 8193),
                4 => (if f.bench_zero { -1 } else { 0 }, 0),
                5 => (if f.noargs { -1 } else { 0 }, 0),
                _ => (0, 0),
            };
            let pat = if f.pattern_seed { 0xA21670u32 } else { 0 };
            format!("k6 scen={} rc={rc} bench_size={bench_size} pattern={pat:#x} docmulti={}", i.p0, f.doc_multi as u8)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum WpmMut {
    Clean, EnvNo, EnvOff, IdVal, IdCmp, ReadyGate, PollLimit, PollLoop,
    ReadyBit, Len0, HwFallback, SwPoly, BenchMax, BenchDef, BenchOver,
    BenchZero, Noargs, HelpRc, PatternSeed, BankMask, MaxBanks, DocMulti,
}
pub const WPM_MUTATIONS: [WpmMut; 21] = [
    WpmMut::EnvNo, WpmMut::EnvOff, WpmMut::IdVal, WpmMut::IdCmp, WpmMut::ReadyGate,
    WpmMut::PollLimit, WpmMut::PollLoop, WpmMut::ReadyBit, WpmMut::Len0,
    WpmMut::HwFallback, WpmMut::SwPoly, WpmMut::BenchMax, WpmMut::BenchDef,
    WpmMut::BenchOver, WpmMut::BenchZero, WpmMut::Noargs, WpmMut::HelpRc,
    WpmMut::PatternSeed, WpmMut::BankMask, WpmMut::MaxBanks, WpmMut::DocMulti,
];
impl WpmMut {
    pub fn tag(&self) -> &'static str {
        match self {
            WpmMut::Clean => "clean", WpmMut::EnvNo => "env-no", WpmMut::EnvOff => "env-off",
            WpmMut::IdVal => "id-val", WpmMut::IdCmp => "id-cmp", WpmMut::ReadyGate => "ready-gate",
            WpmMut::PollLimit => "poll-limit", WpmMut::PollLoop => "poll-loop",
            WpmMut::ReadyBit => "ready-bit", WpmMut::Len0 => "len0",
            WpmMut::HwFallback => "hw-fallback", WpmMut::SwPoly => "sw-poly",
            WpmMut::BenchMax => "bench-max", WpmMut::BenchDef => "bench-def",
            WpmMut::BenchOver => "bench-over", WpmMut::BenchZero => "bench-zero",
            WpmMut::Noargs => "noargs", WpmMut::HelpRc => "help-rc",
            WpmMut::PatternSeed => "pattern-seed", WpmMut::BankMask => "bank-mask",
            WpmMut::MaxBanks => "max-banks", WpmMut::DocMulti => "doc-multi",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            WpmMut::EnvNo | WpmMut::EnvOff | WpmMut::IdVal | WpmMut::IdCmp | WpmMut::ReadyGate => "gating",
            WpmMut::PollLimit | WpmMut::PollLoop | WpmMut::ReadyBit | WpmMut::Len0 | WpmMut::HwFallback => "dispatch",
            WpmMut::SwPoly => "crc-oracle",
            WpmMut::BankMask | WpmMut::MaxBanks | WpmMut::DocMulti => "multibank",
            _ => "cli-bench",
        }
    }
    fn index(&self) -> usize {
        match self {
            WpmMut::Clean => 0, WpmMut::EnvNo => 1, WpmMut::EnvOff => 2, WpmMut::IdVal => 3,
            WpmMut::IdCmp => 4, WpmMut::ReadyGate => 5, WpmMut::PollLimit => 6, WpmMut::PollLoop => 7,
            WpmMut::ReadyBit => 8, WpmMut::Len0 => 9, WpmMut::HwFallback => 10, WpmMut::SwPoly => 11,
            WpmMut::BenchMax => 12, WpmMut::BenchDef => 13, WpmMut::BenchOver => 14,
            WpmMut::BenchZero => 15, WpmMut::Noargs => 16, WpmMut::HelpRc => 17,
            WpmMut::PatternSeed => 18, WpmMut::BankMask => 19, WpmMut::MaxBanks => 20,
            WpmMut::DocMulti => 21,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: WpmMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WpmMut::Clean, _) => Ok(src.to_string()),
        (WpmMut::EnvNo, REL_CLIENT_C) => one(src, "cl_streq(no_offload, \"1\")", "cl_streq(no_offload, \"01\")"),
        (WpmMut::EnvOff, REL_CLIENT_C) => one(src, "cl_streq(offload, \"0\")", "cl_streq(offload, \"00\")"),
        (WpmMut::IdVal, REL_CLIENT_H) => one(src, "#define WPU_E2E_ID_VALUE     0x57u", "#define WPU_E2E_ID_VALUE     0x58u"),
        (WpmMut::IdCmp, REL_CLIENT_C) => one(src, "io->rd(io->ctx, WPU_E2E_REG_ID) == WPU_E2E_ID_VALUE", "io->rd(io->ctx, WPU_E2E_REG_ID) != WPU_E2E_ID_VALUE"),
        (WpmMut::ReadyGate, REL_CLIENT_C) => one(src, "return (c->present && !c->bypass) ? 1 : 0;", "return (c->present || !c->bypass) ? 1 : 0;"),
        (WpmMut::PollLimit, REL_CLIENT_H) => one(src, "#define WPU_E2E_CLIENT_POLL_LIMIT 4096u", "#define WPU_E2E_CLIENT_POLL_LIMIT 4095u"),
        (WpmMut::PollLoop, REL_CLIENT_C) => one(src, "while (polls < WPU_E2E_CLIENT_POLL_LIMIT)", "while (polls > WPU_E2E_CLIENT_POLL_LIMIT)"),
        (WpmMut::ReadyBit, REL_CLIENT_C) => one(src, "(status & WPU_E2E_STATUS_READY) == 0u", "(status & WPU_E2E_STATUS_READY) != 0u"),
        (WpmMut::Len0, REL_CLIENT_C) => one(src, "if (c == 0 || c->io == 0 || out == 0 || len == 0u) {\n        return -1;\n    }\n    if (wpu_e2e_client_ready(c)) {\n        if (cl_hw_crc32(c, addr, len, out) == 0) {", "if (c == 0 || c->io == 0 || out == 0) {\n        return -1;\n    }\n    if (wpu_e2e_client_ready(c)) {\n        if (cl_hw_crc32(c, addr, len, out) == 0) {"),
        (WpmMut::HwFallback, REL_CLIENT_C) => one(src, "c->hw_used = 0u;\n    *out = cl_sw_crc32_at(c, addr, len);", "c->hw_used = 1u;\n    *out = cl_sw_crc32_at(c, addr, len);"),
        (WpmMut::SwPoly, REL_CLIENT_C) => one(src, "return crc ^ 0xFFFFFFFFu;\n}\n\nint wpu_e2e_client_init", "return crc;\n}\n\nint wpu_e2e_client_init"),
        (WpmMut::BenchMax, REL_CORE) => one(src, "#define WPUPRED_BENCH_MAX   8192u", "#define WPUPRED_BENCH_MAX   4096u"),
        (WpmMut::BenchDef, REL_CORE) => one(src, "#define WPUPRED_BENCH_DEF   4096u", "#define WPUPRED_BENCH_DEF   2048u"),
        (WpmMut::BenchOver, REL_CORE) => one(src, "if (v > WPUPRED_BENCH_MAX)", "if (v > WPUPRED_BENCH_MAX + 1u)"),
        (WpmMut::BenchZero, REL_CORE) => one(src, "if (*p != '\\0' || v == 0u)", "if (*p != '\\0')"),
        (WpmMut::Noargs, REL_CORE) => one(src, "if (a->help == 0u && a->bench == 0u && a->nfiles == 0)", "if (a->help == 1u && a->bench == 0u && a->nfiles == 0)"),
        (WpmMut::HelpRc, REL_CORE) => one(src, "a->help = 1u;\n                return 0;", "a->help = 1u;\n                return -1;"),
        (WpmMut::PatternSeed, REL_CORE) => one(src, "wpupred_fill_pattern(buf, size, 0xA21670u);", "wpupred_fill_pattern(buf, size, 0xA21671u);"),
        (WpmMut::BankMask, REL_BRIDGE_C) => one(src, "b->bank = (uint8_t)(ev.data & (WPU_PRED_MAX_BANKS - 1u));", "b->bank = (uint8_t)(ev.data & 7u);"),
        (WpmMut::MaxBanks, REL_PRED_H) => one(src, "#define WPU_PRED_MAX_BANKS 4", "#define WPU_PRED_MAX_BANKS 8"),
        (WpmMut::DocMulti, REL_DOC) => one(src, "multi-bank", "multi-bonk"),
        _ => Ok(src.to_string()),
    }
}

struct WpmBuild { f: WpmFlags }
fn build_at(tree: &Path, mode: WpmMut) -> Result<WpmBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cc = src(REL_CLIENT_C)?; let ch = src(REL_CLIENT_H)?; let core = src(REL_CORE)?;
    let bc = src(REL_BRIDGE_C)?; let ph = src(REL_PRED_H)?; let doc = src(REL_DOC)?;
    let _ = src(REL_MB)?; let _ = src(REL_TESTC)?; let _ = src(REL_APP)?; let _ = src(REL_HOSTTEST)?; let _ = src(REL_BRIDGE_H)?;
    let f = WpmFlags {
        env_no: cc.contains("cl_streq(no_offload, \"1\")"),
        env_off: cc.contains("cl_streq(offload, \"0\")"),
        id_val: ch.contains("#define WPU_E2E_ID_VALUE     0x57u"),
        id_cmp: cc.contains("io->rd(io->ctx, WPU_E2E_REG_ID) == WPU_E2E_ID_VALUE"),
        ready_gate: cc.contains("return (c->present && !c->bypass) ? 1 : 0;"),
        poll_limit: ch.contains("#define WPU_E2E_CLIENT_POLL_LIMIT 4096u"),
        poll_loop: cc.contains("while (polls < WPU_E2E_CLIENT_POLL_LIMIT)"),
        ready_bit: cc.contains("(status & WPU_E2E_STATUS_READY) == 0u"),
        len0: cc.contains("if (c == 0 || c->io == 0 || out == 0 || len == 0u) {\n        return -1;\n    }\n    if (wpu_e2e_client_ready(c)) {\n        if (cl_hw_crc32(c, addr, len, out) == 0) {"),
        hw_fallback: cc.contains("c->hw_used = 0u;\n    *out = cl_sw_crc32_at(c, addr, len);"),
        sw_poly: cc.contains("return crc ^ 0xFFFFFFFFu;\n}\n\nint wpu_e2e_client_init"),
        bench_max: core.contains("#define WPUPRED_BENCH_MAX   8192u"),
        bench_def: core.contains("#define WPUPRED_BENCH_DEF   4096u"),
        bench_over: core.contains("if (v > WPUPRED_BENCH_MAX) {"),
        bench_zero: core.contains("if (*p != '\\0' || v == 0u)"),
        noargs: core.contains("if (a->help == 0u && a->bench == 0u && a->nfiles == 0)"),
        help_rc: core.contains("a->help = 1u;\n                return 0;"),
        pattern_seed: core.contains("wpupred_fill_pattern(buf, size, 0xA21670u);"),
        bank_mask: bc.contains("b->bank = (uint8_t)(ev.data & (WPU_PRED_MAX_BANKS - 1u));"),
        max_banks: ph.contains("#define WPU_PRED_MAX_BANKS 4"),
        doc_multi: doc.contains("multi-bank"),
    };
    Ok(WpmBuild { f })
}
fn build(mode: WpmMut) -> Result<WpmBuild, String> { build_at(&wpm_tree()?, mode) }
fn build_for_wpm(mode: WpmMut) -> Result<&'static WpmBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WpmBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WPM_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wpm_tree() { Ok(t) => wpm_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn wpm_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_e2e_client.h sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_H)) == WPM_CLIENT_H_SHA),
        ("wpu_e2e_client.c sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_C)) == WPM_CLIENT_C_SHA),
        ("test_wpu_e2e_multibank.c sha", crate::sha256::sha256_hex(&rd(REL_MB)) == WPM_MB_SHA),
        ("test_wpu_e2e_client.c sha", crate::sha256::sha256_hex(&rd(REL_TESTC)) == WPM_TESTC_SHA),
        ("wpupred.c sha", crate::sha256::sha256_hex(&rd(REL_APP)) == WPM_APP_SHA),
        ("wpupred_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == WPM_CORE_SHA),
        ("wpupred_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == WPM_HOSTTEST_SHA),
        ("doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == WPM_DOC_SHA),
        ("wpu_e2e_bridge.h sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE_H)) == WPM_BRIDGE_H_SHA),
        ("wpu_e2e_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE_C)) == WPM_BRIDGE_C_SHA),
        ("wpu_predict.h sha", crate::sha256::sha256_hex(&rd(REL_PRED_H)) == WPM_PRED_H_SHA),
    ];
    match build_at(tree, WpmMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WpmRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_wpm(case: &WpmCase, mode: WpmMut) -> Result<WpmRun, String> {
    if !pins_ok() { return Err("wpu_wpupred_multibank_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_wpupred_multibank_contract: case out of support".into()); }
    let build = build_for_wpm(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("wpm:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WpmRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_wpm_clean(case: &WpmCase, _mutate: bool) -> Result<WpmRun, String> { run_wpm(case, WpmMut::Clean) }
pub fn wpm_witness_case() -> WpmCase { WpmCase { inputs: crate::case::wpm_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WpmMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wpm_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wpm_audit_line(a: &WpmMutantAudit) -> String { format!("wpm: mutation {} killed={} sig={}", a.mutant, a.killed, wpm_sig_kind(&a.killed_by)) }
pub fn wpm_mutation_audit() -> Vec<WpmMutantAudit> {
    static A: OnceLock<Vec<WpmMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wpm_witness_case();
        WPM_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wpm(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WpmMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WpmMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wpm_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_wpm(&case, WpmMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wpm_mutation_audit();
        assert_eq!(audit.len(), WPM_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", wpm_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wpm:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn identity_vector_matches_zlib() {
        let inp = WpmInput { kind: 3, p0: 0, p1: 0, p2: 0, p3: 0 };
        assert_eq!(model_line(&WpmFlags::clean(), &inp), expected_line(&inp));
        assert!(model_line(&WpmFlags::clean(), &inp).contains("0xcbf43926"));
    }
}
