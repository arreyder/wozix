//! ROCK Slice 180 `fpga_observability_polarity_contract` (A2-1849):
//! pin A2-1827 (`5482fd46`, GH18) -- the passive-observer polarity
//! contract separated from ROCK-177's conversion table: raw R/W
//! electrical levels vs normalized flags, SYNC-as-read, pin 19 =
//! video sync never sensed, the visibility matrix, and engine
//! decoupling (passive tap + #19 streaming reducer independent of
//! the A2-1652 active-DMA engine).
use crate::case::{FopCase, FopInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const FOP_REV: &str = "5482fd46";
pub const FOP_TRACE_SHA: &str = "4609a1c3c1631fe5ba3e803611a6c7424be01a66af8849a3d0d56671ae1e5ce7";
pub const FOP_CARD_SHA: &str = "dc4cb46c292479d0d6f1be8780ad4be049bee01fcc430c0f7aa2483b6dd79ad0";
pub const FOP_CAPTURE_SHA: &str = "48fa3330a14243a79f6becdedc08fb8959c9ae64ab565d2af86649d34d3f0dd2";
pub const FOP_REDUCER_SHA: &str = "0b5504c11fa9648b96f6cff4f69a11bf821429e77700c1ed12257bb109809dcf";
pub const FOP_TEST_SHA: &str = "f706e262757b06dac6771026bcc6b7d78bced8fe5a295088d954697457440405";

const REL_TRACE: &str = "firmware/wpu-fpga/include/a2fpga_trace.h";
const REL_CARD: &str = "firmware/wpu-fpga/include/a2fpga_card.h";
const REL_CAPTURE: &str = "firmware/wpu-fpga/src/a2fpga_capture.c";
const REL_REDUCER: &str = "firmware/wpu-fpga/include/a2fpga_reducer.h";
const REL_TEST: &str = "firmware/wpu-fpga/test/test_a2fpga_gh18.c";

const A_READ: &str = "#define A2F_RW_PIN_READ  1u";
const A_WRITELVL: &str = "#define A2F_RW_PIN_WRITE 0u";
const A_P2F: &str = "return ((rw_pin & A2F_RW_PIN_READ) != 0u) ? 0u : A2F_FLAG_WRITE;";
const A_F2P: &str = "return A2F_EV_IS_WRITE(flags) ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;";
const A_FWRITE: &str = "#define A2F_FLAG_WRITE   0x01u";
const A_FSYNC: &str = "#define A2F_FLAG_SYNC    0x02u";
const A_PIN19: &str = "slot pin 19 is VIDEO composite SYNC";
const A_VIS_SYNC: &str = "case A2F_FLAG_SYNC:   /* never sensed (pin 19 is video sync) */\n        return A2F_VIS_EMU_ORACLE;";
const A_DECOUPLE_TRACE: &str = "Passive observation never depends on A2-1652 active-DMA";
const A_NO_BULKIO: &str = "they include no bulkio/DMA header (a2fpga_bulkio.h)";
const A_DECOUPLE_RED: &str = "independent of the\n * A2-1652 bulkio/DMA engine";
const A_RED_CARD: &str = "#include \"a2fpga_card.h\"";
const A_RED_ID: &str = "#define A2F_RDC_ID         0x52u";
const A_RED_IDX: &str = "#define A2F_RDC_EXT_IDX    0x0Cu";
const A_RED_CRC: &str = "CRC32  IEEE 802.3 reflected polynomial (serial; lane 0 only)";

fn fop_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TRACE, sha: FOP_TRACE_SHA },
        PinFile { rel: REL_CARD, sha: FOP_CARD_SHA },
        PinFile { rel: REL_CAPTURE, sha: FOP_CAPTURE_SHA },
        PinFile { rel: REL_REDUCER, sha: FOP_REDUCER_SHA },
        PinFile { rel: REL_TEST, sha: FOP_TEST_SHA },
    ]
}
fn fop_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_FOP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1827")); }
    cands.push(root);
    cands
}
pub fn fop_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&fop_candidates(), FOP_REV, &fop_files())
}

#[derive(Clone)]
pub struct FopFlags {
    pub read_lvl: u32, pub write_lvl: u32, pub flag_write: u32, pub flag_sync: u32,
    pub p2f_ok: bool, pub f2p_ok: bool, pub pin19_video: bool, pub vis_sync: bool,
    pub decouple_trace: bool, pub no_bulkio: bool, pub decouple_red: bool,
    pub red_card: bool, pub red_id: u32, pub red_idx: u32, pub red_crc_serial: bool,
}
impl FopFlags {
    pub fn clean() -> Self {
        Self { read_lvl: 1, write_lvl: 0, flag_write: 0x01, flag_sync: 0x02,
            p2f_ok: true, f2p_ok: true, pin19_video: true, vis_sync: true,
            decouple_trace: true, no_bulkio: true, decouple_red: true,
            red_card: true, red_id: 0x52, red_idx: 0x0C, red_crc_serial: true }
    }
}
fn pin_to_flags(f: &FopFlags, pin: u8) -> u8 {
    let is_read = pin & (f.read_lvl as u8) != 0;
    if f.p2f_ok { if is_read { 0 } else { f.flag_write as u8 } }
    else if is_read { f.flag_write as u8 } else { 0 }
}
fn flags_to_pin(f: &FopFlags, flags: u8) -> u8 {
    let is_write = flags & (f.flag_write as u8) != 0;
    if f.f2p_ok { if is_write { f.write_lvl as u8 } else { f.read_lvl as u8 } }
    else if is_write { f.read_lvl as u8 } else { f.write_lvl as u8 }
}
fn k0_model(f: &FopFlags, p0: u32) -> String {
    let pin: u8 = match p0 { 0 => 1, 1 => 0, 2 => 0xFF, _ => 0xFE };
    format!("k0 case={p0} pin={pin:#04x} read_lvl={} flags={:#04x} p2f_ok={}",
            f.read_lvl, pin_to_flags(f, pin), f.p2f_ok)
}
fn k1_model(f: &FopFlags, p0: u32) -> String {
    let flags: u8 = match p0 { 0 => 0x01, 1 => 0x02 | 0x04, 2 => 0x01 | 0x10, _ => 0 };
    format!("k1 case={p0} flags={flags:#04x} write_lvl={} pin={} f2p_ok={}",
            f.write_lvl, flags_to_pin(f, flags), f.f2p_ok)
}
fn k2_model(f: &FopFlags, p0: u32) -> String {
    let pin: u8 = match p0 { 0 => 1, 1 => 0, 2 => 0x81, _ => 0x80 };
    let back = flags_to_pin(f, pin_to_flags(f, pin));
    format!("k2 case={p0} pin={pin:#04x} roundtrip={back:#04x} bit0_identity={}",
            back & 1 == pin & 1)
}
fn k3_model(f: &FopFlags, p0: u32) -> String {
    let sync = f.flag_sync as u8;
    let is_write = sync & (f.flag_write as u8) != 0;
    match p0 {
        0 => format!("k3 case=0 sync={sync:#04x} write_bit={:#04x} is_write={is_write} is_read={}",
                     f.flag_write, !is_write),
        _ => format!("k3 case=1 sync_is_read={} sync_acked_by_cpu=false", !is_write),
    }
}
fn k4_model(f: &FopFlags, p0: u32) -> String {
    let (bit, name) = match p0 {
        0 => (f.flag_sync as u8, "SYNC"), 1 => (0x04, "IRQ"),
        2 => (0x40, "MARKER"), _ => (f.flag_write as u8, "WRITE"),
    };
    let vis = if bit == f.flag_sync as u8 && f.flag_sync != f.flag_write {
        if f.vis_sync { "emu-oracle-only" } else { "physical" }
    } else if bit == 0x40 { "host-synthesized" } else { "physical" };
    format!("k4 case={p0} flag={name} vis={vis} sync_ck={}", f.vis_sync)
}
fn k5_model(f: &FopFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 pin19_video={} cpu_sync_sensed=false emit=emu-oracle-only", f.pin19_video)
    } else {
        format!("k5 case=1 sync_vis={} pin19_video={}", if f.vis_sync { "emu-oracle-only" } else { "physical" }, f.pin19_video)
    }
}
fn k6_model(f: &FopFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 decouple_trace={} no_bulkio={} decouple_red={} red_card={}",
                f.decouple_trace, f.no_bulkio, f.decouple_red, f.red_card)
    } else {
        format!("k6 case=1 red_id={:#04x} red_idx_off={:#04x} crc_serial_lane0={}",
                f.red_id, f.red_idx, f.red_crc_serial)
    }
}
fn expected_line(i: &FopInput) -> String { model_line(&FopFlags::clean(), i) }
fn model_line(f: &FopFlags, i: &FopInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum FopMut {
    Clean, ReadLevel, WriteLevel, PinToFlags, FlagsToPin, FlagWriteValue, SyncIsWrite,
    Pin19Cpu, VisSyncPhysical, DecoupleTrace, DecoupleReducer, ReducerId, ReducerIdx,
    CrcSerial, BulkioInclude,
}
pub const FOP_MUTATIONS: [FopMut; 14] = [
    FopMut::ReadLevel, FopMut::WriteLevel, FopMut::PinToFlags, FopMut::FlagsToPin,
    FopMut::FlagWriteValue, FopMut::SyncIsWrite, FopMut::Pin19Cpu, FopMut::VisSyncPhysical,
    FopMut::DecoupleTrace, FopMut::DecoupleReducer, FopMut::ReducerId, FopMut::ReducerIdx,
    FopMut::CrcSerial, FopMut::BulkioInclude,
];
impl FopMut {
    pub fn tag(&self) -> &'static str {
        match self {
            FopMut::Clean => "clean", FopMut::ReadLevel => "rw-read-level",
            FopMut::WriteLevel => "rw-write-level", FopMut::PinToFlags => "pin-to-flags-invert",
            FopMut::FlagsToPin => "flags-to-pin-invert", FopMut::FlagWriteValue => "flag-write-value",
            FopMut::SyncIsWrite => "sync-is-write", FopMut::Pin19Cpu => "pin19-cpu-sync",
            FopMut::VisSyncPhysical => "vis-sync-physical", FopMut::DecoupleTrace => "trace-decoupling",
            FopMut::DecoupleReducer => "reducer-decoupling", FopMut::ReducerId => "reducer-id",
            FopMut::ReducerIdx => "reducer-ext-idx-offset", FopMut::CrcSerial => "crc32-lane-serial",
            FopMut::BulkioInclude => "trace-bulkio-include",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            FopMut::ReadLevel | FopMut::WriteLevel | FopMut::PinToFlags | FopMut::FlagsToPin => "polarity",
            FopMut::FlagWriteValue | FopMut::SyncIsWrite => "flag-semantics",
            FopMut::Pin19Cpu | FopMut::VisSyncPhysical => "pin19-visibility",
            _ => "engine-decoupling",
        }
    }
    fn index(&self) -> usize {
        match self {
            FopMut::Clean => 0, FopMut::ReadLevel => 1, FopMut::WriteLevel => 2,
            FopMut::PinToFlags => 3, FopMut::FlagsToPin => 4, FopMut::FlagWriteValue => 5,
            FopMut::SyncIsWrite => 6, FopMut::Pin19Cpu => 7, FopMut::VisSyncPhysical => 8,
            FopMut::DecoupleTrace => 9, FopMut::DecoupleReducer => 10, FopMut::ReducerId => 11,
            FopMut::ReducerIdx => 12, FopMut::CrcSerial => 13, FopMut::BulkioInclude => 14,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: FopMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (FopMut::Clean, _) => Ok(src.to_string()),
        (FopMut::ReadLevel, REL_TRACE) => one(src, A_READ, "#define A2F_RW_PIN_READ  0u"),
        (FopMut::WriteLevel, REL_TRACE) => one(src, A_WRITELVL, "#define A2F_RW_PIN_WRITE 1u"),
        (FopMut::PinToFlags, REL_TRACE) => one(src, A_P2F, "return ((rw_pin & A2F_RW_PIN_READ) != 0u) ? A2F_FLAG_WRITE : 0u;"),
        (FopMut::FlagsToPin, REL_TRACE) => one(src, A_F2P, "return A2F_EV_IS_WRITE(flags) ? A2F_RW_PIN_READ : A2F_RW_PIN_WRITE;"),
        (FopMut::FlagWriteValue, REL_TRACE) => one(src, A_FWRITE, "#define A2F_FLAG_WRITE   0x02u"),
        (FopMut::SyncIsWrite, REL_TRACE) => one(src, A_FSYNC, "#define A2F_FLAG_SYNC    0x01u"),
        (FopMut::Pin19Cpu, REL_TRACE) => one(src, A_PIN19, "slot pin 19 is CPU opcode-fetch SYNC"),
        (FopMut::VisSyncPhysical, REL_CAPTURE) => one(src, A_VIS_SYNC,
            "case A2F_FLAG_SYNC:   /* never sensed (pin 19 is video sync) */\n        return A2F_VIS_PHYSICAL;"),
        (FopMut::DecoupleTrace, REL_TRACE) => one(src, A_DECOUPLE_TRACE, "Passive observation depends on A2-1652 active-DMA"),
        (FopMut::DecoupleReducer, REL_REDUCER) => one(src, A_DECOUPLE_RED, "dependent on the\n * A2-1652 bulkio/DMA engine"),
        (FopMut::ReducerId, REL_REDUCER) => one(src, A_RED_ID, "#define A2F_RDC_ID         0x53u"),
        (FopMut::ReducerIdx, REL_REDUCER) => one(src, A_RED_IDX, "#define A2F_RDC_EXT_IDX    0x0Du"),
        (FopMut::CrcSerial, REL_REDUCER) => one(src, A_RED_CRC, "CRC32  IEEE 802.3 reflected polynomial (parallel; all lanes)"),
        (FopMut::BulkioInclude, REL_TRACE) => one(src, "#include <stdint.h>",
            "#include <stdint.h>\n#include \"a2fpga_bulkio.h\""),
        _ => Ok(src.to_string()),
    }
}
struct FopBuild { f: FopFlags }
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
fn build_at(tree: &Path, mode: FopMut) -> Result<FopBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let trace = src(REL_TRACE)?; let capture = src(REL_CAPTURE)?; let red = src(REL_REDUCER)?;
    let f = FopFlags {
        read_lvl: parse_dec(&trace, "#define A2F_RW_PIN_READ  "),
        write_lvl: parse_dec(&trace, "#define A2F_RW_PIN_WRITE "),
        flag_write: parse_hex(&trace, "#define A2F_FLAG_WRITE   0x"),
        flag_sync: parse_hex(&trace, "#define A2F_FLAG_SYNC    0x"),
        p2f_ok: trace.contains(A_P2F),
        f2p_ok: trace.contains(A_F2P),
        pin19_video: trace.contains(A_PIN19),
        vis_sync: capture.contains(A_VIS_SYNC),
        decouple_trace: trace.contains(A_DECOUPLE_TRACE),
        no_bulkio: trace.contains(A_NO_BULKIO) && !trace.contains("#include \"a2fpga_bulkio.h\""),
        decouple_red: red.contains(A_DECOUPLE_RED),
        red_card: red.contains(A_RED_CARD),
        red_id: parse_hex(&red, "#define A2F_RDC_ID         0x"),
        red_idx: parse_hex(&red, "#define A2F_RDC_EXT_IDX    0x"),
        red_crc_serial: red.contains(A_RED_CRC),
    };
    Ok(FopBuild { f })
}
fn build(mode: FopMut) -> Result<FopBuild, String> { build_at(&fop_tree()?, mode) }
fn build_for(mode: FopMut) -> Result<&'static FopBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<FopBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=FOP_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match fop_tree() { Ok(t) => fop_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn fop_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("a2fpga_trace.h sha", crate::sha256::sha256_hex(&rd(REL_TRACE)) == FOP_TRACE_SHA),
        ("a2fpga_card.h sha", crate::sha256::sha256_hex(&rd(REL_CARD)) == FOP_CARD_SHA),
        ("a2fpga_capture.c sha", crate::sha256::sha256_hex(&rd(REL_CAPTURE)) == FOP_CAPTURE_SHA),
        ("a2fpga_reducer.h sha", crate::sha256::sha256_hex(&rd(REL_REDUCER)) == FOP_REDUCER_SHA),
        ("test_a2fpga_gh18.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == FOP_TEST_SHA),
    ];
    match build_at(tree, FopMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FopRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_fop(case: &FopCase, mode: FopMut) -> Result<FopRun, String> {
    if !pins_ok() { return Err("fpga_observability_polarity_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("fpga_observability_polarity_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("fop:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(FopRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_fop_clean(case: &FopCase, _m: bool) -> Result<FopRun, String> { run_fop(case, FopMut::Clean) }
pub fn fop_witness_case() -> FopCase { FopCase { inputs: crate::case::fop_witness_inputs() } }
pub fn fop_clean_shape() -> Result<String, String> {
    let b = build(FopMut::Clean)?; let f = &b.f;
    Ok(format!("rw[read={} write={} p2f={} f2p={}] flags[write={:#04x} sync={:#04x}] pin19={} vis_sync={} decouple[trace={} no_bulkio={} red={} red_card={}] red[id={:#04x} idx_off={:#04x} crc_serial={}]",
        f.read_lvl, f.write_lvl, f.p2f_ok, f.f2p_ok, f.flag_write, f.flag_sync,
        f.pin19_video, f.vis_sync, f.decouple_trace, f.no_bulkio, f.decouple_red,
        f.red_card, f.red_id, f.red_idx, f.red_crc_serial))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct FopMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn fop_audit_line(a: &FopMutantAudit) -> String {
    format!("fop: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn fop_mutation_audit() -> Vec<FopMutantAudit> {
    static A: OnceLock<Vec<FopMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = fop_witness_case();
        FOP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_fop(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            FopMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[FopMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = fop_witness_case();
        assert!(case.in_support());
        let r = run_fop(&case, FopMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = fop_mutation_audit();
        assert_eq!(audit.len(), FOP_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", fop_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

