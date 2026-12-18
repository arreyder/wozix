//! ROCK Slice 176 `wpu_slot_addr_abi_contract` (A2-1838): pin A2-1824
//! (`8867bdb2`, GH16) -- slot I/O address math `$C080 + (slot<<4) + reg`
//! with motherboard-softswitch trapping, the mutually-exclusive
//! framed/MMIO `wpu_profile.h` discovery + write gates, and
//! `wpu_offload.c` explicit status with clean 65C02 fallback and CRC
//! partial-state discard.
use crate::case::{WsaCase, WsaInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const WSA_REV: &str = "8867bdb2";
pub const WSA_SLOT_SHA: &str = "4ecd5c2652b86aa02914633ed04503b6f53f44f4f841a3a9391ded461d4c98d3";
pub const WSA_PROFILE_SHA: &str = "dfe4d0a58f9035597285190eae0d2362efee145a10d6219272172c59e32353cc";
pub const WSA_OFFLOAD_SHA: &str = "c299ef97154bab99c92d68b6eb1d19d5c5041cfa5b5857fc52444b167cec2732";
pub const WSA_ABI_SHA: &str = "5733e5760ff23028887de59e6702c28f0f98eb7b5b5ccfe3e7885dddb875498c";
pub const WSA_MMIO_SHA: &str = "9a01437df6326001839da9850748ce78e64bb2001d6e024ff0048300a948b317";
pub const WSA_TEST_SHA: &str = "35d4227127430b2dae689575710d6cae065bd999869fa026d95a4da1fa70876b";

const REL_SLOT: &str = "apps/maux/wpuctl_slot.h";
const REL_PROFILE: &str = "sdk/maux/include/wpu_profile.h";
const REL_OFFLOAD: &str = "sdk/maux/common/wpu_offload.c";
const REL_ABI: &str = "firmware/wpu-rp2350/include/wpu_abi.h";
const REL_MMIO: &str = "firmware/wpu-rp2350/wpu_mmio.h";
const REL_TEST: &str = "firmware/wpu-rp2350/test/test_wpu_profile.c";

const A_BASE: &str = "#define WCTL_SLOT_IO_BASE      0xC080u";
const A_FIRST: &str = "#define WCTL_SLOT_FIRST        1u";
const A_LAST: &str = "#define WCTL_SLOT_LAST         7u";
const A_REGC: &str = "#define WCTL_SLOT_REG_COUNT    16u";
const A_LIMIT: &str = "#define WCTL_SOFT_SWITCH_LIMIT 0xC090u";
const A_RANGE: &str = "slot < WCTL_SLOT_FIRST || slot > WCTL_SLOT_LAST ||";
const A_REG: &str = "reg >= WCTL_SLOT_REG_COUNT";
const A_SOFT: &str = "return addr >= 0xC000u && addr < WCTL_SOFT_SWITCH_LIMIT;";
const A_MAGIC: &str = "#define WPU_PROF_MAGIC          0x57u";
const A_ABI: &str = "#define WPU_PROF_FRAMED_ABI     0x0001u";
const A_MMIO_ST: &str = "b1 == (WPU_PROF_MMIO_READY | WPU_PROF_MMIO_ERR)";
const A_FWR: &str = "off == WPU_PROF_F_CTRL || off == WPU_PROF_F_TX ||";
const A_MWR: &str = "off >= WPU_PROF_M_CTRL && off <= 15u";
const A_FGATE: &str = "if (d->profile != WPU_PROFILE_FRAMED_V1 ||\n        !wpu_profile_framed_writable(off))";
const A_MGATE: &str = "if (d->profile != WPU_PROFILE_MMIO_V1 ||\n        !wpu_profile_mmio_writable(off))";
const A_CRC_DISCARD: &str = "Partial hardware stream is discarded";
const A_CRC_MIN: &str = "len < WPU_CRC_MIN_LEN || crc != 0xFFFFu";
const A_NOT_MMIO: &str = "WPU_OFFLOAD_NOT_MMIO";
const A_FALLBACK: &str = "*out = wpu_mul32_sw(a, b);";

fn wsa_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SLOT, sha: WSA_SLOT_SHA },
        PinFile { rel: REL_PROFILE, sha: WSA_PROFILE_SHA },
        PinFile { rel: REL_OFFLOAD, sha: WSA_OFFLOAD_SHA },
        PinFile { rel: REL_ABI, sha: WSA_ABI_SHA },
        PinFile { rel: REL_MMIO, sha: WSA_MMIO_SHA },
        PinFile { rel: REL_TEST, sha: WSA_TEST_SHA },
    ]
}
fn wsa_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WSA_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1824")); }
    cands.push(root);
    cands
}
pub fn wsa_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wsa_candidates(), WSA_REV, &wsa_files())
}

#[derive(Clone)]
pub struct WsaFlags {
    pub base: u32, pub first: u32, pub last: u32, pub reg_count: u32, pub limit: u32,
    pub range_ok: bool, pub reg_ok: bool, pub soft_ok: bool,
    pub magic: u32, pub abi: u32, pub mmio_status_ok: bool,
    pub framed_w_ok: bool, pub mmio_w_ok: bool, pub framed_gate: bool, pub mmio_gate: bool,
    pub crc_discard: bool, pub crc_min_ok: bool, pub not_mmio_ok: bool, pub fallback_ok: bool,
}
impl WsaFlags {
    pub fn clean() -> Self {
        Self { base: 0xC080, first: 1, last: 7, reg_count: 16, limit: 0xC090,
            range_ok: true, reg_ok: true, soft_ok: true, magic: 0x57, abi: 1,
            mmio_status_ok: true, framed_w_ok: true, mmio_w_ok: true,
            framed_gate: true, mmio_gate: true, crc_discard: true,
            crc_min_ok: true, not_mmio_ok: true, fallback_ok: true }
    }
}
fn slot_addr(f: &WsaFlags, slot: u32, reg: u32) -> Option<u32> {
    if f.range_ok && (slot < f.first || slot > f.last) { return None; }
    if f.reg_ok && reg >= f.reg_count { return None; }
    if !f.range_ok && slot == 0 { return None; }
    Some(f.base + (slot << 4) + reg)
}
fn is_soft(f: &WsaFlags, addr: u32) -> bool {
    f.soft_ok && addr >= 0xC000 && addr < f.limit
}
fn probe(f: &WsaFlags, b: [u8; 4]) -> &'static str {
    if b[0] != f.magic as u8 { return "none"; }
    if b[1] == 0x50 {
        let abi = b[2] as u32 | (b[3] as u32) << 8;
        return if abi == f.abi { "framed" } else { "none" };
    }
    if b[1] == 0x80 || (f.mmio_status_ok && b[1] == 0x81) { return "mmio"; }
    "none"
}
fn framed_w(f: &WsaFlags, off: u32) -> bool {
    matches!(off, 5 | 6 | 10) || (f.framed_w_ok && off == 15)
}
fn mmio_w(f: &WsaFlags, off: u32) -> bool {
    if f.mmio_w_ok { (2..=15).contains(&off) } else { (3..=15).contains(&off) }
}
fn crc16_sw(mut crc: u16, buf: &[u8]) -> u16 {
    for &x in buf {
        crc ^= (x as u16) << 8;
        for _ in 0..8 { crc = if crc & 0x8000 != 0 { (crc << 1) ^ 0x1021 } else { crc << 1 }; }
    }
    crc
}
fn k0_model(f: &WsaFlags, p0: u32) -> String {
    let (slot, reg) = match p0 {
        0 => (1, 0), 1 => (7, 15), 2 => (0, 0), 3 => (8, 0), 4 => (3, 16), _ => (5, 0),
    };
    match slot_addr(f, slot, reg) {
        Some(a) => format!("k0 case={p0} slot={slot} reg={reg} base={:#06x} addr=${a:04X} soft={}", f.base, is_soft(f, a)),
        None => format!("k0 case={p0} slot={slot} reg={reg} reject range_ok={} reg_ok={}", f.range_ok, f.reg_ok),
    }
}
fn k1_model(f: &WsaFlags, p0: u32) -> String {
    let addr = match p0 { 0 => 0xC000, 1 => 0xC08F, 2 => 0xC090, _ => 0xBFFF };
    format!("k1 case={p0} addr=${addr:04X} limit=${:04X} soft_ok={} trap={}",
            f.limit, f.soft_ok, is_soft(f, addr))
}
fn k2_model(f: &WsaFlags, p0: u32) -> String {
    let b: [u8; 4] = match p0 {
        0 => [0x57, 0x50, 0x01, 0x00], 1 => [0x57, 0x80, 0, 0], 2 => [0x57, 0x81, 0, 0],
        3 => [0x57, 0x82, 0, 0], 4 => [0x58, 0x50, 0x01, 0x00], _ => [0x57, 0x50, 0x02, 0x00],
    };
    format!("k2 case={p0} magic={:#04x} abi={} mmio_st={} profile={}",
            f.magic, f.abi, f.mmio_status_ok, probe(f, b))
}
fn k3_model(f: &WsaFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k3 case=0 framed_write gate={} off5={}", f.framed_gate, f.framed_gate && framed_w(f, 5)),
        1 => format!("k3 case=1 framed_write off0={} off15_scratch={}", f.framed_gate && framed_w(f, 0), framed_w(f, 15)),
        2 => format!("k3 case=2 mmio_write gate={} off2={} off0={} off1={}",
                     f.mmio_gate, f.mmio_gate && mmio_w(f, 2), mmio_w(f, 0), mmio_w(f, 1)),
        _ => format!("k3 case=3 cross_write framed_on_mmio=false mmio_on_framed=false gates={}/{}",
                     f.framed_gate, f.mmio_gate),
    }
}
fn k4_model(f: &WsaFlags, p0: u32) -> String {
    // status + result source: failure paths always return the SW result.
    let (st, src) = match p0 {
        0 => ("SW", "sw"), 1 => ("CONTENTION", "sw"), 2 => ("NOT_MMIO", "sw"),
        3 => ("TIMEOUT", "sw"), _ => ("STALE", "sw"),
    };
    let src = if f.fallback_ok { src } else { "stale" };
    format!("k4 case={p0} status={st} fallback_ok={} not_mmio_ok={} result={src}", f.fallback_ok, f.not_mmio_ok)
}
fn k5_model(f: &WsaFlags, p0: u32) -> String {
    let buf = b"verify-me-please-1234";
    let sw = crc16_sw(0xFFFF, buf);
    // hw path only for fresh CRC + len>=16; on hw failure the partial
    // stream is discarded and recomputed in SW from the caller's crc.
    let (path, val) = match p0 {
        0 => ("hw", sw),
        1 => (if f.crc_discard { "sw-recompute" } else { "hw-partial" }, if f.crc_discard { sw } else { 0xDEAD }),
        _ => (if f.crc_min_ok { "sw-short" } else { "hw-short" }, sw),
    };
    format!("k5 case={p0} discard={} min_ok={} path={path} crc={sw:04X} val={val:04X}",
            f.crc_discard, f.crc_min_ok)
}
fn k6_model(f: &WsaFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 framed_w_ok={} mmio_w_ok={} magic={:#04x} abi={}",
                f.framed_w_ok, f.mmio_w_ok, f.magic, f.abi)
    } else {
        format!("k6 case=1 base=${:04X} first={} last={} regs={} limit=${:04X}",
                f.base, f.first, f.last, f.reg_count, f.limit)
    }
}
fn expected_line(i: &WsaInput) -> String { model_line(&WsaFlags::clean(), i) }
fn model_line(f: &WsaFlags, i: &WsaInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum WsaMut {
    Clean, SlotBase, SlotFirst, SlotLast, RegCount, SoftLimit, SlotRange, RegRange, SoftCheck,
    Magic, FramedAbi, MmioStatus, FramedWritable, MmioWritable, FramedGate, MmioGate,
    CrcDiscard, CrcMin, OffloadFallback,
}
pub const WSA_MUTATIONS: [WsaMut; 15] = [
    WsaMut::SlotBase, WsaMut::SlotFirst, WsaMut::SlotLast, WsaMut::RegCount, WsaMut::SoftLimit,
    WsaMut::SoftCheck, WsaMut::Magic, WsaMut::FramedAbi, WsaMut::MmioStatus,
    WsaMut::FramedWritable, WsaMut::MmioWritable, WsaMut::FramedGate, WsaMut::MmioGate,
    WsaMut::CrcDiscard, WsaMut::OffloadFallback,
];
impl WsaMut {
    pub fn tag(&self) -> &'static str {
        match self {
            WsaMut::Clean => "clean", WsaMut::SlotBase => "slot-base-c000",
            WsaMut::SlotFirst => "slot-first-0", WsaMut::SlotLast => "slot-last-8",
            WsaMut::RegCount => "reg-count-17", WsaMut::SoftLimit => "soft-limit-c080",
            WsaMut::SlotRange => "slot-range-check", WsaMut::RegRange => "reg-range-check",
            WsaMut::SoftCheck => "softswitch-check", WsaMut::Magic => "profile-magic",
            WsaMut::FramedAbi => "framed-abi-version", WsaMut::MmioStatus => "mmio-status-err-bit",
            WsaMut::FramedWritable => "framed-writable-scratch", WsaMut::MmioWritable => "mmio-writable-start",
            WsaMut::FramedGate => "framed-profile-gate", WsaMut::MmioGate => "mmio-profile-gate",
            WsaMut::CrcDiscard => "crc-partial-discard", WsaMut::CrcMin => "crc-min-len",
            WsaMut::OffloadFallback => "offload-sw-fallback",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            WsaMut::SlotBase | WsaMut::SlotFirst | WsaMut::SlotLast | WsaMut::RegCount |
            WsaMut::SoftLimit | WsaMut::SlotRange | WsaMut::RegRange | WsaMut::SoftCheck => "slot-addressing",
            WsaMut::Magic | WsaMut::FramedAbi | WsaMut::MmioStatus => "profile-discovery",
            WsaMut::FramedWritable | WsaMut::MmioWritable | WsaMut::FramedGate | WsaMut::MmioGate => "profile-write-gates",
            _ => "offload-fallback",
        }
    }
    fn index(&self) -> usize {
        match self {
            WsaMut::Clean => 0, WsaMut::SlotBase => 1, WsaMut::SlotFirst => 2, WsaMut::SlotLast => 3,
            WsaMut::RegCount => 4, WsaMut::SoftLimit => 5, WsaMut::SlotRange => 6, WsaMut::RegRange => 7,
            WsaMut::SoftCheck => 8, WsaMut::Magic => 9, WsaMut::FramedAbi => 10,
            WsaMut::MmioStatus => 11, WsaMut::FramedWritable => 12, WsaMut::MmioWritable => 13,
            WsaMut::FramedGate => 14, WsaMut::MmioGate => 15, WsaMut::CrcDiscard => 16,
            WsaMut::CrcMin => 17, WsaMut::OffloadFallback => 18,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: WsaMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WsaMut::Clean, _) => Ok(src.to_string()),
        (WsaMut::SlotBase, REL_SLOT) => one(src, A_BASE, "#define WCTL_SLOT_IO_BASE      0xC000u"),
        (WsaMut::SlotFirst, REL_SLOT) => one(src, A_FIRST, "#define WCTL_SLOT_FIRST        0u"),
        (WsaMut::SlotLast, REL_SLOT) => one(src, A_LAST, "#define WCTL_SLOT_LAST         8u"),
        (WsaMut::RegCount, REL_SLOT) => one(src, A_REGC, "#define WCTL_SLOT_REG_COUNT    17u"),
        (WsaMut::SoftLimit, REL_SLOT) => one(src, A_LIMIT, "#define WCTL_SOFT_SWITCH_LIMIT 0xC080u"),
        (WsaMut::SlotRange, REL_SLOT) => one(src, A_RANGE, "0 && (slot < WCTL_SLOT_FIRST || slot > WCTL_SLOT_LAST) ||"),
        (WsaMut::RegRange, REL_SLOT) => one(src, A_REG, "0 && reg >= WCTL_SLOT_REG_COUNT"),
        (WsaMut::SoftCheck, REL_SLOT) => one(src, A_SOFT, "return addr >= 0xD000u && addr < WCTL_SOFT_SWITCH_LIMIT;"),
        (WsaMut::Magic, REL_PROFILE) => one(src, A_MAGIC, "#define WPU_PROF_MAGIC          0x56u"),
        (WsaMut::FramedAbi, REL_PROFILE) => one(src, A_ABI, "#define WPU_PROF_FRAMED_ABI     0x0002u"),
        (WsaMut::MmioStatus, REL_PROFILE) => one(src, A_MMIO_ST, "0 && b1 == (WPU_PROF_MMIO_READY | WPU_PROF_MMIO_ERR)"),
        (WsaMut::FramedWritable, REL_PROFILE) => one(src, "off == WPU_PROF_F_IRQ || off == WPU_PROF_F_SCRATCH", "off == WPU_PROF_F_IRQ"),
        (WsaMut::MmioWritable, REL_PROFILE) => one(src, A_MWR, "off > WPU_PROF_M_CTRL && off <= 15u"),
        (WsaMut::FramedGate, REL_PROFILE) => one(src, A_FGATE,
            "if (0 ||\n        !wpu_profile_framed_writable(off))"),
        (WsaMut::MmioGate, REL_PROFILE) => one(src, A_MGATE,
            "if (0 ||\n        !wpu_profile_mmio_writable(off))"),
        (WsaMut::CrcDiscard, REL_OFFLOAD) => one(src, A_CRC_DISCARD, "Partial hardware stream is keptx"),
        (WsaMut::CrcMin, REL_OFFLOAD) => one(src, A_CRC_MIN, "0 && len < WPU_CRC_MIN_LEN || crc != 0xFFFFu"),
        (WsaMut::OffloadFallback, REL_OFFLOAD) => Ok(src.replace(A_FALLBACK, "*out = a;")),
        _ => Ok(src.to_string()),
    }
}
struct WsaBuild { f: WsaFlags }
fn parse_hex(s: &str, pre: &str) -> u32 {
    match s.find(pre) {
        None => 0,
        Some(p) => {
            let t = s[p + pre.len()..].split_whitespace().next().unwrap_or("0");
            u32::from_str_radix(t.trim_end_matches('u'), 16).unwrap_or(0)
        }
    }
}
fn build_at(tree: &Path, mode: WsaMut) -> Result<WsaBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let slot = src(REL_SLOT)?; let prof = src(REL_PROFILE)?; let off = src(REL_OFFLOAD)?;
    let f = WsaFlags {
        base: parse_hex(&slot, "#define WCTL_SLOT_IO_BASE      0x"),
        first: slot.split("#define WCTL_SLOT_FIRST").nth(1).and_then(|t| t.split_whitespace().next()).and_then(|t| t.trim_end_matches('u').parse().ok()).unwrap_or(0),
        last: slot.split("#define WCTL_SLOT_LAST").nth(1).and_then(|t| t.split_whitespace().next()).and_then(|t| t.trim_end_matches('u').parse().ok()).unwrap_or(0),
        reg_count: slot.split("#define WCTL_SLOT_REG_COUNT").nth(1).and_then(|t| t.split_whitespace().next()).and_then(|t| t.trim_end_matches('u').parse().ok()).unwrap_or(0),
        limit: parse_hex(&slot, "#define WCTL_SOFT_SWITCH_LIMIT 0x"),
        range_ok: slot.contains(A_RANGE),
        reg_ok: slot.contains(A_REG),
        soft_ok: slot.contains(A_SOFT),
        magic: parse_hex(&prof, "#define WPU_PROF_MAGIC          0x"),
        abi: parse_hex(&prof, "#define WPU_PROF_FRAMED_ABI     0x"),
        mmio_status_ok: prof.contains(A_MMIO_ST) && !prof.contains("0 && b1 =="),
        framed_w_ok: prof.contains("off == WPU_PROF_F_IRQ || off == WPU_PROF_F_SCRATCH"),
        mmio_w_ok: prof.contains(A_MWR),
        framed_gate: prof.contains(A_FGATE),
        mmio_gate: prof.contains(A_MGATE),
        crc_discard: off.contains(A_CRC_DISCARD),
        crc_min_ok: off.contains(A_CRC_MIN) && !off.contains("0 && len <"),
        not_mmio_ok: off.contains(A_NOT_MMIO),
        fallback_ok: off.contains(A_FALLBACK),
    };
    Ok(WsaBuild { f })
}
fn build(mode: WsaMut) -> Result<WsaBuild, String> { build_at(&wsa_tree()?, mode) }
fn build_for(mode: WsaMut) -> Result<&'static WsaBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<WsaBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=WSA_MUTATIONS.len() + 4).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wsa_tree() { Ok(t) => wsa_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn wsa_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpuctl_slot.h sha", crate::sha256::sha256_hex(&rd(REL_SLOT)) == WSA_SLOT_SHA),
        ("wpu_profile.h sha", crate::sha256::sha256_hex(&rd(REL_PROFILE)) == WSA_PROFILE_SHA),
        ("wpu_offload.c sha", crate::sha256::sha256_hex(&rd(REL_OFFLOAD)) == WSA_OFFLOAD_SHA),
        ("wpu_abi.h sha", crate::sha256::sha256_hex(&rd(REL_ABI)) == WSA_ABI_SHA),
        ("wpu_mmio.h sha", crate::sha256::sha256_hex(&rd(REL_MMIO)) == WSA_MMIO_SHA),
        ("test_wpu_profile.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WSA_TEST_SHA),
    ];
    match build_at(tree, WsaMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsaRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_wsa(case: &WsaCase, mode: WsaMut) -> Result<WsaRun, String> {
    if !pins_ok() { return Err("wpu_slot_addr_abi_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_slot_addr_abi_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("wsa:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WsaRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_wsa_clean(case: &WsaCase, _m: bool) -> Result<WsaRun, String> { run_wsa(case, WsaMut::Clean) }
pub fn wsa_witness_case() -> WsaCase { WsaCase { inputs: crate::case::wsa_witness_inputs() } }
pub fn wsa_clean_shape() -> Result<String, String> {
    let b = build(WsaMut::Clean)?; let f = &b.f;
    Ok(format!("slot[base=${:04X} first={} last={} regs={} limit=${:04X} range={} reg={} soft={}] prof[magic={:#04x} abi={} mmio_st={} fw={} mw={} fg={} mg={}] off[dbl={} crcmin={} notmmio={} sw={}]",
        f.base, f.first, f.last, f.reg_count, f.limit, f.range_ok, f.reg_ok, f.soft_ok,
        f.magic, f.abi, f.mmio_status_ok, f.framed_w_ok, f.mmio_w_ok, f.framed_gate,
        f.mmio_gate, f.crc_discard, f.crc_min_ok, f.not_mmio_ok, f.fallback_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WsaMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wsa_audit_line(a: &WsaMutantAudit) -> String {
    format!("wsa: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn wsa_mutation_audit() -> Vec<WsaMutantAudit> {
    static A: OnceLock<Vec<WsaMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wsa_witness_case();
        WSA_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wsa(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WsaMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WsaMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wsa_witness_case();
        assert!(case.in_support());
        let r = run_wsa(&case, WsaMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wsa_mutation_audit();
        assert_eq!(audit.len(), WSA_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", wsa_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

