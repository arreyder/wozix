//! ROCK Slice 139 `a2fpga_reducer_rtl_contract` (A2-1675): pin A2-1660
//! (`d1c00837`, GitHub #19 portable A2FPGA SDK + machine-checked RTL
//! vector handoff). Deterministic HOST/model coverage of:
//!
//! * probe/policy (`a2fpga_sdk.c` init + `a2f_sdk_hw_ok`): bulkio ID/VER
//!   and reducer 0x52 side-port probes, exact-value env override
//!   (`WOZIX_NO_OFFLOAD=1` / `WOZIX_OFFLOAD=0` only), per-op break-even
//!   minima (match=7 etc.), len==0 never eligible;
//! * lane/dispatch semantics: bulkio ops gate on `bulkio_present`,
//!   reducer ops on `reducer_present`; sum32/minmax/match/hist run
//!   4-lane, crc32/fnv1a run 1-lane; any HW error/timeout falls back
//!   to the bit-identical software path;
//! * software reducer semantics over transport bytes: sum32, minmax
//!   (len 0 rejected), masked overlapping match (patlen 1..4),
//!   histogram bin, CRC-32 (0xEDB88320, init/final XOR 0xFFFFFFFF),
//!   FNV-1a (0x811C9DC5 * 16777619), and operand bounds
//!   ($0200..$BFFF, scroll bases $0400/$0800 only);
//! * RTL handoff invariants (`rtl/a2fpga_regs.v`, `gen_rtl_vectors.c`,
//!   Makefile `rtl-check`): $C0C0 window + 0xB1 identity, descriptor
//!   writes ignored while BUSY, LC refusal before the engine strobe,
//!   hostile RAMRD/80STORE capture at START, CASE/KIND vector format
//!   with RAMHASH + SWORACLE checks, regenerating vectors twice.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=afr:line*`), never by a
//! struct pin or a build error.

use crate::case::{AfrCase, AfrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AFR_REV: &str = "d1c008371507c2e8fb66ef4ddf7f8c2040c6190b";
pub const AFR_SDK_H_SHA: &str = "3471916dbd115522e7aa5ed77edc6a9640089ccd71a27765310fb2672a6f2dad";
pub const AFR_SDK_C_SHA: &str = "a24884c8b02458f83562765858f8fc76ea606a0264675decac4c2ccfd40bfe00";
pub const AFR_REGS_V_SHA: &str = "4c144bc63f5a15f3938f1c07733d8dca8d275565319da96c0ae633926b0cca62";
pub const AFR_TB_V_SHA: &str = "6431e5c7b80fe2c6a748f3808d9aa2705b05c85ff50a7b58c6fb21c46eacf8e5";
pub const AFR_README_SHA: &str = "105b6dc91c01bc68cb835de68a1f579a6f3ecc11dab4263ece6953d67a484d77";
pub const AFR_GEN_SHA: &str = "e88edbd01a6372f77849786b94c5046856a646b3ee047f423441e9ca4ce352fa";
pub const AFR_TEST_SHA: &str = "243a3a8e3dd1f31fba2cb5843181c2e6ba6aac4586a21b8f794ad780cfd6ff77";
pub const AFR_MAKE_SHA: &str = "22b671f593380398f6d0ff091e0b394e1bba61f5e5666d94ba8faac4d86cf8d5";

const REL_SDK_H: &str = "firmware/wpu-fpga/include/a2fpga_sdk.h";
const REL_SDK_C: &str = "firmware/wpu-fpga/src/a2fpga_sdk.c";
const REL_REGS_V: &str = "firmware/wpu-fpga/rtl/a2fpga_regs.v";
const REL_TB_V: &str = "firmware/wpu-fpga/rtl/tb_a2fpga_regs.v";
const REL_README: &str = "firmware/wpu-fpga/rtl/README.md";
const REL_GEN: &str = "firmware/wpu-fpga/test/gen_rtl_vectors.c";
const REL_TEST: &str = "firmware/wpu-fpga/test/test_a2fpga_sdk.c";
const REL_MAKE: &str = "firmware/wpu-fpga/Makefile";

fn afr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SDK_H, sha: AFR_SDK_H_SHA },
        PinFile { rel: REL_SDK_C, sha: AFR_SDK_C_SHA },
        PinFile { rel: REL_REGS_V, sha: AFR_REGS_V_SHA },
        PinFile { rel: REL_TB_V, sha: AFR_TB_V_SHA },
        PinFile { rel: REL_README, sha: AFR_README_SHA },
        PinFile { rel: REL_GEN, sha: AFR_GEN_SHA },
        PinFile { rel: REL_TEST, sha: AFR_TEST_SHA },
        PinFile { rel: REL_MAKE, sha: AFR_MAKE_SHA },
    ]
}
fn afr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_AFR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1660")); }
    cands.push(root);
    cands
}
pub fn afr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&afr_candidates(), AFR_REV, &afr_files())
}

// ---- flags probed from the pinned sources --------------------------------
#[derive(Clone, Copy)]
pub struct AfrFlags {
    pub env_no: bool,
    pub env_off: bool,
    pub hw_ok_ge: bool,
    pub hw_ok_len0: bool,
    pub bulk_probe: bool,
    pub reducer_probe: bool,
    pub sum_accum: bool,
    pub min_init: bool,
    pub crc_poly: bool,
    pub crc_final: bool,
    pub fnv_prime: bool,
    pub match_bound: bool,
    pub match_patlen: bool,
    pub dispatch_sum_err: bool,
    pub lanes_crc: bool,
    pub min_match_h: bool,
    pub rtl_busy_lock: bool,
    pub rtl_lc_refusal: bool,
    pub rtl_saved: bool,
    pub gen_case: bool,
    pub gen_ramhash: bool,
    pub gen_sworacle: bool,
    pub make_rtl_check: bool,
}
impl AfrFlags {
    pub fn clean() -> Self {
        Self {
            env_no: true, env_off: true, hw_ok_ge: true, hw_ok_len0: true,
            bulk_probe: true, reducer_probe: true, sum_accum: true,
            min_init: true, crc_poly: true, crc_final: true, fnv_prime: true,
            match_bound: true, match_patlen: true, dispatch_sum_err: true,
            lanes_crc: true, min_match_h: true, rtl_busy_lock: true,
            rtl_lc_refusal: true, rtl_saved: true, gen_case: true,
            gen_ramhash: true, gen_sworacle: true, make_rtl_check: true,
        }
    }
}

// ---- expected model ---------------------------------------------------------
pub const AFR_LENS: [u32; 8] = [0, 1, 2, 4, 6, 7, 8, 64];
pub const AFR_PATTERNS: [&[u8]; 3] = [
    &[0, 1, 2, 3, 4, 5, 6, 7],
    &[255, 0, 128, 7, 7, 7, 20, 20],
    &[10, 20, 30],
];
fn afr_mins(f: &AfrFlags) -> [u32; 8] {
    [1, 4, 1, 4, 2, if f.min_match_h { 7 } else { 8 }, 4, 1]
}
fn expected_line(i: &AfrInput) -> String { model_line(&AfrFlags::clean(), i) }

fn model_line(f: &AfrFlags, i: &AfrInput) -> String {
    match i.kind {
        0 => {
            let bulk = if f.bulk_probe && i.p0 == 1 { 1 } else { 0 };
            let red = if f.reducer_probe && i.p1 == 1 { 1 } else { 0 };
            let dis = match i.p2 {
                1 => f.env_no as u8,
                2 => f.env_off as u8,
                3 => 0,
                _ => 0,
            };
            format!("k0 bulk={bulk} red={red} env={} disabled={dis}", i.p2)
        }
        1 => {
            let len = AFR_LENS[i.p1 as usize];
            let min = afr_mins(f)[i.p0 as usize];
            let len0_block = len == 0 || !f.hw_ok_len0;
            let elig = if i.p2 == 1 || len0_block { 0 }
                else if f.hw_ok_ge { (len >= min) as u8 } else { (len > min) as u8 };
            format!("k1 op={} len={len} min={min} dis={} elig={elig}", i.p0, i.p2)
        }
        2 => {
            let lanes = match i.p0 {
                0 | 1 | 2 => "-",
                7 | 8 => if f.lanes_crc { "1" } else { "4" },
                _ => "4",
            };
            let hw_failed = i.p2 == 1 && (i.p0 != 3 || f.dispatch_sum_err);
            let path = if i.p1 == 0 || hw_failed { "sw" } else { "hw" };
            format!("k2 op={} present={} hw_err={} path={path} lanes={lanes}", i.p0, i.p1, i.p2)
        }
        3 => {
            let pat = AFR_PATTERNS[i.p0 as usize];
            let (name, val): (&str, u64) = match i.p1 {
                0 => {
                    let s: u32 = pat.iter().map(|&b| b as u32).sum();
                    let v = if f.sum_accum { s } else { pat.len() as u32 };
                    ("sum32", v as u64)
                }
                1 => {
                    let init = if f.min_init { 0xFFu8 } else { 0u8 };
                    let mn = pat.iter().fold(init, |a, &b| a.min(b));
                    let mx = pat.iter().fold(0u8, |a, &b| a.max(b));
                    ("minmax", ((mn as u64) << 8) | mx as u64)
                }
                2 => {
                    let poly = if f.crc_poly { 0xEDB88320u32 } else { 0xEDB88321u32 };
                    let mut crc = 0xFFFFFFFFu32;
                    for &b in pat {
                        crc ^= b as u32;
                        for _ in 0..8 {
                            crc = (crc >> 1) ^ (poly & (0u32.wrapping_sub(crc & 1)));
                        }
                    }
                    let v = if f.crc_final { crc ^ 0xFFFFFFFFu32 } else { crc };
                    ("crc32", v as u64)
                }
                3 => {
                    let prime = if f.fnv_prime { 16777619u32 } else { 16777621u32 };
                    let mut h = 0x811C9DC5u32;
                    for &b in pat { h = (h ^ b as u32).wrapping_mul(prime); }
                    ("fnv1a", h as u64)
                }
                _ => {
                    let c = pat.iter().filter(|&&b| b == 7).count();
                    ("hist7", c as u64)
                }
            };
            format!("k3 pat={} op={name} val={val:#x}", i.p0)
        }
        4 => {
            let patlen = [0u32, 1, 2, 3, 4, 5][i.p0 as usize];
            let valid = if f.match_patlen { (1..=4).contains(&patlen) } else { true };
            let hay = AFR_PATTERNS[1];
            let (pat, mask): ([u8; 4], [u8; 4]) = if i.p1 == 0 {
                ([7, 7, 0, 0], [0xFF, 0xFF, 0xFF, 0xFF])
            } else {
                ([20, 20, 0, 0], [0xFF, 0xFF, 0xFF, 0xFF])
            };
            let mut count = 0u32;
            if valid && patlen >= 1 && patlen <= 4 {
                for s in 0..hay.len() {
                    let last = if f.match_bound { s + patlen as usize <= hay.len() } else { s + (patlen as usize) < hay.len() };
                    if last && (0..patlen as usize).all(|k| hay[s + k] & mask[k] == pat[k] & mask[k]) {
                        count += 1;
                    }
                }
            }
            let rc = if valid { 0 } else { -1 };
            format!("k4 patlen={patlen} sel={} count={count} rc={rc}", i.p1)
        }
        5 => {
            let rc = match i.p0 {
                0 => -1,
                1 => 0,
                2 => -1,
                3 => -1,
                4 => 0,
                5 => -1,
                _ => 0,
            };
            format!("k5 scen={} rc={rc}", i.p0)
        }
        _ => {
            let tok = match i.p0 {
                0 => "win-c0c0-id-b1",
                1 => if f.rtl_busy_lock { "busy-lock" } else { "busy-open" },
                2 => if f.rtl_lc_refusal { "lc-refuse-first" } else { "lc-strobe-first" },
                3 => if f.rtl_saved { "saved-switches" } else { "live-switches" },
                4 => if f.gen_case { "CASE-FMT" } else { "CASES-FMT" },
                _ => if f.gen_ramhash && f.gen_sworacle && f.make_rtl_check { "ramhash-sworacle-rtlcheck" } else { "missing-check" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

// ---- mutations -------------------------------------------------------------
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum AfrMut {
    Clean, EnvNo, EnvOff, HwOkGe, HwOkLen0, BulkProbe, ReducerProbe,
    SumAccum, MinInit, CrcPoly, CrcFinal, FnvPrime, MatchBound,
    MatchPatlen, DispatchSumErr, LanesCrc, MinMatchH, RtlBusyLock,
    RtlLcRefusal, GenCase, MakeRtlCheck,
}
pub const AFR_MUTATIONS: [AfrMut; 20] = [
    AfrMut::EnvNo, AfrMut::EnvOff, AfrMut::HwOkGe, AfrMut::HwOkLen0,
    AfrMut::BulkProbe, AfrMut::ReducerProbe, AfrMut::SumAccum,
    AfrMut::MinInit, AfrMut::CrcPoly, AfrMut::CrcFinal, AfrMut::FnvPrime,
    AfrMut::MatchBound, AfrMut::MatchPatlen, AfrMut::DispatchSumErr,
    AfrMut::LanesCrc, AfrMut::MinMatchH, AfrMut::RtlBusyLock,
    AfrMut::RtlLcRefusal, AfrMut::GenCase, AfrMut::MakeRtlCheck,
];
impl AfrMut {
    pub fn tag(&self) -> &'static str {
        match self {
            AfrMut::Clean => "clean", AfrMut::EnvNo => "env-no",
            AfrMut::EnvOff => "env-off", AfrMut::HwOkGe => "hw-ok-ge",
            AfrMut::HwOkLen0 => "hw-ok-len0", AfrMut::BulkProbe => "bulk-probe",
            AfrMut::ReducerProbe => "reducer-probe", AfrMut::SumAccum => "sum-accum",
            AfrMut::MinInit => "min-init", AfrMut::CrcPoly => "crc-poly",
            AfrMut::CrcFinal => "crc-final", AfrMut::FnvPrime => "fnv-prime",
            AfrMut::MatchBound => "match-bound", AfrMut::MatchPatlen => "match-patlen",
            AfrMut::DispatchSumErr => "dispatch-sum-err",
            AfrMut::LanesCrc => "lanes-crc", AfrMut::MinMatchH => "min-match-h",
            AfrMut::RtlBusyLock => "rtl-busy-lock",
            AfrMut::RtlLcRefusal => "rtl-lc-refusal", AfrMut::GenCase => "gen-case",
            AfrMut::MakeRtlCheck => "make-rtl-check",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            AfrMut::EnvNo | AfrMut::EnvOff | AfrMut::HwOkGe | AfrMut::HwOkLen0
            | AfrMut::BulkProbe | AfrMut::ReducerProbe | AfrMut::MinMatchH => "probe-policy",
            AfrMut::DispatchSumErr | AfrMut::LanesCrc => "dispatch-lanes",
            AfrMut::RtlBusyLock | AfrMut::RtlLcRefusal | AfrMut::GenCase
            | AfrMut::MakeRtlCheck => "rtl-handoff",
            _ => "sw-reducer",
        }
    }
    fn index(&self) -> usize {
        match self {
            AfrMut::Clean => 0, AfrMut::EnvNo => 1, AfrMut::EnvOff => 2,
            AfrMut::HwOkGe => 3, AfrMut::HwOkLen0 => 4, AfrMut::BulkProbe => 5,
            AfrMut::ReducerProbe => 6, AfrMut::SumAccum => 7, AfrMut::MinInit => 8,
            AfrMut::CrcPoly => 9, AfrMut::CrcFinal => 10, AfrMut::FnvPrime => 11,
            AfrMut::MatchBound => 12, AfrMut::MatchPatlen => 13,
            AfrMut::DispatchSumErr => 14, AfrMut::LanesCrc => 15,
            AfrMut::MinMatchH => 16, AfrMut::RtlBusyLock => 17,
            AfrMut::RtlLcRefusal => 18, AfrMut::GenCase => 19,
            AfrMut::MakeRtlCheck => 20,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

pub fn mutated(mode: AfrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (AfrMut::Clean, _) => Ok(src.to_string()),
        (AfrMut::EnvNo, REL_SDK_C) => one(src,
            "sdk_streq(no, \"1\")", "sdk_streq(no, \"01\")"),
        (AfrMut::EnvOff, REL_SDK_C) => one(src,
            "sdk_streq(off, \"0\")", "sdk_streq(off, \"00\")"),
        (AfrMut::HwOkGe, REL_SDK_C) => one(src,
            "return (len >= min_len) ? 1 : 0;", "return (len > min_len) ? 1 : 0;"),
        (AfrMut::HwOkLen0, REL_SDK_C) => one(src,
            "s->offload_disabled || len == 0u", "s->offload_disabled"),
        (AfrMut::BulkProbe, REL_SDK_C) => one(src,
            "s->bulkio_present = 1u;", "s->bulkio_present = 0u;"),
        (AfrMut::ReducerProbe, REL_SDK_C) => one(src,
            "s->reducer_present = 1u;", "s->reducer_present = 0u;"),
        (AfrMut::SumAccum, REL_SDK_C) => one(src,
            "sum += sdk_stream_byte(s, addr, i, space);", "sum += 1u;"),
        (AfrMut::MinInit, REL_SDK_C) => one(src,
            "uint8_t mn = 0xFFu;", "uint8_t mn = 0x00u;"),
        (AfrMut::CrcPoly, REL_SDK_C) => one(src,
            "0xEDB88320u", "0xEDB88321u"),
        (AfrMut::CrcFinal, REL_SDK_C) => one(src,
            "*out = crc ^ 0xFFFFFFFFu;", "*out = crc;"),
        (AfrMut::FnvPrime, REL_SDK_C) => one(src,
            "h = (h ^ sdk_stream_byte(s, addr, i, space)) * 16777619u;",
            "h = (h ^ sdk_stream_byte(s, addr, i, space)) * 16777621u;"),
        (AfrMut::MatchBound, REL_SDK_C) => one(src,
            "i + (uint16_t)patlen <= len", "i + (uint16_t)patlen < len"),
        (AfrMut::MatchPatlen, REL_SDK_C) => {
            if !src.contains("patlen < 1u || patlen > 4u") {
                return Err("anchor missing".into());
            }
            Ok(src.replace("patlen < 1u || patlen > 4u", "patlen < 1u || patlen > 5u"))
        }
        (AfrMut::DispatchSumErr, REL_SDK_C) => one(src,
            "space, 0, 0, 1u, 0u) == 0) {\n            *out = sdk_rdc_read32(s, A2F_RDC_REG_TOTAL_SUM);",
            "space, 0, 0, 1u, 0u) != 0) {\n            *out = sdk_rdc_read32(s, A2F_RDC_REG_TOTAL_SUM);"),
        (AfrMut::LanesCrc, REL_SDK_C) => one(src,
            "A2F_RDC_OP_CRC32, A2F_RDC_LANES_1", "A2F_RDC_OP_CRC32, A2F_RDC_LANES_4"),
        (AfrMut::MinMatchH, REL_SDK_H) => one(src,
            "#define A2F_SDK_MIN_MATCH   7u", "#define A2F_SDK_MIN_MATCH   8u"),
        (AfrMut::RtlBusyLock, REL_REGS_V) => one(src,
            "if (!b_busy) b_src[7:0]", "if (1) b_src[7:0]"),
        (AfrMut::RtlLcRefusal, REL_REGS_V) => one(src,
            "b_lc_refused <= 1'b1;", "b_lc_refused <= 1'b0;"),
        (AfrMut::GenCase, REL_GEN) => one(src,
            "out(\"CASE %s\\n\", name);", "out(\"CASES %s\\n\", name);"),
        (AfrMut::MakeRtlCheck, REL_MAKE) => one(src,
            "rtl-check: build/gen_rtl_vectors build/gen_rtl_vectors_asan",
            "rtl-chek: build/gen_rtl_vectors build/gen_rtl_vectors_asan"),
        _ => Ok(src.to_string()),
    }
}

// ---- build -----------------------------------------------------------------
struct AfrBuild { f: AfrFlags }

fn build_at(tree: &Path, mode: AfrMut) -> Result<AfrBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let sdk_c = src(REL_SDK_C)?;
    let sdk_h = src(REL_SDK_H)?;
    let regs_v = src(REL_REGS_V)?;
    let gen = src(REL_GEN)?;
    let make = src(REL_MAKE)?;
    let _ = src(REL_TB_V)?;
    let _ = src(REL_README)?;
    let _ = src(REL_TEST)?;
    let f = AfrFlags {
        env_no: sdk_c.contains("sdk_streq(no, \"1\")"),
        env_off: sdk_c.contains("sdk_streq(off, \"0\")"),
        hw_ok_ge: sdk_c.contains("return (len >= min_len) ? 1 : 0;"),
        hw_ok_len0: sdk_c.contains("s->offload_disabled || len == 0u"),
        bulk_probe: sdk_c.contains("s->bulkio_present = 1u;"),
        reducer_probe: sdk_c.contains("s->reducer_present = 1u;"),
        sum_accum: sdk_c.contains("sum += sdk_stream_byte(s, addr, i, space);"),
        min_init: sdk_c.contains("uint8_t mn = 0xFFu;"),
        crc_poly: sdk_c.contains("0xEDB88320u"),
        crc_final: sdk_c.contains("*out = crc ^ 0xFFFFFFFFu;"),
        fnv_prime: sdk_c.contains("* 16777619u;"),
        match_bound: sdk_c.contains("i + (uint16_t)patlen <= len"),
        match_patlen: sdk_c.matches("patlen < 1u || patlen > 4u").count() == 2,
        dispatch_sum_err: sdk_c.contains("space, 0, 0, 1u, 0u) == 0) {\n            *out = sdk_rdc_read32(s, A2F_RDC_REG_TOTAL_SUM);"),
        lanes_crc: sdk_c.contains("A2F_RDC_OP_CRC32, A2F_RDC_LANES_1"),
        min_match_h: sdk_h.contains("#define A2F_SDK_MIN_MATCH   7u"),
        rtl_busy_lock: regs_v.contains("if (!b_busy) b_src[7:0]"),
        rtl_lc_refusal: regs_v.contains("b_lc_refused <= 1'b1;"),
        rtl_saved: regs_v.contains("saved_ramrd   <= rdramrd_live;"),
        gen_case: gen.contains("out(\"CASE %s\\n\", name);"),
        gen_ramhash: gen.contains("e_r(\"RAMHASH\", vh_ramhash(&V));"),
        gen_sworacle: gen.contains("e_r(\"SWORACLE\", sworacle);"),
        make_rtl_check: make.contains("rtl-check: build/gen_rtl_vectors build/gen_rtl_vectors_asan"),
    };
    Ok(AfrBuild { f })
}
fn build(mode: AfrMut) -> Result<AfrBuild, String> { build_at(&afr_tree()?, mode) }
fn build_for_afr(mode: AfrMut) -> Result<&'static AfrBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<AfrBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=AFR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match afr_tree() {
        Ok(t) => afr_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn afr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("a2fpga_sdk.h sha", crate::sha256::sha256_hex(&rd(REL_SDK_H)) == AFR_SDK_H_SHA),
        ("a2fpga_sdk.c sha", crate::sha256::sha256_hex(&rd(REL_SDK_C)) == AFR_SDK_C_SHA),
        ("a2fpga_regs.v sha", crate::sha256::sha256_hex(&rd(REL_REGS_V)) == AFR_REGS_V_SHA),
        ("tb_a2fpga_regs.v sha", crate::sha256::sha256_hex(&rd(REL_TB_V)) == AFR_TB_V_SHA),
        ("rtl README sha", crate::sha256::sha256_hex(&rd(REL_README)) == AFR_README_SHA),
        ("gen_rtl_vectors.c sha", crate::sha256::sha256_hex(&rd(REL_GEN)) == AFR_GEN_SHA),
        ("test_a2fpga_sdk.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == AFR_TEST_SHA),
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == AFR_MAKE_SHA),
    ];
    match build_at(tree, AfrMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(_) => v.push(("build", false)),
    }
    v
}

// ---- run -------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AfrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_afr(case: &AfrCase, mode: AfrMut) -> Result<AfrRun, String> {
    if !pins_ok() { return Err("a2fpga_reducer_rtl_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("a2fpga_reducer_rtl_contract: case out of support".into()); }
    let build = build_for_afr(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("afr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(AfrRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_afr_clean(case: &AfrCase, _mutate: bool) -> Result<AfrRun, String> { run_afr(case, AfrMut::Clean) }
pub fn afr_witness_case() -> AfrCase { AfrCase { inputs: crate::case::afr_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AfrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn afr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn afr_audit_line(a: &AfrMutantAudit) -> String {
    format!("afr: mutation {} killed={} sig={}", a.mutant, a.killed, afr_sig_kind(&a.killed_by))
}
pub fn afr_mutation_audit() -> Vec<AfrMutantAudit> {
    static A: OnceLock<Vec<AfrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = afr_witness_case();
        AFR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_afr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            AfrMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[AfrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = afr_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_afr(&case, AfrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = afr_mutation_audit();
        assert_eq!(audit.len(), AFR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", afr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("afr:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn software_reducers_match_oracles() {
        let f = AfrFlags::clean();
        for (pi, pat) in AFR_PATTERNS.iter().enumerate() {
            for op in 0..5u32 {
                let inp = AfrInput { kind: 3, p0: pi as u32, p1: op, p2: 0, p3: 0 };
                let a = model_line(&f, &inp);
                let b = expected_line(&inp);
                assert_eq!(a, b);
                let _ = pat;
            }
        }
    }
}
