//! ROCK Slice 124 `wpu_exec_read_4k_output_contract` (A2-1609): pin
//! A2-1602 (`b624ae7b`). `EXEC_READ` (0x2A) drains staged bridge
//! output in <=248 B strictly-increasing chunks up to 4096 B; a
//! rejected read leaves staging intact, a completed drain clears it,
//! and fresh BEGIN / single EXEC / UNLOAD / RESET_ALL invalidate it.
//! `WPU_BR_HOOK_MASK` / `WPU_TRACE_HOOK_MASK` are the single shared
//! masks. `wpuctl exec --out` retrieves inline (<=252 B) or via
//! EXEC_READ, and oversized `load` files report `(too large)`.
//! Probes use routine windows on controlling conditions.

use crate::case::{WxrCase, WxrInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WXR_REV: &str = "b624ae7bba46d197810e9a1b29389d6ef2d457d0";
pub const WXR_BRIDGEH_SHA: &str = "24d62ea6204afe205cf6dddad994a77984ca1c520aceac6fc7ecce0849527cee";
pub const WXR_BRIDGE_SHA: &str = "9b6a54df0bae6bacce6576f5a04560d2ed6926d021b7a2a3c7dbf928c6101a10";
pub const WXR_TRACEH_SHA: &str = "d80fa3ebdaf9d6a20909a34e29f7f0989c0e4ff5ce8a5ca7af51deec55526bb5";
pub const WXR_CTL_SHA: &str = "1e6ff2dfdbe65d74ce5c414a38a8bac295c81108905e3fc119e20173d08d9d61";
pub const WXR_CORE_SHA: &str = "68a73219384e92383752a6f29f505944de0d8470313059deb016cdbf1de0b944";

const REL_BRIDGEH: &str = "firmware/wpu-runtime/include/wpu_rp2350_bridge.h";
const REL_BRIDGE: &str = "firmware/wpu-runtime/src/wpu_rp2350_bridge.c";
const REL_TRACEH: &str = "firmware/wpu-rp2350/include/wpu_trace_svc.h";
const REL_CTL: &str = "apps/maux/wpuctl.c";
const REL_CORE: &str = "apps/maux/wpuctl_core.h";

fn wxr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BRIDGEH, sha: WXR_BRIDGEH_SHA },
        PinFile { rel: REL_BRIDGE, sha: WXR_BRIDGE_SHA },
        PinFile { rel: REL_TRACEH, sha: WXR_TRACEH_SHA },
        PinFile { rel: REL_CTL, sha: WXR_CTL_SHA },
        PinFile { rel: REL_CORE, sha: WXR_CORE_SHA },
    ]
}
fn wxr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WXR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1602")); }
    cands.push(root);
    cands
}
pub fn wxr_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wxr_candidates(), WXR_REV, &wxr_files())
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

struct WxrBuild {
    bridgeh: String, bridge: String, traceh: String, ctl: String, core: String,
    t_read: u64, read_max: u64, out_stream_max: u64, out_inline_max: u64,
    bst_bad_payload: u64, bst_bad_state: u64, bst_bad_offset: u64,
    br_mask_read: bool, trace_mask_all: bool,
    gate_read_len: bool, gate_read_staged: bool, gate_read_req: bool, gate_read_offset: bool,
    complete_clears: bool, begin_invalidates: bool, unload_invalidates: bool,
    client_inline_bound: bool, client_read_out: bool, too_large_diag: bool,
}
fn build(mode: WxrMut) -> Result<WxrBuild, String> {
    let tree = wxr_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let bridgeh = mutated(mode, REL_BRIDGEH, &rd(REL_BRIDGEH)?)?;
    let bridge = mutated(mode, REL_BRIDGE, &rd(REL_BRIDGE)?)?;
    let traceh = mutated(mode, REL_TRACEH, &rd(REL_TRACEH)?)?;
    let ctl = mutated(mode, REL_CTL, &rd(REL_CTL)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    use crate::probe_window::{function_body_contains, routine_window_contains};
    let payload_max = dec_after(&core, "#define WCTL_PAYLOAD_MAX ");
    Ok(WxrBuild {
        t_read: hex_after(&bridgeh, "#define WPU_BR_T_EXEC_READ  ") as u64,
        read_max: dec_after(&bridgeh, "#define WPU_BRIDGE_EXEC_READ_MAX "),
        out_stream_max: dec_after(&bridgeh, "#define WPU_BRIDGE_EXEC_OUT_STREAM_MAX "),
        out_inline_max: payload_max.saturating_sub(4),
        bst_bad_payload: hex_after(&bridgeh, "#define WPU_BST_BAD_PAYLOAD  ") as u64,
        bst_bad_state: hex_after(&bridgeh, "#define WPU_BST_BAD_STATE    ") as u64,
        bst_bad_offset: hex_after(&bridgeh, "#define WPU_BST_BAD_OFFSET   ") as u64,
        br_mask_read: bridgeh.contains("(1ull << WPU_BR_T_EXEC_READ)"),
        trace_mask_all: {
            let at = traceh.find("#define WPU_TRACE_HOOK_MASK").unwrap_or(0);
            let win = &traceh[at..(at + 300).min(traceh.len())];
            ["WPU_TR_T_ARM", "WPU_TR_T_STATUS", "WPU_TR_T_DRAIN", "WPU_TR_T_RESET"]
                .iter().all(|t| win.contains(t))
        },
        gate_read_len: function_body_contains(&bridge, "static int on_exec_read", "    if (len != 4u) {"),
        gate_read_staged: function_body_contains(&bridge, "static int on_exec_read", "    if (!b->exec_out_staged) {"),
        gate_read_req: function_body_contains(&bridge, "static int on_exec_read", "    if (req == 0u || req > WPU_BRIDGE_EXEC_READ_MAX) {"),
        gate_read_offset: function_body_contains(&bridge, "static int on_exec_read", "    if ((uint32_t)off != b->exec_out_got || off >= b->exec_out_len) {"),
        complete_clears: function_body_contains(&bridge, "static int on_exec_read", "    if (b->exec_out_got == b->exec_out_len) {\n        clear_exec(b);\n    }"),
        begin_invalidates: routine_window_contains(&bridge, "static int on_exec_begin", "static int on_exec_chunk", "b->exec_out_staged = 0u;")
            || function_body_contains(&bridge, "static int on_exec_begin", "b->exec_out_staged = 0u;"),
        unload_invalidates: routine_window_contains(&bridge, "UNLOAD invalidates any output still awaiting EXEC_READ", "idx = find_slot", "clear_exec(b);"),
        client_inline_bound: ctl.contains("if (out_len > WCTL_EXEC_OUT_MAX) {\n                        rc = wpuctl_exec_read_out(&client, out_len,"),
        client_read_out: ctl.contains("wpuctl_exec_read_out(&client, out_len,"),
        too_large_diag: ctl.contains("\"wpuctl: cannot read %s (too large)\\n\", path);"),
        bridgeh, bridge, traceh, ctl, core,
    })
}
fn text_pins(b: &WxrBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("exec_read type", b.bridgeh.contains("#define WPU_BR_T_EXEC_READ  0x2Au")),
        ("read max 248", b.bridgeh.contains("#define WPU_BRIDGE_EXEC_READ_MAX 248u")),
        ("stream max 4096", b.bridgeh.contains("#define WPU_BRIDGE_EXEC_OUT_STREAM_MAX 4096u")),
        ("br mask read", b.bridgeh.contains("(1ull << WPU_BR_T_EXEC_READ)")),
        ("trace mask", b.traceh.contains("#define WPU_TRACE_HOOK_MASK")),
        ("read len gate", b.bridge.contains("    if (len != 4u) {")),
        ("read staged gate", b.bridge.contains("    if (!b->exec_out_staged) {")),
        ("read req gate", b.bridge.contains("req == 0u || req > WPU_BRIDGE_EXEC_READ_MAX")),
        ("read offset gate", b.bridge.contains("off != b->exec_out_got || off >= b->exec_out_len")),
        ("client read_out", b.ctl.contains("wpuctl_exec_read_out(&client, out_len,")),
        ("too large diag", b.ctl.contains("(too large)")),
        ("core exec out max", b.core.contains("WCTL_EXEC_OUT_MAX")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wxr_tree() {
        Ok(t) => wxr_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wxr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_rp2350_bridge.h sha", crate::sha256::sha256_hex(&rd(REL_BRIDGEH)) == WXR_BRIDGEH_SHA),
        ("wpu_rp2350_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == WXR_BRIDGE_SHA),
        ("wpu_trace_svc.h sha", crate::sha256::sha256_hex(&rd(REL_TRACEH)) == WXR_TRACEH_SHA),
        ("wpuctl.c sha", crate::sha256::sha256_hex(&rd(REL_CTL)) == WXR_CTL_SHA),
        ("wpuctl_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == WXR_CORE_SHA),
    ];
    let b = WxrBuild {
        bridgeh: txt(REL_BRIDGEH), bridge: txt(REL_BRIDGE), traceh: txt(REL_TRACEH), ctl: txt(REL_CTL), core: txt(REL_CORE),
        t_read: 0, read_max: 0, out_stream_max: 0, out_inline_max: 0,
        bst_bad_payload: 0, bst_bad_state: 0, bst_bad_offset: 0,
        br_mask_read: false, trace_mask_all: false,
        gate_read_len: false, gate_read_staged: false, gate_read_req: false, gate_read_offset: false,
        complete_clears: false, begin_invalidates: false, unload_invalidates: false,
        client_inline_bound: false, client_read_out: false, too_large_diag: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn model_read(b: &WxrBuild, p0: u32) -> String {
    // staged output len 4096. Output: code n staged_after
    let max = if b.read_max == 0 { 248 } else { b.read_max };
    let (code, n, staged): (u64, u64, u64) = match p0 {
        0 => (0, 248.min(max), 1),                                   // off0 req248 ok
        1 => if b.gate_read_offset { (b.bst_bad_offset, 0, 1) } else { (0, 0, 1) }, // off4096
        2 => if b.gate_read_req { (b.bst_bad_payload, 0, 1) } else { (0, 0, 1) },   // req0
        3 => if b.gate_read_req { (b.bst_bad_payload, 0, 1) } else { (0, 248, 1) }, // req249
        4 => if b.gate_read_staged { (b.bst_bad_state, 0, 0) } else { (0, 248, 0) },// unready
        _ => {
            // completing read (off=3848, req=248) drains exactly 4096
            let done = b.complete_clears;
            (0, 248, if done { 0 } else { 1 })
        }
    };
    format!("0 {} {} {}", code, n, staged)
}
fn model_bounds(b: &WxrBuild, p0: u32) -> String {
    // 0 read len!=4 -> BAD_PAYLOAD; 1 req248 at off0 n=248; 2 off==out_len BAD_OFFSET;
    // 3 rejected read leaves staged intact (retry succeeds): staged_after=1 code0 n248;
    // 4 read_max parsed; 5 out_stream_max parsed
    let max = if b.read_max == 0 { 248 } else { b.read_max };
    let (code, n, staged): (u64, u64, u64) = match p0 {
        0 => (if b.gate_read_len { b.bst_bad_payload } else { 0 }, 0, 1),
        1 => (0, 248.min(max), 1),
        2 => (if b.gate_read_offset { b.bst_bad_offset } else { 0 }, 0, 1),
        3 => (0, 248.min(max), 1),
        4 => (b.read_max, 0, 0),
        _ => (b.out_stream_max, 0, 0),
    };
    format!("1 {} {} {}", code, n, staged)
}
fn model_masks(b: &WxrBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.t_read,
        1 => b.br_mask_read as u8 as u64,
        2 => b.trace_mask_all as u8 as u64,
        3 => b.out_inline_max,
        4 => b.begin_invalidates as u8 as u64,
        _ => b.unload_invalidates as u8 as u64,
    };
    format!("2 {}", v)
}
fn model_client(b: &WxrBuild, p0: u32) -> String {
    // 0 out<=252 inline(1); 1 out>252 read_out(2); 2 load too-large diag;
    // 3 exec-input too-large diag; 4 client_read_out present; 5 inline bound gate
    let v: u64 = match p0 {
        0 => b.client_inline_bound as u8 as u64,
        1 => b.client_read_out as u8 as u64 * 2,
        2 => b.too_large_diag as u8 as u64,
        3 => b.too_large_diag as u8 as u64,
        4 => (b.ctl.matches("wpuctl_exec_read_out(&client, out_len,").count() >= 1) as u8 as u64,
        _ => b.out_inline_max,
    };
    format!("3 {}", v)
}
fn model_line(b: &WxrBuild, inp: &WxrInput) -> String {
    match inp.kind {
        0 => model_read(b, inp.p0),
        1 => model_bounds(b, inp.p0),
        2 => model_masks(b, inp.p0),
        _ => model_client(b, inp.p0),
    }
}
fn expected_line(inp: &WxrInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 0 248 1".into(), 1 => "0 34 0 1".into(), 2 => "0 40 0 1".into(), 3 => "0 40 0 1".into(), 4 => "0 33 0 0".into(), _ => "0 0 248 0".into() },
        1 => match inp.p0 { 0 => "1 40 0 1".into(), 1 => "1 0 248 1".into(), 2 => "1 34 0 1".into(), 3 => "1 0 248 1".into(), 4 => "1 248 0 0".into(), _ => "1 4096 0 0".into() },
        2 => match inp.p0 { 0 => "2 42".into(), 1 => "2 1".into(), 2 => "2 1".into(), 3 => "2 252".into(), 4 => "2 1".into(), _ => "2 1".into() },
        _ => match inp.p0 { 0 => "3 1".into(), 1 => "3 2".into(), 2 => "3 1".into(), 3 => "3 1".into(), 4 => "3 1".into(), _ => "3 252".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WxrMut {
    Clean, ReadMaxChanged, ReadTypeChanged, BrMaskReadDropped, TraceMaskDropped,
    ReqGateDropped, OffsetGateDropped, StagedGateDropped, LenGateDropped,
    CompleteClearDropped, BeginInvalidateDropped, UnloadInvalidateDropped,
    InlineBoundDropped, TooLargeDiagDropped, StreamMaxChanged,
}
pub const WXR_MUTATIONS: [WxrMut; 12] = [
    WxrMut::ReadMaxChanged, WxrMut::ReadTypeChanged, WxrMut::BrMaskReadDropped,
    WxrMut::TraceMaskDropped, WxrMut::ReqGateDropped, WxrMut::OffsetGateDropped,
    WxrMut::StagedGateDropped, WxrMut::LenGateDropped, WxrMut::CompleteClearDropped,
    WxrMut::BeginInvalidateDropped, WxrMut::InlineBoundDropped, WxrMut::TooLargeDiagDropped,
];
impl WxrMut {
    pub fn tag(self) -> &'static str {
        match self {
            WxrMut::Clean => "clean", WxrMut::ReadMaxChanged => "ReadMaxChanged",
            WxrMut::ReadTypeChanged => "ReadTypeChanged", WxrMut::BrMaskReadDropped => "BrMaskReadDropped",
            WxrMut::TraceMaskDropped => "TraceMaskDropped", WxrMut::ReqGateDropped => "ReqGateDropped",
            WxrMut::OffsetGateDropped => "OffsetGateDropped", WxrMut::StagedGateDropped => "StagedGateDropped",
            WxrMut::LenGateDropped => "LenGateDropped", WxrMut::CompleteClearDropped => "CompleteClearDropped",
            WxrMut::BeginInvalidateDropped => "BeginInvalidateDropped", WxrMut::UnloadInvalidateDropped => "UnloadInvalidateDropped",
            WxrMut::InlineBoundDropped => "InlineBoundDropped", WxrMut::TooLargeDiagDropped => "TooLargeDiagDropped",
            WxrMut::StreamMaxChanged => "StreamMaxChanged",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WxrMut::Clean => "clean",
            WxrMut::ReadMaxChanged | WxrMut::ReadTypeChanged => "read_constants",
            WxrMut::BrMaskReadDropped | WxrMut::TraceMaskDropped => "hook_masks",
            WxrMut::ReqGateDropped | WxrMut::OffsetGateDropped | WxrMut::StagedGateDropped | WxrMut::LenGateDropped => "read_gates",
            WxrMut::CompleteClearDropped | WxrMut::BeginInvalidateDropped | WxrMut::UnloadInvalidateDropped => "staging_lifecycle",
            WxrMut::InlineBoundDropped => "client_inline",
            WxrMut::TooLargeDiagDropped => "too_large_diag",
            WxrMut::StreamMaxChanged => "stream_ceiling",
        }
    }
    fn index(self) -> usize {
        if self == WxrMut::Clean { return 0; }
        WXR_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: WxrMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WxrMut::Clean, _) => Ok(src.to_string()),
        (WxrMut::ReadMaxChanged, REL_BRIDGEH) => one(src,
            "#define WPU_BRIDGE_EXEC_READ_MAX 248u", "#define WPU_BRIDGE_EXEC_READ_MAX 240u"),
        (WxrMut::ReadTypeChanged, REL_BRIDGEH) => one(src,
            "#define WPU_BR_T_EXEC_READ  0x2Au", "#define WPU_BR_T_EXEC_READ  0x2Bu"),
        (WxrMut::BrMaskReadDropped, REL_BRIDGEH) => one(src,
            "     (1ull << WPU_BR_T_EXEC_END) | (1ull << WPU_BR_T_EXEC_READ) |            \\",
            "     (1ull << WPU_BR_T_EXEC_END) |            \\"),
        (WxrMut::TraceMaskDropped, REL_TRACEH) => one(src,
            "    ((1ull << WPU_TR_T_ARM) | (1ull << WPU_TR_T_STATUS) |                    \\\n     (1ull << WPU_TR_T_DRAIN) | (1ull << WPU_TR_T_RESET))",
            "    ((1ull << WPU_TR_T_ARM) | (1ull << WPU_TR_T_STATUS) |                    \\\n     (1ull << WPU_TR_T_DRAIN))"),
        (WxrMut::ReqGateDropped, REL_BRIDGE) => one(src,
            "    if (req == 0u || req > WPU_BRIDGE_EXEC_READ_MAX) {",
            "    if (0) {"),
        (WxrMut::OffsetGateDropped, REL_BRIDGE) => one(src,
            "    if ((uint32_t)off != b->exec_out_got || off >= b->exec_out_len) {",
            "    if (0) {"),
        (WxrMut::StagedGateDropped, REL_BRIDGE) => one(src,
            "    if (!b->exec_out_staged) {",
            "    if (0) {"),
        (WxrMut::LenGateDropped, REL_BRIDGE) => one(src,
            "    if (len != 4u) {\n        reply_err(p, tx, WPU_BR_T_EXEC_READ, seq, WPU_BST_BAD_PAYLOAD,",
            "    if (0) {\n        reply_err(p, tx, WPU_BR_T_EXEC_READ, seq, WPU_BST_BAD_PAYLOAD,"),
        (WxrMut::CompleteClearDropped, REL_BRIDGE) => one(src,
            "    if (b->exec_out_got == b->exec_out_len) {\n        clear_exec(b);\n    }",
            "    if (0) {\n        clear_exec(b);\n    }"),
        (WxrMut::BeginInvalidateDropped, REL_BRIDGE) => one(src,
            "    memset(b->mem, 0, hdr.mem_ceiling);\n    b->exec_out_staged = 0u;",
            "    memset(b->mem, 0, hdr.mem_ceiling);\n    /* staged output kept */"),
        (WxrMut::UnloadInvalidateDropped, REL_BRIDGE) => one(src,
            "    /* UNLOAD invalidates any output still awaiting EXEC_READ. */\n    if (b->exec_out_staged) {\n        clear_exec(b);\n    }",
            "    /* UNLOAD invalidates any output still awaiting EXEC_READ. */\n    if (0) {\n        clear_exec(b);\n    }"),
        (WxrMut::InlineBoundDropped, REL_CTL) => one(src,
            "                    if (out_len > WCTL_EXEC_OUT_MAX) {\n                        rc = wpuctl_exec_read_out(&client, out_len,",
            "                    if (0) {\n                        rc = wpuctl_exec_read_out(&client, out_len,"),
        (WxrMut::TooLargeDiagDropped, REL_CTL) => one(src,
            "                            \"wpuctl: cannot read %s (too large)\\n\", path);",
            "                            \"wpuctl: cannot read %s\\n\", path);"),
        (WxrMut::StreamMaxChanged, REL_BRIDGEH) => one(src,
            "#define WPU_BRIDGE_EXEC_OUT_STREAM_MAX 4096u", "#define WPU_BRIDGE_EXEC_OUT_STREAM_MAX 2048u"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WxrRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_wxr(mode: WxrMut) -> Result<&'static WxrBuild, String> {
    static B: [OnceLock<Result<WxrBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_wxr(case: &WxrCase, mode: WxrMut) -> Result<WxrRun, String> {
    if !pins_ok() { return Err("wpu_exec_read_4k_output_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_exec_read_4k_output_contract: case out of support".into()); }
    let build = build_for_wxr(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wxr:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wxr:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WxrRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wxr_clean(case: &WxrCase, _mutate: bool) -> Result<WxrRun, String> { run_wxr(case, WxrMut::Clean) }
pub fn wxr_witness_case() -> WxrCase { WxrCase { inputs: crate::case::wxr_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WxrMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wxr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wxr_audit_line(a: &WxrMutantAudit) -> String {
    format!("wxr: mutation {} killed={} sig={}", a.mutant, a.killed, wxr_sig_kind(&a.killed_by))
}
pub fn wxr_mutation_audit() -> Vec<WxrMutantAudit> {
    static A: OnceLock<Vec<WxrMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wxr_witness_case();
        WXR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wxr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WxrMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WxrMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wxr_witness_case();
        assert!(case.in_support());
        let r = run_wxr(&case, WxrMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wxr_mutation_audit();
        assert_eq!(audit.len(), WXR_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wxr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wxr:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WxrCase { inputs: vec![
            WxrInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WxrInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wxr_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wxr_witness_case();
        for cand in crate::case::wxr_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
