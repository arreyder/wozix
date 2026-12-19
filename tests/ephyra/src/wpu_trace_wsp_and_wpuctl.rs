//! ROCK Slice 120 `wpu_trace_wsp_and_wpuctl_contract` (A2-1594): pin
//! A2-1589/A2-1590 (`a1c5dfdc`). `WSP_SVC_TRACE` chunked drain
//! (TRACE_ARM/STATUS/DRAIN_CHUNK/RESET + `WPU_CAP_TRACE`), the
//! `wpuctl trace` client core, and the `a2trace_v1` file header
//! contract. Arm-decode validation gates report field ids; drain
//! chunks are bounded, walk `start_record` to `last`, and reject bad
//! indexes/chunks. Probes anchor on controlling conditions.

use crate::case::{WtwCase, WtwInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WTW_REV: &str = "a1c5dfdc6a449133618ffa14ba4c760c14748a3e";
pub const WTW_SVCH_SHA: &str = "20c0a6aad9a827073d26c8abaecc30609ccbc3700e7d01cae04258eea19dbf28";
pub const WTW_SVC_SHA: &str = "7a1828e070e9058888e70a97757c50d99e043e561a30e0a56af861a542d1172b";
pub const WTW_TRACE_SHA: &str = "a75fa4f61f246d86990fd928c30e651bb73e073e66fe5a1966b1e943ab864526";
pub const WTW_CORE_SHA: &str = "00ba0d0b51cdae1b4053f641c4cdacb2c660c57a6afe2b20e61dfb369451b1fb";

const REL_SVCH: &str = "firmware/wpu-rp2350/include/wpu_trace_svc.h";
const REL_SVC: &str = "firmware/wpu-rp2350/src/wpu_trace_svc.c";
const REL_TRACE: &str = "firmware/wpu-fpga/include/a2fpga_trace.h";
const REL_CORE: &str = "apps/maux/wpuctl_core.h";

fn wtw_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SVCH, sha: WTW_SVCH_SHA },
        PinFile { rel: REL_SVC, sha: WTW_SVC_SHA },
        PinFile { rel: REL_TRACE, sha: WTW_TRACE_SHA },
        PinFile { rel: REL_CORE, sha: WTW_CORE_SHA },
    ]
}
fn wtw_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WTW_TREE") { cands.push(PathBuf::from(p)); }
    // No sibling candidate: the a2-1589 worktree has since moved past
    // a1c5dfdc (its wpuctl_core.h drifted while the probe file did not),
    // so resolution falls through to git-object materialization at WTW_REV.
    let root = crate::driver::root();
    cands.push(root);
    cands
}
pub fn wtw_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wtw_candidates(), WTW_REV, &wtw_files())
}
fn hex_after(src: &str, anchor: &str) -> u32 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = &src[i..];
    let start = match rest.find("0x") { Some(s) => s + 2, None => return 0 };
    let digits: String = rest[start..].chars().take_while(|c| c.is_ascii_hexdigit()).collect();
    u32::from_str_radix(&digits, 16).unwrap_or(0)
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct WtwBuild {
    svch: String, svc: String, trace: String, core: String,
    t_arm: u64, t_status: u64, t_drain: u64, t_reset: u64,
    arm_len: u64, status_len: u64, drain_req_len: u64, drain_rsp_hdr: u64,
    payload_max: u64, record_size: u64, max_chunk: u64,
    bad_payload: u64, bad_filter: u64, bad_index: u64, bad_chunk: u64,
    magic: u32, header_size: u64, cap_trace_bit: u64,
    gate_arm_len: bool, gate_addr_range: bool, gate_io_mode: bool, gate_trig_mode: bool,
    gate_drain_start: bool, gate_drain_want: bool, last_flag: bool,
    gate_status_len: bool, gate_reset_len: bool,
}
fn build(mode: WtwMut) -> Result<WtwBuild, String> {
    let tree = wtw_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let svch = mutated(mode, REL_SVCH, &rd(REL_SVCH)?)?;
    let svc = mutated(mode, REL_SVC, &rd(REL_SVC)?)?;
    let trace = mutated(mode, REL_TRACE, &rd(REL_TRACE)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let payload_max = dec_after(&core, "#define WCTL_PAYLOAD_MAX ");
    let record_size = dec_after(&trace, "#define A2F_RECORD_SIZE ");
    let drain_rsp_hdr = dec_after(&svch, "#define WPU_TR_DRAIN_RSP_HDR ");
    let max_chunk = if record_size > 0 && payload_max > drain_rsp_hdr {
        (payload_max - drain_rsp_hdr) / record_size
    } else { 0 };
    Ok(WtwBuild {
        t_arm: hex_after(&svch, "#define WPU_TR_T_ARM    ") as u64,
        t_status: hex_after(&svch, "#define WPU_TR_T_STATUS ") as u64,
        t_drain: hex_after(&svch, "#define WPU_TR_T_DRAIN  ") as u64,
        t_reset: hex_after(&svch, "#define WPU_TR_T_RESET  ") as u64,
        arm_len: dec_after(&svch, "#define WPU_TR_ARM_LEN "),
        status_len: dec_after(&svch, "#define WPU_TR_STATUS_LEN "),
        drain_req_len: dec_after(&svch, "#define WPU_TR_DRAIN_REQ_LEN "),
        drain_rsp_hdr,
        payload_max, record_size, max_chunk,
        bad_payload: hex_after(&svch, "#define WPU_TRST_BAD_PAYLOAD ") as u64,
        bad_filter: hex_after(&svch, "#define WPU_TRST_BAD_FILTER ") as u64,
        bad_index: hex_after(&svch, "#define WPU_TRST_BAD_INDEX ") as u64,
        bad_chunk: hex_after(&svch, "#define WPU_TRST_BAD_CHUNK ") as u64,
        magic: hex_after(&trace, "#define A2F_MAGIC_U32   "),
        header_size: dec_after(&trace, "#define A2F_HEADER_SIZE "),
        cap_trace_bit: dec_after(&core, "#define WCTL_CAP_TRACE (1u << "),
        gate_arm_len: svc.contains("len != WPU_TR_ARM_LEN"),
        gate_addr_range: svc.contains("if (f.addr_filter_en != 0 && f.addr_lo > f.addr_hi)"),
        gate_io_mode: svc.contains("if (pl[WPU_TR_ARM_OFF_IO_MODE] > (uint8_t)A2F_IO_EXCLUDE_C0XX)"),
        gate_trig_mode: svc.contains("if (pl[WPU_TR_ARM_OFF_TRIG_MODE] > (uint8_t)A2F_TRIG_WINDOW)"),
        gate_drain_start: svc.contains("if (start > count)"),
        gate_drain_want: svc.contains("if (want > (uint8_t)WPU_TR_DRAIN_MAX_RECORDS)"),
        last_flag: svc.contains("payload[6] = (uint8_t)((start + n) == count ? 1u : 0u);"),
        gate_status_len: core.contains("if (!p || !out || len != WCTL_TR_STATUS_LEN)"),
        gate_reset_len: svc.contains("    if (len != 0u) {\n        return emit_err(svc, p, tx, WPU_TR_T_RESET"),
        svch, svc, trace, core,
    })
}
fn text_pins(b: &WtwBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("type arm", b.svch.contains("#define WPU_TR_T_ARM    0x30u")),
        ("arm len", b.svch.contains("#define WPU_TR_ARM_LEN 15u")),
        ("status len", b.svch.contains("#define WPU_TR_STATUS_LEN 56u")),
        ("drain max formula", b.svch.contains("/ A2F_RECORD_SIZE)")),
        ("bad payload", b.svch.contains("#define WPU_TRST_BAD_PAYLOAD 0x40u")),
        ("bad chunk", b.svch.contains("#define WPU_TRST_BAD_CHUNK   0x43u")),
        ("magic A2TR", b.trace.contains("#define A2F_MAGIC_U32   0x32525441u")),
        ("header 48", b.trace.contains("#define A2F_HEADER_SIZE 48u")),
        ("record 8", b.trace.contains("#define A2F_RECORD_SIZE 8u")),
        ("cap trace", b.core.contains("#define WCTL_CAP_TRACE (1u << 10)")),
        ("core status len gate", b.core.contains("len != WCTL_TR_STATUS_LEN")),
        ("svc drain want", b.svc.contains("if (want > (uint8_t)WPU_TR_DRAIN_MAX_RECORDS)")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wtw_tree() {
        Ok(t) => wtw_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wtw_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_trace_svc.h sha", crate::sha256::sha256_hex(&rd(REL_SVCH)) == WTW_SVCH_SHA),
        ("wpu_trace_svc.c sha", crate::sha256::sha256_hex(&rd(REL_SVC)) == WTW_SVC_SHA),
        ("a2fpga_trace.h sha", crate::sha256::sha256_hex(&rd(REL_TRACE)) == WTW_TRACE_SHA),
        ("wpuctl_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == WTW_CORE_SHA),
    ];
    let b = WtwBuild {
        svch: txt(REL_SVCH), svc: txt(REL_SVC), trace: txt(REL_TRACE), core: txt(REL_CORE),
        t_arm: 0, t_status: 0, t_drain: 0, t_reset: 0, arm_len: 0, status_len: 0,
        drain_req_len: 0, drain_rsp_hdr: 0, payload_max: 0, record_size: 0, max_chunk: 0,
        bad_payload: 0, bad_filter: 0, bad_index: 0, bad_chunk: 0, magic: 0, header_size: 0, cap_trace_bit: 0,
        gate_arm_len: false, gate_addr_range: false, gate_io_mode: false, gate_trig_mode: false,
        gate_drain_start: false, gate_drain_want: false, last_flag: false,
        gate_status_len: false, gate_reset_len: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn model_arm(b: &WtwBuild, p0: u32) -> String {
    // 0 valid, 1 len!=15, 2 inverted range (enabled), 3 inverted range (disabled),
    // 4 io_mode bad, 5 trig_mode bad. Output: code + field id.
    let (code, field): (u64, u64) = match p0 {
        0 => (0, 0),
        1 => if b.gate_arm_len { (b.bad_payload, 0) } else { (0, 0) },
        2 => if b.gate_addr_range { (b.bad_payload, 1) } else { (0, 0) },
        3 => (0, 0),
        4 => if b.gate_io_mode { (b.bad_filter, 2) } else { (0, 0) },
        _ => if b.gate_trig_mode { (b.bad_filter, 3) } else { (0, 0) },
    };
    format!("0 {} {}", code, field)
}
fn model_drain(b: &WtwBuild, p0: u32) -> String {
    // ring count fixed at 100. Output: code n last
    let count: u64 = 100;
    let maxc = if b.max_chunk == 0 { 31 } else { b.max_chunk };
    let (start, want): (u64, u64) = match p0 {
        0 => (0, 0),
        1 => (90, 0),
        2 => (101, 0),
        3 => (0, maxc + 1),
        4 => (0, 5),
        _ => (100, 0),
    };
    if p0 == 2 && b.gate_drain_start {
        return format!("1 {} 0 0", b.bad_index);
    }
    if p0 == 3 && b.gate_drain_want {
        return format!("1 {} 0 0", b.bad_chunk);
    }
    let mut n = count.saturating_sub(start).min(maxc);
    if want != 0 && n > want { n = want; }
    let last = if b.last_flag && start + n == count { 1 } else { 0 };
    format!("1 0 {} {}", n, last)
}
fn model_status(b: &WtwBuild, p0: u32) -> String {
    match p0 {
        0 => format!("2 {}", (b.gate_status_len as u64) * b.status_len),
        1 => format!("2 {}", if b.gate_status_len { 0 } else { 55 }),
        2 => format!("2 {:08x}", b.magic),
        3 => format!("2 {}", b.header_size),
        4 => format!("2 {}", b.record_size),
        _ => format!("2 {}", 1u64 << b.cap_trace_bit),
    }
}
fn model_types(b: &WtwBuild, p0: u32) -> String {
    let v = match p0 {
        0 => b.t_arm,
        1 => b.t_status,
        2 => b.t_drain,
        3 => b.t_reset,
        4 => b.arm_len,
        _ => if b.gate_reset_len { b.bad_payload } else { 0 },
    };
    format!("3 {}", v)
}
fn model_line(b: &WtwBuild, inp: &WtwInput) -> String {
    match inp.kind {
        0 => model_arm(b, inp.p0),
        1 => model_drain(b, inp.p0),
        2 => model_status(b, inp.p0),
        _ => model_types(b, inp.p0),
    }
}
fn expected_line(inp: &WtwInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 0 0".into(), 1 => "0 64 0".into(), 2 => "0 64 1".into(), 3 => "0 0 0".into(), 4 => "0 65 2".into(), _ => "0 65 3".into() },
        1 => match inp.p0 { 0 => "1 0 31 0".into(), 1 => "1 0 10 1".into(), 2 => "1 66 0 0".into(), 3 => "1 67 0 0".into(), 4 => "1 0 5 0".into(), _ => "1 0 0 1".into() },
        2 => match inp.p0 { 0 => "2 56".into(), 1 => "2 0".into(), 2 => "2 32525441".into(), 3 => "2 48".into(), 4 => "2 8".into(), _ => "2 1024".into() },
        _ => match inp.p0 { 0 => "3 48".into(), 1 => "3 49".into(), 2 => "3 50".into(), 3 => "3 51".into(), 4 => "3 15".into(), _ => "3 64".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WtwMut {
    Clean, ArmLenGateDropped, AddrRangeGateDropped, IoModeGateDropped,
    TrigModeGateDropped, DrainStartGateDropped, DrainWantGateDropped,
    RecordSizeChanged, StatusLenGateDropped, HeaderMagicChanged,
    CapTraceBitChanged, LastFlagDropped, ResetLenGateDropped,
}
pub const WTW_MUTATIONS: [WtwMut; 12] = [
    WtwMut::ArmLenGateDropped, WtwMut::AddrRangeGateDropped, WtwMut::IoModeGateDropped,
    WtwMut::TrigModeGateDropped, WtwMut::DrainStartGateDropped, WtwMut::DrainWantGateDropped,
    WtwMut::RecordSizeChanged, WtwMut::StatusLenGateDropped, WtwMut::HeaderMagicChanged,
    WtwMut::CapTraceBitChanged, WtwMut::LastFlagDropped, WtwMut::ResetLenGateDropped,
];
impl WtwMut {
    pub fn tag(self) -> &'static str {
        match self {
            WtwMut::Clean => "clean", WtwMut::ArmLenGateDropped => "ArmLenGateDropped",
            WtwMut::AddrRangeGateDropped => "AddrRangeGateDropped", WtwMut::IoModeGateDropped => "IoModeGateDropped",
            WtwMut::TrigModeGateDropped => "TrigModeGateDropped", WtwMut::DrainStartGateDropped => "DrainStartGateDropped",
            WtwMut::DrainWantGateDropped => "DrainWantGateDropped", WtwMut::RecordSizeChanged => "RecordSizeChanged",
            WtwMut::StatusLenGateDropped => "StatusLenGateDropped", WtwMut::HeaderMagicChanged => "HeaderMagicChanged",
            WtwMut::CapTraceBitChanged => "CapTraceBitChanged", WtwMut::LastFlagDropped => "LastFlagDropped",
            WtwMut::ResetLenGateDropped => "ResetLenGateDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WtwMut::Clean => "clean",
            WtwMut::ArmLenGateDropped => "arm_len",
            WtwMut::AddrRangeGateDropped | WtwMut::IoModeGateDropped | WtwMut::TrigModeGateDropped => "arm_decode",
            WtwMut::DrainStartGateDropped | WtwMut::DrainWantGateDropped => "drain_gates",
            WtwMut::RecordSizeChanged => "drain_budget",
            WtwMut::StatusLenGateDropped => "status_parse",
            WtwMut::HeaderMagicChanged => "file_header",
            WtwMut::CapTraceBitChanged => "capability",
            WtwMut::LastFlagDropped => "drain_last",
            WtwMut::ResetLenGateDropped => "reset_gate",
        }
    }
    fn index(self) -> usize {
        if self == WtwMut::Clean { return 0; }
        WTW_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: WtwMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WtwMut::Clean, _) => Ok(src.to_string()),
        (WtwMut::ArmLenGateDropped, REL_SVC) => one(src,
            "    if (pl == NULL || out == NULL || len != WPU_TR_ARM_LEN)",
            "    if (pl == NULL || out == NULL)"),
        (WtwMut::AddrRangeGateDropped, REL_SVC) => one(src,
            "    if (f.addr_filter_en != 0 && f.addr_lo > f.addr_hi)",
            "    if (0)"),
        (WtwMut::IoModeGateDropped, REL_SVC) => one(src,
            "    if (pl[WPU_TR_ARM_OFF_IO_MODE] > (uint8_t)A2F_IO_EXCLUDE_C0XX)",
            "    if (0)"),
        (WtwMut::TrigModeGateDropped, REL_SVC) => one(src,
            "    if (pl[WPU_TR_ARM_OFF_TRIG_MODE] > (uint8_t)A2F_TRIG_WINDOW)",
            "    if (0)"),
        (WtwMut::DrainStartGateDropped, REL_SVC) => one(src,
            "    if (start > count) {", "    if (0) {"),
        (WtwMut::DrainWantGateDropped, REL_SVC) => one(src,
            "    if (want > (uint8_t)WPU_TR_DRAIN_MAX_RECORDS) {",
            "    if (0) {"),
        (WtwMut::RecordSizeChanged, REL_TRACE) => one(src,
            "#define A2F_RECORD_SIZE 8u", "#define A2F_RECORD_SIZE 16u"),
        (WtwMut::StatusLenGateDropped, REL_CORE) => one(src,
            "    if (!p || !out || len != WCTL_TR_STATUS_LEN)",
            "    if (!p || !out)"),
        (WtwMut::HeaderMagicChanged, REL_TRACE) => one(src,
            "#define A2F_MAGIC_U32   0x32525441u", "#define A2F_MAGIC_U32   0x32525442u"),
        (WtwMut::CapTraceBitChanged, REL_CORE) => one(src,
            "#define WCTL_CAP_TRACE (1u << 10)", "#define WCTL_CAP_TRACE (1u << 9)"),
        (WtwMut::LastFlagDropped, REL_SVC) => one(src,
            "    payload[6] = (uint8_t)((start + n) == count ? 1u : 0u);",
            "    payload[6] = 0u;"),
        (WtwMut::ResetLenGateDropped, REL_SVC) => one(src,
            "    if (len != 0u) {\n        return emit_err(svc, p, tx, WPU_TR_T_RESET, seq,\n                        WPU_TRST_BAD_PAYLOAD, NULL, 0u);\n    }",
            "    if (0) {\n        return emit_err(svc, p, tx, WPU_TR_T_RESET, seq,\n                        WPU_TRST_BAD_PAYLOAD, NULL, 0u);\n    }"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WtwRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_wtw(mode: WtwMut) -> Result<&'static WtwBuild, String> {
    static B: [OnceLock<Result<WtwBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_wtw(case: &WtwCase, mode: WtwMut) -> Result<WtwRun, String> {
    if !pins_ok() { return Err("wpu_trace_wsp_and_wpuctl_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_trace_wsp_and_wpuctl_contract: case out of support".into()); }
    let build = build_for_wtw(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wtw:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wtw:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WtwRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wtw_clean(case: &WtwCase, _mutate: bool) -> Result<WtwRun, String> { run_wtw(case, WtwMut::Clean) }
pub fn wtw_witness_case() -> WtwCase { WtwCase { inputs: crate::case::wtw_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WtwMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wtw_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wtw_audit_line(a: &WtwMutantAudit) -> String {
    format!("wtw: mutation {} killed={} sig={}", a.mutant, a.killed, wtw_sig_kind(&a.killed_by))
}
pub fn wtw_mutation_audit() -> Vec<WtwMutantAudit> {
    static A: OnceLock<Vec<WtwMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wtw_witness_case();
        WTW_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wtw(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WtwMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WtwMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wtw_witness_case();
        assert!(case.in_support());
        let r = run_wtw(&case, WtwMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wtw_mutation_audit();
        assert_eq!(audit.len(), WTW_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wtw_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wtw:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WtwCase { inputs: vec![
            WtwInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WtwInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wtw_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wtw_witness_case();
        for cand in crate::case::wtw_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
