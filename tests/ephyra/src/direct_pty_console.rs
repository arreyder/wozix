//! ROCK Slice 150 `direct_pty_console_busy_contract` (A2-1738): pin
//! direct PTY/console busy fix at `3ff568d2` (bank1_pty.inc shared
//! `@bchk` busy dispatch, kernel patches 0053 atomic drain claim
//! under sei + 0054 global ring indexes, direct-pty/workstation
//! checkers). Per-key observables throughout; every flagged model
//! path is reached by a witness kind. Mutants anchor on pinned
//! lines (patch-of-a-patch lines keep their single leading `+`).
use crate::case::{DpcCase, DpcInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const DPC_REV: &str = "3ff568d24b220727d3ae6622705221292593fa55";
pub const DPC_INC_SHA: &str = "0fabfa3aa2e32576ba23644ab7b57d7fc636a4c85670f27aaae9c6cd8306ec91";
pub const DPC_PTYPY_SHA: &str = "514e27656fc88ff779978f1dc46dfd6daa51b16aed3259d0fce7763cdb149f92";
pub const DPC_WKS_SHA: &str = "311d6f77a1fb0a8edae29ac0cb2f2058bb2caa153d03d3886107e3de1ce74662";
pub const DPC_P53_SHA: &str = "fb6ee124d19cb25d0ec8dfc9838f8b55716ae18bdbafb500b821b8d6d7558422";
pub const DPC_P54_SHA: &str = "b12f4b1e1fa59af70c172c629b227aa5fa7eb1d13193885028bdd4227788fbf8";

const REL_INC: &str = "os/maux/direct/bank1_pty.inc";
const REL_PTYPY: &str = "scripts/check-direct-pty.py";
const REL_WKS: &str = "scripts/check-direct-workstation.py";
const REL_P53: &str = "os/maux/direct/kernel/0053-A2-1682-drain-atomic.patch";
const REL_P54: &str = "os/maux/direct/kernel/0054-A2-1682-ring-indexes-global.patch";

fn dpc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_INC, sha: DPC_INC_SHA }, PinFile { rel: REL_PTYPY, sha: DPC_PTYPY_SHA },
        PinFile { rel: REL_WKS, sha: DPC_WKS_SHA }, PinFile { rel: REL_P53, sha: DPC_P53_SHA },
        PinFile { rel: REL_P54, sha: DPC_P54_SHA },
    ]
}
fn dpc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_DPC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1718")); }
    cands.push(root);
    cands
}
pub fn dpc_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&dpc_candidates(), DPC_REV, &dpc_files()) }

#[derive(Clone, Copy)]
pub struct DpcFlags {
    pub dir_cmp: bool, pub mref_load: bool, pub sref_load: bool,
    pub bchk_beq: bool, pub again_err: bool, pub fail_carry: bool,
    pub mast_dir: bool, pub slv_dir: bool, pub inc_mref: bool,
    pub inc_sref: bool, pub inval_bound: bool, pub pair_store: bool,
    pub scan_found: bool, pub sei_claim: bool, pub claim_sta: bool,
    pub clear_line: bool, pub clear_empty: bool, pub busyplp: bool,
    pub hd_global: bool, pub tl_global: bool, pub inner_hdr: bool,
    pub py_addr: bool, pub py_mbusy: bool, pub wks_tty2: bool,
}
impl DpcFlags {
    pub fn clean() -> Self { Self {
        dir_cmp: true, mref_load: true, sref_load: true,
        bchk_beq: true, again_err: true, fail_carry: true,
        mast_dir: true, slv_dir: true, inc_mref: true,
        inc_sref: true, inval_bound: true, pair_store: true,
        scan_found: true, sei_claim: true, claim_sta: true,
        clear_line: true, clear_empty: true, busyplp: true,
        hd_global: true, tl_global: true, inner_hdr: true,
        py_addr: true, py_mbusy: true, wks_tty2: true,
    } }
}

fn refusal(f: &DpcFlags) -> String {
    format!("err={} carry={}", if f.again_err { "AGAIN" } else { "INVAL" }, if f.fail_carry { 1 } else { 0 })
}
fn expected_line(i: &DpcInput) -> String { model_line(&DpcFlags::clean(), i) }

fn model_line(f: &DpcFlags, i: &DpcInput) -> String {
    match i.kind {
        0 => {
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
            // Master end via shared @bchk: refused iff MREF != 0.
            let free = if f.bchk_beq && f.mref_load { i.p0 == 0 } else { i.p0 != 0 };
            if free { format!("k1 mref={} out=open alloc=1", i.p0) }
            else { format!("k1 mref={} out=refuse alloc=0 {}", i.p0, refusal(f)) }
        }
        2 => {
            // Slave end: DIR dispatch (cmp/beq @bslv) selects SREF load.
            let use_sref = f.dir_cmp && f.sref_load;
            let free = if use_sref { f.bchk_beq && i.p0 == 0 || !f.bchk_beq && i.p0 != 0 } else { i.p0 == 0 };
            if free { format!("k2 sref={} out=open alloc=1", i.p0) }
            else { format!("k2 sref={} out=refuse alloc=0 {}", i.p0, refusal(f)) }
        }
        3 => {
            let (out, mref, sref): (&str, u32, u32) = match i.p0 {
                0 => ("open-m", if f.inc_mref { 1 } else { 0 }, 0),
                1 => ("open-s-after-m", 1, if f.inc_sref { 1 } else { 0 }),
                2 => if f.mref_load && f.bchk_beq { ("refuse-m", 1, 0) } else { ("open-m-dup", 2, 0) },
                3 => if f.dir_cmp && f.sref_load && f.bchk_beq { ("refuse-s", 1, 1) } else { ("open-s-dup", 1, 2) },
                _ => ("open-m-slave-live", if f.inc_mref { 1 } else { 0 }, 1),
            };
            format!("k3 scen={} out={out} mref={mref} sref={sref}", i.p0)
        }
        4 => {
            let mut found = 4u32;
            for pair in 0..4u32 {
                let busy = (i.p0 >> pair) & 1 == 1;
                let allowed = if i.p1 == 1 {
                    if f.dir_cmp && f.sref_load && f.bchk_beq { !busy } else { busy }
                } else if f.mref_load && f.bchk_beq { !busy } else { busy };
                if allowed { found = pair; break; }
            }
            let out = if found == 4 { format!("out=none {})", refusal(f)) } else { format!("out=pair{found}") };
            format!("k4 mask={} slave={} {out}", i.p0, i.p1)
        }
        5 => {
            // Atomic drain claim (0053): scen 0 idle claim, 1 rd_busy,
            // 2 ck_busy (other poll draining), 3 wr_busy, 4 line-pending
            // exit clears, 5 empty-ring exit clears. p1: tick arrives.
            let claimed = f.sei_claim && f.claim_sta && i.p0 == 0;
            let (out, owner): (&str, &str) = match i.p0 {
                0 if claimed => if i.p1 == 1 { ("busyplp-tick", "none") } else { ("claimed", "reader") },
                0 => ("unclaimed", "none"),
                1 | 2 | 3 => if f.busyplp { ("busyplp", "none") } else { ("claimed-wrong", "reader") },
                4 => ("line-pending", if f.clear_line { "cleared" } else { "stuck" }),
                _ => ("empty-ring", if f.clear_empty { "cleared" } else { "stuck" }),
            };
            format!("k5 scen={} tick={} out={out} owner={owner} sei={}", i.p0, i.p1, f.sei_claim as u8)
        }
        _ => {
            // Ring globals (0054) + checker tokens: p0 scen, p1 pushes.
            let hd = if f.hd_global { 1 } else { 0 };
            let tl = if f.tl_global { 1 } else { 0 };
            let tok = match i.p0 {
                0 => if f.hd_global && f.tl_global { "hd-tl-global" } else { "hd-tl-struct" },
                1 => if f.inner_hdr { "inner-hdr" } else { "no-hdr" },
                2 => if f.py_addr { "py-0d00" } else { "py-bad" },
                3 => if f.py_mbusy { "py-mbusy-aa" } else { "py-mbusy-bad" },
                4 => if f.wks_tty2 { "wks-tty2" } else { "wks-missing" },
                _ => if f.scan_found { "scan-found" } else { "scan-broken" },
            };
            format!("k6 scen={} pushes={} hd_global={hd} tl_global={tl} tok={tok}", i.p0, i.p1)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum DpcMut {
    Clean, DirCmp, MrefLoad, SrefLoad, BchkBeq, AgainErr, FailCarry,
    MastDir, SlvDir, IncMref, IncSref, InvalBound, PairStore, ScanFound,
    SeiClaim, ClaimSta, ClearLine, ClearEmpty, Busyplp, HdGlobal,
    TlGlobal, InnerHdr, PyAddr, PyMbusy, WksTty2,
}
pub const DPC_MUTATIONS: [DpcMut; 24] = [
    DpcMut::DirCmp, DpcMut::MrefLoad, DpcMut::SrefLoad, DpcMut::BchkBeq,
    DpcMut::AgainErr, DpcMut::FailCarry, DpcMut::MastDir, DpcMut::SlvDir,
    DpcMut::IncMref, DpcMut::IncSref, DpcMut::InvalBound, DpcMut::PairStore,
    DpcMut::ScanFound, DpcMut::SeiClaim, DpcMut::ClaimSta, DpcMut::ClearLine,
    DpcMut::ClearEmpty, DpcMut::Busyplp, DpcMut::HdGlobal, DpcMut::TlGlobal,
    DpcMut::InnerHdr, DpcMut::PyAddr, DpcMut::PyMbusy, DpcMut::WksTty2,
];
impl DpcMut {
    pub fn tag(&self) -> &'static str {
        match self {
            DpcMut::Clean => "clean", DpcMut::DirCmp => "dir-cmp",
            DpcMut::MrefLoad => "mref-load", DpcMut::SrefLoad => "sref-load",
            DpcMut::BchkBeq => "bchk-beq", DpcMut::AgainErr => "again-err",
            DpcMut::FailCarry => "fail-carry", DpcMut::MastDir => "mast-dir",
            DpcMut::SlvDir => "slv-dir", DpcMut::IncMref => "inc-mref",
            DpcMut::IncSref => "inc-sref", DpcMut::InvalBound => "inval-bound",
            DpcMut::PairStore => "pair-store", DpcMut::ScanFound => "scan-found",
            DpcMut::SeiClaim => "sei-claim", DpcMut::ClaimSta => "claim-sta",
            DpcMut::ClearLine => "clear-line", DpcMut::ClearEmpty => "clear-empty",
            DpcMut::Busyplp => "busyplp", DpcMut::HdGlobal => "hd-global",
            DpcMut::TlGlobal => "tl-global", DpcMut::InnerHdr => "inner-hdr",
            DpcMut::PyAddr => "py-addr", DpcMut::PyMbusy => "py-mbusy",
            DpcMut::WksTty2 => "wks-tty2",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            DpcMut::DirCmp | DpcMut::MrefLoad | DpcMut::SrefLoad | DpcMut::BchkBeq => "busy-keys",
            DpcMut::AgainErr | DpcMut::FailCarry => "refusal-post",
            DpcMut::MastDir | DpcMut::SlvDir | DpcMut::IncMref | DpcMut::IncSref => "open-alloc",
            DpcMut::InvalBound | DpcMut::PairStore | DpcMut::ScanFound => "fd-scan",
            DpcMut::SeiClaim | DpcMut::ClaimSta | DpcMut::ClearLine | DpcMut::ClearEmpty | DpcMut::Busyplp => "drain-claim",
            DpcMut::HdGlobal | DpcMut::TlGlobal | DpcMut::InnerHdr => "ring-globals",
            _ => "checker",
        }
    }
    fn index(&self) -> usize {
        match self {
            DpcMut::Clean => 0, DpcMut::DirCmp => 1, DpcMut::MrefLoad => 2,
            DpcMut::SrefLoad => 3, DpcMut::BchkBeq => 4, DpcMut::AgainErr => 5,
            DpcMut::FailCarry => 6, DpcMut::MastDir => 7, DpcMut::SlvDir => 8,
            DpcMut::IncMref => 9, DpcMut::IncSref => 10, DpcMut::InvalBound => 11,
            DpcMut::PairStore => 12, DpcMut::ScanFound => 13, DpcMut::SeiClaim => 14,
            DpcMut::ClaimSta => 15, DpcMut::ClearLine => 16, DpcMut::ClearEmpty => 17,
            DpcMut::Busyplp => 18, DpcMut::HdGlobal => 19, DpcMut::TlGlobal => 20,
            DpcMut::InnerHdr => 21, DpcMut::PyAddr => 22, DpcMut::PyMbusy => 23,
            DpcMut::WksTty2 => 24,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: DpcMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (DpcMut::Clean, _) => Ok(src.to_string()),
        (DpcMut::DirCmp, REL_INC) => one(src, "cmp     #K_OFT_PTYS\n        beq     @bslv", "cmp     #K_OFT_PTYS\n        bne     @bslv"),
        (DpcMut::MrefLoad, REL_INC) => one(src, "lda     K_PTY_MREF,x\n        bra     @bchk", "lda     K_PTY_SREF,x\n        bra     @bchk"),
        (DpcMut::SrefLoad, REL_INC) => one(src, "@bslv:  lda     K_PTY_SREF,x", "@bslv:  lda     K_PTY_MREF,x"),
        (DpcMut::BchkBeq, REL_INC) => one(src, "@bchk:  beq     @rings", "@bchk:  bne     @rings"),
        (DpcMut::AgainErr, REL_INC) => one(src, "lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A\n        sec\n        rts\n@rings:", "lda     #K_ERR_INVAL\n        jsr     K_PRC_FAIL_A\n        sec\n        rts\n@rings:"),
        (DpcMut::FailCarry, REL_INC) => one(src, "jsr     K_PRC_FAIL_A\n        sec\n        rts\n@rings:", "jsr     K_PRC_FAIL_A\n        clc\n        rts\n@rings:"),
        (DpcMut::MastDir, REL_INC) => one(src, "ldx     #K_OFT_PTYM\n        stx     K_PTY_DIR", "ldx     #K_OFT_PTYS\n        stx     K_PTY_DIR"),
        (DpcMut::SlvDir, REL_INC) => one(src, "ldx     #K_OFT_PTYS\n        stx     K_PTY_DIR", "ldx     #K_OFT_PTYM\n        stx     K_PTY_DIR"),
        (DpcMut::IncMref, REL_INC) => one(src, "inc     K_PTY_MREF,x", "dec     K_PTY_MREF,x"),
        (DpcMut::IncSref, REL_INC) => one(src, "inc     K_PTY_SREF,x", "dec     K_PTY_SREF,x"),
        (DpcMut::InvalBound, REL_INC) => one(src, "cmp     #K_FD_PTYS0+4", "cmp     #K_FD_PTYS0+5"),
        (DpcMut::PairStore, REL_INC) => one(src, "sta     K_PTY_PAIR", "sta     K_PTY_WOFT"),
        (DpcMut::ScanFound, REL_INC) => one(src, "beq     @found", "bne     @found"),
        (DpcMut::SeiClaim, REL_P53) => one(src, "+            php\n+            sei\n+            lda   VC_RD_BUSY", "+            php\n+            cli\n+            lda   VC_RD_BUSY"),
        (DpcMut::ClaimSta, REL_P53) => one(src, "+            lda   #1\n+            sta   VC_CK_BUSY\n+            plp", "+            lda   #0\n+            sta   VC_CK_BUSY\n+            plp"),
        (DpcMut::ClearLine, REL_P53) => one(src, "+            stz   VC_CK_BUSY\n             rts", "             nop\n             rts"),
        (DpcMut::ClearEmpty, REL_P53) => one(src, "+            stz   VC_CK_BUSY\n             jmp   TTY_CRSR_SHOW", "             nop\n             jmp   TTY_CRSR_SHOW"),
        (DpcMut::Busyplp, REL_P53) => one(src, "+:busyplp    plp\n+            rts", "+:busyplp    nop\n+            rts"),
        (DpcMut::HdGlobal, REL_P54) => one(src, "+VC_RAW_HD   ds 1", "+VC_RAW_HD   ds 2"),
        (DpcMut::TlGlobal, REL_P54) => one(src, "+VC_RAW_TL   ds 1", "+VC_RAW_TL   ds 2"),
        (DpcMut::InnerHdr, REL_P54) => one(src, "diff --git a/src/kernel/", "diff --git a/src/kernex/"),
        (DpcMut::PyAddr, REL_PTYPY) => one(src, "MEMORY { M: start=$0300", "MEMORY { M: start=$0D00"),
        (DpcMut::PyMbusy, REL_PTYPY) => one(src, "check(res[45] == 1 and res[44] == sym['ERR_AGAIN']", "check(res[45] == 0 and res[44] == sym['ERR_AGAIN']"),
        (DpcMut::WksTty2, REL_WKS) => one(src, "(PROMPT, '(echo TTY2-RE\"\"ADY; msh -i) </dev/tty2 >/dev/tty2 2>&1 &'),", "(PROMPT, '(echo TTY2-RE\"\"ADY; msh -i) </dev/ttyz >/dev/tty2 2>&1 &'),"),
        _ => Ok(src.to_string()),
    }
}

struct DpcBuild { f: DpcFlags }
fn build_at(tree: &Path, mode: DpcMut) -> Result<DpcBuild, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let inc = src(REL_INC)?; let p53 = src(REL_P53)?; let p54 = src(REL_P54)?;
    let py = src(REL_PTYPY)?; let wks = src(REL_WKS)?;
    let f = DpcFlags {
        dir_cmp: inc.contains("cmp     #K_OFT_PTYS\n        beq     @bslv"),
        mref_load: inc.contains("lda     K_PTY_MREF,x\n        bra     @bchk"),
        sref_load: inc.contains("@bslv:  lda     K_PTY_SREF,x"),
        bchk_beq: inc.contains("@bchk:  beq     @rings"),
        again_err: inc.contains("lda     #K_ERR_AGAIN\n        jsr     K_PRC_FAIL_A\n        sec\n        rts\n@rings:"),
        fail_carry: inc.contains("jsr     K_PRC_FAIL_A\n        sec\n        rts\n@rings:"),
        mast_dir: inc.contains("ldx     #K_OFT_PTYM\n        stx     K_PTY_DIR"),
        slv_dir: inc.contains("ldx     #K_OFT_PTYS\n        stx     K_PTY_DIR"),
        inc_mref: inc.contains("inc     K_PTY_MREF,x"),
        inc_sref: inc.contains("inc     K_PTY_SREF,x"),
        inval_bound: inc.contains("cmp     #K_FD_PTYS0+4"),
        pair_store: inc.contains("sta     K_PTY_PAIR"),
        scan_found: inc.contains("beq     @found"),
        sei_claim: p53.contains("+            php\n+            sei\n+            lda   VC_RD_BUSY"),
        claim_sta: p53.contains("+            lda   #1\n+            sta   VC_CK_BUSY\n+            plp"),
        clear_line: p53.contains("+            stz   VC_CK_BUSY\n             rts"),
        clear_empty: p53.contains("+            stz   VC_CK_BUSY\n             jmp   TTY_CRSR_SHOW"),
        busyplp: p53.contains("+:busyplp    plp\n+            rts"),
        hd_global: p54.contains("+VC_RAW_HD   ds 1"),
        tl_global: p54.contains("+VC_RAW_TL   ds 1"),
        inner_hdr: p54.contains("diff --git a/src/kernel/"),
        py_addr: py.contains("MEMORY { M: start=$0300"),
        py_mbusy: py.contains("check(res[45] == 1 and res[44] == sym['ERR_AGAIN']"),
        wks_tty2: wks.contains("(PROMPT, '(echo TTY2-RE\"\"ADY; msh -i) </dev/tty2 >/dev/tty2 2>&1 &'),"),
    };
    Ok(DpcBuild { f })
}
fn build(mode: DpcMut) -> Result<DpcBuild, String> { build_at(&dpc_tree()?, mode) }
fn build_for_dpc(mode: DpcMut) -> Result<&'static DpcBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<DpcBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=DPC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match dpc_tree() { Ok(t) => dpc_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn dpc_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("bank1_pty.inc sha", crate::sha256::sha256_hex(&rd(REL_INC)) == DPC_INC_SHA),
        ("check-direct-pty.py sha", crate::sha256::sha256_hex(&rd(REL_PTYPY)) == DPC_PTYPY_SHA),
        ("check-direct-workstation.py sha", crate::sha256::sha256_hex(&rd(REL_WKS)) == DPC_WKS_SHA),
        ("0053 patch sha", crate::sha256::sha256_hex(&rd(REL_P53)) == DPC_P53_SHA),
        ("0054 patch sha", crate::sha256::sha256_hex(&rd(REL_P54)) == DPC_P54_SHA),
    ];
    match build_at(tree, DpcMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DpcRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_dpc(case: &DpcCase, mode: DpcMut) -> Result<DpcRun, String> {
    if !pins_ok() { return Err("direct_pty_console_busy_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("direct_pty_console_busy_contract: case out of support".into()); }
    let build = build_for_dpc(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("dpc:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(DpcRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_dpc_clean(case: &DpcCase, _mutate: bool) -> Result<DpcRun, String> { run_dpc(case, DpcMut::Clean) }
pub fn dpc_witness_case() -> DpcCase { DpcCase { inputs: crate::case::dpc_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct DpcMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn dpc_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn dpc_audit_line(a: &DpcMutantAudit) -> String { format!("dpc: mutation {} killed={} sig={}", a.mutant, a.killed, dpc_sig_kind(&a.killed_by)) }
pub fn dpc_mutation_audit() -> Vec<DpcMutantAudit> {
    static A: OnceLock<Vec<DpcMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = dpc_witness_case();
        DPC_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_dpc(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            DpcMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[DpcMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = dpc_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_dpc(&case, DpcMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = dpc_mutation_audit();
        assert_eq!(audit.len(), DPC_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", dpc_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("dpc:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
