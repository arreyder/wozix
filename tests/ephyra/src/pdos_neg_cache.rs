//! ROCK Slice 117 `pdos_neg_cache_contract` (A2-1576): pin A2-1568
//! (`f4d0b261`). The `pdos.c` `resolved[4]` path cache gains a `RC_NEG`
//! (`0xFFFF`) sentinel: a lookup returning `E_NOTFOUND` is stored like a
//! hit for paths under `RC_LEN` (28, so <=27 chars + NUL), a matching
//! entry returns `E_NOTFOUND` with no VFS walk, existing files never
//! produce false negative hits, and `drop_paths()` (via `drop_lookup()`
//! on mount/mutating calls and `pd_who` on uid change) clears negatives
//! with the positives. Bank-59 tmpfs end `$BBB0` leaves 32 B below the
//! fixed page `$BBD0`. Model is parameterized by parsed pinned facts.

use crate::case::{PncCase, PncInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PNC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const PNC_PDOS_SHA: &str = "8f38b608ad8d12aa4ac3c88c5d77358d4926a8d241b806386e83841fd9d153ae";
pub const PNC_RCMAP_SHA: &str = "95464feef432c73ff0a5938c3efc1b6c716dca454e4c726d3def0821dea4768d";

const REL_PDOS: &str = "os/maux/direct/pdos.c";
const REL_RCMAP: &str = "docs/architecture/rc1-memory-map.md";

fn pnc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PDOS, sha: PNC_PDOS_SHA },
        PinFile { rel: REL_RCMAP, sha: PNC_RCMAP_SHA },
    ]
}
fn pnc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PNC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1568")); }
    cands.push(root);
    cands
}
pub fn pnc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pnc_candidates(), PNC_REV, &pnc_files())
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

struct PncBuild {
    pdos: String, rcmap: String,
    rc_len: u64, rc_slots: u64, rc_neg: u32,
    neg_store: bool, neg_return: bool,
    drop_clears: bool, drop_on_mount: bool, drop_on_dirty: bool, drop_on_who: bool,
    b59_end: u32, margin: u64,
}
fn build(mode: PncMut) -> Result<PncBuild, String> {
    let tree = pnc_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let pdos = mutated(mode, REL_PDOS, &rd(REL_PDOS)?)?;
    let rcmap = mutated(mode, REL_RCMAP, &rd(REL_RCMAP)?)?;
    let b59_end = {
        let i = rcmap.find("ends `$").map(|i| i + "ends `$".len()).unwrap_or(0);
        let digits: String = rcmap[i..].chars().take_while(|c| c.is_ascii_hexdigit()).collect();
        u32::from_str_radix(&digits, 16).unwrap_or(0)
    };
    Ok(PncBuild {
        rc_len: dec_after(&pdos, "#define RC_LEN "),
        rc_slots: dec_after(&pdos, "#define RC_SLOTS "),
        rc_neg: hex_after(&pdos, "#define RC_NEG "),
        neg_store: pdos.contains("    if (e == E_NOTFOUND)\n        ino = RC_NEG;"),
        neg_return: pdos.contains("                if (ino == RC_NEG)\n                    return E_NOTFOUND;"),
        drop_clears: pdos.contains("        resolved[i].ino = 0;"),
        drop_on_mount: pdos.contains("    if (mx_lookup_dirty || cmd == PD_MOUNT)\n        drop_lookup();"),
        drop_on_dirty: pdos.contains("mx_lookup_dirty || cmd == PD_MOUNT"),
        drop_on_who: pdos.contains("    if (uid != mx_uid || gid != mx_gid)\n        drop_paths();"),
        b59_end,
        margin: if b59_end <= 0xBBD0 { (0xBBD0 - b59_end) as u64 } else { 9999 },
        pdos, rcmap,
    })
}
fn text_pins(b: &PncBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("rc_len 28", b.pdos.contains("#define RC_LEN 28")),
        ("rc_slots 4", b.pdos.contains("#define RC_SLOTS 4")),
        ("rc_neg ffff", b.pdos.contains("#define RC_NEG 0xFFFF")),
        ("neg store", b.pdos.contains("if (e == E_NOTFOUND)")),
        ("neg return", b.pdos.contains("if (ino == RC_NEG)")),
        ("drop clears", b.pdos.contains("resolved[i].ino = 0;")),
        ("drop on mount/dirty", b.pdos.contains("mx_lookup_dirty || cmd == PD_MOUNT")),
        ("shares len limit", b.pdos.contains("for (n = 0; n < RC_LEN && path1[n]; n++)")),
        ("rcmap BBB0", b.rcmap.contains("ends `$BBB0`")),
        ("rcmap 32B", b.rcmap.contains("**32 B** below the fixed page `$BBD0`")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pnc_tree() {
        Ok(t) => pnc_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn pnc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("pdos.c sha", crate::sha256::sha256_hex(&rd(REL_PDOS)) == PNC_PDOS_SHA),
        ("rc1-memory-map.md sha", crate::sha256::sha256_hex(&rd(REL_RCMAP)) == PNC_RCMAP_SHA),
    ];
    let b = PncBuild {
        pdos: txt(REL_PDOS), rcmap: txt(REL_RCMAP),
        rc_len: 0, rc_slots: 0, rc_neg: 0, neg_store: false, neg_return: false,
        drop_clears: false, drop_on_mount: false, drop_on_dirty: false, drop_on_who: false,
        b59_end: 0, margin: 0,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
// A tiny resolved[4] cache. Path classes: short miss, existing file,
// long (28-char) miss, I/O-error lookup.
struct Cache { slots: Vec<(u32, String)>, next: usize, walks: u64 }
impl Cache {
    fn new(slots: usize) -> Self { Cache { slots: vec![(0, String::new()); slots], next: 0, walks: 0 } }
    fn lookup(&mut self, b: &PncBuild, path: &str, exists: bool, io_err: bool) -> u32 {
        // returns 0 found, 1 notfound, 2 io
        for (ino, p) in &self.slots {
            if *ino != 0 && p == path {
                if *ino == b.rc_neg && b.neg_return { return 1; }
                if *ino == b.rc_neg { break; }
                return if exists { 0 } else { 1 };
            }
        }
        self.walks += 1;
        if io_err { return 2; }
        let code = if exists { 0 } else { 1 };
        let storable = path.len() as u64 != 0 && (path.len() as u64) < b.rc_len;
        let ino_store = if exists { 42 } else if storable && b.neg_store { b.rc_neg } else if exists { 42 } else { 0 };
        if exists || (code == 1 && storable && b.neg_store) {
            let ino_store = if exists { 42 } else { ino_store };
            if self.next < self.slots.len() {
                let idx = self.next;
                self.slots[idx] = (ino_store, path.to_string());
                self.next = (self.next + 1) % self.slots.len();
            }
        }
        code
    }
    fn drop_all(&mut self, b: &PncBuild) {
        if b.drop_clears {
            for s in self.slots.iter_mut() { s.0 = 0; }
            self.next = 0;
        }
    }
}
fn model_seq(b: &PncBuild, p0: u32) -> String {
    let slots = if b.rc_slots == 0 { 4 } else { b.rc_slots as usize };
    let mut c = Cache::new(slots);
    let v: u64 = match p0 {
        // repeated miss: 2nd lookup is a neg cache hit -> only 1 walk
        0 => { c.lookup(b, "/nope", false, false); let r = c.lookup(b, "/nope", false, false); if r == 1 { c.walks } else { 900 + r as u64 } }
        // miss, create (mutating -> drop), lookup found
        1 => { c.lookup(b, "/new", false, false); if b.drop_on_dirty { c.drop_all(b); } let r = c.lookup(b, "/new", true, false); if r == 0 { 1 } else { 900 + r as u64 } }
        // existing file repeated: positive hit, never notfound
        2 => { c.lookup(b, "/bin/ls", true, false); let r = c.lookup(b, "/bin/ls", true, false); if r == 0 { c.walks } else { 900 + r as u64 } }
        // 28-char path miss is not storable (n < RC_LEN fails) -> 2 walks
        3 => { let p = "/123456789012345678901234567"; assert_eq!(p.len(), 28); c.lookup(b, p, false, false); c.lookup(b, p, false, false); c.walks }
        // I/O error is not latched as negative -> 2 walks
        4 => { c.lookup(b, "/err", false, true); c.lookup(b, "/err", false, true); c.walks }
        // miss, unlink/rename-style mutation drops, still miss but re-walks
        _ => { c.lookup(b, "/gone", false, false); c.lookup(b, "/gone", false, false); let w = c.walks; if b.drop_on_mount { c.drop_all(b); } c.lookup(b, "/gone", false, false); if c.walks == w + 1 { 1 } else { c.walks } }
    };
    format!("0 {v}")
}
fn model_inval(b: &PncBuild, p0: u32) -> String {
    let v = match p0 {
        0 => b.drop_clears as u64,
        1 => b.drop_on_mount as u64,
        2 => b.drop_on_dirty as u64,
        3 => b.drop_on_who as u64,
        4 => (b.neg_store && b.neg_return) as u64,
        _ => b.rc_slots,
    };
    format!("1 {v}")
}
fn model_size(b: &PncBuild, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.margin,
        1 => (b.b59_end == 0xBBB0) as u64,
        2 => b.rc_len,
        3 => (b.rc_neg == 0xFFFF) as u64,
        4 => if b.margin >= 16 { 1 } else { 0 },
        _ => 0xBBD0u64 - (b.b59_end as u64).min(0xBBD0),
    };
    format!("2 {v}")
}
fn model_line(b: &PncBuild, inp: &PncInput) -> String {
    match inp.kind {
        0 => model_seq(b, inp.p0),
        1 => model_inval(b, inp.p0),
        2 => model_size(b, inp.p0),
        _ => {
            // round-robin eviction: 5 distinct short misses in 4 slots evict the first
            let slots = if b.rc_slots == 0 { 4 } else { b.rc_slots as usize };
            let mut c = Cache::new(slots);
            let paths = ["/a1", "/a2", "/a3", "/a4", "/a5"];
            for p in paths { c.lookup(b, p, false, false); }
            c.lookup(b, "/a1", false, false);
            format!("3 {}", c.walks)
        }
        _ => unreachable!("kind>3"),
    }
}
fn expected_line(inp: &PncInput) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 1".into(), 1 => "0 1".into(), 2 => "0 1".into(), 3 => "0 2".into(), 4 => "0 2".into(), _ => "0 1".into() },
        1 => match inp.p0 { 0 => "1 1".into(), 1 => "1 1".into(), 2 => "1 1".into(), 3 => "1 1".into(), 4 => "1 1".into(), _ => "1 4".into() },
        2 => match inp.p0 { 0 => "2 32".into(), 1 => "2 1".into(), 2 => "2 28".into(), 3 => "2 1".into(), 4 => "2 1".into(), _ => "2 32".into() },
        _ => "3 6".into(),
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PncMut {
    Clean, NegStoreDropped, NegReturnDropped, NegSentinelChanged,
    LenLimitChanged, SlotCountChanged, DropClearsDropped, DropOnMountDropped,
    DropOnWhoDropped, B59EndMoved, NegStoredForIoErr,
}
pub const PNC_MUTATIONS: [PncMut; 10] = [
    PncMut::NegStoreDropped, PncMut::NegReturnDropped, PncMut::NegSentinelChanged,
    PncMut::LenLimitChanged, PncMut::SlotCountChanged, PncMut::DropClearsDropped,
    PncMut::DropOnMountDropped, PncMut::DropOnWhoDropped, PncMut::B59EndMoved,
    PncMut::NegStoredForIoErr,
];
impl PncMut {
    pub fn tag(self) -> &'static str {
        match self {
            PncMut::Clean => "clean", PncMut::NegStoreDropped => "NegStoreDropped",
            PncMut::NegReturnDropped => "NegReturnDropped", PncMut::NegSentinelChanged => "NegSentinelChanged",
            PncMut::LenLimitChanged => "LenLimitChanged", PncMut::SlotCountChanged => "SlotCountChanged",
            PncMut::DropClearsDropped => "DropClearsDropped", PncMut::DropOnMountDropped => "DropOnMountDropped",
            PncMut::DropOnWhoDropped => "DropOnWhoDropped", PncMut::B59EndMoved => "B59EndMoved",
            PncMut::NegStoredForIoErr => "NegStoredForIoErr",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PncMut::Clean => "clean",
            PncMut::NegStoreDropped | PncMut::NegStoredForIoErr => "neg_store",
            PncMut::NegReturnDropped => "neg_return",
            PncMut::NegSentinelChanged => "neg_sentinel",
            PncMut::LenLimitChanged => "len_limit",
            PncMut::SlotCountChanged => "slot_count",
            PncMut::DropClearsDropped | PncMut::DropOnMountDropped | PncMut::DropOnWhoDropped => "invalidation",
            PncMut::B59EndMoved => "b59_margin",
        }
    }
    fn index(self) -> usize {
        if self == PncMut::Clean { return 0; }
        PNC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: PncMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PncMut::Clean, _) => Ok(src.to_string()),
        (PncMut::NegStoreDropped, REL_PDOS) => one(src,
            "    if (e == E_NOTFOUND)\n        ino = RC_NEG;\n    else if (e)",
            "    if (e)\n        return e;\n    if (e)"),
        (PncMut::NegReturnDropped, REL_PDOS) => one(src,
            "                if (ino == RC_NEG)\n                    return E_NOTFOUND;",
            "                if (0)\n                    return E_NOTFOUND;"),
        (PncMut::NegSentinelChanged, REL_PDOS) => one(src, "#define RC_NEG 0xFFFF", "#define RC_NEG 0xFFFE"),
        (PncMut::LenLimitChanged, REL_PDOS) => one(src, "#define RC_LEN 28", "#define RC_LEN 16"),
        (PncMut::SlotCountChanged, REL_PDOS) => one(src, "#define RC_SLOTS 4", "#define RC_SLOTS 8"),
        (PncMut::DropClearsDropped, REL_PDOS) => one(src,
            "    for (i = 0; i < RC_SLOTS; i++)\n        resolved[i].ino = 0;",
            "    for (i = 0; i < RC_SLOTS; i++)\n        ;"),
        (PncMut::DropOnMountDropped, REL_PDOS) => one(src,
            "    if (mx_lookup_dirty || cmd == PD_MOUNT)\n        drop_lookup();",
            "    if (0)\n        drop_lookup();"),
        (PncMut::DropOnWhoDropped, REL_PDOS) => one(src,
            "    if (uid != mx_uid || gid != mx_gid)\n        drop_paths();",
            "    if (0)\n        drop_paths();"),
        (PncMut::B59EndMoved, REL_RCMAP) => one(src, "ends `$BBB0`", "ends `$BBC0`"),
        (PncMut::NegStoredForIoErr, REL_PDOS) => one(src,
            "    if (e == E_NOTFOUND)\n        ino = RC_NEG;\n    else if (e)\n        return e;",
            "    if (e)\n        ino = RC_NEG;\n    else if (e)\n        return e;"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PncRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for(mode: PncMut) -> Result<&'static PncBuild, String> {
    static B: [OnceLock<Result<PncBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_pnc(case: &PncCase, mode: PncMut) -> Result<PncRun, String> {
    if !pins_ok() { return Err("pdos_neg_cache_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("pdos_neg_cache_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("pnc:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("pnc:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PncRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_pnc_clean(case: &PncCase, _mutate: bool) -> Result<PncRun, String> { run_pnc(case, PncMut::Clean) }
pub fn pnc_witness_case() -> PncCase { PncCase { inputs: crate::case::pnc_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PncMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn pnc_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn pnc_audit_line(a: &PncMutantAudit) -> String {
    format!("pnc: mutation {} killed={} sig={}", a.mutant, a.killed, pnc_sig_kind(&a.killed_by))
}
pub fn pnc_mutation_audit() -> Vec<PncMutantAudit> {
    static A: OnceLock<Vec<PncMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pnc_witness_case();
        PNC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_pnc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            PncMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[PncMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = pnc_witness_case();
        assert!(case.in_support());
        let r = run_pnc(&case, PncMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = pnc_mutation_audit();
        assert_eq!(audit.len(), PNC_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", pnc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("pnc:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PncCase { inputs: vec![
            PncInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            PncInput { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::pnc_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = pnc_witness_case();
        for cand in crate::case::pnc_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
