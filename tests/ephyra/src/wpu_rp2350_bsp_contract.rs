//! ROCK Slice 112 `wpu_rp2350_bsp_contract` (A2-1561): pin A2-1551
//! (`a262b7e2`). The WPU wire/register ABI v0.1 is a CRC-16/CCITT-FALSE
//! framed byte protocol over a 16-byte slot register window; the pinned
//! core is `firmware/wpu-rp2350/`. The contract this slice guards:
//!
//!   - the wire ABI constants (magic, version, header/length caps, frame
//!     types, status codes) as shipped in `wpu_abi.h`
//!   - the parser CRC must chain header **and payload** through
//!     `wpu_crc16_update` (the A2-1551 header-only bug made every
//!     nonzero-payload frame fault)
//!   - the framing gates (version, length, request-type) and their
//!     distinct fault statuses
//!   - the SPSC ring: power-of-two / min-cap init gates and the
//!     write/read clamps that make overflow impossible
//!   - the board recovery posture: A2Pico2 reversible (UF2+BOOTSEL,
//!     never owner-only), CoGS carrier owner-gated (OWNER_ONLY recovery
//!     bit + owner-gated reset cap + coGS_guard), both pin maps UNPROBED,
//!     and the validator that refuses guard-without-owner / duplicate
//!     probed GPIOs
//!
//! The model below is parameterized by facts parsed out of the pinned
//! sources, so every faithful mutant changes behaviour, not only a text
//! pin; the sender side always builds frames with the ABI-fixed
//! CRC-16/CCITT-FALSE parameters, so a receiver whose parameters drift
//! faults visible frames.

use crate::case::{WspCase, WspInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WSP_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const WSP_ABI_SHA: &str = "fdfc98011770e5fb752b47646ea9a8e05d9df480bf383a35ec8402af8f5b9f26";
pub const WSP_BSP_SHA: &str = "d5480911e8df254736f99f237be283fa37481266e1211711680f3c12717101f5";
pub const WSP_CRC_SHA: &str = "c9ac0b0eb677b870322162402198ae6e89209d17d25b5443f302cedb1a26828e";
pub const WSP_RING_SHA: &str = "13209b0f5768710d20ba85cb9ccf88d05a7f33b375fd21f94a0fa8f44774fb1c";
pub const WSP_PROTO_SHA: &str = "86dbb0d28b145222baf3c295201f18207f86aa7f0a29e407078f95bf61940d92";
pub const WSP_PICO_SHA: &str = "825ac31e086a583ac56cf3de4a55d70aeb39f888c86a965608ceefdf4c7af7a9";
pub const WSP_COGS_SHA: &str = "ffd5057bbe8ecb40710212c34b7bcee212cc1520f50cc50af3683f91c082e364";

const REL_ABI: &str = "firmware/wpu-rp2350/include/wpu_abi.h";
const REL_BSP: &str = "firmware/wpu-rp2350/include/wpu_bsp.h";
const REL_CRC: &str = "firmware/wpu-rp2350/src/wpu_crc.c";
const REL_RING: &str = "firmware/wpu-rp2350/src/wpu_ring.c";
const REL_PROTO: &str = "firmware/wpu-rp2350/src/wpu_proto.c";
const REL_PICO: &str = "firmware/wpu-rp2350/src/wpu_board_a2pico2.c";
const REL_COGS: &str = "firmware/wpu-rp2350/src/wpu_board_cogs.c";

fn wsp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_ABI, sha: WSP_ABI_SHA },
        PinFile { rel: REL_BSP, sha: WSP_BSP_SHA },
        PinFile { rel: REL_CRC, sha: WSP_CRC_SHA },
        PinFile { rel: REL_RING, sha: WSP_RING_SHA },
        PinFile { rel: REL_PROTO, sha: WSP_PROTO_SHA },
        PinFile { rel: REL_PICO, sha: WSP_PICO_SHA },
        PinFile { rel: REL_COGS, sha: WSP_COGS_SHA },
    ]
}

fn wsp_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WSP_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1551")); }
    cands.push(root);
    cands
}

pub fn wsp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wsp_candidates(), WSP_REV, &wsp_files())
}

// ---- tiny source parsers -------------------------------------------------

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

fn status_after(src: &str, anchor: &str, b: &WspBuild) -> u8 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = &src[i..];
    let j = match rest.find("WPU_ST_") { Some(j) => j + 7, None => return 0 };
    let tail = &rest[j..];
    for (name, code) in [
        ("BAD_VERSION", b.st_bad_version), ("BAD_TYPE", b.st_bad_type),
        ("BAD_LEN", b.st_bad_len), ("BAD_CRC", b.st_bad_crc),
        ("TX_DROP", 0x07), ("OK", 0), ("RESET", 0x08),
    ] {
        if tail.starts_with(name) { return code; }
    }
    0
}

// ---- model ---------------------------------------------------------------

struct WspBuild {
    abi: String, bsp: String, crc: String, ring: String, proto: String,
    pico: String, cogs: String,
    magic0: u8, magic1: u8, wire_version: u8, hdr_len: usize, payload_max: usize,
    t_ping: u8, t_caps: u8, t_echo: u8, t_reset: u8, t_rsp_bit: u8,
    st_bad_version: u8, st_bad_type: u8, st_bad_len: u8, st_bad_crc: u8,
    poly: u16, init: u16, chained: bool,
    version_gate: bool, len_gate: bool, type_gate: bool, crc_status: u8,
    pow2_check: bool, min_check: bool, write_clamp: bool, read_clamp: bool,
    pico_slot_ok: bool, pico_reversible: bool, pico_no_owner: bool,
    cogs_slot_ok: bool, cogs_guard: bool, cogs_owner_only: bool, cogs_owner_cap: bool,
    unprobed: bool, guard_check: bool, dup_check: bool,
}

fn build(mode: WspMut) -> Result<WspBuild, String> {
    let tree = wsp_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let abi = mutated(mode, REL_ABI, &rd(REL_ABI)?)?;
    let bsp = mutated(mode, REL_BSP, &rd(REL_BSP)?)?;
    let crc = mutated(mode, REL_CRC, &rd(REL_CRC)?)?;
    let ring = mutated(mode, REL_RING, &rd(REL_RING)?)?;
    let proto = mutated(mode, REL_PROTO, &rd(REL_PROTO)?)?;
    let pico = mutated(mode, REL_PICO, &rd(REL_PICO)?)?;
    let cogs = mutated(mode, REL_COGS, &rd(REL_COGS)?)?;
    let mut b = WspBuild {
        crc_status: 0,
        magic0: hex_after(&abi, "#define WPU_MAGIC0") as u8,
        magic1: hex_after(&abi, "#define WPU_MAGIC1") as u8,
        wire_version: hex_after(&abi, "#define WPU_ABI_WIRE_VERSION") as u8,
        hdr_len: dec_after(&abi, "#define WPU_HDR_LEN") as usize,
        payload_max: dec_after(&abi, "#define WPU_PAYLOAD_MAX") as usize,
        t_ping: hex_after(&abi, "#define WPU_T_PING") as u8,
        t_caps: hex_after(&abi, "#define WPU_T_CAPS") as u8,
        t_echo: hex_after(&abi, "#define WPU_T_ECHO") as u8,
        t_reset: hex_after(&abi, "#define WPU_T_RESET") as u8,
        t_rsp_bit: hex_after(&abi, "#define WPU_T_RSP_BIT") as u8,
        st_bad_version: hex_after(&abi, "#define WPU_ST_BAD_VERSION") as u8,
        st_bad_type: hex_after(&abi, "#define WPU_ST_BAD_TYPE") as u8,
        st_bad_len: hex_after(&abi, "#define WPU_ST_BAD_LEN") as u8,
        st_bad_crc: hex_after(&abi, "#define WPU_ST_BAD_CRC") as u8,
        poly: hex_after(&crc, "crc << 1) ^ ") as u16,
        init: hex_after(&proto, "wpu_crc16_update(") as u16,
        chained: proto.contains("), p->payload,"),
        version_gate: proto.contains("p->hdr[WPU_OFF_VERSION] != WPU_ABI_WIRE_VERSION"),
        len_gate: proto.contains("p->payload_len > WPU_PAYLOAD_MAX"),
        type_gate: proto.contains("(t & WPU_T_RSP_BIT) != 0u ||"),
        pow2_check: ring.contains("!is_pow2(cap)"),
        min_check: ring.contains("cap < WPU_RING_MIN_CAP"),
        write_clamp: ring.contains("if (n > space)\n        n = space;"),
        read_clamp: ring.contains("if (n > count)\n        n = count;"),
        pico_slot_ok: pico.contains(".slot = WPU_SLOT_A2PICO2,"),
        pico_reversible: pico.contains("WPU_REC_UF2 | WPU_REC_BOOTSEL,"),
        pico_no_owner: !pico.contains("WPU_REC_OWNER_ONLY"),
        cogs_slot_ok: cogs.contains(".slot = WPU_SLOT_COGS,"),
        cogs_guard: dec_after(&cogs, ".coGS_guard = ") == 1,
        cogs_owner_only: cogs.contains("| WPU_REC_OWNER_ONLY,"),
        cogs_owner_cap: cogs.contains("WPU_CAP_OWNER_GATED_RESET,"),
        unprobed: pico.contains("WPU_PINMAP_FLAG_UNPROBED")
            && cogs.contains("WPU_PINMAP_FLAG_UNPROBED"),
        guard_check: cogs.contains("\"CoGS guard without WPU_REC_OWNER_ONLY\""),
        dup_check: cogs.contains("\"duplicate gpio in probed map\""),
        abi, bsp, crc, ring, proto, pico, cogs,
    };
    b.crc_status = status_after(&b.proto.clone(), "if (want != got) {", &b);
    Ok(b)
}

fn text_pins(b: &WspBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("abi wire version", b.abi.contains("#define WPU_ABI_WIRE_VERSION 0x01u")),
        ("abi magic W", b.abi.contains("#define WPU_MAGIC0      0x57u")),
        ("abi header len", b.abi.contains("#define WPU_HDR_LEN     8u")),
        ("abi payload cap", b.abi.contains("#define WPU_PAYLOAD_MAX 256u")),
        ("abi frame cap", b.abi.contains("WPU_FRAME_MAX   (WPU_HDR_LEN + WPU_PAYLOAD_MAX + WPU_CRC_LEN)")),
        ("crc update signature", b.crc.contains("uint16_t wpu_crc16_update(uint16_t crc, const uint8_t *p, size_t n)")),
        ("crc bitwise loop", b.crc.contains("if (crc & 0x8000u)")),
        ("proto chained crc", b.proto.contains("wpu_crc16_update(0xFFFFu, p->hdr, WPU_HDR_LEN), p->payload,")),
        ("proto version gate", b.proto.contains("p->hdr[WPU_OFF_VERSION] != WPU_ABI_WIRE_VERSION")),
        ("proto len gate", b.proto.contains("p->payload_len > WPU_PAYLOAD_MAX")),
        ("proto drop whole", b.proto.contains("if (wpu_ring_space(tx) < total) {") && b.proto.contains("p->tx_dropped++;")),
        ("ring init gates", b.ring.contains("!is_pow2(cap) || cap < WPU_RING_MIN_CAP")),
        ("ring write clamp", b.ring.contains("if (n > space)\n        n = space;")),
        ("ring read clamp", b.ring.contains("if (n > count)\n        n = count;")),
        ("ring mask wrap", b.ring.contains("& r->mask") && b.bsp.contains("#define WPU_RING_MIN_CAP 64u")),
        ("pico reversible", b.pico.contains("WPU_REC_UF2 | WPU_REC_BOOTSEL,") && !b.pico.contains("WPU_REC_OWNER_ONLY")),
        ("pico unprobed", b.pico.contains("WPU_PINMAP_FLAG_UNPROBED")),
        ("cogs guard", b.cogs.contains(".coGS_guard = 1u,")),
        ("cogs owner-only recovery", b.cogs.contains("WPU_REC_UF2 | WPU_REC_BOOTSEL | WPU_REC_OWNER_ONLY,")),
        ("cogs owner-gated cap", b.cogs.contains("WPU_CAP_OWNER_GATED_RESET,")),
        ("cogs guard validator", b.cogs.contains("\"CoGS guard without WPU_REC_OWNER_ONLY\"")),
        ("cogs dup validator", b.cogs.contains("\"duplicate gpio in probed map\"")),
        ("cogs unprobed", b.cogs.contains("WPU_PINMAP_FLAG_UNPROBED")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wsp_tree() {
        Ok(t) => wsp_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

pub fn wsp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_abi.h sha", crate::sha256::sha256_hex(&rd(REL_ABI)) == WSP_ABI_SHA),
        ("wpu_bsp.h sha", crate::sha256::sha256_hex(&rd(REL_BSP)) == WSP_BSP_SHA),
        ("wpu_crc.c sha", crate::sha256::sha256_hex(&rd(REL_CRC)) == WSP_CRC_SHA),
        ("wpu_ring.c sha", crate::sha256::sha256_hex(&rd(REL_RING)) == WSP_RING_SHA),
        ("wpu_proto.c sha", crate::sha256::sha256_hex(&rd(REL_PROTO)) == WSP_PROTO_SHA),
        ("wpu_board_a2pico2.c sha", crate::sha256::sha256_hex(&rd(REL_PICO)) == WSP_PICO_SHA),
        ("wpu_board_cogs.c sha", crate::sha256::sha256_hex(&rd(REL_COGS)) == WSP_COGS_SHA),
    ];
    let b = WspBuild {
        abi: txt(REL_ABI), bsp: txt(REL_BSP), crc: txt(REL_CRC), ring: txt(REL_RING),
        proto: txt(REL_PROTO), pico: txt(REL_PICO), cogs: txt(REL_COGS),
        magic0: 0, magic1: 0, wire_version: 0, hdr_len: 0, payload_max: 0,
        t_ping: 0, t_caps: 0, t_echo: 0, t_reset: 0, t_rsp_bit: 0,
        st_bad_version: 0, st_bad_type: 0, st_bad_len: 0, st_bad_crc: 0,
        poly: 0, init: 0, chained: false, version_gate: false, len_gate: false,
        type_gate: false, crc_status: 0, pow2_check: false, min_check: false,
        write_clamp: false, read_clamp: false, pico_slot_ok: false,
        pico_reversible: false, pico_no_owner: false, cogs_slot_ok: false,
        cogs_guard: false, cogs_owner_only: false, cogs_owner_cap: false,
        unprobed: false, guard_check: false, dup_check: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- CRC + frame model ---------------------------------------------------

fn crc16(poly: u16, init: u16, data: &[u8]) -> u16 {
    let mut crc = init;
    for &byte in data {
        crc ^= (byte as u16) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 { (crc << 1) ^ poly } else { crc << 1 };
        }
    }
    crc
}

fn payload_bytes(len: usize) -> Vec<u8> {
    (0..len).map(|i| ((i as u32 * 7 + 3) & 0xFF) as u8).collect()
}

/// Build a request frame exactly as a conforming sender would: the wire
/// CRC parameters are fixed by the ABI (0x1021 / 0xFFFF), never taken
/// from the receiver's implementation under test.
fn frame(b: &WspBuild, t: u8, seq: u8, payload: &[u8]) -> Vec<u8> {
    let mut f = vec![b.magic0, b.magic1, b.wire_version, t, seq, 0u8, 0u8, 0u8];
    f[6] = (payload.len() & 0xFF) as u8;
    f[7] = ((payload.len() >> 8) & 0xFF) as u8;
    f.extend_from_slice(payload);
    let c = crc16(0x1021, 0xFFFF, &f);
    f.push((c & 0xFF) as u8);
    f.push((c >> 8) as u8);
    f
}

fn stored_crc(f: &[u8]) -> u16 {
    (f[f.len() - 2] as u16) | ((f[f.len() - 1] as u16) << 8)
}

fn model_crc_accept(b: &WspBuild, p0: u32) -> String {
    let (t, len) = match p0 {
        0 => (b.t_ping, 0usize),
        1 => (b.t_echo, 1usize),
        2 => (b.t_echo, 8usize),
        3 => (b.t_caps, 0usize),
        4 => (b.t_echo, 255usize),
        _ => (b.t_echo, 256usize),
    };
    let f = frame(b, t, 7, &payload_bytes(len));
    let want = stored_crc(&f);
    let scope = if b.chained { f.len() - 2 } else { b.hdr_len };
    let got = crc16(b.poly, b.init, &f[..scope.min(f.len())]);
    format!("0 {}", (got == want) as u8)
}

fn model_gate(b: &WspBuild, p0: u32) -> String {
    let (t, len, version, crc_bad) = match p0 {
        0 => (b.t_ping, 0usize, b.wire_version, false),
        1 => (b.t_ping, 0usize, 0x7Fu8, false),
        2 => (b.t_rsp_bit | b.t_ping, 0usize, b.wire_version, false),
        3 => (0x77u8, 0usize, b.wire_version, false),
        4 => (b.t_ping, 304usize, b.wire_version, false),
        _ => (b.t_ping, 0usize, b.wire_version, true),
    };
    if version != b.wire_version && b.version_gate {
        return format!("1 {}", b.st_bad_version);
    }
    if len > b.payload_max && b.len_gate {
        return format!("1 {}", b.st_bad_len);
    }
    if len > b.payload_max {
        return "1 255".to_string(); // header gate gone: the parse would run off its buffer
    }
    let mut f = frame(b, t, 9, &payload_bytes(len));
    if crc_bad {
        let n = f.len();
        f[n - 2] ^= 0x5A;
    }
    let bad_type = (t & b.t_rsp_bit) != 0
        || !(t == b.t_ping || t == b.t_caps || t == b.t_echo || t == b.t_reset);
    if bad_type && b.type_gate {
        return format!("1 {}", b.st_bad_type);
    }
    let want = stored_crc(&f);
    let scope = if b.chained { f.len() - 2 } else { b.hdr_len };
    let got = crc16(b.poly, b.init, &f[..scope.min(f.len())]);
    if got != want {
        return format!("1 {}", b.crc_status);
    }
    "1 0".to_string()
}

// ---- ring model ----------------------------------------------------------

struct ModelRing { cap: u16, head: u16, tail: u16 }

impl ModelRing {
    fn count(&self) -> u16 { self.head.wrapping_sub(self.tail) }
    fn space(&self) -> u16 { self.cap.wrapping_sub(self.count()) }
}

fn minit(b: &WspBuild, cap: u16) -> bool {
    let pow2 = cap != 0 && (cap & (cap - 1)) == 0;
    (!b.pow2_check || pow2) && (!b.min_check || cap >= 64)
}

fn mwrite(b: &WspBuild, r: &mut ModelRing, n: u16) -> i64 {
    let space = r.space();
    let n = if b.write_clamp { n.min(space) } else { n };
    if n > space { return -1; }
    r.head = r.head.wrapping_add(n);
    n as i64
}

fn mread(b: &WspBuild, r: &mut ModelRing, n: u16) -> i64 {
    let count = r.count();
    let n = if b.read_clamp { n.min(count) } else { n };
    if n > count { return -1; }
    r.tail = r.tail.wrapping_add(n);
    n as i64
}

fn model_ring(b: &WspBuild, p0: u32) -> String {
    match p0 {
        0 => {
            if !minit(b, 64) { return "0".to_string(); }
            let mut r = ModelRing { cap: 64, head: 0, tail: 0 };
            let w = mwrite(b, &mut r, 10);
            let rd = mread(b, &mut r, 4);
            if w < 0 || rd < 0 { return "-1".to_string(); }
            format!("{}", r.count() as i64 * 1000 + r.space() as i64)
        }
        1 => format!("{}", minit(b, 100) as u8),
        2 => format!("{}", minit(b, 32) as u8),
        3 => {
            if !minit(b, 64) { return "0".to_string(); }
            let mut r = ModelRing { cap: 64, head: 0, tail: 0 };
            let w = mwrite(b, &mut r, 100);
            if w < 0 { return "-1".to_string(); }
            format!("{}", w * 1000 + r.count() as i64)
        }
        4 => {
            if !minit(b, 64) { return "0".to_string(); }
            let mut r = ModelRing { cap: 64, head: 0, tail: 0 };
            if mwrite(b, &mut r, 60) < 0 || mread(b, &mut r, 60) < 0 { return "-1".to_string(); }
            if mwrite(b, &mut r, 10) < 0 { return "-1".to_string(); }
            format!("{}", r.count() as i64 * 1000 + r.space() as i64)
        }
        _ => {
            if !minit(b, 64) { return "0".to_string(); }
            let mut r = ModelRing { cap: 64, head: 0, tail: 0 };
            if mwrite(b, &mut r, 10) < 0 { return "-1".to_string(); }
            let rd = mread(b, &mut r, 100);
            if rd < 0 { return "-1".to_string(); }
            format!("{}", rd * 1000 + r.count() as i64)
        }
    }
}

// ---- board model ---------------------------------------------------------

fn model_board(b: &WspBuild, p0: u32) -> String {
    let v: i64 = match p0 {
        0 => (b.pico_slot_ok && b.pico_reversible && b.pico_no_owner) as i64,
        1 => (b.cogs_slot_ok && b.cogs_guard) as i64,
        2 => (b.cogs_owner_only && b.cogs_owner_cap) as i64,
        3 => b.unprobed as i64,
        4 => if b.guard_check { -1 } else { 0 },
        _ => if b.dup_check { -1 } else { 0 },
    };
    format!("3 {v}")
}

fn model_line(b: &WspBuild, inp: &WspInput) -> String {
    match inp.kind {
        0 => model_crc_accept(b, inp.p0),
        1 => model_gate(b, inp.p0),
        2 => model_ring(b, inp.p0),
        _ => model_board(b, inp.p0),
    }
}

fn expected_line(inp: &WspInput) -> String {
    match inp.kind {
        0 => "0 1".to_string(),
        1 => {
            let v = match inp.p0 { 0 => 0, 1 => 2, 2 => 3, 3 => 3, 4 => 4, _ => 5 };
            format!("1 {v}")
        }
        2 => match inp.p0 {
            0 => "6058".to_string(), 1 => "0".to_string(), 2 => "0".to_string(),
            3 => "64064".to_string(), 4 => "10054".to_string(), _ => "10000".to_string(),
        },
        _ => {
            let v = match inp.p0 { 0 | 1 | 2 | 3 => "1", 4 | 5 => "-1", _ => "?" };
            format!("3 {v}")
        }
    }
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WspMut {
    Clean,
    ChainDropped,
    ChainOneShot,
    CrcPolyChanged,
    CrcInitChanged,
    VersionGateDropped,
    LenGateDropped,
    CrcStatusChanged,
    Pow2GateDropped,
    MinCapDropped,
    WriteClampDropped,
    ReadClampDropped,
    CoGSGuardCleared,
    OwnerOnlyDropped,
    GuardCheckDropped,
}

pub const WSP_MUTATIONS: [WspMut; 14] = [
    WspMut::ChainDropped, WspMut::ChainOneShot, WspMut::CrcPolyChanged,
    WspMut::CrcInitChanged, WspMut::VersionGateDropped, WspMut::LenGateDropped,
    WspMut::CrcStatusChanged, WspMut::Pow2GateDropped, WspMut::MinCapDropped,
    WspMut::WriteClampDropped, WspMut::ReadClampDropped, WspMut::CoGSGuardCleared,
    WspMut::OwnerOnlyDropped, WspMut::GuardCheckDropped,
];

impl WspMut {
    pub fn tag(self) -> &'static str {
        match self {
            WspMut::Clean => "clean",
            WspMut::ChainDropped => "ChainDropped",
            WspMut::ChainOneShot => "ChainOneShot",
            WspMut::CrcPolyChanged => "CrcPolyChanged",
            WspMut::CrcInitChanged => "CrcInitChanged",
            WspMut::VersionGateDropped => "VersionGateDropped",
            WspMut::LenGateDropped => "LenGateDropped",
            WspMut::CrcStatusChanged => "CrcStatusChanged",
            WspMut::Pow2GateDropped => "Pow2GateDropped",
            WspMut::MinCapDropped => "MinCapDropped",
            WspMut::WriteClampDropped => "WriteClampDropped",
            WspMut::ReadClampDropped => "ReadClampDropped",
            WspMut::CoGSGuardCleared => "CoGSGuardCleared",
            WspMut::OwnerOnlyDropped => "OwnerOnlyDropped",
            WspMut::GuardCheckDropped => "GuardCheckDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WspMut::Clean => "clean",
            WspMut::ChainDropped | WspMut::ChainOneShot => "crc_chain",
            WspMut::CrcPolyChanged | WspMut::CrcInitChanged => "crc_params",
            WspMut::VersionGateDropped => "framing_version",
            WspMut::LenGateDropped => "framing_len",
            WspMut::CrcStatusChanged => "framing_status",
            WspMut::Pow2GateDropped | WspMut::MinCapDropped => "ring_init",
            WspMut::WriteClampDropped | WspMut::ReadClampDropped => "ring_clamp",
            WspMut::CoGSGuardCleared => "board_guard",
            WspMut::OwnerOnlyDropped => "board_recovery",
            WspMut::GuardCheckDropped => "board_validate",
        }
    }
    fn index(self) -> usize {
        if self == WspMut::Clean { return 0; }
        WSP_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: WspMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WspMut::Clean, _) => Ok(src.to_string()),
        (WspMut::ChainDropped, REL_PROTO) => one(src,
            "wpu_crc16_update(0xFFFFu, p->hdr, WPU_HDR_LEN), p->payload,\n                p->payload_len);",
            "wpu_crc16_update(0xFFFFu, p->hdr, WPU_HDR_LEN), NULL,\n                0u);"),
        (WspMut::ChainOneShot, REL_PROTO) => one(src,
            "wpu_crc16_update(0xFFFFu, p->hdr, WPU_HDR_LEN), p->payload,\n                p->payload_len);",
            "wpu_crc16(p->hdr, WPU_HDR_LEN);"),
        (WspMut::CrcPolyChanged, REL_CRC) => one(src,
            "crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);",
            "crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x8408u);"),
        (WspMut::CrcInitChanged, REL_PROTO) => one(src,
            "wpu_crc16_update(0xFFFFu, p->hdr, WPU_HDR_LEN), p->payload,",
            "wpu_crc16_update(0x0000u, p->hdr, WPU_HDR_LEN), p->payload,"),
        (WspMut::VersionGateDropped, REL_PROTO) => one(src,
            "if (p->hdr[WPU_OFF_VERSION] != WPU_ABI_WIRE_VERSION) {",
            "if (0) {"),
        (WspMut::LenGateDropped, REL_PROTO) => one(src,
            "if (p->payload_len > WPU_PAYLOAD_MAX) {",
            "if (0) {"),
        (WspMut::CrcStatusChanged, REL_PROTO) => one(src,
            "emit_fault(p, tx, WPU_ST_BAD_CRC);",
            "emit_fault(p, tx, WPU_ST_BAD_TYPE);"),
        (WspMut::Pow2GateDropped, REL_RING) => one(src,
            "if (!is_pow2(cap) || cap < WPU_RING_MIN_CAP)",
            "if (cap < WPU_RING_MIN_CAP)"),
        (WspMut::MinCapDropped, REL_RING) => one(src,
            "if (!is_pow2(cap) || cap < WPU_RING_MIN_CAP)",
            "if (!is_pow2(cap))"),
        (WspMut::WriteClampDropped, REL_RING) => one(src,
            "if (n > space)\n        n = space;",
            "if (0)\n        n = space;"),
        (WspMut::ReadClampDropped, REL_RING) => one(src,
            "if (n > count)\n        n = count;",
            "if (0)\n        n = count;"),
        (WspMut::CoGSGuardCleared, REL_COGS) => one(src,
            ".coGS_guard = 1u,", ".coGS_guard = 0u,"),
        (WspMut::OwnerOnlyDropped, REL_COGS) => one(src,
            ".recovery = WPU_REC_UF2 | WPU_REC_BOOTSEL | WPU_REC_OWNER_ONLY,",
            ".recovery = WPU_REC_UF2 | WPU_REC_BOOTSEL,"),
        (WspMut::GuardCheckDropped, REL_COGS) => one(src,
            "\"CoGS guard without WPU_REC_OWNER_ONLY\"",
            "\"guard check dropped\""),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WspRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

fn build_for(mode: WspMut) -> Result<&'static WspBuild, String> {
    static B: [OnceLock<Result<WspBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

pub fn run_wsp(case: &WspCase, mode: WspMut) -> Result<WspRun, String> {
    if !pins_ok() { return Err("wpu_rp2350_bsp_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_rp2350_bsp_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wsp:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wsp:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WspRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_wsp_clean(case: &WspCase, _mutate: bool) -> Result<WspRun, String> { run_wsp(case, WspMut::Clean) }

pub fn wsp_witness_case() -> WspCase { WspCase { inputs: crate::case::wsp_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WspMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }

fn wsp_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}

pub fn wsp_audit_line(a: &WspMutantAudit) -> String {
    format!("wsp: mutation {} killed={} sig={}", a.mutant, a.killed, wsp_sig_kind(&a.killed_by))
}

pub fn wsp_mutation_audit() -> Vec<WspMutantAudit> {
    static A: OnceLock<Vec<WspMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wsp_witness_case();
        WSP_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wsp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WspMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}

pub fn write_audit_json(audit: &[WspMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = wsp_witness_case();
        assert!(case.in_support());
        let r = run_wsp(&case, WspMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wsp_mutation_audit();
        assert_eq!(audit.len(), WSP_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wsp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wsp:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WspCase { inputs: vec![
            WspInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WspInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wsp_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wsp_witness_case();
        for cand in crate::case::wsp_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
