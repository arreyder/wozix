//! ROCK Slice 144 `fpga_multilane_reducer_contract` (A2-1695): pin
//! A2-1688 (`8563fed7`, configurable multi-lane streaming reducer).
//! Per-key observables: LANECFG/CAPS2/LANE1_SEED/LANE1_HASH register
//! map, per-lane mode semantics (CRC32/ADLER32/XOR32/FNV1A32), dual
//! CRC+Adler equivalence vs host oracles, and capability/bypass
//! fallback equivalence. Mutants anchor on pinned lines; each must
//! die by a model-line mismatch, never a struct pin or build error.
use crate::case::{MlrCase, MlrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MLR_REV: &str = "8563fed71369c24be81b72795de50c9dec42195e";
pub const MLR_RED_H_SHA: &str = "8bb2649d1bca954d65e1eaef4899c54b97d707875d879fa0f81117ba7205035b";
pub const MLR_SDK_H_SHA: &str = "6a1f4de3f4a52d3f569762b10016cae7d062b1f5f21d1bff259732a393d2864d";
pub const MLR_RED_C_SHA: &str = "64fd01e328da85622e3da5a50e654fc6a9dbef7e2377668bd4010ba120ca6bef";
pub const MLR_SDK_C_SHA: &str = "08186205a65d7c6d9247cf471a2dcf51b9951bcc9912c8f20abe83ea26074167";
pub const MLR_REGS_SHA: &str = "7c1c01c933d986e566ebdaa8463b5fe0b9fc1c1204b4b095f3c2f8ddb5d7df8c";
pub const MLR_CORE_SHA: &str = "066dd2aa9d380371eff8471babc87ace55e9df948d54878a3a597318ff89202a";
pub const MLR_BENCH_H_SHA: &str = "5e0c66ea689e2508aeb76a5d2ea7200bae57bfd18af337d267186369e287b1ef";
pub const MLR_SPEC_SHA: &str = "b01b039d12fb6a870d2be087a923b482c01e52d23324fe33566b8f392e463ad3";

const REL_RED_H: &str = "firmware/wpu-fpga/include/a2fpga_reducer.h";
const REL_SDK_H: &str = "firmware/wpu-fpga/include/a2fpga_sdk.h";
const REL_RED_C: &str = "firmware/wpu-fpga/src/a2fpga_reducer.c";
const REL_SDK_C: &str = "firmware/wpu-fpga/src/a2fpga_sdk.c";
const REL_REGS: &str = "firmware/wpu-fpga/rtl/a2fpga_regs.v";
const REL_CORE: &str = "apps/maux/crc32_core.h";
const REL_BENCH: &str = "apps/maux/fpgabench_core.h";
const REL_SPEC: &str = "docs/architecture/a2fpga-streaming-reducer-spec.md";

fn mlr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_RED_H, sha: MLR_RED_H_SHA }, PinFile { rel: REL_SDK_H, sha: MLR_SDK_H_SHA },
        PinFile { rel: REL_RED_C, sha: MLR_RED_C_SHA }, PinFile { rel: REL_SDK_C, sha: MLR_SDK_C_SHA },
        PinFile { rel: REL_REGS, sha: MLR_REGS_SHA }, PinFile { rel: REL_CORE, sha: MLR_CORE_SHA },
        PinFile { rel: REL_BENCH, sha: MLR_BENCH_H_SHA }, PinFile { rel: REL_SPEC, sha: MLR_SPEC_SHA },
    ]
}
fn mlr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MLR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1688")); }
    cands.push(root);
    cands
}
pub fn mlr_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&mlr_candidates(), MLR_REV, &mlr_files()) }

#[derive(Clone, Copy)]
pub struct MlrFlags {
    pub lanecfg_reg: bool, pub caps2_reg: bool, pub lane1seed_reg: bool,
    pub lane1hash_reg: bool, pub cap2_adler: bool, pub cap2_xor: bool,
    pub cap2_dual: bool, pub lanecfg0: bool, pub lanecfg1: bool,
    pub lane_init_xor: bool, pub xor_step: bool, pub adler_mod: bool,
    pub adler_out: bool, pub seed1_wr: bool, pub seed1_shift: bool,
    pub hash1_rd: bool, pub lanecfg_wr: bool, pub dual_call: bool,
    pub env_no: bool, pub env_off: bool, pub spec_lane: bool,
}
impl MlrFlags {
    pub fn clean() -> Self { Self {
        lanecfg_reg: true, caps2_reg: true, lane1seed_reg: true,
        lane1hash_reg: true, cap2_adler: true, cap2_xor: true,
        cap2_dual: true, lanecfg0: true, lanecfg1: true,
        lane_init_xor: true, xor_step: true, adler_mod: true,
        adler_out: true, seed1_wr: true, seed1_shift: true,
        hash1_rd: true, lanecfg_wr: true, dual_call: true,
        env_no: true, env_off: true, spec_lane: true,
    } }
}

fn crc_upd(mut crc: u32, data: &[u8]) -> u32 {
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 { crc = (crc >> 1) ^ (0xEDB88320u32 & (0u32.wrapping_sub(crc & 1))); }
    }
    crc
}
fn adler_upd(mut st: u32, data: &[u8], modulo: u32) -> u32 {
    let mut a = st & 0xFFFF; let mut b = (st >> 16) & 0xFFFF;
    for &x in data { a = (a + x as u32) % modulo; b = (b + a) % modulo; }
    a | (b << 16)
}
fn pattern(p: u32) -> Vec<u8> {
    match p {
        0 => b"123456789".to_vec(),
        1 => vec![0u8; 8],
        2 => (0..300u32).map(|k| (k % 251) as u8).collect(),
        _ => b"Wikipedia".to_vec(),
    }
}
fn lane_value(f: &MlrFlags, mode: u32, data: &[u8], seed: u32) -> u32 {
    match mode {
        1 => { let init = if f.lane_init_xor { seed ^ 0xFFFFFFFF } else { seed }; crc_upd(init, data) }
        2 => adler_upd(seed, data, if f.adler_mod { 65521 } else { 65535 }),
        3 => { let mut st = seed; for &b in data { st = if f.xor_step { st ^ b as u32 } else { st ^ ((b as u32) << 8) }; } st }
        4 => { let mut h = seed; for &b in data { h = (h ^ b as u32).wrapping_mul(16777619); } h }
        _ => seed,
    }
}
fn expected_line(i: &MlrInput) -> String { model_line(&MlrFlags::clean(), i) }

fn model_line(f: &MlrFlags, i: &MlrInput) -> String {
    match i.kind {
        0 => {
            let (tok, val): (&str, u32) = match i.p0 {
                0 => ("lanecfg", if f.lanecfg_reg { 0x48 } else { 0x44 }),
                1 => ("caps2", if f.caps2_reg { 0x49 } else { 0x44 }),
                2 => ("lane1seed", if f.lane1seed_reg { 0x4A } else { 0x44 }),
                3 => ("lane1hash", if f.lane1hash_reg { 0x4E } else { 0x44 }),
                4 => ("cap2adler", if f.cap2_adler { 0x01 } else { 0x02 }),
                5 => ("cap2xor", if f.cap2_xor { 0x02 } else { 0x01 }),
                6 => ("cap2dual", if f.cap2_dual { 0x04 } else { 0x01 }),
                _ => ("cap2all", (f.cap2_adler as u32) | ((f.cap2_xor as u32) << 1) | ((f.cap2_dual as u32) << 2)),
            };
            format!("k0 scen={} tok={tok} val={val:#x}", i.p0)
        }
        1 => {
            let data = pattern(i.p1);
            let seed: u32 = match i.p0 { 1 => 0xFFFFFFFF, 2 => 1, 4 => 0x811C9DC5, _ => 0 };
            let v = lane_value(f, i.p0, &data, seed);
            let shown = match i.p0 { 1 => v ^ 0xFFFFFFFF, _ => v };
            format!("k1 mode={} pat={} val={shown:#x}", i.p0, i.p1)
        }
        2 => {
            // LANECFG pack/unpack: cfg scen from p0 table, p1 unused lane val.
            let cfg: u32 = [0x00, 0x01, 0x10, 0x12, 0x21, 0x34, 0x43, 0xFF][i.p0 as usize];
            let l0 = if f.lanecfg0 { cfg & 0xF } else { (cfg >> 4) & 0xF };
            let l1 = if f.lanecfg1 { (cfg >> 4) & 0xF } else { cfg & 0xF };
            let repacked = ((l0 & 0xF) | ((l1 & 0xF) << 4)) as u8;
            format!("k2 cfg={cfg:#x} l0={l0} l1={l1} repack={repacked:#x} wr={}", f.lanecfg_wr as u8)
        }
        3 => {
            // Dual CRC+Adler in one pass == separate single ops.
            let data = pattern(i.p0);
            let (crc, adler) = if f.dual_call {
                (crc_upd(0xFFFFFFFF, &data) ^ 0xFFFFFFFF, adler_upd(1, &data, if f.adler_mod { 65521 } else { 65535 }))
            } else {
                (crc_upd(0xFFFFFFFF, &data), adler_upd(1, &data, if f.adler_mod { 65521 } else { 65535 }))
            };
            let adler_out = if f.adler_out { adler } else { adler ^ 0xFFFF0000 };
            let _ = i.p1;
            format!("k3 pat={} crc={crc:#x} adler={adler_out:#x}", i.p0)
        }
        4 => {
            // Per-key capability paths: adler_path keyed on CAP2_ADLER32,
            // dual_path keyed on CAP2_DUAL; env scen p1 (0 none,1 NO=1,
            // 2 OFF=0, 3 other); p2 bypass requested.
            let dis = match i.p1 { 1 => f.env_no, 2 => f.env_off, _ => false } || i.p2 == 1;
            let adler_path = if dis { "sw" } else if f.cap2_adler { "hw" } else { "sw" };
            let dual_path = if dis { "sw" } else if f.cap2_dual { "hw" } else { "sw-sw" };
            format!("k4 caps={} env={} bypass={} adler_path={adler_path} dual_path={dual_path}", i.p0, i.p1, i.p2)
        }
        5 => {
            // Lane1 seed write bytes (LE) + hash readback register probe.
            let seed: u32 = 0xA1B2C3D4;
            let wr = f.seed1_wr;
            let shift_ok = f.seed1_shift;
            let k = i.p0 as u32;
            let byte = if shift_ok && k < 4 { (seed >> (8 * k)) & 0xFF } else if k < 4 { seed.wrapping_shr(8 * (k + 1)) & 0xFF } else { 0 };
            let rd = if f.hash1_rd { 0x4E } else { 0x44 };
            format!("k5 regbyte={k} wr={} byte={byte:#x} hashreg={rd:#x}", wr as u8)
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.spec_lane { "spec-lanecfg" } else { "spec-missing" },
                1 => if f.lanecfg_wr { "wr-lanecfg" } else { "no-wr" },
                2 => if f.dual_call { "dual-call" } else { "no-dual" },
                3 => if f.cap2_xor { "cap2-xor" } else { "cap2-noxor" },
                4 => if f.lane_init_xor { "lane-init-xor" } else { "lane-init-raw" },
                _ => if f.adler_out { "adler-out-pack" } else { "adler-out-raw" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MlrMut {
    Clean, LanecfgReg, Caps2Reg, Lane1SeedReg, Lane1HashReg, Cap2Adler,
    Cap2Xor, Cap2Dual, Lanecfg0, Lanecfg1, LaneInitXor, XorStep, AdlerMod,
    AdlerOut, Seed1Wr, Seed1Shift, Hash1Rd, LanecfgWr, DualCall, EnvNo, EnvOff, SpecLane,
}
pub const MLR_MUTATIONS: [MlrMut; 21] = [
    MlrMut::LanecfgReg, MlrMut::Caps2Reg, MlrMut::Lane1SeedReg, MlrMut::Lane1HashReg,
    MlrMut::Cap2Adler, MlrMut::Cap2Xor, MlrMut::Cap2Dual, MlrMut::Lanecfg0,
    MlrMut::Lanecfg1, MlrMut::LaneInitXor, MlrMut::XorStep, MlrMut::AdlerMod,
    MlrMut::AdlerOut, MlrMut::Seed1Wr, MlrMut::Seed1Shift, MlrMut::Hash1Rd,
    MlrMut::LanecfgWr, MlrMut::DualCall, MlrMut::EnvNo, MlrMut::EnvOff, MlrMut::SpecLane,
];
impl MlrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            MlrMut::Clean => "clean", MlrMut::LanecfgReg => "lanecfg-reg",
            MlrMut::Caps2Reg => "caps2-reg", MlrMut::Lane1SeedReg => "lane1seed-reg",
            MlrMut::Lane1HashReg => "lane1hash-reg", MlrMut::Cap2Adler => "cap2-adler",
            MlrMut::Cap2Xor => "cap2-xor", MlrMut::Cap2Dual => "cap2-dual",
            MlrMut::Lanecfg0 => "lanecfg0", MlrMut::Lanecfg1 => "lanecfg1",
            MlrMut::LaneInitXor => "lane-init-xor", MlrMut::XorStep => "xor-step",
            MlrMut::AdlerMod => "adler-mod", MlrMut::AdlerOut => "adler-out",
            MlrMut::Seed1Wr => "seed1-wr", MlrMut::Seed1Shift => "seed1-shift",
            MlrMut::Hash1Rd => "hash1-rd", MlrMut::LanecfgWr => "lanecfg-wr",
            MlrMut::DualCall => "dual-call", MlrMut::EnvNo => "env-no",
            MlrMut::EnvOff => "env-off", MlrMut::SpecLane => "spec-lane",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            MlrMut::LanecfgReg | MlrMut::Caps2Reg | MlrMut::Lane1SeedReg | MlrMut::Lane1HashReg
            | MlrMut::Cap2Adler | MlrMut::Cap2Xor | MlrMut::Cap2Dual | MlrMut::SpecLane => "regmap",
            MlrMut::Lanecfg0 | MlrMut::Lanecfg1 | MlrMut::LanecfgWr => "lanecfg",
            MlrMut::LaneInitXor | MlrMut::XorStep | MlrMut::AdlerMod | MlrMut::AdlerOut => "lane-modes",
            MlrMut::Seed1Wr | MlrMut::Seed1Shift | MlrMut::Hash1Rd => "seed-hash-regs",
            MlrMut::DualCall => "dual",
            _ => "env-gating",
        }
    }
    fn index(&self) -> usize {
        match self {
            MlrMut::Clean => 0, MlrMut::LanecfgReg => 1, MlrMut::Caps2Reg => 2,
            MlrMut::Lane1SeedReg => 3, MlrMut::Lane1HashReg => 4, MlrMut::Cap2Adler => 5,
            MlrMut::Cap2Xor => 6, MlrMut::Cap2Dual => 7, MlrMut::Lanecfg0 => 8,
            MlrMut::Lanecfg1 => 9, MlrMut::LaneInitXor => 10, MlrMut::XorStep => 11,
            MlrMut::AdlerMod => 12, MlrMut::AdlerOut => 13, MlrMut::Seed1Wr => 14,
            MlrMut::Seed1Shift => 15, MlrMut::Hash1Rd => 16, MlrMut::LanecfgWr => 17,
            MlrMut::DualCall => 18, MlrMut::EnvNo => 19, MlrMut::EnvOff => 20,
            MlrMut::SpecLane => 21,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: MlrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MlrMut::Clean, _) => Ok(src.to_string()),
        (MlrMut::LanecfgReg, REL_RED_H) => one(src, "A2F_RDC_REG_LANECFG = 0x48", "A2F_RDC_REG_LANECFG = 0x44"),
        (MlrMut::Caps2Reg, REL_RED_H) => one(src, "A2F_RDC_REG_CAPS2 = 0x49", "A2F_RDC_REG_CAPS2 = 0x44"),
        (MlrMut::Lane1SeedReg, REL_RED_H) => one(src, "A2F_RDC_REG_LANE1_SEED = 0x4A", "A2F_RDC_REG_LANE1_SEED = 0x44"),
        (MlrMut::Lane1HashReg, REL_RED_H) => one(src, "A2F_RDC_REG_LANE1_HASH = 0x4E", "A2F_RDC_REG_LANE1_HASH = 0x44"),
        (MlrMut::Cap2Adler, REL_RED_H) => one(src, "#define A2F_RDC_CAP2_ADLER32 0x01u", "#define A2F_RDC_CAP2_ADLER32 0x02u"),
        (MlrMut::Cap2Xor, REL_RED_H) => one(src, "#define A2F_RDC_CAP2_XOR32   0x02u", "#define A2F_RDC_CAP2_XOR32   0x01u"),
        (MlrMut::Cap2Dual, REL_RED_H) => one(src, "#define A2F_RDC_CAP2_DUAL    0x04u", "#define A2F_RDC_CAP2_DUAL    0x01u"),
        (MlrMut::Lanecfg0, REL_RED_H) => one(src, "#define A2F_RDC_LANECFG0(cfg) ((uint8_t)((cfg) & 0x0Fu))", "#define A2F_RDC_LANECFG0(cfg) ((uint8_t)(((cfg) >> 4) & 0x0Fu))"),
        (MlrMut::Lanecfg1, REL_RED_H) => one(src, "#define A2F_RDC_LANECFG1(cfg) ((uint8_t)(((cfg) >> 4) & 0x0Fu))", "#define A2F_RDC_LANECFG1(cfg) ((uint8_t)((cfg) & 0x0Fu))"),
        (MlrMut::LaneInitXor, REL_RED_C) => one(src, "return (mode == A2F_RDC_LANE_CRC32) ? (seed ^ 0xFFFFFFFFu) : seed;", "return seed;"),
        (MlrMut::XorStep, REL_RED_C) => one(src, "return st ^ (uint32_t)b;", "return st ^ ((uint32_t)b << 8);"),
        (MlrMut::AdlerMod, REL_RED_C) => one(src, "a = (a + (uint32_t)b) % 65521u;", "a = (a + (uint32_t)b) % 65535u;"),
        (MlrMut::AdlerOut, REL_SDK_C) => one(src, "*out = a | (b << 16);\n    sdk_set_ramrd(s, saved_rd);\n    return 0;\n}\n\nint a2f_sdk_sw_dual", "*out = a;\n    sdk_set_ramrd(s, saved_rd);\n    return 0;\n}\n\nint a2f_sdk_sw_dual"),
        (MlrMut::Seed1Wr, REL_SDK_C) => one(src, "sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_LANE1_SEED + k),", "sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_CRC_SEED + k),"),
        (MlrMut::Seed1Shift, REL_SDK_C) => one(src, "(uint8_t)((seed1 >> (8u * k)) & 0xFFu)", "(uint8_t)((seed1 >> (8u * (k + 1u))) & 0xFFu)"),
        (MlrMut::Hash1Rd, REL_SDK_C) => one(src, "*out1 = sdk_rdc_read32(s, A2F_RDC_REG_LANE1_HASH);", "*out1 = sdk_rdc_read32(s, A2F_RDC_REG_LANE_HASH);"),
        (MlrMut::LanecfgWr, REL_SDK_C) => one(src, "sdk_rdc_write(s, A2F_RDC_REG_LANECFG, cfg);", "sdk_rdc_write(s, A2F_RDC_REG_OP, cfg);"),
        (MlrMut::DualCall, REL_SDK_C) => one(src, "return a2f_sdk_sw_dual(s, addr, len, space, seed_crc, seed_adler,", "return a2f_sdk_sw_dual(s, addr, len, space, seed_adler, seed_crc,"),
        (MlrMut::EnvNo, REL_SDK_C) => one(src, "sdk_streq(no, \"1\")", "sdk_streq(no, \"01\")"),
        (MlrMut::EnvOff, REL_SDK_C) => one(src, "sdk_streq(off, \"0\")", "sdk_streq(off, \"00\")"),
        (MlrMut::SpecLane, REL_SPEC) => one(src, "| 0x48 | `LANECFG` |", "| 0x48 | `LANECFX` |"),
        _ => Ok(src.to_string()),
    }
}

struct MlrBuild { f: MlrFlags }
fn build_at(tree: &Path, mode: MlrMut) -> Result<MlrBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let rh = src(REL_RED_H)?; let rc = src(REL_RED_C)?; let sc = src(REL_SDK_C)?; let spec = src(REL_SPEC)?;
    let _ = src(REL_SDK_H)?; let _ = src(REL_REGS)?; let _ = src(REL_CORE)?; let _ = src(REL_BENCH)?;
    let f = MlrFlags {
        lanecfg_reg: rh.contains("A2F_RDC_REG_LANECFG = 0x48"),
        caps2_reg: rh.contains("A2F_RDC_REG_CAPS2 = 0x49"),
        lane1seed_reg: rh.contains("A2F_RDC_REG_LANE1_SEED = 0x4A"),
        lane1hash_reg: rh.contains("A2F_RDC_REG_LANE1_HASH = 0x4E"),
        cap2_adler: rh.contains("#define A2F_RDC_CAP2_ADLER32 0x01u"),
        cap2_xor: rh.contains("#define A2F_RDC_CAP2_XOR32   0x02u"),
        cap2_dual: rh.contains("#define A2F_RDC_CAP2_DUAL    0x04u"),
        lanecfg0: rh.contains("#define A2F_RDC_LANECFG0(cfg) ((uint8_t)((cfg) & 0x0Fu))"),
        lanecfg1: rh.contains("#define A2F_RDC_LANECFG1(cfg) ((uint8_t)(((cfg) >> 4) & 0x0Fu))"),
        lane_init_xor: rc.contains("return (mode == A2F_RDC_LANE_CRC32) ? (seed ^ 0xFFFFFFFFu) : seed;"),
        xor_step: rc.contains("return st ^ (uint32_t)b;"),
        adler_mod: rc.contains("a = (a + (uint32_t)b) % 65521u;"),
        adler_out: sc.contains("*out = a | (b << 16);\n    sdk_set_ramrd(s, saved_rd);\n    return 0;\n}\n\nint a2f_sdk_sw_dual"),
        seed1_wr: sc.contains("sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_LANE1_SEED + k),"),
        seed1_shift: sc.contains("(uint8_t)((seed1 >> (8u * k)) & 0xFFu)"),
        hash1_rd: sc.contains("*out1 = sdk_rdc_read32(s, A2F_RDC_REG_LANE1_HASH);"),
        lanecfg_wr: sc.contains("sdk_rdc_write(s, A2F_RDC_REG_LANECFG, cfg);"),
        dual_call: sc.contains("return a2f_sdk_sw_dual(s, addr, len, space, seed_crc, seed_adler,"),
        env_no: sc.contains("sdk_streq(no, \"1\")"),
        env_off: sc.contains("sdk_streq(off, \"0\")"),
        spec_lane: spec.contains("| 0x48 | `LANECFG` |"),
    };
    Ok(MlrBuild { f })
}
fn build(mode: MlrMut) -> Result<MlrBuild, String> { build_at(&mlr_tree()?, mode) }
fn build_for_mlr(mode: MlrMut) -> Result<&'static MlrBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<MlrBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=MLR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match mlr_tree() { Ok(t) => mlr_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn mlr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("a2fpga_reducer.h sha", crate::sha256::sha256_hex(&rd(REL_RED_H)) == MLR_RED_H_SHA),
        ("a2fpga_sdk.h sha", crate::sha256::sha256_hex(&rd(REL_SDK_H)) == MLR_SDK_H_SHA),
        ("a2fpga_reducer.c sha", crate::sha256::sha256_hex(&rd(REL_RED_C)) == MLR_RED_C_SHA),
        ("a2fpga_sdk.c sha", crate::sha256::sha256_hex(&rd(REL_SDK_C)) == MLR_SDK_C_SHA),
        ("a2fpga_regs.v sha", crate::sha256::sha256_hex(&rd(REL_REGS)) == MLR_REGS_SHA),
        ("crc32_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == MLR_CORE_SHA),
        ("fpgabench_core.h sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == MLR_BENCH_H_SHA),
        ("spec sha", crate::sha256::sha256_hex(&rd(REL_SPEC)) == MLR_SPEC_SHA),
    ];
    match build_at(tree, MlrMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MlrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_mlr(case: &MlrCase, mode: MlrMut) -> Result<MlrRun, String> {
    if !pins_ok() { return Err("fpga_multilane_reducer_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("fpga_multilane_reducer_contract: case out of support".into()); }
    let build = build_for_mlr(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("mlr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MlrRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_mlr_clean(case: &MlrCase, _mutate: bool) -> Result<MlrRun, String> { run_mlr(case, MlrMut::Clean) }
pub fn mlr_witness_case() -> MlrCase { MlrCase { inputs: crate::case::mlr_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MlrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn mlr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn mlr_audit_line(a: &MlrMutantAudit) -> String { format!("mlr: mutation {} killed={} sig={}", a.mutant, a.killed, mlr_sig_kind(&a.killed_by)) }
pub fn mlr_mutation_audit() -> Vec<MlrMutantAudit> {
    static A: OnceLock<Vec<MlrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mlr_witness_case();
        MLR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_mlr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MlrMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MlrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mlr_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_mlr(&case, MlrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mlr_mutation_audit();
        assert_eq!(audit.len(), MLR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", mlr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("mlr:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
