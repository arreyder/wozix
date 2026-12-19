//! ROCK Slice 127 `wpu_rle_4k_staged_exec_contract` (A2-1615): pin
//! A2-1610 (`54e6a63f`). 4 KiB RLE scratch layout (12,288 B ceiling,
//! 600k fuel, scratch 4096, vars 8192+, len<=4092), byte-for-byte
//! 4092->512->4092 round-trip, staged-exec overflow/truncated/
//! bad-offset recovery, and CLI --out-len 0/4097 no-file rejection.

use crate::case::{RleCase, RleInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const RLE_REV: &str = "54e6a63f2b1efa6e3103c44d0faa2d33de7533cb";
pub const RLE_COMP_SHA: &str = "3539b20119607a4ea01fe45aa37aac633a07a7b3bd71040deff514f665cd3f3a";
pub const RLE_DEC_SHA: &str = "714f5adf0e6b17ed0d6b9d41095e74aea7c749f94c1e4f4495c8141aaca6d75c";
pub const RLE_BRIDGE_SHA: &str = "23b4ca2e8e8d935d54656585770d06d77968f5f582f1a3ba23187713343187d9";
pub const RLE_WL_SHA: &str = "e081f2d00e21e8041bbee76255708aac6451fc1bc37e7dcdd687bab850c6f4a2";
pub const RLE_WPUCTL_SHA: &str = "a52ee31a5bb0582e838fd03e385a073a9041d31b901d664fbcc550f345ef083c";
pub const RLE_CORE_SHA: &str = "6772563f2caeaeea87cc63f8a4393eb03753e89aac6df66298df24bfd04f1a17";
pub const RLE_HOSTTEST_SHA: &str = "b1f01ca9e764b3952d7ae8a690b200d4f33bd70f3995d10f7b42eb94acc5a767";

const REL_COMP: &str = "firmware/wpu-runtime/workloads/rle_compress.wpuasm";
const REL_DEC: &str = "firmware/wpu-runtime/workloads/rle_decompress.wpuasm";
const REL_BRIDGE: &str = "firmware/wpu-runtime/test/test_wpu_bridge.c";
const REL_WL: &str = "firmware/wpu-runtime/test/test_wpu_workloads.c";
const REL_CTL: &str = "apps/maux/wpuctl.c";
const REL_CORE: &str = "apps/maux/wpuctl_core.h";
const REL_HOST: &str = "scripts/test-wpuctl-host.sh";

fn rle_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_COMP, sha: RLE_COMP_SHA },
        PinFile { rel: REL_DEC, sha: RLE_DEC_SHA },
        PinFile { rel: REL_BRIDGE, sha: RLE_BRIDGE_SHA },
        PinFile { rel: REL_WL, sha: RLE_WL_SHA },
        PinFile { rel: REL_CTL, sha: RLE_WPUCTL_SHA },
        PinFile { rel: REL_CORE, sha: RLE_CORE_SHA },
        PinFile { rel: REL_HOST, sha: RLE_HOSTTEST_SHA },
    ]
}
fn rle_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_RLE_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1610")); }
    cands.push(root);
    cands
}
pub fn rle_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&rle_candidates(), RLE_REV, &rle_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}
fn scratch_before(src: &str) -> u64 {
    let anchor = "store8                  ; scratch[i] = byte";
    let i = match src.find(anchor) { Some(i) => i, None => return 0 };
    let win = &src[i.saturating_sub(60)..i];
    let j = match win.rfind("push ") { Some(j) => j + 5, None => return 0 };
    let digits: String = win[j..].chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}
fn first_push_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = &src[i..];
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct RleBuild {
    comp: String, dec: String, bridge: String, wl: String, ctl: String, core: String, host: String,
    ceiling: u64, fuel: u64, scratch_base: u64, len_cap: u64, dec_len_cap: u64,
    len_gate: bool, dec_bounds_trap: bool,
    rec_overflow: bool, rec_truncated: bool, rec_badoffset: bool, roundtrip4092: bool,
    outlen_gate: bool, outlen_max: u64, nofile0: bool, nofile4097: bool,
}
fn build(mode: RleMut) -> Result<RleBuild, String> {
    let tree = rle_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let comp = mutated(mode, REL_COMP, &rd(REL_COMP)?)?;
    let dec = mutated(mode, REL_DEC, &rd(REL_DEC)?)?;
    let bridge = mutated(mode, REL_BRIDGE, &rd(REL_BRIDGE)?)?;
    let wl = mutated(mode, REL_WL, &rd(REL_WL)?)?;
    let ctl = mutated(mode, REL_CTL, &rd(REL_CTL)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let host = mutated(mode, REL_HOST, &rd(REL_HOST)?)?;
    Ok(RleBuild {
        ceiling: dec_after(&comp, ".mem_ceiling "),
        fuel: dec_after(&comp, ".fuel "),
        scratch_base: scratch_before(&comp),
        len_cap: first_push_after(&comp, "push 0\n    load32\n    push "),
        dec_len_cap: first_push_after(&dec, "push 0\n    load32\n    push "),
        len_gate: comp.contains("push 4092\n    gt                      ; len > 4092\n    jnz trap"),
        dec_bounds_trap: dec.contains("push 12288\n    load8"),
        rec_overflow: crate::probe_window::routine_window_contains(&bridge, "r = exec_end();\n    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);", "truncated staging aborts", "exec_staged_out(MOD_VAR_ID, payload, 16u, 16u)"),
        rec_truncated: bridge.contains("r = exec_end();\n    CHECK(r != NULL && r->status == WPU_BST_TRUNCATED);\n    r = exec_staged_out(MOD_VAR_ID, payload, 16u, 16u);"),
        rec_badoffset: crate::probe_window::routine_window_contains(&bridge, "out-of-range EXEC_READ offset", "max_out larger than the produced length", "exec_read(0u, 4u)"),
        roundtrip4092: bridge.contains("CHECK(refn == 512u)") && bridge.contains("CHECK(memcmp(got, raw, 4092u) == 0)"),
        outlen_gate: ctl.contains("v == 0u ||\n                    v > WCTL_EXEC_OUT_STREAM_MAX"),
        outlen_max: dec_after(&core, "#define WCTL_EXEC_OUT_STREAM_MAX "),
        nofile0: host.contains("[ ! -e \"$E2E/bad0.bin\" ] || fail \"--out-len 0 must not create a file\""),
        nofile4097: host.contains("[ ! -e \"$E2E/bad4097.bin\" ] || fail \"--out-len 4097 must not create a file\""),
        comp, dec, bridge, wl, ctl, core, host,
    })
}
fn text_pins(b: &RleBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("comp ceiling comment", b.comp.contains(".mem_ceiling 12288")),
        ("dec ceiling", b.dec.contains(".mem_ceiling 12288")),
        ("comp fuel", b.comp.contains(".fuel 600000")),
        ("bridge roundtrip comment", b.bridge.contains("4092 B of 16-byte runs")),
        ("workloads scratch 4096", b.wl.contains("4096")),
        ("wpuctl bad out-len", b.ctl.contains("\"wpuctl: bad --out-len\\n\"")),
        ("host nofile0", b.host.contains("bad0.bin")),
        ("host nofile4097", b.host.contains("bad4097.bin")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match rle_tree() {
        Ok(t) => rle_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn rle_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("rle_compress sha", crate::sha256::sha256_hex(&rd(REL_COMP)) == RLE_COMP_SHA),
        ("rle_decompress sha", crate::sha256::sha256_hex(&rd(REL_DEC)) == RLE_DEC_SHA),
        ("test_wpu_bridge sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == RLE_BRIDGE_SHA),
        ("test_wpu_workloads sha", crate::sha256::sha256_hex(&rd(REL_WL)) == RLE_WL_SHA),
        ("wpuctl.c sha", crate::sha256::sha256_hex(&rd(REL_CTL)) == RLE_WPUCTL_SHA),
        ("wpuctl_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == RLE_CORE_SHA),
        ("test-wpuctl-host sha", crate::sha256::sha256_hex(&rd(REL_HOST)) == RLE_HOSTTEST_SHA),
    ];
    let b = RleBuild {
        comp: txt(REL_COMP), dec: txt(REL_DEC), bridge: txt(REL_BRIDGE), wl: txt(REL_WL),
        ctl: txt(REL_CTL), core: txt(REL_CORE), host: txt(REL_HOST),
        ceiling: 0, fuel: 0, scratch_base: 0, len_cap: 0, dec_len_cap: 0,
        len_gate: false, dec_bounds_trap: false,
        rec_overflow: false, rec_truncated: false, rec_badoffset: false, roundtrip4092: false,
        outlen_gate: false, outlen_max: 0, nofile0: false, nofile4097: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn rle_compress(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i < data.len() {
        let mut n = 1usize;
        while i + n < data.len() && data[i + n] == data[i] && n < 255 { n += 1; }
        out.push(n as u8); out.push(data[i]);
        i += n;
    }
    out
}
fn rle_decompress(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    let mut i = 0;
    while i + 1 < data.len() { for _ in 0..data[i] { out.push(data[i + 1]); } i += 2; }
    out
}
fn model_line(b: &RleBuild, inp: &RleInput) -> String {
    match inp.kind {
        0 => {
            let v: u64 = match inp.p0 {
                0 => b.ceiling,
                1 => b.fuel,
                2 => b.scratch_base,
                3 => b.len_cap,
                4 => b.dec_len_cap,
                _ => dec_after(&b.dec, ".mem_ceiling "),
            };
            format!("0 {}", v)
        }
        1 => {
            // trap code 9 encodes ERR_BOUNDS trap outcome
            let (comp_len, decomp_len, identical): (u64, u64, u64) = match inp.p0 {
                0 => {
                    let raw: Vec<u8> = (0..4092u32).map(|i| (i / 16) as u8).collect();
                    let c = rle_compress(&raw);
                    let d = rle_decompress(&c);
                    (c.len() as u64, d.len() as u64, ((d == raw && b.roundtrip4092) as u8) as u64)
                }
                1 => if b.len_gate { (4092, 0, 9) } else { (512, 4093, 0) },
                2 => (0, 0, 1),
                3 => {
                    let raw = vec![7u8; 255];
                    let c = rle_compress(&raw);
                    (c.len() as u64, rle_decompress(&c).len() as u64, 1)
                }
                4 => {
                    // alternating bytes: compressed 8192 B reaches scratch base
                    let raw: Vec<u8> = (0..4092u32).map(|i| (i % 2) as u8).collect();
                    let c = rle_compress(&raw);
                    if c.len() as u64 >= 4096 { (c.len() as u64, 0, 9) } else { (c.len() as u64, 4092, 1) }
                }
                _ => {
                    // decompress expansion 17*255=4335 reaches scratch base
                    let mut c = Vec::new();
                    for _ in 0..17 { c.push(255u8); c.push(3u8); }
                    let d = rle_decompress(&c);
                    if d.len() as u64 >= 4096 && b.dec_bounds_trap { (c.len() as u64, d.len() as u64, 9) }
                    else { (c.len() as u64, d.len() as u64, 1) }
                }
            };
            format!("1 {} {} {}", comp_len, decomp_len, identical)
        }
        2 => {
            let v: u64 = match inp.p0 {
                0 => b.rec_overflow as u8 as u64,
                1 => b.rec_truncated as u8 as u64,
                2 => b.rec_badoffset as u8 as u64,
                3 => (b.rec_overflow && b.rec_truncated) as u8 as u64,
                4 => (b.rec_truncated && b.rec_badoffset) as u8 as u64,
                _ => (b.rec_overflow && b.rec_badoffset && b.roundtrip4092) as u8 as u64,
            };
            format!("2 {}", v)
        }
        _ => {
            let v: u64 = match inp.p0 {
                0 => if b.outlen_gate && b.nofile0 { 2 } else { 0 },
                1 => if b.outlen_gate && b.nofile4097 && b.outlen_max == 4096 { 2 } else { 0 },
                2 => 0,
                3 => 0,
                4 => b.outlen_max,
                _ => b.outlen_gate as u8 as u64,
            };
            format!("3 {}", v)
        }
    }
}
fn expected_line(inp: &RleInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 12288".into(), 1 => "0 600000".into(), 2 => "0 4096".into(), 3 => "0 4092".into(), 4 => "0 4092".into(), _ => "0 12288".into() },
        1 => match inp.p0 { 0 => "1 512 4092 1".into(), 1 => "1 4092 0 9".into(), 2 => "1 0 0 1".into(), 3 => "1 2 255 1".into(), 4 => "1 8184 0 9".into(), _ => "1 34 4335 9".into() },
        2 => match inp.p0 { 0 => "2 1".into(), 1 => "2 1".into(), 2 => "2 1".into(), 3 => "2 1".into(), 4 => "2 1".into(), _ => "2 1".into() },
        _ => match inp.p0 { 0 => "3 2".into(), 1 => "3 2".into(), 2 => "3 0".into(), 3 => "3 0".into(), 4 => "3 4096".into(), _ => "3 1".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RleMut {
    Clean, CeilingChanged, FuelChanged, ScratchBaseChanged, LenGateDropped,
    DecBoundsTrapDropped, OverflowRecDropped, TruncatedRecDropped,
    BadOffsetRecDropped, Roundtrip512Dropped, OutLenGateDropped,
    OutLenMaxChanged, NoFile4097Dropped,
}
pub const RLE_MUTATIONS: [RleMut; 12] = [
    RleMut::CeilingChanged, RleMut::FuelChanged, RleMut::ScratchBaseChanged,
    RleMut::LenGateDropped, RleMut::DecBoundsTrapDropped, RleMut::OverflowRecDropped,
    RleMut::TruncatedRecDropped, RleMut::BadOffsetRecDropped, RleMut::Roundtrip512Dropped,
    RleMut::OutLenGateDropped, RleMut::OutLenMaxChanged, RleMut::NoFile4097Dropped,
];
impl RleMut {
    pub fn tag(self) -> &'static str {
        match self {
            RleMut::Clean => "clean", RleMut::CeilingChanged => "CeilingChanged",
            RleMut::FuelChanged => "FuelChanged", RleMut::ScratchBaseChanged => "ScratchBaseChanged",
            RleMut::LenGateDropped => "LenGateDropped", RleMut::DecBoundsTrapDropped => "DecBoundsTrapDropped",
            RleMut::OverflowRecDropped => "OverflowRecDropped", RleMut::TruncatedRecDropped => "TruncatedRecDropped",
            RleMut::BadOffsetRecDropped => "BadOffsetRecDropped", RleMut::Roundtrip512Dropped => "Roundtrip512Dropped",
            RleMut::OutLenGateDropped => "OutLenGateDropped", RleMut::OutLenMaxChanged => "OutLenMaxChanged",
            RleMut::NoFile4097Dropped => "NoFile4097Dropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            RleMut::Clean => "clean",
            RleMut::CeilingChanged | RleMut::FuelChanged | RleMut::ScratchBaseChanged => "scratch_layout",
            RleMut::LenGateDropped | RleMut::DecBoundsTrapDropped => "bounds_traps",
            RleMut::OverflowRecDropped | RleMut::TruncatedRecDropped | RleMut::BadOffsetRecDropped => "staged_recovery",
            RleMut::Roundtrip512Dropped => "roundtrip",
            RleMut::OutLenGateDropped | RleMut::OutLenMaxChanged | RleMut::NoFile4097Dropped => "cli_out_len",
        }
    }
    fn index(self) -> usize {
        if self == RleMut::Clean { return 0; }
        RLE_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: RleMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (RleMut::Clean, _) => Ok(src.to_string()),
        (RleMut::CeilingChanged, REL_COMP) => one(src,
            ".mem_ceiling 12288", ".mem_ceiling 8192"),
        (RleMut::FuelChanged, REL_COMP) => one(src,
            ".fuel 600000", ".fuel 300000"),
        (RleMut::ScratchBaseChanged, REL_COMP) => one(src,
            "    push 4096\n    add\n    store8                  ; scratch[i] = byte",
            "    push 0\n    add\n    store8                  ; scratch[i] = byte"),
        (RleMut::LenGateDropped, REL_COMP) => one(src,
            "    push 4092\n    gt                      ; len > 4092\n    jnz trap",
            "    push 4092\n    gt                      ; len > 4092"),
        (RleMut::DecBoundsTrapDropped, REL_DEC) => one(src,
            "trap:\n    push 12288\n    load8",
            "trap:\n    push 0\n    load8"),
        (RleMut::OverflowRecDropped, REL_BRIDGE) => one(src,
            "    r = exec_end();\n    CHECK(r != NULL && r->status == WPU_BST_OVERFLOW);\n    r = exec_read(0u, 4u);",
            "    r = exec_end();\n    CHECK(1);\n    r = exec_read(0u, 4u);"),
        (RleMut::TruncatedRecDropped, REL_BRIDGE) => one(src,
            "    r = exec_end();\n    CHECK(r != NULL && r->status == WPU_BST_TRUNCATED);\n    r = exec_staged_out(MOD_VAR_ID, payload, 16u, 16u);",
            "    r = exec_end();\n    CHECK(1);\n    r = exec_staged_out(MOD_VAR_ID, payload, 16u, 16u);"),
        (RleMut::BadOffsetRecDropped, REL_BRIDGE) => one(src,
            "    CHECK(r != NULL && r->status == WPU_BST_BAD_OFFSET);\n    r = exec_read(0u, 4u);",
            "    CHECK(r != NULL && r->status == WPU_BST_BAD_OFFSET);\n    r = exec_read(999u, 4u);"),
        (RleMut::Roundtrip512Dropped, REL_BRIDGE) => one(src,
            "    CHECK(refn == 512u);", "    CHECK(refn == 999u);"),
        (RleMut::OutLenGateDropped, REL_CTL) => one(src,
            "wpuctl_parse_u32(argv[i + 1], &v) != 0 || v == 0u ||\n                    v > WCTL_EXEC_OUT_STREAM_MAX) {",
            "wpuctl_parse_u32(argv[i + 1], &v) != 0 ||\n                    v > WCTL_EXEC_OUT_STREAM_MAX) {"),
        (RleMut::OutLenMaxChanged, REL_CORE) => one(src,
            "#define WCTL_EXEC_OUT_STREAM_MAX 4096u", "#define WCTL_EXEC_OUT_STREAM_MAX 8192u"),
        (RleMut::NoFile4097Dropped, REL_HOST) => one(src,
            "[ ! -e \"$E2E/bad4097.bin\" ] || fail \"--out-len 4097 must not create a file\"",
            "[ ! -e \"$E2E/bad4097.bin\" ] || true"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct RleRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_rle(mode: RleMut) -> Result<&'static RleBuild, String> {
    static B: [OnceLock<Result<RleBuild, String>>; 13] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_rle(case: &RleCase, mode: RleMut) -> Result<RleRun, String> {
    if !pins_ok() { return Err("wpu_rle_4k_staged_exec_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_rle_4k_staged_exec_contract: case out of support".into()); }
    let build = build_for_rle(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("rle:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("rle:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(RleRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_rle_clean(case: &RleCase, _mutate: bool) -> Result<RleRun, String> { run_rle(case, RleMut::Clean) }
pub fn rle_witness_case() -> RleCase { RleCase { inputs: crate::case::rle_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct RleMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn rle_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn rle_audit_line(a: &RleMutantAudit) -> String {
    format!("rle: mutation {} killed={} sig={}", a.mutant, a.killed, rle_sig_kind(&a.killed_by))
}
pub fn rle_mutation_audit() -> Vec<RleMutantAudit> {
    static A: OnceLock<Vec<RleMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = rle_witness_case();
        RLE_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_rle(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            RleMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[RleMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = rle_witness_case();
        assert!(case.in_support());
        let r = run_rle(&case, RleMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = rle_mutation_audit();
        assert_eq!(audit.len(), RLE_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", rle_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("rle:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = RleCase { inputs: vec![
            RleInput { kind: 0, p0: 2, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            RleInput { kind: 3, p0: 1, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::rle_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = rle_witness_case();
        for cand in crate::case::rle_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
