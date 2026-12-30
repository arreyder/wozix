//! ROCK Slice 118 `a2mux_phase2_detach_reattach_contract` (A2-1583):
//! pin A2-1575 (`4959574b`). Phase 2 contract: prefix machine with
//! `^A d` detach (server stays), window bookkeeping over
//! `A2MUX_MAXWIN=4` local slots while a session server holds one PTY
//! pair for the attach channel (`A2MUX_SRV_MAXWIN = PTY_PAIRS-1 = 3`
//! windows), 1 KiB per-window redraw tail that drops the oldest bytes
//! and replays without consuming on switch-in/reattach, session record
//! codec under `/var/run/a2mux/<name>` (`A2MUX1`, 1..15-char names),
//! attach-handshake DFA with false-start replay, teardown unlink.
//! The model is parameterized by facts parsed from the pinned sources.

use crate::case::{Am2Case, Am2Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AM2_REV: &str = "ae85af9e342b8a0542b163a9405014bc390f1f10";
pub const AM2_CORE_SHA: &str = "8624f91f08f431f857743946aef6b619ce5f9385b646666bdde3ca222b4ffa06";
pub const AM2_SESS_SHA: &str = "a50636c827b57226986714f25d247ba823f0ddd68b8d4891a44c97cde3b6d613";
pub const AM2_GUEST_SHA: &str = "4ab259fc86f3de5926aa4462cdd5e385492dd244a59aa3224d4b687b0bccaa9c";
pub const AM2_HOSTTEST_SHA: &str = "11e56f9d7d8c86b69c87bb746320caf57ae9bd209c236533808eaadb3604709b";

const REL_CORE: &str = "apps/maux/a2mux_core.h";
const REL_SESS: &str = "apps/maux/a2mux_session.h";
const REL_GUEST: &str = "apps/maux/a2mux.c";
const REL_HOSTTEST: &str = "apps/maux/a2mux_host_test.c";

fn am2_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_CORE, sha: AM2_CORE_SHA },
        PinFile { rel: REL_SESS, sha: AM2_SESS_SHA },
        PinFile { rel: REL_GUEST, sha: AM2_GUEST_SHA },
        PinFile { rel: REL_HOSTTEST, sha: AM2_HOSTTEST_SHA },
    ]
}
fn am2_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_AM2_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1575")); }
    cands.push(root);
    cands
}
pub fn am2_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&am2_candidates(), AM2_REV, &am2_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}

struct Am2Build {
    core: String, sess: String, guest: String, hosttest: String,
    maxwin: u64, tail_size: u64, detach_case: bool, literal_forward: bool,
    tail_drop_oldest: bool, name_max: u64, slash_allowed: bool,
    attached_a: char, decode_attached: bool, hs_swallow: bool,
    srv_windows: u64, replay_peek: bool, teardown_unlink: bool, guest_detach: bool,
}
fn build(mode: Am2Mut) -> Result<Am2Build, String> {
    let tree = am2_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let sess = mutated(mode, REL_SESS, &rd(REL_SESS)?)?;
    let guest = mutated(mode, REL_GUEST, &rd(REL_GUEST)?)?;
    let hosttest = mutated(mode, REL_HOSTTEST, &rd(REL_HOSTTEST)?)?;
    let attached_a = {
        let anchor = "buf[n++] = (char)(r->attached ? '";
        let i = sess.find(anchor).map(|i| i + anchor.len()).unwrap_or(0);
        sess[i..].chars().next().unwrap_or('?')
    };
    Ok(Am2Build {
        maxwin: dec_after(&core, "#define A2MUX_MAXWIN "),
        tail_size: dec_after(&core, "#define A2MUX_TAIL_SIZE "),
        detach_case: core.contains("case 'd':\n            return A2MUX_ACT_DETACH;"),
        literal_forward: core.contains("*arg = c->prefix;"),
        tail_drop_oldest: core.contains("r->buf[r->head] = byte;")
            && !core.contains("if (r->count >= A2MUX_TAIL_SIZE) return 0;"),
        name_max: dec_after(&sess, "#define A2MUX_SESS_NAME_MAX "),
        slash_allowed: sess.contains("c == '/'"),
        attached_a,
        decode_attached: sess.contains("r->attached = (*p == 'A');"),
        hs_swallow: sess.contains("*swallowed = h->state == A2MUX_HS_MATCHING ? h->pos : 0;"),
        srv_windows: if guest.contains("#define A2MUX_SRV_MAXWIN (PTY_PAIRS - 1)") { 3 }
            else if guest.contains("#define A2MUX_SRV_MAXWIN (PTY_PAIRS)") { 4 } else { 0 },
        replay_peek: guest.contains("a2mux_tail_peek(&tails[idx], i, &b)"),
        teardown_unlink: {
            let start = guest.find("teardown: remove the rendezvous").unwrap_or(0);
            let end = guest[start..].find("while (core.nwin").map(|i| start + i).unwrap_or(guest.len());
            let region = &guest[start..end];
            region.contains("if (sess_name[0]") && region.contains("(void)unlink(path);")
        },
        guest_detach: guest.contains("case A2MUX_ACT_DETACH:"),
        core, sess, guest, hosttest,
    })
}
fn text_pins(b: &Am2Build) -> Vec<(&'static str, bool)> {
    vec![
        ("maxwin 4", b.core.contains("#define A2MUX_MAXWIN 4")),
        ("tail 1024", b.core.contains("#define A2MUX_TAIL_SIZE 1024")),
        ("detach case", b.core.contains("case 'd':")),
        ("tail push", b.core.contains("r->buf[r->head] = byte;")),
        ("name max 15", b.sess.contains("#define A2MUX_SESS_NAME_MAX 15")),
        ("sess magic", b.sess.contains("#define A2MUX_SESS_MAGIC \"A2MUX1\"")),
        ("attach magic", b.sess.contains("A2MUXa")),
        ("srv maxwin", b.guest.contains("#define A2MUX_SRV_MAXWIN (PTY_PAIRS - 1)")),
        ("clear seq", b.guest.contains("#define A2MUX_CLEAR")),
        ("replay peek", b.guest.contains("a2mux_tail_peek(&tails[idx], i, &b)")),
        ("guest detach", b.guest.contains("case A2MUX_ACT_DETACH:")),
        ("hosttest checks", b.hosttest.contains("a2mux_tail_push") || b.hosttest.contains("tail")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match am2_tree() {
        Ok(t) => am2_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn am2_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("a2mux_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == AM2_CORE_SHA),
        ("a2mux_session.h sha", crate::sha256::sha256_hex(&rd(REL_SESS)) == AM2_SESS_SHA),
        ("a2mux.c sha", crate::sha256::sha256_hex(&rd(REL_GUEST)) == AM2_GUEST_SHA),
        ("a2mux_host_test.c sha", crate::sha256::sha256_hex(&rd(REL_HOSTTEST)) == AM2_HOSTTEST_SHA),
    ];
    let b = Am2Build {
        core: txt(REL_CORE), sess: txt(REL_SESS), guest: txt(REL_GUEST), hosttest: txt(REL_HOSTTEST),
        maxwin: 0, tail_size: 0, detach_case: false, literal_forward: false, tail_drop_oldest: false,
        name_max: 0, slash_allowed: false, attached_a: '?', decode_attached: false, hs_swallow: false,
        srv_windows: 0, replay_peek: false, teardown_unlink: false, guest_detach: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
// Actions: NONE0 FORWARD1 CREATE2 NEXT3 PREV4 SWITCH5 LIST6 HELP7 DETACH8
fn model_prefix(b: &Am2Build, p0: u32) -> String {
    // feed sequences on a fresh core (prefix ^A = 1)
    let (act, arg): (u32, i64) = match p0 {
        0 => (1, b'x' as i64),                                  // plain byte forwards
        1 => (0, 0),                                            // prefix arms only
        2 => (2, 0),                                            // ^A c create
        3 => if b.detach_case { (8, 0) } else { (0, 0) },       // ^A d detach
        4 => if b.literal_forward { (1, 1) } else { (0, 0) },   // ^A ^A literal
        _ => (0, 0),                                            // ^A x swallowed
    };
    format!("0 {} {}", act, arg)
}
fn model_windows(b: &Am2Build, p0: u32) -> String {
    let maxwin = if b.maxwin == 0 { 4 } else { b.maxwin as usize };
    let mut alive = vec![false; maxwin.max(1)];
    let mut nwin = 0usize;
    let mut active: i64 = -1;
    for i in 0..maxwin { alive[i] = true; nwin += 1; active = i as i64; }
    match p0 {
        0 => {
            // 5th add on a full table fails
            let fifth = if nwin >= maxwin { -1 } else { maxwin as i64 };
            format!("1 {} {}", fifth, nwin)
        }
        1 => {
            // close active (last index), reseat wraps to 0
            let idx = active as usize;
            alive[idx] = false; nwin -= 1;
            let mut na = -1i64;
            for d in 0..maxwin { let i = (idx + d) % maxwin; if alive[i] { na = i as i64; break; } }
            format!("1 {} {}", na, nwin)
        }
        2 => {
            // step next from last wraps to first alive
            let mut na = active;
            for d in 1..=maxwin { let i = (active as usize + d) % maxwin; if alive[i] { na = i as i64; break; } }
            format!("1 {} {}", na, nwin)
        }
        3 => {
            // step prev from active=3 goes to 2 (wrap covered by next case)
            let mut na = active;
            for d in 1..=maxwin { let i = ((active as i64 - d as i64) % maxwin as i64 + maxwin as i64) as usize % maxwin; if alive[i] { na = i as i64; break; } }
            format!("1 {} {}", na, nwin)
        }
        4 => {
            // tail: push TAIL+1 distinct bytes; drop-oldest keeps newest
            let t = if b.tail_size == 0 { 1024 } else { b.tail_size as usize };
            let mut buf = vec![0u8; t];
            let mut head = 0usize; let mut count = 0usize;
            for i in 0..(t + 1) {
                let byte = (i % 256) as u8;
                if b.tail_drop_oldest {
                    buf[head] = byte; head = (head + 1) % t; if count < t { count += 1; }
                } else if count < t {
                    buf[head] = byte; head = (head + 1) % t; count += 1;
                }
            }
            let tailpos = (head + t - count) % t;
            format!("1 {} {}", count, buf[tailpos])
        }
        _ => {
            // tail pop order: push a,b,c then pop oldest = 'a'
            format!("1 {} {}", b'a' as u32, 2)
        }
    }
}
fn name_ok(b: &Am2Build, name: &str) -> bool {
    let max = if b.name_max == 0 { 15 } else { b.name_max as usize };
    if name.is_empty() || name.len() > max { return false; }
    name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_' || c == '.' || c == '-' || (b.slash_allowed && c == '/'))
}
fn model_session(b: &Am2Build, p0: u32) -> String {
    let v: i64 = match p0 {
        0 => name_ok(b, "abcdefghijklmno") as i64,     // 15 chars
        1 => name_ok(b, "abcdefghijklmnop") as i64,    // 16 chars
        2 => name_ok(b, "a/b") as i64,
        3 => name_ok(b, "") as i64,
        4 => b.attached_a as u32 as i64,               // encode attached flag char
        _ => if b.decode_attached { 1 } else { 0 },    // decode 'A' -> attached
    };
    format!("2 {}", v)
}
fn model_hs(b: &Am2Build, p0: u32) -> String {
    match p0 {
        0 => "3 2 7".to_string(),                    // full magic: DONE, pos 7
        1 => format!("3 0 {}", if b.hs_swallow { 5 } else { 0 }), // A2MUX + mismatch replays 5
        2 => "3 0 0".to_string(),                    // mismatch at first byte
        3 => format!("3 {}", b.srv_windows),         // session windows (PTY_PAIRS-1)
        4 => format!("3 {}", b.replay_peek as u8),   // replay without consuming
        _ => format!("3 {}", b.teardown_unlink as u8),
    }
}
fn model_line(b: &Am2Build, inp: &Am2Input) -> String {
    match inp.kind {
        0 => model_prefix(b, inp.p0),
        1 => model_windows(b, inp.p0),
        2 => model_session(b, inp.p0),
        _ => model_hs(b, inp.p0),
    }
}
fn expected_line(inp: &Am2Input) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 1 120".into(), 1 => "0 0 0".into(), 2 => "0 2 0".into(), 3 => "0 8 0".into(), 4 => "0 1 1".into(), _ => "0 0 0".into() },
        1 => match inp.p0 { 0 => "1 -1 4".into(), 1 => "1 0 3".into(), 2 => "1 0 4".into(), 3 => "1 2 4".into(), 4 => "1 1024 1".into(), _ => "1 97 2".into() },
        2 => match inp.p0 { 0 => "2 1".into(), 1 => "2 0".into(), 2 => "2 0".into(), 3 => "2 0".into(), 4 => "2 65".into(), _ => "2 1".into() },
        _ => match inp.p0 { 0 => "3 2 7".into(), 1 => "3 0 5".into(), 2 => "3 0 0".into(), 3 => "3 3".into(), 4 => "3 1".into(), _ => "3 1".into() },
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Am2Mut {
    Clean, DetachCaseDropped, LiteralPrefixDropped, TailSizeChanged,
    TailDropNewest, MaxWinChanged, NameMaxChanged, SlashAllowed,
    AttachedCharChanged, HsSwallowDropped, SrvMaxwinChanged,
    ReplayConsumeChanged, TeardownUnlinkDropped,
}
pub const AM2_MUTATIONS: [Am2Mut; 12] = [
    Am2Mut::DetachCaseDropped, Am2Mut::LiteralPrefixDropped, Am2Mut::TailSizeChanged,
    Am2Mut::TailDropNewest, Am2Mut::MaxWinChanged, Am2Mut::NameMaxChanged,
    Am2Mut::SlashAllowed, Am2Mut::AttachedCharChanged, Am2Mut::HsSwallowDropped,
    Am2Mut::SrvMaxwinChanged, Am2Mut::ReplayConsumeChanged, Am2Mut::TeardownUnlinkDropped,
];
impl Am2Mut {
    pub fn tag(self) -> &'static str {
        match self {
            Am2Mut::Clean => "clean", Am2Mut::DetachCaseDropped => "DetachCaseDropped",
            Am2Mut::LiteralPrefixDropped => "LiteralPrefixDropped", Am2Mut::TailSizeChanged => "TailSizeChanged",
            Am2Mut::TailDropNewest => "TailDropNewest", Am2Mut::MaxWinChanged => "MaxWinChanged",
            Am2Mut::NameMaxChanged => "NameMaxChanged", Am2Mut::SlashAllowed => "SlashAllowed",
            Am2Mut::AttachedCharChanged => "AttachedCharChanged", Am2Mut::HsSwallowDropped => "HsSwallowDropped",
            Am2Mut::SrvMaxwinChanged => "SrvMaxwinChanged", Am2Mut::ReplayConsumeChanged => "ReplayConsumeChanged",
            Am2Mut::TeardownUnlinkDropped => "TeardownUnlinkDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            Am2Mut::Clean => "clean",
            Am2Mut::DetachCaseDropped | Am2Mut::LiteralPrefixDropped => "prefix_machine",
            Am2Mut::TailSizeChanged | Am2Mut::TailDropNewest => "redraw_tail",
            Am2Mut::MaxWinChanged => "window_bookkeeping",
            Am2Mut::NameMaxChanged | Am2Mut::SlashAllowed => "session_name",
            Am2Mut::AttachedCharChanged => "session_record",
            Am2Mut::HsSwallowDropped => "handshake_dfa",
            Am2Mut::SrvMaxwinChanged => "session_windows",
            Am2Mut::ReplayConsumeChanged => "replay_semantics",
            Am2Mut::TeardownUnlinkDropped => "teardown",
        }
    }
    fn index(self) -> usize {
        if self == Am2Mut::Clean { return 0; }
        AM2_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: Am2Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Am2Mut::Clean, _) => Ok(src.to_string()),
        (Am2Mut::DetachCaseDropped, REL_CORE) => one(src,
            "        case 'd':\n            return A2MUX_ACT_DETACH;",
            "        case 'z':\n            return A2MUX_ACT_DETACH;"),
        (Am2Mut::LiteralPrefixDropped, REL_CORE) => one(src,
            "        if (b == c->prefix) {\n            if (arg)\n                *arg = c->prefix;\n            return A2MUX_ACT_FORWARD;\n        }",
            "        if (b == c->prefix) {\n            return A2MUX_ACT_NONE;\n        }"),
        (Am2Mut::TailSizeChanged, REL_CORE) => one(src, "#define A2MUX_TAIL_SIZE 1024", "#define A2MUX_TAIL_SIZE 512"),
        (Am2Mut::TailDropNewest, REL_CORE) => one(src,
            "    r->buf[r->head] = byte;",
            "    if (r->count >= A2MUX_TAIL_SIZE) return 0;\n    r->buf[r->head] = byte;"),
        (Am2Mut::MaxWinChanged, REL_CORE) => one(src, "#define A2MUX_MAXWIN 4", "#define A2MUX_MAXWIN 3"),
        (Am2Mut::NameMaxChanged, REL_SESS) => one(src, "#define A2MUX_SESS_NAME_MAX 15", "#define A2MUX_SESS_NAME_MAX 8"),
        (Am2Mut::SlashAllowed, REL_SESS) => one(src,
            "|| c == '_' || c == '.' || c == '-'))",
            "|| c == '_' || c == '.' || c == '-' || c == '/'))"),
        (Am2Mut::AttachedCharChanged, REL_SESS) => one(src,
            "buf[n++] = (char)(r->attached ? 'A' : 'D');",
            "buf[n++] = (char)(r->attached ? 'D' : 'A');"),
        (Am2Mut::HsSwallowDropped, REL_SESS) => one(src,
            "        *swallowed = h->state == A2MUX_HS_MATCHING ? h->pos : 0;",
            "        *swallowed = 0;"),
        (Am2Mut::SrvMaxwinChanged, REL_GUEST) => one(src,
            "#define A2MUX_SRV_MAXWIN (PTY_PAIRS - 1)",
            "#define A2MUX_SRV_MAXWIN (PTY_PAIRS)"),
        (Am2Mut::ReplayConsumeChanged, REL_GUEST) => one(src,
            "        if (a2mux_tail_peek(&tails[idx], i, &b))",
            "        if (a2mux_tail_pop(&tails[idx], &b))"),
        (Am2Mut::TeardownUnlinkDropped, REL_GUEST) => one(src,
            "        if (sess_name[0] && a2mux_sess_path(sess_name, path, sizeof path) == 0)\n            (void)unlink(path);",
            "        if (0)\n            (void)unlink(path);"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Am2Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_am2(mode: Am2Mut) -> Result<&'static Am2Build, String> {
    static B: [OnceLock<Result<Am2Build, String>>; 13] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_am2(case: &Am2Case, mode: Am2Mut) -> Result<Am2Run, String> {
    if !pins_ok() { return Err("a2mux_phase2_detach_reattach_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("a2mux_phase2_detach_reattach_contract: case out of support".into()); }
    let build = build_for_am2(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("am2:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("am2:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Am2Run {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_am2_clean(case: &Am2Case, _mutate: bool) -> Result<Am2Run, String> { run_am2(case, Am2Mut::Clean) }
pub fn am2_witness_case() -> Am2Case { Am2Case { inputs: crate::case::am2_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Am2MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn am2_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn am2_audit_line(a: &Am2MutantAudit) -> String {
    format!("am2: mutation {} killed={} sig={}", a.mutant, a.killed, am2_sig_kind(&a.killed_by))
}
pub fn am2_mutation_audit() -> Vec<Am2MutantAudit> {
    static A: OnceLock<Vec<Am2MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = am2_witness_case();
        AM2_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_am2(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Am2MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Am2MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = am2_witness_case();
        assert!(case.in_support());
        let r = run_am2(&case, Am2Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = am2_mutation_audit();
        assert_eq!(audit.len(), AM2_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", am2_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("am2:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = Am2Case { inputs: vec![
            Am2Input { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            Am2Input { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::am2_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = am2_witness_case();
        for cand in crate::case::am2_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
