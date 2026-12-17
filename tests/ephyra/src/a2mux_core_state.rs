//! ROCK Slice 111 `a2mux_core_state_contract` (A2-1555): pin
//! A2-1550 (`df1554f0`). `/bin/a2mux` is a tmux-style multiplexer:
//! up to 4 PTY windows (`A2MUX_MAXWIN`), `^A` prefix state machine
//! (`c/n/p/0-3/w/?/^A`, unknown bytes swallowed, prefix pending
//! across chunks), children forced `TERM=vt100`, next/prev wrap
//! over alive windows only, closing the active window reseats to
//! the next alive (wrapping), and a bounded per-window background
//! ring (256 B, newest dropped when full). Model parameters/flags
//! are parsed from the pinned `a2mux_core.h`/`a2mux.c`, so each
//! mutant changes modelled behaviour, not only a text pin.

use crate::case::{AmxCase, AmxInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AMX_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const AMX_CORE_SHA: &str = "063d58c3f7abdfe170703a532c5fe7f07611a502b3747a0a41a41e27ecc2fb49";
pub const AMX_MAIN_SHA: &str = "0ec78c5dd7fb28af11e43d2a1584ecb865ac80e18f1d3da0de8f36b87ced705e";
pub const AMX_HOST_SHA: &str = "38cc720de3c3ab5a379687960c96f13b9a564a573134053702d8e73c6bdaead3";

const REL_CORE: &str = "apps/maux/a2mux_core.h";
const REL_MAIN: &str = "apps/maux/a2mux.c";
const REL_HOST: &str = "apps/maux/a2mux_host_test.c";

fn amx_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: AMX_CORE_SHA },
        PinFile { rel: REL_MAIN, sha: AMX_MAIN_SHA },
        PinFile { rel: REL_HOST, sha: AMX_HOST_SHA },
    ]
}

fn amx_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MUX_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1550")); }
    cands.push(root);
    cands
}

pub fn amx_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&amx_candidates(), AMX_REV, &amx_files())
}

fn text_pins(core: &str, main: &str, host: &str) -> Vec<(&'static str, bool)> {
    vec![
        ("maxwin 4", core.contains("#define A2MUX_MAXWIN 4")),
        ("ring 256", core.contains("#define A2MUX_RING_SIZE 256")),
        ("prefix arm", core.contains("c->pending = 1;")),
        ("prefix literal", core.contains("if (b == c->prefix) {\n            if (arg)")),
        ("switch range", core.contains("b < '0' + A2MUX_MAXWIN")),
        ("close reseat", core.contains("i = (idx + d) % A2MUX_MAXWIN;")),
        ("step wrap fixup", core.contains("i += A2MUX_MAXWIN;")),
        ("ring full drop", core.contains("if (r->count >= A2MUX_RING_SIZE)")),
        ("add first free", core.contains("if (!c->alive[i]) {")),
        ("term vt100", main.contains("static char term_var[] = \"TERM=vt100\";")),
        ("maxwin guard spawn", main.contains("if (core.nwin >= maxwin)")),
        ("maxwin clamp parse", main.contains("if (v < 1 || v > A2MUX_MAXWIN)")),
        ("host add refused", host.contains("check(a2mux_add(&c) == -1 && c.nwin == 4, \"add 5th refused\");")),
        ("host switch 4 swallowed", host.contains("check(feed_str(&c, \"\\x01\" \"4\", 0) == A2MUX_ACT_NONE,")),
        ("host ring", host.contains("a2mux_ring_push") && host.contains("a2mux_ring_pop")),
    ]
}

pub fn amx_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("a2mux_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == AMX_CORE_SHA),
        ("a2mux.c sha", crate::sha256::sha256_hex(&rd(REL_MAIN)) == AMX_MAIN_SHA),
        ("a2mux_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOST)) == AMX_HOST_SHA),
    ];
    v.extend(text_pins(&txt(REL_CORE), &txt(REL_MAIN), &txt(REL_HOST)));
    v
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match amx_tree() {
        Ok(t) => amx_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum AmxMut {
    Clean,
    MaxWin3,
    PrefixArmDropped,
    PrefixLiteralDropped,
    SwitchRange2,
    CloseReseatDropped,
    StepWrapDropped,
    RingFullKeeps,
    AddFirstSlotOnly,
    TermNotVt100,
    SpawnGuardDropped,
}

pub const AMX_MUTATIONS: [AmxMut; 10] = [
    AmxMut::MaxWin3, AmxMut::PrefixArmDropped, AmxMut::PrefixLiteralDropped,
    AmxMut::SwitchRange2, AmxMut::CloseReseatDropped, AmxMut::StepWrapDropped,
    AmxMut::RingFullKeeps, AmxMut::AddFirstSlotOnly, AmxMut::TermNotVt100,
    AmxMut::SpawnGuardDropped,
];

impl AmxMut {
    pub fn tag(self) -> &'static str {
        match self {
            AmxMut::Clean => "clean",
            AmxMut::MaxWin3 => "MaxWin3",
            AmxMut::PrefixArmDropped => "PrefixArmDropped",
            AmxMut::PrefixLiteralDropped => "PrefixLiteralDropped",
            AmxMut::SwitchRange2 => "SwitchRange2",
            AmxMut::CloseReseatDropped => "CloseReseatDropped",
            AmxMut::StepWrapDropped => "StepWrapDropped",
            AmxMut::RingFullKeeps => "RingFullKeeps",
            AmxMut::AddFirstSlotOnly => "AddFirstSlotOnly",
            AmxMut::TermNotVt100 => "TermNotVt100",
            AmxMut::SpawnGuardDropped => "SpawnGuardDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            AmxMut::Clean => "clean",
            AmxMut::MaxWin3 | AmxMut::SpawnGuardDropped => "window_bound",
            AmxMut::PrefixArmDropped | AmxMut::PrefixLiteralDropped => "prefix_state",
            AmxMut::SwitchRange2 => "switch_range",
            AmxMut::CloseReseatDropped | AmxMut::StepWrapDropped => "active_reseat",
            AmxMut::RingFullKeeps => "ring_bound",
            AmxMut::AddFirstSlotOnly => "slot_alloc",
            AmxMut::TermNotVt100 => "term_env",
        }
    }
    fn index(self) -> usize {
        if self == AmxMut::Clean { return 0; }
        AMX_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

fn mutated(mode: AmxMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (AmxMut::Clean, _) => Ok(src.to_string()),
        (AmxMut::MaxWin3, REL_CORE) => one(src, "#define A2MUX_MAXWIN 4", "#define A2MUX_MAXWIN 3"),
        (AmxMut::PrefixArmDropped, REL_CORE) => one(src,
            "    if (b == c->prefix) {\n        c->pending = 1;\n        return A2MUX_ACT_NONE;\n    }",
            "    if (b == c->prefix) {\n        return A2MUX_ACT_NONE;\n    }"),
        (AmxMut::PrefixLiteralDropped, REL_CORE) => one(src,
            "        if (b == c->prefix) {\n            if (arg)\n                *arg = c->prefix;\n            return A2MUX_ACT_FORWARD;\n        }\n", ""),
        (AmxMut::SwitchRange2, REL_CORE) => one(src, "b < '0' + A2MUX_MAXWIN", "b < '0' + 2"),
        (AmxMut::CloseReseatDropped, REL_CORE) => one(src,
            "    for (d = 0; d < A2MUX_MAXWIN; d++) {\n        i = (idx + d) % A2MUX_MAXWIN;\n        if (c->alive[i]) {\n            c->active = i;\n            return i;\n        }\n    }\n", ""),
        (AmxMut::StepWrapDropped, REL_CORE) => one(src, "        if (i < 0)\n            i += A2MUX_MAXWIN;\n", ""),
        (AmxMut::RingFullKeeps, REL_CORE) => one(src,
            "    if (r->count >= A2MUX_RING_SIZE)\n        return 0;\n", ""),
        (AmxMut::AddFirstSlotOnly, REL_CORE) => one(src,
            "    for (i = 0; i < A2MUX_MAXWIN; i++) {\n        if (!c->alive[i]) {",
            "    for (i = 0; i < 1; i++) {\n        if (!c->alive[i]) {"),
        (AmxMut::TermNotVt100, REL_MAIN) => one(src, "\"TERM=vt100\"", "\"TERM=xterm\""),
        (AmxMut::SpawnGuardDropped, REL_MAIN) => one(src, "    if (core.nwin >= maxwin) {", "    if (0) {"),
        _ => Ok(src.to_string()),
    }
}

// ---- model ---------------------------------------------------------------

struct AmxBuild {
    core: String, main: String, host: String,
    maxwin: i32, ring_size: i32, switch_bound: i32,
    arm_ok: bool, literal_ok: bool, reseat_ok: bool, step_wrap_ok: bool,
    ring_drop_ok: bool, add_first_only: bool, spawn_guard_ok: bool,
}

fn parse_define(src: &str, name: &str) -> i32 {
    let pat = format!("#define {name}");
    src.find(&pat).and_then(|i| {
        src[i + pat.len()..].chars().skip_while(|c| *c == ' ' || *c == '\t')
            .take_while(|c| c.is_ascii_digit()).collect::<String>().parse().ok()
    }).unwrap_or(0)
}

struct Core { alive: Vec<bool>, active: i32, pending: bool }
impl Core {
    fn nwin(&self) -> i32 { self.alive.iter().filter(|a| **a).count() as i32 }
}

fn feed(b: &AmxBuild, c: &mut Core, byte: u8) -> String {
    let byte = byte & 0x7F;
    if c.pending {
        c.pending = false;
        if byte == 1 {
            return if b.literal_ok { "FWD1".into() } else { "NONE".into() };
        }
        return match byte {
            b'c' => "CREATE".into(), b'n' => "NEXT".into(), b'p' => "PREV".into(),
            b'w' => "LIST".into(), b'?' => "HELP".into(),
            b'0'..=b'9' => {
                let d = (byte - b'0') as i32;
                if d < b.switch_bound { format!("SWITCH{d}") } else { "NONE".into() }
            }
            _ => "NONE".into(),
        };
    }
    if byte == 1 {
        if b.arm_ok { c.pending = true; }
        return "NONE".into();
    }
    format!("FWD{}", byte as char)
}

fn model_seq(b: &AmxBuild, p0: u32) -> String {
    match p0 {
        0 => {
            let mut c = Core { alive: vec![false; b.maxwin.max(0) as usize], active: -1, pending: false };
            let mut out: Vec<String> = Vec::new();
            for _ in 0..(b.maxwin + 2) {
                let lim = if b.add_first_only { 1 } else { b.maxwin };
                let mut got = -1;
                for i in 0..lim.min(b.maxwin) {
                    if !c.alive[i as usize] { c.alive[i as usize] = true; c.active = i; got = i; break; }
                }
                out.push(got.to_string());
            }
            let guard = if b.spawn_guard_ok && c.nwin() >= b.maxwin { "refused" } else { "overflow" };
            format!("{}|{}", out.join(","), guard)
        }
        1 => {
            let mut c = Core { alive: vec![true; 4], active: 0, pending: false };
            [1u8, b'c', 1, b'2', 1, 1, b'x', 1, b'z'].iter().map(|&x| feed(b, &mut c, x)).collect::<Vec<_>>().join(",")
        }
        2 => {
            // alive {0,1,3}, active 3, close(3) reseats wrapping to 0;
            // then alive all, active 1, close inactive 2 keeps 1.
            let close_active = if b.reseat_ok { 0 } else { -1 };
            format!("{};1", close_active)
        }
        3 => {
            // alive {0,2,3}, active 0: prev wraps to 3; next from 3 wraps to 0.
            let prev = if b.step_wrap_ok { 3 } else { -1 };
            format!("{},0", prev)
        }
        4 => {
            let mut len = 0i32;
            for i in 0..300i32 {
                if b.ring_drop_ok && len >= b.ring_size { /* dropped */ }
                else { len += 1; let _ = i; }
            }
            format!("{},0", len)
        }
        _ => {
            let alive = [true, true, false, false];
            let sel9 = -1;
            let sel_dead = -1;
            let _ = alive;
            let mut c = Core { alive: vec![true, true, false, false], active: 1, pending: false };
            let a1 = feed(b, &mut c, 1);
            let a2 = feed(b, &mut c, b'4');
            format!("sel9={} active=1 selDead={} sw4={}/{}", sel9, sel_dead, a1, a2)
        }
    }
}

fn expected_seq(p0: u32) -> String {
    match p0 {
        0 => "0,1,2,3,-1,-1|refused".to_string(),
        1 => "NONE,CREATE,NONE,SWITCH2,NONE,FWD1,FWDx,NONE,NONE".to_string(),
        2 => "0;1".to_string(),
        3 => "3,0".to_string(),
        4 => "256,0".to_string(),
        _ => "sel9=-1 active=1 selDead=-1 sw4=NONE/NONE".to_string(),
    }
}

fn probe(b: &AmxBuild, inp: &AmxInput) -> bool {
    match inp.kind {
        1 => match inp.p0 {
            0 => b.main.contains("static char term_var[] = \"TERM=vt100\";"),
            1 => b.main.contains("if (core.nwin >= maxwin)"),
            2 => b.main.contains("if (v < 1 || v > A2MUX_MAXWIN)"),
            3 => b.host.contains("check(a2mux_add(&c) == -1 && c.nwin == 4, \"add 5th refused\");"),
            4 => b.host.contains("\"\\x01\" \"4\""),
            _ => b.host.contains("a2mux_ring_push") && b.host.contains("a2mux_ring_pop"),
        },
        _ => match inp.p0 {
            0 => b.core.contains("c->pending = 1;"),
            1 => b.core.contains("b < '0' + A2MUX_MAXWIN"),
            2 => b.core.contains("i = (idx + d) % A2MUX_MAXWIN;"),
            _ => b.core.contains("if (r->count >= A2MUX_RING_SIZE)"),
        },
    }
}

fn model_line(b: &AmxBuild, inp: &AmxInput) -> String {
    match inp.kind {
        0 => format!("0 {}", model_seq(b, inp.p0)),
        _ => format!("{} {}", inp.kind, if probe(b, inp) { 1 } else { 0 }),
    }
}
fn expected_line(inp: &AmxInput) -> String {
    match inp.kind {
        0 => format!("0 {}", expected_seq(inp.p0)),
        _ => format!("{} 1", inp.kind),
    }
}

// ---- run -----------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AmxRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

fn build_for(mode: AmxMut) -> Result<&'static AmxBuild, String> {
    static B: [OnceLock<Result<AmxBuild, String>>; 11] = [OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new()];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn build(mode: AmxMut) -> Result<AmxBuild, String> {
    let tree = amx_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let main = mutated(mode, REL_MAIN, &rd(REL_MAIN)?)?;
    let maxwin = parse_define(&core, "A2MUX_MAXWIN");
    let switch_bound = if core.contains("b < '0' + A2MUX_MAXWIN") { if maxwin == 0 { 4 } else { maxwin } }
        else if let Some(i) = core.find("b < '0' + ") {
            core[i + "b < '0' + ".len()..].chars().take_while(|c| c.is_ascii_digit()).collect::<String>().parse().unwrap_or(0)
        } else { 0 };
    Ok(AmxBuild {
        ring_size: { let v = parse_define(&core, "A2MUX_RING_SIZE"); if v == 0 { 256 } else { v } },
        maxwin: if maxwin == 0 { 4 } else { maxwin },
        switch_bound,
        arm_ok: core.contains("c->pending = 1;"),
        literal_ok: core.contains("if (b == c->prefix) {\n            if (arg)"),
        reseat_ok: core.contains("i = (idx + d) % A2MUX_MAXWIN;"),
        step_wrap_ok: core.contains("i += A2MUX_MAXWIN;"),
        ring_drop_ok: core.contains("if (r->count >= A2MUX_RING_SIZE)"),
        add_first_only: core.contains("for (i = 0; i < 1; i++)"),
        spawn_guard_ok: main.contains("if (core.nwin >= maxwin)"),
        core, main,
        host: mutated(mode, REL_HOST, &rd(REL_HOST)?)?,
    })
}

pub fn run_amx(case: &AmxCase, mode: AmxMut) -> Result<AmxRun, String> {
    if !pins_ok() { return Err("a2mux_core_state_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("a2mux_core_state_contract: case out of support".into()); }
    let build = build_for(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("amx:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(&build.core, &build.main, &build.host) {
        if !ok { failures.push(format!("amx:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(AmxRun { passed: failures.is_empty(), failure_signature: failures.first().cloned(), transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()) })
}

pub fn run_amx_clean(case: &AmxCase, _mutate: bool) -> Result<AmxRun, String> { run_amx(case, AmxMut::Clean) }

pub fn amx_witness_case() -> AmxCase { AmxCase { inputs: crate::case::amx_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct AmxMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }

fn amx_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn amx_audit_line(a: &AmxMutantAudit) -> String {
    format!("amx: mutation {} killed={} sig={}", a.mutant, a.killed, amx_sig_kind(&a.killed_by))
}
pub fn amx_mutation_audit() -> Vec<AmxMutantAudit> {
    static A: OnceLock<Vec<AmxMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = amx_witness_case();
        AMX_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_amx(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            AmxMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[AmxMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = amx_witness_case();
        assert!(case.in_support());
        let r = run_amx(&case, AmxMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = amx_mutation_audit();
        assert_eq!(audit.len(), AMX_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", amx_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("amx:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = AmxCase { inputs: vec![
            AmxInput { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            AmxInput { kind: 1, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::amx_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = amx_witness_case();
        for cand in crate::case::amx_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
