//! ROCK Slice 100 `pty_sync_ptmp_contract` (A2-1525): pin the
//! A2-1521 (`8a9948d5`, patch 0045) `P_TMP`/`P_TMP2` preservation fix.
//!
//! `PRC_INC_OBJ_A`'s PTY arm calls `PRC_PTY_SYNC`, a `B1_CALL`
//! trampoline that builds its inline return pointer in
//! `P_TMP`/`P_TMP2`. The fd-copy callers (`PRC_DFLT_FDS` spawn,
//! `FRK_DUP_FDS` fork) hold the child's fd object in `P_TMP2` across
//! `PRC_INC_OBJ_A` and store it afterwards with `PRC_SET_FDOBJ`, so
//! without preservation a process on a PTY slave (the mshwrap relay)
//! spawned children whose fds pointed at garbage and every external
//! command's writes were dropped. Patch 0045 saves both cells
//! (`lda`/`pha`) before the sync and restores them LIFO
//! (`pla`/`sta`) after it, inside the `:ptyincd` arm, leaving the
//! PTY_MREF/PTY_SREF refcount arms untouched.
//!
//! This slice is a text/dispatch model over the pinned 0045 patch
//! (added-lines window extracted verbatim), the hardened
//! `check-crtidle-sim.py` gate (phase A asserts real external
//! output and the on-card redirect, never the typed echo), and the
//! workstation image wiring (`mshwrap.bin` staged as `/bin/msh`).
//! Position probes anchor on the controlling statements
//! (`jsr PRC_PTY_SYNC`, the `pla`/`sta` restore pairs), not on
//! declarations — the A2-1520 probe-anchor rule. Ten faithful
//! mutants must all be killed with a structured audit
//! (`psp: mutation <tag> killed=<bool> sig=<kind>` + JSON).

use crate::case::{PspCase, PspInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PSP_REV: &str = "8a9948d5aee6f49ed456d37ac4591480a417caae";

pub const PSP_PATCH_SHA: &str = "46a1038f5a5be571f0c255a081c202415bd5400594b8726e012b9720c69bec88";
pub const PSP_SIM_SHA: &str = "5b5b32c3369604f326aaa90e0c3871e4d0ded8849b75f48caa997dc8a87fe898";
pub const PSP_BUILD_SHA: &str = "a611ecdb3a8f1cc9b63c7df9d74e2fc12c720e3a1170bc1e71d54fd0b24477ab";

const REL_PATCH: &str = "os/maux/direct/kernel/0045-A2-1521-pty-inc-preserve-ptmp.patch";
const REL_SIM: &str = "scripts/check-crtidle-sim.py";
const REL_BUILD: &str = "scripts/build-direct-workstation-image.sh";

fn psp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_PATCH, sha: PSP_PATCH_SHA },
        PinFile { rel: REL_SIM, sha: PSP_SIM_SHA },
        PinFile { rel: REL_BUILD, sha: PSP_BUILD_SHA },
    ]
}

fn psp_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_PTY_SYNC_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1521"));
    }
    cands.push(root);
    cands
}

/// Resolve the pinned A2-1521 tree (env, sibling, root, git objects).
pub fn psp_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&psp_candidates(), PSP_REV, &psp_files())
}

fn text_pins(patch: &str, sim: &str, build: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("patch subject", patch.contains("PRC_INC_OBJ_A preserves P_TMP/P_TMP2 across PTY_SYNC")),
        ("patch save tmp", patch.contains("+:ptyincd    lda   P_TMP")),
        ("patch save tmp2", patch.contains("+            lda   P_TMP2")),
        ("patch sync call", patch.contains("+            jsr   PRC_PTY_SYNC")),
        ("patch restore tmp2", patch.contains("+            sta   P_TMP2")),
        ("patch restore tmp", patch.contains("+            sta   P_TMP\n")),
        ("patch deleted unpreserved sync", patch.contains("-:ptyincd    jsr   PRC_PTY_SYNC")),
        ("patch mref arm", patch.contains("inc   PTY_MREF,x")),
        ("patch sref arm", patch.contains(":ptyincs    inc   PTY_SREF,x")),
        ("patch 1521 note", patch.contains("A2-1521: B1_CALL (PRC_PTY_SYNC)")),
        ("sim src mark", sim.contains("SRC_MARK = 'CRTSRC-1414'")),
        ("sim asserts listing", sim.contains("has(text, 'motd', screen)")),
        ("sim asserts listing entry", sim.contains("has(text, 'doas.conf', screen)")),
        ("sim on-card redirect", sim.contains("assert SRC_MARK in out")),
        ("sim never echo only", sim.contains("never just the typed-input echo")),
        ("build wires mshwrap as msh", build.contains("cp \"build/bin/maux-llvm/mshwrap.bin\" \"$W/tools/msh\"")),
        ("build stages msh.real", build.contains("cp \"build/bin/maux-llvm/msh.bin\" \"$W/tools/msh.real\"")),
        ("build 1521 note", build.contains("A2-1521: re-wired after the kernel PTY slave-inherit fix.")),
    ]
}

pub fn psp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("0045 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == PSP_PATCH_SHA),
        ("check-crtidle-sim.py sha", crate::sha256::sha256_hex(&rd(REL_SIM)) == PSP_SIM_SHA),
        ("build-direct-workstation-image.sh sha", crate::sha256::sha256_hex(&rd(REL_BUILD)) == PSP_BUILD_SHA),
    ];
    v.extend(text_pins(&txt(REL_PATCH), &txt(REL_SIM), &txt(REL_BUILD)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match psp_tree() {
        Ok(t) => psp_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PspMut {
    Clean,
    PspNoSaveTmp,
    PspNoSaveTmp2,
    PspRestoreSwap,
    PspNoRestoreTmp2,
    PspSyncRemoved,
    PspRefSwap,
    PspSaveAfterSync,
    PspHarnessEchoOnly,
    PspNoCardCheck,
    PspWiringUnwired,
}

pub const PSP_MUTATIONS: [PspMut; 10] = [
    PspMut::PspNoSaveTmp,
    PspMut::PspNoSaveTmp2,
    PspMut::PspRestoreSwap,
    PspMut::PspNoRestoreTmp2,
    PspMut::PspSyncRemoved,
    PspMut::PspRefSwap,
    PspMut::PspSaveAfterSync,
    PspMut::PspHarnessEchoOnly,
    PspMut::PspNoCardCheck,
    PspMut::PspWiringUnwired,
];

impl PspMut {
    pub fn tag(self) -> &'static str {
        match self {
            PspMut::Clean => "clean",
            PspMut::PspNoSaveTmp => "PspNoSaveTmp",
            PspMut::PspNoSaveTmp2 => "PspNoSaveTmp2",
            PspMut::PspRestoreSwap => "PspRestoreSwap",
            PspMut::PspNoRestoreTmp2 => "PspNoRestoreTmp2",
            PspMut::PspSyncRemoved => "PspSyncRemoved",
            PspMut::PspRefSwap => "PspRefSwap",
            PspMut::PspSaveAfterSync => "PspSaveAfterSync",
            PspMut::PspHarnessEchoOnly => "PspHarnessEchoOnly",
            PspMut::PspNoCardCheck => "PspNoCardCheck",
            PspMut::PspWiringUnwired => "PspWiringUnwired",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PspMut::Clean => "clean",
            PspMut::PspNoSaveTmp | PspMut::PspNoSaveTmp2 | PspMut::PspSaveAfterSync => "save",
            PspMut::PspRestoreSwap | PspMut::PspNoRestoreTmp2 => "restore_lifo",
            PspMut::PspSyncRemoved | PspMut::PspRefSwap => "pty_arm",
            PspMut::PspHarnessEchoOnly | PspMut::PspNoCardCheck => "harness",
            PspMut::PspWiringUnwired => "wiring",
        }
    }
    fn index(self) -> usize {
        if self == PspMut::Clean {
            return 0;
        }
        PSP_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

const ADDED_BLOCK: &str = "+:ptyincd    lda   P_TMP               ;A2-1521: B1_CALL (PRC_PTY_SYNC)\n+            pha                           ;owns P_TMP/P_TMP2, and the\n+            lda   P_TMP2                  ;fd-copy callers hold the\n+            pha                           ;child's object there.\n+            jsr   PRC_PTY_SYNC\n+            pla\n+            sta   P_TMP2\n+            pla\n+            sta   P_TMP\n";

fn mutated(mode: PspMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PspMut::Clean, _) => Ok(src.to_string()),
        (PspMut::PspNoSaveTmp, REL_PATCH) =>
            one(src,
                "+:ptyincd    lda   P_TMP               ;A2-1521: B1_CALL (PRC_PTY_SYNC)\n+            pha                           ;owns P_TMP/P_TMP2, and the\n",
                "+:ptyincd    lda   P_TMP2                  ;fd-copy callers hold the\n"),
        (PspMut::PspNoSaveTmp2, REL_PATCH) =>
            one(src,
                "+            lda   P_TMP2                  ;fd-copy callers hold the\n+            pha                           ;child's object there.\n",
                ""),
        (PspMut::PspRestoreSwap, REL_PATCH) =>
            one(src,
                "+            pla\n+            sta   P_TMP2\n+            pla\n+            sta   P_TMP\n",
                "+            pla\n+            sta   P_TMP\n+            pla\n+            sta   P_TMP2\n"),
        (PspMut::PspNoRestoreTmp2, REL_PATCH) =>
            one(src,
                "+            pla\n+            sta   P_TMP2\n+            pla\n+            sta   P_TMP\n",
                "+            pla\n+            sta   P_TMP\n"),
        (PspMut::PspSyncRemoved, REL_PATCH) =>
            one(src, "+            jsr   PRC_PTY_SYNC\n", "+            nop\n"),
        (PspMut::PspRefSwap, REL_PATCH) => {
            // Order matters for uniqueness: first the bare master-arm inc
            // (anchored by its bra), then the labelled slave-arm inc.
            let s = one(src, "inc   PTY_MREF,x\n             bra   :ptyincd", "inc   PTY_SREF,x\n             bra   :ptyincd")?;
            one(&s, ":ptyincs    inc   PTY_SREF,x", ":ptyincs    inc   PTY_MREF,x")
        }
        (PspMut::PspSaveAfterSync, REL_PATCH) =>
            one(src, ADDED_BLOCK,
                "+:ptyincd    jsr   PRC_PTY_SYNC\n+            lda   P_TMP               ;A2-1521: B1_CALL (PRC_PTY_SYNC)\n+            pha                           ;owns P_TMP/P_TMP2, and the\n+            lda   P_TMP2                  ;fd-copy callers hold the\n+            pha                           ;child's object there.\n+            pla\n+            sta   P_TMP2\n+            pla\n+            sta   P_TMP\n"),
        (PspMut::PspHarnessEchoOnly, REL_SIM) => {
            if !src.contains("has(text, 'motd', screen)\n") {
                return Err("sim motd anchor missing".into());
            }
            Ok(src.replace("has(text, 'motd', screen)\n", ""))
        }
        (PspMut::PspNoCardCheck, REL_SIM) =>
            one(src, "assert SRC_MARK in out, ('/etc/crt.out on the card', out, screen[-6:])\n", ""),
        (PspMut::PspWiringUnwired, REL_BUILD) =>
            one(src,
                "cp \"build/bin/maux-llvm/mshwrap.bin\" \"$W/tools/msh\"",
                "cp \"build/bin/maux-llvm/mshwrap.bin\" \"$W/tools/mshwrap\""),
        _ => Ok(src.to_string()),
    }
}

// ---- probe model -------------------------------------------------------------

/// The patch's added-lines window for the `:ptyincd` arm: consecutive
/// `+` lines starting at the `+:ptyincd` label, `+` stripped.
fn added_block(patch: &str) -> String {
    let mut out = String::new();
    let mut started = false;
    for line in patch.lines() {
        if !started && line.starts_with("+:ptyincd") {
            started = true;
        }
        if started {
            match line.strip_prefix('+') {
                Some(rest) => {
                    out.push_str(rest);
                    out.push('\n');
                }
                None => break,
            }
        }
    }
    out
}

/// First position of `needle` not immediately followed by an ascii digit
/// (so `P_TMP` does not match inside `P_TMP2`).
fn pos_word(text: &str, needle: &str) -> Option<usize> {
    let mut from = 0;
    while let Some(rel) = text[from..].find(needle) {
        let i = from + rel;
        let after = text[i + needle.len()..].chars().next();
        if !matches!(after, Some(c) if c.is_ascii_digit()) {
            return Some(i);
        }
        from = i + 1;
    }
    None
}

fn nth_pos(text: &str, needle: &str, n: usize) -> Option<usize> {
    let mut from = 0;
    let mut seen = 0usize;
    while let Some(rel) = text[from..].find(needle) {
        let i = from + rel;
        if seen == n {
            return Some(i);
        }
        seen += 1;
        from = i + 1;
    }
    None
}

struct PspBuild {
    patch: String,
    added: String,
    sim: String,
    build_sh: String,
}

impl PspBuild {
    fn save_tmp_before_sync(&self) -> bool {
        matches!((pos_word(&self.added, "lda   P_TMP"), self.added.find("jsr   PRC_PTY_SYNC")), (Some(a), Some(b)) if a < b)
    }
    fn save_order(&self) -> bool {
        matches!(
            (pos_word(&self.added, "lda   P_TMP"), pos_word(&self.added, "lda   P_TMP2"), self.added.find("jsr   PRC_PTY_SYNC")),
            (Some(a), Some(b), Some(c)) if a < b && b < c
        )
    }
    fn lifo(&self) -> bool {
        let jsr = self.added.find("jsr   PRC_PTY_SYNC");
        let pla0 = nth_pos(&self.added, "pla", 0);
        let sta2 = pos_word(&self.added, "sta   P_TMP2");
        let pla1 = nth_pos(&self.added, "pla", 1);
        let sta1 = pos_word(&self.added, "sta   P_TMP");
        matches!((jsr, pla0, sta2, pla1, sta1), (Some(a), Some(b), Some(c), Some(d), Some(e)) if a < b && b < c && c < d && d < e)
    }
    fn arm_direction(&self) -> bool {
        let mref = self.patch.find("inc   PTY_MREF,x");
        let slabel = self.patch.find(":ptyincs");
        let sref = self.patch.find("inc   PTY_SREF,x");
        matches!((mref, slabel, sref), (Some(a), Some(b), Some(c)) if a < b && b < c)
    }
    fn mref_before_slabel(&self) -> bool {
        matches!((self.patch.find("inc   PTY_MREF,x"), self.patch.find(":ptyincs")), (Some(a), Some(b)) if a < b)
    }
    fn sref_after_slabel(&self) -> bool {
        matches!((self.patch.find(":ptyincs"), self.patch.find("inc   PTY_SREF,x")), (Some(a), Some(b)) if a < b)
    }
    fn preserved(&self) -> bool {
        self.save_tmp_before_sync() && pos_word(&self.added, "lda   P_TMP2").is_some() && self.lifo()
    }
    fn sync_called(&self) -> bool {
        self.added.contains("jsr   PRC_PTY_SYNC")
    }
}

fn probe(build: &PspBuild, inp: &PspInput) -> bool {
    match (inp.kind, inp.p0) {
        (0, 0) => build.save_tmp_before_sync(),
        (0, 1) => build.save_order(),
        (0, 2) => build.lifo(),
        (0, 3) => build.arm_direction(),
        (0, 4) => build.sync_called(),
        (0, _) => matches!((build.added.find(":ptyincd"), build.added.find("jsr   PRC_PTY_SYNC")), (Some(a), Some(b)) if a < b),
        (1, _) => unreachable!(),
        (2, 0) => build.sim.contains("has(text, 'motd', screen)") && build.sim.contains("ls /etc"),
        (2, 1) => build.sim.contains("assert SRC_MARK in out"),
        (2, 2) => build.sim.contains("never just the typed-input echo"),
        (2, 3) => build.build_sh.contains("cp \"build/bin/maux-llvm/mshwrap.bin\" \"$W/tools/msh\"")
            && build.build_sh.contains("cp \"build/bin/maux-llvm/msh.bin\" \"$W/tools/msh.real\""),
        _ => build.patch.contains("PRC_INC_OBJ_A preserves P_TMP/P_TMP2 across PTY_SYNC"),
    }
}

fn model_line(build: &PspBuild, inp: &PspInput) -> String {
    match inp.kind {
        0 | 2 => format!("{} {}", inp.kind, if probe(build, inp) { 1 } else { 0 }),
        _ => {
            let sync = if build.sync_called() { 1 } else { 0 };
            let preserved = if build.preserved() { 1 } else { 0 };
            match inp.p0 {
                0 => format!("1 {} {} {} 0 {}", sync, preserved, if build.mref_before_slabel() { 1 } else { 0 }, preserved),
                1 => format!("1 {} {} 0 {} {}", sync, preserved, if build.sref_after_slabel() { 1 } else { 0 }, preserved),
                _ => "1 0 1 0 0 1".to_string(),
            }
        }
    }
}

fn expected_line(inp: &PspInput) -> String {
    match inp.kind {
        1 => ["1 1 1 1 0 1", "1 1 1 0 1 1", "1 0 1 0 0 1"][inp.p0 as usize].to_string(),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- the run ---------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PspRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

fn build_for(mode: PspMut) -> Result<&'static PspBuild, String> {
    static B: [OnceLock<Result<PspBuild, String>>; 11] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: PspMut) -> Result<PspBuild, String> {
    let tree = psp_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let patch = mutated(mode, REL_PATCH, &rd(REL_PATCH)?)?;
    let added = added_block(&patch);
    Ok(PspBuild {
        added,
        patch,
        sim: mutated(mode, REL_SIM, &rd(REL_SIM)?)?,
        build_sh: mutated(mode, REL_BUILD, &rd(REL_BUILD)?)?,
    })
}

pub fn run_psp(case: &PspCase, mode: PspMut) -> Result<PspRun, String> {
    if !pins_ok() {
        return Err("pty_sync_ptmp_contract: source pins do not hold".into());
    }
    if !case.in_support() {
        return Err("pty_sync_ptmp_contract: case out of support".into());
    }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let exp: Vec<String> = case.inputs.iter().map(expected_line).collect();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, (e, g)) in exp.iter().zip(got.iter()).enumerate() {
        if e != g {
            failures.push(format!("psp:line{i}:exp={e}:got={g}"));
        }
    }
    for (name, ok) in text_pins(&build.patch, &build.sim, &build.build_sh) {
        if !ok {
            failures.push(format!("psp:struct:{name}"));
        }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PspRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

pub fn run_psp_clean(case: &PspCase, _mutate: bool) -> Result<PspRun, String> {
    run_psp(case, PspMut::Clean)
}

/// One tripwire per `PSP_MUTATIONS` family.
pub fn psp_witness_case() -> PspCase {
    PspCase { inputs: crate::case::psp_witness_inputs() }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PspMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}

fn psp_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" {
        "survived".to_string()
    } else if killed_by.starts_with("build-error:") {
        "build-error".to_string()
    } else {
        killed_by.split(':').nth(1).unwrap_or("fail").to_string()
    }
}

/// One structured audit line: `psp: mutation <tag> killed=<bool> sig=<kind>`.
pub fn psp_audit_line(a: &PspMutantAudit) -> String {
    format!("psp: mutation {} killed={} sig={}", a.mutant, a.killed, psp_sig_kind(&a.killed_by))
}

/// Per-mutant audit over the witness case; 100% killed is the contract.
pub fn psp_mutation_audit() -> Vec<PspMutantAudit> {
    static A: OnceLock<Vec<PspMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = psp_witness_case();
        let mut v = Vec::new();
        for m in PSP_MUTATIONS {
            let (killed, by) = match run_psp(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            v.push(PspMutantAudit {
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
pub fn write_audit_json(audit: &[PspMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = psp_witness_case();
        assert!(case.in_support());
        let r = run_psp(&case, PspMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_all_killed_with_audit() {
        let audit = psp_mutation_audit();
        assert_eq!(audit.len(), PSP_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", psp_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }

    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = PspCase {
            inputs: vec![
                PspInput { kind: 0, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
                PspInput { kind: 1, p0: 2, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            ],
        };
        let cands = crate::case::psp_shrink_candidates(&small);
        assert!(!cands.is_empty());
        assert!(cands.len() <= 16, "{} candidates", cands.len());
        let big = psp_witness_case();
        for cand in crate::case::psp_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
            assert!(cand.in_support(), "out of support: {cand:?}");
        }
    }
}
