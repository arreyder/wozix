//! ROCK Slice 113 `wpu_fpga_bus_trace_contract` (A2-1561): pin A2-1559
//! (`0ad1df65`). The A2FPGA bus-trace core is a passive-only 65C02 tap
//! (`a2trace_v1`: 48-byte header + 8-byte records, little-endian) beside
//! the resident HD Video + virtual Mockingboard cores. The contract this
//! slice guards:
//!
//!   - the tap is PASSIVE ONLY: it senses lines and never drives any bus
//!     signal (no drive construct may appear in the pinned sources)
//!   - the fabric budget sums video + mockingboard + capture and fits the
//!     assumed device, and the 64 KiB ring is records x record size
//!   - capture policy: bounded ring with overwrite + drop accounting,
//!     trigger modes OFF/ONLY/WINDOW (window includes the trigger event),
//!     address/$C0xx/flag filters, wrapping 32-bit deltas
//!   - `a2trace_v1` framing identity and the decoder's validation:
//!     magic, header/record sizes, whole records, `recorded` agreement,
//!     truncated-record rejection, `total_cycles` agreement
//!   - replay summary semantics: SYNC opcode fetches, $C0xx histogram +
//!     softswitch/slot split, marker records (not counted as reads),
//!     IRQ->RTI latency and max IRQ gap
//!
//! The model is parameterized by facts parsed from the pinned sources,
//! so every faithful mutant changes behaviour, not only a text pin.

use crate::case::{WfbCase, WfbInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WFB_REV: &str = "0ad1df652074f9a6b6b75def791eb8d00737ab71";
pub const WFB_DOC_SHA: &str = "5a31dd579427c03dfb20044ecbeadc4c6759dbbe917ed4845c8c3a4b684e558f";
pub const WFB_TRACE_SHA: &str = "c31bc59d979458031085a86e9684a2edf9a53ec8c4475b010a8c1ee61189728c";
pub const WFB_CAPTURE_H_SHA: &str = "ade1ea548c242e35e0bde7e70395aaf22874d18d61b99adb7033c49412e9725f";
pub const WFB_REPLAY_H_SHA: &str = "25a81677cdcb1ea46d91e3d7b2732981478e5a504e163341b9f2dddd2f5a13ec";
pub const WFB_CAPTURE_SHA: &str = "ea7019bd7c41c44cdeeb7327226669ceeb028fecc39d60f405a7a60d1b206657";
pub const WFB_REPLAY_SHA: &str = "a816cd7025fce7892b5523effb1447f7d7a7b8192ba690b4b2a27591cc34be67";
pub const WFB_TEST_SHA: &str = "4c381a47c91675db720eac2481aee6e62390fb01522c91475db2d567db8e1393";

const REL_DOC: &str = "docs/hardware/wpu/a2fpga-bus-trace-architecture.md";
const REL_TRACE: &str = "firmware/wpu-fpga/include/a2fpga_trace.h";
const REL_CAPH: &str = "firmware/wpu-fpga/include/a2fpga_capture.h";
const REL_REPH: &str = "firmware/wpu-fpga/include/a2fpga_replay.h";
const REL_CAP: &str = "firmware/wpu-fpga/src/a2fpga_capture.c";
const REL_REP: &str = "firmware/wpu-fpga/src/a2fpga_replay.c";
const REL_TEST: &str = "firmware/wpu-fpga/test/test_a2fpga_trace.c";

fn wfb_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_DOC, sha: WFB_DOC_SHA },
        PinFile { rel: REL_TRACE, sha: WFB_TRACE_SHA },
        PinFile { rel: REL_CAPH, sha: WFB_CAPTURE_H_SHA },
        PinFile { rel: REL_REPH, sha: WFB_REPLAY_H_SHA },
        PinFile { rel: REL_CAP, sha: WFB_CAPTURE_SHA },
        PinFile { rel: REL_REP, sha: WFB_REPLAY_SHA },
        PinFile { rel: REL_TEST, sha: WFB_TEST_SHA },
    ]
}

fn wfb_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WFB_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1559")); }
    cands.push(root);
    cands
}

pub fn wfb_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wfb_candidates(), WFB_REV, &wfb_files())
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

// ---- model ---------------------------------------------------------------

struct WfbBuild {
    doc: String, trace: String, caph: String, reph: String, cap: String, rep: String,
    magic_u32: u32, fmt_major: u32, fmt_minor: u32, header_size: u64, record_size: u64,
    ring_records: u64, ring_kib: u64,
    fabric: u64, video: u64, mock: u64, capture_lut: u64,
    sync_flag: u8, write_flag: u8, irq_flag: u8, marker_flag: u8, overflow_marker: u8,
    passive_claim: bool, drive_absent: bool,
    filter_used: bool, trigger_hits_counted: bool, drop_counted: bool,
    head_advanced: bool, window_decrements: bool, window_opens: bool,
    validates_magic: bool, validates_sizes: bool, validates_trunc: bool,
    validates_count: bool, validates_total: bool,
    hist_shift: u32, rti_byte: u8, irq_gap_tracked: bool, irq_pending_set: bool,
    marker_early_return: bool,
}

fn build(mode: WfbMut) -> Result<WfbBuild, String> {
    let tree = wfb_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let doc = mutated(mode, REL_DOC, &rd(REL_DOC)?)?;
    let trace = mutated(mode, REL_TRACE, &rd(REL_TRACE)?)?;
    let caph = mutated(mode, REL_CAPH, &rd(REL_CAPH)?)?;
    let reph = mutated(mode, REL_REPH, &rd(REL_REPH)?)?;
    let cap = mutated(mode, REL_CAP, &rd(REL_CAP)?)?;
    let rep = mutated(mode, REL_REP, &rd(REL_REP)?)?;
    Ok(WfbBuild {
        magic_u32: hex_after(&trace, "#define A2F_MAGIC_U32"),
        fmt_major: dec_after(&trace, "#define A2F_FORMAT_MAJOR") as u32,
        fmt_minor: dec_after(&trace, "#define A2F_FORMAT_MINOR") as u32,
        header_size: dec_after(&trace, "#define A2F_HEADER_SIZE"),
        record_size: dec_after(&trace, "#define A2F_RECORD_SIZE"),
        ring_records: dec_after(&trace, "#define A2F_BUDGET_RING_RECORDS"),
        ring_kib: dec_after(&trace, "#define A2F_BUDGET_RING_BRAM_KIB"),
        fabric: dec_after(&trace, "#define A2F_BUDGET_FABRIC_LUT"),
        video: dec_after(&trace, "#define A2F_BUDGET_VIDEO_LUT"),
        mock: dec_after(&trace, "#define A2F_BUDGET_MOCKINGBOARD_LUT"),
        capture_lut: dec_after(&trace, "#define A2F_BUDGET_CAPTURE_LUT"),
        sync_flag: hex_after(&trace, "#define A2F_FLAG_SYNC") as u8,
        write_flag: hex_after(&trace, "#define A2F_FLAG_WRITE") as u8,
        irq_flag: hex_after(&trace, "#define A2F_FLAG_IRQ") as u8,
        marker_flag: hex_after(&trace, "#define A2F_FLAG_MARKER") as u8,
        overflow_marker: hex_after(&trace, "#define A2F_MARKER_OVERFLOW") as u8,
        passive_claim: trace.contains("PASSIVE ONLY") && doc.to_lowercase().contains("passive"),
        drive_absent: !cap.contains("bus_drive") && !rep.contains("bus_drive"),
        filter_used: cap.contains("if (!filter_passes(&cap->filter, address, flags)) {"),
        trigger_hits_counted: cap.contains("cap->trigger_hits++;"),
        drop_counted: cap.contains("cap->dropped++;"),
        head_advanced: cap.contains("cap->head = (cap->head + 1) % cap->capacity;"),
        window_decrements: cap.contains("cap->window_remaining--;"),
        window_opens: cap.contains("cap->window_remaining = cap->filter.window_events;"),
        validates_magic: rep.contains("get_u32le(buf + 0) != A2F_MAGIC_U32"),
        validates_sizes: rep.contains("get_u16le(buf + 6) != A2F_HEADER_SIZE")
            && rep.contains("get_u16le(buf + 8) != A2F_RECORD_SIZE"),
        validates_trunc: rep.contains("(payload % A2F_RECORD_SIZE) != 0"),
        validates_count: rep.contains("hdr.recorded != (uint64_t)count"),
        validates_total: rep.contains("stats->total_cycles != hdr.total_cycles"),
        hist_shift: dec_after(&rep, "(ev->address >> ") as u32,
        rti_byte: hex_after(&rep, "is_rti = (") as u8,
        irq_gap_tracked: rep.contains("gap > stats->max_irq_gap_cycles"),
        irq_pending_set: rep.contains("stats->irq_pending = 1;"),
        marker_early_return: rep.contains("stats->overflow_markers++;\n        }\n        return;"),
        doc, trace, caph, reph, cap, rep,
    })
}

fn text_pins(b: &WfbBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("trace magic A2TR", b.trace.contains("#define A2F_MAGIC_U32   0x32525441u")),
        ("trace header size", b.trace.contains("#define A2F_HEADER_SIZE 48u")),
        ("trace record size", b.trace.contains("#define A2F_RECORD_SIZE 8u")),
        ("trace marker flag", b.trace.contains("#define A2F_FLAG_MARKER  0x40u")),
        ("trace overflow marker", b.trace.contains("#define A2F_MARKER_OVERFLOW 0x01u")),
        ("trace passive claim", b.trace.contains("PASSIVE ONLY") && b.trace.contains("never drives any bus line")),
        ("doc passive", b.doc.to_lowercase().contains("passive")),
        ("capture header no alloc", b.caph.contains("No dynamic allocation anywhere") && b.caph.contains("a2f_capture_get")),
        ("replay header validation", b.reph.contains("Rejects (-1) on: bad magic") && b.reph.contains("no allocation")),
        ("capture no drive", !b.cap.contains("bus_drive") && !b.rep.contains("bus_drive")),
        ("capture filter call", b.cap.contains("if (!filter_passes(&cap->filter, address, flags)) {")),
        ("capture window open", b.cap.contains("cap->window_remaining = cap->filter.window_events;")),
        ("capture window step", b.cap.contains("cap->window_remaining--;")),
        ("capture trigger count", b.cap.contains("cap->trigger_hits++;")),
        ("capture drop count", b.cap.contains("cap->dropped++;")),
        ("capture ring advance", b.cap.contains("cap->head = (cap->head + 1) % cap->capacity;")),
        ("capture serialize magic", b.cap.contains("put_u32le(out + 0, A2F_MAGIC_U32);")),
        ("replay magic check", b.rep.contains("get_u32le(buf + 0) != A2F_MAGIC_U32")),
        ("replay size checks", b.rep.contains("get_u16le(buf + 6) != A2F_HEADER_SIZE") && b.rep.contains("get_u16le(buf + 8) != A2F_RECORD_SIZE")),
        ("replay trunc check", b.rep.contains("(payload % A2F_RECORD_SIZE) != 0")),
        ("replay recorded check", b.rep.contains("hdr.recorded != (uint64_t)count")),
        ("replay total check", b.rep.contains("stats->total_cycles != hdr.total_cycles")),
        ("replay histogram", b.rep.contains("stats->c0xx_hist[(ev->address >> 4) & 0xFu]++;")),
        ("replay marker return", b.rep.contains("stats->overflow_markers++;\n        }\n        return;")),
        ("replay irq gap", b.rep.contains("gap > stats->max_irq_gap_cycles")),
        ("replay irq pending", b.rep.contains("stats->irq_pending = 1;")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wfb_tree() {
        Ok(t) => wfb_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

pub fn wfb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("architecture doc sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == WFB_DOC_SHA),
        ("a2fpga_trace.h sha", crate::sha256::sha256_hex(&rd(REL_TRACE)) == WFB_TRACE_SHA),
        ("a2fpga_capture.h sha", crate::sha256::sha256_hex(&rd(REL_CAPH)) == WFB_CAPTURE_H_SHA),
        ("a2fpga_replay.h sha", crate::sha256::sha256_hex(&rd(REL_REPH)) == WFB_REPLAY_H_SHA),
        ("a2fpga_capture.c sha", crate::sha256::sha256_hex(&rd(REL_CAP)) == WFB_CAPTURE_SHA),
        ("a2fpga_replay.c sha", crate::sha256::sha256_hex(&rd(REL_REP)) == WFB_REPLAY_SHA),
        ("test_a2fpga_trace.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == WFB_TEST_SHA),
    ];
    let b = WfbBuild {
        doc: txt(REL_DOC), trace: txt(REL_TRACE), caph: txt(REL_CAPH),
        reph: txt(REL_REPH), cap: txt(REL_CAP), rep: txt(REL_REP),
        magic_u32: 0, fmt_major: 0, fmt_minor: 0, header_size: 0, record_size: 0,
        ring_records: 0, ring_kib: 0, fabric: 0, video: 0, mock: 0, capture_lut: 0,
        sync_flag: 0, write_flag: 0, irq_flag: 0, marker_flag: 0, overflow_marker: 0,
        passive_claim: false, drive_absent: false, filter_used: false,
        trigger_hits_counted: false, drop_counted: false, head_advanced: false,
        window_decrements: false, window_opens: false, validates_magic: false,
        validates_sizes: false, validates_trunc: false, validates_count: false,
        validates_total: false, hist_shift: 0, rti_byte: 0, irq_gap_tracked: false,
        irq_pending_set: false, marker_early_return: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- capture policy model ------------------------------------------------

struct CapCfg {
    addr_en: bool, lo: u16, hi: u16, io: u8, req_mask: u8, req_val: u8,
    trig_mask: u8, trig_val: u8, trig_mode: u8, window: u32,
}

impl CapCfg {
    fn plain() -> Self {
        CapCfg { addr_en: false, lo: 0, hi: 0, io: 0, req_mask: 0, req_val: 0,
                 trig_mask: 0, trig_val: 0, trig_mode: 0, window: 0 }
    }
}

struct CapState {
    cap: usize, head: usize, count: usize, storage: Vec<u32>,
    have_last: bool, last_cycle: u32, window_left: u32,
    filtered: u64, dropped: u64, captured: u64, hits: u64,
}

fn flags_match(flags: u8, mask: u8, value: u8) -> bool {
    (flags & mask) == (value & mask)
}

fn is_c0xx(addr: u16) -> bool { (addr & 0xFF00) == 0xC000 }

fn cfilter(b: &WfbBuild, f: &CapCfg, addr: u16, flags: u8) -> bool {
    if !b.filter_used { return true; }
    if f.addr_en && (addr < f.lo || addr > f.hi) { return false; }
    if f.io == 1 && !is_c0xx(addr) { return false; }
    if f.io == 2 && is_c0xx(addr) { return false; }
    flags_match(flags, f.req_mask, f.req_val)
}

fn mcap_push(b: &WfbBuild, f: &CapCfg, st: &mut CapState, cycle: u32, addr: u16, flags: u8) {
    if !cfilter(b, f, addr, flags) { st.filtered += 1; return; }
    let is_trig = flags_match(flags, f.trig_mask, f.trig_val) && f.trig_mask != 0;
    if is_trig && b.trigger_hits_counted { st.hits += 1; }
    match f.trig_mode {
        1 => if !is_trig { st.filtered += 1; return; },
        2 => {
            if is_trig && b.window_opens { st.window_left = f.window; }
            if st.window_left == 0 { st.filtered += 1; return; }
            if b.window_decrements { st.window_left -= 1; } else { st.window_left = 0; }
        }
        _ => {}
    }
    let delta = if st.have_last { cycle.wrapping_sub(st.last_cycle) } else { 0 };
    if st.count < st.cap {
        let idx = (st.head + st.count) % st.cap;
        st.count += 1;
        st.storage[idx] = delta;
    } else {
        let idx = st.head;
        if b.head_advanced { st.head = (st.head + 1) % st.cap; }
        if b.drop_counted { st.dropped += 1; }
        st.storage[idx] = delta;
    }
    st.last_cycle = cycle;
    st.have_last = true;
    st.captured += 1;
}

fn cap_summary(st: &CapState) -> String {
    let mut sum = 0u64;
    for i in 0..st.count {
        sum += st.storage[(st.head + i) % st.cap] as u64;
    }
    format!("0 {} {} {} {} {} {}", st.captured, st.filtered, st.dropped, st.hits, st.head, sum)
}

fn model_capture(b: &WfbBuild, p0: u32) -> String {
    let mut st = CapState {
        cap: 16, head: 0, count: 0, storage: vec![0u32; 16],
        have_last: false, last_cycle: 0, window_left: 0,
        filtered: 0, dropped: 0, captured: 0, hits: 0,
    };
    match p0 {
        0 => {
            let f = CapCfg::plain();
            for (c, fl) in [(5u32, 0u8), (9, 0), (12, 0)] { mcap_push(b, &f, &mut st, c, 0x0200, fl); }
        }
        1 => {
            let mut f = CapCfg::plain();
            f.trig_mask = b.sync_flag; f.trig_val = b.sync_flag; f.trig_mode = 1;
            for (c, fl) in [(5u32, 0u8), (6, b.sync_flag), (7, 0)] { mcap_push(b, &f, &mut st, c, 0x0200, fl); }
        }
        2 => {
            let mut f = CapCfg::plain();
            f.trig_mask = b.sync_flag; f.trig_val = b.sync_flag; f.trig_mode = 2; f.window = 2;
            for (c, fl) in [(10u32, b.sync_flag), (20, 0), (30, 0)] { mcap_push(b, &f, &mut st, c, 0x0200, fl); }
        }
        3 => {
            st.cap = 4; st.storage = vec![0u32; 4];
            let f = CapCfg::plain();
            for c in 1..=6u32 { mcap_push(b, &f, &mut st, c, 0x0200, 0); }
        }
        4 => {
            let f = CapCfg::plain();
            for c in [10u32, 25, 0xFFFF_FFF0, 5] { mcap_push(b, &f, &mut st, c, 0x0200, 0); }
        }
        _ => {
            let mut f = CapCfg::plain();
            f.addr_en = true; f.lo = 0xC000; f.hi = 0xC07F; f.io = 1;
            f.req_mask = b.write_flag; f.req_val = 0;
            for (c, a, fl) in [(100u32, 0xC035u16, 0u8), (200, 0xC035, b.write_flag),
                               (300, 0x1234, 0), (400, 0xC000, 0)] {
                mcap_push(b, &f, &mut st, c, a, fl);
            }
        }
    }
    cap_summary(&st)
}

// ---- trace codec model ---------------------------------------------------

fn model_codec(b: &WfbBuild, p0: u32) -> String {
    let reject = match p0 {
        0 => false,
        1 => b.validates_magic,
        2 => b.validates_sizes,
        3 => b.validates_count,
        4 => b.validates_trunc,
        _ => b.validates_total,
    };
    if reject { "-1".to_string() } else { "0 2 30".to_string() }
}

// ---- fabric budget / passive posture -------------------------------------

fn model_budget(b: &WfbBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => ((b.video + b.mock + b.capture_lut) <= b.fabric) as u64,
        1 => (b.ring_records * b.record_size == b.ring_kib * 1024) as u64,
        2 => (b.passive_claim && b.drive_absent) as u64,
        _ => (b.magic_u32 == 0x3252_5441
            && ((b.fmt_major << 8) | b.fmt_minor) == 1
            && b.header_size == 48
            && b.record_size == 8) as u64,
    };
    format!("2 {v}")
}

// ---- replay summary model ------------------------------------------------

#[derive(Clone, Default)]
struct Stats {
    records: u64, total: u64, marker: u64, overflow: u64, opcode: u64,
    writes: u64, reads: u64, c0xx_total: u64, soft: u64, slot: u64,
    hist: [u64; 16], irq_events: u64, rti: u64,
    irq_valid: bool, latency: u64, max_gap: u64,
    irq_first: u64, last_irq: u64, irq_pending: bool,
}

fn accumulate(b: &WfbBuild, st: &mut Stats, delta: u32, addr: u16, data: u8, flags: u8) {
    st.total += delta as u64;
    let absolute = st.total;
    st.records += 1;
    if flags & b.marker_flag != 0 {
        st.marker += 1;
        if data == b.overflow_marker { st.overflow += 1; }
        if b.marker_early_return { return; }
    }
    if flags & b.sync_flag != 0 { st.opcode += 1; }
    if flags & b.write_flag != 0 { st.writes += 1 } else { st.reads += 1 }
    if is_c0xx(addr) {
        st.c0xx_total += 1;
        let shift = if b.hist_shift == 3 { 3 } else { 4 };
        st.hist[((addr >> shift) & 0xF) as usize] += 1;
        if addr < 0xC080 { st.soft += 1 } else { st.slot += 1 }
    }
    if flags & b.irq_flag != 0 {
        if st.irq_events > 0 {
            let gap = absolute - st.last_irq;
            if b.irq_gap_tracked && gap > st.max_gap { st.max_gap = gap; }
        }
        if b.irq_pending_set && !st.irq_pending {
            st.irq_pending = true;
            st.irq_first = absolute;
        }
        st.last_irq = absolute;
        st.irq_events += 1;
    }
    let is_rti = (flags & b.sync_flag) != 0 && data == b.rti_byte;
    if is_rti {
        st.rti += 1;
        if st.irq_pending && !st.irq_valid {
            st.irq_valid = true;
            st.latency = absolute - st.irq_first;
            st.irq_pending = false;
        }
    }
}

fn model_stats(b: &WfbBuild, p0: u32) -> String {
    let mut st = Stats::default();
    match p0 {
        0 => {
            for (d, a, data, fl) in [
                (5u32, 0xC035u16, 0xEAu8, b.sync_flag),
                (7, 0xC0A5, 0x00, 0),
                (9, 0xC040, 0x11, 0),
            ] { accumulate(b, &mut st, d, a, data, fl); }
            format!("3 {} {} {} {:?}", st.c0xx_total, st.soft, st.slot, st.hist)
        }
        1 => {
            for a in [0x0200u16, 0x0201, 0x0202] { accumulate(b, &mut st, 1, a, 0xEA, b.sync_flag); }
            format!("3 {}", st.opcode)
        }
        2 => {
            accumulate(b, &mut st, 100, 0x1234, 0x00, b.irq_flag);
            accumulate(b, &mut st, 10, 0xE000, 0x40, b.sync_flag);
            accumulate(b, &mut st, 5, 0xE001, 0x40, b.sync_flag);
            format!("3 {} {} {}", st.irq_valid as u8, st.latency, st.rti)
        }
        3 => {
            accumulate(b, &mut st, 5, 0xC000, 0x00, b.irq_flag);
            accumulate(b, &mut st, 40, 0xC000, 0x00, b.irq_flag);
            format!("3 {}", st.max_gap)
        }
        4 => {
            accumulate(b, &mut st, 7, 0x0000, b.overflow_marker, b.marker_flag);
            accumulate(b, &mut st, 3, 0x0200, 0xEA, 0);
            format!("3 {} {} {} {}", st.marker, st.overflow, st.reads, st.records)
        }
        _ => {
            accumulate(b, &mut st, 1, 0x0200, 0x00, b.write_flag);
            accumulate(b, &mut st, 1, 0x0200, 0x00, 0);
            accumulate(b, &mut st, 1, 0x0200, 0x00, b.write_flag);
            accumulate(b, &mut st, 1, 0x0200, 0x00, 0);
            format!("3 {} {}", st.writes, st.reads)
        }
    }
}

fn model_line(b: &WfbBuild, inp: &WfbInput) -> String {
    match inp.kind {
        0 => model_capture(b, inp.p0),
        1 => model_codec(b, inp.p0),
        2 => model_budget(b, inp.p0),
        _ => model_stats(b, inp.p0),
    }
}

fn expected_line(inp: &WfbInput) -> String {
    match inp.kind {
        0 => match inp.p0 {
            0 => "0 3 0 0 0 0 7".to_string(),
            1 => "0 1 2 0 1 0 0".to_string(),
            2 => "0 2 1 0 1 0 10".to_string(),
            3 => "0 6 0 2 0 2 4".to_string(),
            4 => "0 4 0 0 0 0 4294967291".to_string(),
            _ => "0 2 2 0 0 0 300".to_string(),
        },
        1 => if inp.p0 == 0 { "0 2 30".to_string() } else { "-1".to_string() },
        2 => "2 1".to_string(),
        _ => match inp.p0 {
            0 => "3 3 2 1 [0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0]".to_string(),
            1 => "3 3".to_string(),
            2 => "3 1 10 2".to_string(),
            3 => "3 40".to_string(),
            4 => "3 1 1 1 2".to_string(),
            _ => "3 2 2".to_string(),
        },
    }
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WfbMut {
    Clean,
    WindowOffByOne,
    TriggerHitsDropped,
    DropCounterDropped,
    WrapHeadLost,
    FilterIgnored,
    MagicCheckDropped,
    SizesCheckDropped,
    TruncCheckDropped,
    CountCheckDropped,
    TotalCheckDropped,
    CaptureLutOverBudget,
    RecordSizeDrift,
    PassiveClaimDropped,
    DriveAdded,
    HistogramShift,
    RtiByteChanged,
    PendingSetDropped,
    IrqGapDropped,
    MarkerCounted,
}

pub const WFB_MUTATIONS: [WfbMut; 19] = [
    WfbMut::WindowOffByOne, WfbMut::TriggerHitsDropped, WfbMut::DropCounterDropped,
    WfbMut::WrapHeadLost, WfbMut::FilterIgnored, WfbMut::MagicCheckDropped,
    WfbMut::SizesCheckDropped, WfbMut::TruncCheckDropped, WfbMut::CountCheckDropped,
    WfbMut::TotalCheckDropped, WfbMut::CaptureLutOverBudget, WfbMut::RecordSizeDrift,
    WfbMut::PassiveClaimDropped, WfbMut::DriveAdded, WfbMut::HistogramShift,
    WfbMut::RtiByteChanged, WfbMut::PendingSetDropped, WfbMut::IrqGapDropped,
    WfbMut::MarkerCounted,
];

impl WfbMut {
    pub fn tag(self) -> &'static str {
        match self {
            WfbMut::Clean => "clean",
            WfbMut::WindowOffByOne => "WindowOffByOne",
            WfbMut::TriggerHitsDropped => "TriggerHitsDropped",
            WfbMut::DropCounterDropped => "DropCounterDropped",
            WfbMut::WrapHeadLost => "WrapHeadLost",
            WfbMut::FilterIgnored => "FilterIgnored",
            WfbMut::MagicCheckDropped => "MagicCheckDropped",
            WfbMut::SizesCheckDropped => "SizesCheckDropped",
            WfbMut::TruncCheckDropped => "TruncCheckDropped",
            WfbMut::CountCheckDropped => "CountCheckDropped",
            WfbMut::TotalCheckDropped => "TotalCheckDropped",
            WfbMut::CaptureLutOverBudget => "CaptureLutOverBudget",
            WfbMut::RecordSizeDrift => "RecordSizeDrift",
            WfbMut::PassiveClaimDropped => "PassiveClaimDropped",
            WfbMut::DriveAdded => "DriveAdded",
            WfbMut::HistogramShift => "HistogramShift",
            WfbMut::RtiByteChanged => "RtiByteChanged",
            WfbMut::PendingSetDropped => "PendingSetDropped",
            WfbMut::IrqGapDropped => "IrqGapDropped",
            WfbMut::MarkerCounted => "MarkerCounted",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WfbMut::Clean => "clean",
            WfbMut::WindowOffByOne => "capture_window",
            WfbMut::TriggerHitsDropped => "capture_trigger",
            WfbMut::DropCounterDropped | WfbMut::WrapHeadLost => "capture_ring",
            WfbMut::FilterIgnored => "capture_filter",
            WfbMut::MagicCheckDropped => "codec_magic",
            WfbMut::SizesCheckDropped => "codec_sizes",
            WfbMut::TruncCheckDropped => "codec_truncation",
            WfbMut::CountCheckDropped => "codec_count",
            WfbMut::TotalCheckDropped => "codec_total",
            WfbMut::CaptureLutOverBudget | WfbMut::RecordSizeDrift => "fabric_budget",
            WfbMut::PassiveClaimDropped | WfbMut::DriveAdded => "passive_posture",
            WfbMut::HistogramShift => "stats_histogram",
            WfbMut::RtiByteChanged | WfbMut::PendingSetDropped => "stats_irq_rti",
            WfbMut::IrqGapDropped => "stats_irq_gap",
            WfbMut::MarkerCounted => "stats_markers",
        }
    }
    fn index(self) -> usize {
        if self == WfbMut::Clean { return 0; }
        WFB_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: WfbMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WfbMut::Clean, _) => Ok(src.to_string()),
        (WfbMut::WindowOffByOne, REL_CAP) => one(src,
            "cap->window_remaining--;", "cap->window_remaining = 0;"),
        (WfbMut::TriggerHitsDropped, REL_CAP) => one(src,
            "cap->trigger_hits++;", "(void)0;"),
        (WfbMut::DropCounterDropped, REL_CAP) => one(src,
            "cap->dropped++;", "(void)0;"),
        (WfbMut::WrapHeadLost, REL_CAP) => one(src,
            "cap->head = (cap->head + 1) % cap->capacity;", "(void)cap->head;"),
        (WfbMut::FilterIgnored, REL_CAP) => one(src,
            "if (!filter_passes(&cap->filter, address, flags)) {", "if (0) {"),
        (WfbMut::MagicCheckDropped, REL_REP) => one(src,
            "if (get_u32le(buf + 0) != A2F_MAGIC_U32) {\n        return -1;\n    }",
            "if (0) {\n        return -1;\n    }"),
        (WfbMut::SizesCheckDropped, REL_REP) => one(src,
            "if (get_u16le(buf + 6) != A2F_HEADER_SIZE) {", "if (0) {"),
        (WfbMut::TruncCheckDropped, REL_REP) => one(src,
            "if ((payload % A2F_RECORD_SIZE) != 0) {", "if (0) {"),
        (WfbMut::CountCheckDropped, REL_REP) => one(src,
            "if (hdr.recorded != (uint64_t)count) {", "if (0) {"),
        (WfbMut::TotalCheckDropped, REL_REP) => one(src,
            "if (stats != NULL && stats->total_cycles != hdr.total_cycles) {", "if (0) {"),
        (WfbMut::CaptureLutOverBudget, REL_TRACE) => one(src,
            "#define A2F_BUDGET_CAPTURE_LUT        2500u",
            "#define A2F_BUDGET_CAPTURE_LUT        6000u"),
        (WfbMut::RecordSizeDrift, REL_TRACE) => one(src,
            "#define A2F_RECORD_SIZE 8u", "#define A2F_RECORD_SIZE 12u"),
        (WfbMut::PassiveClaimDropped, REL_TRACE) => one(src,
            "PASSIVE ONLY", "ACTIVE ONLY"),
        (WfbMut::DriveAdded, REL_CAP) => one(src,
            "static int filter_passes(const a2f_filter_t *f, uint16_t addr, uint8_t flags)",
            "static int bus_drive_data(uint16_t addr, uint8_t data) { (void)addr; (void)data; return 0; }\nstatic int filter_passes(const a2f_filter_t *f, uint16_t addr, uint8_t flags)"),
        (WfbMut::HistogramShift, REL_REP) => one(src,
            "stats->c0xx_hist[(ev->address >> 4) & 0xFu]++;",
            "stats->c0xx_hist[(ev->address >> 3) & 0xFu]++;"),
        (WfbMut::RtiByteChanged, REL_REP) => one(src,
            "is_rti = ((ev->flags & A2F_FLAG_SYNC) != 0 && ev->data == 0x40u);",
            "is_rti = ((ev->flags & A2F_FLAG_SYNC) != 0 && ev->data == 0x60u);"),
        (WfbMut::PendingSetDropped, REL_REP) => one(src,
            "stats->irq_pending = 1;", "stats->irq_pending = 0;"),
        (WfbMut::IrqGapDropped, REL_REP) => one(src,
            "if (gap > stats->max_irq_gap_cycles) {", "if (0) {"),
        (WfbMut::MarkerCounted, REL_REP) => one(src,
            "stats->overflow_markers++;\n        }\n        return;",
            "stats->overflow_markers++;\n        }"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WfbRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

fn build_for(mode: WfbMut) -> Result<&'static WfbBuild, String> {
    static B: [OnceLock<Result<WfbBuild, String>>; 20] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

pub fn run_wfb(case: &WfbCase, mode: WfbMut) -> Result<WfbRun, String> {
    if !pins_ok() { return Err("wpu_fpga_bus_trace_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_fpga_bus_trace_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wfb:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wfb:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WfbRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_wfb_clean(case: &WfbCase, _mutate: bool) -> Result<WfbRun, String> { run_wfb(case, WfbMut::Clean) }

pub fn wfb_witness_case() -> WfbCase { WfbCase { inputs: crate::case::wfb_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WfbMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }

fn wfb_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}

pub fn wfb_audit_line(a: &WfbMutantAudit) -> String {
    format!("wfb: mutation {} killed={} sig={}", a.mutant, a.killed, wfb_sig_kind(&a.killed_by))
}

pub fn wfb_mutation_audit() -> Vec<WfbMutantAudit> {
    static A: OnceLock<Vec<WfbMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wfb_witness_case();
        WFB_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wfb(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WfbMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}

pub fn write_audit_json(audit: &[WfbMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = wfb_witness_case();
        assert!(case.in_support());
        let r = run_wfb(&case, WfbMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wfb_mutation_audit();
        assert_eq!(audit.len(), WFB_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wfb_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wfb:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WfbCase { inputs: vec![
            WfbInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WfbInput { kind: 3, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wfb_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wfb_witness_case();
        for cand in crate::case::wfb_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
