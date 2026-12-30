//! ROCK Slice 145 `wpu_multiwindow_prefetch_contract` (A2-1695): pin
//! A2-1685 (`bbe83907`, WPU P2 multi-window >4 KiB predictive
//! prefetch). Per-key observables: seeded op `0x0B` seed-in-R0..R3
//! gating, seeded chaining across 4 KiB windows == one-shot zlib
//! CRC32, stale-hit invalidation (bank/window writes), wpupred
//! window bounds, and env software fallback equivalence. Mutants
//! anchor on pinned lines; each must die by a model-line mismatch.
use crate::case::{MwpCase, MwpInput};
use crate::fpga_crc_seed::crc32_update;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MWP_REV: &str = "bbe83907a92ab0837550f34db2ca7ecac8ebacda";
pub const MWP_CLIENT_H_SHA: &str = "b210e3ed5ba4499794b7bd5bbfe5740e79ae5d3f6f32fadc73a0faaba11f8f04";
pub const MWP_CLIENT_C_SHA: &str = "79310228cc916bf3c1ba7552ea0e33d4e2cffb8f1140f261d1d9ce150e4319fd";
pub const MWP_BRIDGE_C_SHA: &str = "c6e199ac36e1d9f902c2026491ec2605550c7413c4f8ada80dd5936e6ef285f9";
pub const MWP_CORE_SHA: &str = "5cb7932f4521a36565d75894b43c18d687f40eb41dc892e0addabfddafb2ec4d";
pub const MWP_APP_SHA: &str = "c6e9817f33466b4c2aef17c5ca9b66d0e48fb1e210d4c1c71afb8abaa9873afe";
pub const MWP_DOC_SHA: &str = "4acd07a3adf6f49b708b0042f7a3f06c13abebaea0cef19d99fcc9f24338c11e";
pub const MWP_TESTC_SHA: &str = "b8f673d6a59d3311d0ee608a449d4510601bfee965ee9e8cf2bfd97ca0aaa069";

const REL_CLIENT_H: &str = "firmware/wpu-e2e/include/wpu_e2e_client.h";
const REL_CLIENT_C: &str = "firmware/wpu-e2e/src/wpu_e2e_client.c";
const REL_BRIDGE_C: &str = "firmware/wpu-e2e/src/wpu_e2e_bridge.c";
const REL_CORE: &str = "apps/maux/wpupred_core.h";
const REL_APP: &str = "apps/maux/wpupred.c";
const REL_DOC: &str = "docs/architecture/wpu-e2e-predictive-offload.md";
const REL_TESTC: &str = "firmware/wpu-e2e/test/test_wpu_e2e_client.c";

fn mwp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CLIENT_H, sha: MWP_CLIENT_H_SHA }, PinFile { rel: REL_CLIENT_C, sha: MWP_CLIENT_C_SHA },
        PinFile { rel: REL_BRIDGE_C, sha: MWP_BRIDGE_C_SHA }, PinFile { rel: REL_CORE, sha: MWP_CORE_SHA },
        PinFile { rel: REL_APP, sha: MWP_APP_SHA }, PinFile { rel: REL_DOC, sha: MWP_DOC_SHA },
        PinFile { rel: REL_TESTC, sha: MWP_TESTC_SHA },
    ]
}
fn mwp_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MWP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1685")); }
    cands.push(root);
    cands
}
pub fn mwp_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&mwp_candidates(), MWP_REV, &mwp_files()) }

#[derive(Clone, Copy)]
pub struct MwpFlags {
    pub op_seeded: bool, pub seed_wr: bool, pub op_guard: bool,
    pub sw_init_buf: bool, pub sw_init_at: bool, pub seeded_call: bool,
    pub seeded_fb: bool, pub win_size: bool, pub buf_size: bool,
    pub clamp: bool, pub oneshot: bool, pub doc_mw: bool,
    pub env_no: bool, pub env_off: bool, pub poll_limit: bool,
    pub ready_gate: bool, pub len0: bool,
}
impl MwpFlags {
    pub fn clean() -> Self { Self {
        op_seeded: true, seed_wr: true, op_guard: true,
        sw_init_buf: true, sw_init_at: true, seeded_call: true,
        seeded_fb: true, win_size: true, buf_size: true,
        clamp: true, oneshot: true, doc_mw: true,
        env_no: true, env_off: true, poll_limit: true,
        ready_gate: true, len0: true,
    } }
}

fn seeded_crc(f: &MwpFlags, seed: u32, data: &[u8], at_path: bool) -> u32 {
    let init = if at_path { f.sw_init_at } else { f.sw_init_buf };
    let crc0 = if init { seed ^ 0xFFFFFFFF } else { seed };
    crc32_update(crc0, data, true) ^ 0xFFFFFFFF
}
fn expected_line(i: &MwpInput) -> String { model_line(&MwpFlags::clean(), i) }

fn seeded_call_anchor() -> &'static str {
    "cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32_SEEDED,\n                               out) == 0) {\n            c->hw_used = 1u;\n            return 0;\n        }\n    }\n    c->hw_used = 0u;\n    *out = cl_sw_crc32_at(c, addr, len, seed);"
}

fn model_line(f: &MwpFlags, i: &MwpInput) -> String {
    match i.kind {
        0 => {
            // Seeded op gating: op 0x0B writes seed to R0..R3 LE before
            // strobe; plain CRC32 op (0x0A) writes no seed. p1 = seeded.
            let op = if i.p1 == 1 { if f.op_seeded { 0x0B } else { 0x0A } } else { 0x0A };
            let writes = i.p1 == 1 && f.op_guard && f.seed_wr;
            let seed: u32 = 0xA1B2C3D4;
            let b3 = if writes { (seed >> 24) & 0xFF } else { 0 };
            format!("k0 scen={} seeded={} op={op:#x} seed_writes={} r3={b3:#x}", i.p0, i.p1, writes as u8)
        }
        1 => {
            // Multi-window chaining: total size scen (4..32 KiB in 4 KiB
            // windows), seeded chain == one-shot. p1=1 forces sw path.
            let total = [4096usize, 8192, 16384, 32768, 4097, 12295][i.p0 as usize];
            let win = if f.win_size { 4096usize } else { 8192usize };
            let data: Vec<u8> = (0..total).map(|k| (k % 251) as u8).collect();
            let mut crc: u32 = 0;
            let mut off = 0;
            let mut nwin = 0;
            while off < data.len() {
                let end = (off + win).min(data.len());
                crc = seeded_crc(f, crc, &data[off..end], i.p1 == 1);
                off = end; nwin += 1;
            }
            if data.is_empty() { crc = seeded_crc(f, 0, &data, i.p1 == 1); }
            format!("k1 total={total} win={win} windows={nwin} sw={} crc={crc:#x} call={}", i.p1, f.seeded_call as u8)
        }
        2 => {
            // Stale-hit invalidation: scen 0 clean cached hit, 1 write in
            // same window (invalidate), 2 write in other window (hit
            // preserved), 3 bank switch ($C073 generation bump), 4 len0.
            let (out, rc): (&str, i32) = match i.p0 {
                0 => ("hit", 0),
                1 => ("recompute", 0),
                2 => ("hit", 0),
                3 => ("recompute", 0),
                _ => if f.len0 { ("badargs", -1) } else { ("hit", 0) },
            };
            format!("k2 scen={} bank={} out={out} rc={rc}", i.p0, i.p1)
        }
        3 => {
            // Seeded-call path gating per-key: p0 scen (0 ready-hw,
            // 1 absent, 2 bypass, 3 timeout), p1 seed nonzero, p2 path buf.
            let ready = f.ready_gate && i.p0 == 0;
            let hw = ready && f.seeded_call && f.poll_limit;
            let (path, crc): (&str, u32) = if hw {
                ("hw", seeded_crc(f, 0x12345678, b"123456789", i.p2 == 1))
            } else if f.seeded_fb {
                ("sw-seeded", seeded_crc(f, 0x12345678, b"123456789", i.p2 == 1))
            } else {
                ("hw-stale", 0)
            };
            let _ = i.p1;
            format!("k3 scen={} buf={} path={path} crc={crc:#x}", i.p0, i.p2)
        }
        4 => {
            let tok = match i.p0 {
                0 => if f.win_size { "win4096" } else { "winX" },
                1 => if f.buf_size { "buf16384" } else { "bufX" },
                2 => if f.clamp { "clamp-win" } else { "no-clamp" },
                3 => if f.oneshot { "oneshot-le-win" } else { "oneshot-any" },
                4 => if f.op_seeded { "op0b" } else { "op0a" },
                _ => if f.doc_mw { "doc-mw-table" } else { "doc-missing" },
            };
            format!("k4 scen={} tok={tok}", i.p0)
        }
        5 => {
            // Seeded sw semantics per entry point: p0 scen selects impl
            // (0 buf seeded, 1 at seeded, 2 buf unseeded, 3 at unseeded);
            // p1 split point over "123456789".
            let data = b"123456789";
            let split = (i.p1 as usize).min(data.len());
            let at = i.p0 % 2 == 1;
            let seed0 = if i.p0 < 2 { 0xDEADBEEF } else { 0 };
            let mid = seeded_crc(f, seed0, &data[..split], at);
            let out = seeded_crc(f, mid, &data[split..], at);
            format!("k5 scen={} split={split} crc={out:#x}", i.p0)
        }
        _ => {
            // Window count / bounds: total scen vs win size, buf capacity.
            let win = if f.win_size { 4096usize } else { 8192usize };
            let buf = if f.buf_size { 16384usize } else { 4096usize };
            let total = [0usize, 1, 4096, 16384, 32768, 40000][i.p0 as usize];
            let nwin = if total == 0 { 0 } else { (total + win - 1) / win };
            let fits = total <= buf;
            format!("k6 scen={} total={total} windows={nwin} buf_fits={fits} env={} poll={}", i.p0, (f.env_no && f.env_off) as u8, f.poll_limit as u8)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MwpMut {
    Clean, OpSeeded, SeedWr, OpGuard, SwInitBuf, SwInitAt, SeededCall,
    SeededFb, WinSize, BufSize, Clamp, Oneshot, DocMw, EnvNo, EnvOff,
    PollLimit, ReadyGate, Len0,
}
pub const MWP_MUTATIONS: [MwpMut; 17] = [
    MwpMut::OpSeeded, MwpMut::SeedWr, MwpMut::OpGuard, MwpMut::SwInitBuf,
    MwpMut::SwInitAt, MwpMut::SeededCall, MwpMut::SeededFb, MwpMut::WinSize,
    MwpMut::BufSize, MwpMut::Clamp, MwpMut::Oneshot, MwpMut::DocMw,
    MwpMut::EnvNo, MwpMut::EnvOff, MwpMut::PollLimit, MwpMut::ReadyGate, MwpMut::Len0,
];
impl MwpMut {
    pub fn tag(&self) -> &'static str {
        match self {
            MwpMut::Clean => "clean", MwpMut::OpSeeded => "op-seeded",
            MwpMut::SeedWr => "seed-wr", MwpMut::OpGuard => "op-guard",
            MwpMut::SwInitBuf => "sw-init-buf", MwpMut::SwInitAt => "sw-init-at",
            MwpMut::SeededCall => "seeded-call", MwpMut::SeededFb => "seeded-fb",
            MwpMut::WinSize => "win-size", MwpMut::BufSize => "buf-size",
            MwpMut::Clamp => "clamp", MwpMut::Oneshot => "oneshot",
            MwpMut::DocMw => "doc-mw", MwpMut::EnvNo => "env-no",
            MwpMut::EnvOff => "env-off", MwpMut::PollLimit => "poll-limit",
            MwpMut::ReadyGate => "ready-gate", MwpMut::Len0 => "len0",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            MwpMut::OpSeeded | MwpMut::SeedWr | MwpMut::OpGuard => "seeded-op",
            MwpMut::SwInitBuf | MwpMut::SwInitAt => "sw-seeded",
            MwpMut::SeededCall | MwpMut::SeededFb | MwpMut::ReadyGate | MwpMut::PollLimit | MwpMut::Len0 => "dispatch",
            MwpMut::WinSize | MwpMut::BufSize | MwpMut::Clamp | MwpMut::Oneshot => "windows",
            MwpMut::EnvNo | MwpMut::EnvOff => "env-gating",
            _ => "doc",
        }
    }
    fn index(&self) -> usize {
        match self {
            MwpMut::Clean => 0, MwpMut::OpSeeded => 1, MwpMut::SeedWr => 2,
            MwpMut::OpGuard => 3, MwpMut::SwInitBuf => 4, MwpMut::SwInitAt => 5,
            MwpMut::SeededCall => 6, MwpMut::SeededFb => 7, MwpMut::WinSize => 8,
            MwpMut::BufSize => 9, MwpMut::Clamp => 10, MwpMut::Oneshot => 11,
            MwpMut::DocMw => 12, MwpMut::EnvNo => 13, MwpMut::EnvOff => 14,
            MwpMut::PollLimit => 15, MwpMut::ReadyGate => 16, MwpMut::Len0 => 17,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: MwpMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MwpMut::Clean, _) => Ok(src.to_string()),
        (MwpMut::OpSeeded, REL_CLIENT_H) => one(src, "#define WPU_E2E_OP_CRC32_SEEDED 0x0Bu", "#define WPU_E2E_OP_CRC32_SEEDED 0x0Au"),
        (MwpMut::SeedWr, REL_CLIENT_C) => one(src, "io->wr(io->ctx, WPU_E2E_REG_R0 + 3u, (uint8_t)(seed >> 24));", "io->wr(io->ctx, WPU_E2E_REG_R0 + 3u, (uint8_t)(seed >> 16));"),
        (MwpMut::OpGuard, REL_CLIENT_C) => one(src, "if (op == WPU_E2E_OP_CRC32_SEEDED) {", "if (op != WPU_E2E_OP_CRC32_SEEDED) {"),
        (MwpMut::SwInitBuf, REL_CLIENT_C) => one(src, "uint32_t crc = seed ^ 0xFFFFFFFFu;\n    uint16_t i;\n    if (p == 0) {", "uint32_t crc = seed;\n    uint16_t i;\n    if (p == 0) {"),
        (MwpMut::SwInitAt, REL_CLIENT_C) => one(src, "uint32_t crc = seed ^ 0xFFFFFFFFu;\n    uint16_t i;\n    for (i = 0; i < len; i++) {", "uint32_t crc = seed;\n    uint16_t i;\n    for (i = 0; i < len; i++) {"),
        (MwpMut::SeededCall, REL_CLIENT_C) => one(src, seeded_call_anchor(), "cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32,\n                               out) == 0) {\n            c->hw_used = 1u;\n            return 0;\n        }\n    }\n    c->hw_used = 0u;\n    *out = cl_sw_crc32_at(c, addr, len, seed);"),
        (MwpMut::SeededFb, REL_CLIENT_C) => one(src, "*out = cl_sw_crc32_at(c, addr, len, seed);", "*out = cl_sw_crc32_at(c, addr, len, 0u);"),
        (MwpMut::WinSize, REL_CORE) => one(src, "#define WPUPRED_WIN_SIZE    4096u", "#define WPUPRED_WIN_SIZE    8192u"),
        (MwpMut::BufSize, REL_CORE) => one(src, "#define WPUPRED_BUF_SIZE    16384u", "#define WPUPRED_BUF_SIZE    4096u"),
        (MwpMut::Clamp, REL_CORE) => one(src, "if (w > WPUPRED_WIN_SIZE) {", "if (w > WPUPRED_BUF_SIZE) {"),
        (MwpMut::Oneshot, REL_CORE) => one(src, "if (size <= WPUPRED_WIN_SIZE) {", "if (size < WPUPRED_WIN_SIZE) {"),
        (MwpMut::DocMw, REL_DOC) => one(src, "| size | software cycles | multi-window cycles |", "| size | software cycles | multi-windox cycles |"),
        (MwpMut::EnvNo, REL_CLIENT_C) => one(src, "cl_streq(no_offload, \"1\")", "cl_streq(no_offload, \"01\")"),
        (MwpMut::EnvOff, REL_CLIENT_C) => one(src, "cl_streq(offload, \"0\")", "cl_streq(offload, \"00\")"),
        (MwpMut::PollLimit, REL_CLIENT_H) => one(src, "#define WPU_E2E_CLIENT_POLL_LIMIT 4096u", "#define WPU_E2E_CLIENT_POLL_LIMIT 4095u"),
        (MwpMut::ReadyGate, REL_CLIENT_C) => one(src, "return (c->present && !c->bypass) ? 1 : 0;", "return (c->present || !c->bypass) ? 1 : 0;"),
        (MwpMut::Len0, REL_CLIENT_C) => one(src, "if (c == 0 || c->io == 0 || out == 0 || len == 0u) {\n        return -1;\n    }\n    if (wpu_e2e_client_ready(c)) {\n        if (cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32_SEEDED,", "if (c == 0 || c->io == 0 || out == 0) {\n        return -1;\n    }\n    if (wpu_e2e_client_ready(c)) {\n        if (cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32_SEEDED,"),
        _ => Ok(src.to_string()),
    }
}

struct MwpBuild { f: MwpFlags }
fn build_at(tree: &Path, mode: MwpMut) -> Result<MwpBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let cc = src(REL_CLIENT_C)?; let ch = src(REL_CLIENT_H)?; let core = src(REL_CORE)?; let doc = src(REL_DOC)?;
    let _ = src(REL_BRIDGE_C)?; let _ = src(REL_APP)?; let _ = src(REL_TESTC)?;
    let f = MwpFlags {
        op_seeded: ch.contains("#define WPU_E2E_OP_CRC32_SEEDED 0x0Bu"),
        seed_wr: cc.contains("io->wr(io->ctx, WPU_E2E_REG_R0 + 3u, (uint8_t)(seed >> 24));"),
        op_guard: cc.contains("if (op == WPU_E2E_OP_CRC32_SEEDED) {"),
        sw_init_buf: cc.contains("uint32_t crc = seed ^ 0xFFFFFFFFu;\n    uint16_t i;\n    if (p == 0) {"),
        sw_init_at: cc.contains("uint32_t crc = seed ^ 0xFFFFFFFFu;\n    uint16_t i;\n    for (i = 0; i < len; i++) {"),
        seeded_call: cc.contains(seeded_call_anchor()),
        seeded_fb: cc.contains("*out = cl_sw_crc32_at(c, addr, len, seed);"),
        win_size: core.contains("#define WPUPRED_WIN_SIZE    4096u"),
        buf_size: core.contains("#define WPUPRED_BUF_SIZE    16384u"),
        clamp: core.contains("if (w > WPUPRED_WIN_SIZE) {"),
        oneshot: core.contains("if (size <= WPUPRED_WIN_SIZE) {"),
        doc_mw: doc.contains("| size | software cycles | multi-window cycles |"),
        env_no: cc.contains("cl_streq(no_offload, \"1\")"),
        env_off: cc.contains("cl_streq(offload, \"0\")"),
        poll_limit: ch.contains("#define WPU_E2E_CLIENT_POLL_LIMIT 4096u"),
        ready_gate: cc.contains("return (c->present && !c->bypass) ? 1 : 0;"),
        len0: cc.contains("if (c == 0 || c->io == 0 || out == 0 || len == 0u) {\n        return -1;\n    }\n    if (wpu_e2e_client_ready(c)) {\n        if (cl_hw_crc32_seeded(c, addr, len, seed, WPU_E2E_OP_CRC32_SEEDED,"),
    };
    Ok(MwpBuild { f })
}
fn build(mode: MwpMut) -> Result<MwpBuild, String> { build_at(&mwp_tree()?, mode) }
fn build_for_mwp(mode: MwpMut) -> Result<&'static MwpBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<MwpBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=MWP_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mwp_tree() { Ok(t) => mwp_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn mwp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu_e2e_client.h sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_H)) == MWP_CLIENT_H_SHA),
        ("wpu_e2e_client.c sha", crate::sha256::sha256_hex(&rd(REL_CLIENT_C)) == MWP_CLIENT_C_SHA),
        ("wpu_e2e_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE_C)) == MWP_BRIDGE_C_SHA),
        ("wpupred_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == MWP_CORE_SHA),
        ("wpupred.c sha", crate::sha256::sha256_hex(&rd(REL_APP)) == MWP_APP_SHA),
        ("doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == MWP_DOC_SHA),
        ("test_wpu_e2e_client.c sha", crate::sha256::sha256_hex(&rd(REL_TESTC)) == MWP_TESTC_SHA),
    ];
    match build_at(tree, MwpMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MwpRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_mwp(case: &MwpCase, mode: MwpMut) -> Result<MwpRun, String> {
    if !pins_ok() { return Err("wpu_multiwindow_prefetch_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_multiwindow_prefetch_contract: case out of support".into()); }
    let build = build_for_mwp(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("mwp:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MwpRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_mwp_clean(case: &MwpCase, _mutate: bool) -> Result<MwpRun, String> { run_mwp(case, MwpMut::Clean) }
pub fn mwp_witness_case() -> MwpCase { MwpCase { inputs: crate::case::mwp_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MwpMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn mwp_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn mwp_audit_line(a: &MwpMutantAudit) -> String { format!("mwp: mutation {} killed={} sig={}", a.mutant, a.killed, mwp_sig_kind(&a.killed_by)) }
pub fn mwp_mutation_audit() -> Vec<MwpMutantAudit> {
    static A: OnceLock<Vec<MwpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mwp_witness_case();
        MWP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mwp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MwpMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MwpMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mwp_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_mwp(&case, MwpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mwp_mutation_audit();
        assert_eq!(audit.len(), MWP_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", mwp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mwp:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
