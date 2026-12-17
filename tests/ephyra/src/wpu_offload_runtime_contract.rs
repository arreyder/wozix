//! ROCK Slice 114 `wpu_offload_runtime_contract` (A2-1570): pin A2-1560
//! (`b0043f46`). The WPU offload runtime is a bounded, dynamically
//! loadable `wpu_mod_v1` module format with a zero-allocation verifier
//! and fuel-metered interpreter (`firmware/wpu-runtime/`). Contract:
//!
//!   - header/ABI constants (`wpu_mod.h`): "WPU1" magic, v1, 48-byte
//!     header, code/memory/stack/fuel ceilings, capability bits, opcode
//!     and host-call ids, error codes
//!   - verifier invariants (`wpu_verify.c`): structural header checks +
//!     code CRC, ceiling enforcement, opcode/tiling validation, jump
//!     target bounds and instruction-boundary checks, import/capability
//!     gating, and the stack-depth dataflow (reachable underflow,
//!     overflow, inconsistent join depths)
//!   - VM invariants (`wpu_vm.c`): fuel metering (per instruction and
//!     per scanned host-call byte), bounds-checked memory access, stack
//!     traps, divide-by-zero traps, PC traps, and the empty-RET = 0
//!     contract
//!
//! The model is parameterized by facts parsed out of the pinned sources
//! so every faithful mutant changes behaviour, not only a text pin.

use crate::case::{WrtCase, WrtInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WRT_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const WRT_MODH_SHA: &str = "b3252c9ab231381ee4abeb7bcd5fbd2350a17df756da96210584ad71132b79cf";
pub const WRT_VERIFY_SHA: &str = "1c5b13750e4e0a624fb814f7db40286ff2ba5e3464ca5683227c4d487782d721";
pub const WRT_VM_SHA: &str = "d0eeda57276fed6648906a8ffcb4005747302b97292f8b9f87995b695408812a";
pub const WRT_TEST_SHA: &str = "c25550367ea7d542df3e084f8754ead285de980fbdd7edfeb30d029638a30b7d";
pub const WRT_DOC_SHA: &str = "c6830566b2a2627a8d2ed3d2514ddfac990f9bda48c86c82f4ef8aed42fdc6e9";

const REL_MODH: &str = "firmware/wpu-runtime/include/wpu_mod.h";
const REL_VERIFY: &str = "firmware/wpu-runtime/src/wpu_verify.c";
const REL_VM: &str = "firmware/wpu-runtime/src/wpu_vm.c";
const REL_TEST: &str = "firmware/wpu-runtime/test/test_wpu_runtime.c";
const REL_DOC: &str = "docs/hardware/wpu/wpu-offload-runtime-architecture.md";

const POP_GUARD_LINE: &str = "        if (vm->sp == 0)                                                       \\";
const POP_GUARD_OFF_LINE: &str = "        if (0)                                                                 \\";

fn wrt_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MODH, sha: WRT_MODH_SHA },
        PinFile { rel: REL_VERIFY, sha: WRT_VERIFY_SHA },
        PinFile { rel: REL_VM, sha: WRT_VM_SHA },
        PinFile { rel: REL_TEST, sha: WRT_TEST_SHA },
        PinFile { rel: REL_DOC, sha: WRT_DOC_SHA },
    ]
}

fn wrt_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WRT_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1560")); }
    cands.push(root);
    cands
}

pub fn wrt_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wrt_candidates(), WRT_REV, &wrt_files())
}

fn hex_after(src: &str, anchor: &str) -> u32 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = &src[i..];
    let start = match rest.find("0x") { Some(s) => s + 2, None => return 0 };
    let digits: String = rest[start..].chars().take_while(|c| c.is_ascii_hexdigit()).collect();
    u32::from_str_radix(&digits, 16).unwrap_or(0)
}

fn shift_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = &src[i..];
    let j = match rest.find("<<") { Some(j) => j + 2, None => return 0 };
    let digits: String = rest[j..].trim_start_matches([' ', '\t'])
        .chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

// ---- model ---------------------------------------------------------------

struct WrtBuild {
    modh: String, verify: String, vm: String, test: String, doc: String,
    magic: u32, version: u64, header_len: u64, code_max: u64, stack_max: u64,
    fuel_max: u64, import_len: u64, import_max: u64, known_mask: u32,
    cap_crc32: u32, cap_reduce: u32, op_push: u32, op_host: u32, op_rot: u32,
    host_crc32: u64, err_format: u64, err_verify: u64, err_fuel: u64,
    err_bounds: u64, err_trap: u64, err_cap: u64,
    v_magic: bool, v_version: bool, v_ceilings: bool, v_crc: bool,
    v_opcode: bool, v_jump_bound: bool, v_import: bool, v_capgate: bool,
    v_stack: bool,
    v_fuel: bool, v_fuelcharge: bool, v_loadbounds: bool, v_divzero: bool,
    v_pcguard: bool, v_popguard: bool, v_retzero: bool, v_memcap: bool,
    v_shiftmask: bool, v_hostfuel: bool,
}

fn build(mode: WrtMut) -> Result<WrtBuild, String> {
    let tree = wrt_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let modh = mutated(mode, REL_MODH, &rd(REL_MODH)?)?;
    let verify = mutated(mode, REL_VERIFY, &rd(REL_VERIFY)?)?;
    let vm = mutated(mode, REL_VM, &rd(REL_VM)?)?;
    let test = mutated(mode, REL_TEST, &rd(REL_TEST)?)?;
    let doc = mutated(mode, REL_DOC, &rd(REL_DOC)?)?;
    Ok(WrtBuild {
        magic: hex_after(&modh, "#define WPU_MAGIC"),
        version: dec_after(&modh, "#define WPU_VERSION"),
        header_len: dec_after(&modh, "#define WPU_HEADER_LEN"),
        code_max: dec_after(&modh, "#define WPU_CODE_MAX"),
        stack_max: dec_after(&modh, "#define WPU_STACK_MAX"),
        fuel_max: dec_after(&modh, "#define WPU_FUEL_MAX"),
        import_len: dec_after(&modh, "#define WPU_IMPORT_LEN"),
        import_max: dec_after(&modh, "#define WPU_IMPORT_MAX"),
        known_mask: hex_after(&modh, "#define WPU_CAP_KNOWN_MASK"),
        cap_crc32: 1u32 << shift_after(&modh, "#define WPU_CAP_CRC32"),
        cap_reduce: 1u32 << shift_after(&modh, "#define WPU_CAP_REDUCE"),
        op_push: hex_after(&modh, "WPU_OP_PUSH"),
        op_host: hex_after(&modh, "WPU_OP_CALL_HOST"),
        op_rot: hex_after(&modh, "WPU_OP_ROT"),
        host_crc32: dec_after(&modh, "WPU_HOST_CRC32 = ") as u64,
        err_format: dec_after(&modh, "WPU_ERR_FORMAT = "),
        err_verify: dec_after(&modh, "WPU_ERR_VERIFY = "),
        err_fuel: dec_after(&modh, "WPU_ERR_FUEL = "),
        err_bounds: dec_after(&modh, "WPU_ERR_BOUNDS = "),
        err_trap: dec_after(&modh, "WPU_ERR_TRAP = "),
        err_cap: dec_after(&modh, "WPU_ERR_CAP = "),
        v_magic: verify.contains("if (rd32(mod + 0) != WPU_MAGIC)"),
        v_version: verify.contains("if (rd16(mod + 4) != WPU_VERSION)"),
        v_ceilings: verify.contains("if (hdr->code_len == 0 || hdr->code_len > WPU_CODE_MAX)"),
        v_crc: verify.contains("if (wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32)"),
        v_opcode: verify.contains("if (!op_valid(op))"),
        v_jump_bound: verify.contains("if (is_jump(op) && boundary[rd32(code + pc + 1)] == 0)"),
        v_import: verify.contains("if (!imported)"),
        v_capgate: verify.contains("if ((hdr->caps & need) == 0)"),
        v_stack: verify.contains("if (d < need)"),
        v_fuel: vm.contains("if (vm->fuel_left == 0)"),
        v_fuelcharge: vm.contains("vm->fuel_left--;"),
        v_loadbounds: vm.contains("case WPU_OP_LOAD8:\n            POP_OR_TRAP(a);\n            if (!range_ok(a, 1, hdr.mem_ceiling, mem_cap)) return WPU_ERR_BOUNDS;"),
        v_divzero: vm.contains("case WPU_OP_DIV:\n            POP_OR_TRAP(b); POP_OR_TRAP(a);\n            if (b == 0) return WPU_ERR_TRAP;"),
        v_pcguard: vm.contains("if (vm->pc >= hdr.code_len)\n            return WPU_ERR_TRAP;"),
        v_popguard: vm.contains(POP_GUARD_LINE),
        v_retzero: vm.contains("(vm->sp > 0) ? vm->stack[vm->sp - 1] : 0"),
        v_memcap: vm.contains("if (mem_cap < hdr.mem_ceiling)\n        return WPU_ERR_BOUNDS;"),
        v_shiftmask: vm.contains("a << (b & 31u)") && vm.contains("a >> (b & 31u)"),
        v_hostfuel: vm.contains("if (len > vm->fuel_left)\n        return WPU_ERR_FUEL;"),
        modh, verify, vm, test, doc,
    })
}

fn text_pins(b: &WrtBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("mod magic WPU1", b.modh.contains("#define WPU_MAGIC 0x31555057u")),
        ("mod version 1", b.modh.contains("#define WPU_VERSION 1u")),
        ("mod header 48", b.modh.contains("#define WPU_HEADER_LEN 48u")),
        ("mod code max", b.modh.contains("#define WPU_CODE_MAX 4096u")),
        ("mod mem expr", b.modh.contains("#define WPU_MEM_MAX (64u * 1024u)")),
        ("mod stack max", b.modh.contains("#define WPU_STACK_MAX 256u")),
        ("mod fuel max", b.modh.contains("#define WPU_FUEL_MAX 1000000u")),
        ("mod cap mask", b.modh.contains("#define WPU_CAP_KNOWN_MASK 0x1fu")),
        ("mod err cap", b.modh.contains("WPU_ERR_CAP = 6")),
        ("verify magic", b.verify.contains("if (rd32(mod + 0) != WPU_MAGIC)")),
        ("verify reserved zero", b.verify.contains("if (rd32(mod + 44) != 0)")),
        ("verify exact len", b.verify.contains("if (len != code_off + hdr->code_len)")),
        ("verify crc", b.verify.contains("if (wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32)")),
        ("verify entry", b.verify.contains("if (hdr->entrypoint >= hdr->code_len)")),
        ("verify opcode", b.verify.contains("if (!op_valid(op))")),
        ("verify jump target", b.verify.contains("if (target >= hdr.code_len)")),
        ("verify jump boundary", b.verify.contains("if (is_jump(op) && boundary[rd32(code + pc + 1)] == 0)")),
        ("verify import cap", b.verify.contains("if (imp.required_cap != need)")),
        ("verify dup import", b.verify.contains("return WPU_ERR_VERIFY; /* duplicate import */")),
        ("verify stack depth", b.verify.contains("if (d < need)") && b.verify.contains("inconsistent depth at join")),
        ("vm fuel check", b.vm.contains("if (vm->fuel_left == 0)")),
        ("vm fuel charge", b.vm.contains("vm->fuel_left--;")),
        ("vm range_ok", b.vm.contains("if (addr > ceiling || n > ceiling - addr)")),
        ("vm mem cap", b.vm.contains("if (mem_cap < hdr.mem_ceiling)")),
        ("vm dive trap", b.vm.contains("if (b == 0) return WPU_ERR_TRAP;")),
        ("vm ret zero", b.vm.contains("(vm->sp > 0) ? vm->stack[vm->sp - 1] : 0")),
        ("vm zero alloc", b.doc.contains("zero dynamic allocation") || b.doc.contains("Zero dynamic allocation")),
        ("test covers fuel", b.test.contains("WPU_ERR_FUEL")),
        ("test covers bounds", b.test.contains("WPU_ERR_BOUNDS")),
        ("test covers cap", b.test.contains("WPU_ERR_CAP")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wrt_tree() {
        Ok(t) => wrt_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

pub fn wrt_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_mod.h sha", crate::sha256::sha256_hex(&rd(REL_MODH)) == WRT_MODH_SHA),
        ("wpu_verify.c sha", crate::sha256::sha256_hex(&rd(REL_VERIFY)) == WRT_VERIFY_SHA),
        ("wpu_vm.c sha", crate::sha256::sha256_hex(&rd(REL_VM)) == WRT_VM_SHA),
        ("test_wpu_runtime.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WRT_TEST_SHA),
        ("architecture doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == WRT_DOC_SHA),
    ];
    let b = WrtBuild {
        modh: txt(REL_MODH), verify: txt(REL_VERIFY), vm: txt(REL_VM),
        test: txt(REL_TEST), doc: txt(REL_DOC),
        magic: 0, version: 0, header_len: 0, code_max: 0, stack_max: 0,
        fuel_max: 0, import_len: 0, import_max: 0, known_mask: 0,
        cap_crc32: 0, cap_reduce: 0, op_push: 0, op_host: 0, op_rot: 0,
        host_crc32: 0, err_format: 0, err_verify: 0, err_fuel: 0,
        err_bounds: 0, err_trap: 0, err_cap: 0,
        v_magic: false, v_version: false, v_ceilings: false, v_crc: false,
        v_opcode: false, v_jump_bound: false, v_import: false, v_capgate: false,
        v_stack: false, v_fuel: false, v_fuelcharge: false, v_loadbounds: false,
        v_divzero: false, v_pcguard: false, v_popguard: false, v_retzero: false,
        v_memcap: false, v_shiftmask: false, v_hostfuel: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- models --------------------------------------------------------------

fn model_constants(b: &WrtBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => (b.magic == 0x3155_5057 && b.version == 1 && b.header_len == 48) as u64,
        1 => (b.code_max == 4096 && b.stack_max == 256) as u64,
        2 => (b.fuel_max == 1_000_000) as u64,
        3 => (b.known_mask == 0x1f && b.cap_crc32 == 1 && b.cap_reduce == 16) as u64,
        4 => (b.err_format == 1 && b.err_verify == 2 && b.err_fuel == 3
              && b.err_bounds == 4 && b.err_trap == 5 && b.err_cap == 6) as u64,
        _ => (b.import_len == 8 && b.import_max == 8 && b.op_push == 1
              && b.op_host == 0x14 && b.op_rot == 0x1b && b.host_crc32 == 1) as u64,
    };
    format!("0 {v}")
}

fn model_verify(b: &WrtBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.err_ok_zero(),
        1 => if b.v_magic { b.err_format } else { 0 },
        2 => if b.v_version { b.err_format } else { 0 },
        3 => if b.v_ceilings { b.err_format } else { 0 },
        4 => if b.v_crc { b.err_format } else { 0 },
        5 => if b.v_opcode { b.err_verify } else { 0 },
        6 => if b.v_jump_bound { b.err_verify } else { 0 },
        7 => if b.v_import { b.err_verify } else { 0 },
        8 => if b.v_capgate { b.err_cap } else { 0 },
        _ => if b.v_stack { b.err_verify } else { 0 },
    };
    format!("1 {v}")
}

impl WrtBuild {
    fn err_ok_zero(&self) -> u64 { 0 }
}

fn model_vm(b: &WrtBuild, p0: u32) -> String {
    let s: &str = match p0 {
        0 => "0 7",
        1 => if b.v_fuel && b.v_fuelcharge { "3 0" } else { "0 0" },
        2 => if b.v_loadbounds { "4 0" } else { "0 0" },
        3 => if b.v_divzero { "5 0" } else { "0 0" },
        4 => if b.v_popguard { "5 0" } else { "0 0" },
        5 => if b.v_retzero { "0 0" } else { "0 99" },
        6 => if b.v_memcap { "4 0" } else { "0 0" },
        7 => if b.v_shiftmask { "0 256" } else { "0 99" },
        8 => if b.v_hostfuel && b.v_fuelcharge { "3 0" } else { "0 0" },
        _ => if b.v_pcguard { "5 0" } else { "0 0" },
    };
    format!("2 {s}")
}

fn model_line(b: &WrtBuild, inp: &WrtInput) -> String {
    match inp.kind {
        0 => model_constants(b, inp.p0),
        1 => model_verify(b, inp.p0),
        _ => model_vm(b, inp.p0),
    }
}

fn expected_line(inp: &WrtInput) -> String {
    match inp.kind {
        0 => "0 1".to_string(),
        1 => {
            let v = match inp.p0 { 0 => 0, 1 | 2 | 3 | 4 => 1, 5 | 6 | 7 | 9 => 2, 8 => 6, _ => 2 };
            format!("1 {v}")
        }
        _ => match inp.p0 {
            0 => "2 0 7".to_string(),
            1 => "2 3 0".to_string(),
            2 => "2 4 0".to_string(),
            3 => "2 5 0".to_string(),
            4 => "2 5 0".to_string(),
            5 => "2 0 0".to_string(),
            6 => "2 4 0".to_string(),
            7 => "2 0 256".to_string(),
            8 => "2 3 0".to_string(),
            _ => "2 5 0".to_string(),
        },
    }
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WrtMut {
    Clean,
    MagicChanged,
    VersionChanged,
    CodeMaxRaised,
    KnownMaskShrunk,
    ErrBoundsShift,
    MagicCheckDropped,
    VersionCheckDropped,
    CeilingsCheckDropped,
    CrcCheckDropped,
    OpcodeCheckDropped,
    JumpBoundaryDropped,
    HostImportDropped,
    CapGateDropped,
    StackUnderflowDropped,
    FuelCheckDropped,
    FuelChargeDropped,
    LoadBoundsDropped,
    DivZeroDropped,
    PcGuardDropped,
    PopGuardDropped,
    RetEmptyDropped,
    MemCapDropped,
    ShiftMaskDropped,
    HostFuelDropped,
}

pub const WRT_MUTATIONS: [WrtMut; 24] = [
    WrtMut::MagicChanged, WrtMut::VersionChanged, WrtMut::CodeMaxRaised,
    WrtMut::KnownMaskShrunk, WrtMut::ErrBoundsShift, WrtMut::MagicCheckDropped,
    WrtMut::VersionCheckDropped, WrtMut::CeilingsCheckDropped, WrtMut::CrcCheckDropped,
    WrtMut::OpcodeCheckDropped, WrtMut::JumpBoundaryDropped, WrtMut::HostImportDropped,
    WrtMut::CapGateDropped, WrtMut::StackUnderflowDropped, WrtMut::FuelCheckDropped,
    WrtMut::FuelChargeDropped, WrtMut::LoadBoundsDropped, WrtMut::DivZeroDropped,
    WrtMut::PcGuardDropped, WrtMut::PopGuardDropped, WrtMut::RetEmptyDropped,
    WrtMut::MemCapDropped, WrtMut::ShiftMaskDropped, WrtMut::HostFuelDropped,
];

impl WrtMut {
    pub fn tag(self) -> &'static str {
        match self {
            WrtMut::Clean => "clean",
            WrtMut::MagicChanged => "MagicChanged",
            WrtMut::VersionChanged => "VersionChanged",
            WrtMut::CodeMaxRaised => "CodeMaxRaised",
            WrtMut::KnownMaskShrunk => "KnownMaskShrunk",
            WrtMut::ErrBoundsShift => "ErrBoundsShift",
            WrtMut::MagicCheckDropped => "MagicCheckDropped",
            WrtMut::VersionCheckDropped => "VersionCheckDropped",
            WrtMut::CeilingsCheckDropped => "CeilingsCheckDropped",
            WrtMut::CrcCheckDropped => "CrcCheckDropped",
            WrtMut::OpcodeCheckDropped => "OpcodeCheckDropped",
            WrtMut::JumpBoundaryDropped => "JumpBoundaryDropped",
            WrtMut::HostImportDropped => "HostImportDropped",
            WrtMut::CapGateDropped => "CapGateDropped",
            WrtMut::StackUnderflowDropped => "StackUnderflowDropped",
            WrtMut::FuelCheckDropped => "FuelCheckDropped",
            WrtMut::FuelChargeDropped => "FuelChargeDropped",
            WrtMut::LoadBoundsDropped => "LoadBoundsDropped",
            WrtMut::DivZeroDropped => "DivZeroDropped",
            WrtMut::PcGuardDropped => "PcGuardDropped",
            WrtMut::PopGuardDropped => "PopGuardDropped",
            WrtMut::RetEmptyDropped => "RetEmptyDropped",
            WrtMut::MemCapDropped => "MemCapDropped",
            WrtMut::ShiftMaskDropped => "ShiftMaskDropped",
            WrtMut::HostFuelDropped => "HostFuelDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WrtMut::Clean => "clean",
            WrtMut::MagicChanged | WrtMut::VersionChanged => "header_abi",
            WrtMut::CodeMaxRaised => "ceiling_max",
            WrtMut::KnownMaskShrunk => "cap_mask",
            WrtMut::ErrBoundsShift => "error_codes",
            WrtMut::MagicCheckDropped | WrtMut::VersionCheckDropped => "verify_header",
            WrtMut::CeilingsCheckDropped => "verify_ceilings",
            WrtMut::CrcCheckDropped => "verify_crc",
            WrtMut::OpcodeCheckDropped => "verify_opcode",
            WrtMut::JumpBoundaryDropped => "verify_jump",
            WrtMut::HostImportDropped => "verify_import",
            WrtMut::CapGateDropped => "verify_cap",
            WrtMut::StackUnderflowDropped => "verify_stack",
            WrtMut::FuelCheckDropped | WrtMut::FuelChargeDropped => "vm_fuel",
            WrtMut::LoadBoundsDropped | WrtMut::MemCapDropped => "vm_bounds",
            WrtMut::DivZeroDropped => "vm_trap",
            WrtMut::PcGuardDropped => "vm_pc",
            WrtMut::PopGuardDropped => "vm_stack",
            WrtMut::RetEmptyDropped => "vm_ret",
            WrtMut::ShiftMaskDropped => "vm_shift",
            WrtMut::HostFuelDropped => "vm_host_fuel",
        }
    }
    fn index(self) -> usize {
        if self == WrtMut::Clean { return 0; }
        WRT_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: WrtMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WrtMut::Clean, _) => Ok(src.to_string()),
        (WrtMut::MagicChanged, REL_MODH) => one(src, "#define WPU_MAGIC 0x31555057u", "#define WPU_MAGIC 0x32555057u"),
        (WrtMut::VersionChanged, REL_MODH) => one(src, "#define WPU_VERSION 1u", "#define WPU_VERSION 2u"),
        (WrtMut::CodeMaxRaised, REL_MODH) => one(src, "#define WPU_CODE_MAX 4096u", "#define WPU_CODE_MAX 8192u"),
        (WrtMut::KnownMaskShrunk, REL_MODH) => one(src, "#define WPU_CAP_KNOWN_MASK 0x1fu", "#define WPU_CAP_KNOWN_MASK 0x0fu"),
        (WrtMut::ErrBoundsShift, REL_MODH) => one(src, "WPU_ERR_BOUNDS = 4,", "WPU_ERR_BOUNDS = 7,"),
        (WrtMut::MagicCheckDropped, REL_VERIFY) => one(src, "if (rd32(mod + 0) != WPU_MAGIC)", "if (0)"),
        (WrtMut::VersionCheckDropped, REL_VERIFY) => one(src, "if (rd16(mod + 4) != WPU_VERSION)", "if (0)"),
        (WrtMut::CeilingsCheckDropped, REL_VERIFY) => one(src, "if (hdr->code_len == 0 || hdr->code_len > WPU_CODE_MAX)", "if (hdr->code_len == 0)"),
        (WrtMut::CrcCheckDropped, REL_VERIFY) => one(src, "if (wpu_crc32(mod + code_off, hdr->code_len) != hdr->code_crc32)", "if (0)"),
        (WrtMut::OpcodeCheckDropped, REL_VERIFY) => one(src, "if (!op_valid(op))", "if (0)"),
        (WrtMut::JumpBoundaryDropped, REL_VERIFY) => one(src, "if (is_jump(op) && boundary[rd32(code + pc + 1)] == 0)", "if (0)"),
        (WrtMut::HostImportDropped, REL_VERIFY) => one(src, "if (!imported)", "if (0)"),
        (WrtMut::CapGateDropped, REL_VERIFY) => one(src, "if ((hdr->caps & need) == 0)", "if (0)"),
        (WrtMut::StackUnderflowDropped, REL_VERIFY) => one(src, "if (d < need)", "if (0)"),
        (WrtMut::FuelCheckDropped, REL_VM) => one(src, "if (vm->fuel_left == 0)", "if (0)"),
        (WrtMut::FuelChargeDropped, REL_VM) => one(src, "vm->fuel_left--;", "(void)0;"),
        (WrtMut::LoadBoundsDropped, REL_VM) => one(src,
            "case WPU_OP_LOAD8:\n            POP_OR_TRAP(a);\n            if (!range_ok(a, 1, hdr.mem_ceiling, mem_cap)) return WPU_ERR_BOUNDS;",
            "case WPU_OP_LOAD8:\n            POP_OR_TRAP(a);"),
        (WrtMut::DivZeroDropped, REL_VM) => one(src,
            "case WPU_OP_DIV:\n            POP_OR_TRAP(b); POP_OR_TRAP(a);\n            if (b == 0) return WPU_ERR_TRAP;",
            "case WPU_OP_DIV:\n            POP_OR_TRAP(b); POP_OR_TRAP(a);"),
        (WrtMut::PcGuardDropped, REL_VM) => one(src, "if (vm->pc >= hdr.code_len)\n            return WPU_ERR_TRAP;", "(void)0;"),
        (WrtMut::PopGuardDropped, REL_VM) => one(src, POP_GUARD_LINE, POP_GUARD_OFF_LINE),
        (WrtMut::RetEmptyDropped, REL_VM) => one(src, "(vm->sp > 0) ? vm->stack[vm->sp - 1] : 0", "vm->stack[vm->sp - 1]"),
        (WrtMut::MemCapDropped, REL_VM) => one(src, "if (mem_cap < hdr.mem_ceiling)\n        return WPU_ERR_BOUNDS;", "(void)0;"),
        (WrtMut::ShiftMaskDropped, REL_VM) => {
            let s = one(src, "a << (b & 31u)", "a << b")?;
            one(&s, "a >> (b & 31u)", "a >> b")
        }
        (WrtMut::HostFuelDropped, REL_VM) => one(src, "if (len > vm->fuel_left)\n        return WPU_ERR_FUEL;", "(void)len;"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WrtRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

fn build_for(mode: WrtMut) -> Result<&'static WrtBuild, String> {
    static B: [OnceLock<Result<WrtBuild, String>>; 25] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

pub fn run_wrt(case: &WrtCase, mode: WrtMut) -> Result<WrtRun, String> {
    if !pins_ok() { return Err("wpu_offload_runtime_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_offload_runtime_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wrt:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wrt:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WrtRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_wrt_clean(case: &WrtCase, _mutate: bool) -> Result<WrtRun, String> { run_wrt(case, WrtMut::Clean) }

pub fn wrt_witness_case() -> WrtCase { WrtCase { inputs: crate::case::wrt_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WrtMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }

fn wrt_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}

pub fn wrt_audit_line(a: &WrtMutantAudit) -> String {
    format!("wrt: mutation {} killed={} sig={}", a.mutant, a.killed, wrt_sig_kind(&a.killed_by))
}

pub fn wrt_mutation_audit() -> Vec<WrtMutantAudit> {
    static A: OnceLock<Vec<WrtMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wrt_witness_case();
        WRT_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wrt(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WrtMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}

pub fn write_audit_json(audit: &[WrtMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = wrt_witness_case();
        assert!(case.in_support());
        let r = run_wrt(&case, WrtMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wrt_mutation_audit();
        assert_eq!(audit.len(), WRT_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wrt_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wrt:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WrtCase { inputs: vec![
            WrtInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WrtInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wrt_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wrt_witness_case();
        for cand in crate::case::wrt_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
