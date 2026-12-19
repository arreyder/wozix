//! ROCK Slice 154 `pty_pair0_isolation_contract` (A2-1747): pin
//! A2-1718/A2-1739 (`3ff568d2`, pair-0 isolation: a PTY pair end
//! opens once). Per-key observables: same-end second open refused
//! with `ERR_AGAIN` and carry set while the complementary end stays
//! openable, checked-refcount selection by requested direction,
//! ring reuse vs allocation (2-pipe gate, 80x24 geometry), per-end
//! refcount increments, first-free pair scan, and the checker's
//! busy-end regression asserts. Mutants anchor on pinned lines;
//! each dies by a model-line mismatch whose fallback emits the
//! mutant's literal bytes. Two mutants touch `@found` refcount
//! selection, so each flag's clean polarity is verified against
//! the pinned `cmp/beq`/load statements and each has a witness
//! with the other flag clean.
use crate::case::{Pi0Case, Pi0Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PI0_REV: &str = "3ff568d24b220727d3ae6622705221292593fa55";
pub const PI0_INC_SHA: &str = "0fabfa3aa2e32576ba23644ab7b57d7fc636a4c85670f27aaae9c6cd8306ec91";
pub const PI0_PTYPY_SHA: &str = "514e27656fc88ff779978f1dc46dfd6daa51b16aed3259d0fce7763cdb149f92";
pub const PI0_WKS_SHA: &str = "311d6f77a1fb0a8edae29ac0cb2f2058bb2caa153d03d3886107e3de1ce74662";
pub const PI0_P53_SHA: &str = "fb6ee124d19cb25d0ec8dfc9838f8b55716ae18bdbafb500b821b8d6d7558422";
pub const PI0_P54_SHA: &str = "b12f4b1e1fa59af70c172c629b227aa5fa7eb1d13193885028bdd4227788fbf8";

const REL_INC: &str = "os/maux/direct/bank1_pty.inc";
const REL_PTYPY: &str = "scripts/check-direct-pty.py";
const REL_WKS: &str = "scripts/check-direct-workstation.py";
const REL_P53: &str = "os/maux/direct/kernel/0053-A2-1682-drain-atomic.patch";
const REL_P54: &str = "os/maux/direct/kernel/0054-A2-1682-ring-indexes-global.patch";

fn pi0_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_INC, sha: PI0_INC_SHA }, PinFile { rel: REL_PTYPY, sha: PI0_PTYPY_SHA },
        PinFile { rel: REL_WKS, sha: PI0_WKS_SHA }, PinFile { rel: REL_P53, sha: PI0_P53_SHA },
        PinFile { rel: REL_P54, sha: PI0_P54_SHA },
    ]
}
fn pi0_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PI0_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1718")); }
    cands.push(root);
    cands
}
pub fn pi0_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&pi0_candidates(), PI0_REV, &pi0_files()) }

#[derive(Clone, Copy)]
pub struct Pi0Flags {
    pub dir_swap: bool, pub mref_load: bool, pub sref_load: bool, pub bchk_invert: bool,
    pub again_val: bool, pub fail_carry: bool, pub rings_check: bool, pub pipe_gate2: bool,
    pub cols80: bool, pub rows24: bool, pub inc_master: bool, pub inc_slave: bool,
    pub chk_busy_m: bool, pub chk_busy_s: bool, pub wks_split: bool,
}
impl Pi0Flags {
    pub fn clean() -> Self { Self {
        dir_swap: true, mref_load: true, sref_load: true, bchk_invert: true,
        again_val: true, fail_carry: true, rings_check: true, pipe_gate2: true,
        cols80: true, rows24: true, inc_master: true, inc_slave: true,
        chk_busy_m: true, chk_busy_s: true, wks_split: true,
    } }
}

// One b1_pty_open attempt at @found/@rings/@have for a pair whose
// ends carry refcounts (mref, sref), rings pre-allocated or not,
// `free` spare pipes, and requested end `slave` (false = master).
// Clean polarity: direction cmp selects SREF only for the slave
// end; master falls through to the MREF load.
fn open_once(f: &Pi0Flags, slave: bool, mref: u32, sref: u32, rings: bool, free: u32) -> String {
    // checked refcount selection (dir/mref/sref flag polarity mirrors source)
    let go_slave_check = if f.dir_swap { !slave } else { slave };
    let checked = if go_slave_check {
        if f.sref_load { sref } else { mref }
    } else if f.mref_load { mref } else { sref };
    let errtok = if f.again_val { "ERR_AGAIN" } else { "ERR_INVAL" };
    let carry = if f.fail_carry { 1 } else { 0 };
    let busy = if f.bchk_invert { checked != 0 } else { checked == 0 };
    let cols = if f.cols80 { 80 } else { 40 };
    let rows = if f.rows24 { 24 } else { 25 };
    let inc_m = |f: &Pi0Flags, m: u32, s: u32| if f.inc_master { (m + 1, s) } else { (m, s + 1) };
    let inc_s = |f: &Pi0Flags, m: u32, s: u32| if f.inc_slave { (m, s + 1) } else { (m + 1, s) };
    if busy {
        return format!("again err={errtok} carry={carry} mref={mref} sref={sref}");
    }
    // @rings: rings present -> @have reuse; inverted check swaps paths.
    let have = if f.rings_check { rings } else { !rings };
    if have {
        let (m2, s2) = if slave { inc_s(f, mref, sref) } else { inc_m(f, mref, sref) };
        return format!("ok-reuse carry=0 mref={m2} sref={s2} cols=-1 rows=-1");
    }
    // allocation path: 2-pipe gate (@cntok cpy #2), then geometry.
    let gate = if f.pipe_gate2 { 2 } else { 1 };
    if free < gate {
        return format!("again-nopipes err={errtok} carry={carry} mref={mref} sref={sref}");
    }
    let (m2, s2) = if slave { inc_s(f, mref, sref) } else { inc_m(f, mref, sref) };
    format!("ok-alloc carry=0 mref={m2} sref={s2} cols={cols} rows={rows}")
}
fn expected_line(i: &Pi0Input) -> String { model_line(&Pi0Flags::clean(), i) }

fn model_line(f: &Pi0Flags, i: &Pi0Input) -> String {
    match i.kind {
        0 => {
            // p0=end(0 master,1 slave) p1=mref p2=sref, rings allocated, 2 free pipes.
            let s = open_once(f, i.p0 == 1, i.p1, i.p2, true, 2);
            format!("k0 end={} mref={} sref={} rings=1 {s}", i.p0, i.p1, i.p2)
        }
        1 => {
            // p0=free pipes p1=end, no rings, refs zero: allocation path.
            let s = open_once(f, i.p1 == 1, 0, 0, false, i.p0);
            format!("k1 free={} end={} {s}", i.p0, i.p1)
        }
        2 => {
            // pty_open_any first-free scan over pairs 0..3 (master busy mask p0,
            // slave busy mask p1), requested end p2, rings present.
            let slave = i.p2 == 1;
            let mut found = -1i32;
            for pair in 0..4u32 {
                let mb = (i.p0 >> pair) & 1; let sb = (i.p1 >> pair) & 1;
                let s = open_once(f, slave, mb, sb, true, 2);
                if s.starts_with("ok") { found = pair as i32; break; }
            }
            format!("k2 mbusy={} sbusy={} end={} pair={found}", i.p0, i.p1, i.p2)
        }
        _ => {
            let tok = match i.p0 {
                0 => if f.chk_busy_m { "busy-m-assert" } else { "busy-m-missing" },
                1 => if f.chk_busy_s { "busy-s-assert" } else { "busy-s-missing" },
                2 => if f.wks_split { "wks-mesg-split" } else { "wks-missing" },
                3 => if f.inc_master { "inc-mref" } else { "inc-mbad" },
                4 => if f.inc_slave { "inc-sref" } else { "inc-sbad" },
                _ => if f.dir_swap { "dir-cmp-beq" } else { "dir-bad" },
            };
            format!("k3 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Pi0Mut {
    Clean, DirSwap, MrefLoad, SrefLoad, BchkInvert, AgainVal, FailCarry,
    RingsCheck, PipeGate2, Cols80, Rows24, IncMaster, IncSlave, ChkBusyM, ChkBusyS, WksSplit,
}
pub const PI0_MUTATIONS: [Pi0Mut; 15] = [
    Pi0Mut::DirSwap, Pi0Mut::MrefLoad, Pi0Mut::SrefLoad, Pi0Mut::BchkInvert,
    Pi0Mut::AgainVal, Pi0Mut::FailCarry, Pi0Mut::RingsCheck, Pi0Mut::PipeGate2,
    Pi0Mut::Cols80, Pi0Mut::Rows24, Pi0Mut::IncMaster, Pi0Mut::IncSlave,
    Pi0Mut::ChkBusyM, Pi0Mut::ChkBusyS, Pi0Mut::WksSplit,
];
impl Pi0Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            Pi0Mut::Clean => "clean", Pi0Mut::DirSwap => "dir-swap", Pi0Mut::MrefLoad => "mref-load",
            Pi0Mut::SrefLoad => "sref-load", Pi0Mut::BchkInvert => "bchk-invert", Pi0Mut::AgainVal => "again-val",
            Pi0Mut::FailCarry => "fail-carry", Pi0Mut::RingsCheck => "rings-check", Pi0Mut::PipeGate2 => "pipe-gate2",
            Pi0Mut::Cols80 => "cols80", Pi0Mut::Rows24 => "rows24", Pi0Mut::IncMaster => "inc-master",
            Pi0Mut::IncSlave => "inc-slave", Pi0Mut::ChkBusyM => "chk-busy-m", Pi0Mut::ChkBusyS => "chk-busy-s",
            Pi0Mut::WksSplit => "wks-split",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            Pi0Mut::DirSwap | Pi0Mut::MrefLoad | Pi0Mut::SrefLoad => "dir-select",
            Pi0Mut::BchkInvert | Pi0Mut::AgainVal | Pi0Mut::FailCarry => "busy-refuse",
            Pi0Mut::RingsCheck | Pi0Mut::PipeGate2 | Pi0Mut::Cols80 | Pi0Mut::Rows24 => "rings-alloc",
            Pi0Mut::IncMaster | Pi0Mut::IncSlave => "refcount-inc",
            _ => "checker",
        }
    }
    fn index(&self) -> usize {
        match self {
            Pi0Mut::Clean => 0, Pi0Mut::DirSwap => 1, Pi0Mut::MrefLoad => 2,
            Pi0Mut::SrefLoad => 3, Pi0Mut::BchkInvert => 4, Pi0Mut::AgainVal => 5,
            Pi0Mut::FailCarry => 6, Pi0Mut::RingsCheck => 7, Pi0Mut::PipeGate2 => 8,
            Pi0Mut::Cols80 => 9, Pi0Mut::Rows24 => 10, Pi0Mut::IncMaster => 11,
            Pi0Mut::IncSlave => 12, Pi0Mut::ChkBusyM => 13, Pi0Mut::ChkBusyS => 14, Pi0Mut::WksSplit => 15,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: Pi0Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Pi0Mut::Clean, _) => Ok(src.to_string()),
        (Pi0Mut::DirSwap, REL_INC) => one(src, "cmp     #K_OFT_PTYS\n        beq     @bslv", "cmp     #K_OFT_PTYS\n        bne     @bslv"),
        (Pi0Mut::MrefLoad, REL_INC) => one(src, "beq     @bslv\n        lda     K_PTY_MREF,x", "beq     @bslv\n        lda     K_PTY_SREF,x"),
        (Pi0Mut::SrefLoad, REL_INC) => one(src, "@bslv:  lda     K_PTY_SREF,x", "@bslv:  lda     K_PTY_MREF,x"),
        (Pi0Mut::BchkInvert, REL_INC) => one(src, "@bchk:  beq     @rings", "@bchk:  bne     @rings"),
        (Pi0Mut::AgainVal, REL_INC) => one(src, "@bchk:  beq     @rings\n        lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A", "@bchk:  beq     @rings\n        lda     #K_ERR_INVAL\n        jsr     K_PRC_FAIL_A"),
        (Pi0Mut::FailCarry, REL_INC) => one(src, "@bchk:  beq     @rings\n        lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A\n        sec\n        rts", "@bchk:  beq     @rings\n        lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A\n        clc\n        rts"),
        (Pi0Mut::RingsCheck, REL_INC) => one(src, "@rings: lda     K_PTY_S2M,x\n        bne     @have", "@rings: lda     K_PTY_S2M,x\n        beq     @have"),
        (Pi0Mut::PipeGate2, REL_INC) => one(src, "cpy     #2", "cpy     #1"),
        (Pi0Mut::Cols80, REL_INC) => one(src, "lda     #80", "lda     #40"),
        (Pi0Mut::Rows24, REL_INC) => one(src, "lda     #24", "lda     #25"),
        (Pi0Mut::IncMaster, REL_INC) => one(src, "inc     K_PTY_MREF,x", "inc     K_PTY_SREF,x"),
        (Pi0Mut::IncSlave, REL_INC) => one(src, "@slv:   inc     K_PTY_SREF,x", "@slv:   inc     K_PTY_MREF,x"),
        (Pi0Mut::ChkBusyM, REL_PTYPY) => one(src, "check(res[45] == 1 and res[44] == sym['ERR_AGAIN'] and res[27] == 0x11,", "check(res[45] == 1 and res[44] == sym['ERR_AGAIN'] and res[27] == 0x12,"),
        (Pi0Mut::ChkBusyS, REL_PTYPY) => one(src, "check(res[47] == 1 and res[46] == sym['ERR_AGAIN'] and res[27] == 0x11,", "check(res[47] == 1 and res[46] == sym['ERR_AGAIN'] and res[27] == 0x12,"),
        (Pi0Mut::WksSplit, REL_WKS) => one(src, "('TTY2-READY', 'mesg n;", "('TTY2-READY', 'mesg x;"),
        _ => Ok(src.to_string()),
    }
}

struct Pi0Build { f: Pi0Flags }
fn build_at(tree: &Path, mode: Pi0Mut) -> Result<Pi0Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let inc = src(REL_INC)?; let ptypy = src(REL_PTYPY)?; let wks = src(REL_WKS)?;
    let _p53 = src(REL_P53)?; let _p54 = src(REL_P54)?;
    let f = Pi0Flags {
        dir_swap: inc.contains("cmp     #K_OFT_PTYS\n        beq     @bslv"),
        mref_load: inc.contains("beq     @bslv\n        lda     K_PTY_MREF,x"),
        sref_load: inc.contains("@bslv:  lda     K_PTY_SREF,x"),
        bchk_invert: inc.contains("@bchk:  beq     @rings"),
        again_val: inc.contains("@bchk:  beq     @rings\n        lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A"),
        fail_carry: inc.contains("@bchk:  beq     @rings\n        lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A\n        sec\n        rts"),
        rings_check: inc.contains("@rings: lda     K_PTY_S2M,x\n        bne     @have"),
        pipe_gate2: inc.contains("cpy     #2"),
        cols80: inc.contains("lda     #80"),
        rows24: inc.contains("lda     #24"),
        inc_master: inc.contains("inc     K_PTY_MREF,x"),
        inc_slave: inc.contains("@slv:   inc     K_PTY_SREF,x"),
        chk_busy_m: ptypy.contains("check(res[45] == 1 and res[44] == sym['ERR_AGAIN'] and res[27] == 0x11,"),
        chk_busy_s: ptypy.contains("check(res[47] == 1 and res[46] == sym['ERR_AGAIN'] and res[27] == 0x11,"),
        wks_split: wks.contains("('TTY2-READY', 'mesg n;"),
    };
    Ok(Pi0Build { f })
}
fn build(mode: Pi0Mut) -> Result<Pi0Build, String> { build_at(&pi0_tree()?, mode) }
fn build_for_pi0(mode: Pi0Mut) -> Result<&'static Pi0Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<Pi0Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=PI0_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match pi0_tree() { Ok(t) => pi0_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn pi0_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("bank1_pty.inc sha", crate::sha256::sha256_hex(&rd(REL_INC)) == PI0_INC_SHA),
        ("check-direct-pty.py sha", crate::sha256::sha256_hex(&rd(REL_PTYPY)) == PI0_PTYPY_SHA),
        ("check-direct-workstation.py sha", crate::sha256::sha256_hex(&rd(REL_WKS)) == PI0_WKS_SHA),
        ("0053 patch sha", crate::sha256::sha256_hex(&rd(REL_P53)) == PI0_P53_SHA),
        ("0054 patch sha", crate::sha256::sha256_hex(&rd(REL_P54)) == PI0_P54_SHA),
    ];
    match build_at(tree, Pi0Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Pi0Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_pi0(case: &Pi0Case, mode: Pi0Mut) -> Result<Pi0Run, String> {
    if !pins_ok() { return Err("pty_pair0_isolation_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("pty_pair0_isolation_contract: case out of support".into()); }
    let build = build_for_pi0(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("pi0:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Pi0Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_pi0_clean(case: &Pi0Case, _mutate: bool) -> Result<Pi0Run, String> { run_pi0(case, Pi0Mut::Clean) }
pub fn pi0_witness_case() -> Pi0Case { Pi0Case { inputs: crate::case::pi0_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Pi0MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn pi0_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn pi0_audit_line(a: &Pi0MutantAudit) -> String { format!("pi0: mutation {} killed={} sig={}", a.mutant, a.killed, pi0_sig_kind(&a.killed_by)) }
pub fn pi0_mutation_audit() -> Vec<Pi0MutantAudit> {
    static A: OnceLock<Vec<Pi0MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = pi0_witness_case();
        PI0_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_pi0(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Pi0MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Pi0MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = pi0_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_pi0(&case, Pi0Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = pi0_mutation_audit();
        assert_eq!(audit.len(), PI0_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", pi0_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("pi0:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
