//! ROCK Slice 162 `headroom_wave17_oz_recipe_sweep_contract`
//! (A2-1761): pin A2-1756 (`11e27cf0`, wave 17: recipe-only `-Oz`
//! sweep, zero source edits). Per-key observables: the six new
//! `-Oz` Makefile rules (iotop/route/jq/spflash/cogsctl/blkbench)
//! with their matched `-Os`/`-Oz` sizes from playbook row 58
//! (total −27,806 B), each rule's prerequisite list, and the
//! playbook row itself. Mutants anchor on pinned lines (count
//! == 1 verified); each dies by a model-line mismatch whose
//! fallback emits the mutant's literal bytes.
use crate::case::{W17Case, W17Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const W17_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const W17_MAKE_SHA: &str = "9b5a988647e7cba9c4a2498c0dd74cf8c6370f0be3df6c03ca57a05ac5929a8c";
pub const W17_PLAY_SHA: &str = "361cdb601ed0c1c4b6bd601afd3174fc02b64aa562fda20c6317b57cc893ddff";

const REL_MAKE: &str = "Makefile";
const REL_PLAY: &str = "docs/architecture/maux-optimization-playbook.md";

fn w17_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_MAKE, sha: W17_MAKE_SHA }, PinFile { rel: REL_PLAY, sha: W17_PLAY_SHA },
    ]
}
fn w17_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_W17_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1756")); }
    cands.push(root);
    cands
}
pub fn w17_tree() -> Result<PathBuf, String> { crate::pin_tree::resolve_pinned_tree(&w17_candidates(), W17_REV, &w17_files()) }

#[derive(Clone, Copy)]
pub struct W17Flags {
    pub oz_iotop: bool, pub oz_route: bool, pub oz_jq: bool,
    pub oz_spflash: bool, pub oz_cogsctl: bool, pub oz_blkbench: bool,
    pub dep_iotop: bool, pub dep_route: bool, pub dep_jq: bool,
    pub dep_spflash: bool, pub dep_cogsctl: bool, pub dep_blkbench: bool,
    pub play_58: bool,
}
impl W17Flags {
    pub fn clean() -> Self { Self {
        oz_iotop: true, oz_route: true, oz_jq: true,
        oz_spflash: true, oz_cogsctl: true, oz_blkbench: true,
        dep_iotop: true, dep_route: true, dep_jq: true,
        dep_spflash: true, dep_cogsctl: true, dep_blkbench: true,
        play_58: true,
    } }
}

fn tool_row(p: u32) -> (&'static str, u32, u32) {
    // (name, -Os size, -Oz size) from playbook row 58.
    [("iotop", 27520u32, 18975u32), ("route", 25663, 19474), ("jq", 30801, 25877),
     ("spflash", 23370, 20329), ("cogsctl", 32445, 29645), ("blkbench", 14578, 12271)][p as usize]
}
fn oz_on(f: &W17Flags, tool: u32) -> bool {
    match tool {
        0 => f.oz_iotop, 1 => f.oz_route, 2 => f.oz_jq,
        3 => f.oz_spflash, 4 => f.oz_cogsctl, _ => f.oz_blkbench,
    }
}
fn dep_on(f: &W17Flags, tool: u32) -> bool {
    match tool {
        0 => f.dep_iotop, 1 => f.dep_route, 2 => f.dep_jq,
        3 => f.dep_spflash, 4 => f.dep_cogsctl, _ => f.dep_blkbench,
    }
}
fn expected_line(i: &W17Input) -> String { model_line(&W17Flags::clean(), i) }

fn model_line(f: &W17Flags, i: &W17Input) -> String {
    match i.kind {
        0 => {
            let (name, os_size, oz_size) = tool_row(i.p0);
            let size = if oz_on(f, i.p0) { oz_size } else { os_size };
            format!("k0 tool={name} size={size} delta={}", os_size - size)
        }
        1 => {
            let mut total = 0u32;
            for t in 0..6u32 {
                let (_, os_size, oz_size) = tool_row(t);
                if oz_on(f, t) { total += os_size - oz_size; }
            }
            format!("k1 total_delta={total}")
        }
        2 => {
            let (name, _, _) = tool_row(i.p0);
            let dep = if dep_on(f, i.p0) { "libmaux" } else { "none" };
            format!("k2 tool={name} dep={dep}")
        }
        _ => {
            let tok = if f.play_58 { "row58-wave17" } else { "row58-bad" };
            format!("k3 scen={} tok={tok}", i.p0)
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum W17Mut {
    Clean, OzIotop, OzRoute, OzJq, OzSpflash, OzCogsctl, OzBlkbench,
    DepIotop, DepRoute, DepJq, DepSpflash, DepCogsctl, DepBlkbench, Play58,
}
pub const W17_MUTATIONS: [W17Mut; 13] = [
    W17Mut::OzIotop, W17Mut::OzRoute, W17Mut::OzJq, W17Mut::OzSpflash,
    W17Mut::OzCogsctl, W17Mut::OzBlkbench, W17Mut::DepIotop, W17Mut::DepRoute,
    W17Mut::DepJq, W17Mut::DepSpflash, W17Mut::DepCogsctl, W17Mut::DepBlkbench,
    W17Mut::Play58,
];
impl W17Mut {
    pub fn tag(&self) -> &'static str {
        match self {
            W17Mut::Clean => "clean", W17Mut::OzIotop => "oz-iotop", W17Mut::OzRoute => "oz-route",
            W17Mut::OzJq => "oz-jq", W17Mut::OzSpflash => "oz-spflash", W17Mut::OzCogsctl => "oz-cogsctl",
            W17Mut::OzBlkbench => "oz-blkbench", W17Mut::DepIotop => "dep-iotop", W17Mut::DepRoute => "dep-route",
            W17Mut::DepJq => "dep-jq", W17Mut::DepSpflash => "dep-spflash", W17Mut::DepCogsctl => "dep-cogsctl",
            W17Mut::DepBlkbench => "dep-blkbench", W17Mut::Play58 => "play58",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            W17Mut::OzIotop | W17Mut::OzRoute | W17Mut::OzJq | W17Mut::OzSpflash | W17Mut::OzCogsctl | W17Mut::OzBlkbench => "oz-recipe",
            W17Mut::Play58 => "playbook",
            _ => "prereq-deps",
        }
    }
    fn index(&self) -> usize {
        match self {
            W17Mut::Clean => 0, W17Mut::OzIotop => 1, W17Mut::OzRoute => 2, W17Mut::OzJq => 3,
            W17Mut::OzSpflash => 4, W17Mut::OzCogsctl => 5, W17Mut::OzBlkbench => 6,
            W17Mut::DepIotop => 7, W17Mut::DepRoute => 8, W17Mut::DepJq => 9, W17Mut::DepSpflash => 10,
            W17Mut::DepCogsctl => 11, W17Mut::DepBlkbench => 12, W17Mut::Play58 => 13,
        }
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 { return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count())); }
    Ok(src.replacen(old, new, 1))
}
fn oz_block(tool: &str) -> String {
    format!("$(BIN)/maux-llvm/{tool}.bin:")
}
pub fn mutated(mode: W17Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (W17Mut::Clean, _) => Ok(src.to_string()),
        (W17Mut::OzIotop, REL_MAKE) => one(src, "$(BIN)/maux-llvm/iotop.bin: apps/maux/iotop.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<", "$(BIN)/maux-llvm/iotop.bin: apps/maux/iotop.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<"),
        (W17Mut::OzRoute, REL_MAKE) => one(src, "$(BIN)/maux-llvm/route.bin: apps/maux/route.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<", "$(BIN)/maux-llvm/route.bin: apps/maux/route.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<"),
        (W17Mut::OzJq, REL_MAKE) => one(src, "$(BIN)/maux-llvm/jq.bin: apps/maux/jq.c apps/maux/jq_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<", "$(BIN)/maux-llvm/jq.bin: apps/maux/jq.c apps/maux/jq_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<"),
        (W17Mut::OzSpflash, REL_MAKE) => one(src, "$(BIN)/maux-llvm/spflash.bin: apps/maux/spflash.c apps/maux/spflash_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<", "$(BIN)/maux-llvm/spflash.bin: apps/maux/spflash.c apps/maux/spflash_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<"),
        (W17Mut::OzCogsctl, REL_MAKE) => one(src, "$(BIN)/maux-llvm/cogsctl.bin: apps/maux/cogsctl.c apps/maux/cogsctl_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<", "$(BIN)/maux-llvm/cogsctl.bin: apps/maux/cogsctl.c apps/maux/cogsctl_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<"),
        (W17Mut::OzBlkbench, REL_MAKE) => one(src, "$(BIN)/maux-llvm/blkbench.bin: apps/maux/blkbench.c apps/maux/blkbench_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Oz -Wl,-Map=$(@:.bin=.map) -o $@ $<", "$(BIN)/maux-llvm/blkbench.bin: apps/maux/blkbench.c apps/maux/blkbench_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a $(MAUX_SDK)/crt0.o sdk/maux/llvm-mos/link.ld $(MAUX_LLVM)\n\t@mkdir -p $(@D)\n\t$(MAUX_LLVM) -Os -Wl,-Map=$(@:.bin=.map) -o $@ $<"),
        (W17Mut::DepIotop, REL_MAKE) => one(src, "$(BIN)/maux-llvm/iotop.bin: apps/maux/iotop.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a", "$(BIN)/maux-llvm/iotop.bin: apps/maux/iotop.c $(MAUX_APP_HDRS)"),
        (W17Mut::DepRoute, REL_MAKE) => one(src, "$(BIN)/maux-llvm/route.bin: apps/maux/route.c $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a", "$(BIN)/maux-llvm/route.bin: apps/maux/route.c $(MAUX_APP_HDRS)"),
        (W17Mut::DepJq, REL_MAKE) => one(src, "$(BIN)/maux-llvm/jq.bin: apps/maux/jq.c apps/maux/jq_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a", "$(BIN)/maux-llvm/jq.bin: apps/maux/jq.c apps/maux/jq_core.h $(MAUX_APP_HDRS)"),
        (W17Mut::DepSpflash, REL_MAKE) => one(src, "$(BIN)/maux-llvm/spflash.bin: apps/maux/spflash.c apps/maux/spflash_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a", "$(BIN)/maux-llvm/spflash.bin: apps/maux/spflash.c apps/maux/spflash_core.h $(MAUX_APP_HDRS)"),
        (W17Mut::DepCogsctl, REL_MAKE) => one(src, "$(BIN)/maux-llvm/cogsctl.bin: apps/maux/cogsctl.c apps/maux/cogsctl_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a", "$(BIN)/maux-llvm/cogsctl.bin: apps/maux/cogsctl.c apps/maux/cogsctl_core.h $(MAUX_APP_HDRS)"),
        (W17Mut::DepBlkbench, REL_MAKE) => one(src, "$(BIN)/maux-llvm/blkbench.bin: apps/maux/blkbench.c apps/maux/blkbench_core.h $(MAUX_APP_HDRS) $(MAUX_SDK)/libmaux.a", "$(BIN)/maux-llvm/blkbench.bin: apps/maux/blkbench.c apps/maux/blkbench_core.h $(MAUX_APP_HDRS)"),
        (W17Mut::Play58, REL_PLAY) => one(src, "| 58 | **Wave-17 closing", "| 58 | **Wave-16 closing"),
        _ => Ok(src.to_string()),
    }
}

struct W17Build { f: W17Flags }
fn build_at(tree: &Path, mode: W17Mut) -> Result<W17Build, String> {
    let rd = |rel: &str| -> Result<String, String> { std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}")) };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let make = src(REL_MAKE)?; let play = src(REL_PLAY)?;
    let has_pair = |t: &str| {
        let blk = format!("$(BIN)/maux-llvm/{t}.bin:");
        let mut lines = make.lines();
        let mut found = false;
        while let Some(l) = lines.next() {
            if l.starts_with(&blk) {
                let _hdr = l;
                let _mkdir = lines.next();
                if let Some(recipe) = lines.next() { found = recipe.contains("-Oz"); }
                break;
            }
        }
        found
    };
    let dep = |t: &str| {
        make.lines().any(|l| l.starts_with(&format!("$(BIN)/maux-llvm/{t}.bin:")) && l.contains("$(MAUX_SDK)/libmaux.a"))
    };
    let f = W17Flags {
        oz_iotop: has_pair("iotop"), oz_route: has_pair("route"),
        oz_jq: has_pair("jq"), oz_spflash: has_pair("spflash"),
        oz_cogsctl: has_pair("cogsctl"), oz_blkbench: has_pair("blkbench"),
        dep_iotop: dep("iotop"), dep_route: dep("route"), dep_jq: dep("jq"),
        dep_spflash: dep("spflash"), dep_cogsctl: dep("cogsctl"), dep_blkbench: dep("blkbench"),
        play_58: play.contains("| 58 | **Wave-17 closing"),
    };
    Ok(W17Build { f })
}
fn build(mode: W17Mut) -> Result<W17Build, String> { build_at(&w17_tree()?, mode) }
fn build_for_w17(mode: W17Mut) -> Result<&'static W17Build, String> {
    static B: OnceLock<Vec<OnceLock<Result<W17Build, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=W17_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match w17_tree() { Ok(t) => w17_pins(&t).iter().all(|(_, ok)| *ok), Err(_) => false })
}
pub fn w17_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("Makefile sha", crate::sha256::sha256_hex(&rd(REL_MAKE)) == W17_MAKE_SHA),
        ("maux-optimization-playbook.md sha", crate::sha256::sha256_hex(&rd(REL_PLAY)) == W17_PLAY_SHA),
    ];
    match build_at(tree, W17Mut::Clean) { Ok(_) => v.push(("build", true)), Err(_) => v.push(("build", false)) }
    v
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W17Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
pub fn run_w17(case: &W17Case, mode: W17Mut) -> Result<W17Run, String> {
    if !pins_ok() { return Err("headroom_wave17_oz_recipe_sweep_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("headroom_wave17_oz_recipe_sweep_contract: case out of support".into()); }
    let build = build_for_w17(mode)?;
    let mut failures: Vec<String> = Vec::new(); let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, inp); let e = expected_line(inp);
        if e != g { failures.push(format!("w17:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(W17Run { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}
pub fn run_w17_clean(case: &W17Case, _mutate: bool) -> Result<W17Run, String> { run_w17(case, W17Mut::Clean) }
pub fn w17_witness_case() -> W17Case { W17Case { inputs: crate::case::w17_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct W17MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn w17_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn w17_audit_line(a: &W17MutantAudit) -> String { format!("w17: mutation {} killed={} sig={}", a.mutant, a.killed, w17_sig_kind(&a.killed_by)) }
pub fn w17_mutation_audit() -> Vec<W17MutantAudit> {
    static A: OnceLock<Vec<W17MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = w17_witness_case();
        W17_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_w17(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            W17MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[W17MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = w17_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_w17(&case, W17Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = w17_mutation_audit();
        assert_eq!(audit.len(), W17_MUTATIONS.len());
        assert!(audit.len() >= 12);
        for a in &audit {
            eprintln!("{}", w17_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("w17:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 3, "families: {families:?}");
    }
}
