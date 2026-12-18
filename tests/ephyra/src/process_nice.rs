//! ROCK Slice 131 `process_nice_contract` (A2-1628): pin A2-1619
//! (`3f569442`, `feat/a2-1619-process-nice`).  Deterministic,
//! HOST/model-only coverage of the process-priority stack:
//!
//! * kernel `K_NICE` (a flat signed byte a pid) and the nice-weighted
//!   quantum `SCH_QSET`: `QUANTUM_TICKS - (nice >> 2)` (arithmetic),
//!   floored at one tick (`-20 -> 9`, `-10 -> 7`, `0..3 -> 4`,
//!   `10 -> 2`, `19 -> 1`), re-selected on every dispatch and on the
//!   switch back to the kept pid;
//! * the LC Bank-1 `B1_NICE` island (`$D02A`): `SYS_CRED` ops 7/8, the
//!   `-20..+19` clamp, root-any vs own-uid-and-only-up (`ERR_PERM`),
//!   `ERR_INVAL` past `PCB_COUNT` and for any other op;
//! * `PRC_CRED_INH` copying the parent's nice across spawn/fork;
//! * the userland side: `sdk/maux/common/prio.c` (ops 7/8, the clamp,
//!   the sign-extended read with the `0x100` error bit, `PRIO_PROCESS`
//!   only), `nice_core.h`'s argument grammar (default +10, `-N`/`--N`,
//!   `--`, the `±40` parse bound, `renice -n`/`-p`, pids `1..47`);
//! * the reporting wiring: `ps`'s `PRNICE` NI column and `top`'s `ni`
//!   fetch/column.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=pnc:line*`), never by a struct
//! pin or a build error.

use crate::case::{NicInput, NicCase};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const PNC_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const PNC_NICE_CORE_SHA: &str = "92105d20971861221e540a09b781d9696966b43a0cf416f1062a5bc23cfe12c2";
pub const PNC_NICE_SHA: &str = "19bbfc7d6305749bc1b414c31c40b23fe8289de697e0bff424ac1337d89f13be";
pub const PNC_RENICE_SHA: &str = "cbeabccd3739a69e2d179a7819bab141093cbd448b40ab1ecdaadfe52e11a0c2";
pub const PNC_PRIO_SHA: &str = "1b0579258d15bc1a2a6b89dd046d8565ab52b847855fbd914f79a2081d059dad";
pub const PNC_RESOURCE_SHA: &str = "98ff3035b4e5bd1ec579a778ff3e994fc29e40b4d5737468b924c1b1fddca862";
pub const PNC_MAUX_H_SHA: &str = "6fd6b5a7e94c3c1d19a6cf30589ab21b807e2aee1f99ec63c97ae3773c3ca07d";
pub const PNC_BANK1_SHA: &str = "8785c4382412c763c9657e2690f6e9c929d6f0747127d5db0933cba8eb2044fd";
pub const PNC_K0046_SHA: &str = "f7f746ea769b9ed06487f983ddc4f769855e3a98fbe09717d69d9a7ef83d31c7";
pub const PNC_PS0034_SHA: &str = "3e79850c18e4f74691453f96d0f86a0385bd4e97153957b1cfc34cb58e8b933f";
pub const PNC_TOP_SHA: &str = "1ab990c61dd06d8869c1c732cd4ff39dd862ca8298a521dcaa6c8c61148a623f";

const REL_NICE_CORE: &str = "apps/maux/nice_core.h";
const REL_NICE: &str = "apps/maux/nice.c";
const REL_RENICE: &str = "apps/maux/renice.c";
const REL_PRIO: &str = "sdk/maux/common/prio.c";
const REL_RESOURCE: &str = "sdk/maux/include/sys/resource.h";
const REL_MAUX_H: &str = "sdk/maux/include/maux.h";
const REL_BANK1: &str = "os/maux/direct/bank1_nice.inc";
const REL_K0046: &str = "os/maux/direct/kernel/0046-A2-1619-process-nice.patch";
const REL_PS0034: &str = "third_party/patches/maux/0034-A2-1619-ps-ni-column.patch";
const REL_TOP: &str = "apps/maux/top.c";

fn pnc_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_NICE_CORE, sha: PNC_NICE_CORE_SHA },
        PinFile { rel: REL_NICE, sha: PNC_NICE_SHA },
        PinFile { rel: REL_RENICE, sha: PNC_RENICE_SHA },
        PinFile { rel: REL_PRIO, sha: PNC_PRIO_SHA },
        PinFile { rel: REL_RESOURCE, sha: PNC_RESOURCE_SHA },
        PinFile { rel: REL_MAUX_H, sha: PNC_MAUX_H_SHA },
        PinFile { rel: REL_BANK1, sha: PNC_BANK1_SHA },
        PinFile { rel: REL_K0046, sha: PNC_K0046_SHA },
        PinFile { rel: REL_PS0034, sha: PNC_PS0034_SHA },
        PinFile { rel: REL_TOP, sha: PNC_TOP_SHA },
    ]
}
fn pnc_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_PNC_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1619")); }
    cands.push(root);
    cands
}
/// Resolve the pinned A2-1619 tree (env override, sibling `a2-1619`,
/// this worktree, else strict git-object materialization at `PNC_REV`).
pub fn pnc_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&pnc_candidates(), PNC_REV, &pnc_files())
}

/// A2-1619 kernel patches are diffs of the production maux tree (patches
/// of patches): collect the added lines of one inner file, stripping
/// exactly one leading `+` (never recursively) and asserting the inner
/// `diff --git` header first, so a wrong-layer window fails loudly.
fn patch_added(patch: &str, inner: &str) -> Result<String, String> {
    let header = format!("diff --git a/{inner} b/{inner}");
    let start = patch.find(&header).ok_or_else(|| format!("no inner diff header for {inner}"))?;
    let body = &patch[start + header.len()..];
    let end = body.find("\ndiff --git ").unwrap_or(body.len());
    let mut out = String::new();
    for line in body[..end].lines() {
        if let Some(rest) = line.strip_prefix('+') {
            if rest.starts_with("++") { continue; }
            out.push_str(rest);
            out.push('\n');
        }
    }
    Ok(out)
}

/// Rebuild a staged patch with the added lines of at most one inner file
/// edited by `f(inner_path, added_body)`.  Only `+` lines change; the
/// byte-containment check makes a mis-scoped edit fail loudly.
fn patch_replace(patch: &str, f: impl Fn(&str, &str) -> Result<String, String>) -> Result<String, String> {
    let lines: Vec<&str> = patch.split_inclusive('\n').collect();
    let mut out = String::new();
    let mut i = 0;
    while i < lines.len() {
        let line = lines[i];
        if let Some(rest) = line.strip_prefix("diff --git ") {
            let mut j = i + 1;
            while j < lines.len() && !lines[j].starts_with("diff --git ") { j += 1; }
            let inner = rest.split_whitespace().next().unwrap_or("").trim_start_matches("a/").to_string();
            let mut added = String::new();
            for l in &lines[i + 1..j] {
                if let Some(r) = l.strip_prefix('+') {
                    if !r.starts_with("++") { added.push_str(r); }
                }
            }
            let edited = f(&inner, &added)?;
            let edited_lines: Vec<&str> = edited.split_inclusive('\n').collect();
            let added_count = lines[i + 1..j].iter()
                .filter(|l| l.strip_prefix('+').map(|r| !r.starts_with("++")).unwrap_or(false))
                .count();
            if edited_lines.len() != added_count {
                return Err(format!(
                    "edit changed the added-line count of {inner} ({} -> {})",
                    added_count,
                    edited_lines.len()
                ));
            }
            out.push_str(line);
            let mut k = 0usize;
            for l in &lines[i + 1..j] {
                if let Some(r) = l.strip_prefix('+') {
                    if r.starts_with("++") { out.push_str(l); continue; }
                    out.push('+');
                    out.push_str(edited_lines[k]);
                    k += 1;
                } else {
                    out.push_str(l);
                }
            }
            i = j;
        } else {
            out.push_str(line);
            i += 1;
        }
    }
    Ok(out)
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn all(src: &str, old: &str, new: &str) -> Result<String, String> {
    if !src.contains(old) {
        return Err(format!("anchor {:?} missing", old));
    }
    Ok(src.replace(old, new))
}

fn is_k0046_mode(m: PncMut) -> bool {
    matches!(m,
        PncMut::QsetShiftDropped | PncMut::QsetFloorDropped | PncMut::QsetDispatchDropped
        | PncMut::QsetSwitchDropped | PncMut::KniceDropped | PncMut::InheritDropped
        | PncMut::B1JumpDropped | PncMut::B1AddrDropped | PncMut::CredsDropped)
}
fn is_ps0034_mode(m: PncMut) -> bool {
    matches!(m, PncMut::PsOpDropped | PncMut::PsCallDropped | PncMut::PsNoneDropped | PncMut::PsPosDropped)
}

fn mutated(mode: PncMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (PncMut::Clean, _) => Ok(src.to_string()),
        (PncMut::IslandOp7Dropped, REL_BANK1) => one(src,
            "        cmp     #7                      ; CRED_GETNICE\n        beq     @get",
            "        cmp     #9                      ; CRED_GETNICE\n        beq     @get"),
        (PncMut::IslandOp8Dropped, REL_BANK1) => one(src,
            "        cmp     #8                      ; CRED_SETNICE\n        bne     @inval",
            "        cmp     #9                      ; CRED_SETNICE\n        bne     @inval"),
        (PncMut::ClampLowDropped, REL_BANK1) => one(src,
            "cmp     #NICE_MIN\n        bcs     @clamped\n        lda     #NICE_MIN",
            "cmp     #NICE_MIN\n        bcs     @clamped\n        lda     #NICE_MIN+1"),
        (PncMut::ClampHighDropped, REL_BANK1) => one(src,
            "cmp     #NICE_MAX+1\n        bcc     @clamped\n        lda     #NICE_MAX",
            "cmp     #NICE_MAX+1\n        bcc     @clamped\n        lda     #NICE_MAX-1"),
        (PncMut::PermRootDropped, REL_BANK1) => one(src,
            "ora     K_UID_HI,x\n        beq     @store",
            "ora     K_UID_HI,x\n        bne     @store"),
        (PncMut::PermUpDropped, REL_BANK1) => one(src,
            "sec\n        sbc     K_NICE,y\n        bvc     @nv\n        eor     #$80\n@nv:    bmi     @perm",
            "sec\n        sbc     K_NICE,y\n        bvc     @nv\n        eor     #$80\n@nv:    bpl     @perm"),
        (PncMut::IslandTargetDropped, REL_BANK1) => one(src,
            "lda     K_PRC_PARM+1\n        bne     @t\n        lda     K_CURPID\n@t:     cmp     #K_PCB_COUNT\n        tay",
            "lda     K_PRC_PARM+1\n        bne     @t\n        lda     K_CURPID\n@t:     cmp     #K_PCB_COUNT+1\n        tay"),
        (PncMut::Get7Dropped, REL_PRIO) => one(src, "parm[0] = 7;", "parm[0] = 6;"),
        (PncMut::Set8Dropped, REL_PRIO) => one(src, "parm[0] = 8;", "parm[0] = 7;"),
        (PncMut::SignedDropped, REL_PRIO) => one(src,
            "return (int)(signed char)(unsigned char)r;",
            "return (int)(unsigned char)r;"),
        (PncMut::ErrBitDropped, REL_PRIO) => one(src, "if (r & 0x100)", "if (r & 0x200)"),
        (PncMut::ClampMinDropped, REL_PRIO) => one(src,
            "if (prio < MAUX_NICE_MIN)\n        prio = MAUX_NICE_MIN;",
            "if (prio < MAUX_NICE_MIN - 1)\n        prio = MAUX_NICE_MIN;"),
        (PncMut::ClampMaxDropped, REL_PRIO) => one(src,
            "if (prio > MAUX_NICE_MAX)\n        prio = MAUX_NICE_MAX;",
            "if (prio > MAUX_NICE_MAX + 1)\n        prio = MAUX_NICE_MAX;"),
        (PncMut::NiceLoDropped, REL_PRIO) => one(src, "if (inc > 40)\n        inc = 40;", "if (inc > 41)\n        inc = 40;"),
        (PncMut::NiceHiDropped, REL_PRIO) => one(src, "if (inc < -40)\n        inc = -40;", "if (inc < -41)\n        inc = -40;"),
        (PncMut::PrioOnlyDropped, REL_PRIO) => all(src, "if (which != PRIO_PROCESS) {", "if (0) {"),
        (PncMut::ApiMinMaxDropped, REL_MAUX_H) => one(src,
            "#define MAUX_NICE_MAX   19", "#define MAUX_NICE_MAX   20"),
        (PncMut::PrioDefDropped, REL_RESOURCE) => one(src,
            "#define PRIO_PROCESS 0", "#define PRIO_PROCESS 3"),
        (PncMut::NiceNDropped, REL_NICE_CORE) => one(src,
            "if (s[1] == 'n') {", "if (s[1] == 'x') {"),
        (PncMut::HistDropped, REL_NICE_CORE) => one(src,
            "} else if (nice_num(s + 1, &a->adj)) {",
            "} else if (0 && nice_num(s + 1, &a->adj)) {"),
        (PncMut::DashDashDropped, REL_NICE_CORE) => one(src,
            "if (!strcmp(s, \"--\")) {", "if (!strcmp(s, \"-+\")) {"),
        (PncMut::AdjDefaultDropped, REL_NICE_CORE) => one(src,
            "#define NICE_ADJ_DEFAULT 10", "#define NICE_ADJ_DEFAULT 1"),
        (PncMut::LimitDropped, REL_NICE_CORE) => one(src,
            "#define NICE_LIMIT       40", "#define NICE_LIMIT       41"),
        (PncMut::ReniceNDropped, REL_NICE_CORE) => one(src,
            "if (i < argc && !strcmp(argv[i], \"-n\")) {",
            "if (i < argc && !strcmp(argv[i], \"-x\")) {"),
        (PncMut::RenicePDropped, REL_NICE_CORE) => one(src,
            "if (i < argc && !strcmp(argv[i], \"-p\"))",
            "if (i < argc && !strcmp(argv[i], \"-q\"))"),
        (PncMut::Pid47Dropped, REL_NICE_CORE) => one(src,
            "if (pid > 47)\n            return -1;", "if (pid > 48)\n            return -1;"),
        (PncMut::TargetRelDropped, REL_NICE_CORE) => one(src,
            "return nice_clamp(a->rel ? old + a->val : a->val);",
            "return nice_clamp(a->rel ? old : a->val);"),
        (PncMut::TopColDropped, REL_TOP) => one(src, "\"NI\"", "\"XX\""),
        (PncMut::TopFetchDropped, REL_TOP) => one(src,
            "int ni = maux_getpriority(kp.pid);", "int ni = 0;"),
        _ => Ok(src.to_string()),
    }
}

/// The kernel-side mutations edit the *extracted* inner body of the
/// staged patch (`sched.s`, `procspawn2.s`, `*.equ`); `patch_replace`
/// puts the edited body back with only `+` lines changed.
fn patch_edit(mode: PncMut, inner: &str, text: &str) -> Result<String, String> {
    match (mode, inner) {
        (PncMut::QsetShiftDropped, "src/kernel/sched.s") => one(text,
            "cmp   #$80\n            ror   a                       ;nice >> 2: -5..+4",
            "cmp   #$80\n            nop                           ;nice >> 2: -5..+4"),
        (PncMut::QsetFloorDropped, "src/kernel/sched.s") => one(text,
            "bne   :qok\n            inc   a                       ;floor 1\n:qok        sta   K_QUANTUM",
            "bne   :qok\n            nop                           ;floor 1\n:qok        sta   K_QUANTUM"),
        (PncMut::QsetDispatchDropped, "src/kernel/sched.s") => one(text,
            "jsr   SCH_QSET                       ;A2-1619: by nice",
            "jsr   SCH_DISPATCH                    ;A2-1619: by nice"),
        (PncMut::QsetSwitchDropped, "src/kernel/sched.s") => one(text,
            "lda   K_SW_OUTPID                   ;A2-1619: the\n            jmp   SCH_QSET                      ;one it keeps",
            "lda   K_SW_OUTPID                   ;A2-1619: the\n            jmp   SCH_DISPATCH                  ;one it keeps"),
        (PncMut::KniceDropped, "src/kernel/sched.s") => one(text,
            "K_NICE      ds PCB_COUNT", "K_NICE      ds 1"),
        (PncMut::InheritDropped, "src/kernel/procspawn2.s") => one(text,
            "lda   K_NICE,y        ;A2-1619: and its nice\n            sta   K_NICE,x",
            "lda   K_NICE,y        ;A2-1619: and its nice\n            sta   K_NICE,y"),
        (PncMut::B1JumpDropped, "src/kernel/procspawn2.s") => one(text,
            "jmp   B1_NICE", "jmp   B1_PSTAT"),
        (PncMut::B1AddrDropped, "inc/direct.equ") => one(text,
            "B1_NICE      equ   $D02A", "B1_NICE      equ   $D000"),
        (PncMut::CredsDropped, "inc/sc.proc.equ") => one(text,
            "CRED_GETNICE equ  7\nCRED_SETNICE equ  8",
            "CRED_GETNICE equ  9\nCRED_SETNICE equ  10"),
        (PncMut::PsOpDropped, "src/bin/ps.s") => one(text,
            "SYS_CRED    equ   36\nCRED_GETNICE equ  7",
            "SYS_CRED    equ   36\nCRED_GETNICE equ  8"),
        (PncMut::PsCallDropped, "src/bin/ps.s") => one(text,
            "jsr   PRNICE            ;A2-1619: NI, 3 columns",
            "jsr   PUTSP             ;A2-1619: NI, 3 columns"),
        (PncMut::PsNoneDropped, "src/bin/ps.s") => one(text,
            "bcs   :none\n", "bcc   :none\n"),
        (PncMut::PsPosDropped, "src/bin/ps.s") => one(text,
            ":pos        ldx   #3\n            jmp   PRCOL",
            ":pos        ldx   #1\n            jmp   PRCOL"),
        _ => Ok(text.to_string()),
    }
}

// ---- build ---------------------------------------------------------------
struct PncBuild {
    // quantum/wiring (kind 0)
    g_qset: bool,
    g_qshift: bool,
    g_qfloor: bool,
    g_qdispatch: bool,
    g_qswitch: bool,
    g_knice: bool,
    // island (kind 1)
    g_op7: bool,
    g_op8: bool,
    g_clamp_lo: bool,
    g_clamp_hi: bool,
    g_root: bool,
    g_up: bool,
    g_perm: bool,
    g_target: bool,
    // inheritance / prio.c (kind 2)
    g_inh: bool,
    g_b1jump: bool,
    g_b1addr: bool,
    g_creds: bool,
    g_api_minmax: bool,
    g_prio_def: bool,
    g_get7: bool,
    g_set8: bool,
    g_signed: bool,
    g_errbit: bool,
    g_cl_min: bool,
    g_cl_max: bool,
    g_nice_lo: bool,
    g_nice_hi: bool,
    g_prio_only: bool,
    // CLI / ps / top (kind 3)
    g_nice_n: bool,
    g_hist_n: bool,
    g_dashdash: bool,
    g_adj10: bool,
    g_limit40: bool,
    g_renice_n: bool,
    g_renice_p: bool,
    g_pid47: bool,
    g_target_rel: bool,
    g_ps_op: bool,
    g_ps_call: bool,
    g_ps_none: bool,
    g_ps_pos: bool,
    g_topcol: bool,
    g_topfetch: bool,
}

fn build_at(tree: &Path, mode: PncMut) -> Result<PncBuild, String> {
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let mut k0046 = rd(REL_K0046)?;
    let mut ps0034 = rd(REL_PS0034)?;
    if mode != PncMut::Clean {
        if is_k0046_mode(mode) {
            k0046 = patch_replace(&k0046, |inner, body| patch_edit(mode, inner, body))?;
        }
        if is_ps0034_mode(mode) {
            ps0034 = patch_replace(&ps0034, |inner, body| patch_edit(mode, inner, body))?;
        }
    }
    let prio = mutated(mode, REL_PRIO, &rd(REL_PRIO)?)?;
    let bank1 = mutated(mode, REL_BANK1, &rd(REL_BANK1)?)?;
    let nice_core = mutated(mode, REL_NICE_CORE, &rd(REL_NICE_CORE)?)?;
    let maux_h = mutated(mode, REL_MAUX_H, &rd(REL_MAUX_H)?)?;
    let resource_h = mutated(mode, REL_RESOURCE, &rd(REL_RESOURCE)?)?;
    let top = mutated(mode, REL_TOP, &rd(REL_TOP)?)?;
    let sched_s = patch_added(&k0046, "src/kernel/sched.s")?;
    let spawn2_s = patch_added(&k0046, "src/kernel/procspawn2.s")?;
    let sc_proc = patch_added(&k0046, "inc/sc.proc.equ")?;
    let direct_equ = patch_added(&k0046, "inc/direct.equ")?;
    let ps_s = patch_added(&ps0034, "src/bin/ps.s")?;
    let qset = crate::probe_window::extract_routine_window(&sched_s, "SCH_QSET    tax", "            rts")
        .unwrap_or_default().to_string();
    use crate::probe_window::function_body_contains as fb;
    Ok(PncBuild {
        g_qset: qset.contains("lda   K_NICE,x") && qset.contains("adc   #QUANTUM_TICKS+1"),
        g_qshift: qset.contains("cmp   #$80                    ;C = sign\n            ror   a\n            cmp   #$80\n            ror   a"),
        g_qfloor: qset.contains("bne   :qok\n            inc   a                       ;floor 1\n:qok        sta   K_QUANTUM"),
        g_qdispatch: sched_s.matches("jsr   SCH_QSET").count() == 2,
        g_qswitch: sched_s.contains("lda   K_SW_OUTPID                   ;A2-1619: the\n            jmp   SCH_QSET                      ;one it keeps"),
        g_knice: sched_s.contains("K_NICE      ds PCB_COUNT"),
        g_op7: bank1.contains("cmp     #7                      ; CRED_GETNICE\n        beq     @get"),
        g_op8: bank1.contains("cmp     #8                      ; CRED_SETNICE\n        bne     @inval"),
        g_clamp_lo: bank1.contains("cmp     #NICE_MIN\n        bcs     @clamped\n        lda     #NICE_MIN\n"),
        g_clamp_hi: bank1.contains("cmp     #NICE_MAX+1\n        bcc     @clamped\n        lda     #NICE_MAX\n"),
        g_root: bank1.contains("ora     K_UID_HI,x\n        beq     @store"),
        g_up: bank1.contains("sec\n        sbc     K_NICE,y\n        bvc     @nv\n        eor     #$80\n@nv:    bmi     @perm"),
        g_perm: bank1.contains("@perm:  lda     #K_ERR_PERM"),
        g_target: bank1.contains("lda     K_PRC_PARM+1\n        bne     @t\n        lda     K_CURPID\n@t:     cmp     #K_PCB_COUNT\n        tay"),
        g_inh: spawn2_s.contains("lda   K_NICE,y        ;A2-1619: and its nice\n            sta   K_NICE,x"),
        g_b1jump: spawn2_s.contains("jmp   B1_NICE"),
        g_b1addr: direct_equ.contains("B1_NICE      equ   $D02A"),
        g_creds: sc_proc.contains("CRED_GETNICE equ  7") && sc_proc.contains("CRED_SETNICE equ  8"),
        g_api_minmax: maux_h.contains("#define MAUX_NICE_MIN   (-20)")
            && maux_h.contains("#define MAUX_NICE_MAX   19"),
        g_prio_def: resource_h.contains("#define PRIO_PROCESS 0"),
        g_get7: prio.contains("parm[0] = 7;"),
        g_set8: prio.contains("parm[0] = 8;"),
        g_signed: prio.contains("return (int)(signed char)(unsigned char)r;"),
        g_errbit: prio.contains("if (r & 0x100)"),
        g_cl_min: prio.contains("if (prio < MAUX_NICE_MIN)\n        prio = MAUX_NICE_MIN;"),
        g_cl_max: prio.contains("if (prio > MAUX_NICE_MAX)\n        prio = MAUX_NICE_MAX;"),
        g_nice_lo: prio.contains("if (inc > 40)\n        inc = 40;"),
        g_nice_hi: prio.contains("if (inc < -40)\n        inc = -40;"),
        g_prio_only: fb(&prio, "int getpriority(", "if (which != PRIO_PROCESS) {")
            && fb(&prio, "int setpriority(", "if (which != PRIO_PROCESS) {"),
        g_nice_n: nice_core.contains("if (s[1] == 'n') {"),
        g_hist_n: nice_core.contains("} else if (nice_num(s + 1, &a->adj)) {"),
        g_dashdash: nice_core.contains("if (!strcmp(s, \"--\")) {"),
        g_adj10: nice_core.contains("#define NICE_ADJ_DEFAULT 10"),
        g_limit40: nice_core.contains("#define NICE_LIMIT       40")
            && nice_core.contains("if (v > NICE_LIMIT)\n        v = NICE_LIMIT;"),
        g_renice_n: nice_core.contains("if (i < argc && !strcmp(argv[i], \"-n\")) {"),
        g_renice_p: nice_core.contains("if (i < argc && !strcmp(argv[i], \"-p\"))"),
        g_pid47: nice_core.contains("if (pid > 47)\n            return -1;"),
        g_target_rel: nice_core.contains("return nice_clamp(a->rel ? old + a->val : a->val);"),
        g_ps_op: ps_s.contains("SYS_CRED    equ   36") && ps_s.contains("CRED_GETNICE equ  7"),
        g_ps_call: ps_s.contains("jsr   PRNICE            ;A2-1619: NI, 3 columns"),
        g_ps_none: ps_s.contains("bcs   :none\n") && ps_s.contains(":none       jsr   PUTSP"),
        g_ps_pos: ps_s.contains(":pos        ldx   #3\n            jmp   PRCOL"),
        g_topcol: top.contains("\"NI\""),
        g_topfetch: top.contains("int ni = maux_getpriority(kp.pid);"),
    })
}
fn build(mode: PncMut) -> Result<PncBuild, String> { build_at(&pnc_tree()?, mode) }

fn pnc_flags(b: &PncBuild) -> Vec<(&'static str, bool)> {
    vec![
        ("qset", b.g_qset), ("qshift", b.g_qshift), ("qfloor", b.g_qfloor),
        ("qdispatch", b.g_qdispatch), ("qswitch", b.g_qswitch), ("knice", b.g_knice),
        ("op7", b.g_op7), ("op8", b.g_op8), ("clamp_lo", b.g_clamp_lo), ("clamp_hi", b.g_clamp_hi),
        ("root", b.g_root), ("up", b.g_up), ("perm", b.g_perm), ("target", b.g_target),
        ("inh", b.g_inh), ("b1jump", b.g_b1jump), ("b1addr", b.g_b1addr), ("creds", b.g_creds),
        ("api_minmax", b.g_api_minmax), ("prio_def", b.g_prio_def),
        ("get7", b.g_get7), ("set8", b.g_set8), ("signed", b.g_signed), ("errbit", b.g_errbit),
        ("cl_min", b.g_cl_min), ("cl_max", b.g_cl_max), ("nice_lo", b.g_nice_lo),
        ("nice_hi", b.g_nice_hi), ("prio_only", b.g_prio_only),
        ("nice_n", b.g_nice_n), ("hist_n", b.g_hist_n), ("dashdash", b.g_dashdash),
        ("adj10", b.g_adj10), ("limit40", b.g_limit40), ("renice_n", b.g_renice_n),
        ("renice_p", b.g_renice_p), ("pid47", b.g_pid47), ("target_rel", b.g_target_rel),
        ("ps_op", b.g_ps_op), ("ps_call", b.g_ps_call), ("ps_none", b.g_ps_none),
        ("ps_pos", b.g_ps_pos), ("topcol", b.g_topcol), ("topfetch", b.g_topfetch),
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
    let mut v = vec![
        ("nice_core.h sha", crate::sha256::sha256_hex(&rd(REL_NICE_CORE)) == PNC_NICE_CORE_SHA),
        ("nice.c sha", crate::sha256::sha256_hex(&rd(REL_NICE)) == PNC_NICE_SHA),
        ("renice.c sha", crate::sha256::sha256_hex(&rd(REL_RENICE)) == PNC_RENICE_SHA),
        ("prio.c sha", crate::sha256::sha256_hex(&rd(REL_PRIO)) == PNC_PRIO_SHA),
        ("sys/resource.h sha", crate::sha256::sha256_hex(&rd(REL_RESOURCE)) == PNC_RESOURCE_SHA),
        ("maux.h sha", crate::sha256::sha256_hex(&rd(REL_MAUX_H)) == PNC_MAUX_H_SHA),
        ("bank1_nice.inc sha", crate::sha256::sha256_hex(&rd(REL_BANK1)) == PNC_BANK1_SHA),
        ("0046 patch sha", crate::sha256::sha256_hex(&rd(REL_K0046)) == PNC_K0046_SHA),
        ("0034 patch sha", crate::sha256::sha256_hex(&rd(REL_PS0034)) == PNC_PS0034_SHA),
        ("top.c sha", crate::sha256::sha256_hex(&rd(REL_TOP)) == PNC_TOP_SHA),
    ];
    match build_at(tree, PncMut::Clean) {
        Ok(b) => v.extend(pnc_flags(&b)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- model ---------------------------------------------------------------
/// The intended quantum: `QUANTUM_TICKS - (nice >> 2)`, floored at 1.
fn quantum_of(nice: i64) -> i64 {
    let q = 4 - (nice >> 2);
    if q < 1 { 1 } else { q }
}

fn model_line(b: &PncBuild, inp: &NicInput) -> String {
    match inp.kind {
        0 => {
            const TABLE: [i64; 5] = [-20, -10, 0, 3, 10];
            let v: i64 = if inp.p0 == 5 {
                (b.g_qdispatch && b.g_qswitch && b.g_knice) as i64
            } else {
                let n = TABLE[inp.p0 as usize % 5];
                if b.g_qset && b.g_qshift && b.g_qfloor { quantum_of(n) } else { 0 }
            };
            format!("0 {}", v)
        }
        1 => {
            let v: i64 = match inp.p0 {
                0 => (b.g_op7 && b.g_target) as i64,
                1 => b.g_op8 as i64,
                2 => if b.g_clamp_lo { -20 } else { -25 },
                3 => if b.g_clamp_hi { 19 } else { 25 },
                4 => (b.g_up && b.g_perm) as i64,
                _ => (b.g_root && b.g_target) as i64,
            };
            format!("1 {}", v)
        }
        2 => {
            let v: i64 = match inp.p0 {
                0 => if b.g_inh { -15 } else { 0 },
                1 => if b.g_inh { 10 } else { 0 },
                2 => (b.g_b1jump && b.g_b1addr && b.g_creds && b.g_api_minmax && b.g_prio_def) as i64,
                3 => (b.g_get7 && b.g_signed && b.g_errbit && b.g_prio_only && b.g_nice_lo && b.g_nice_hi) as i64 * -1,
                4 => if !b.g_set8 { 0 } else if b.g_cl_min { -20 } else { -30 },
                _ => if b.g_set8 && b.g_cl_max { 19 } else { 25 },
            };
            format!("2 {}", v)
        }
        _ => {
            let v: i64 = match inp.p0 {
                0 => if b.g_nice_n { 5 } else { 10 },
                1 => if b.g_hist_n { 5 } else { 10 },
                2 => if b.g_dashdash && b.g_adj10 { 10 } else { -1 },
                3 => if b.g_renice_n && b.g_renice_p && b.g_target_rel { 5 } else { -1 },
                4 => if b.g_pid47 { -1 } else { 99 },
                _ => (b.g_limit40 && b.g_ps_op && b.g_ps_call && b.g_ps_none && b.g_ps_pos
                      && b.g_topcol && b.g_topfetch) as i64,
            };
            format!("3 {}", v)
        }
    }
}

fn expected_line(inp: &NicInput) -> String {
    match inp.kind {
        0 => {
            const TABLE: [i64; 5] = [-20, -10, 0, 3, 10];
            if inp.p0 == 5 { "0 1".into() } else { format!("0 {}", quantum_of(TABLE[inp.p0 as usize % 5])) }
        }
        1 => match inp.p0 { 0 => "1 1".into(), 1 => "1 1".into(), 2 => "1 -20".into(), 3 => "1 19".into(), 4 => "1 1".into(), _ => "1 1".into() },
        2 => match inp.p0 { 0 => "2 -15".into(), 1 => "2 10".into(), 2 => "2 1".into(), 3 => "2 -1".into(), 4 => "2 -20".into(), _ => "2 19".into() },
        _ => match inp.p0 { 0 => "3 5".into(), 1 => "3 5".into(), 2 => "3 10".into(), 3 => "3 5".into(), 4 => "3 -1".into(), _ => "3 1".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PncMut {
    Clean,
    QsetShiftDropped, QsetFloorDropped, QsetDispatchDropped, QsetSwitchDropped, KniceDropped,
    IslandOp7Dropped, IslandOp8Dropped, ClampLowDropped, ClampHighDropped, PermRootDropped,
    PermUpDropped, IslandTargetDropped,
    InheritDropped, B1JumpDropped, B1AddrDropped, CredsDropped, ApiMinMaxDropped, PrioDefDropped,
    Get7Dropped, Set8Dropped, SignedDropped, ErrBitDropped, ClampMinDropped, ClampMaxDropped,
    NiceLoDropped, NiceHiDropped, PrioOnlyDropped,
    NiceNDropped, HistDropped, DashDashDropped, AdjDefaultDropped, LimitDropped, ReniceNDropped,
    RenicePDropped, Pid47Dropped, TargetRelDropped,
    PsOpDropped, PsCallDropped, PsNoneDropped, PsPosDropped, TopColDropped, TopFetchDropped,
}
pub const PNC_MUTATIONS: [PncMut; 42] = [
    PncMut::QsetShiftDropped, PncMut::QsetFloorDropped, PncMut::QsetDispatchDropped,
    PncMut::QsetSwitchDropped, PncMut::KniceDropped,
    PncMut::IslandOp7Dropped, PncMut::IslandOp8Dropped, PncMut::ClampLowDropped,
    PncMut::ClampHighDropped, PncMut::PermRootDropped, PncMut::PermUpDropped,
    PncMut::IslandTargetDropped,
    PncMut::InheritDropped, PncMut::B1JumpDropped, PncMut::B1AddrDropped, PncMut::CredsDropped,
    PncMut::ApiMinMaxDropped, PncMut::PrioDefDropped,
    PncMut::Get7Dropped, PncMut::Set8Dropped, PncMut::SignedDropped, PncMut::ErrBitDropped,
    PncMut::ClampMinDropped, PncMut::ClampMaxDropped, PncMut::NiceLoDropped, PncMut::NiceHiDropped,
    PncMut::PrioOnlyDropped,
    PncMut::NiceNDropped, PncMut::HistDropped, PncMut::DashDashDropped, PncMut::AdjDefaultDropped,
    PncMut::LimitDropped, PncMut::ReniceNDropped, PncMut::RenicePDropped, PncMut::Pid47Dropped,
    PncMut::TargetRelDropped,
    PncMut::PsOpDropped, PncMut::PsCallDropped, PncMut::PsNoneDropped, PncMut::PsPosDropped,
    PncMut::TopColDropped, PncMut::TopFetchDropped,
];
impl PncMut {
    pub fn tag(self) -> &'static str {
        match self {
            PncMut::Clean => "clean",
            PncMut::QsetShiftDropped => "QsetShiftDropped", PncMut::QsetFloorDropped => "QsetFloorDropped",
            PncMut::QsetDispatchDropped => "QsetDispatchDropped", PncMut::QsetSwitchDropped => "QsetSwitchDropped",
            PncMut::KniceDropped => "KniceDropped",
            PncMut::IslandOp7Dropped => "IslandOp7Dropped", PncMut::IslandOp8Dropped => "IslandOp8Dropped",
            PncMut::ClampLowDropped => "ClampLowDropped", PncMut::ClampHighDropped => "ClampHighDropped",
            PncMut::PermRootDropped => "PermRootDropped", PncMut::PermUpDropped => "PermUpDropped",
            PncMut::IslandTargetDropped => "IslandTargetDropped",
            PncMut::InheritDropped => "InheritDropped", PncMut::B1JumpDropped => "B1JumpDropped",
            PncMut::B1AddrDropped => "B1AddrDropped", PncMut::CredsDropped => "CredsDropped",
            PncMut::ApiMinMaxDropped => "ApiMinMaxDropped", PncMut::PrioDefDropped => "PrioDefDropped",
            PncMut::Get7Dropped => "Get7Dropped", PncMut::Set8Dropped => "Set8Dropped",
            PncMut::SignedDropped => "SignedDropped", PncMut::ErrBitDropped => "ErrBitDropped",
            PncMut::ClampMinDropped => "ClampMinDropped", PncMut::ClampMaxDropped => "ClampMaxDropped",
            PncMut::NiceLoDropped => "NiceLoDropped", PncMut::NiceHiDropped => "NiceHiDropped",
            PncMut::PrioOnlyDropped => "PrioOnlyDropped",
            PncMut::NiceNDropped => "NiceNDropped", PncMut::HistDropped => "HistDropped",
            PncMut::DashDashDropped => "DashDashDropped", PncMut::AdjDefaultDropped => "AdjDefaultDropped",
            PncMut::LimitDropped => "LimitDropped", PncMut::ReniceNDropped => "ReniceNDropped",
            PncMut::RenicePDropped => "RenicePDropped", PncMut::Pid47Dropped => "Pid47Dropped",
            PncMut::TargetRelDropped => "TargetRelDropped",
            PncMut::PsOpDropped => "PsOpDropped", PncMut::PsCallDropped => "PsCallDropped",
            PncMut::PsNoneDropped => "PsNoneDropped", PncMut::PsPosDropped => "PsPosDropped",
            PncMut::TopColDropped => "TopColDropped", PncMut::TopFetchDropped => "TopFetchDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            PncMut::Clean => "clean",
            PncMut::QsetShiftDropped | PncMut::QsetFloorDropped | PncMut::QsetDispatchDropped
            | PncMut::QsetSwitchDropped | PncMut::KniceDropped => "quantum",
            PncMut::IslandOp7Dropped | PncMut::IslandOp8Dropped | PncMut::ClampLowDropped
            | PncMut::ClampHighDropped | PncMut::PermRootDropped | PncMut::PermUpDropped
            | PncMut::IslandTargetDropped => "island",
            PncMut::InheritDropped | PncMut::B1JumpDropped | PncMut::B1AddrDropped
            | PncMut::CredsDropped | PncMut::ApiMinMaxDropped | PncMut::PrioDefDropped
            | PncMut::Get7Dropped | PncMut::Set8Dropped | PncMut::SignedDropped
            | PncMut::ErrBitDropped | PncMut::ClampMinDropped | PncMut::ClampMaxDropped
            | PncMut::NiceLoDropped | PncMut::NiceHiDropped | PncMut::PrioOnlyDropped => "prio",
            PncMut::NiceNDropped | PncMut::HistDropped | PncMut::DashDashDropped
            | PncMut::AdjDefaultDropped | PncMut::LimitDropped | PncMut::ReniceNDropped
            | PncMut::RenicePDropped | PncMut::Pid47Dropped | PncMut::TargetRelDropped => "cli",
            PncMut::PsOpDropped | PncMut::PsCallDropped | PncMut::PsNoneDropped | PncMut::PsPosDropped
            | PncMut::TopColDropped | PncMut::TopFetchDropped => "wiring",
        }
    }
    fn index(self) -> usize {
        if self == PncMut::Clean { return 0; }
        PNC_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn build_for_pnc(mode: PncMut) -> Result<&'static PncBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<PncBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=PNC_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct PncRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_pnc(case: &NicCase, mode: PncMut) -> Result<PncRun, String> {
    if !pins_ok() { return Err("process_nice_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("process_nice_contract: case out of support".into()); }
    let build = build_for_pnc(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("pnc:line{i}:exp={e}:got={}", got[i])); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(PncRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_pnc_clean(case: &NicCase, _mutate: bool) -> Result<PncRun, String> { run_pnc(case, PncMut::Clean) }
pub fn pnc_witness_case() -> NicCase { NicCase { inputs: crate::case::nic_witness_inputs() } }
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
        let small = NicCase { inputs: vec![
            NicInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            NicInput { kind: 3, p0: 0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::nic_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = pnc_witness_case();
        for cand in crate::case::nic_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
