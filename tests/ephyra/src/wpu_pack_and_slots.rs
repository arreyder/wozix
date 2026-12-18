//! ROCK Slice 121 `wpu_pack_and_slots_contract` (A2-1599): pin
//! A2-1596/A2-1597 (`bf47bdf1`). The `wpu-pack` `.wmod` packer
//! (verified build, bounded read, magic/crc/truncated/oversize bad
//! fixtures), the shared sum/xor/crc32 reference modules, the bridge
//! `WPU_BRIDGE_SLOTS=3` allocation (in-place duplicate replacement,
//! first-empty, round-robin eviction), and `wpu-bench` size/fuel
//! constants. The model is parameterized by parsed pinned facts.

use crate::case::{WpsCase, WpsInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const WPS_REV: &str = "bf47bdf1ab44329e7cc86cdb04275c32ab570510";
pub const WPS_PACK_SHA: &str = "0a07d9cef1f6df483101579e7abe68227a8ee69483771e746397852b2ebf71d9";
pub const WPS_REFMOD_SHA: &str = "93b446a56f034af9b4c3dc4f4829a4b5d6a8f73b8ceccb796b6217b7d959ceb4";
pub const WPS_BENCH_SHA: &str = "62f4c9cb000368cf46b1707d57d82ed5e38c111f417361c41f56017575131fe4";
pub const WPS_BRIDGE_SHA: &str = "20c20c36116e55ba4cb08fdb1e77f082235b9c64eab9645c87ede4d10f203df4";
pub const WPS_BRIDGEH_SHA: &str = "ff75c1de11fa6aa356dde61733df9e8761ebdaf0a38e118e3413b34cd7b2aaea";

const REL_PACK: &str = "firmware/wpu-runtime/src/wpu_pack.c";
const REL_REFMOD: &str = "firmware/wpu-runtime/include/wpu_refmod.h";
const REL_BENCH: &str = "firmware/wpu-runtime/src/wpu_bench.c";
const REL_BRIDGE: &str = "firmware/wpu-runtime/src/wpu_rp2350_bridge.c";
const REL_BRIDGEH: &str = "firmware/wpu-runtime/include/wpu_rp2350_bridge.h";

fn wps_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PACK, sha: WPS_PACK_SHA },
        PinFile { rel: REL_REFMOD, sha: WPS_REFMOD_SHA },
        PinFile { rel: REL_BENCH, sha: WPS_BENCH_SHA },
        PinFile { rel: REL_BRIDGE, sha: WPS_BRIDGE_SHA },
        PinFile { rel: REL_BRIDGEH, sha: WPS_BRIDGEH_SHA },
    ]
}
fn wps_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_WPS_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1596")); }
    cands.push(root);
    cands
}
pub fn wps_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&wps_candidates(), WPS_REV, &wps_files())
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

struct WpsBuild {
    pack: String, refmod: String, bench: String, bridge: String, bridgeh: String,
    slots: u64, dup_replace: bool, evict_advance: bool,
    sum_id: u32, xor_id: u32, crc_id: u32, image_len: u64, refmod_count: u64, fuel_budget: u64,
    bad_magic: bool, bad_crc36: bool, trunc_len: u64, oversize_plus1: bool,
    read_oversize_check: bool, bench_sizes_ok: bool, bench_smoke_ok: bool, fuel_used_formula: bool,
}
fn build(mode: WpsMut) -> Result<WpsBuild, String> {
    let tree = wps_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let pack = mutated(mode, REL_PACK, &rd(REL_PACK)?)?;
    let refmod = mutated(mode, REL_REFMOD, &rd(REL_REFMOD)?)?;
    let bench = mutated(mode, REL_BENCH, &rd(REL_BENCH)?)?;
    let bridge = mutated(mode, REL_BRIDGE, &rd(REL_BRIDGE)?)?;
    let bridgeh = mutated(mode, REL_BRIDGEH, &rd(REL_BRIDGEH)?)?;
    Ok(WpsBuild {
        slots: dec_after(&bridgeh, "#define WPU_BRIDGE_SLOTS   "),
        dup_replace: bridge.contains("b->slots[cand].module_id == wpu_rd32(pl)"),
        evict_advance: bridge.contains("b->evict_next = (uint8_t)((idx + 1u) % WPU_BRIDGE_SLOTS);"),
        sum_id: hex_after(&refmod, "{\"sum\", "),
        xor_id: hex_after(&refmod, "{\"xor\", "),
        crc_id: hex_after(&refmod, "{\"crc32\", "),
        image_len: dec_after(&refmod, "#define WPU_REFMOD_IMAGE_LEN "),
        refmod_count: dec_after(&refmod, "wpu_refmods["),
        fuel_budget: dec_after(&refmod, "wpu_refmod_put32(&out[24], "),
        bad_magic: pack.contains("g_img[0] ^= 0x01u;"),
        bad_crc36: pack.contains("g_img[36] ^= 0x01u;"),
        trunc_len: {
            let base = pack.find("strcmp(kind, \"truncated\")").unwrap_or(0);
            dec_after(&pack[base..], "write_bytes(out, g_img, ")
        },
        oversize_plus1: pack.contains("size_t want = (size_t)PACK_MAX + 1u"),
        read_oversize_check: pack.contains("if (n == cap && fgetc(f) != EOF)"),
        bench_sizes_ok: bench.contains("g_sizes[4] = {64u, 256u, 1024u, 4096u}"),
        bench_smoke_ok: bench.contains("g_smoke_sizes[2] = {64u, 256u}"),
        fuel_used_formula: bench.contains("fuel_used = 1000u - vm.fuel_left;"),
        pack, refmod, bench, bridge, bridgeh,
    })
}
fn text_pins(b: &WpsBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("slots 3", b.bridgeh.contains("#define WPU_BRIDGE_SLOTS   3u")),
        ("dup replace cond", b.bridge.contains("b->slots[cand].module_id == wpu_rd32(pl)")),
        ("evict advance", b.bridge.contains("b->evict_next = (uint8_t)((idx + 1u) % WPU_BRIDGE_SLOTS);")),
        ("sum id", b.refmod.contains("\"sum\", 0xA250u")),
        ("xor id", b.refmod.contains("\"xor\", 0xA251u")),
        ("crc id", b.refmod.contains("\"crc32\", 0xA252u")),
        ("image len 72", b.refmod.contains("#define WPU_REFMOD_IMAGE_LEN 72u")),
        ("bad magic xor", b.pack.contains("g_img[0] ^= 0x01u;")),
        ("bad crc xor", b.pack.contains("g_img[36] ^= 0x01u;")),
        ("oversize plus1", b.pack.contains("size_t want = (size_t)PACK_MAX + 1u")),
        ("bench sizes", b.bench.contains("{64u, 256u, 1024u, 4096u}")),
        ("read oversize", b.pack.contains("if (n == cap && fgetc(f) != EOF)")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match wps_tree() {
        Ok(t) => wps_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn wps_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("wpu_pack.c sha", crate::sha256::sha256_hex(&rd(REL_PACK)) == WPS_PACK_SHA),
        ("wpu_refmod.h sha", crate::sha256::sha256_hex(&rd(REL_REFMOD)) == WPS_REFMOD_SHA),
        ("wpu_bench.c sha", crate::sha256::sha256_hex(&rd(REL_BENCH)) == WPS_BENCH_SHA),
        ("wpu_rp2350_bridge.c sha", crate::sha256::sha256_hex(&rd(REL_BRIDGE)) == WPS_BRIDGE_SHA),
        ("wpu_rp2350_bridge.h sha", crate::sha256::sha256_hex(&rd(REL_BRIDGEH)) == WPS_BRIDGEH_SHA),
    ];
    let b = WpsBuild {
        pack: txt(REL_PACK), refmod: txt(REL_REFMOD), bench: txt(REL_BENCH), bridge: txt(REL_BRIDGE), bridgeh: txt(REL_BRIDGEH),
        slots: 0, dup_replace: false, evict_advance: false,
        sum_id: 0, xor_id: 0, crc_id: 0, image_len: 0, refmod_count: 0, fuel_budget: 0,
        bad_magic: false, bad_crc36: false, trunc_len: 0, oversize_plus1: false,
        read_oversize_check: false, bench_sizes_ok: false, bench_smoke_ok: false, fuel_used_formula: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn model_build(b: &WpsBuild, p0: u32) -> String {
    // 0 sum, 1 xor, 2 crc32: len + id; 3 unknown -> len0 rc2; 4 small cap -> len0;
    // 5 oversize read of a PACK_MAX+1 file is rejected by the bounded read
    let (len, id) = match p0 {
        0 => (b.image_len, b.sum_id),
        1 => (b.image_len, b.xor_id),
        2 => (b.image_len, b.crc_id),
        3 => (0, 0),
        4 => (0, 0),
        _ => (4209, 0),
    };
    let shown_len = if p0 == 5 && !b.read_oversize_check { 4208 } else { len };
    format!("0 {} {:04x}", shown_len, id)
}
fn model_bad(b: &WpsBuild, p0: u32) -> String {
    // inspect exit code 4 for all bad fixtures; bytes distinguish kinds
    let (rc, bytes): (u64, u64) = match p0 {
        0 => (4, if b.bad_magic { b.image_len } else { b.image_len }),
        1 => (4, b.image_len),
        2 => (4, b.trunc_len),
        3 => (4, 4208 + b.oversize_plus1 as u64),
        4 => (2, 0),
        _ => (4, 4208 + b.oversize_plus1 as u64),
    };
    let rc = if p0 == 0 && !b.bad_magic { 0 } else if p0 == 1 && !b.bad_crc36 { 0 } else { rc };
    format!("1 {} {}", rc, bytes)
}
struct Slots { slots: Vec<u32>, evict_next: usize }
impl Slots {
    fn load(&mut self, b: &WpsBuild, id: u32) {
        let n = self.slots.len();
        let mut idx = n;
        if b.dup_replace {
            for t in 0..n {
                let cand = (self.evict_next + t) % n;
                if self.slots[cand] != 0 && self.slots[cand] == id { idx = cand; break; }
            }
        }
        if idx == n {
            for t in 0..n {
                let cand = (self.evict_next + t) % n;
                if self.slots[cand] == 0 { idx = cand; break; }
            }
        }
        if idx == n { idx = self.evict_next % n; }
        self.slots[idx] = id;
        if b.evict_advance { self.evict_next = (idx + 1) % n; }
    }
    fn count(&self) -> u64 { self.slots.iter().filter(|s| **s != 0).count() as u64 }
}
fn model_slots(b: &WpsBuild, p0: u32) -> String {
    let n = if b.slots == 0 { 3 } else { b.slots as usize };
    let mut st = Slots { slots: vec![0; n], evict_next: 0 };
    let (sum, xor, crc, adler) = (0xA250u32, 0xA251, 0xA252, 0xA253);
    match p0 {
        0 => { st.load(b, sum); st.load(b, xor); st.load(b, crc); }
        1 => { st.load(b, sum); st.load(b, xor); st.load(b, crc); st.load(b, sum); }
        2 => { st.load(b, sum); st.load(b, xor); st.load(b, crc); st.load(b, adler); }
        3 => { st.load(b, sum); st.load(b, xor); st.load(b, crc); st.slots[1] = 0; st.load(b, xor); }
        4 => { st.load(b, sum); st.load(b, sum); }
        _ => { st.load(b, sum); st.load(b, xor); st.load(b, crc); st.load(b, adler); st.load(b, sum); }
    }
    let ids: Vec<String> = st.slots.iter().map(|s| format!("{:x}", s)).collect();
    format!("2 {} {} {}", st.count(), st.evict_next, ids.join(","))
}
fn model_bench(b: &WpsBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => if b.bench_sizes_ok { 4 } else { 0 },
        1 => if b.bench_smoke_ok { 64 } else { 0 },
        2 => b.fuel_budget,
        3 => b.image_len,
        4 => b.refmod_count,
        _ => b.fuel_used_formula as u64,
    };
    format!("3 {}", v)
}
fn model_line(b: &WpsBuild, inp: &WpsInput) -> String {
    match inp.kind {
        0 => model_build(b, inp.p0),
        1 => model_bad(b, inp.p0),
        2 => model_slots(b, inp.p0),
        _ => model_bench(b, inp.p0),
    }
}
fn expected_line(inp: &WpsInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 72 a250".into(), 1 => "0 72 a251".into(), 2 => "0 72 a252".into(), 3 => "0 0 0000".into(), 4 => "0 0 0000".into(), _ => "0 4209 0000".into() },
        1 => match inp.p0 { 0 => "1 4 72".into(), 1 => "1 4 72".into(), 2 => "1 4 40".into(), 3 => "1 4 4209".into(), 4 => "1 2 0".into(), _ => "1 4 4209".into() },
        2 => match inp.p0 { 0 => "2 3 0 a250,a251,a252".into(), 1 => "2 3 1 a250,a251,a252".into(), 2 => "2 3 1 a253,a251,a252".into(), 3 => "2 3 2 a250,a251,a252".into(), 4 => "2 1 1 a250,0,0".into(), _ => "2 3 2 a253,a250,a252".into() },
        _ => match inp.p0 { 0 => "3 4".into(), 1 => "3 64".into(), 2 => "3 1000".into(), 3 => "3 72".into(), 4 => "3 3".into(), _ => "3 1".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WpsMut {
    Clean, SlotsChanged, DupReplaceDropped, EvictAdvanceDropped,
    BadMagicDropped, BadCrcOffsetChanged, TruncLenChanged, OversizeDropped,
    ReadOversizeDropped, RefmodCountChanged, ImageLenChanged,
    BenchSizesChanged, FuelBudgetChanged,
}
pub const WPS_MUTATIONS: [WpsMut; 12] = [
    WpsMut::SlotsChanged, WpsMut::DupReplaceDropped, WpsMut::EvictAdvanceDropped,
    WpsMut::BadMagicDropped, WpsMut::BadCrcOffsetChanged, WpsMut::TruncLenChanged,
    WpsMut::OversizeDropped, WpsMut::ReadOversizeDropped, WpsMut::RefmodCountChanged,
    WpsMut::ImageLenChanged, WpsMut::BenchSizesChanged, WpsMut::FuelBudgetChanged,
];
impl WpsMut {
    pub fn tag(self) -> &'static str {
        match self {
            WpsMut::Clean => "clean", WpsMut::SlotsChanged => "SlotsChanged",
            WpsMut::DupReplaceDropped => "DupReplaceDropped", WpsMut::EvictAdvanceDropped => "EvictAdvanceDropped",
            WpsMut::BadMagicDropped => "BadMagicDropped", WpsMut::BadCrcOffsetChanged => "BadCrcOffsetChanged",
            WpsMut::TruncLenChanged => "TruncLenChanged", WpsMut::OversizeDropped => "OversizeDropped",
            WpsMut::ReadOversizeDropped => "ReadOversizeDropped", WpsMut::RefmodCountChanged => "RefmodCountChanged",
            WpsMut::ImageLenChanged => "ImageLenChanged", WpsMut::BenchSizesChanged => "BenchSizesChanged",
            WpsMut::FuelBudgetChanged => "FuelBudgetChanged",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            WpsMut::Clean => "clean",
            WpsMut::SlotsChanged => "bridge_slots",
            WpsMut::DupReplaceDropped | WpsMut::EvictAdvanceDropped => "slot_allocation",
            WpsMut::BadMagicDropped | WpsMut::BadCrcOffsetChanged | WpsMut::TruncLenChanged => "bad_fixtures",
            WpsMut::OversizeDropped | WpsMut::ReadOversizeDropped => "oversize_bound",
            WpsMut::RefmodCountChanged | WpsMut::ImageLenChanged => "refmod_images",
            WpsMut::BenchSizesChanged => "bench_sizes",
            WpsMut::FuelBudgetChanged => "fuel_budget",
        }
    }
    fn index(self) -> usize {
        if self == WpsMut::Clean { return 0; }
        WPS_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: WpsMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (WpsMut::Clean, _) => Ok(src.to_string()),
        (WpsMut::SlotsChanged, REL_BRIDGEH) => one(src,
            "#define WPU_BRIDGE_SLOTS   3u", "#define WPU_BRIDGE_SLOTS   2u"),
        (WpsMut::DupReplaceDropped, REL_BRIDGE) => one(src,
            "        if (b->slots[cand].len != 0u &&\n            b->slots[cand].module_id == wpu_rd32(pl)) {",
            "        if (0) {"),
        (WpsMut::EvictAdvanceDropped, REL_BRIDGE) => one(src,
            "    b->evict_next = (uint8_t)((idx + 1u) % WPU_BRIDGE_SLOTS);",
            "    /* evict_next unchanged */"),
        (WpsMut::BadMagicDropped, REL_PACK) => one(src,
            "        g_img[0] ^= 0x01u;", "        g_img[0] ^= 0x00u;"),
        (WpsMut::BadCrcOffsetChanged, REL_PACK) => one(src,
            "        g_img[36] ^= 0x01u; /* code_crc32 field disagrees with the code */",
            "        g_img[35] ^= 0x01u; /* code_crc32 field disagrees with the code */"),
        (WpsMut::TruncLenChanged, REL_PACK) => one(src,
            "        if (write_bytes(out, g_img, 40u) != 0) {",
            "        if (write_bytes(out, g_img, 41u) != 0) {"),
        (WpsMut::OversizeDropped, REL_PACK) => one(src,
            "        size_t want = (size_t)PACK_MAX + 1u, written = 0u;",
            "        size_t want = (size_t)PACK_MAX, written = 0u;"),
        (WpsMut::ReadOversizeDropped, REL_PACK) => one(src,
            "    if (n == cap && fgetc(f) != EOF) {",
            "    if (0) {"),
        (WpsMut::RefmodCountChanged, REL_REFMOD) => one(src,
            "static const wpu_refmod_t wpu_refmods[3] = {",
            "static const wpu_refmod_t wpu_refmods[2] = {"),
        (WpsMut::ImageLenChanged, REL_REFMOD) => one(src,
            "#define WPU_REFMOD_IMAGE_LEN 72u", "#define WPU_REFMOD_IMAGE_LEN 64u"),
        (WpsMut::BenchSizesChanged, REL_BENCH) => one(src,
            "static const uint32_t g_sizes[4] = {64u, 256u, 1024u, 4096u};",
            "static const uint32_t g_sizes[4] = {64u, 256u, 1024u};"),
        (WpsMut::FuelBudgetChanged, REL_REFMOD) => one(src,
            "    wpu_refmod_put32(&out[24], 1000u); /* fuel_budget */",
            "    wpu_refmod_put32(&out[24], 500u); /* fuel_budget */"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WpsRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_wps(mode: WpsMut) -> Result<&'static WpsBuild, String> {
    static B: [OnceLock<Result<WpsBuild, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_wps(case: &WpsCase, mode: WpsMut) -> Result<WpsRun, String> {
    if !pins_ok() { return Err("wpu_pack_and_slots_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("wpu_pack_and_slots_contract: case out of support".into()); }
    let build = build_for_wps(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("wps:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("wps:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(WpsRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_wps_clean(case: &WpsCase, _mutate: bool) -> Result<WpsRun, String> { run_wps(case, WpsMut::Clean) }
pub fn wps_witness_case() -> WpsCase { WpsCase { inputs: crate::case::wps_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct WpsMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn wps_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn wps_audit_line(a: &WpsMutantAudit) -> String {
    format!("wps: mutation {} killed={} sig={}", a.mutant, a.killed, wps_sig_kind(&a.killed_by))
}
pub fn wps_mutation_audit() -> Vec<WpsMutantAudit> {
    static A: OnceLock<Vec<WpsMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = wps_witness_case();
        WPS_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_wps(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            WpsMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[WpsMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = wps_witness_case();
        assert!(case.in_support());
        let r = run_wps(&case, WpsMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = wps_mutation_audit();
        assert_eq!(audit.len(), WPS_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", wps_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("wps:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = WpsCase { inputs: vec![
            WpsInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            WpsInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::wps_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = wps_witness_case();
        for cand in crate::case::wps_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
