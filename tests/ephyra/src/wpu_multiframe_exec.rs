//! ROCK Slice 122 `wpu_multiframe_exec_contract` (A2-1603): pin
//! A2-1598 (`87320a73`). Multi-frame `WSP_SVC_MOD` EXEC staging:
//! `EXEC_BEGIN`/`EXEC_CHUNK`/`EXEC_END` state machine with strict
//! `in_len <= 4096` and `<= mem_ceiling`, strictly increasing chunk
//! offsets, no past-total chunks, exact-length END, error clearing
//! staging with fresh-BEGIN recovery, single-frame `EXEC` backward
//! compatibility at <=248 B, `WPU_HOST_INPUT_LEN`/`WPU_CAP_INPUT_LEN`
//! (bit 5), and the `wpuctl` 248/249 single-vs-staged boundary with
//! >4096 client-side refusal. Probes anchor on controlling conditions.

use crate::case::{WmxCase, WmxInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WMX_REV: &str = "87320a73cc61701eaf883ec876bb761a38f992eb";
pub const WMX_MOD_SHA: &str = "9d6d559876e20d9eae22219a0dbc92729931cf83427f552d53d3c6abbe50088b";
pub const WMX_BRIDGEH_SHA: &str = "3c5decd6d1e8694b5920e5848b2c0f57bbd5e2f5dcf5c0c0572c21144284c883";
pub const WMX_BRIDGE_SHA: &str = "0729043e662faee921b8e4c63b235cc1df93d185b3005564d92991ada6f57055";
pub const WMX_VM_SHA: &str = "d886470b1c308afed73f7bcd99dfe31136a6bcdd35392fb7eeed79a275eef4a0";
pub const WMX_VERIFY_SHA: &str = "6d3f09615095e9cc246a0e3a680e131b4c8c371bd5fdd4c0659de7cef433891e";
pub const WMX_CORE_SHA: &str = "8874b69121a40f5204a6ffe1b39a76685e9aaa2f8e99b942498261b2c908a5cd";

const REL_MOD: &str = "firmware/wpu-runtime/include/wpu_mod.h";
const REL_BRIDGEH: &str = "firmware/wpu-runtime/include/wpu_rp2350_bridge.h";
const REL_BRIDGE: &str = "firmware/wpu-runtime/src/wpu_rp2350_bridge.c";
const REL_VM: &str = "firmware/wpu-runtime/src/wpu_vm.c";
const REL_VERIFY: &str = "firmware/wpu-runtime/src/wpu_verify.c";
const REL_CORE: &str = "apps/maux/wpuctl_core.h";

fn wmx_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MOD, sha: WMX_MOD_SHA },
        PinFile { rel: REL_BRIDGEH, sha: WMX_BRIDGEH_SHA },
        PinFile { rel: REL_BRIDGE, sha: WMX_BRIDGE_SHA },
        PinFile { rel: REL_VM, sha: WMX_VM_SHA },
        PinFile { rel: REL_VERIFY, sha: WMX_VERIFY_SHA },
        PinFile { rel: REL_CORE, sha: WMX_CORE_SHA },
    ]
}
fn wmx_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WMX_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1598")); }
    cands.push(root);
    cands
}
pub fn wmx_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wmx_candidates(), WMX_REV, &wmx_files())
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

struct WmxBuild {
    modh: String, bridgeh: String, bridge: String, vm: String, verify: String, core: String,
    exec_max: u64, chunk_max: u64, exec_in_max: u64, stream_max: u64,
    t_exec: u64, t_begin: u64, t_end: u64,
    bst_no_module: u64, bst_bad_state: u64, bst_bad_offset: u64, bst_truncated: u64,
    bst_overflow: u64, bst_bad_payload: u64,
    host_input_len: u64, cap_input_bit: u64,
    gate_begin_max: bool, gate_begin_ceiling: bool, gate_begin_state: bool,
    gate_chunk_len: bool, gate_chunk_offset: bool, gate_chunk_past: bool,
    gate_end_trunc: bool, err_clears: bool,
    client_refusal: bool, client_boundary: bool, vm_returns_inlen: bool,
}
fn build(mode: WmxMut) -> Result<WmxBuild, String> {
    let tree = wmx_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let modh = mutated(mode, REL_MOD, &rd(REL_MOD)?)?;
    let bridgeh = mutated(mode, REL_BRIDGEH, &rd(REL_BRIDGEH)?)?;
    let bridge = mutated(mode, REL_BRIDGE, &rd(REL_BRIDGE)?)?;
    let vm = mutated(mode, REL_VM, &rd(REL_VM)?)?;
    let verify = mutated(mode, REL_VERIFY, &rd(REL_VERIFY)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let payload_max = dec_after(&core, "#define WCTL_PAYLOAD_MAX ");
    Ok(WmxBuild {
        exec_max: dec_after(&bridgeh, "#define WPU_BRIDGE_EXEC_MAX "),
        chunk_max: dec_after(&bridgeh, "#define WPU_BRIDGE_EXEC_CHUNK_MAX "),
        exec_in_max: payload_max.saturating_sub(8),
        stream_max: dec_after(&core, "#define WCTL_EXEC_STREAM_MAX "),
        t_exec: hex_after(&bridgeh, "#define WPU_BR_T_EXEC       ") as u64,
        t_begin: hex_after(&bridgeh, "#define WPU_BR_T_EXEC_BEGIN ") as u64,
        t_end: hex_after(&bridgeh, "#define WPU_BR_T_EXEC_END   ") as u64,
        bst_no_module: hex_after(&bridgeh, "#define WPU_BST_NO_MODULE    ") as u64,
        bst_bad_state: hex_after(&bridgeh, "#define WPU_BST_BAD_STATE    ") as u64,
        bst_bad_offset: hex_after(&bridgeh, "#define WPU_BST_BAD_OFFSET   ") as u64,
        bst_truncated: hex_after(&bridgeh, "#define WPU_BST_TRUNCATED    ") as u64,
        bst_overflow: hex_after(&bridgeh, "#define WPU_BST_OVERFLOW     ") as u64,
        bst_bad_payload: hex_after(&bridgeh, "#define WPU_BST_BAD_PAYLOAD  ") as u64,
        host_input_len: dec_after(&modh, "WPU_HOST_INPUT_LEN = "),
        cap_input_bit: dec_after(&modh, "#define WPU_CAP_INPUT_LEN (1u << "),
        gate_begin_max: bridge.contains("if (in_len > WPU_BRIDGE_EXEC_MAX || out_len > WPU_BRIDGE_EXEC_OUT_MAX)"),
        gate_begin_ceiling: bridge.contains("|| in_len > hdr.mem_ceiling)"),
        gate_begin_state: {
            let start = bridge.find("static int on_exec_begin").unwrap_or(0);
            let end = bridge[start..].find("static int on_exec_chunk").map(|i| start + i).unwrap_or(bridge.len());
            bridge[start..end].contains("if (b->loading || b->exec_staging)")
        },
        gate_chunk_len: bridge.contains("if (len < 3u || len > 2u + WPU_BRIDGE_EXEC_CHUNK_MAX)"),
        gate_chunk_offset: bridge.contains("if ((uint32_t)off != b->exec_got)"),
        gate_chunk_past: bridge.contains("if ((uint32_t)off + (uint32_t)n > b->exec_in_len)"),
        gate_end_trunc: bridge.contains("if (b->exec_got != b->exec_in_len)"),
        err_clears: bridge.contains("{\n    clear_exec(b);\n    reply_err(p, tx, type, seq, status, sub);"),
        client_refusal: core.matches("in_len > WCTL_EXEC_STREAM_MAX").count() >= 2,
        client_boundary: core.contains("if (in_len <= WCTL_EXEC_IN_MAX)"),
        vm_returns_inlen: vm.contains("*push_val = vm->in_len;"),
        modh, bridgeh, bridge, vm, verify, core,
    })
}
fn text_pins(b: &WmxBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("exec max 4096", b.bridgeh.contains("#define WPU_BRIDGE_EXEC_MAX 4096u")),
        ("chunk max 250", b.bridgeh.contains("#define WPU_BRIDGE_EXEC_CHUNK_MAX 250u")),
        ("begin type", b.bridgeh.contains("#define WPU_BR_T_EXEC_BEGIN 0x27u")),
        ("chunk type", b.bridgeh.contains("#define WPU_BR_T_EXEC_CHUNK 0x28u")),
        ("end type", b.bridgeh.contains("#define WPU_BR_T_EXEC_END   0x29u")),
        ("begin state gate", b.bridge.contains("if (b->loading || b->exec_staging)")),
        ("begin max gate", b.bridge.contains("if (in_len > WPU_BRIDGE_EXEC_MAX")),
        ("chunk offset gate", b.bridge.contains("if ((uint32_t)off != b->exec_got)")),
        ("end trunc gate", b.bridge.contains("if (b->exec_got != b->exec_in_len)")),
        ("cap input len", b.modh.contains("#define WPU_CAP_INPUT_LEN (1u << 5)")),
        ("host input len", b.modh.contains("WPU_HOST_INPUT_LEN = 6")),
        ("stream max", b.core.contains("#define WCTL_EXEC_STREAM_MAX 4096u")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wmx_tree() {
        Ok(t) => wmx_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wmx_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_mod.h sha", crate::sha256::sha256_hex(&rd(REL_MOD)) == WMX_MOD_SHA),
        ("wpu_rp2350_bridge.h sha", crate::sha256::sha256_hex(&rd(REL_BRIDGEH)) == WMX_BRIDGEH_SHA),
        ("wpu_rp2350_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == WMX_BRIDGE_SHA),
        ("wpu_vm.c sha", crate::sha256::sha256_hex(&rd(REL_VM)) == WMX_VM_SHA),
        ("wpu_verify.c sha", crate::sha256::sha256_hex(&rd(REL_VERIFY)) == WMX_VERIFY_SHA),
        ("wpuctl_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == WMX_CORE_SHA),
    ];
    let b = WmxBuild {
        modh: txt(REL_MOD), bridgeh: txt(REL_BRIDGEH), bridge: txt(REL_BRIDGE), vm: txt(REL_VM), verify: txt(REL_VERIFY), core: txt(REL_CORE),
        exec_max: 0, chunk_max: 0, exec_in_max: 0, stream_max: 0,
        t_exec: 0, t_begin: 0, t_end: 0,
        bst_no_module: 0, bst_bad_state: 0, bst_bad_offset: 0, bst_truncated: 0, bst_overflow: 0, bst_bad_payload: 0,
        host_input_len: 0, cap_input_bit: 0,
        gate_begin_max: false, gate_begin_ceiling: false, gate_begin_state: false,
        gate_chunk_len: false, gate_chunk_offset: false, gate_chunk_past: false,
        gate_end_trunc: false, err_clears: false,
        client_refusal: false, client_boundary: false, vm_returns_inlen: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn model_begin(b: &WmxBuild, p0: u32) -> String {
    // 0 valid(4096<=max,<=ceiling4096) 1 in_len>EXEC_MAX 2 in_len>mem_ceiling
    // 3 staging active 4 loading active 5 unknown module
    let code: u64 = match p0 {
        0 => if b.gate_begin_max && 4096 > b.exec_max { b.bst_overflow } else { 0 },
        1 => if b.gate_begin_max { b.bst_overflow } else { 0 },
        2 => if b.gate_begin_ceiling { b.bst_overflow } else { 0 },
        3 | 4 => if b.gate_begin_state { b.bst_bad_state } else { 0 },
        _ => b.bst_no_module,
    };
    format!("0 {}", code)
}
fn model_sequence(b: &WmxBuild, p0: u32) -> String {
    // Staging state machine. mem_ceiling/in_len = 4096 for happy paths.
    let chunk_max = if b.chunk_max == 0 { 250 } else { b.chunk_max };
    let mut staging = true;
    let mut got: u64 = 0;
    let in_len: u64 = 4096;
    let err = |b: &WmxBuild, staging: &mut bool, code: u64| -> u64 {
        if b.err_clears { *staging = false; }
        code
    };
    let code: u64 = match p0 {
        0 => {
            // 16x250 + 96 = 4096, exact END runs
            let mut rem = in_len;
            while rem > 0 { let n = rem.min(chunk_max); got += n; rem -= n; }
            if got != in_len && b.gate_end_trunc { b.bst_truncated } else { 0 }
        }
        1 => {
            // chunk at offset 250 while got=0 (skipped first chunk): offset
            // gate errors and clears staging; a retry chunk then hits
            // BAD_STATE. If staging were not cleared it would succeed (0).
            if got != 250 && b.gate_chunk_offset {
                let _ = err(b, &mut staging, b.bst_bad_offset);
                if !staging { b.bst_bad_state } else { 0 }
            } else { 0 }
        }
        2 => {
            // chunk 250 at off 4096 (past total after full staging would be off==got;
            // here stage fully then one more chunk at off=4096 n=1)
            got = in_len;
            if got + 1 > in_len && b.gate_chunk_past { err(b, &mut staging, b.bst_overflow) } else { 0 }
        }
        3 => {
            got = 250;
            if got != in_len && b.gate_end_trunc { err(b, &mut staging, b.bst_truncated) } else { 0 }
        }
        4 => {
            // 251-byte chunk payload: len 253 > 2+250
            if b.gate_chunk_len { err(b, &mut staging, b.bst_bad_payload) } else { 0 }
        }
        _ => {
            // chunk with no BEGIN: staging starts false in this scenario
            staging = false;
            if !staging { b.bst_bad_state } else { 0 }
        }
    };
    let _ = staging;
    format!("1 {}", code)
}
fn model_client(b: &WmxBuild, p0: u32) -> String {
    // 0:248 single(1) 1:249 staged(2) 2:4096 staged(2) 3:4097 refused(-1)
    // 4: parsed EXEC_IN_MAX 5: parsed EXEC type 0x23
    let v: i64 = match p0 {
        0 => if b.client_boundary { 1 } else { 2 },
        1 => 2,
        2 => 2,
        3 => if b.client_refusal { -1 } else { 2 },
        4 => b.exec_in_max as i64,
        _ => b.t_exec as i64,
    };
    format!("2 {}", v)
}
fn model_inputlen(b: &WmxBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.host_input_len,
        1 => 1u64 << b.cap_input_bit,
        2 => b.vm_returns_inlen as u8 as u64,
        3 => b.stream_max,
        4 => b.t_begin,
        _ => b.t_end,
    };
    format!("3 {}", v)
}
fn model_line(b: &WmxBuild, inp: &WmxInput) -> String {
    match inp.kind {
        0 => model_begin(b, inp.p0),
        1 => model_sequence(b, inp.p0),
        2 => model_client(b, inp.p0),
        _ => model_inputlen(b, inp.p0),
    }
}
fn expected_line(inp: &WmxInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 0".into(), 1 => "0 37".into(), 2 => "0 37".into(), 3 => "0 33".into(), 4 => "0 33".into(), _ => "0 32".into() },
        1 => match inp.p0 { 0 => "1 0".into(), 1 => "1 33".into(), 2 => "1 37".into(), 3 => "1 35".into(), 4 => "1 40".into(), _ => "1 33".into() },
        2 => match inp.p0 { 0 => "2 1".into(), 1 => "2 2".into(), 2 => "2 2".into(), 3 => "2 -1".into(), 4 => "2 248".into(), _ => "2 35".into() },
        _ => match inp.p0 { 0 => "3 6".into(), 1 => "3 32".into(), 2 => "3 1".into(), 3 => "3 4096".into(), 4 => "3 39".into(), _ => "3 41".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WmxMut {
    Clean, BeginMaxDropped, BeginCeilingDropped, BeginStateDropped,
    ChunkOffsetDropped, ChunkPastDropped, ChunkLenDropped, EndTruncDropped,
    ErrClearDropped, ClientRefusalDropped, ClientBoundaryChanged,
    ExecMaxChanged, InputLenHostDropped, CapBitChanged,
}
pub const WMX_MUTATIONS: [WmxMut; 12] = [
    WmxMut::BeginMaxDropped, WmxMut::BeginCeilingDropped, WmxMut::BeginStateDropped,
    WmxMut::ChunkOffsetDropped, WmxMut::ChunkPastDropped, WmxMut::ChunkLenDropped,
    WmxMut::EndTruncDropped, WmxMut::ErrClearDropped, WmxMut::ClientRefusalDropped,
    WmxMut::ClientBoundaryChanged, WmxMut::ExecMaxChanged, WmxMut::InputLenHostDropped,
];
impl WmxMut {
    pub fn tag(self) -> &'static str {
        match self {
            WmxMut::Clean => "clean", WmxMut::BeginMaxDropped => "BeginMaxDropped",
            WmxMut::BeginCeilingDropped => "BeginCeilingDropped", WmxMut::BeginStateDropped => "BeginStateDropped",
            WmxMut::ChunkOffsetDropped => "ChunkOffsetDropped", WmxMut::ChunkPastDropped => "ChunkPastDropped",
            WmxMut::ChunkLenDropped => "ChunkLenDropped", WmxMut::EndTruncDropped => "EndTruncDropped",
            WmxMut::ErrClearDropped => "ErrClearDropped", WmxMut::ClientRefusalDropped => "ClientRefusalDropped",
            WmxMut::ClientBoundaryChanged => "ClientBoundaryChanged", WmxMut::ExecMaxChanged => "ExecMaxChanged",
            WmxMut::InputLenHostDropped => "InputLenHostDropped", WmxMut::CapBitChanged => "CapBitChanged",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WmxMut::Clean => "clean",
            WmxMut::BeginMaxDropped | WmxMut::BeginCeilingDropped | WmxMut::BeginStateDropped => "begin_gates",
            WmxMut::ChunkOffsetDropped | WmxMut::ChunkPastDropped | WmxMut::ChunkLenDropped => "chunk_gates",
            WmxMut::EndTruncDropped => "end_gate",
            WmxMut::ErrClearDropped => "error_recovery",
            WmxMut::ClientRefusalDropped | WmxMut::ClientBoundaryChanged => "client_boundary",
            WmxMut::ExecMaxChanged => "exec_ceiling",
            WmxMut::InputLenHostDropped => "input_len_host",
            WmxMut::CapBitChanged => "capability_bit",
        }
    }
    fn index(self) -> usize {
        if self == WmxMut::Clean { return 0; }
        WMX_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: WmxMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WmxMut::Clean, _) => Ok(src.to_string()),
        (WmxMut::BeginMaxDropped, REL_BRIDGE) => one(src,
            "    if (in_len > WPU_BRIDGE_EXEC_MAX || out_len > WPU_BRIDGE_EXEC_OUT_MAX) {",
            "    if (0) {"),
        (WmxMut::BeginCeilingDropped, REL_BRIDGE) => one(src,
            "    if ((size_t)hdr.mem_ceiling > b->mem_cap || in_len > hdr.mem_ceiling) {",
            "    if ((size_t)hdr.mem_ceiling > b->mem_cap) {"),
        (WmxMut::BeginStateDropped, REL_BRIDGE) => one(src,
            "    if (b->loading || b->exec_staging) {\n        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_BAD_STATE,",
            "    if (0) {\n        return exec_err(b, p, tx, WPU_BR_T_EXEC_BEGIN, seq, WPU_BST_BAD_STATE,"),
        (WmxMut::ChunkOffsetDropped, REL_BRIDGE) => one(src,
            "    if ((uint32_t)off != b->exec_got) {",
            "    if (0) {"),
        (WmxMut::ChunkPastDropped, REL_BRIDGE) => one(src,
            "    if ((uint32_t)off + (uint32_t)n > b->exec_in_len) {",
            "    if (0) {"),
        (WmxMut::ChunkLenDropped, REL_BRIDGE) => one(src,
            "    if (len < 3u || len > 2u + WPU_BRIDGE_EXEC_CHUNK_MAX) {",
            "    if (len < 3u) {"),
        (WmxMut::EndTruncDropped, REL_BRIDGE) => one(src,
            "    if (b->exec_got != b->exec_in_len) {",
            "    if (0) {"),
        (WmxMut::ErrClearDropped, REL_BRIDGE) => one(src,
            "{\n    clear_exec(b);\n    reply_err(p, tx, type, seq, status, sub);",
            "{\n    reply_err(p, tx, type, seq, status, sub);"),
        (WmxMut::ClientRefusalDropped, REL_CORE) => one(src,
            "    if (src == NULL || in_len > WCTL_EXEC_STREAM_MAX)",
            "    if (src == NULL)"),
        (WmxMut::ClientBoundaryChanged, REL_CORE) => one(src,
            "    if (in_len <= WCTL_EXEC_IN_MAX)\n        return wpuctl_exec(c, id, in, (uint16_t)in_len, out_len, result_out,",
            "    if (in_len < WCTL_EXEC_IN_MAX)\n        return wpuctl_exec(c, id, in, (uint16_t)in_len, out_len, result_out,"),
        (WmxMut::ExecMaxChanged, REL_BRIDGEH) => one(src,
            "#define WPU_BRIDGE_EXEC_MAX 4096u", "#define WPU_BRIDGE_EXEC_MAX 2048u"),
        (WmxMut::InputLenHostDropped, REL_VM) => one(src,
            "        *push_val = vm->in_len; /* no operands, no fuel charge */",
            "        *push_val = 0u; /* no operands, no fuel charge */"),
        (WmxMut::CapBitChanged, REL_MOD) => one(src,
            "#define WPU_CAP_INPUT_LEN (1u << 5)", "#define WPU_CAP_INPUT_LEN (1u << 4)"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WmxRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_wmx(mode: WmxMut) -> Result<&'static WmxBuild, String> {
    static B: [OnceLock<Result<WmxBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_wmx(case: &WmxCase, mode: WmxMut) -> Result<WmxRun, String> {
    if !pins_ok() { return Err("wpu_multiframe_exec_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_multiframe_exec_contract: case out of support".into()); }
    let build = build_for_wmx(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wmx:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wmx:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WmxRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wmx_clean(case: &WmxCase, _mutate: bool) -> Result<WmxRun, String> { run_wmx(case, WmxMut::Clean) }
pub fn wmx_witness_case() -> WmxCase { WmxCase { inputs: crate::case::wmx_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WmxMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wmx_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wmx_audit_line(a: &WmxMutantAudit) -> String {
    format!("wmx: mutation {} killed={} sig={}", a.mutant, a.killed, wmx_sig_kind(&a.killed_by))
}
pub fn wmx_mutation_audit() -> Vec<WmxMutantAudit> {
    static A: OnceLock<Vec<WmxMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wmx_witness_case();
        WMX_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wmx(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WmxMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WmxMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wmx_witness_case();
        assert!(case.in_support());
        let r = run_wmx(&case, WmxMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wmx_mutation_audit();
        assert_eq!(audit.len(), WMX_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wmx_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wmx:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WmxCase { inputs: vec![
            WmxInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WmxInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wmx_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wmx_witness_case();
        for cand in crate::case::wmx_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
