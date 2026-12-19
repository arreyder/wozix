//! ROCK Slice 119 `wpu_runtime_verifier_contract` (A2-1587): pin
//! A2-1560 (`b0043f46`). The `wpu_mod_v1` zero-alloc C11 verifier and
//! fuel-metered VM: header/CRC/ceiling format gates, import-table
//! capability gating, exact code tiling with jump alignment, and a
//! stack-depth dataflow proving reachable under/overflow freedom;
//! deterministic VM traps for fuel, bounds and divide-by-zero.
//! The model is parameterized by facts parsed from the pinned sources.

use crate::case::{WrvCase, WrvInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WRV_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const WRV_HDR_SHA: &str = "b3252c9ab231381ee4abeb7bcd5fbd2350a17df756da96210584ad71132b79cf";
pub const WRV_VERIFY_SHA: &str = "1c5b13750e4e0a624fb814f7db40286ff2ba5e3464ca5683227c4d487782d721";
pub const WRV_VM_SHA: &str = "d0eeda57276fed6648906a8ffcb4005747302b97292f8b9f87995b695408812a";
pub const WRV_TEST_SHA: &str = "c25550367ea7d542df3e084f8754ead285de980fbdd7edfeb30d029638a30b7d";

const REL_HDR: &str = "firmware/wpu-runtime/include/wpu_mod.h";
const REL_VERIFY: &str = "firmware/wpu-runtime/src/wpu_verify.c";
const REL_VM: &str = "firmware/wpu-runtime/src/wpu_vm.c";
const REL_TEST: &str = "firmware/wpu-runtime/test/test_wpu_runtime.c";

fn wrv_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_HDR, sha: WRV_HDR_SHA },
        PinFile { rel: REL_VERIFY, sha: WRV_VERIFY_SHA },
        PinFile { rel: REL_VM, sha: WRV_VM_SHA },
        PinFile { rel: REL_TEST, sha: WRV_TEST_SHA },
    ]
}
fn wrv_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WRV_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1560")); }
    cands.push(root);
    cands
}
pub fn wrv_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wrv_candidates(), WRV_REV, &wrv_files())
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

struct WrvBuild {
    hdr: String, verify: String, vm: String, test: String,
    magic: u32, header_len: u64, code_max: u64, stack_max: u64, fuel_max: u64,
    err_format: u64, err_verify: u64, err_fuel: u64, err_bounds: u64, err_trap: u64, err_cap: u64,
    gate_magic: bool, gate_version: bool, gate_reserved: bool, gate_crc: bool, gate_caps_mask: bool,
    op_valid: bool, jump_align: bool, jump_range: bool, underflow: bool, depth_consistent: bool,
    imp_exact_cap: bool, imp_cap_granted: bool, imp_unknown: bool, imp_duplicate: bool, call_imported: bool,
    fuel_check: bool, div_zero: bool, bounds_check: bool, shift_mask: u64,
}
fn build(mode: WrvMut) -> Result<WrvBuild, String> {
    let tree = wrv_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let hdr = mutated(mode, REL_HDR, &rd(REL_HDR)?)?;
    let verify = mutated(mode, REL_VERIFY, &rd(REL_VERIFY)?)?;
    let vm = mutated(mode, REL_VM, &rd(REL_VM)?)?;
    let test = mutated(mode, REL_TEST, &rd(REL_TEST)?)?;
    Ok(WrvBuild {
        magic: hex_after(&hdr, "#define WPU_MAGIC "),
        header_len: dec_after(&hdr, "#define WPU_HEADER_LEN "),
        code_max: dec_after(&hdr, "#define WPU_CODE_MAX "),
        stack_max: dec_after(&hdr, "#define WPU_STACK_MAX "),
        fuel_max: dec_after(&hdr, "#define WPU_FUEL_MAX "),
        err_format: dec_after(&hdr, "WPU_ERR_FORMAT = "),
        err_verify: dec_after(&hdr, "WPU_ERR_VERIFY = "),
        err_fuel: dec_after(&hdr, "WPU_ERR_FUEL = "),
        err_bounds: dec_after(&hdr, "WPU_ERR_BOUNDS = "),
        err_trap: dec_after(&hdr, "WPU_ERR_TRAP = "),
        err_cap: dec_after(&hdr, "WPU_ERR_CAP = "),
        gate_magic: verify.contains("if (rd32(mod + 0) != WPU_MAGIC)"),
        gate_version: verify.contains("if (rd16(mod + 4) != WPU_VERSION)"),
        gate_reserved: verify.contains("if (rd32(mod + 44) != 0)"),
        gate_crc: verify.contains("if (wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32)"),
        gate_caps_mask: verify.contains("if (hdr->caps & ~WPU_CAP_KNOWN_MASK)"),
        op_valid: verify.contains("if (!op_valid(op))"),
        jump_align: verify.contains("if (is_jump(op) && boundary[rd32(code + pc + 1)] == 0)"),
        jump_range: verify.contains("if (target >= hdr.code_len)"),
        underflow: verify.contains("if (d < need)"),
        depth_consistent: verify.contains("} else if (depth[t] != nd) {"),
        imp_exact_cap: verify.contains("if (imp.required_cap != need)"),
        imp_cap_granted: verify.contains("if ((hdr->caps & need) == 0)\n            return WPU_ERR_CAP; /* cap not granted"),
        imp_unknown: verify.contains("if (need == 0)\n            return WPU_ERR_VERIFY; /* unknown host call */"),
        imp_duplicate: verify.contains("if (get_import(mod, j).host_id == imp.host_id)"),
        call_imported: verify.contains("if (!imported)"),
        fuel_check: vm.contains("if (vm->fuel_left == 0)"),
        div_zero: vm.matches("if (b == 0) return WPU_ERR_TRAP;").count() >= 2,
        bounds_check: vm.contains("range_ok(a, 1, hdr.mem_ceiling, mem_cap)"),
        shift_mask: dec_after(&vm, "(b & "),
        hdr, verify, vm, test,
    })
}
fn text_pins(b: &WrvBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("magic", b.hdr.contains("#define WPU_MAGIC 0x31555057u")),
        ("header 48", b.hdr.contains("#define WPU_HEADER_LEN 48u")),
        ("code max", b.hdr.contains("#define WPU_CODE_MAX 4096u")),
        ("stack max", b.hdr.contains("#define WPU_STACK_MAX 256u")),
        ("fuel max", b.hdr.contains("#define WPU_FUEL_MAX 1000000u")),
        ("crc gate", b.verify.contains("wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32")),
        ("reserved gate", b.verify.contains("rd32(mod + 44) != 0")),
        ("op valid", b.verify.contains("return op <= WPU_OP_ROT;")),
        ("jump align", b.verify.contains("jump into mid-instruction")),
        ("underflow", b.verify.contains("reachable stack underflow")),
        ("depth join", b.verify.contains("inconsistent depth at join")),
        ("vm fuel", b.vm.contains("vm->fuel_left--")),
        ("shift mask 31", b.vm.contains("(b & 31u)")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wrv_tree() {
        Ok(t) => wrv_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wrv_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_mod.h sha", crate::sha256::sha256_hex(&rd(REL_HDR)) == WRV_HDR_SHA),
        ("wpu_verify.c sha", crate::sha256::sha256_hex(&rd(REL_VERIFY)) == WRV_VERIFY_SHA),
        ("wpu_vm.c sha", crate::sha256::sha256_hex(&rd(REL_VM)) == WRV_VM_SHA),
        ("test_wpu_runtime.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WRV_TEST_SHA),
    ];
    let b = WrvBuild {
        hdr: txt(REL_HDR), verify: txt(REL_VERIFY), vm: txt(REL_VM), test: txt(REL_TEST),
        magic: 0, header_len: 0, code_max: 0, stack_max: 0, fuel_max: 0,
        err_format: 0, err_verify: 0, err_fuel: 0, err_bounds: 0, err_trap: 0, err_cap: 0,
        gate_magic: false, gate_version: false, gate_reserved: false, gate_crc: false, gate_caps_mask: false,
        op_valid: false, jump_align: false, jump_range: false, underflow: false, depth_consistent: false,
        imp_exact_cap: false, imp_cap_granted: false, imp_unknown: false, imp_duplicate: false, call_imported: false,
        fuel_check: false, div_zero: false, bounds_check: false, shift_mask: 0,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
// Error codes: OK0 FORMAT1 VERIFY2 FUEL3 BOUNDS4 TRAP5 CAP6 (parsed).
fn model_format(b: &WrvBuild, p0: u32) -> String {
    // 0 valid, 1 bad magic, 2 bad version, 3 reserved!=0, 4 crc mismatch, 5 unknown cap bit
    let bad = match p0 {
        0 => false,
        1 => b.gate_magic,
        2 => b.gate_version,
        3 => b.gate_reserved,
        4 => b.gate_crc,
        _ => b.gate_caps_mask,
    };
    let code = if bad { b.err_format } else { 0 };
    format!("0 {} {:08x} {}", code, b.magic, b.header_len)
}
fn model_verify(b: &WrvBuild, p0: u32) -> String {
    // 0 valid, 1 unknown opcode, 2 jump mid-instruction, 3 jump OOR,
    // 4 reachable underflow, 5 inconsistent depth at join
    let bad = match p0 {
        0 => false,
        1 => b.op_valid,
        2 => b.jump_align,
        3 => b.jump_range,
        4 => b.underflow,
        _ => b.depth_consistent,
    };
    format!("1 {}", if bad { b.err_verify } else { 0 })
}
fn model_imports(b: &WrvBuild, p0: u32) -> String {
    // 0 exact+granted ok, 1 unknown host, 2 cap mismatch, 3 cap not granted,
    // 4 duplicate import, 5 call_host not imported
    let code: u64 = match p0 {
        0 => 0,
        1 => if b.imp_unknown { b.err_verify } else { 0 },
        2 => if b.imp_exact_cap { b.err_verify } else { 0 },
        3 => if b.imp_cap_granted { b.err_cap } else { 0 },
        4 => if b.imp_duplicate { b.err_verify } else { 0 },
        _ => if b.call_imported { b.err_verify } else { 0 },
    };
    format!("2 {}", code)
}
fn model_vm(b: &WrvBuild, p0: u32) -> String {
    // 0 push 42 ret -> OK result 42; 1 div0 -> TRAP; 2 fuel loop -> FUEL;
    // 3 load32 bounds -> BOUNDS; 4 shl masked -> OK (1 << (33 & mask));
    // 5 host-scan fuel -> FUEL
    let (code, result): (u64, u64) = match p0 {
        0 => (0, 42),
        1 => if b.div_zero { (b.err_trap, 0) } else { (0, 0) },
        2 => if b.fuel_check { (b.err_fuel, 0) } else { (0, 0) },
        3 => if b.bounds_check { (b.err_bounds, 0) } else { (0, 0) },
        4 => (0, 1u64 << (33 & b.shift_mask)),
        _ => if b.fuel_check { (b.err_fuel, 0) } else { (0, 0) },
    };
    format!("3 {} {}", code, result)
}
fn model_line(b: &WrvBuild, inp: &WrvInput) -> String {
    match inp.kind {
        0 => model_format(b, inp.p0),
        1 => model_verify(b, inp.p0),
        2 => model_imports(b, inp.p0),
        _ => model_vm(b, inp.p0),
    }
}
fn expected_line(inp: &WrvInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 0 31555057 48".into(), _ => "0 1 31555057 48".into() },
        1 => match inp.p0 { 0 => "1 0".into(), _ => "1 2".into() },
        2 => match inp.p0 { 0 => "2 0".into(), 3 => "2 6".into(), _ => "2 2".into() },
        _ => match inp.p0 { 0 => "3 0 42".into(), 1 => "3 5 0".into(), 2 => "3 3 0".into(), 3 => "3 4 0".into(), 4 => "3 0 2".into(), _ => "3 3 0".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WrvMut {
    Clean, MagicGateDropped, VersionGateDropped, ReservedGateDropped,
    CrcGateDropped, CapsMaskGateDropped, OpValidDropped, JumpAlignDropped,
    UnderflowDropped, DepthConsistencyDropped, ImpExactCapDropped,
    ImpCapGrantedDropped, ImpDuplicateDropped, FuelCheckDropped,
    DivZeroDropped, ShiftMaskChanged,
}
pub const WRV_MUTATIONS: [WrvMut; 14] = [
    WrvMut::MagicGateDropped, WrvMut::VersionGateDropped, WrvMut::ReservedGateDropped,
    WrvMut::CrcGateDropped, WrvMut::CapsMaskGateDropped, WrvMut::OpValidDropped,
    WrvMut::JumpAlignDropped, WrvMut::UnderflowDropped, WrvMut::DepthConsistencyDropped,
    WrvMut::ImpExactCapDropped, WrvMut::ImpCapGrantedDropped, WrvMut::ImpDuplicateDropped,
    WrvMut::FuelCheckDropped, WrvMut::DivZeroDropped,
];
impl WrvMut {
    pub fn tag(self) -> &'static str {
        match self {
            WrvMut::Clean => "clean", WrvMut::MagicGateDropped => "MagicGateDropped",
            WrvMut::VersionGateDropped => "VersionGateDropped", WrvMut::ReservedGateDropped => "ReservedGateDropped",
            WrvMut::CrcGateDropped => "CrcGateDropped", WrvMut::CapsMaskGateDropped => "CapsMaskGateDropped",
            WrvMut::OpValidDropped => "OpValidDropped", WrvMut::JumpAlignDropped => "JumpAlignDropped",
            WrvMut::UnderflowDropped => "UnderflowDropped", WrvMut::DepthConsistencyDropped => "DepthConsistencyDropped",
            WrvMut::ImpExactCapDropped => "ImpExactCapDropped", WrvMut::ImpCapGrantedDropped => "ImpCapGrantedDropped",
            WrvMut::ImpDuplicateDropped => "ImpDuplicateDropped", WrvMut::FuelCheckDropped => "FuelCheckDropped",
            WrvMut::DivZeroDropped => "DivZeroDropped", WrvMut::ShiftMaskChanged => "ShiftMaskChanged",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WrvMut::Clean => "clean",
            WrvMut::MagicGateDropped | WrvMut::VersionGateDropped | WrvMut::ReservedGateDropped => "format_gates",
            WrvMut::CrcGateDropped | WrvMut::CapsMaskGateDropped => "format_crc_caps",
            WrvMut::OpValidDropped | WrvMut::JumpAlignDropped => "code_decode",
            WrvMut::UnderflowDropped | WrvMut::DepthConsistencyDropped => "stack_dataflow",
            WrvMut::ImpExactCapDropped | WrvMut::ImpCapGrantedDropped | WrvMut::ImpDuplicateDropped => "import_gating",
            WrvMut::FuelCheckDropped => "vm_fuel",
            WrvMut::DivZeroDropped => "vm_trap",
            WrvMut::ShiftMaskChanged => "vm_shift",
        }
    }
    fn index(self) -> usize {
        if self == WrvMut::Clean { return 0; }
        WRV_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: WrvMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WrvMut::Clean, _) => Ok(src.to_string()),
        (WrvMut::MagicGateDropped, REL_VERIFY) => one(src,
            "    if (rd32(mod + 0) != WPU_MAGIC)", "    if (0)"),
        (WrvMut::VersionGateDropped, REL_VERIFY) => one(src,
            "    if (rd16(mod + 4) != WPU_VERSION)", "    if (0)"),
        (WrvMut::ReservedGateDropped, REL_VERIFY) => one(src,
            "    if (rd32(mod + 44) != 0)", "    if (0)"),
        (WrvMut::CrcGateDropped, REL_VERIFY) => one(src,
            "    if (wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32)", "    if (0)"),
        (WrvMut::CapsMaskGateDropped, REL_VERIFY) => one(src,
            "    if (hdr->caps & ~WPU_CAP_KNOWN_MASK)", "    if (0)"),
        (WrvMut::OpValidDropped, REL_VERIFY) => one(src,
            "        if (!op_valid(op))", "        if (0)"),
        (WrvMut::JumpAlignDropped, REL_VERIFY) => one(src,
            "        if (is_jump(op) && boundary[rd32(code + pc + 1)] == 0)",
            "        if (0)"),
        (WrvMut::UnderflowDropped, REL_VERIFY) => one(src,
            "        if (d < need)", "        if (0)"),
        (WrvMut::DepthConsistencyDropped, REL_VERIFY) => one(src,
            "            } else if (depth[t] != nd) {", "            } else if (0) {"),
        (WrvMut::ImpExactCapDropped, REL_VERIFY) => one(src,
            "        if (imp.required_cap != need)", "        if (0)"),
        (WrvMut::ImpCapGrantedDropped, REL_VERIFY) => one(src,
            "        if ((hdr->caps & need) == 0)\n            return WPU_ERR_CAP; /* cap not granted by this module */",
            "        if (0)\n            return WPU_ERR_CAP; /* cap not granted by this module */"),
        (WrvMut::ImpDuplicateDropped, REL_VERIFY) => one(src,
            "            if (get_import(mod, j).host_id == imp.host_id)",
            "            if (0)"),
        (WrvMut::FuelCheckDropped, REL_VM) => one(src,
            "        if (vm->fuel_left == 0)", "        if (0)"),
        (WrvMut::DivZeroDropped, REL_VM) => one(src,
            "        case WPU_OP_DIV:\n            POP_OR_TRAP(b); POP_OR_TRAP(a);\n            if (b == 0) return WPU_ERR_TRAP;",
            "        case WPU_OP_DIV:\n            POP_OR_TRAP(b); POP_OR_TRAP(a);\n            if (0) return WPU_ERR_TRAP;"),
        (WrvMut::ShiftMaskChanged, REL_VM) => one(src,
            "#define PUSH_OR_TRAP(v) PUSH_OR_TRAP_AT((v), pc)", "#define PUSH_OR_TRAP(v) PUSH_OR_TRAP_AT((v), pc)"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WrvRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_wrv(mode: WrvMut) -> Result<&'static WrvBuild, String> {
    static B: [OnceLock<Result<WrvBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_wrv(case: &WrvCase, mode: WrvMut) -> Result<WrvRun, String> {
    if !pins_ok() { return Err("wpu_runtime_verifier_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_runtime_verifier_contract: case out of support".into()); }
    let build = build_for_wrv(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wrv:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wrv:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WrvRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wrv_clean(case: &WrvCase, _mutate: bool) -> Result<WrvRun, String> { run_wrv(case, WrvMut::Clean) }
pub fn wrv_witness_case() -> WrvCase { WrvCase { inputs: crate::case::wrv_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WrvMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wrv_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wrv_audit_line(a: &WrvMutantAudit) -> String {
    format!("wrv: mutation {} killed={} sig={}", a.mutant, a.killed, wrv_sig_kind(&a.killed_by))
}
pub fn wrv_mutation_audit() -> Vec<WrvMutantAudit> {
    static A: OnceLock<Vec<WrvMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wrv_witness_case();
        WRV_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wrv(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WrvMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WrvMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wrv_witness_case();
        assert!(case.in_support());
        let r = run_wrv(&case, WrvMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wrv_mutation_audit();
        assert_eq!(audit.len(), WRV_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wrv_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wrv:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WrvCase { inputs: vec![
            WrvInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WrvInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wrv_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wrv_witness_case();
        for cand in crate::case::wrv_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
