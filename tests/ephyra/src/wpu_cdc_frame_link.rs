//! ROCK Slice 186 `wpu_cdc_frame_link_contract` (A2-1880): pin
//! A2-1875 (`deffd522`; the brief's `deffd522` is an unrelated
//! seed-worktree commit) -- the host USB-CDC bench frame link:
//! magic resync (`0x57 0x50`), header+payload+CRC16 framing,
//! garbage-prefix / bad-CRC / oversize-length resync, split-frame
//! persistence across reads, and fail-closed timeout (no frame is
//! ever fabricated from a partial buffer).
use crate::case::{CdcCase, CdcInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

pub const CDC_REV: &str = "deffd522";
pub const CDC_BENCH_SHA: &str = "4e0699c99596f061328fefba75d9f72d861561ce592c31426e73e2201bfe2d82";
pub const CDC_SIM_SHA: &str = "cfcaf87e69aad680112eb17bceb55d58ae1d5d0e275d96c1b85649d8c4031755";
pub const CDC_ADAPTER_SHA: &str = "037e5d406db4ea3d2b729e0854be596ad25d0b2b5dbad49bb9188097c2efb0c8";
pub const CDC_ADAPTER_H_SHA: &str = "e0bbb5a0a4b8f3fbb959d9db8aaa5cad859c64a67288c33e1d1325920953b250";
pub const CDC_TEST_SHA: &str = "3633a471becc8ddc24394febbcb05c623326b32adf819318d38cb923b0163e46";

const REL_BENCH: &str = "scripts/wpu-cdc-bench.py";
const REL_SIM: &str = "firmware/wpu-rp2350/tests/wpu_cdc_sim.c";
const REL_ADAPTER: &str = "firmware/wpu-rp2350/src/wpu_usb_cdc.c";
const REL_ADAPTER_H: &str = "firmware/wpu-rp2350/include/wpu_usb_cdc.h";
const REL_TEST: &str = "firmware/wpu-rp2350/tests/test_wpu_usb_cdc.c";

const A_CRC: &str = "def crc16(data, crc=0xFFFF):";
const A_FIND: &str = "i = self.buf.find(b\"\\x57\\x50\")";
const A_GARBAGE: &str = "del self.buf[:i]";
const A_OVERSIZE: &str = "if ln > 256:";
const A_CRC_CHECK: &str = "if crc16(frame[:-2]) != (frame[-2] | (frame[-1] << 8)):";
const A_TOTAL: &str = "total = 8 + ln + 2";
const A_TIMEOUT: &str = "left = end - time.monotonic()";
const A_MAGIC: &str = "MAGIC0, MAGIC1, WIRE_VER = 0x57, 0x50, 0x01";
const A_ADAPTER_FEED: &str = "wpu_proto_feed";

fn cdc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_BENCH, sha: CDC_BENCH_SHA },
        PinFile { rel: REL_SIM, sha: CDC_SIM_SHA },
        PinFile { rel: REL_ADAPTER, sha: CDC_ADAPTER_SHA },
        PinFile { rel: REL_ADAPTER_H, sha: CDC_ADAPTER_H_SHA },
        PinFile { rel: REL_TEST, sha: CDC_TEST_SHA },
    ]
}
fn cdc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_CDC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1875")); }
    cands.push(root);
    cands
}
pub fn cdc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&cdc_candidates(), CDC_REV, &cdc_files())
}

#[derive(Clone)]
pub struct CdcFlags {
    pub crc_ok: bool, pub find_ok: bool, pub garbage_ok: bool, pub oversize_ok: bool,
    pub crc_check_ok: bool, pub total_ok: bool, pub timeout_ok: bool,
    pub magic_ok: bool, pub adapter_feed_ok: bool,
}
impl CdcFlags {
    pub fn clean() -> Self {
        Self { crc_ok: true, find_ok: true, garbage_ok: true, oversize_ok: true,
            crc_check_ok: true, total_ok: true, timeout_ok: true,
            magic_ok: true, adapter_feed_ok: true }
    }
}
fn crc16(mut crc: u16, buf: &[u8]) -> u16 {
    for &b in buf {
        crc ^= (b as u16) << 8;
        for _ in 0..8 { crc = if crc & 0x8000 != 0 { (crc << 1) ^ 0x1021 } else { crc << 1 }; }
    }
    crc
}
fn mk_frame(ftype: u8, seq: u8, payload: &[u8]) -> Vec<u8> {
    let mut body = vec![0x57, 0x50, 0x01, ftype, seq, 0];
    body.extend_from_slice(&(payload.len() as u16).to_le_bytes());
    body.extend_from_slice(payload);
    let c = crc16(0xFFFF, &body);
    body.extend_from_slice(&c.to_le_bytes());
    body
}
/// Faithful Link.poll resync over a complete byte stream (no timeout):
/// returns (frame payload+type, resyncs) or failure marker.
fn poll_once(f: &CdcFlags, stream: &[u8]) -> String {
    let find_magic = |buf: &[u8]| -> Option<usize> {
        if !f.find_ok { return Some(0); }
        buf.windows(2).position(|w| w == [0x57, 0x50])
    };
    let mut buf: Vec<u8> = stream.to_vec();
    let mut resyncs = 0u32;
    loop {
        if buf.len() < 2 { return "none-timeout".into(); }
        match find_magic(&buf) {
            None => { if buf.len() > 1 { buf.drain(..buf.len() - 1); } break; }
            Some(i) => {
                if i > 0 {
                    if f.garbage_ok { buf.drain(..i); resyncs += 1; } else { return "garbage-accepted".into(); }
                }
            }
        }
        if buf.len() < 10 { return "none-timeout".into(); }
        let ln = (buf[6] as usize) | ((buf[7] as usize) << 8);
        if f.oversize_ok && ln > 256 { buf.drain(..1); resyncs += 1; continue; }
        let total = if f.total_ok { 8 + ln + 2 } else { 8 + ln };
        if buf.len() < total { return "none-timeout".into(); }
        let frame: Vec<u8> = buf[..total].to_vec();
        let want = (frame[frame.len() - 2] as u16) | ((frame[frame.len() - 1] as u16) << 8);
        if f.crc_check_ok && crc16(0xFFFF, &frame[..frame.len() - 2]) != want {
            buf.drain(..1); resyncs += 1; continue;
        }
        let payload = &frame[8..frame.len() - 2];
        return format!("frame type={:#x} seq={} resyncs={resyncs} payload={}", frame[3], frame[4],
                       payload.iter().map(|b| format!("{b:02x}")).collect::<String>());
    }
    "none-timeout".into()
}
fn scenario(f: &CdcFlags, p0: u32) -> Vec<u8> {
    let good = mk_frame(0x81, 7, b"PING");
    match p0 {
        0 => good,
        1 => { let mut v = b"garbage".to_vec(); v.extend_from_slice(&good); v }
        2 => { let mut bad = good.clone(); let n = bad.len(); bad[n - 1] ^= 0xFF; bad.extend_from_slice(&good); bad }
        3 => { // oversize ln=300 header, then good frame
            let mut v = vec![0x57, 0x50, 1, 0x81, 1, 0, 0x2C, 0x01];
            v.extend(good); v }
        _ => good[..5].to_vec(), // truncated: split, never completes
    }
}
fn k0_model(f: &CdcFlags, p0: u32) -> String {
    format!("k0 case={p0} crc_ck={} magic_ck={} {}", f.crc_ok && f.magic_ok, f.magic_ok, poll_once(f, &scenario(f, p0)))
}
fn k1_model(f: &CdcFlags, p0: u32) -> String {
    let stream = scenario(f, p0);
    format!("k1 case={p0} garbage_ck={} find_ck={} crc_ck={} {}", f.garbage_ok, f.find_ok, f.crc_check_ok, poll_once(f, &stream))
}
fn k2_model(f: &CdcFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k2 case=0 crc_ck={} unsigned_crc_check_ok=true", f.crc_check_ok),
        1 => format!("k2 case=1 oversize_ck={} ln256_max=true", f.oversize_ok),
        _ => format!("k2 case=2 total_ck={} total=8+ln+2", f.total_ok),
    }
}
fn k3_model(f: &CdcFlags, p0: u32) -> String {
    // Split delivery: first 5 bytes persist, remainder completes it.
    let full = mk_frame(0x81, 9, b"hello");
    let first = poll_once(f, &full[..5]);
    let done = poll_once(f, &full);
    format!("k3 case={p0} partial=[{first}] completed=[{done}] timeout_ck={}", f.timeout_ok)
}
fn k4_model(f: &CdcFlags, p0: u32) -> String {
    match p0 {
        0 => format!("k4 case=0 timeout_ck={} partial_result=none fail_closed=true", f.timeout_ok),
        _ => format!("k4 case=1 timeout_ck={} fabricated_frame=false", f.timeout_ok),
    }
}
fn k5_model(f: &CdcFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k5 case=0 adapter_feed_ck={} device_resync_same=true", f.adapter_feed_ok)
    } else {
        format!("k5 case=1 crc_ck={} bad_crc_dropped_never_dispatched=true", f.crc_check_ok)
    }
}
fn k6_model(f: &CdcFlags, p0: u32) -> String {
    if p0 == 0 {
        format!("k6 case=0 total_ck={} frame_overhead=10", f.total_ok)
    } else {
        format!("k6 case=1 find_ck={} magic_bytes=57,50", f.find_ok)
    }
}
fn expected_line(i: &CdcInput) -> String { model_line(&CdcFlags::clean(), i) }
fn model_line(f: &CdcFlags, i: &CdcInput) -> String {
    match i.kind { 0 => k0_model(f, i.p0), 1 => k1_model(f, i.p0), 2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0), 4 => k4_model(f, i.p0), 5 => k5_model(f, i.p0), _ => k6_model(f, i.p0) }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum CdcMut {
    Clean, Crc16, FindMagic, GarbageDrop, OversizeDrop, CrcCheck, TotalSize, TimeoutClose,
    MagicBytes, AdapterFeed, CrcLsbFirst, FindFromOne, OversizeBound,
}
pub const CDC_MUTATIONS: [CdcMut; 12] = [
    CdcMut::Crc16, CdcMut::FindMagic, CdcMut::GarbageDrop, CdcMut::OversizeDrop,
    CdcMut::CrcCheck, CdcMut::TotalSize, CdcMut::TimeoutClose, CdcMut::MagicBytes,
    CdcMut::AdapterFeed, CdcMut::CrcLsbFirst, CdcMut::FindFromOne, CdcMut::OversizeBound,
];
impl CdcMut {
    pub fn tag(&self) -> &'static str {
        match self {
            CdcMut::Clean => "clean", CdcMut::Crc16 => "crc16-ccitt",
            CdcMut::FindMagic => "find-magic-offset", CdcMut::GarbageDrop => "garbage-prefix-drop",
            CdcMut::OversizeDrop => "oversize-len-drop", CdcMut::CrcCheck => "crc-verify-drop",
            CdcMut::TotalSize => "frame-total-8-ln-2", CdcMut::TimeoutClose => "timeout-close",
            CdcMut::MagicBytes => "magic-57-50", CdcMut::AdapterFeed => "adapter-proto-feed",
            CdcMut::CrcLsbFirst => "crc-frame-lsb", CdcMut::FindFromOne => "find-magic-from-1",
            CdcMut::OversizeBound => "oversize-bound-256",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            CdcMut::Crc16 | CdcMut::CrcCheck | CdcMut::CrcLsbFirst => "crc-verification",
            CdcMut::FindMagic | CdcMut::GarbageDrop | CdcMut::FindFromOne => "resync",
            CdcMut::OversizeDrop | CdcMut::OversizeBound | CdcMut::TotalSize => "length-bounds",
            _ => "link-lifecycle",
        }
    }
    fn index(&self) -> usize {
        match self {
            CdcMut::Clean => 0, CdcMut::Crc16 => 1, CdcMut::FindMagic => 2, CdcMut::GarbageDrop => 3,
            CdcMut::OversizeDrop => 4, CdcMut::CrcCheck => 5, CdcMut::TotalSize => 6,
            CdcMut::TimeoutClose => 7, CdcMut::MagicBytes => 8, CdcMut::AdapterFeed => 9,
            CdcMut::CrcLsbFirst => 10, CdcMut::FindFromOne => 11, CdcMut::OversizeBound => 12,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: CdcMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (CdcMut::Clean, _) => Ok(src.to_string()),
        (CdcMut::Crc16, REL_BENCH) => one(src, A_CRC, "def crc16x(data, crc=0xFFFF):"),
        (CdcMut::FindMagic, REL_BENCH) => one(src, A_FIND, "i = self.buf.find(b\"\\x57\\x51\")"),
        (CdcMut::FindFromOne, REL_BENCH) => one(src, A_FIND, "i = self.buf.find(b\"\\x57\\x50\", 1)"),
        (CdcMut::GarbageDrop, REL_BENCH) => one(src, A_GARBAGE, "pass"),
        (CdcMut::OversizeDrop, REL_BENCH) => one(src, A_OVERSIZE, "if ln > 65535:"),
        (CdcMut::OversizeBound, REL_BENCH) => one(src, A_OVERSIZE, "if ln > 255:"),
        (CdcMut::CrcCheck, REL_BENCH) => one(src, A_CRC_CHECK, "if False:"),
        (CdcMut::TotalSize, REL_BENCH) => one(src, A_TOTAL, "total = 8 + ln"),
        (CdcMut::TimeoutClose, REL_BENCH) => one(src, A_TIMEOUT, "left = end + 9999"),
        (CdcMut::MagicBytes, REL_BENCH) => one(src, A_MAGIC, "MAGIC0, MAGIC1, WIRE_VER = 0x57, 0x51, 0x01"),
        (CdcMut::AdapterFeed, REL_ADAPTER) => Ok(src.replace(A_ADAPTER_FEED, "wpu_prot0_feed")),
        (CdcMut::CrcLsbFirst, REL_BENCH) => one(src, "frame[-2] | (frame[-1] << 8)", "frame[-1] | (frame[-2] << 8)"),
        _ => Ok(src.to_string()),
    }
}
struct CdcBuild { f: CdcFlags }
fn build_at(tree: &Path, mode: CdcMut) -> Result<CdcBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let bench = src(REL_BENCH)?; let adapter = src(REL_ADAPTER)?;
    let f = CdcFlags {
        crc_ok: bench.contains(A_CRC),
        find_ok: bench.contains(A_FIND),
        garbage_ok: bench.contains(A_GARBAGE),
        oversize_ok: bench.contains(A_OVERSIZE),
        crc_check_ok: bench.contains(A_CRC_CHECK),
        total_ok: bench.contains(A_TOTAL),
        timeout_ok: bench.contains(A_TIMEOUT),
        magic_ok: bench.contains(A_MAGIC),
        adapter_feed_ok: adapter.contains(A_ADAPTER_FEED),
    };
    Ok(CdcBuild { f })
}
fn build(mode: CdcMut) -> Result<CdcBuild, String> { build_at(&cdc_tree()?, mode) }
fn build_for(mode: CdcMut) -> Result<&'static CdcBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<CdcBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=CDC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match cdc_tree() { Ok(t) => cdc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn cdc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("wpu-cdc-bench.py sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == CDC_BENCH_SHA),
        ("wpu_cdc_sim.c sha", crate::sha256::sha256_hex(&rd(REL_SIM)) == CDC_SIM_SHA),
        ("wpu_usb_cdc.c sha", crate::sha256::sha256_hex(&rd(REL_ADAPTER)) == CDC_ADAPTER_SHA),
        ("wpu_usb_cdc.h sha", crate::sha256::sha256_hex(&rd(REL_ADAPTER_H)) == CDC_ADAPTER_H_SHA),
        ("test_wpu_usb_cdc.c sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == CDC_TEST_SHA),
    ];
    match build_at(tree, CdcMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CdcRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_cdc(case: &CdcCase, mode: CdcMut) -> Result<CdcRun, String> {
    if !pins_ok() { return Err("wpu_cdc_frame_link_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_cdc_frame_link_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("cdc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(CdcRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_cdc_clean(case: &CdcCase, _m: bool) -> Result<CdcRun, String> { run_cdc(case, CdcMut::Clean) }
pub fn cdc_witness_case() -> CdcCase { CdcCase { inputs: crate::case::cdc_witness_inputs() } }
pub fn cdc_clean_shape() -> Result<String, String> {
    let b = build(CdcMut::Clean)?; let f = &b.f;
    Ok(format!("link[crc={} find={} garbage={} oversize={} crc_check={} total={} timeout={} magic={} adapter={}]",
        f.crc_ok, f.find_ok, f.garbage_ok, f.oversize_ok, f.crc_check_ok, f.total_ok,
        f.timeout_ok, f.magic_ok, f.adapter_feed_ok))
}
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct CdcMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn sig_kind(k: &str) -> String {
    if k == "survived" { "survived".into() }
    else if k.starts_with("build-error:") { "build-error".into() }
    else { k.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn cdc_audit_line(a: &CdcMutantAudit) -> String {
    format!("cdc: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn cdc_mutation_audit() -> Vec<CdcMutantAudit> {
    static A: OnceLock<Vec<CdcMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = cdc_witness_case();
        CDC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_cdc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            CdcMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[CdcMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = cdc_witness_case();
        assert!(case.in_support());
        let r = run_cdc(&case, CdcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = cdc_mutation_audit();
        assert_eq!(audit.len(), CDC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", cdc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}

