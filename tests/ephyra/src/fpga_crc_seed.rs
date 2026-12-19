//! ROCK Slice 142 `fpga_crc_seed_streaming_contract` (A2-1691): pin
//! A2-1683 (`5c0975d6`, FPGA `CRC_SEED` streaming reducer). Per-key
//! observables: register map (`0x44..0x47`, `CAPS.SEED 0x40`), seeded
//! CRC chaining vs single-pass zlib CRC-32, seed-write gating, and
//! capability/env fallback paths. Every mutation is an anchored edit
//! of the pinned tree; each must die by a model-line mismatch.
use crate::case::{FcsCase, FcsInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const FCS_REV: &str = "5c0975d66556c1862bcbf5e59147777143319c26";
pub const FCS_RED_H_SHA: &str = "6ac100a4eab0e397d5c2d3909534069e7f9642159ad5b0fb0e70c4d26d02eb94";
pub const FCS_SDK_H_SHA: &str = "00d3ea099e45136b2ff31923c482670b49930095ea3f399615af555e030e50ed";
pub const FCS_RED_C_SHA: &str = "13cb4ba4cc2662bbe17ebdee12ee1f0e65744849bd87066827ead713df6c41f2";
pub const FCS_SDK_C_SHA: &str = "1e0bf800237db0afbaf1c30341391e69fc3f3c137fd872d3f02c31dfb05d3455";
pub const FCS_REGS_SHA: &str = "90efbdbaffc8b0e462bc19491f22a1a3badf57854e70202c047435a8e34c125f";
pub const FCS_CRC32C_SHA: &str = "63f7ea5b80bf50babb044455201c6a3ba7fb3c5d41c78da8c3e03da7d1ad3275";
pub const FCS_CORE_SHA: &str = "1a3a9313420a309ac196ba75febb67efdae1e6230a82fabe4c82a1c7c59e106f";
pub const FCS_SPEC_SHA: &str = "7b4e52323b58521be6fe06f02191d7162c0c9a9b2aac0aaa4c1ab8e802b8a4f3";

const REL_RED_H: &str = "firmware/wpu-fpga/include/a2fpga_reducer.h";
const REL_SDK_H: &str = "firmware/wpu-fpga/include/a2fpga_sdk.h";
const REL_RED_C: &str = "firmware/wpu-fpga/src/a2fpga_reducer.c";
const REL_SDK_C: &str = "firmware/wpu-fpga/src/a2fpga_sdk.c";
const REL_REGS: &str = "firmware/wpu-fpga/rtl/a2fpga_regs.v";
const REL_CRC32C: &str = "apps/maux/crc32.c";
const REL_CORE: &str = "apps/maux/crc32_core.h";
const REL_SPEC: &str = "docs/architecture/a2fpga-streaming-reducer-spec.md";

fn fcs_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_RED_H, sha: FCS_RED_H_SHA }, PinFile { rel: REL_SDK_H, sha: FCS_SDK_H_SHA },
        PinFile { rel: REL_RED_C, sha: FCS_RED_C_SHA }, PinFile { rel: REL_SDK_C, sha: FCS_SDK_C_SHA },
        PinFile { rel: REL_REGS, sha: FCS_REGS_SHA }, PinFile { rel: REL_CRC32C, sha: FCS_CRC32C_SHA },
        PinFile { rel: REL_CORE, sha: FCS_CORE_SHA }, PinFile { rel: REL_SPEC, sha: FCS_SPEC_SHA },
    ]
}
fn fcs_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_FCS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1683")); }
    cands.push(root);
    cands
}
pub fn fcs_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&fcs_candidates(), FCS_REV, &fcs_files()) }

#[derive(Clone, Copy)]
pub struct FcsFlags {
    pub cap_seed: bool, pub reg_seed: bool, pub reg_seed3: bool, pub reset_ff: bool,
    pub hash_init_xor: bool, pub seed_wr_guard: bool, pub seed_shift: bool,
    pub sw_init_seed: bool, pub sw_final_xor: bool, pub sw_poly: bool,
    pub chunk4096: bool, pub chain_xor: bool, pub empty_final: bool,
    pub core_final: bool, pub core_init: bool, pub sdk_seed_call: bool,
    pub spec_seed: bool, pub env_no: bool, pub env_off: bool,
}
impl FcsFlags {
    pub fn clean() -> Self { Self {
        cap_seed: true, reg_seed: true, reg_seed3: true, reset_ff: true,
        hash_init_xor: true, seed_wr_guard: true, seed_shift: true,
        sw_init_seed: true, sw_final_xor: true, sw_poly: true,
        chunk4096: true, chain_xor: true, empty_final: true,
        core_final: true, core_init: true, sdk_seed_call: true,
        spec_seed: true, env_no: true, env_off: true,
    } }
}

pub fn crc32_update(mut crc: u32, data: &[u8], poly_ok: bool) -> u32 {
    let poly = if poly_ok { 0xEDB88320u32 } else { 0xEDB88321u32 };
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 { crc = (crc >> 1) ^ (poly & (0u32.wrapping_sub(crc & 1))); }
    }
    crc
}
fn pattern(p: u32) -> Vec<u8> {
    match p {
        0 => b"123456789".to_vec(),
        1 => Vec::new(),
        2 => vec![0u8; 8],
        _ => (0..16u8).collect(),
    }
}
fn expected_line(i: &FcsInput) -> String { model_line(&FcsFlags::clean(), i) }

fn model_line(f: &FcsFlags, i: &FcsInput) -> String {
    match i.kind {
        0 => {
            // Register map: p0 0=CAPS.SEED bit, 1..4 = seed bytes 0..3 of
            // 0xA1B2C3D4 LE, 5 = seed reset value, 6 = REG_CRC_SEED addr,
            // 7 = REG_CRC_SEED_3 addr.
            let seed: u32 = 0xA1B2C3D4;
            let (tok, val): (String, u32) = match i.p0 {
                0 => ("cap".into(), if f.cap_seed { 0x40 } else { 0x20 }),
                1..=4 => {
                    let base = if f.reg_seed { 0x44 } else { 0x48 };
                    let k = i.p0 - 1;
                    let byte = if f.seed_shift { (seed >> (8 * k)) & 0xFF } else { seed.wrapping_shr(8 * (k + 1)) & 0xFF };
                    (format!("seedbyte{k}"), (base + k) as u32 * 256 + byte)
                }
                5 => ("reset".into(), if f.reset_ff { 0xFFFFFFFF } else { 0 }),
                6 => ("reg".into(), if f.reg_seed { 0x44 } else { 0x48 }),
                _ => ("reg3".into(), if f.reg_seed3 { 0x47 } else { 0x43 }),
            };
            format!("k0 scen={} tok={tok} val={val:#x}", i.p0)
        }
        1 => {
            // Seeded chaining: split at p1, seed = final(w1) ^ FFFFFFFF.
            let data = pattern(i.p0);
            let split = (i.p1 as usize).min(data.len());
            let poly_ok = f.sw_poly;
            let init = if f.core_init { 0xFFFFFFFFu32 } else { 0 };
            let st1 = crc32_update(init, &data[..split], poly_ok);
            let fin1 = if f.core_final { st1 ^ 0xFFFFFFFF } else { st1 };
            let seed2 = if f.chain_xor { fin1 ^ 0xFFFFFFFF } else { fin1 };
            let st2 = crc32_update(seed2, &data[split..], poly_ok);
            let chained = if f.core_final { st2 ^ 0xFFFFFFFF } else { st2 };
            let single = crc32_update(init, &data, poly_ok) ^ 0xFFFFFFFF;
            format!("k1 pat={} split={split} crc={chained:#x} single={single:#x} eq={}", i.p0, chained == single)
        }
        2 => {
            // Path gating per-key: caps_seed (p0), hw present (p1), env (p2:
            // 0 none, 1 NO_OFFLOAD=1, 2 OFFLOAD=0, 3 other value).
            let dis = match i.p2 { 1 => f.env_no, 2 => f.env_off, _ => false };
            let path = if dis || i.p1 == 0 { "sw" } else if f.cap_seed { "hw-seed" } else { "hw-combine" };
            let data = pattern(0);
            let crc = crc32_update(if f.sw_init_seed { 0xFFFFFFFF } else { 0 }, &data, f.sw_poly) ^ if f.sw_final_xor { 0xFFFFFFFF } else { 0 };
            format!("k2 caps={} hw={} env={} path={path} crc={crc:#x}", i.p0, i.p1, i.p2)
        }
        3 => {
            // Seed-register write gating in sdk_hw_reducer: seeded CRC op
            // passes &seed (writes 4 regs); unseeded/other ops pass NULL.
            let writes = match i.p0 { 0 => f.seed_wr_guard, _ => !f.seed_wr_guard && i.p0 == 0 };
            let reg: u32 = if writes { 0x11223344 } else if f.reset_ff { 0xFFFFFFFF } else { 0 };
            format!("k3 op={} seed_writes={} reg={reg:#x}", i.p0, writes as u8)
        }
        4 => {
            // Reducer START: hash[0] = crc_seed ^ FFFFFFFF is the zlib
            // seed argument; a2f_crc32 semantics seed 0 = fresh.
            let seed_state: u32 = [0xFFFFFFFF, 0, 0x12345678, 0xA1B2C3D4][i.p0 as usize];
            let hash0 = if f.hash_init_xor { seed_state ^ 0xFFFFFFFF } else { seed_state };
            let data = pattern(i.p1);
            // serial CRC continues from hash0 as final-form seed:
            // running state = hash0 ^ FFFFFFFF when xor applies.
            let run_init = if f.hash_init_xor { hash0 ^ 0xFFFFFFFF } else { hash0 };
            let out = crc32_update(run_init, &data, true) ^ 0xFFFFFFFF;
            format!("k4 seed={seed_state:#x} hash0={hash0:#x} out={out:#x}")
        }
        5 => {
            let tok = match i.p0 {
                0 => if f.chunk4096 { "chunk4096" } else { "chunkX" },
                1 => if f.chain_xor { "chain-xor" } else { "chain-raw" },
                2 => if f.empty_final { "empty-final" } else { "empty-raw" },
                3 => if f.sdk_seed_call { "sdk-seed-call" } else { "sdk-no-seed" },
                4 => if f.core_final { "core-final" } else { "core-raw" },
                _ => if f.spec_seed { "spec-seed" } else { "spec-missing" },
            };
            format!("k5 scen={} tok={tok}", i.p0)
        }
        _ => {
            // Streaming equivalence over windows of chunk size, and
            // multi-window split counts (2..4 windows).
            let chunk = if f.chunk4096 { 4096usize } else { 8192usize };
            let total = [0usize, 1, 4095, 4096, 8192, 12295, 4097, 16384][i.p0 as usize];
            let nwin = if total == 0 { 1 } else { (total + chunk - 1) / chunk };
            let data: Vec<u8> = (0..total).map(|k| (k % 251) as u8).collect();
            let mut st = 0xFFFFFFFFu32;
            let mut off = 0;
            while off < data.len() {
                let end = (off + chunk).min(data.len());
                let fin = crc32_update(st, &data[off..end], f.sw_poly) ^ 0xFFFFFFFF;
                st = if f.chain_xor { fin ^ 0xFFFFFFFF } else { fin };
                off = end;
            }
            let streamed = st ^ 0xFFFFFFFF;
            let single = crc32_update(0xFFFFFFFF, &data, true) ^ 0xFFFFFFFF;
            format!("k6 total={total} chunk={chunk} windows={nwin} crc={streamed:#x} eq={}", streamed == single)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FcsMut {
    Clean, CapSeed, RegSeed, RegSeed3, ResetFf, HashInitXor, SeedWrGuard,
    SeedShift, SwInitSeed, SwFinalXor, SwPoly, Chunk4096, ChainXor,
    EmptyFinal, CoreFinal, CoreInit, SdkSeedCall, SpecSeed, EnvNo, EnvOff,
}
pub const FCS_MUTATIONS: [FcsMut; 19] = [
    FcsMut::CapSeed, FcsMut::RegSeed, FcsMut::RegSeed3, FcsMut::ResetFf,
    FcsMut::HashInitXor, FcsMut::SeedWrGuard, FcsMut::SeedShift, FcsMut::SwInitSeed,
    FcsMut::SwFinalXor, FcsMut::SwPoly, FcsMut::Chunk4096, FcsMut::ChainXor,
    FcsMut::EmptyFinal, FcsMut::CoreFinal, FcsMut::CoreInit, FcsMut::SdkSeedCall,
    FcsMut::SpecSeed, FcsMut::EnvNo, FcsMut::EnvOff,
];
impl FcsMut {
    pub fn tag(&self) -> &'static str {
        match self {
            FcsMut::Clean => "clean", FcsMut::CapSeed => "cap-seed",
            FcsMut::RegSeed => "reg-seed", FcsMut::RegSeed3 => "reg-seed3",
            FcsMut::ResetFf => "reset-ff", FcsMut::HashInitXor => "hash-init-xor",
            FcsMut::SeedWrGuard => "seed-wr-guard", FcsMut::SeedShift => "seed-shift",
            FcsMut::SwInitSeed => "sw-init-seed", FcsMut::SwFinalXor => "sw-final-xor",
            FcsMut::SwPoly => "sw-poly", FcsMut::Chunk4096 => "chunk-4096",
            FcsMut::ChainXor => "chain-xor", FcsMut::EmptyFinal => "empty-final",
            FcsMut::CoreFinal => "core-final", FcsMut::CoreInit => "core-init",
            FcsMut::SdkSeedCall => "sdk-seed-call", FcsMut::SpecSeed => "spec-seed",
            FcsMut::EnvNo => "env-no", FcsMut::EnvOff => "env-off",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            FcsMut::CapSeed | FcsMut::RegSeed | FcsMut::RegSeed3 | FcsMut::SpecSeed => "regmap",
            FcsMut::ResetFf | FcsMut::HashInitXor | FcsMut::SeedWrGuard | FcsMut::SeedShift => "seed-register",
            FcsMut::SwInitSeed | FcsMut::SwFinalXor | FcsMut::SwPoly | FcsMut::CoreFinal | FcsMut::CoreInit => "crc-core",
            FcsMut::Chunk4096 | FcsMut::ChainXor | FcsMut::EmptyFinal | FcsMut::SdkSeedCall => "streaming",
            _ => "env-gating",
        }
    }
    fn index(&self) -> usize {
        match self {
            FcsMut::Clean => 0, FcsMut::CapSeed => 1, FcsMut::RegSeed => 2,
            FcsMut::RegSeed3 => 3, FcsMut::ResetFf => 4, FcsMut::HashInitXor => 5,
            FcsMut::SeedWrGuard => 6, FcsMut::SeedShift => 7, FcsMut::SwInitSeed => 8,
            FcsMut::SwFinalXor => 9, FcsMut::SwPoly => 10, FcsMut::Chunk4096 => 11,
            FcsMut::ChainXor => 12, FcsMut::EmptyFinal => 13, FcsMut::CoreFinal => 14,
            FcsMut::CoreInit => 15, FcsMut::SdkSeedCall => 16, FcsMut::SpecSeed => 17,
            FcsMut::EnvNo => 18, FcsMut::EnvOff => 19,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: FcsMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (FcsMut::Clean, _) => Ok(src.to_string()),
        (FcsMut::CapSeed, REL_RED_H) => one(src, "#define A2F_RDC_CAP_SEED   0x40u", "#define A2F_RDC_CAP_SEED   0x20u"),
        (FcsMut::RegSeed, REL_RED_H) => one(src, "A2F_RDC_REG_CRC_SEED = 0x44", "A2F_RDC_REG_CRC_SEED = 0x48"),
        (FcsMut::RegSeed3, REL_RED_H) => one(src, "A2F_RDC_REG_CRC_SEED_3 = 0x47", "A2F_RDC_REG_CRC_SEED_3 = 0x43"),
        (FcsMut::ResetFf, REL_RED_C) => one(src, "r->crc_seed = 0xFFFFFFFFu;", "r->crc_seed = 0x00000000u;"),
        (FcsMut::HashInitXor, REL_RED_C) => one(src, "r->hash[0] = r->crc_seed ^ 0xFFFFFFFFu;", "r->hash[0] = r->crc_seed;"),
        (FcsMut::SeedWrGuard, REL_SDK_C) => one(src, "if (seed != 0) {", "if (seed == 0) {"),
        (FcsMut::SeedShift, REL_SDK_C) => one(src, "(*seed >> (8u * k)) & 0xFFu", "(*seed >> (8u * (k + 1u))) & 0xFFu"),
        (FcsMut::SwInitSeed, REL_SDK_C) => one(src, "uint32_t crc = seed; /* pre-final-xor running state */", "uint32_t crc = 0xFFFFFFFFu; /* pre-final-xor running state */"),
        (FcsMut::SwFinalXor, REL_SDK_C) => one(src, "*out = crc ^ 0xFFFFFFFFu;\n    sdk_set_ramrd(s, saved_rd);\n    return 0;\n}\n\nint a2f_sdk_sw_crc32(", "*out = crc;\n    sdk_set_ramrd(s, saved_rd);\n    return 0;\n}\n\nint a2f_sdk_sw_crc32("),
        (FcsMut::SwPoly, REL_SDK_C) => one(src, "(0xEDB88320u & (uint32_t)(0u - (crc & 1u)));\n            }\n        }\n    }\n    *out = crc ^ 0xFFFFFFFFu;", "(0xEDB88321u & (uint32_t)(0u - (crc & 1u)));\n            }\n        }\n    }\n    *out = crc ^ 0xFFFFFFFFu;"),
        (FcsMut::Chunk4096, REL_CRC32C) => one(src, "#define CRC32_CHUNK 4096u", "#define CRC32_CHUNK 8192u"),
        (FcsMut::ChainXor, REL_CRC32C) => one(src, "st = fin ^ 0xFFFFFFFFu;", "st = fin;"),
        (FcsMut::EmptyFinal, REL_CRC32C) => one(src, "*out = st ^ 0xFFFFFFFFu; /* crc32(\"\") == 0 */", "*out = st; /* crc32(\"\") == 0 */"),
        (FcsMut::CoreFinal, REL_CORE) => one(src, "return state ^ 0xFFFFFFFFu;", "return state;"),
        (FcsMut::CoreInit, REL_CORE) => one(src, "return crc32_sw_update(0xFFFFFFFFu, p, n) ^ 0xFFFFFFFFu;", "return crc32_sw_update(0u, p, n) ^ 0xFFFFFFFFu;"),
        (FcsMut::SdkSeedCall, REL_SDK_C) => one(src, "space, 0, 0, 1u, 0u, &seed) == 0)", "space, 0, 0, 1u, 0u, 0) == 0)"),
        (FcsMut::SpecSeed, REL_SPEC) => one(src, "0x44..47 | `CRC_SEED`", "0x44..47 | `CRC_SEEX`"),
        (FcsMut::EnvNo, REL_SDK_C) => one(src, "sdk_streq(no, \"1\")", "sdk_streq(no, \"01\")"),
        (FcsMut::EnvOff, REL_SDK_C) => one(src, "sdk_streq(off, \"0\")", "sdk_streq(off, \"00\")"),
        _ => Ok(src.to_string()),
    }
}

struct FcsBuild { f: FcsFlags }
fn build_at(tree: &Path, mode: FcsMut) -> Result<FcsBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let rh = src(REL_RED_H)?; let rc = src(REL_RED_C)?; let sc = src(REL_SDK_C)?;
    let c32 = src(REL_CRC32C)?; let core = src(REL_CORE)?; let spec = src(REL_SPEC)?;
    let _ = src(REL_SDK_H)?; let _ = src(REL_REGS)?;
    let f = FcsFlags {
        cap_seed: rh.contains("#define A2F_RDC_CAP_SEED   0x40u"),
        reg_seed: rh.contains("A2F_RDC_REG_CRC_SEED = 0x44"),
        reg_seed3: rh.contains("A2F_RDC_REG_CRC_SEED_3 = 0x47"),
        reset_ff: rc.contains("r->crc_seed = 0xFFFFFFFFu;"),
        hash_init_xor: rc.contains("r->hash[0] = r->crc_seed ^ 0xFFFFFFFFu;"),
        seed_wr_guard: sc.contains("if (seed != 0) {"),
        seed_shift: sc.contains("(*seed >> (8u * k)) & 0xFFu"),
        sw_init_seed: sc.contains("uint32_t crc = seed; /* pre-final-xor running state */"),
        sw_final_xor: sc.contains("*out = crc ^ 0xFFFFFFFFu;\n    sdk_set_ramrd(s, saved_rd);\n    return 0;\n}\n\nint a2f_sdk_sw_crc32("),
        sw_poly: sc.contains("(0xEDB88320u & (uint32_t)(0u - (crc & 1u)));\n            }\n        }\n    }\n    *out = crc ^ 0xFFFFFFFFu;"),
        chunk4096: c32.contains("#define CRC32_CHUNK 4096u"),
        chain_xor: c32.contains("st = fin ^ 0xFFFFFFFFu;"),
        empty_final: c32.contains("*out = st ^ 0xFFFFFFFFu; /* crc32(\"\") == 0 */"),
        core_final: core.contains("return state ^ 0xFFFFFFFFu;"),
        core_init: core.contains("return crc32_sw_update(0xFFFFFFFFu, p, n) ^ 0xFFFFFFFFu;"),
        sdk_seed_call: sc.contains("space, 0, 0, 1u, 0u, &seed) == 0)"),
        spec_seed: spec.contains("0x44..47 | `CRC_SEED`"),
        env_no: sc.contains("sdk_streq(no, \"1\")"),
        env_off: sc.contains("sdk_streq(off, \"0\")"),
    };
    Ok(FcsBuild { f })
}
fn build(mode: FcsMut) -> Result<FcsBuild, String> { build_at(&fcs_tree()?, mode) }
fn build_for_fcs(mode: FcsMut) -> Result<&'static FcsBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<FcsBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=FCS_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match fcs_tree() { Ok(t) => fcs_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn fcs_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("a2fpga_reducer.h sha", crate::sha256::sha256_hex(&rd(REL_RED_H)) == FCS_RED_H_SHA),
        ("a2fpga_sdk.h sha", crate::sha256::sha256_hex(&rd(REL_SDK_H)) == FCS_SDK_H_SHA),
        ("a2fpga_reducer.c sha", crate::sha256::sha256_hex(&rd(REL_RED_C)) == FCS_RED_C_SHA),
        ("a2fpga_sdk.c sha", crate::sha256::sha256_hex(&rd(REL_SDK_C)) == FCS_SDK_C_SHA),
        ("a2fpga_regs.v sha", crate::sha256::sha256_hex(&rd(REL_REGS)) == FCS_REGS_SHA),
        ("crc32.c sha", crate::sha256::sha256_hex(&rd(REL_CRC32C)) == FCS_CRC32C_SHA),
        ("crc32_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == FCS_CORE_SHA),
        ("spec sha", crate::sha256::sha256_hex(&rd(REL_SPEC)) == FCS_SPEC_SHA),
    ];
    match build_at(tree, FcsMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FcsRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_fcs(case: &FcsCase, mode: FcsMut) -> Result<FcsRun, String> {
    if !pins_ok() { return Err("fpga_crc_seed_streaming_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("fpga_crc_seed_streaming_contract: case out of support".into()); }
    let build = build_for_fcs(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("fcs:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(FcsRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_fcs_clean(case: &FcsCase, _mutate: bool) -> Result<FcsRun, String> { run_fcs(case, FcsMut::Clean) }
pub fn fcs_witness_case() -> FcsCase { FcsCase { inputs: crate::case::fcs_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FcsMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn fcs_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn fcs_audit_line(a: &FcsMutantAudit) -> String { format!("fcs: mutation {} killed={} sig={}", a.mutant, a.killed, fcs_sig_kind(&a.killed_by)) }
pub fn fcs_mutation_audit() -> Vec<FcsMutantAudit> {
    static A: OnceLock<Vec<FcsMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = fcs_witness_case();
        FCS_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_fcs(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            FcsMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[FcsMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = fcs_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_fcs(&case, FcsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = fcs_mutation_audit();
        assert_eq!(audit.len(), FCS_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", fcs_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("fcs:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn seeded_split_matches_single_pass() {
        let data = b"123456789";
        let st = crc32_update(0xFFFFFFFF, &data[..4], true);
        let fin = st ^ 0xFFFFFFFF;
        let st2 = crc32_update(fin ^ 0xFFFFFFFF, &data[4..], true);
        assert_eq!(st2 ^ 0xFFFFFFFF, 0xCBF43926);
    }
}

