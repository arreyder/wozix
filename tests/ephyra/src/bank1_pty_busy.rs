//! ROCK Slice 141 `bank1_pty_busy_refusal_contract` (A2-1681): pin
//! A2-1651 (`482e4fb2`, MAME-verified Bank-1 PTY busy-refusal fix:
//! `os/maux/direct/bank1_pty.inc` + `scripts/check-direct-pty.py`).
//! Per-key observables (never one OR-combined abort line): master-end
//! refusal keyed on `K_PTY_MREF`, slave-end refusal keyed on
//! `K_PTY_SREF` behind the `K_PTY_DIR == K_OFT_PTYS` dispatch, fresh
//! and master-then-slave sequences succeed, `pty_open_any` first-free
//! walk skips a busy pair 0, and the checker fixture pins. Every
//! mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch, never a struct pin or build error.
use crate::case::{BprCase, BprInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const BPR_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const BPR_INC_SHA: &str = "4a0ce867c660581071019c5a6e0ff48096646dc581baaba424b65ba608489180";
pub const BPR_PY_SHA: &str = "47f576046cc13e4df06e2981c63ae13606c8757bf40f838e092aea7a7430151b";

const REL_INC: &str = "os/maux/direct/bank1_pty.inc";
const REL_PY: &str = "scripts/check-direct-pty.py";

fn bpr_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![PinFile { rel: REL_INC, sha: BPR_INC_SHA }, PinFile { rel: REL_PY, sha: BPR_PY_SHA }]
}
fn bpr_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_BPR_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1651")); }
    cands.push(root);
    cands
}
pub fn bpr_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&bpr_candidates(), BPR_REV, &bpr_files()) }

#[derive(Clone, Copy)]
pub struct BprFlags {
    pub dir_cmp: bool, pub mref_check: bool, pub sref_check: bool,
    pub again_err: bool, pub fail_carry: bool, pub mast_dir: bool,
    pub slv_dir: bool, pub inc_mref: bool, pub inc_sref: bool,
    pub nfile: bool, pub inval_bound: bool, pub scan_found: bool,
    pub pair_store: bool, pub py_addr: bool, pub py_load: bool,
    pub py_pc: bool, pub py_mbusy: bool, pub py_sbusy: bool,
    pub py_bcs_m: bool, pub py_bcs_s: bool,
}
impl BprFlags {
    pub fn clean() -> Self { Self {
        dir_cmp: true, mref_check: true, sref_check: true, again_err: true,
        fail_carry: true, mast_dir: true, slv_dir: true, inc_mref: true,
        inc_sref: true, nfile: true, inval_bound: true, scan_found: true,
        pair_store: true, py_addr: true, py_load: true, py_pc: true,
        py_mbusy: true, py_sbusy: true, py_bcs_m: true, py_bcs_s: true,
    } }
}

fn expected_line(i: &BprInput) -> String { model_line(&BprFlags::clean(), i) }

fn refusal(f: &BprFlags) -> String {
    format!("err={} carry={}", if f.again_err { "AGAIN" } else { "INVAL" }, if f.fail_carry { 1 } else { 0 })
}

fn model_line(f: &BprFlags, i: &BprInput) -> String {
    match i.kind {
        0 => {
            // p0: 0 master fd, 1 slave fd, 2 below PTYM0, 3 at/above PTYS0+4
            let pair = if f.pair_store { i.p1 } else { 0 };
            let (dir, err): (&str, &str) = match i.p0 {
                0 => if f.mast_dir { ("PTYM", "-") } else { ("PTYS", "-") },
                1 => if f.slv_dir { ("PTYS", "-") } else { ("PTYM", "-") },
                2 => ("-", "INVAL"),
                _ => if f.inval_bound { ("-", "INVAL") } else { ("PTYS", "-") },
            };
            format!("k0 scen={} pair={pair} dir={dir} err={err}", i.p0)
        }
        1 => {
            // Master end only: refused iff MREF != 0 (per-key observable).
            let free = if f.mref_check { i.p0 == 0 } else { i.p0 != 0 };
            if free { format!("k1 mref={} out=open alloc=1", i.p0) }
            else { format!("k1 mref={} out=refuse alloc=0 {}", i.p0, refusal(f)) }
        }
        2 => {
            // Slave end only: DIR dispatch selects SREF (per-key observable).
            let use_sref = f.dir_cmp;
            let free = if use_sref { f.sref_check && i.p0 == 0 || !f.sref_check && i.p0 != 0 } else { i.p0 == 0 };
            if free { format!("k2 sref={} out=open alloc=1", i.p0) }
            else { format!("k2 sref={} out=refuse alloc=0 {}", i.p0, refusal(f)) }
        }
        3 => {
            // 0 fresh master, 1 master-then-slave, 2 second master refused,
            // 3 second slave refused, 4 master open while only slave live.
            let (out, mref, sref): (&str, u32, u32) = match i.p0 {
                0 => ("open-m", if f.inc_mref { 1 } else { 0 }, 0),
                1 => ("open-s-after-m", 1, if f.inc_sref { 1 } else { 0 }),
                2 => if f.mref_check { ("refuse-m", 1, 0) } else { ("open-m-dup", 2, 0) },
                3 => if f.dir_cmp && f.sref_check { ("refuse-s", 1, 1) } else { ("open-s-dup", 1, 2) },
                _ => ("open-m-slave-live", if f.inc_mref { 1 } else { 0 }, 1),
            };
            format!("k3 scen={} out={out} mref={mref} sref={sref}", i.p0)
        }
        4 => {
            // pty_open_any first-free walk over pairs 0..3; p0 busy mask for
            // the requested end, p1 slave=1/master=0. Per-key: master walk
            // uses mref_check, slave walk uses dir_cmp+sref_check.
            let mut found = 4u32;
            for pair in 0..4u32 {
                let busy = (i.p0 >> pair) & 1 == 1;
                let allowed = if i.p1 == 1 {
                    if f.dir_cmp && f.sref_check { !busy } else { busy }
                } else if f.mref_check { !busy } else { busy };
                if allowed { found = pair; break; }
            }
            let out = if found == 4 { format!("out=none {})", refusal(f)) } else { format!("out=pair{found}") };
            format!("k4 mask={} slave={} {out}", i.p0, i.p1)
        }
        5 => {
            // OFT first-free scan from slot 1: p0 = first free slot 0..3
            // (slot = p0+1), 4 = none. scan_found picks the first free.
            if i.p0 == 4 {
                format!("k5 scen=none err={}", if f.nfile { "NFILE" } else { "AGAIN" })
            } else if f.scan_found {
                format!("k5 slot={} err=-", i.p0 + 1)
            } else {
                format!("k5 slot={} err=-", i.p0 + 2)
            }
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.py_addr { "addr0d00" } else { "addr0300" },
                1 => if f.py_load { "load0d00" } else { "load0300" },
                2 => if f.py_pc { "pc0d00" } else { "pc0300" },
                3 => if f.py_mbusy { "check44aa" } else { "check4455" },
                4 => if f.py_sbusy { "check46aa" } else { "check4655" },
                5 => if f.py_bcs_m { "bcs-m2busy" } else { "bcc-m2busy" },
                _ => if f.py_bcs_s { "bcs-s2busy" } else { "bcc-s2busy" },
            };
            format!("k6 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum BprMut {
    Clean, DirCmp, MrefCheck, SrefCheck, AgainErr, FailCarry, MastDir,
    SlvDir, IncMref, IncSref, Nfile, InvalBound, ScanFound, PairStore,
    PyAddr, PyLoad, PyPc, PyMbusy, PySbusy, PyBcsM, PyBcsS,
}
pub const BPR_MUTATIONS: [BprMut; 20] = [
    BprMut::DirCmp, BprMut::MrefCheck, BprMut::SrefCheck, BprMut::AgainErr,
    BprMut::FailCarry, BprMut::MastDir, BprMut::SlvDir, BprMut::IncMref,
    BprMut::IncSref, BprMut::Nfile, BprMut::InvalBound, BprMut::ScanFound,
    BprMut::PairStore, BprMut::PyAddr, BprMut::PyLoad, BprMut::PyPc,
    BprMut::PyMbusy, BprMut::PySbusy, BprMut::PyBcsM, BprMut::PyBcsS,
];
impl BprMut {
    pub fn tag(&self) -> &'static str {
        match self {
            BprMut::Clean => "clean", BprMut::DirCmp => "dir-cmp",
            BprMut::MrefCheck => "mref-check", BprMut::SrefCheck => "sref-check",
            BprMut::AgainErr => "again-err", BprMut::FailCarry => "fail-carry",
            BprMut::MastDir => "mast-dir", BprMut::SlvDir => "slv-dir",
            BprMut::IncMref => "inc-mref", BprMut::IncSref => "inc-sref",
            BprMut::Nfile => "nfile", BprMut::InvalBound => "inval-bound",
            BprMut::ScanFound => "scan-found", BprMut::PairStore => "pair-store",
            BprMut::PyAddr => "py-addr", BprMut::PyLoad => "py-load",
            BprMut::PyPc => "py-pc", BprMut::PyMbusy => "py-mbusy-check",
            BprMut::PySbusy => "py-sbusy-check", BprMut::PyBcsM => "py-bcs-m",
            BprMut::PyBcsS => "py-bcs-s",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            BprMut::DirCmp | BprMut::MrefCheck | BprMut::SrefCheck => "busy-keys",
            BprMut::AgainErr | BprMut::FailCarry => "refusal-post",
            BprMut::MastDir | BprMut::SlvDir | BprMut::IncMref | BprMut::IncSref => "open-alloc",
            BprMut::Nfile | BprMut::InvalBound | BprMut::ScanFound | BprMut::PairStore => "fd-scan",
            _ => "checker-fixture",
        }
    }
    fn index(&self) -> usize {
        match self {
            BprMut::Clean => 0, BprMut::DirCmp => 1, BprMut::MrefCheck => 2,
            BprMut::SrefCheck => 3, BprMut::AgainErr => 4, BprMut::FailCarry => 5,
            BprMut::MastDir => 6, BprMut::SlvDir => 7, BprMut::IncMref => 8,
            BprMut::IncSref => 9, BprMut::Nfile => 10, BprMut::InvalBound => 11,
            BprMut::ScanFound => 12, BprMut::PairStore => 13, BprMut::PyAddr => 14,
            BprMut::PyLoad => 15, BprMut::PyPc => 16, BprMut::PyMbusy => 17,
            BprMut::PySbusy => 18, BprMut::PyBcsM => 19, BprMut::PyBcsS => 20,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
const PAIRBUSY: &str = "lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A\n        sec\n        rts\n@pairfree:";
pub fn mutated(mode: BprMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (BprMut::Clean, _) => Ok(src.to_string()),
        (BprMut::DirCmp, REL_INC) => one(src, "cmp     #K_OFT_PTYS\n        beq     @slvbusy", "cmp     #K_OFT_PTYS\n        bne     @slvbusy"),
        (BprMut::MrefCheck, REL_INC) => one(src, "lda     K_PTY_MREF,x\n        beq     @pairfree", "lda     K_PTY_MREF,x\n        bne     @pairfree"),
        (BprMut::SrefCheck, REL_INC) => one(src, "lda     K_PTY_SREF,x\n        beq     @pairfree", "lda     K_PTY_SREF,x\n        bne     @pairfree"),
        (BprMut::AgainErr, REL_INC) => one(src, PAIRBUSY, "lda     #K_ERR_INVAL\n        jsr     K_PRC_FAIL_A\n        sec\n        rts\n@pairfree:"),
        (BprMut::FailCarry, REL_INC) => one(src, "jsr     K_PRC_FAIL_A\n        sec\n        rts\n@pairfree:", "jsr     K_PRC_FAIL_A\n        clc\n        rts\n@pairfree:"),
        (BprMut::MastDir, REL_INC) => one(src, "ldx     #K_OFT_PTYM\n        stx     K_PTY_DIR", "ldx     #K_OFT_PTYS\n        stx     K_PTY_DIR"),
        (BprMut::SlvDir, REL_INC) => one(src, "ldx     #K_OFT_PTYS\n        stx     K_PTY_DIR", "ldx     #K_OFT_PTYM\n        stx     K_PTY_DIR"),
        (BprMut::IncMref, REL_INC) => one(src, "inc     K_PTY_MREF,x", "dec     K_PTY_MREF,x"),
        (BprMut::IncSref, REL_INC) => one(src, "inc     K_PTY_SREF,x", "dec     K_PTY_SREF,x"),
        (BprMut::Nfile, REL_INC) => one(src, "lda     #K_ERR_NFILE", "lda     #K_ERR_AGAIN"),
        (BprMut::InvalBound, REL_INC) => one(src, "cmp     #K_FD_PTYS0+4", "cmp     #K_FD_PTYS0+5"),
        (BprMut::ScanFound, REL_INC) => one(src, "beq     @found", "bne     @found"),
        (BprMut::PairStore, REL_INC) => one(src, "sta     K_PTY_PAIR", "sta     K_PTY_WOFT"),
        (BprMut::PyAddr, REL_PY) => one(src, "MEMORY { M: start=$0D00", "MEMORY { M: start=$0300"),
        (BprMut::PyLoad, REL_PY) => one(src, "'main:0x0D00:' + path('h.bin.code')", "'main:0x0300:' + path('h.bin.code')"),
        (BprMut::PyPc, REL_PY) => one(src, "'--pc', '0x0D00'", "'--pc', '0x0300'"),
        (BprMut::PyMbusy, REL_PY) => one(src, "check(res[44] == 0xAA", "check(res[44] == 0x55"),
        (BprMut::PySbusy, REL_PY) => one(src, "check(res[46] == 0xAA", "check(res[46] == 0x55"),
        (BprMut::PyBcsM, REL_PY) => one(src, "bcs @m2busy", "bcc @m2busy"),
        (BprMut::PyBcsS, REL_PY) => one(src, "bcs @s2busy", "bcc @s2busy"),
        _ => Ok(src.to_string()),
    }
}

struct BprBuild { f: BprFlags }
fn build_at(tree: &Path, mode: BprMut) -> Result<BprBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let inc = src(REL_INC)?; let py = src(REL_PY)?;
    let f = BprFlags {
        dir_cmp: inc.contains("cmp     #K_OFT_PTYS\n        beq     @slvbusy"),
        mref_check: inc.contains("lda     K_PTY_MREF,x\n        beq     @pairfree"),
        sref_check: inc.contains("lda     K_PTY_SREF,x\n        beq     @pairfree"),
        again_err: inc.contains(PAIRBUSY),
        fail_carry: inc.contains("jsr     K_PRC_FAIL_A\n        sec\n        rts\n@pairfree:"),
        mast_dir: inc.contains("ldx     #K_OFT_PTYM\n        stx     K_PTY_DIR"),
        slv_dir: inc.contains("ldx     #K_OFT_PTYS\n        stx     K_PTY_DIR"),
        inc_mref: inc.contains("inc     K_PTY_MREF,x"),
        inc_sref: inc.contains("inc     K_PTY_SREF,x"),
        nfile: inc.contains("lda     #K_ERR_NFILE"),
        inval_bound: inc.contains("cmp     #K_FD_PTYS0+4"),
        scan_found: inc.contains("beq     @found"),
        pair_store: inc.contains("sta     K_PTY_PAIR"),
        py_addr: py.contains("MEMORY { M: start=$0D00"),
        py_load: py.contains("'main:0x0D00:' + path('h.bin.code')"),
        py_pc: py.contains("'--pc', '0x0D00'"),
        py_mbusy: py.contains("check(res[44] == 0xAA"),
        py_sbusy: py.contains("check(res[46] == 0xAA"),
        py_bcs_m: py.contains("bcs @m2busy"),
        py_bcs_s: py.contains("bcs @s2busy"),
    };
    Ok(BprBuild { f })
}
fn build(mode: BprMut) -> Result<BprBuild, String> { build_at(&bpr_tree()?, mode) }
fn build_for_bpr(mode: BprMut) -> Result<&'static BprBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<BprBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=BPR_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match bpr_tree() { Ok(t) => bpr_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn bpr_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("bank1_pty.inc sha", crate::sha256::sha256_hex(&rd(REL_INC)) == BPR_INC_SHA),
        ("check-direct-pty.py sha", crate::sha256::sha256_hex(&rd(REL_PY)) == BPR_PY_SHA),
    ];
    match build_at(tree, BprMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct BprRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_bpr(case: &BprCase, mode: BprMut) -> Result<BprRun, String> {
    if !pins_ok() { return Err("bank1_pty_busy_refusal_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("bank1_pty_busy_refusal_contract: case out of support".into()); }
    let build = build_for_bpr(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("bpr:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(BprRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_bpr_clean(case: &BprCase, _mutate: bool) -> Result<BprRun, String> { run_bpr(case, BprMut::Clean) }
pub fn bpr_witness_case() -> BprCase { BprCase { inputs: crate::case::bpr_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct BprMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn bpr_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn bpr_audit_line(a: &BprMutantAudit) -> String { format!("bpr: mutation {} killed={} sig={}", a.mutant, a.killed, bpr_sig_kind(&a.killed_by)) }
pub fn bpr_mutation_audit() -> Vec<BprMutantAudit> {
    static A: OnceLock<Vec<BprMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = bpr_witness_case();
        BPR_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_bpr(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            BprMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[BprMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = bpr_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_bpr(&case, BprMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = bpr_mutation_audit();
        assert_eq!(audit.len(), BPR_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", bpr_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("bpr:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn master_and_slave_keys_are_independent() {
        let f = BprFlags::clean();
        let m0 = BprInput { kind: 1, p0: 0, p1: 0, p2: 0, p3: 0 };
        let m1 = BprInput { kind: 1, p0: 1, p1: 0, p2: 0, p3: 0 };
        let s0 = BprInput { kind: 2, p0: 0, p1: 0, p2: 0, p3: 0 };
        let s1 = BprInput { kind: 2, p0: 1, p1: 0, p2: 0, p3: 0 };
        assert!(model_line(&f, &m0).contains("out=open"));
        assert!(model_line(&f, &m1).contains("out=refuse"));
        assert!(model_line(&f, &s0).contains("out=open"));
        assert!(model_line(&f, &s1).contains("out=refuse"));
    }
}

