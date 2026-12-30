//! ROCK Slice 177 `fpga_rw_polarity_observability_contract`
//! (A2-1838): pin A2-1827 (`5482fd46`, GH18) -- raw slot R/W polarity
//! (HIGH = READ, LOW = WRITE) vs normalized event flags with
//! bidirectional round-trip, slot pin 19 = video SYNC (never CPU
//! opcode-fetch), and the physical/inferred/emu-oracle visibility
//! matrix.
use crate::case::{FrpCase, FrpInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const FRP_REV: &str = "5482fd46";
pub const FRP_TRACE_SHA: &str = "4609a1c3c1631fe5ba3e803611a6c7424be01a66af8849a3d0d56671ae1e5ce7";
pub const FRP_CARD_SHA: &str = "dc4cb46c292479d0d6f1be8780ad4be049bee01fcc430c0f7aa2483b6dd79ad0";
pub const FRP_CAPTURE_SHA: &str = "48fa3330a14243a79f6becdedc08fb8959c9ae64ab565d2af86649d34d3f0dd2";
pub const FRP_TEST_SHA: &str = "f706e262757b06dac6771026bcc6b7d78bced8fe5a295088d954697457440405";
pub const FRP_CHECK_SHA: &str = "8532bd18f78c55c56a45590128b365d126a6f7d1c27969bf79408df2406a003a";

const REL_TRACE: &str = "firmware/wpu-fpga/include/a2fpga_trace.h";
const REL_CARD: &str = "firmware/wpu-fpga/include/a2fpga_card.h";
const REL_CAPTURE: &str = "firmware/wpu-fpga/src/a2fpga_capture.c";
const REL_TEST: &str = "firmware/wpu-fpga/test/test_a2fpga_gh18.c";
const REL_CHECK: &str = "firmware/wpu-fpga/test/check_gh18.sh";

const A_READ: &str = "#define A2F_RW_PIN_READ  1u";
const A_WRITE_LVL: &str = "#define A2F_RW_PIN_WRITE 0u";
const A_P2F: &str = "return ((rw_pin & A2F_RW_PIN_READ) != 0u) ? 0u : A2F_FLAG_WRITE;";
const A_F2P: &str = "return A2F_EV_IS_WRITE(flags) ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;";
const A_FLAG_WRITE: &str = "#define A2F_FLAG_WRITE   0x01u";
const A_FLAG_SYNC: &str = "#define A2F_FLAG_SYNC    0x02u";
const A_VIS_SYNC: &str = "case A2F_FLAG_SYNC:   /* never sensed (pin 19 is video sync) */\n        return A2F_VIS_EMU_ORACLE;";
const A_VIS_MARKER: &str = "case A2F_FLAG_MARKER: /* capturer-synthesized, not a bus event */\n        return A2F_VIS_HOST_SYNTH;";
const A_VIS_WRITE: &str = "case A2F_FLAG_WRITE:  /* raw R/W pin 18, normalized */";
const A_PIN19: &str = "slot pin 19 is VIDEO composite SYNC";
const A_BUDGET: &str = "#define A2F_BUDGET_VERIFIED          0";
const A_RECSIZE: &str = "#define A2F_RECORD_SIZE 8u";
const A_HDRSIZE: &str = "#define A2F_HEADER_SIZE 48u";
const A_MAGIC: &str = "#define A2F_MAGIC_U32   0x32525441u";

fn frp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TRACE, sha: FRP_TRACE_SHA },
        PinFile { rel: REL_CARD, sha: FRP_CARD_SHA },
        PinFile { rel: REL_CAPTURE, sha: FRP_CAPTURE_SHA },
        PinFile { rel: REL_TEST, sha: FRP_TEST_SHA },
        PinFile { rel: REL_CHECK, sha: FRP_CHECK_SHA },
    ]
}
fn frp_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_FRPT_TREE") { cands.push(PathBuf::from(p)); }
    if let Ok(p) = std::env::var("A2_FRP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1827")); }
    cands.push(root);
    cands
}
pub fn frp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&frp_candidates(), FRP_REV, &frp_files())
}

#[derive(Clone)]
pub struct FrpFlags {
    pub read_lvl: u32, pub write_lvl: u32, pub flag_write: u32, pub flag_sync: u32,
    pub p2f_ok: bool, pub f2p_ok: bool, pub vis_sync: bool, pub vis_marker: bool,
    pub vis_write_physical: bool, pub pin19_video: bool,
    pub budget_verified: u32, pub rec_size: u32, pub hdr_size: u32, pub magic: u32,
}
impl FrpFlags {
    pub fn clean() -> Self {
        Self { read_lvl: 1, write_lvl: 0, flag_write: 0x01, flag_sync: 0x02,
            p2f_ok: true, f2p_ok: true, vis_sync: true, vis_marker: true,
            vis_write_physical: true, pin19_video: true,
            budget_verified: 0, rec_size: 8, hdr_size: 48, magic: 0x32525441 }
    }
}
fn pin_to_flags(f: &FrpFlags, pin: u8) -> u8 {
    if f.p2f_ok {
        if pin & (f.read_lvl as u8) != 0 { 0 } else { f.flag_write as u8 }
    } else if pin & (f.read_lvl as u8) != 0 { f.flag_write as u8 } else { 0 }
}
fn flags_to_pin(f: &FrpFlags, flags: u8) -> u8 {
    let is_write = flags & (f.flag_write as u8) != 0;
    if f.f2p_ok {
        if is_write { f.write_lvl as u8 } else { f.read_lvl as u8 }
    } else if is_write { f.read_lvl as u8 } else { f.write_lvl as u8 }
}
fn visibility(f: &FrpFlags, bit: u8) -> &'static str {
    match bit {
        x if x == f.flag_write as u8 => if f.vis_write_physical { "physical" } else { "inferred" },
        x if x == 0x04 || x == 0x08 || x == 0x10 || x == 0x20 => "physical",
        x if x == f.flag_sync as u8 => if f.vis_sync { "emu-oracle-only" } else { "physical" },
        0x40 => if f.vis_marker { "host-synthesized" } else { "physical" },
        _ => "unknown",
    }
}
fn k0_model(f: &FrpFlags, p0: u32) -> String {
    let pin: u8 = match p0 { 0 => 1, 1 => 0, 2 => 0x81, _ => 0x80 };
    format!("k0 case={p0} pin={pin:#04x} read_lvl={} p2f_ok={} flags={:#04x}",
            f.read_lvl, f.p2f_ok, pin_to_flags(f, pin))
}
fn k1_model(f: &FrpFlags, p0: u32) -> String {
    let flags: u8 = match p0 { 0 => 0, 1 => 0x01, 2 => 0x04 | 0x10, _ => 0x01 | 0x04 };
    format!("k1 case={p0} flags={flags:#04x} f2p_ok={} write_lvl={} pin={}",
            f.f2p_ok, f.write_lvl, flags_to_pin(f, flags))
}
fn k2_model(f: &FrpFlags, p0: u32) -> String {
    if p0 == 0 {
        let mut ok = true;
        for pin in [0u8, 1] { if flags_to_pin(f, pin_to_flags(f, pin)) != pin { ok = false; } }
        format!("k2 case=0 pin_roundtrip_ok={ok} p2f={} f2p={}", f.p2f_ok, f.f2p_ok)
    } else {
        // flags -> pin -> flags preserves only the WRITE bit.
        let flags: u8 = 0x01 | 0x04 | 0x10;
        let back = pin_to_flags(f, flags_to_pin(f, flags));
        format!("k2 case=1 flags={flags:#04x} back={back:#04x} write_bit_preserved={}",
                back & (f.flag_write as u8) != 0)
    }
}
fn k3_model(f: &FrpFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k3 case=0 sync={:#04x} is_write={} is_read={}",
                     f.flag_sync, (f.flag_sync as u8) & (f.flag_write as u8) != 0,
                     (f.flag_sync as u8) & (f.flag_write as u8) == 0),
        _ => format!("k3 case=1 sync_not_sensed={} pin19_video={}", f.vis_sync, f.pin19_video),
    }
}
fn k4_model(f: &FrpFlags, p0: u32) -> String {
    let (bit, name) = match p0 {
        0 => (f.flag_write as u8, "WRITE"), 1 => (f.flag_sync as u8, "SYNC"),
        2 => (0x40, "MARKER"), 3 => (0x80, "RESERVED"), _ => (0x04, "IRQ"),
    };
    format!("k4 case={p0} flag={name} vis={} sync_ck={} marker_ck={} write_phys={}",
            visibility(f, bit), f.vis_sync, f.vis_marker, f.vis_write_physical)
}
fn k5_model(f: &FrpFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 pin19_video={} sync_sensed_never={}", f.pin19_video, f.vis_sync)
    } else {
        format!("k5 case=1 sync_vis={} write_vis={}", visibility(f, f.flag_sync as u8), visibility(f, f.flag_write as u8))
    }
}
fn k6_model(f: &FrpFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 budget_verified={} rec_size={} hdr_size={} magic={:#010x}",
                f.budget_verified, f.rec_size, f.hdr_size, f.magic)
    } else {
        format!("k6 case=1 read_lvl={} write_lvl={} flag_write={:#04x} flag_sync={:#04x}",
                f.read_lvl, f.write_lvl, f.flag_write, f.flag_sync)
    }
}
fn expected_line(i: &FrpInput) -> String { model_line(&FrpFlags::clean(), i) }
fn model_line(f: &FrpFlags, i: &FrpInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FrpMut {
    Clean, ReadLevel, WriteLevel, PinToFlags, FlagsToPin, FlagWriteValue, FlagSyncValue,
    VisSync, VisMarker, VisWrite, Pin19Video, BudgetVerified, RecordSize, HeaderSize, Magic,
}
pub const FRP_MUTATIONS: [FrpMut; 14] = [
    FrpMut::ReadLevel, FrpMut::WriteLevel, FrpMut::PinToFlags, FrpMut::FlagsToPin,
    FrpMut::FlagWriteValue, FrpMut::FlagSyncValue, FrpMut::VisSync, FrpMut::VisMarker,
    FrpMut::VisWrite, FrpMut::Pin19Video, FrpMut::BudgetVerified, FrpMut::RecordSize,
    FrpMut::HeaderSize, FrpMut::Magic,
];
impl FrpMut {
    pub fn tag(&self) -> &'static str {
        match self {
            FrpMut::Clean => "clean", FrpMut::ReadLevel => "rw-read-level",
            FrpMut::WriteLevel => "rw-write-level", FrpMut::PinToFlags => "pin-to-flags-invert",
            FrpMut::FlagsToPin => "flags-to-pin-invert", FrpMut::FlagWriteValue => "flag-write-value",
            FrpMut::FlagSyncValue => "flag-sync-value", FrpMut::VisSync => "vis-sync-physical",
            FrpMut::VisMarker => "vis-marker-physical", FrpMut::VisWrite => "vis-write-inferred",
            FrpMut::Pin19Video => "pin19-cpu-sync", FrpMut::BudgetVerified => "budget-verified",
            FrpMut::RecordSize => "record-size", FrpMut::HeaderSize => "header-size",
            FrpMut::Magic => "trace-magic",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            FrpMut::ReadLevel | FrpMut::WriteLevel | FrpMut::PinToFlags | FrpMut::FlagsToPin => "rw-polarity",
            FrpMut::FlagWriteValue | FrpMut::FlagSyncValue => "flag-values",
            FrpMut::VisSync | FrpMut::VisMarker | FrpMut::VisWrite => "visibility",
            FrpMut::Pin19Video => "pin19-sync",
            _ => "wire-format",
        }
    }
    fn index(&self) -> usize {
        match self {
            FrpMut::Clean => 0, FrpMut::ReadLevel => 1, FrpMut::WriteLevel => 2,
            FrpMut::PinToFlags => 3, FrpMut::FlagsToPin => 4, FrpMut::FlagWriteValue => 5,
            FrpMut::FlagSyncValue => 6, FrpMut::VisSync => 7, FrpMut::VisMarker => 8,
            FrpMut::VisWrite => 9, FrpMut::Pin19Video => 10, FrpMut::BudgetVerified => 11,
            FrpMut::RecordSize => 12, FrpMut::HeaderSize => 13, FrpMut::Magic => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: FrpMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (FrpMut::Clean, _) => Ok(src.to_string()),
        (FrpMut::ReadLevel, REL_TRACE) => one(src, A_READ, "#define A2F_RW_PIN_READ  0u"),
        (FrpMut::WriteLevel, REL_TRACE) => one(src, A_WRITE_LVL, "#define A2F_RW_PIN_WRITE 1u"),
        (FrpMut::PinToFlags, REL_TRACE) => one(src, A_P2F, "return ((rw_pin & A2F_RW_PIN_READ) != 0u) ? A2F_FLAG_WRITE : 0u;"),
        (FrpMut::FlagsToPin, REL_TRACE) => one(src, A_F2P, "return A2F_EV_IS_WRITE(flags) ? A2F_RW_PIN_READ : A2F_RW_PIN_WRITE;"),
        (FrpMut::FlagWriteValue, REL_TRACE) => one(src, A_FLAG_WRITE, "#define A2F_FLAG_WRITE   0x02u"),
        (FrpMut::FlagSyncValue, REL_TRACE) => one(src, A_FLAG_SYNC, "#define A2F_FLAG_SYNC    0x04u"),
        (FrpMut::VisSync, REL_CAPTURE) => one(src, A_VIS_SYNC,
            "case A2F_FLAG_SYNC:   /* never sensed (pin 19 is video sync) */\n        return A2F_VIS_PHYSICAL;"),
        (FrpMut::VisMarker, REL_CAPTURE) => one(src, A_VIS_MARKER,
            "case A2F_FLAG_MARKER: /* capturer-synthesized, not a bus event */\n        return A2F_VIS_PHYSICAL;"),
        (FrpMut::VisWrite, REL_CAPTURE) => one(src, A_VIS_WRITE, "case A2F_FLAG_WRITF:  /* raw R/W pin 18, normalized */"),
        (FrpMut::Pin19Video, REL_TRACE) => one(src, A_PIN19, "slot pin 19 is CPU opcode-fetch SYNC"),
        (FrpMut::BudgetVerified, REL_TRACE) => one(src, A_BUDGET, "#define A2F_BUDGET_VERIFIED          1"),
        (FrpMut::RecordSize, REL_TRACE) => one(src, A_RECSIZE, "#define A2F_RECORD_SIZE 4u"),
        (FrpMut::HeaderSize, REL_TRACE) => one(src, A_HDRSIZE, "#define A2F_HEADER_SIZE 32u"),
        (FrpMut::Magic, REL_TRACE) => one(src, A_MAGIC, "#define A2F_MAGIC_U32   0x32525442u"),
        _ => Ok(src.to_string()),
    }
}
struct FrpBuild { f: FrpFlags }
fn parse_dec(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => s[p + pre.len()..].split_whitespace().next().unwrap_or("0").trim_end_matches('u').parse().unwrap_or(0),
    }
}
fn parse_hex(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => {
            let t = s[p + pre.len()..].split_whitespace().next().unwrap_or("0");
            u32::from_str_radix(t.trim_end_matches('u'), 16).unwrap_or(0)
        }
    }
}
fn build_at(tree: &Path, mode: FrpMut) -> Result<FrpBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let trace = src(REL_TRACE)?; let capture = src(REL_CAPTURE)?;
    let f = FrpFlags {
        read_lvl: parse_dec(&trace, "#define A2F_RW_PIN_READ  "),
        write_lvl: parse_dec(&trace, "#define A2F_RW_PIN_WRITE "),
        flag_write: parse_hex(&trace, "#define A2F_FLAG_WRITE   0x"),
        flag_sync: parse_hex(&trace, "#define A2F_FLAG_SYNC    0x"),
        p2f_ok: trace.contains(A_P2F),
        f2p_ok: trace.contains(A_F2P),
        vis_sync: capture.contains(A_VIS_SYNC),
        vis_marker: capture.contains(A_VIS_MARKER),
        vis_write_physical: capture.contains(A_VIS_WRITE),
        pin19_video: trace.contains(A_PIN19),
        budget_verified: parse_dec(&trace, "#define A2F_BUDGET_VERIFIED          "),
        rec_size: parse_dec(&trace, "#define A2F_RECORD_SIZE "),
        hdr_size: parse_dec(&trace, "#define A2F_HEADER_SIZE "),
        magic: parse_hex(&trace, "#define A2F_MAGIC_U32   0x"),
    };
    Ok(FrpBuild { f })
}
fn build(mode: FrpMut) -> Result<FrpBuild, String> { build_at(&frp_tree()?, mode) }
fn build_for(mode: FrpMut) -> Result<&'static FrpBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<FrpBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=FRP_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match frp_tree() { Ok(t) => frp_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn frp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("a2fpga_trace.h sha", crate::sha256::sha256_hex(&rd(REL_TRACE)) == FRP_TRACE_SHA),
        ("a2fpga_card.h sha", crate::sha256::sha256_hex(&rd(REL_CARD)) == FRP_CARD_SHA),
        ("a2fpga_capture.c sha", crate::sha256::sha256_hex(&rd(REL_CAPTURE)) == FRP_CAPTURE_SHA),
        ("test_a2fpga_gh18.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == FRP_TEST_SHA),
        ("check_gh18.sh sha", crate::sha256::sha256_hex(&rd(REL_CHECK)) == FRP_CHECK_SHA),
    ];
    match build_at(tree, FrpMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FrpRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_frp(case: &FrpCase, mode: FrpMut) -> Result<FrpRun, String> {
    if !pins_ok() { return Err("fpga_rw_polarity_observability_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("fpga_rw_polarity_observability_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("frp:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(FrpRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_frp_clean(case: &FrpCase, _m: bool) -> Result<FrpRun, String> { run_frp(case, FrpMut::Clean) }
pub fn frp_witness_case() -> FrpCase { FrpCase { inputs: crate::case::frp_witness_inputs() } }
pub fn frp_clean_shape() -> Result<String, String> {
    let b = build(FrpMut::Clean)?; let f = &b.f;
    Ok(format!("rw[read={} write={} p2f={} f2p={}] flags[write={:#04x} sync={:#04x}] vis[sync={} marker={} write_phys={}] pin19={} wire[budget={} rec={} hdr={} magic={:#010x}]",
        f.read_lvl, f.write_lvl, f.p2f_ok, f.f2p_ok, f.flag_write, f.flag_sync,
        f.vis_sync, f.vis_marker, f.vis_write_physical, f.pin19_video,
        f.budget_verified, f.rec_size, f.hdr_size, f.magic))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FrpMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn frp_audit_line(a: &FrpMutantAudit) -> String {
    format!("frp: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn frp_mutation_audit() -> Vec<FrpMutantAudit> {
    static A: OnceLock<Vec<FrpMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = frp_witness_case();
        FRP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_frp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            FrpMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[FrpMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = frp_witness_case();
        assert!(case.in_support());
        let r = run_frp(&case, FrpMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = frp_mutation_audit();
        assert_eq!(audit.len(), FRP_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", frp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

