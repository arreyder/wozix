//! ROCK Slice 133 `coproc_offload_hotspot_map_contract` (A2-1648): pin
//! A2-1631 (`ac8948fc`, `feat/a2-1631-coproc-offload-1b`).  Deterministic,
//! HOST-only coverage of the cycle-weighted cross-binary hotspot map and
//! the coprocessor offload plan:
//!
//! * the ranking invariants of `scripts/gen-bin-hotspot-map.py`: the
//!   `cycle_weighted_top15` sort (`-cycles`, `-total_bytes`, symbol) and
//!   15-entry cap, the `rank()` cycles-first offload order, the
//!   `OFFLOAD_CATEGORIES`/`LIBMAUX_CATEGORIES` membership, the
//!   `profile_cycles.get(sym.lstrip("_"))` aggregation and the
//!   `cycles_pct` formula;
//! * `benchmarks/bin-hotspot-map.json` data invariants: schema 1, the
//!   binary/symbol counts, the per-category totals, the
//!   `sum(profile_cycles) == profile_total_cycles` identity, the
//!   `lc.main:copy` top hotspot (18.29 M cycles, 18.50%);
//! * the `docs/architecture/coproc-offload-plan.md` slot-I/O model:
//!   `N > T_setup / (c_sw − c_io)` non-negative and equal to the stated
//!   break-evens (A2FPGA ≈ 22 B, WPU ≈ 15 B), the 120 B call cost, the
//!   target assignment (Phase 2 WPU, Phase 3 CoGS/RP2350, Phase 4
//!   A2FPGA) and the below-break-even list.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=hsm:line*`), never by a struct
//! pin or a build error.

use crate::case::{HsmCase, HsmInput};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const HSM_REV: &str = "ac8948fc91f995f9c3636c3334b76847ac211f58";
pub const HSM_GEN_SHA: &str = "2e0906714fbb49fe72d33e594e25bde82dcd451f60b1da560c1381e689a23992";
pub const HSM_JSON_SHA: &str = "7d204d18c158d5f99371ca19df46e15a0119deb4fd218aad7ea4544e0b5d9df1";
pub const HSM_DOC_SHA: &str = "22fa7fabdcdb103a90e81978383b30256cc8d428dbe11f83c2b7fcc0dd5d0fc4";
pub const HSM_TEST_SHA: &str = "ff808195e1f1408052ae532b407a1c0e19bdc08964469be271d6c8cbc9557d6e";

const REL_GEN: &str = "scripts/gen-bin-hotspot-map.py";
const REL_JSON: &str = "benchmarks/bin-hotspot-map.json";
const REL_DOC: &str = "docs/architecture/coproc-offload-plan.md";
const REL_TEST: &str = "scripts/test-bin-hotspot-map.py";

fn hsm_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_JSON, sha: HSM_JSON_SHA },
        PinFile { rel: REL_GEN, sha: HSM_GEN_SHA },
        PinFile { rel: REL_DOC, sha: HSM_DOC_SHA },
        PinFile { rel: REL_TEST, sha: HSM_TEST_SHA },
    ]
}
fn hsm_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_HSM_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1631")); }
    cands.push(root);
    cands
}
/// Resolve the pinned A2-1631 tree (env override, sibling `a2-1631`, this
/// worktree, else strict git-object materialization at `HSM_REV`).
pub fn hsm_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&hsm_candidates(), HSM_REV, &hsm_files())
}

// ---- parsed data ----------------------------------------------------------
#[derive(Clone, Debug, PartialEq)]
pub struct HsmRec {
    pub symbol: String,
    pub category: String,
    pub total_bytes: u64,
    pub caller_count: u64,
    pub cycles: f64,
}
fn rec_of(v: &Value) -> HsmRec {
    HsmRec {
        symbol: v.get("symbol").and_then(Value::as_str).unwrap_or("").to_string(),
        category: v.get("category").and_then(Value::as_str).unwrap_or("other").to_string(),
        total_bytes: v.get("total_bytes").and_then(Value::as_u64).unwrap_or(0),
        caller_count: v.get("caller_count").and_then(Value::as_u64).unwrap_or(0),
        cycles: v.get("cycles").and_then(Value::as_f64).unwrap_or(0.0),
    }
}

#[derive(Clone, Debug, Default)]
pub struct HsmJson {
    pub schema: i64,
    pub binary_count: u64,
    pub binaries: u64,
    pub symbols: Vec<HsmRec>,
    pub top15: Vec<String>,
    pub recs: [Vec<String>; 2],
    pub profile: std::collections::BTreeMap<String, f64>,
    pub profile_total: f64,
    pub profile_sum: f64,
    pub lc_main_copy: Option<f64>,
    pub other_bytes: Option<u64>,
    pub other_symbols: Option<u64>,
}

fn parse_json(text: &str) -> Result<HsmJson, String> {
    let d: Value = serde_json::from_str(text).map_err(|e| format!("json: {e}"))?;
    let obj = d.as_object().ok_or("json: not an object")?;
    let mut out = HsmJson::default();
    out.schema = obj.get("schema").and_then(Value::as_i64).unwrap_or(-1);
    out.binary_count = obj.get("binary_count").and_then(Value::as_u64).unwrap_or(0);
    out.binaries = obj.get("binaries").and_then(Value::as_object).map(|m| m.len() as u64).unwrap_or(0);
    if let Some(Value::Array(a)) = obj.get("symbols") {
        out.symbols = a.iter().map(rec_of).collect();
    }
    let syms_of = |v: Option<&Value>| -> Vec<String> {
        v.and_then(Value::as_array)
            .map(|a| a.iter().map(|v| v.get("symbol").and_then(Value::as_str).unwrap_or("").to_string()).collect())
            .unwrap_or_default()
    };
    out.top15 = syms_of(obj.get("cycle_weighted_top15"));
    if let Some(Value::Object(rec)) = obj.get("recommendations") {
        out.recs = [
            syms_of(rec.get("a2cogs_rp2350_offload_top5")),
            syms_of(rec.get("libmaux_optimization_top5")),
        ];
    }
    if let Some(Value::Object(pc)) = obj.get("profile_cycles") {
        let mut sum = 0.0;
        for (k, v) in pc {
            if let Some(x) = v.as_f64() { out.profile.insert(k.clone(), x); sum += x; }
        }
        out.profile_sum = sum;
    }
    out.lc_main_copy = out.profile.get("lc.main:copy").copied();
    out.profile_total = obj.get("profile_total_cycles").and_then(Value::as_f64).unwrap_or(0.0);
    if let Some(Value::Object(cats)) = obj.get("categories") {
        if let Some(c) = cats.get("other") {
            out.other_bytes = c.get("total_bytes").and_then(Value::as_u64);
            out.other_symbols = c.get("symbols").and_then(Value::as_u64);
        }
    }
    Ok(out)
}

/// The plan's parsed slot-I/O numbers and target assignment.
#[derive(Clone, Debug, Default)]
pub struct HsmDoc {
    pub formula_ok: bool,
    pub fpga: (f64, f64, f64, f64),  // formula (setup, c_sw, c_io, stated)
    pub fpga_sent: (f64, f64),      // "DMA at N setup + K cyc/B"
    pub fpga_call: f64,             // the "→ ~N cycles" 120 B call cost
    pub wpu: (f64, f64, f64, f64),  // formula (setup, c_sw, c_io, stated)
    pub wpu_sent: (f64, f64),
    pub copy_m: f64,
    pub copy_pct: f64,
    pub cogs_card: String,
    pub phases: [String; 3],        // Phase 2, 3, 4 targets
    pub below: Vec<String>,         // section 3.5 first bullet names
}

fn num_before(s: &str, marker: &str) -> Option<f64> {
    let i = s.find(marker)?;
    let bytes = s[..i].as_bytes();
    let mut j = i;
    while j > 0 && (bytes[j - 1].is_ascii_digit() || bytes[j - 1] == b'.' || bytes[j - 1] == b',') {
        j -= 1;
    }
    if j == i { return None; }
    let t = bytes[j..i].iter().filter(|&&c| c != b',').cloned().collect::<Vec<u8>>();
    String::from_utf8(t).ok()?.parse().ok()
}
fn num_after(s: &str, marker: &str) -> Option<f64> {
    let i = s.find(marker)? + marker.len();
    let rest = &s[i..];
    let mut t = String::new();
    for c in rest.chars() {
        if c.is_ascii_digit() || c == '.' { t.push(c); }
        else if t.is_empty() {
            if c == '-' || c == '\u{2212}' { t.push('-'); } else { break; }
        } else { break; }
    }
    t.parse().ok()
}
/// `N ≈ 200/(12.25−3) ≈ 22 B` after `marker`; the second occurrence when
/// `skip` is set (the WPU statement follows the A2FPGA one).
fn formula(doc: &str, nth: usize) -> Option<(f64, f64, f64, f64)> {
    const MARK: &str = "N \u{2248} ";
    let mut pos = 0usize;
    for k in 0..=nth {
        let i = doc[pos..].find(MARK)? + pos;
        if k == nth {
            let s = &doc[i..];
            let setup = num_after(s, MARK)?;
            let csw = num_after(s, "(")?;
            let cio = num_after(s, "\u{2212}")?;
            let after = &s[MARK.len()..];
            let j = after.find("\u{2248} ")? + "\u{2248} ".len();
            let stated = num_after(&after[j..], "")?;
            return Some((setup, csw, cio, stated));
        }
        pos = i + MARK.len();
    }
    None
}
#[allow(dead_code)]
fn num_between(s: &str, a: &str, b: &str) -> Option<f64> {
    let i = s.find(a)? + a.len();
    let rest = &s[i..];
    let j = rest.find(b)?;
    rest[..j].trim().parse().ok()
}

fn parse_doc(doc: &str) -> HsmDoc {
    let mut out = HsmDoc::default();
    out.formula_ok = doc.contains("N > T_setup / (c_sw \u{2212} c_io)");
    if let Some(f) = formula(doc, 0) { out.fpga = f; }
    if let Some(f) = formula(doc, 1) { out.wpu = f; }
    if let Some(s) = doc.find("DMA at ") {
        let rest = &doc[s..];
        if let (Some(setup), Some(ci)) = (num_after(rest, "DMA at "), num_after(rest, " setup + ")) {
            out.fpga_sent = (setup, ci);
        }
    }
    if let Some(s) = doc.find("WPU streaming at ") {
        let rest = &doc[s..];
        if let (Some(setup), Some(ci)) = (num_after(rest, "WPU streaming at "), num_after(rest, " setup + ")) {
            out.wpu_sent = (setup, ci);
        }
    }
    if let Some(s) = doc.find("a 120 B call goes ") {
        let rest = &doc[s..];
        if let Some(v) = num_after(rest, "1,613 \u{2192} ~") { out.fpga_call = v; }
    }
    if let Some(s) = doc.find("M cycles (") {
        let rest = &doc[s..];
        if let Some(m) = num_before(rest, "M cycles (") { out.copy_m = m; }
        if let Some(p) = num_between(rest, "M cycles (", "%)") { out.copy_pct = p; }
    }
    if let Some(s) = doc.find("CoGS card is an ") {
        let rest = &doc[s + "CoGS card is an ".len()..];
        out.cogs_card = rest.chars().take_while(|c| c.is_ascii_alphanumeric()).collect();
    }
    for (i, key) in ["Phase 2 (", "Phase 3 (", "Phase 4 ("].iter().enumerate() {
        if let Some(s) = doc.find(key) {
            let rest = &doc[s + key.len()..];
            out.phases[i] = rest.chars().take_while(|c| c.is_ascii_alphanumeric() || *c == ' ').collect::<String>().trim().to_string();
        }
    }
    if let Some(s) = doc.find("### 3.5 Below break-even") {
        let rest = &doc[s..];
        if let Some(b) = rest.find("- **") {
            let seg = &rest[b + 4..];
            let end = seg.find("**").unwrap_or(seg.len());
            out.below = seg[..end]
                .split('/')
                .map(|t| t.trim_matches(|c| c == '`' || c == ' ').to_string())
                .filter(|t| !t.is_empty())
                .collect();
        }
    }
    out
}

// ---- the model ------------------------------------------------------------
#[derive(Clone, Copy)]
pub struct HsmFlags {
    pub rank_cycles_first: bool,
    pub rank_top: u32,
    pub offload_sha: bool,
    pub libmaux_math: bool,
    pub top15_limit: u32,
    pub top15_sort_cycles: bool,
    pub cycles_strip: bool,
    pub hotspot_mark: bool,
    pub pct_div: bool,
    pub formula_ok: bool,
}
impl HsmFlags {
    pub fn clean() -> Self {
        Self {
            rank_cycles_first: true, rank_top: 5, offload_sha: true, libmaux_math: true,
            top15_limit: 15, top15_sort_cycles: true, cycles_strip: true, hotspot_mark: true,
            pct_div: true, formula_ok: true,
        }
    }
}

fn cyc_of(j: &HsmJson, r: &HsmRec, strip: bool) -> f64 {
    let key = if strip { r.symbol.trim_start_matches('_') } else { r.symbol.as_str() };
    if key == r.symbol || strip { *j.profile.get(key).unwrap_or(&0.0) } else { *j.profile.get(key).unwrap_or(&0.0) }
}

fn recompute_top15(j: &HsmJson, f: &HsmFlags) -> Vec<String> {
    let mut c: Vec<(String, f64, u64)> = j.symbols.iter()
        .filter(|r| r.cycles > 0.0)
        .map(|r| (r.symbol.clone(), cyc_of(j, r, f.cycles_strip), r.total_bytes))
        .collect();
    if f.top15_sort_cycles {
        c.sort_by(|a, b| (-a.1).partial_cmp(&(-b.1)).unwrap()
            .then(b.2.cmp(&a.2)).then(a.0.cmp(&b.0)));
    } else {
        c.sort_by(|a, b| a.0.cmp(&b.0));
    }
    c.into_iter().take(f.top15_limit as usize).map(|t| t.0).collect()
}

fn recompute_rank(j: &HsmJson, f: &HsmFlags, offload: bool) -> Vec<String> {
    let mut cats: Vec<&str> = if offload {
        vec!["crypto-sha256", "crc32-checksum", "compression", "math32-div-mul", "dns-network", "json", "regex"]
    } else {
        vec!["syscalls", "string-memory", "math32-div-mul", "crc32-checksum", "sort"]
    };
    if offload && !f.offload_sha { cats.retain(|c| *c != "crypto-sha256"); }
    if !offload && !f.libmaux_math { cats.retain(|c| *c != "math32-div-mul"); }
    let mut cand: Vec<(String, f64, u64)> = j.symbols.iter()
        .filter(|r| cats.contains(&r.category.as_str()))
        .map(|r| (r.symbol.clone(), cyc_of(j, r, f.cycles_strip), r.total_bytes * (1 + r.caller_count)))
        .collect();
    let cycles_first = if offload { f.rank_cycles_first } else { false };
    if cycles_first {
        cand.sort_by(|a, b| (-a.1).partial_cmp(&(-b.1)).unwrap()
            .then(b.2.cmp(&a.2)).then(a.0.cmp(&b.0)));
    } else {
        cand.sort_by(|a, b| b.2.cmp(&a.2)
            .then((-a.1).partial_cmp(&(-b.1)).unwrap()).then(a.0.cmp(&b.0)));
    }
    cand.into_iter().take(f.rank_top as usize).map(|t| t.0).collect()
}

fn round2(v: f64) -> f64 { (v * 100.0).round() / 100.0 }

fn model_line(f: &HsmFlags, j: &HsmJson, d: &HsmDoc, inp: &HsmInput) -> String {
    match inp.kind {
        0 => {
            let list = recompute_top15(j, f);
            let got = list.get(inp.p0 as usize).cloned().unwrap_or_else(|| "none".into());
            format!("0 {got}")
        }
        1 => {
            let list = recompute_rank(j, f, inp.p0 == 0);
            let got = list.get(inp.p1 as usize).cloned().unwrap_or_else(|| "none".into());
            format!("1 {got}")
        }
        2 => {
            let val = if f.hotspot_mark { j.lc_main_copy.unwrap_or(0.0) } else { 0.0 };
            let pct = if f.pct_div { round2(100.0 * val / j.profile_total.max(1.0)) } else { round2(100.0 * val) };
            let doc_ok = pct == d.copy_pct && ((val / 1.0e6) - d.copy_m).abs() < 0.005;
            format!("2 {val:.0} {pct} doc_pct={} doc_m={} ok={doc_ok}", d.copy_pct, d.copy_m)
        }
        3 => {
            let (setup, csw, cio, stated, sent) = if inp.p0 == 0 {
                (d.fpga.0, d.fpga.1, d.fpga.2, d.fpga.3, d.fpga_sent)
            } else {
                (d.wpu.0, d.wpu.1, d.wpu.2, d.wpu.3, d.wpu_sent)
            };
            let (s_setup, s_ci) = (setup, cio);
            let computed = if f.formula_ok && csw > cio && setup > 0.0 {
                ((setup / (csw - cio)).ceil()) as i64
            } else { -1 };
            let sent_ok = (sent.0 == s_setup) && (sent.1 == s_ci);
            let ok = computed == stated as i64 && computed > 0 && sent_ok;
            let call = if inp.p0 == 0 {
                if s_setup + 120.0 * s_ci == d.fpga_call { 1 } else { 0 }
            } else { 0 };
            format!("3 {computed} {stated} sent_ok={sent_ok} call={call} ok={ok}")
        }
        4 => {
            if inp.p0 == 0 {
                let ok = d.phases[0] == "WPU" && d.phases[1] == "CoGS" && d.phases[2] == "A2FPGA"
                    && d.cogs_card == "RP2350";
                format!("4 all ok={ok} card={}", d.cogs_card)
            } else {
                let i = (inp.p0 - 1) as usize;
                format!("4 {} {} card={}", inp.p0, d.phases.get(i).cloned().unwrap_or_default(), d.cogs_card)
            }
        }
        _ => {
            let v = match inp.p0 {
                0 => (j.schema == 1) as i64,
                1 => (j.binary_count == j.binaries) as i64,
                2 => {
                    let want: u64 = j.symbols.iter().filter(|r| r.category == "other").map(|r| r.total_bytes).sum();
                    let syms: u64 = j.symbols.iter().filter(|r| r.category == "other").count() as u64;
                    ((j.other_bytes == Some(want)) && (j.other_symbols == Some(syms))) as i64
                }
                3 => (j.profile_sum == j.profile_total) as i64,
                4 => {
                    let mut ok = true;
                    for w in j.top15.windows(2) {
                        let a = j.symbols.iter().find(|r| &r.symbol == &w[0]).map(|r| r.cycles).unwrap_or(-1.0);
                        let b = j.symbols.iter().find(|r| &r.symbol == &w[1]).map(|r| r.cycles).unwrap_or(-1.0);
                        if a < b { ok = false; }
                    }
                    ok as i64
                }
                _ => (d.below.len() == 4) as i64,
            };
            format!("5 {v}")
        }
    }
}
fn expected_line(inp: &HsmInput) -> String {
    // Clean mode needs the pinned data: the test resolves it once.
    let (f, j, d) = &*clean_state();
    model_line(f, j, d, inp)
}
fn clean_state() -> &'static (HsmFlags, HsmJson, HsmDoc) {
    static S: OnceLock<(HsmFlags, HsmJson, HsmDoc)> = OnceLock::new();
    S.get_or_init(|| {
        let tree = hsm_tree().expect("pinned tree resolves");
        let j = parse_json(&std::fs::read_to_string(tree.join(REL_JSON)).unwrap_or_default()).unwrap_or_default();
        let doc = parse_doc(&std::fs::read_to_string(tree.join(REL_DOC)).unwrap_or_default());
        (HsmFlags::clean(), j, doc)
    })
}

// ---- mutations ------------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HsmMut {
    Clean,
    RankCyclesFirstDropped, RankTopDropped, OffloadShaDropped, LibmauxMathDropped,
    Top15LimitDropped, Top15SortDropped, CyclesStripDropped, HotspotMarkDropped,
    PctFormulaDropped,
    A2FpgaSetupDropped, A2FpgaSlopeDropped, WpuSlopeDropped, WpuStatedDropped,
    FormulaFlipped, CallCostDropped, CogsCardDropped, Phase4TargetDropped,
    BelowBreakEvenDropped, CopyPctDropped,
    JsonSchemaDropped, JsonBinaryCountDropped, JsonHotspotKeyDropped,
    JsonTotalCyclesDropped, JsonCategoryBytesDropped, JsonCopyValueDropped,
}
pub const HSM_MUTATIONS: [HsmMut; 25] = [
    HsmMut::RankCyclesFirstDropped, HsmMut::RankTopDropped, HsmMut::OffloadShaDropped,
    HsmMut::LibmauxMathDropped, HsmMut::Top15LimitDropped, HsmMut::Top15SortDropped,
    HsmMut::CyclesStripDropped, HsmMut::HotspotMarkDropped, HsmMut::PctFormulaDropped,
    HsmMut::A2FpgaSetupDropped, HsmMut::A2FpgaSlopeDropped, HsmMut::WpuSlopeDropped,
    HsmMut::WpuStatedDropped, HsmMut::FormulaFlipped, HsmMut::CallCostDropped,
    HsmMut::CogsCardDropped, HsmMut::Phase4TargetDropped, HsmMut::BelowBreakEvenDropped,
    HsmMut::CopyPctDropped,
    HsmMut::JsonSchemaDropped, HsmMut::JsonBinaryCountDropped, HsmMut::JsonHotspotKeyDropped,
    HsmMut::JsonTotalCyclesDropped, HsmMut::JsonCategoryBytesDropped, HsmMut::JsonCopyValueDropped,
];
impl HsmMut {
    pub fn tag(self) -> &'static str {
        match self {
            HsmMut::Clean => "clean",
            HsmMut::RankCyclesFirstDropped => "RankCyclesFirstDropped",
            HsmMut::RankTopDropped => "RankTopDropped",
            HsmMut::OffloadShaDropped => "OffloadShaDropped",
            HsmMut::LibmauxMathDropped => "LibmauxMathDropped",
            HsmMut::Top15LimitDropped => "Top15LimitDropped",
            HsmMut::Top15SortDropped => "Top15SortDropped",
            HsmMut::CyclesStripDropped => "CyclesStripDropped",
            HsmMut::HotspotMarkDropped => "HotspotMarkDropped",
            HsmMut::PctFormulaDropped => "PctFormulaDropped",
            HsmMut::A2FpgaSetupDropped => "A2FpgaSetupDropped",
            HsmMut::A2FpgaSlopeDropped => "A2FpgaSlopeDropped",
            HsmMut::WpuSlopeDropped => "WpuSlopeDropped",
            HsmMut::WpuStatedDropped => "WpuStatedDropped",
            HsmMut::FormulaFlipped => "FormulaFlipped",
            HsmMut::CallCostDropped => "CallCostDropped",
            HsmMut::CogsCardDropped => "CogsCardDropped",
            HsmMut::Phase4TargetDropped => "Phase4TargetDropped",
            HsmMut::BelowBreakEvenDropped => "BelowBreakEvenDropped",
            HsmMut::CopyPctDropped => "CopyPctDropped",
            HsmMut::JsonSchemaDropped => "JsonSchemaDropped",
            HsmMut::JsonBinaryCountDropped => "JsonBinaryCountDropped",
            HsmMut::JsonHotspotKeyDropped => "JsonHotspotKeyDropped",
            HsmMut::JsonTotalCyclesDropped => "JsonTotalCyclesDropped",
            HsmMut::JsonCategoryBytesDropped => "JsonCategoryBytesDropped",
            HsmMut::JsonCopyValueDropped => "JsonCopyValueDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            HsmMut::Clean => "clean",
            HsmMut::RankCyclesFirstDropped | HsmMut::RankTopDropped | HsmMut::OffloadShaDropped
            | HsmMut::LibmauxMathDropped | HsmMut::Top15LimitDropped | HsmMut::Top15SortDropped
            | HsmMut::CyclesStripDropped | HsmMut::HotspotMarkDropped | HsmMut::PctFormulaDropped => "generator",
            HsmMut::A2FpgaSetupDropped | HsmMut::A2FpgaSlopeDropped | HsmMut::WpuSlopeDropped
            | HsmMut::WpuStatedDropped | HsmMut::FormulaFlipped | HsmMut::CallCostDropped
            | HsmMut::CogsCardDropped | HsmMut::Phase4TargetDropped | HsmMut::BelowBreakEvenDropped
            | HsmMut::CopyPctDropped => "plan",
            HsmMut::JsonSchemaDropped | HsmMut::JsonBinaryCountDropped | HsmMut::JsonHotspotKeyDropped
            | HsmMut::JsonTotalCyclesDropped | HsmMut::JsonCategoryBytesDropped
            | HsmMut::JsonCopyValueDropped => "json",
        }
    }
    fn index(self) -> usize {
        if self == HsmMut::Clean { return 0; }
        HSM_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

pub fn mutated(mode: HsmMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (HsmMut::Clean, _) => Ok(src.to_string()),
        (HsmMut::RankCyclesFirstDropped, REL_GEN) => one(src,
            "        cand.sort(key=lambda r: (-r.get(\"cycles\", 0),",
            "        cand.sort(key=lambda r: (r.get(\"cycles\", 0),"),
        (HsmMut::RankTopDropped, REL_GEN) => one(src,
            "def rank(symbols, categories, top=5, cycles_first=False):",
            "def rank(symbols, categories, top=4, cycles_first=False):"),
        (HsmMut::OffloadShaDropped, REL_GEN) => one(src,
            "OFFLOAD_CATEGORIES = {\"crypto-sha256\", \"crc32-checksum\", \"compression\",",
            "OFFLOAD_CATEGORIES = {\"crc32-checksum\", \"compression\","),
        (HsmMut::LibmauxMathDropped, REL_GEN) => one(src,
            "LIBMAUX_CATEGORIES = {\"syscalls\", \"string-memory\", \"math32-div-mul\",\n                      \"crc32-checksum\", \"sort\"}",
            "LIBMAUX_CATEGORIES = {\"syscalls\", \"string-memory\",\n                      \"crc32-checksum\", \"sort\"}"),
        (HsmMut::Top15LimitDropped, REL_GEN) => one(src,
            "        key=lambda r: (-r[\"cycles\"], -r[\"total_bytes\"], r[\"symbol\"]))[:15]",
            "        key=lambda r: (-r[\"cycles\"], -r[\"total_bytes\"], r[\"symbol\"]))[:14]"),
        (HsmMut::Top15SortDropped, REL_GEN) => one(src,
            "        key=lambda r: (-r[\"cycles\"], -r[\"total_bytes\"], r[\"symbol\"]))[:15]",
            "        key=lambda r: (r[\"symbol\"], -r[\"total_bytes\"], -r[\"cycles\"]))[:15]"),
        (HsmMut::CyclesStripDropped, REL_GEN) => one(src,
            "\"cycles\": profile_cycles.get(sym.lstrip(\"_\"), 0)})",
            "\"cycles\": profile_cycles.get(sym, 0)})"),
        (HsmMut::HotspotMarkDropped, REL_GEN) => one(src,
            "                    for e in w.get(\"top_functions\") or []:",
            "                    for e in []:"),
        (HsmMut::PctFormulaDropped, REL_GEN) => one(src,
            "        r[\"cycles_pct\"] = (round(100.0 * r[\"cycles\"] / total_cycles, 2)",
            "        r[\"cycles_pct\"] = (round(100.0 * r[\"cycles\"], 2)"),
        (HsmMut::A2FpgaSetupDropped, REL_DOC) => one(src,
            "DMA at 200 setup + 3 cyc/B:",
            "DMA at 210 setup + 3 cyc/B:"),
        (HsmMut::A2FpgaSlopeDropped, REL_DOC) => one(src,
            "DMA at 200 setup + 3 cyc/B:",
            "DMA at 200 setup + 4 cyc/B:"),
        (HsmMut::WpuSlopeDropped, REL_DOC) => one(src,
            "WPU streaming at 200 setup + 6 cyc/B",
            "WPU streaming at 200 setup + 7 cyc/B"),
        (HsmMut::WpuStatedDropped, REL_DOC) => one(src,
            "N \u{2248} 200/(20\u{2212}6) \u{2248} 15 B",
            "N \u{2248} 200/(20\u{2212}6) \u{2248} 16 B"),
        (HsmMut::FormulaFlipped, REL_DOC) => one(src,
            "N > T_setup / (c_sw \u{2212} c_io)",
            "N > T_setup / (c_io \u{2212} c_sw)"),
        (HsmMut::CallCostDropped, REL_DOC) => one(src,
            "1,613 \u{2192} ~560 cycles",
            "1,613 \u{2192} ~565 cycles"),
        (HsmMut::CogsCardDropped, REL_DOC) => one(src,
            "CoGS card is an RP2350",
            "CoGS card is an RP2040"),
        (HsmMut::Phase4TargetDropped, REL_DOC) => one(src,
            "Phase 4 (A2FPGA)",
            "Phase 4 (A2CoGS)"),
        (HsmMut::BelowBreakEvenDropped, REL_DOC) => one(src,
            "- **`bsort`/`rgrep`/`awk`/`diff`**",
            "- **`rgrep`/`awk`/`diff`**"),
        (HsmMut::CopyPctDropped, REL_DOC) => one(src,
            "18.29 M cycles (18.50%)",
            "18.29 M cycles (18.60%)"),
        (HsmMut::JsonSchemaDropped, REL_JSON) => one(src,
            "  \"schema\": 1,",
            "  \"schema\": 2,"),
        (HsmMut::JsonBinaryCountDropped, REL_JSON) => one(src,
            "  \"binary_count\": 129,",
            "  \"binary_count\": 128,"),
        (HsmMut::JsonHotspotKeyDropped, REL_JSON) => one(src,
            "    \"lc.main:copy\": 18294923.0,",
            "    \"lc.main:copy0\": 18294923.0,"),
        (HsmMut::JsonTotalCyclesDropped, REL_JSON) => one(src,
            "  \"profile_total_cycles\": 98884811,",
            "  \"profile_total_cycles\": 98884812,"),
        (HsmMut::JsonCategoryBytesDropped, REL_JSON) => one(src,
            "      \"total_bytes\": 2434493",
            "      \"total_bytes\": 2434494"),
        (HsmMut::JsonCopyValueDropped, REL_JSON) => one(src,
            "    \"lc.main:copy\": 18294923.0,",
            "    \"lc.main:copy\": 18000000.0,"),
        _ => Ok(src.to_string()),
    }
}

// ---- build ----------------------------------------------------------------
struct HsmBuild { f: HsmFlags, j: HsmJson, d: HsmDoc }

fn build_at(tree: &Path, mode: HsmMut) -> Result<HsmBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let json_text = src(REL_JSON)?;
    let gen = src(REL_GEN)?;
    let doc_text = src(REL_DOC)?;
    let test = src(REL_TEST)?;
    let _ = &test;
    let j = parse_json(&json_text)?;
    let d = parse_doc(&doc_text);
    let f = HsmFlags {
        rank_cycles_first: gen.contains("cand.sort(key=lambda r: (-r.get(\"cycles\", 0),"),
        rank_top: if gen.contains("def rank(symbols, categories, top=5,") { 5 } else { 4 },
        offload_sha: gen.contains("OFFLOAD_CATEGORIES = {\"crypto-sha256\","),
        libmaux_math: gen.contains("LIBMAUX_CATEGORIES = {\"syscalls\", \"string-memory\", \"math32-div-mul\","),
        top15_limit: if gen.contains("r[\"symbol\"]))[:15]") { 15 } else { 14 },
        top15_sort_cycles: gen.contains("-r[\"cycles\"], -r[\"total_bytes\"], r[\"symbol\"]))[:15]"),
        cycles_strip: gen.contains("profile_cycles.get(sym.lstrip(\"_\"), 0)})"),
        hotspot_mark: gen.contains("for e in w.get(\"top_functions\") or []:"),
        pct_div: gen.contains("100.0 * r[\"cycles\"] / total_cycles, 2)"),
        formula_ok: d.formula_ok,
    };
    Ok(HsmBuild { f, j, d })
}

fn build_for_hsm(mode: HsmMut) -> Result<&'static HsmBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<HsmBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=HSM_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn build(mode: HsmMut) -> Result<HsmBuild, String> { build_at(&hsm_tree()?, mode) }

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match hsm_tree() {
        Ok(t) => hsm_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn hsm_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("gen-bin-hotspot-map.py sha", crate::sha256::sha256_hex(&rd(REL_GEN)) == HSM_GEN_SHA),
        ("bin-hotspot-map.json sha", crate::sha256::sha256_hex(&rd(REL_JSON)) == HSM_JSON_SHA),
        ("coproc-offload-plan.md sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == HSM_DOC_SHA),
        ("test-bin-hotspot-map.py sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == HSM_TEST_SHA),
    ];
    match build_at(tree, HsmMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- run ------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HsmRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_hsm(case: &HsmCase, mode: HsmMut) -> Result<HsmRun, String> {
    if !pins_ok() { return Err("coproc_offload_hotspot_map_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("coproc_offload_hotspot_map_contract: case out of support".into()); }
    let build = build_for_hsm(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, &build.j, &build.d, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("hsm:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(HsmRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_hsm_clean(case: &HsmCase, _mutate: bool) -> Result<HsmRun, String> { run_hsm(case, HsmMut::Clean) }
pub fn hsm_witness_case() -> HsmCase { HsmCase { inputs: crate::case::hsm_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct HsmMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn hsm_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn hsm_audit_line(a: &HsmMutantAudit) -> String {
    format!("hsm: mutation {} killed={} sig={}", a.mutant, a.killed, hsm_sig_kind(&a.killed_by))
}
pub fn hsm_mutation_audit() -> Vec<HsmMutantAudit> {
    static A: OnceLock<Vec<HsmMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = hsm_witness_case();
        HSM_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_hsm(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            HsmMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[HsmMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = hsm_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_hsm(&case, HsmMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = hsm_mutation_audit();
        assert_eq!(audit.len(), HSM_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", hsm_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("hsm:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }
    #[test]
    fn recomputation_matches_the_pinned_data() {
        let (_, j, d) = &*clean_state();
        let f = HsmFlags::clean();
        assert_eq!(recompute_top15(j, &f), j.top15, "top15 recomputation");
        let off = recompute_rank(j, &f, true);
        assert_eq!(off, j.recs[0], "a2cogs ranking: got {off:?} want {:?}", j.recs[0]);
        assert_eq!(recompute_rank(j, &f, false), j.recs[1], "libmaux ranking");
        assert_eq!(j.profile_sum, j.profile_total, "profile cycles identity");
        assert!(d.formula_ok && d.below.len() == 4 && d.phases[0] == "WPU" && d.phases[2] == "A2FPGA");
    }
}
