//! ROCK Slice 101 `ptmp_clobber_guard_contract` (A2-1527): pin the
//! A2-1524 (`ceccd438`) static `P_TMP`/`P_TMP2`-across-`B1_CALL`
//! clobber guard.
//!
//! The guard (`scripts/check-ptmp-clobber.py`) replays the direct
//! kernel patch series, builds a per-routine CFG, and flags a call
//! site only when a path reaches it with a cell written, a callee
//! that reaches `B1_CALL` without preserving that cell, and a later
//! read before any rewrite. Its self-test proves both real shapes
//! (the `535678eb` series without patch 0045 flagged at
//! `PRC_DFLT_FDS`/`FRK_DUP_FDS`; the `8a9948d5` series with 0045
//! clean) plus synthetic controls (non-B1_CALL callee, caller-side
//! save/restore, dead rewrite, branch-exclusive arms, merged path).
//!
//! This slice reimplements that analysis in miniature over the
//! script's own synthetic shapes (embedded verbatim), deriving the
//! cell set and the save/restore recognition pattern from the
//! pinned script text, so weakening the guard's cell set, its
//! `B1_CALL` propagation stop, or its `preserves()` pattern flips
//! modelled verdicts. The script's self-test/live strings and the
//! `test-harness-failfast-host.sh` wiring are text-pinned. Ten
//! faithful mutants must all be killed with a structured audit
//! (`pcg: mutation <tag> killed=<bool> sig=<kind>` + JSON), with
//! the clean witness exercised first (A2-1525 rule).

use crate::case::{PcgCase, PcgInput};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet as TestSet;

pub const PCG_REV: &str = "ceccd43828893f138388e247794e0d352be7a3c3";

pub const PCG_SCRIPT_SHA: &str = "7016df13f1b0d9a6dd5df73c698523f547657cd8706e8506ad3fc135de6fef3f";
pub const PCG_WIRING_SHA: &str = "4cdfd49a4e2a6965dfc0a56bd8f97c7bbf2bf318fc7f51ab00a9c4513f0e8503";

const REL_SCRIPT: &str = "scripts/check-ptmp-clobber.py";
const REL_WIRING: &str = "scripts/test-harness-failfast-host.sh";

fn pcg_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_SCRIPT, sha: PCG_SCRIPT_SHA },
        PinFile { rel: REL_WIRING, sha: PCG_WIRING_SHA },
    ]
}

fn pcg_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_PTMP_CLOBBER_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1524"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1524 tree (env, sibling, root, git objects).
pub fn pcg_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pcg_candidates(), PCG_REV, &pcg_files())
}

fn text_pins(script: &str, wiring: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("script cells tuple", script.contains("CELLS = ('P_TMP', 'P_TMP2')")),
        ("script b1 propagation stop", script.contains("if t in cur and t != B1 and t != r:")),
        ("script preserves pha", script.contains("ins[k + 1].op == 'pha'")),
        ("script preserves lda", script.contains("ins[k].op == 'lda' and cell_of(ins[k].arg) == c")),
        ("script finding gate", script.contains("if read and site is not None:")),
        ("script analyse entry", script.contains("def analyse(routines, verbose=False):")),
        ("script unpatched case", script.contains("unpatched PRC_INC_OBJ_A -> PRC_DFLT_FDS P_TMP2 clobber flagged")),
        ("script patched case", script.contains("patched PRC_INC_OBJ_A (save/restore) is clean")),
        ("script caller-side case", script.contains("caller-side save/restore is clean")),
        ("script dead rewrite case", script.contains("a rewrite between clobber and read is clean")),
        ("script branch arms case", script.contains("branch-exclusive arms are not merged")),
        ("script merged case", script.contains("write->clobber->read along a path is flagged")),
        ("script non-b1 case", script.contains("a non-B1_CALL callee is ignored")),
        ("script skips 0045 without fix", script.contains("skip_patches=(") && script.contains("'0045-A2-1521-pty-inc-preserve-ptmp.patch',")),
        ("script live pass", script.contains("PASS (no P_TMP/P_TMP2 live across B1_CALL)")),
        ("script self-test pass", script.contains("check-ptmp-clobber: self-test PASS")),
        ("wiring runs self-test", wiring.contains("scripts/check-ptmp-clobber.py --self-test")),
        ("wiring self-test pass pattern", wiring.contains("check-ptmp-clobber: self-test PASS")),
        ("wiring runs live", wiring.contains("scripts/check-ptmp-clobber.py 2>&1")),
        ("wiring live pass pattern", wiring.contains("check-ptmp-clobber: PASS")),
        ("wiring live note", wiring.contains("check-ptmp-clobber live B1_CALL clobbers")),
    ]
}

pub fn pcg_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("check-ptmp-clobber.py sha", crate::sha256::sha256_hex(&rd(REL_SCRIPT)) == PCG_SCRIPT_SHA),
        ("test-harness-failfast-host.sh sha", crate::sha256::sha256_hex(&rd(REL_WIRING)) == PCG_WIRING_SHA),
    ];
    v.extend(text_pins(&txt(REL_SCRIPT), &txt(REL_WIRING)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pcg_tree() {
        Ok(t) => pcg_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PcgMut {
    Clean,
    PcgCellsDropTmp2,
    PcgB1Propagate,
    PcgPreservesBroken,
    PcgReadIgnored,
    PcgUnpatchedCaseRemoved,
    PcgPatchedCaseRemoved,
    PcgSkip0045Removed,
    PcgLivePassWrong,
    PcgWiringSelfTestRemoved,
    PcgWiringLiveRemoved,
}

pub const PCG_MUTATIONS: [PcgMut; 10] = [
    PcgMut::PcgCellsDropTmp2,
    PcgMut::PcgB1Propagate,
    PcgMut::PcgPreservesBroken,
    PcgMut::PcgReadIgnored,
    PcgMut::PcgUnpatchedCaseRemoved,
    PcgMut::PcgPatchedCaseRemoved,
    PcgMut::PcgSkip0045Removed,
    PcgMut::PcgLivePassWrong,
    PcgMut::PcgWiringSelfTestRemoved,
    PcgMut::PcgWiringLiveRemoved,
];

impl PcgMut {
    pub fn tag(self) -> &'static str {
        match self {
            PcgMut::Clean => "clean",
            PcgMut::PcgCellsDropTmp2 => "PcgCellsDropTmp2",
            PcgMut::PcgB1Propagate => "PcgB1Propagate",
            PcgMut::PcgPreservesBroken => "PcgPreservesBroken",
            PcgMut::PcgReadIgnored => "PcgReadIgnored",
            PcgMut::PcgUnpatchedCaseRemoved => "PcgUnpatchedCaseRemoved",
            PcgMut::PcgPatchedCaseRemoved => "PcgPatchedCaseRemoved",
            PcgMut::PcgSkip0045Removed => "PcgSkip0045Removed",
            PcgMut::PcgLivePassWrong => "PcgLivePassWrong",
            PcgMut::PcgWiringSelfTestRemoved => "PcgWiringSelfTestRemoved",
            PcgMut::PcgWiringLiveRemoved => "PcgWiringLiveRemoved",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PcgMut::Clean => "clean",
            PcgMut::PcgCellsDropTmp2 | PcgMut::PcgB1Propagate | PcgMut::PcgPreservesBroken
            | PcgMut::PcgReadIgnored => "guard_core",
            PcgMut::PcgUnpatchedCaseRemoved | PcgMut::PcgPatchedCaseRemoved
            | PcgMut::PcgSkip0045Removed | PcgMut::PcgLivePassWrong => "selftest_live",
            PcgMut::PcgWiringSelfTestRemoved | PcgMut::PcgWiringLiveRemoved => "wiring",
        }
    }
    fn index(self) -> usize {
        if self == PcgMut::Clean {
            return 0;
        }
        PCG_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: PcgMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PcgMut::Clean, _) => Ok(src.to_string()),
        (PcgMut::PcgCellsDropTmp2, REL_SCRIPT) =>
            one(src, "CELLS = ('P_TMP', 'P_TMP2')", "CELLS = ('P_TMP',)"),
        (PcgMut::PcgB1Propagate, REL_SCRIPT) =>
            one(src, "if t in cur and t != B1 and t != r:", "if t in cur and t != r:"),
        (PcgMut::PcgPreservesBroken, REL_SCRIPT) =>
            one(src, "ins[k + 1].op == 'pha'", "ins[k + 1].op == 'pla'"),
        (PcgMut::PcgReadIgnored, REL_SCRIPT) =>
            one(src, "if read and site is not None:", "if read and site is None:"),
        (PcgMut::PcgUnpatchedCaseRemoved, REL_SCRIPT) =>
            one(src, "    case('unpatched PRC_INC_OBJ_A -> PRC_DFLT_FDS P_TMP2 clobber flagged',\n", ""),
        (PcgMut::PcgPatchedCaseRemoved, REL_SCRIPT) =>
            one(src, "    case('patched PRC_INC_OBJ_A (save/restore) is clean', not run(patched))\n", ""),
        (PcgMut::PcgSkip0045Removed, REL_SCRIPT) =>
            one(src,
                "skip_patches=(\n                '0045-A2-1521-pty-inc-preserve-ptmp.patch',)",
                "skip_patches=()"),
        (PcgMut::PcgLivePassWrong, REL_SCRIPT) =>
            one(src, "PASS (no P_TMP/P_TMP2 live across B1_CALL)", "PASS (checked)"),
        (PcgMut::PcgWiringSelfTestRemoved, REL_WIRING) =>
            one(src,
                "out=$(python3 -I -B scripts/check-ptmp-clobber.py --self-test 2>&1); rc=$?\ncase \"$out\" in *\"check-ptmp-clobber: self-test PASS\"*) got=1;; *) got=0;; esac\n[ \"$rc\" = 0 ] && [ \"$got\" = 1 ]; note $? \"check-ptmp-clobber --self-test (rc=$rc)\"\n",
                ""),
        (PcgMut::PcgWiringLiveRemoved, REL_WIRING) =>
            one(src,
                "out=$(python3 -I -B scripts/check-ptmp-clobber.py 2>&1); rc=$?\ncase \"$out\" in *\"check-ptmp-clobber: PASS\"*|*\"check-ptmp-clobber: SKIP\"*) got=1;; *) got=0;; esac\n[ \"$rc\" = 0 ] && [ \"$got\" = 1 ]; note $? \"check-ptmp-clobber live B1_CALL clobbers (rc=$rc)\"\n",
                ""),
        _ => Ok(src.to_string()),
    }
}

// ---- miniature guard analysis over the script's synthetic shapes -----------

const MIN_BASE: &str = "PRC_SET_FDOBJ\n             phx\n             lda   P_TMP2\n             rts\n\nPRC_PTY_SYNC\n             jsr   B1_CALL\n             da    B1_PTY_SYNC\n             rts\n\nB1_CALL\n             pla\n             sta   P_TMP\n             pla\n             sta   P_TMP2\n             rts\n";

const FULL_BASE: &str = "PRC_SET_FDOBJ\n             phx\n             lda   P_TMP2\n             rts\n\nPRC_PTY_SYNC\n             jsr   B1_CALL\n             da    B1_PTY_SYNC\n             rts\n\nB1_CALL\n             pla\n             sta   P_TMP\n             pla\n             sta   P_TMP2\n             rts\n\nPRC_INC_OBJ_A\n             cmp   #FD_DEV_BASE\n             bcs   :done\n             tax\n             inc   OFT_REFCNT,x\n:ptyincd     jsr   PRC_PTY_SYNC\n             plx\n             rts\n:done        rts\n\nPRC_DFLT_FDS\n             stz   P_FD\n:loop        lda   P_FD\n             sta   P_TMP2\n             jsr   PRC_INC_OBJ_A\n             lda   PRC_CHILD_PID\n             sta   P_PID\n             jsr   PRC_SET_FDOBJ\n             inc   P_FD\n             bra   :loop\n";

const CALLER_SHAPE: &str = "PRC_FOO\n             sta   P_TMP2\n             lda   P_TMP2\n             pha\n             jsr   PRC_PTY_SYNC\n             pla\n             sta   P_TMP2\n             lda   P_TMP2\n             rts\n";

const DEAD_SHAPE: &str = "PRC_FOO\n             sta   P_TMP\n             jsr   PRC_PTY_SYNC\n             sta   P_TMP\n             lda   P_TMP\n             rts\n";

const BRANCHY_SHAPE: &str = "PRC_FOO\n             cmp   #1\n             beq   :dup\n             cmp   #2\n             beq   :close\n             rts\n:dup         jsr   PRC_PTY_SYNC\n             bra   :adv\n:close       lda   P_TMP\n             rts\n:adv         clc\n             rts\n";

const MERGED_SHAPE: &str = "PRC_FOO\n             sta   P_TMP\n             jsr   PRC_PTY_SYNC\n             bra   :join\n             nop\n:join        lda   P_TMP\n             rts\n";

#[derive(Clone, Debug)]
struct Insn {
    op: String,
    arg: String,
}

#[derive(Clone, Debug, Default)]
struct Routine {
    ins: Vec<Insn>,
    labels: BTreeMap<String, usize>,
}

const DIRECTIVES: [&str; 13] = ["equ", "ds", "dfb", "da", "dw", "db", "asc", "hex", "org", "dfw", "mxe", "dda", "dend"];
const WRITE_OPS: [&str; 2] = ["sta", "stz"];
const READ_OPS: [&str; 10] = ["lda", "ora", "and", "eor", "adc", "sbc", "cmp", "bit", "inc", "dec"];
const RW_OPS: [&str; 2] = ["inc", "dec"];
const BRANCH_OPS: [&str; 8] = ["beq", "bne", "bcc", "bcs", "bpl", "bmi", "bvc", "bvs"];
const JUMP_OPS: [&str; 2] = ["bra", "jmp"];

fn parse_insn(rest: &str) -> Option<Insn> {
    let rest = rest.trim();
    if rest.is_empty() {
        return None;
    }
    let mut parts = rest.splitn(2, char::is_whitespace);
    let op = parts.next()?.to_lowercase();
    if DIRECTIVES.contains(&op.as_str()) || op.len() != 3 {
        return None;
    }
    Some(Insn { op, arg: parts.next().unwrap_or("").trim().to_string() })
}

fn parse_routines(text: &str) -> BTreeMap<String, Routine> {
    let mut routines: BTreeMap<String, Routine> = BTreeMap::new();
    let mut cur: Option<String> = None;
    for raw in text.lines() {
        let line = raw.split(';').next().unwrap_or("").trim_end();
        if line.trim().is_empty() {
            continue;
        }
        if !line.starts_with(char::is_whitespace) {
            let (label_raw, rest) = match line.split_once(char::is_whitespace) {
                Some((l, r)) => (l, r),
                None => (line, ""),
            };
            let label = label_raw.trim_end_matches(':').to_string();
            if label.starts_with(':') {
                if let Some(name) = &cur {
                    let pos = routines[name].ins.len();
                    routines.get_mut(name).unwrap().labels.insert(label.clone(), pos);
                }
                if let Some(ins) = parse_insn(rest) {
                    if let Some(name) = &cur {
                        routines.get_mut(name).unwrap().ins.push(ins);
                    }
                }
                continue;
            }
            cur = Some(label.clone());
            routines.entry(label).or_default();
            if let Some(ins) = parse_insn(rest) {
                routines.get_mut(&cur.clone().unwrap()).unwrap().ins.push(ins);
            }
            continue;
        }
        if let (Some(ins), Some(name)) = (parse_insn(line), &cur) {
            routines.get_mut(name).unwrap().ins.push(ins);
        }
    }
    routines
}

fn cell_of(arg: &str) -> Option<usize> {
    let a = arg.trim().trim_start_matches('(');
    let ident: String = a.chars().take_while(|c| c.is_ascii_alphanumeric() || *c == '_').collect();
    match ident.as_str() {
        "P_TMP" => Some(0),
        "P_TMP2" => Some(1),
        _ => None,
    }
}

fn call_target(ins: &Insn) -> Option<String> {
    if ins.op == "jsr" || JUMP_OPS.contains(&ins.op.as_str()) {
        let t = ins.arg.split(',').next().unwrap_or("").trim();
        if !t.is_empty() && t.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') && t.chars().next().map(|c| c.is_ascii_alphabetic() || c == '_').unwrap_or(false) {
            return Some(t.to_string());
        }
    }
    None
}

fn reaches_b1(routines: &BTreeMap<String, Routine>, start: &str) -> bool {
    if start == "B1_CALL" {
        return true;
    }
    let mut seen: BTreeSet<String> = BTreeSet::new();
    let mut todo = vec![start.to_string()];
    while let Some(r) = todo.pop() {
        if !seen.insert(r.clone()) {
            continue;
        }
        if r == "B1_CALL" {
            return true;
        }
        if let Some(rout) = routines.get(&r) {
            for ins in &rout.ins {
                if let Some(t) = call_target(ins) {
                    if routines.contains_key(&t) && !seen.contains(&t) {
                        todo.push(t);
                    }
                }
            }
        }
    }
    false
}

fn preserves(routines: &BTreeMap<String, Routine>, name: &str, cell: usize, recognizes: bool) -> bool {
    if !recognizes {
        return false;
    }
    let Some(rout) = routines.get(name) else { return false };
    let ins = &rout.ins;
    for k in 0..ins.len().saturating_sub(1) {
        if ins[k].op == "lda" && cell_of(&ins[k].arg) == Some(cell) && ins[k + 1].op == "pha" {
            for j in (k + 2)..ins.len().saturating_sub(1) {
                if ins[j].op == "pla" && ins[j + 1].op == "sta" && cell_of(&ins[j + 1].arg) == Some(cell) {
                    return true;
                }
            }
        }
    }
    false
}

fn uses_in(routines: &BTreeMap<String, Routine>) -> BTreeMap<String, [bool; 2]> {
    let mut uses: BTreeMap<String, [bool; 2]> = routines.keys().map(|k| (k.clone(), [false, false])).collect();
    for _ in 0..8 {
        let mut changed = false;
        for (name, rout) in routines {
            for cell in 0..2 {
                if uses[name][cell] {
                    continue;
                }
                let mut stored = false;
                for ins in &rout.ins {
                    if !stored {
                        if READ_OPS.contains(&ins.op.as_str()) && cell_of(&ins.arg) == Some(cell) {
                            uses.get_mut(name).unwrap()[cell] = true;
                            changed = true;
                            break;
                        }
                        if let Some(t) = call_target(ins) {
                            if uses.get(&t).map(|u| u[cell]).unwrap_or(false) {
                                uses.get_mut(name).unwrap()[cell] = true;
                                changed = true;
                                break;
                            }
                        }
                    }
                    if WRITE_OPS.contains(&ins.op.as_str()) && cell_of(&ins.arg) == Some(cell) {
                        stored = true;
                    }
                }
            }
        }
        if !changed {
            break;
        }
    }
    uses
}

fn blocks(rout: &Routine) -> Vec<(usize, usize)> {
    let n = rout.ins.len();
    if n == 0 {
        return Vec::new();
    }
    let mut bounds: BTreeSet<usize> = BTreeSet::from([0, n]);
    for p in rout.labels.values() {
        if *p < n {
            bounds.insert(*p);
        }
    }
    for (i, ins) in rout.ins.iter().enumerate() {
        if BRANCH_OPS.contains(&ins.op.as_str()) || JUMP_OPS.contains(&ins.op.as_str()) || ins.op == "rts" || ins.op == "rti" {
            if i + 1 < n {
                bounds.insert(i + 1);
            }
        }
    }
    let pts: Vec<usize> = bounds.into_iter().collect();
    pts.windows(2).map(|w| (w[0], w[1])).collect()
}

fn successors(rout: &Routine, start: usize, end: usize) -> Vec<usize> {
    let last = &rout.ins[end - 1];
    let mut out = Vec::new();
    if JUMP_OPS.contains(&last.op.as_str()) {
        let t = last.arg.split(',').next().unwrap_or("").trim();
        if let Some(p) = rout.labels.get(t) {
            if *p < rout.ins.len() {
                out.push(*p);
            }
        }
        return out;
    }
    if BRANCH_OPS.contains(&last.op.as_str()) {
        let t = last.arg.split(',').next().unwrap_or("").trim();
        if let Some(p) = rout.labels.get(t) {
            if *p < rout.ins.len() {
                out.push(*p);
            }
        }
    } else if last.op == "rts" || last.op == "rti" {
        return out;
    }
    if end < rout.ins.len() {
        out.push(end);
    }
    let _ = start;
    out
}

/// Flagged cells (0=P_TMP, 1=P_TMP2) under the guard's path analysis,
/// restricted to the script-derived cell set and preserves recognition.
fn analyse_shape(text: &str, cells: &[bool; 2], preserves_ok: bool) -> [bool; 2] {
    let routines = parse_routines(text);
    let uses = uses_in(&routines);
    let mut flagged = [false, false];
    for (name, rout) in &routines {
        if name == "B1_CALL" {
            continue;
        }
        let bl = blocks(rout);
        if bl.is_empty() {
            continue;
        }
        type State = [(bool, Option<usize>); 2];
        let mut inp: BTreeMap<usize, Option<State>> = bl.iter().map(|b| (b.0, None)).collect();
        inp.insert(bl[0].0, Some([(false, None), (false, None)]));
        for _ in 0..64 {
            let snapshot: Vec<(usize, usize)> = bl.clone();
            let mut changed = false;
            for (start, end) in snapshot {
                let Some(entry) = inp.get(&start).copied().flatten() else { continue };
                let mut st = entry;
                for i in start..end {
                    let ins = &rout.ins[i];
                    let t = call_target(ins);
                    for cell in 0..2 {
                        if !cells[cell] {
                            continue;
                        }
                        let (written, site) = st[cell];
                        let read = (READ_OPS.contains(&ins.op.as_str()) && cell_of(&ins.arg) == Some(cell))
                            || t.as_ref().map(|x| uses.get(x).map(|u| u[cell]).unwrap_or(false)).unwrap_or(false);
                        if read && site.is_some() {
                            flagged[cell] = true;
                        }
                        let clob = t.as_ref().map(|x| routines.contains_key(x) && reaches_b1(&routines, x)).unwrap_or(false);
                        let pres = t.as_ref().map(|x| preserves(&routines, x, cell, preserves_ok)).unwrap_or(false);
                        if clob && !pres && written && site.is_none() {
                            st[cell].1 = Some(i);
                        }
                        let wrote = (WRITE_OPS.contains(&ins.op.as_str()) || RW_OPS.contains(&ins.op.as_str()))
                            && cell_of(&ins.arg) == Some(cell);
                        if wrote {
                            st[cell] = (true, None);
                        }
                    }
                }
                for s2 in successors(rout, start, end) {
                    if !inp.contains_key(&s2) {
                        continue;
                    }
                    match inp.get(&s2).copied().flatten() {
                        None => {
                            inp.insert(s2, Some(st));
                            changed = true;
                        }
                        Some(cur) => {
                            let mut merged = cur;
                            for cell in 0..2 {
                                merged[cell].0 = cur[cell].0 || st[cell].0;
                                if merged[cell].1.is_none() {
                                    merged[cell].1 = st[cell].1;
                                }
                            }
                            if merged != cur {
                                inp.insert(s2, Some(merged));
                                changed = true;
                            }
                        }
                    }
                }
            }
            if !changed {
                break;
            }
        }
    }
    flagged
}

fn shape_text(shape: u32) -> String {
    match shape {
        0 => FULL_BASE.to_string(),
        1 => FULL_BASE.replace(
            ":ptyincd     jsr   PRC_PTY_SYNC",
            ":ptyincd     lda   P_TMP\n             pha\n             lda   P_TMP2\n             pha\n             jsr   PRC_PTY_SYNC\n             pla\n             sta   P_TMP2\n             pla\n             sta   P_TMP",
        ),
        2 => format!("{}{}", CALLER_SHAPE, MIN_BASE),
        3 => format!("{}{}", DEAD_SHAPE, MIN_BASE),
        4 => format!("{}{}", BRANCHY_SHAPE, MIN_BASE),
        _ => format!("{}{}", MERGED_SHAPE, MIN_BASE),
    }
}

fn script_cells(script: &str) -> [bool; 2] {
    let mut cells = [false, false];
    for line in script.lines() {
        let t = line.trim();
        if let Some(rest) = t.strip_prefix("CELLS = (") {
            if rest.contains("'P_TMP'") || rest.contains("\"P_TMP\"") {
                cells[0] = true;
            }
            if rest.contains("'P_TMP2'") || rest.contains("\"P_TMP2\"") {
                cells[1] = true;
            }
            break;
        }
    }
    cells
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PcgRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

struct PcgBuild {
    script: String,
    wiring: String,
}

fn probe(build: &PcgBuild, inp: &PcgInput) -> bool {
    let s = &build.script;
    match (inp.kind, inp.p0) {
        (1, 0) => s.contains("CELLS = ('P_TMP', 'P_TMP2')"),
        (1, 1) => s.contains("if t in cur and t != B1 and t != r:"),
        (1, 2) => s.contains("ins[k + 1].op == 'pha'"),
        (1, 3) => s.contains("unpatched PRC_INC_OBJ_A -> PRC_DFLT_FDS P_TMP2 clobber flagged"),
        (1, 4) => s.contains("patched PRC_INC_OBJ_A (save/restore) is clean"),
        (1, 5) => s.contains("skip_patches=(") && s.contains("'0045-A2-1521-pty-inc-preserve-ptmp.patch',"),
        (1, _) => s.contains("PASS (no P_TMP/P_TMP2 live across B1_CALL)"),
        (2, 0) => build.wiring.contains("scripts/check-ptmp-clobber.py --self-test"),
        (2, 1) => build.wiring.contains("check-ptmp-clobber: self-test PASS"),
        (2, 2) => build.wiring.contains("check-ptmp-clobber: PASS"),
        (2, 3) => build.wiring.contains("check-ptmp-clobber live B1_CALL clobbers"),
        _ => s.contains("def analyse(routines, verbose=False):"),
    }
}

fn model_line(build: &PcgBuild, inp: &PcgInput) -> String {
    match inp.kind {
        0 => {
            let cells = script_cells(&build.script);
            let preserves_ok = build.script.contains("ins[k + 1].op == 'pha'");
            let flagged = analyse_shape(&shape_text(inp.p0), &cells, preserves_ok);
            format!("0 {}", if flagged[inp.p1 as usize] { 1 } else { 0 })
        }
        _ => format!("{} {}", inp.kind, if probe(build, inp) { 1 } else { 0 }),
    }
}

fn expected_line(inp: &PcgInput) -> String {
    match inp.kind {
        0 => {
            let flagged = matches!((inp.p0, inp.p1), (0, 1) | (5, 0));
            format!("0 {}", if flagged { 1 } else { 0 })
        }
        _ => format!("{} 1", inp.kind),
    }
}

fn build_for(mode: PcgMut) -> Result<&'static PcgBuild, String> {
    static B: [OnceLock<Result<PcgBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: PcgMut) -> Result<PcgBuild, String> {
    let tree = pcg_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    Ok(PcgBuild {
        script: mutated(mode, REL_SCRIPT, &rd(REL_SCRIPT)?)?,
        wiring: mutated(mode, REL_WIRING, &rd(REL_WIRING)?)?,
    })
}

pub fn run_pcg(case: &PcgCase, mode: PcgMut) -> Result<PcgRun, String> {
    if !pins_ok() {
        return Err("ptmp_clobber_guard_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("ptmp_clobber_guard_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("pcg:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.script, &build.wiring) {
        if !ok {
            failures.push(format!("pcg:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PcgRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_pcg_clean(case: &PcgCase, _mutate: bool) -> Result<PcgRun, String> {
    run_pcg(case, PcgMut::Clean)
}

/// One tripwire per `PCG_MUTATIONS` family.
pub fn pcg_witness_case() -> PcgCase {
    PcgCase { inputs: crate::case::pcg_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PcgMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn pcg_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `pcg: mutation <tag> killed=<bool> sig=<kind>`.
pub fn pcg_audit_line(a: &PcgMutantAudit) -> String {
    format!("pcg: mutation {} killed={} sig={}", a.mutant, a.killed, pcg_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn pcg_mutation_audit() -> Vec<PcgMutantAudit> {
    static A: OnceLock<Vec<PcgMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pcg_witness_case();
        let mut v = Vec::new();
        for m in PCG_MUTATIONS {
            let (killed, by) = match run_pcg(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(PcgMutantAudit {
                mutant: m.tag().to_string(),
                family: m.family().to_string(),
                killed,
                killed_by: by,
            });
        }
        v
    }).clone()
}

/// Audit JSON must not use the reserved `a2-ephyra-` /tmp prefix.
pub fn write_audit_json(audit: &[PcgMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = pcg_witness_case();
        assert!(case.in_support());
        let r = run_pcg(&case, PcgMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = pcg_mutation_audit();
        assert_eq!(audit.len(), PCG_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", pcg_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        }
        let families: TestSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PcgCase {
            inputs: vec![
                PcgInput { kind: 0, p0: 5, p1: 1, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                PcgInput { kind: 2, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::pcg_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = pcg_witness_case();
        for cand in crate::case::pcg_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
