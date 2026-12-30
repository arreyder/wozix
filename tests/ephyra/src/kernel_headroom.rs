//! ROCK Slice 170 `kernel_headroom_patch0056_deadcode_contract` (A2-1801):
//! pin A2-1786 (`daa69234`) -- direct kernel patch 0056's flat-kernel
//! headroom reclaim and the multi-segment `check-dead-code.py` model that
//! found it.
//!
//! Per-key observables: one model line per dead routine (the patch's
//! removed label lines for VR_INS/LZ_DROPALL/BYE_TTYRES/SCH_RESUME/
//! SCH_YIELD, with the measured flat free 542 -> 882 B and the >= 850 B
//! bar), the `procfile4.s` move from the flat block into LSEG (removed and
//! re-added `put` lines, the added one closing on `LSEG_END`), the
//! dead-code model flags (UNSTAGED = {'CSEG'}, the $E000-$FEFF band, the
//! `K_<NAME>` kbind roots, the unstaged-edge filter, the emptied
//! allowlist), the coverage test's island-kbind facts, and the scheduler
//! alias audit that now checks whichever of SCH_SLEEP/SCH_YIELD exists.
//! The patch is a mail-formatted diff-of-a-diff: anchors are windowed on
//! the inner label lines with exactly one leading `+`/`-` stripped.
//! Mutants anchor on pinned lines; each dies by a model-line mismatch.
use crate::case::{Kd6Case, Kd6Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const KD6_REV: &str = "ae85af9e";
pub const KD6_PATCH_SHA: &str = "1e800f55e6887aabfac8033fc6b27041f1e20637b61824b76be048e58da33920";
pub const KD6_DC_SHA: &str = "36548aed11440f36689fc73f2d9d535dc20d22c4c6baadd31f16d79923f8fea2";
pub const KD6_TEST_SHA: &str = "522668a835569c1ea4bf3383f0dbd4199ea37294a25117c210f2e6c16adfab52";
pub const KD6_ABI_SHA: &str = "426c5efaedf429f009ee062c4a05e59fa4538d942483d1a46ba56e835e700e48";

const REL_PATCH: &str = "os/maux/direct/kernel/0056-A2-1786-flat-reserve-dead-code-procfile4-lseg.patch";
const REL_DC: &str = "scripts/check-dead-code.py";
const REL_TEST: &str = "scripts/test-check-dead-code.py";
const REL_ABI: &str = "scripts/check-banked-kernel-abi.py";

/// The five flat routines patch 0056 drops (label -> bytes reclaimed).
pub const KD6_DEAD: [(&str, u32); 5] = [
    ("VR_INS", 67), ("LZ_DROPALL", 17), ("BYE_TTYRES", 6), ("SCH_RESUME", 13),
    ("SCH_YIELD", 10),
];
pub const KD6_FLAT_BEFORE: u32 = 542;
pub const KD6_FLAT_AFTER: u32 = 882;
pub const KD6_FLAT_BAR: u32 = 850;

const A_UNSTAGED: &str = "UNSTAGED = {'CSEG'}";
const A_KBIND_RE: &str = "KBIND_RE = re.compile(r'\\bK_([A-Za-z_][A-Za-z0-9_]*)')";
const A_CSEG_BAND: &str = "if 0xE000 <= addr < 0xFF00:";
const A_STAGED_EDGES: &str = "        staged_edges[src] = dsts";
const A_ALLOW_VRINS: &str = "    'VR_INS':";
const A_ALLOW_LZ: &str = "    'LZ_DROPALL':";
const A_SCHED: &str = "    sched = {sym[n] for n in ('SCH_SLEEP', 'SCH_YIELD') if n in sym}";
const A_ISLAND_K: &str = "for name in ('PRC_PTY_SIGINT', 'PCB_BANK0', 'PCB_ANX_OFF'):";
const A_VRINS_ZERO: &str = "check(code.get('VR_INS', 0) == 0, 'VR_INS occupies no flat code bytes (0 B alias)')";
const A_GATE_ZERO: &str = "check(not g['allowlisted'], 'gate: 0 allowlisted dead routines (%s)' % [a[0] for a in g['allowlisted']])";

fn kd6_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PATCH, sha: KD6_PATCH_SHA },
        PinFile { rel: REL_DC, sha: KD6_DC_SHA },
        PinFile { rel: REL_TEST, sha: KD6_TEST_SHA },
        PinFile { rel: REL_ABI, sha: KD6_ABI_SHA },
    ]
}
fn kd6_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_KD6_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1786"));
    }
    cands.push(root);
    cands
}
pub fn kd6_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&kd6_candidates(), KD6_REV, &kd6_files())
}

/// Window a mail-formatted diff-of-a-diff: a label is *removed* when a
/// line whose single leading `-` (not the `---` header) starts with it
/// appears, *added* when the `+` counterpart does.
fn patch_label_state(patch: &str, label: &str) -> (bool, bool, bool) {
    let (mut removed, mut added, mut alias) = (false, false, false);
    for line in patch.lines() {
        if let Some(rest) = line.strip_prefix('-') {
            if !rest.starts_with("--") && rest.trim_start().starts_with(label) { removed = true; }
        } else if let Some(rest) = line.strip_prefix('+') {
            if !rest.starts_with("++") && rest.trim_start().starts_with(label) {
                added = true;
                // VR_INS keeps a 0 B alias of VR_TOOLONG for cutseg.s.
                if rest.contains("equ") && rest.contains("VR_TOOLONG") { alias = true; }
            }
        }
    }
    (removed, added, alias)
}

/// The `procfile4.s` move: one removed `put`, one added `put`, and the
/// added one is staged in the LSEG block (its next line is `LSEG_END`).
fn procfile_move(patch: &str) -> (bool, bool, bool) {
    let lines: Vec<&str> = patch.lines().collect();
    let removed = lines.iter().filter(|l| l.starts_with('-') && l.contains("put   ../kernel/procfile4.s")).count();
    let mut added = 0usize;
    let mut closes_lseg = false;
    for (i, l) in lines.iter().enumerate() {
        if l.starts_with('+') && l.contains("put   ../kernel/procfile4.s") {
            added += 1;
            if lines.get(i + 1).map(|n| n.contains("LSEG_END")).unwrap_or(false) { closes_lseg = true; }
        }
    }
    (removed == 1, added == 1, closes_lseg)
}

#[derive(Clone, Copy)]
pub struct Kd6Flags {
    pub dead_removed: [bool; 5],
    pub dead_added: [bool; 5],
    pub dead_alias: [bool; 5],
    pub move_out: bool,
    pub move_in: bool,
    pub move_lseg: bool,
    pub unstaged_cseg: bool,
    pub cseg_band: bool,
    pub kbind: bool,
    pub unstaged_edges: bool,
    pub allow_vrins: bool,
    pub allow_lz: bool,
    pub island_k: bool,
    pub vrins_zero: bool,
    pub gate_zero: bool,
    pub sched_any: bool,
}
impl Kd6Flags {
    pub fn clean() -> Self {
        Self {
            // VR_INS keeps a 0 B `equ VR_TOOLONG` alias for cutseg.s.
            dead_removed: [true; 5],
            dead_added: [true, false, false, false, false],
            dead_alias: [true, false, false, false, false],
            move_out: true, move_in: true, move_lseg: true,
            unstaged_cseg: true, cseg_band: true, kbind: true,
            unstaged_edges: true, allow_vrins: false, allow_lz: false,
            island_k: true, vrins_zero: true, gate_zero: true, sched_any: true,
        }
    }
    /// A routine is reclaimed when its flat body is gone: an added label
    /// line only counts as gone when it is the 0 B VR_TOOLONG alias.
    pub fn dead_gone(&self, i: usize) -> bool {
        self.dead_removed[i] && (!self.dead_added[i] || self.dead_alias[i])
    }
    pub fn all_dead_gone(&self) -> bool {
        (0..5).all(|i| self.dead_gone(i))
    }
    pub fn flat_free(&self) -> u32 {
        if self.all_dead_gone() && self.move_out && self.move_in { KD6_FLAT_AFTER } else { KD6_FLAT_BEFORE }
    }
}

/// `k0`: one line per dead routine -- the patch's removed label, the
/// reclaimed bytes, and the flat free it buys against the 850 B bar.
fn k0_model(f: &Kd6Flags, p0: u32) -> String {
    let (name, bytes) = KD6_DEAD[p0 as usize];
    let gone = f.dead_gone(p0 as usize);
    let free = f.flat_free();
    format!("k0 case={p0} label={name} removed={} added={} alias={} gone={gone} bytes={bytes} flat_free={free} bar={} ok={}",
            f.dead_removed[p0 as usize], f.dead_added[p0 as usize], f.dead_alias[p0 as usize],
            KD6_FLAT_BAR, free >= KD6_FLAT_BAR)
}

/// `k1`: the procfile4.s move (flat -> LSEG).
fn k1_model(f: &Kd6Flags, p0: u32) -> String {
    if p0 == 0 {
        format!("k1 case=0 procfile_out={} procfile_in={} lseg_block={} moved={}",
                f.move_out, f.move_in, f.move_lseg, f.move_out && f.move_in && f.move_lseg)
    } else {
        format!("k1 case=1 flat_free={} before={} after={} reclaimed={}",
                f.flat_free(), KD6_FLAT_BEFORE, KD6_FLAT_AFTER,
                KD6_FLAT_AFTER - KD6_FLAT_BEFORE)
    }
}

/// `k2`: the A2-1786 multi-segment dead-code model.
fn k2_model(f: &Kd6Flags, p0: u32) -> String {
    match p0 {
        0 => format!("k2 case=0 unstaged={} cseg_band={} kbind={} unstaged_edges={}",
                     f.unstaged_cseg, f.cseg_band, f.kbind, f.unstaged_edges),
        1 => format!("k2 case=1 allow_vrins={} allow_lz={} allowlist={}",
                     f.allow_vrins, f.allow_lz,
                     if f.allow_vrins || f.allow_lz { "nonempty" } else { "empty" }),
        _ => format!("k2 case=2 findings=0 allowlisted={} gate={}",
                     if f.allow_vrins || f.allow_lz { 1 } else { 0 },
                     if !f.allow_vrins && !f.allow_lz && f.gate_zero { "pass" } else { "fail" }),
    }
}

/// `k3`: the coverage test's island-kbind facts.
fn k3_model(f: &Kd6Flags, p0: u32) -> String {
    match p0 {
        0 => format!("k3 case=0 island_k={} names=3 kbind_roots={}",
                     f.island_k, if f.island_k { "counted" } else { "missing" }),
        1 => format!("k3 case=1 vr_ins_bytes={} zero={}",
                     if f.vrins_zero { 0 } else { 67 }, f.vrins_zero),
        _ => format!("k3 case=2 gate_zero={} findings={} allowlisted={}",
                     f.gate_zero, if f.gate_zero { 0 } else { 1 }, if f.allow_vrins || f.allow_lz { 1 } else { 0 }),
    }
}

/// `k4`: the scheduler alias audit (whichever of SCH_SLEEP/SCH_YIELD
/// exists -- SCH_YIELD is not assembled any more).
fn k4_model(f: &Kd6Flags, p0: u32) -> String {
    if p0 == 0 {
        format!("k4 case=0 sched_any={} names={}",
                f.sched_any, if f.sched_any { "whichever" } else { "both" })
    } else {
        format!("k4 case=1 sch_sleep=present sch_yield={}",
                if f.dead_gone(4) { "absent" } else { "present" })
    }
}

fn expected_line(i: &Kd6Input) -> String { model_line(&Kd6Flags::clean(), i) }

fn model_line(f: &Kd6Flags, i: &Kd6Input) -> String {
    match i.kind {
        0 => k0_model(f, i.p0),
        1 => k1_model(f, i.p0),
        2 => k2_model(f, i.p0),
        3 => k3_model(f, i.p0),
        _ => k4_model(f, i.p0),
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kd6Mut {
    Clean, VrIns, LzDropall, ByeTtyres, SchResume, SchYield, ProcfileFlat,
    UnstagedCseg, CsegBand, KbindRe, UnstagedEdges, AllowVrins, AllowLz,
    IslandK, VrInsZero, GateZero, SchedBoth,
}
pub const KD6_MUTATIONS: [Kd6Mut; 16] = [
    Kd6Mut::VrIns, Kd6Mut::LzDropall, Kd6Mut::ByeTtyres, Kd6Mut::SchResume,
    Kd6Mut::SchYield, Kd6Mut::ProcfileFlat, Kd6Mut::UnstagedCseg,
    Kd6Mut::CsegBand, Kd6Mut::KbindRe, Kd6Mut::UnstagedEdges, Kd6Mut::AllowVrins,
    Kd6Mut::AllowLz, Kd6Mut::IslandK, Kd6Mut::VrInsZero, Kd6Mut::GateZero,
    Kd6Mut::SchedBoth,
];
impl Kd6Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            Kd6Mut::Clean => "clean", Kd6Mut::VrIns => "vr-ins",
            Kd6Mut::LzDropall => "lz-dropall", Kd6Mut::ByeTtyres => "bye-ttyres",
            Kd6Mut::SchResume => "sch-resume", Kd6Mut::SchYield => "sch-yield",
            Kd6Mut::ProcfileFlat => "procfile-flat", Kd6Mut::UnstagedCseg => "unstaged-cseg",
            Kd6Mut::CsegBand => "cseg-band", Kd6Mut::KbindRe => "kbind-re",
            Kd6Mut::UnstagedEdges => "unstaged-edges", Kd6Mut::AllowVrins => "allow-vrins",
            Kd6Mut::AllowLz => "allow-lz", Kd6Mut::IslandK => "island-k",
            Kd6Mut::VrInsZero => "vr-ins-zero", Kd6Mut::GateZero => "gate-zero",
            Kd6Mut::SchedBoth => "sched-both",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            Kd6Mut::VrIns | Kd6Mut::LzDropall | Kd6Mut::ByeTtyres
            | Kd6Mut::SchResume | Kd6Mut::SchYield => "dead-labels",
            Kd6Mut::ProcfileFlat => "procfile-move",
            Kd6Mut::UnstagedCseg | Kd6Mut::CsegBand | Kd6Mut::KbindRe
            | Kd6Mut::UnstagedEdges | Kd6Mut::AllowVrins | Kd6Mut::AllowLz => "deadcode-model",
            Kd6Mut::IslandK | Kd6Mut::VrInsZero | Kd6Mut::GateZero => "coverage-facts",
            _ => "sched-audit",
        }
    }
    fn index(&self) -> usize {
        match self {
            Kd6Mut::Clean => 0, Kd6Mut::VrIns => 1, Kd6Mut::LzDropall => 2,
            Kd6Mut::ByeTtyres => 3, Kd6Mut::SchResume => 4, Kd6Mut::SchYield => 5,
            Kd6Mut::ProcfileFlat => 6, Kd6Mut::UnstagedCseg => 7, Kd6Mut::CsegBand => 8,
            Kd6Mut::KbindRe => 9, Kd6Mut::UnstagedEdges => 10, Kd6Mut::AllowVrins => 11,
            Kd6Mut::AllowLz => 12, Kd6Mut::IslandK => 13, Kd6Mut::VrInsZero => 14,
            Kd6Mut::GateZero => 15, Kd6Mut::SchedBoth => 16,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn keep_label(src: &str, label: &str) -> Result<String, String> {
    // turn every removed `-LABEL` line back into a context line: the body
    // stays in the flat block, so the routine is no longer reclaimed.
    let mut out = String::with_capacity(src.len());
    let mut done = 0usize;
    for line in src.split_inclusive('\n') {
        if let Some(rest) = line.strip_prefix('-') {
            if !rest.starts_with("--") && rest.trim_start().starts_with(label) {
                out.push(' ');
                out.push_str(rest);
                done += 1;
                continue;
            }
        }
        out.push_str(line);
    }
    if done == 0 { return Err(format!("label {label} not removed in the patch")); }
    Ok(out)
}
pub fn mutated(mode: Kd6Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Kd6Mut::Clean, _) => Ok(src.to_string()),
        (Kd6Mut::VrIns, REL_PATCH) => keep_label(src, "VR_INS"),
        (Kd6Mut::LzDropall, REL_PATCH) => keep_label(src, "LZ_DROPALL"),
        (Kd6Mut::ByeTtyres, REL_PATCH) => keep_label(src, "BYE_TTYRES"),
        (Kd6Mut::SchResume, REL_PATCH) => keep_label(src, "SCH_RESUME"),
        (Kd6Mut::SchYield, REL_PATCH) => keep_label(src, "SCH_YIELD"),
        (Kd6Mut::ProcfileFlat, REL_PATCH) => one(src, "+            put   ../kernel/procfile4.s", "+* procfile4 stays in the flat block"),
        (Kd6Mut::UnstagedCseg, REL_DC) => one(src, A_UNSTAGED, "UNSTAGED = set()"),
        (Kd6Mut::CsegBand, REL_DC) => one(src, A_CSEG_BAND, "if False:"),
        (Kd6Mut::KbindRe, REL_DC) => one(src, A_KBIND_RE,
            "KBIND_RE = re.compile(r'\\bX_([A-Za-z_][A-Za-z0-9_]*)')"),
        (Kd6Mut::UnstagedEdges, REL_DC) => one(src,
            "                unstaged_refs[dst].add(src)\n            continue",
            "                unstaged_refs[dst].add(src)\n            pass"),
        (Kd6Mut::AllowVrins, REL_DC) => one(src, A_STAGED_EDGES,
            "    'VR_INS': 'kept for hosted parity',\n        staged_edges[src] = dsts"),
        (Kd6Mut::AllowLz, REL_DC) => one(src, A_STAGED_EDGES,
            "    'LZ_DROPALL': 'hosted bye tag drop',\n        staged_edges[src] = dsts"),
        (Kd6Mut::IslandK, REL_TEST) => one(src, A_ISLAND_K,
            "for name in ('PRC_PTY_SIGINT', 'PCB_BANK0'):"),
        (Kd6Mut::VrInsZero, REL_TEST) => one(src, A_VRINS_ZERO,
            "check(code.get('VR_INS', 0) == 67, 'VR_INS keeps its 67 bytes')"),
        (Kd6Mut::GateZero, REL_TEST) => one(src, A_GATE_ZERO,
            "check(not g['findings'], 'gate: 0 dead routines')"),
        (Kd6Mut::SchedBoth, REL_ABI) => one(src, A_SCHED,
            "    sched = {sym['SCH_SLEEP'], sym['SCH_YIELD']}"),
        _ => Ok(src.to_string()),
    }
}

struct Kd6Build { f: Kd6Flags }
fn build_at(tree: &Path, mode: Kd6Mut) -> Result<Kd6Build, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let patch = src(REL_PATCH)?;
    let dc = src(REL_DC)?;
    let test = src(REL_TEST)?;
    let abi = src(REL_ABI)?;
    let mut dead_removed = [false; 5];
    let mut dead_added = [false; 5];
    let mut dead_alias = [false; 5];
    for (i, (name, _)) in KD6_DEAD.iter().enumerate() {
        let (r, a, al) = patch_label_state(&patch, name);
        dead_removed[i] = r;
        dead_added[i] = a;
        dead_alias[i] = al;
    }
    let (move_out, move_in, move_lseg) = procfile_move(&patch);
    let f = Kd6Flags {
        dead_removed, dead_added, dead_alias, move_out, move_in, move_lseg,
        unstaged_cseg: dc.contains(A_UNSTAGED),
        cseg_band: dc.contains(A_CSEG_BAND),
        kbind: dc.contains(A_KBIND_RE) && dc.contains("KBIND_RE.finditer"),
        unstaged_edges: dc.contains("                unstaged_refs[dst].add(src)\n            continue"),
        allow_vrins: dc.contains(A_ALLOW_VRINS),
        allow_lz: dc.contains(A_ALLOW_LZ),
        island_k: test.contains(A_ISLAND_K),
        vrins_zero: test.contains(A_VRINS_ZERO),
        gate_zero: test.contains(A_GATE_ZERO),
        sched_any: abi.contains(A_SCHED),
    };
    Ok(Kd6Build { f })
}
fn build(mode: Kd6Mut) -> Result<Kd6Build, String> { build_at(&kd6_tree()?, mode) }
fn build_for_kd6(mode: Kd6Mut) -> Result<&'static Kd6Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<Kd6Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=KD6_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match kd6_tree() { Ok(t) => kd6_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn kd6_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("patch 0056 sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == KD6_PATCH_SHA),
        ("check-dead-code sha", crate::sha256::sha256_hex(&rd(REL_DC)) == KD6_DC_SHA),
        ("test-check-dead-code sha", crate::sha256::sha256_hex(&rd(REL_TEST)) == KD6_TEST_SHA),
        ("check-banked-kernel-abi sha", crate::sha256::sha256_hex(&rd(REL_ABI)) == KD6_ABI_SHA),
    ];
    match build_at(tree, Kd6Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Kd6Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_kd6(case: &Kd6Case, mode: Kd6Mut) -> Result<Kd6Run, String> {
    if !pins_ok() { return Err("kernel_headroom_patch0056_deadcode_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("kernel_headroom_patch0056_deadcode_contract: case out of support".into()); }
    let build = build_for_kd6(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("kd6:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Kd6Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_kd6_clean(case: &Kd6Case, _mutate: bool) -> Result<Kd6Run, String> { run_kd6(case, Kd6Mut::Clean) }
pub fn kd6_witness_case() -> Kd6Case { Kd6Case { inputs: crate::case::kd6_witness_inputs() } }

/// Branch-polarity truth table (A2-1747): the clean shape as one line.
pub fn kd6_clean_shape() -> Result<String, String> {
    let b = build(Kd6Mut::Clean)?;
    let f = b.f;
    Ok(format!(
        "dead[{}] procfile[out={} in={} lseg={}] deadcode[unstaged={} band={} kbind={} edges={} allow={}] coverage[k={} vrins0={} gate0={}] sched[any={}] flat[free={} bar={}]",
        KD6_DEAD.iter().enumerate().map(|(i, (n, _))| format!("{n}={}", f.dead_gone(i))).collect::<Vec<_>>().join(","),
        f.move_out, f.move_in, f.move_lseg, f.unstaged_cseg, f.cseg_band, f.kbind,
        f.unstaged_edges, if f.allow_vrins || f.allow_lz { "nonempty" } else { "empty" },
        f.island_k, f.vrins_zero, f.gate_zero, f.sched_any, f.flat_free(), KD6_FLAT_BAR
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Kd6MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn kd6_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn kd6_audit_line(a: &Kd6MutantAudit) -> String {
    format!("kd6: mutation {} killed={} sig={}", a.mutant, a.killed, kd6_sig_kind(&a.killed_by))
}
pub fn kd6_mutation_audit() -> Vec<Kd6MutantAudit> {
    static A: OnceLock<Vec<Kd6MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = kd6_witness_case();
        KD6_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_kd6(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Kd6MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Kd6MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = kd6_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_kd6(&case, Kd6Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = kd6_mutation_audit();
        assert_eq!(audit.len(), KD6_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", kd6_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("kd6:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
