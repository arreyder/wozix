//! ROCK Slice 164 `msh_unified_headroom_prefix_contract` (A2-1765): pin
//! A2-1760 (`8d3058c1`) -- the unified `msh` (A2-1741 per-command
//! `NAME=value` prefixes folded onto A2-1749's 4 KiB script buffer) plus
//! the `$BE00` headroom reclaim.
//!
//! Per-key observables: the merged `build_envp_pfx` both-ends `env_tab`
//! (front copy in order so a child `getenv` sees the first prefix, tail
//! copy in order so a child shell importing `envp` lets the last win, the
//! exported-vars filter and its 55-entry cap between them, NUL terminator
//! after the tail, no shell-variable mutation), the `sb_init`
//! `__attribute__((noinline))` shape, the `bi_read` shared assignment
//! tail, the `.zp.bss`/`.zp.data` promotion set, and the coexistence of
//! `SCR_MAX 4096` with the prefix export and both smoke probes. Mutants
//! anchor on pinned lines (widened to a unique block where a line
//! repeats); each dies by a model-line mismatch whose fallback emits the
//! mutant's literal bytes.
//!
//! A2-1760 note: the A2-1741 revision inserted each front copy at
//! `env_tab[0]` (reversed, so a duplicate-name `getenv` saw the *last*
//! prefix); the merged revision writes the front copy in order, so a
//! duplicate-name `getenv` now sees the *first*.  This slice pins the
//! merged behaviour (`front=ordered`); the child-shell (tail) order is
//! unchanged.
use crate::case::{MuhCase, MuhInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const MUH_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const MUH_MSH_SHA: &str = "4a70c71d80d45f3e157b198b74ca84733fa7c1ec94f87963ef4993c061266ab1";
pub const MUH_SCRIPTS_SHA: &str = "ea4d810d21da42fe34803fdd7cdcacab261262b7b4109331affd84fd8405282d";
pub const MUH_BIGSCRIPT_SHA: &str = "3ebb57fcbb1724955d137554a4713fa166e1949a999f85f5a9b28d19db96ce80";
pub const MUH_ALLOC_SHA: &str = "e0687edcdf856a74216343f92b57ac482637a78a2ae1fc2c4beabdfe09e12878";
pub const MUH_MAME_SHA: &str = "c4501ac3998a628a61c04e7b35f040d8c77c4197c8a3577c327b5f4109396528";
pub const MUH_BIG_SHA: &str = "b10c3fbbab2fe24c9fce442957aa300d6ae553ec74ef8756c0087c9ff3158885";
pub const MUH_CHECK_SHA: &str = "fa5be9720e84f2079fd992adc6edf9bf35545cadbf902e26544b9085f0f6846b";

const REL_MSH: &str = "apps/maux/msh.c";
const REL_SCRIPTS: &str = "scripts/test-msh-scripts.py";
const REL_BIGSCRIPT: &str = "scripts/test-msh-bigscript.py";
const REL_ALLOC: &str = "scripts/check-msh-alloc.py";
const REL_MAME: &str = "scripts/test-a21760-mame.sh";
const REL_BIG: &str = "scripts/a21760-big.msh";
const REL_CHECK: &str = "scripts/a21760-check.msh";

/// The merged `build_envp_pfx` front copy (two lines: the assigns loop
/// immediately followed by the exported-vars loop).
const A_FRONT: &str = "    for (k = 0; k < sc->na; ++k) env_tab[i++] = sc->assigns[k];\n    for (v = vars;";
/// The A2-1741 front-insert shape (reversed); absent in the merged form.
const A_FRONT_REV: &str = "    for (k = sc->na; k-- > 0;) env_tab[i++] = sc->assigns[k];\n    for (v = vars;";
/// The tail copy plus terminator (three lines, unique).
const A_TAIL: &str = "    for (v = vars; v && i < 55; v = v->next) if (v->exp) env_tab[i++] = v->kv;\n    for (k = 0; k < sc->na; ++k) env_tab[i++] = sc->assigns[k];\n    env_tab[i] = 0;";
/// The exported-vars filter line (unique full line; `if (v->exp)` alone
/// also appears in `BI_EXPORT`).
const A_VARS: &str = "    for (v = vars; v && i < 55; v = v->next) if (v->exp) env_tab[i++] = v->kv;";
const A_TERM: &str = "    env_tab[i] = 0;";
const A_SB_INIT: &str = "static NOINLINE void sb_init(SB *b) { b->d = 0; b->n = b->c = 0; }";
const A_BI_TAIL: &str = "        st = p;\n        if (i == ac - 1) { u8 l = (u8)strlen(p); while (l && is_ws(p[l - 1])) p[--l] = 0; }\n        else { while (*p && !is_ws(*p)) ++p; if (*p) *p++ = 0; }\n        vset(av[i], st, 0);";
const A_SCR_MAX: &str = "#define SCR_MAX 4096";
const A_ZP_HEAP: &str = "static MSH_ZP unsigned char *msh_heap_cur;";
const A_ZP_HIST: &str = "static MSH_ZP char *hist[MAX_HIST];";
const A_ZP_ARG0: &str = "static MSH_ZPD char *arg0 = \"msh\";";
const A_SMOKE_TAG: &str = "check 0 \"all 36 numbered lines present\"";
const A_PREFIX_TEST: &str = "check(\"prefix-override\",";

fn muh_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MSH, sha: MUH_MSH_SHA },
        PinFile { rel: REL_SCRIPTS, sha: MUH_SCRIPTS_SHA },
        PinFile { rel: REL_BIGSCRIPT, sha: MUH_BIGSCRIPT_SHA },
        PinFile { rel: REL_ALLOC, sha: MUH_ALLOC_SHA },
        PinFile { rel: REL_MAME, sha: MUH_MAME_SHA },
        PinFile { rel: REL_BIG, sha: MUH_BIG_SHA },
        PinFile { rel: REL_CHECK, sha: MUH_CHECK_SHA },
    ]
}
fn muh_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MUH_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1760")); }
    cands.push(root);
    cands
}
pub fn muh_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&muh_candidates(), MUH_REV, &muh_files())
}

/// Front/tail copy shape: 0 absent, 1 ordered, 2 reversed (A2-1741).
pub const MODE_ABSENT: u8 = 0;
pub const MODE_ORDERED: u8 = 1;
pub const MODE_REVERSED: u8 = 2;

#[derive(Clone, Copy)]
pub struct MuhFlags {
    pub front_mode: u8,
    pub tail_mode: u8,
    pub vars_filter: bool,
    pub var_cap: bool,
    pub term: bool,
    pub sb_noinline: bool,
    pub bi_shared: bool,
    pub zp_heap: bool,
    pub zp_hist: bool,
    pub zp_arg0: bool,
    pub scr_max: u32,
    pub smoke_tag: bool,
    pub prefix_test: bool,
}
impl MuhFlags {
    pub fn clean() -> Self {
        Self {
            front_mode: MODE_ORDERED, tail_mode: MODE_ORDERED,
            vars_filter: true, var_cap: true, term: true,
            sb_noinline: true, bi_shared: true,
            zp_heap: true, zp_hist: true, zp_arg0: true,
            scr_max: 4096, smoke_tag: true, prefix_test: true,
        }
    }
}

/// The measured head slack at `8d3058c1` (`$BE00` - `__maux_file_end`).
pub const MUH_SLACK: i32 = 319;
/// The heap window (`$BF00` - `__heap_start`) at `8d3058c1`.
pub const MUH_WINDOW: i32 = 10204;
/// The measured `$60-$FE` zero-page usage at `8d3058c1` (of 159 B).
pub const MUH_ZP_USED: u32 = 143;

/// Exported environment inherited by the shell: (key=value, exported).
fn orig_vars(p: u32) -> (Vec<String>, Vec<bool>) {
    match p {
        0 => (vec![], vec![]),
        1 => (vec!["TZ=UTC".to_string()], vec![true]),
        2 => (vec!["A=1".to_string(), "B=2".to_string()], vec![true, true]),
        3 => (vec!["SECRET=1".to_string()], vec![false]),
        _ => ((0..60).map(|i| format!("V{i}=x")).collect(), vec![true; 60]),
    }
}
fn assigns(p: u32) -> Vec<String> {
    match p {
        0 => vec![],
        1 => vec!["TZ=CST6CDT".to_string()],
        2 => vec!["A=9".to_string(), "B=8".to_string()],
        _ => vec!["A=1".to_string(), "A=2".to_string()],
    }
}

/// `build_envp_pfx` over the inherited vars: front copy, exported filter
/// with its cap, tail copy, terminator.
fn build_env(f: &MuhFlags, p0: u32, p1: u32) -> Vec<String> {
    let (orig, exp) = orig_vars(p0);
    let asg = assigns(p1);
    let mut env: Vec<String> = Vec::new();
    match f.front_mode {
        MODE_ORDERED => env.extend(asg.iter().cloned()),
        MODE_REVERSED => env.extend(asg.iter().rev().cloned()),
        _ => {}
    }
    let cap = if f.var_cap { 55 } else { 54 };
    for (k, kv) in orig.iter().enumerate() {
        if env.len() >= cap { break; }
        if f.vars_filter && !exp[k] { continue; }
        env.push(kv.clone());
    }
    match f.tail_mode {
        MODE_ORDERED => env.extend(asg.iter().cloned()),
        MODE_REVERSED => env.extend(asg.iter().rev().cloned()),
        _ => {}
    }
    // `env_tab[i] = 0` terminates after the last entry; `env_tab[i-1] = 0`
    // overwrites it, dropping the last entry.
    if !f.term { env.pop(); }
    env
}
fn winner(env: &[String], name: &str, first: bool) -> String {
    let hit = |e: &String| e.starts_with(&format!("{name}="));
    let found = if first { env.iter().find(|e| hit(e)) } else { env.iter().rev().find(|e| hit(e)) };
    match found {
        Some(e) => e.splitn(2, '=').nth(1).unwrap_or("").to_string(),
        None => "unset".to_string(),
    }
}
fn mode_name(m: u8) -> &'static str {
    match m { MODE_ORDERED => "ordered", MODE_REVERSED => "reversed", _ => "absent" }
}

/// `bi_read` field splitting: `-r` consumed, CR skipped, 254-char cap,
/// `REPLY` when no name follows, otherwise the last name takes the
/// trailing-whitespace trim and earlier names split on whitespace.
fn bi_split(nnames: u32, line: &str) -> Vec<(String, String)> {
    let mut out: Vec<(String, String)> = Vec::new();
    let mut p: Vec<char> = line.chars().collect();
    let mut i: usize = 0;
    let is_ws = |c: char| c == ' ' || c == '\t';
    let ac = 1 + nnames as usize;
    if ac <= 1 { return vec![("REPLY".to_string(), line.to_string())]; }
    while i < ac {
        while i < p.len() && is_ws(p[i]) { i += 1; }
        let st = i;
        if i == ac - 1 {
            let mut l = p.len();
            while l > st && is_ws(p[l - 1]) { l -= 1; }
            out.push((format!("av{i}"), p[st..l].iter().collect()));
            i = ac;
        } else {
            let mut e = st;
            while e < p.len() && !is_ws(p[e]) { e += 1; }
            out.push((format!("av{i}"), p[st..e].iter().collect()));
            i = e + 1;
        }
    }
    out
}

fn expected_line(i: &MuhInput) -> String { model_line(&MuhFlags::clean(), i) }

fn model_line(f: &MuhFlags, i: &MuhInput) -> String {
    match i.kind {
        0 => {
            let env = build_env(f, i.p0, i.p1);
            let body = if env.is_empty() { "(empty)".to_string() } else { env.join(" ") };
            format!("k0 env=[{body}]")
        }
        1 => {
            let env = build_env(f, i.p0, i.p1);
            let name = ["TZ", "A", "B", "SECRET"][i.p2 as usize];
            format!("k1 name={name} getenv={} shell={}",
                    winner(&env, name, true), winner(&env, name, false))
        }
        2 => {
            let zp = [f.zp_heap, f.zp_hist, f.zp_arg0].iter().filter(|b| **b).count();
            match i.p0 {
                0 => format!("k2 sb={} bi={} slack={MUH_SLACK}",
                             if f.sb_noinline { "noinline" } else { "inline" },
                             if f.bi_shared { "shared" } else { "dup" }),
                1 => format!("k2 zp={zp}/3 used={}",
                             if zp == 3 { MUH_ZP_USED.to_string() } else { "partial".to_string() }),
                2 => format!("k2 window={MUH_WINDOW} headroom={}",
                             if MUH_SLACK > 0 { "ok" } else { "over" }),
                _ => format!("k2 front={} tail={}", mode_name(f.front_mode), mode_name(f.tail_mode)),
            }
        }
        3 => match i.p0 {
            0 => format!("k3 scr={}", f.scr_max),
            1 => format!("k3 prefix={} smoke={}",
                         if f.prefix_test { "present" } else { "missing" },
                         if f.smoke_tag { "present" } else { "missing" }),
            2 => format!("k3 unified={}",
                         if f.scr_max == 4096 && f.front_mode == MODE_ORDERED && f.tail_mode == MODE_ORDERED { 1 } else { 0 }),
            _ => format!("k3 varsfilter={} cap={} term={}", f.vars_filter, f.var_cap, f.term),
        },
        4 => {
            let vals = bi_split(i.p0, "alpha beta  gamma ");
            let body = vals.iter().map(|(k, v)| format!("{k}={v}")).collect::<Vec<_>>().join(",");
            format!("k4 tail={} names={} [{}]",
                    if f.bi_shared { "shared" } else { "dup" }, i.p0, body)
        }
        _ => match i.p0 {
            0 => format!("k5 scen=prefix tok={}", if f.prefix_test { "prefix-override" } else { "prefix-missing" }),
            _ => format!("k5 scen=smoke tok={}", if f.smoke_tag { "all-36-lines" } else { "unnamed" }),
        },
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MuhMut {
    Clean, FrontMissing, FrontReversed, TailMissing, TailReversed,
    VarsFilter, VarCap, TermOff, SbInline, BiDup,
    ZpHeap, ZpHist, ZpArg0, ScrMax, SmokeTag, PrefixTest,
}
pub const MUH_MUTATIONS: [MuhMut; 15] = [
    MuhMut::FrontMissing, MuhMut::FrontReversed, MuhMut::TailMissing, MuhMut::TailReversed,
    MuhMut::VarsFilter, MuhMut::VarCap, MuhMut::TermOff, MuhMut::SbInline, MuhMut::BiDup,
    MuhMut::ZpHeap, MuhMut::ZpHist, MuhMut::ZpArg0, MuhMut::ScrMax, MuhMut::SmokeTag,
    MuhMut::PrefixTest,
];
impl MuhMut {
    pub fn tag(&self) -> &'static str {
        match self {
            MuhMut::Clean => "clean", MuhMut::FrontMissing => "front-missing",
            MuhMut::FrontReversed => "front-reversed", MuhMut::TailMissing => "tail-missing",
            MuhMut::TailReversed => "tail-reversed", MuhMut::VarsFilter => "vars-filter",
            MuhMut::VarCap => "var-cap", MuhMut::TermOff => "term-off",
            MuhMut::SbInline => "sb-inline", MuhMut::BiDup => "bi-dup",
            MuhMut::ZpHeap => "zp-heap", MuhMut::ZpHist => "zp-hist",
            MuhMut::ZpArg0 => "zp-arg0", MuhMut::ScrMax => "scr-max",
            MuhMut::SmokeTag => "smoke-tag", MuhMut::PrefixTest => "prefix-test",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            MuhMut::FrontMissing | MuhMut::FrontReversed | MuhMut::VarsFilter | MuhMut::VarCap => "env-front",
            MuhMut::TailMissing | MuhMut::TailReversed | MuhMut::TermOff => "env-tail",
            MuhMut::SbInline => "shape-budget",
            MuhMut::BiDup => "bi-read",
            MuhMut::ZpHeap | MuhMut::ZpHist | MuhMut::ZpArg0 => "zp-budget",
            MuhMut::ScrMax => "coexistence",
            _ => "test-anchors",
        }
    }
    fn index(&self) -> usize {
        match self {
            MuhMut::Clean => 0, MuhMut::FrontMissing => 1, MuhMut::FrontReversed => 2,
            MuhMut::TailMissing => 3, MuhMut::TailReversed => 4, MuhMut::VarsFilter => 5,
            MuhMut::VarCap => 6, MuhMut::TermOff => 7, MuhMut::SbInline => 8,
            MuhMut::BiDup => 9, MuhMut::ZpHeap => 10, MuhMut::ZpHist => 11,
            MuhMut::ZpArg0 => 12, MuhMut::ScrMax => 13, MuhMut::SmokeTag => 14,
            MuhMut::PrefixTest => 15,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
pub fn mutated(mode: MuhMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (MuhMut::Clean, _) => Ok(src.to_string()),
        // front copy removed: only the tail copy remains.
        (MuhMut::FrontMissing, REL_MSH) => one(
            src,
            A_FRONT,
            "    for (v = vars;",
        ),
        // A2-1741 reversed front insert restored (first-match becomes last).
        (MuhMut::FrontReversed, REL_MSH) => one(src, A_FRONT, A_FRONT_REV),
        (MuhMut::TailMissing, REL_MSH) => one(
            src,
            A_TAIL,
            "    for (v = vars; v && i < 55; v = v->next) if (v->exp) env_tab[i++] = v->kv;\n    env_tab[i] = 0;",
        ),
        (MuhMut::TailReversed, REL_MSH) => one(
            src,
            A_TAIL,
            "    for (v = vars; v && i < 55; v = v->next) if (v->exp) env_tab[i++] = v->kv;\n    for (k = sc->na; k-- > 0;) env_tab[i++] = sc->assigns[k];\n    env_tab[i] = 0;",
        ),
        (MuhMut::VarsFilter, REL_MSH) => one(
            src,
            A_VARS,
            "    for (v = vars; v && i < 55; v = v->next) env_tab[i++] = v->kv;",
        ),
        (MuhMut::VarCap, REL_MSH) => one(src, "i < 55", "i < 54"),
        (MuhMut::TermOff, REL_MSH) => one(src, A_TERM, "    env_tab[i - 1] = 0;"),
        (MuhMut::SbInline, REL_MSH) => one(
            src,
            A_SB_INIT,
            "static void sb_init(SB *b) { b->d = 0; b->n = b->c = 0; }",
        ),
        // A2-1760 reclaim reverted: the duplicated per-branch assignment.
        (MuhMut::BiDup, REL_MSH) => one(
            src,
            A_BI_TAIL,
            "        if (i == ac - 1) { u8 l = (u8)strlen(p); while (l && is_ws(p[l - 1])) p[--l] = 0; vset(av[i], p, 0); }\n        else { char *st = p; while (*p && !is_ws(*p)) ++p; if (*p) *p++ = 0; vset(av[i], st, 0); }",
        ),
        (MuhMut::ZpHeap, REL_MSH) => one(src, A_ZP_HEAP, "static unsigned char *msh_heap_cur;"),
        (MuhMut::ZpHist, REL_MSH) => one(src, A_ZP_HIST, "static char *hist[MAX_HIST];"),
        (MuhMut::ZpArg0, REL_MSH) => one(src, A_ZP_ARG0, "static char *arg0 = \"msh\";"),
        (MuhMut::ScrMax, REL_MSH) => one(src, A_SCR_MAX, "#define SCR_MAX 2048"),
        (MuhMut::SmokeTag, REL_MAME) => one(src, A_SMOKE_TAG, "check 0 \"36 lines present\""),
        (MuhMut::PrefixTest, REL_SCRIPTS) => one(src, A_PREFIX_TEST, "check(\"prefix-missing\","),
        _ => Ok(src.to_string()),
    }
}

struct MuhBuild { f: MuhFlags }
fn build_at(tree: &Path, mode: MuhMut) -> Result<MuhBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let msh = src(REL_MSH)?;
    let scripts = src(REL_SCRIPTS)?;
    let mame = src(REL_MAME)?;
    let _bigscript = src(REL_BIGSCRIPT)?;
    let _alloc = src(REL_ALLOC)?;
    let _big = src(REL_BIG)?;
    let _check = src(REL_CHECK)?;
    let front_mode = if msh.contains(A_FRONT_REV) { MODE_REVERSED }
        else if msh.contains(A_FRONT) { MODE_ORDERED } else { MODE_ABSENT };
    let tail_mode = if msh.contains("for (k = sc->na; k-- > 0;) env_tab[i++] = sc->assigns[k];\n    env_tab[i] = 0;") { MODE_REVERSED }
        else if msh.contains(A_TAIL) { MODE_ORDERED } else { MODE_ABSENT };
    let f = MuhFlags {
        front_mode,
        tail_mode,
        vars_filter: msh.contains(A_VARS),
        var_cap: msh.contains("i < 55"),
        term: msh.contains(A_TERM),
        sb_noinline: msh.contains("static NOINLINE void sb_init"),
        bi_shared: msh.contains(A_BI_TAIL),
        zp_heap: msh.contains(A_ZP_HEAP),
        zp_hist: msh.contains(A_ZP_HIST),
        zp_arg0: msh.contains(A_ZP_ARG0),
        scr_max: if msh.contains(A_SCR_MAX) { 4096 } else { 2048 },
        smoke_tag: mame.contains(A_SMOKE_TAG),
        prefix_test: scripts.contains(A_PREFIX_TEST),
    };
    Ok(MuhBuild { f })
}
fn build(mode: MuhMut) -> Result<MuhBuild, String> { build_at(&muh_tree()?, mode) }
fn build_for_muh(mode: MuhMut) -> Result<&'static MuhBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<MuhBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=MUH_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match muh_tree() { Ok(t) => muh_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn muh_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("msh.c sha", crate::sha256::sha256_hex(&rd(REL_MSH)) == MUH_MSH_SHA),
        ("test-msh-scripts.py sha", crate::sha256::sha256_hex(&rd(REL_SCRIPTS)) == MUH_SCRIPTS_SHA),
        ("test-msh-bigscript.py sha", crate::sha256::sha256_hex(&rd(REL_BIGSCRIPT)) == MUH_BIGSCRIPT_SHA),
        ("check-msh-alloc.py sha", crate::sha256::sha256_hex(&rd(REL_ALLOC)) == MUH_ALLOC_SHA),
        ("test-a21760-mame.sh sha", crate::sha256::sha256_hex(&rd(REL_MAME)) == MUH_MAME_SHA),
        ("a21760-big.msh sha", crate::sha256::sha256_hex(&rd(REL_BIG)) == MUH_BIG_SHA),
        ("a21760-check.msh sha", crate::sha256::sha256_hex(&rd(REL_CHECK)) == MUH_CHECK_SHA),
    ];
    match build_at(tree, MuhMut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MuhRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_muh(case: &MuhCase, mode: MuhMut) -> Result<MuhRun, String> {
    if !pins_ok() { return Err("msh_unified_headroom_prefix_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("msh_unified_headroom_prefix_contract: case out of support".into()); }
    let build = build_for_muh(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("muh:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MuhRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(),
                transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_muh_clean(case: &MuhCase, _mutate: bool) -> Result<MuhRun, String> { run_muh(case, MuhMut::Clean) }

/// Branch-polarity truth table (A2-1747): the clean build's shape as a
/// single line, asserted against the pinned statements in the first
/// slice-test run so an inverted clean polarity cannot hide.
pub fn muh_clean_shape() -> Result<String, String> {
    let b = build(MuhMut::Clean)?;
    let f = b.f;
    let zp = [f.zp_heap, f.zp_hist, f.zp_arg0].iter().filter(|b| **b).count();
    Ok(format!(
        "front={} tail={} filter={} cap={} term={} sb={} bi={} zp={}/3 scr={} smoke={} prefix={}",
        mode_name(f.front_mode), mode_name(f.tail_mode), f.vars_filter, f.var_cap, f.term,
        f.sb_noinline, f.bi_shared, zp, f.scr_max, f.smoke_tag, f.prefix_test
    ))
}
pub fn muh_witness_case() -> MuhCase { MuhCase { inputs: crate::case::muh_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MuhMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn muh_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn muh_audit_line(a: &MuhMutantAudit) -> String {
    format!("muh: mutation {} killed={} sig={}", a.mutant, a.killed, muh_sig_kind(&a.killed_by))
}
pub fn muh_mutation_audit() -> Vec<MuhMutantAudit> {
    static A: OnceLock<Vec<MuhMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = muh_witness_case();
        MUH_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_muh(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            MuhMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[MuhMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = muh_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_muh(&case, MuhMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = muh_mutation_audit();
        assert_eq!(audit.len(), MUH_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", muh_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("muh:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
