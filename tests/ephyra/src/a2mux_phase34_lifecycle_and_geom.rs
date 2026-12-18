//! ROCK Slice 123 `a2mux_phase34_lifecycle_and_geom_contract`
//! (A2-1605): pin A2-1600 (`67e5dca2`). Phase 3/4 contracts: child
//! environment (`TERM=vt100`, session `COLUMNS`/`LINES`), dynamic
//! client geometry clamped to 40..200 x 12..80 with 80x24 fallback,
//! `A2MUX2` session record + attach handshake carrying geometry,
//! first-attach window creation, bounded `^A ,` window titles,
//! `a2mux ls` geometry summary, `a2mux kill`, stale reap on
//! attach/ls, and the `^A ?` help overlay. Probes use the shared
//! routine-window helper and anchor on controlling conditions.

use crate::case::{Am4Case, Am4Input};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const AM4_REV: &str = "67e5dca2fed151eb960e497b60f98bac87b5089d";
pub const AM4_GUEST_SHA: &str = "9d26110b6859ee475c723162d3e05a1a73dfe9d115fc03d7087d26a4b21e32f0";
pub const AM4_CORE_SHA: &str = "25442830b5e06f688820a5e299337f50186c8571e6af342e4c998201f90fdb97";
pub const AM4_SESS_SHA: &str = "26b0f976047d2310e1f71044ffcbb839d596d84c8a087d5091e9520e0681d75b";
pub const AM4_MAME_SHA: &str = "cb1a7e2441559e4f92f93e14fe45c1076ebea99363cb2f0700bd0ad35456b6ab";

const REL_GUEST: &str = "apps/maux/a2mux.c";
const REL_CORE: &str = "apps/maux/a2mux_core.h";
const REL_SESS: &str = "apps/maux/a2mux_session.h";
const REL_MAME: &str = "scripts/test-a2mux-mame.sh";

fn am4_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_GUEST, sha: AM4_GUEST_SHA },
        PinFile { rel: REL_CORE, sha: AM4_CORE_SHA },
        PinFile { rel: REL_SESS, sha: AM4_SESS_SHA },
        PinFile { rel: REL_MAME, sha: AM4_MAME_SHA },
    ]
}
fn am4_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_AM4_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1600")); }
    cands.push(root);
    cands
}
pub fn am4_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&am4_candidates(), AM4_REV, &am4_files())
}
fn dec_after(src: &str, anchor: &str) -> u64 {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return 0 };
    let rest = src[i..].trim_start_matches([' ', '\t']);
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse().unwrap_or(0)
}
fn str_after(src: &str, anchor: &str) -> String {
    let i = match src.find(anchor) { Some(i) => i + anchor.len(), None => return String::new() };
    let rest = &src[i..];
    let start = rest.find('"').map(|v| v + 1).unwrap_or(0);
    rest[start..].chars().take_while(|c| *c != '"').collect()
}

struct Am4Build {
    guest: String, core: String, sess: String, mame: String,
    cols_min: u64, cols_max: u64, rows_min: u64, rows_max: u64, cols_def: u64, rows_def: u64,
    geom_cols_gate: bool, geom_rows_gate: bool,
    title_max: u64, title_append_bound: bool, title_esc: bool, title_cr: bool, rename_case: bool,
    sess_magic: String, attach_len: u64, geom_len: u64,
    env_term: bool, env_cols_fmt: bool, env_drop_inherited: bool,
    first_attach_spawn: bool, ls_geom: bool, kill_sigterm: bool, reap_on_attach: bool, help_overlay: bool,
}
fn build(mode: Am4Mut) -> Result<Am4Build, String> {
    let tree = am4_tree()?;
    let rd = |rel: &str| std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"));
    let guest = mutated(mode, REL_GUEST, &rd(REL_GUEST)?)?;
    let core = mutated(mode, REL_CORE, &rd(REL_CORE)?)?;
    let sess = mutated(mode, REL_SESS, &rd(REL_SESS)?)?;
    let mame = mutated(mode, REL_MAME, &rd(REL_MAME)?)?;
    use crate::probe_window::{function_body_contains, routine_window_contains};
    Ok(Am4Build {
        cols_min: dec_after(&core, "#define A2MUX_COLS_MIN "),
        cols_max: dec_after(&core, "#define A2MUX_COLS_MAX "),
        rows_min: dec_after(&core, "#define A2MUX_ROWS_MIN "),
        rows_max: dec_after(&core, "#define A2MUX_ROWS_MAX "),
        cols_def: dec_after(&core, "#define A2MUX_COLS_DEF "),
        rows_def: dec_after(&core, "#define A2MUX_ROWS_DEF "),
        geom_cols_gate: function_body_contains(&core, "a2mux_geom_cols(int v)", "if (v < A2MUX_COLS_MIN || v > A2MUX_COLS_MAX)"),
        geom_rows_gate: function_body_contains(&core, "a2mux_geom_rows(int v)", "if (v < A2MUX_ROWS_MIN || v > A2MUX_ROWS_MAX)"),
        title_max: dec_after(&core, "#define A2MUX_TITLE_MAX "),
        title_append_bound: function_body_contains(&core, "a2mux_title_put", "if (t->len + 1 < A2MUX_TITLE_MAX)"),
        title_esc: function_body_contains(&core, "a2mux_title_put", "if (c == 0x1B) {"),
        title_cr: function_body_contains(&core, "a2mux_title_put", "if (c == '\\r' || c == '\\n')"),
        rename_case: core.contains("case ',':\n            return A2MUX_ACT_RENAME;"),
        sess_magic: str_after(&sess, "#define A2MUX_SESS_MAGIC "),
        attach_len: dec_after(&sess, "#define A2MUX_ATTACH_MAGIC_LEN "),
        geom_len: dec_after(&sess, "#define A2MUX_ATTACH_GEOM_LEN "),
        env_term: guest.contains("static char term_var[] = \"TERM=vt100\";"),
        env_cols_fmt: function_body_contains(&guest, "static void build_child_env(void)", "fmt_env(cols_var, \"COLUMNS\", session_cols);"),
        env_drop_inherited: function_body_contains(&guest, "static void build_child_env(void)", "!strncmp(*ep, \"TERM=\", 5) || !strncmp(*ep, \"COLUMNS=\", 8) ||"),
        first_attach_spawn: routine_window_contains(&guest, "static int on_hello", "static int on_attach", "core.nwin == 0 && create_window() < 0")
            || guest.contains("if (core.nwin == 0 && create_window() < 0)"),
        ls_geom: guest.contains("(s.cols > 0 ? s.cols : A2MUX_COLS_DEF)"),
        kill_sigterm: function_body_contains(&guest, "static int do_kill(const char *name)", "if (kill((pid_t)s.pid, SIGTERM) < 0) {"),
        reap_on_attach: function_body_contains(&guest, "static int client_main(const char *name)", "reap_stale(name);              /* no record or malformed */"),
        help_overlay: function_body_contains(&guest, "static void show_help(void)", "write_all(out_fd, (const unsigned char *)help, sizeof(help) - 1);"),
        guest, core, sess, mame,
    })
}
fn text_pins(b: &Am4Build) -> Vec<(&'static str, bool)> {
    vec![
        ("cols min", b.core.contains("#define A2MUX_COLS_MIN 40")),
        ("cols max", b.core.contains("#define A2MUX_COLS_MAX 200")),
        ("rows min", b.core.contains("#define A2MUX_ROWS_MIN 12")),
        ("rows max", b.core.contains("#define A2MUX_ROWS_MAX 80")),
        ("title max", b.core.contains("#define A2MUX_TITLE_MAX 16")),
        ("rename case", b.core.contains("case ',':")),
        ("sess magic 2", b.sess.contains("#define A2MUX_SESS_MAGIC \"A2MUX2\"")),
        ("attach len 8", b.sess.contains("#define A2MUX_ATTACH_MAGIC_LEN 8")),
        ("geom len 2", b.sess.contains("#define A2MUX_ATTACH_GEOM_LEN 2")),
        ("term vt100", b.guest.contains("\"TERM=vt100\"")),
        ("kill sigterm", b.guest.contains("kill((pid_t)s.pid, SIGTERM)")),
        ("show help", b.guest.contains("static void show_help(void)")),
    ]
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match am4_tree() {
        Ok(t) => am4_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn am4_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let txt = |rel: &str| String::from_utf8_lossy(&rd(rel)).into_owned();
    let mut v = vec![
        ("a2mux.c sha", crate::sha256::sha256_hex(&rd(REL_GUEST)) == AM4_GUEST_SHA),
        ("a2mux_core.h sha", crate::sha256::sha256_hex(&rd(REL_CORE)) == AM4_CORE_SHA),
        ("a2mux_session.h sha", crate::sha256::sha256_hex(&rd(REL_SESS)) == AM4_SESS_SHA),
        ("test-a2mux-mame.sh sha", crate::sha256::sha256_hex(&rd(REL_MAME)) == AM4_MAME_SHA),
    ];
    let b = Am4Build {
        guest: txt(REL_GUEST), core: txt(REL_CORE), sess: txt(REL_SESS), mame: txt(REL_MAME),
        cols_min: 0, cols_max: 0, rows_min: 0, rows_max: 0, cols_def: 0, rows_def: 0,
        geom_cols_gate: false, geom_rows_gate: false,
        title_max: 0, title_append_bound: false, title_esc: false, title_cr: false, rename_case: false,
        sess_magic: String::new(), attach_len: 0, geom_len: 0,
        env_term: false, env_cols_fmt: false, env_drop_inherited: false,
        first_attach_spawn: false, ls_geom: false, kill_sigterm: false, reap_on_attach: false, help_overlay: false,
    };
    v.extend(text_pins(&b));
    v
}

// ---- model ---------------------------------------------------------------
fn clamp_cols(b: &Am4Build, v: i64) -> u64 {
    if b.geom_cols_gate && (v < b.cols_min as i64 || v > b.cols_max as i64) { b.cols_def } else { v as u64 }
}
fn clamp_rows(b: &Am4Build, v: i64) -> u64 {
    if b.geom_rows_gate && (v < b.rows_min as i64 || v > b.rows_max as i64) { b.rows_def } else { v as u64 }
}
fn model_geom(b: &Am4Build, p0: u32) -> String {
    // 0 cols45 in-range, 1 cols39 fallback, 2 cols201 fallback,
    // 3 rows40 in-range, 4 rows11 fallback, 5 rows81 fallback
    let v = match p0 {
        0 => clamp_cols(b, 45),
        1 => clamp_cols(b, 39),
        2 => clamp_cols(b, 201),
        3 => clamp_rows(b, 40),
        4 => clamp_rows(b, 11),
        _ => clamp_rows(b, 81),
    };
    format!("0 {}", v)
}
fn model_title(b: &Am4Build, p0: u32) -> String {
    // title_put over an edit session starting from default "sh"
    let max = if b.title_max == 0 { 16 } else { b.title_max as usize };
    let mut title = b"sh".to_vec();
    let mut result: i64 = 0;
    let feed = |title: &mut Vec<u8>, c: u8, b: &Am4Build| -> i64 {
        if (c == b'\r' || c == b'\n') && b.title_cr { return 1; }
        if c == 0x1B && b.title_esc { *title = b"sh".to_vec(); return -1; }
        if c == 0x08 || c == 0x7F { title.pop(); return 0; }
        if (0x20..0x7F).contains(&c) {
            if !b.title_append_bound || title.len() + 1 < max { title.push(c); }
        }
        0
    };
    match p0 {
        0 => { for c in b"abc" { result = feed(&mut title, *c, b); } let _ = result; format!("0 {} {}", title.len(), String::from_utf8_lossy(&title)) }
        1 => { for _ in 0..20 { result = feed(&mut title, b'x', b); } let _ = result; format!("0 {}", title.len()) }
        2 => { result = feed(&mut title, b'\r', b); format!("0 {}", result) }
        3 => { result = feed(&mut title, 0x1B, b); format!("0 {} {}", result, title.len()) }
        4 => { result = feed(&mut title, 0x7F, b); let _ = result; format!("0 {} {}", title.len(), String::from_utf8_lossy(&title)) }
        _ => format!("0 {}", b.rename_case as u8),
    }
}
fn model_record(b: &Am4Build, p0: u32) -> String {
    match p0 {
        0 => format!("2 {}", b.sess_magic),
        1 => format!("2 {}", b.attach_len),
        2 => format!("2 {}", b.geom_len),
        3 => format!("2 {}", b.ls_geom as u8),
        4 => format!("2 {}", b.first_attach_spawn as u8),
        _ => format!("2 {}", b.title_max),
    }
}
fn model_guest(b: &Am4Build, p0: u32) -> String {
    let v: u64 = match p0 {
        0 => b.env_term as u64,
        1 => b.env_cols_fmt as u64,
        2 => b.env_drop_inherited as u64,
        3 => b.kill_sigterm as u64,
        4 => b.reap_on_attach as u64,
        _ => b.help_overlay as u64,
    };
    format!("3 {}", v)
}
fn model_line(b: &Am4Build, inp: &Am4Input) -> String {
    match inp.kind {
        0 => model_geom(b, inp.p0),
        1 => model_title(b, inp.p0),
        2 => model_record(b, inp.p0),
        _ => model_guest(b, inp.p0),
    }
}
fn expected_line(inp: &Am4Input) -> String {
    match inp.kind {
        0 => match inp.p0 { 0 => "0 45".into(), 1 => "0 80".into(), 2 => "0 80".into(), 3 => "0 40".into(), 4 => "0 24".into(), _ => "0 24".into() },
        1 => match inp.p0 { 0 => "0 5 shabc".into(), 1 => "0 15".into(), 2 => "0 1".into(), 3 => "0 -1 2".into(), 4 => "0 1 s".into(), _ => "0 1".into() },
        2 => match inp.p0 { 0 => "2 A2MUX2".into(), 1 => "2 8".into(), 2 => "2 2".into(), 3 => "2 1".into(), 4 => "2 1".into(), _ => "2 16".into() },
        _ => "3 1".into(),
    }
}

// ---- mutations -----------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Am4Mut {
    Clean, ColsMinChanged, ColsDefChanged, RowsMaxChanged,
    TitleMaxChanged, TitleBoundDropped, TitleEscDropped, TitleCrDropped,
    RenameCaseDropped, SessMagicChanged, AttachLenChanged, GeomLenChanged,
    EnvDropDropped, KillSigtermDropped, ReapDropped, HelpWriteDropped,
    FirstAttachDropped,
}
pub const AM4_MUTATIONS: [Am4Mut; 12] = [
    Am4Mut::ColsMinChanged, Am4Mut::ColsDefChanged, Am4Mut::TitleMaxChanged,
    Am4Mut::TitleBoundDropped, Am4Mut::TitleEscDropped, Am4Mut::RenameCaseDropped,
    Am4Mut::SessMagicChanged, Am4Mut::AttachLenChanged, Am4Mut::EnvDropDropped,
    Am4Mut::KillSigtermDropped, Am4Mut::ReapDropped, Am4Mut::FirstAttachDropped,
];
impl Am4Mut {
    pub fn tag(self) -> &'static str {
        match self {
            Am4Mut::Clean => "clean", Am4Mut::ColsMinChanged => "ColsMinChanged",
            Am4Mut::ColsDefChanged => "ColsDefChanged", Am4Mut::RowsMaxChanged => "RowsMaxChanged",
            Am4Mut::TitleMaxChanged => "TitleMaxChanged", Am4Mut::TitleBoundDropped => "TitleBoundDropped",
            Am4Mut::TitleEscDropped => "TitleEscDropped", Am4Mut::TitleCrDropped => "TitleCrDropped",
            Am4Mut::RenameCaseDropped => "RenameCaseDropped", Am4Mut::SessMagicChanged => "SessMagicChanged",
            Am4Mut::AttachLenChanged => "AttachLenChanged", Am4Mut::GeomLenChanged => "GeomLenChanged",
            Am4Mut::EnvDropDropped => "EnvDropDropped", Am4Mut::KillSigtermDropped => "KillSigtermDropped",
            Am4Mut::ReapDropped => "ReapDropped", Am4Mut::HelpWriteDropped => "HelpWriteDropped",
            Am4Mut::FirstAttachDropped => "FirstAttachDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            Am4Mut::Clean => "clean",
            Am4Mut::ColsMinChanged | Am4Mut::ColsDefChanged | Am4Mut::RowsMaxChanged => "geometry_clamp",
            Am4Mut::TitleMaxChanged | Am4Mut::TitleBoundDropped | Am4Mut::TitleEscDropped | Am4Mut::TitleCrDropped => "title_edit",
            Am4Mut::RenameCaseDropped => "rename_action",
            Am4Mut::SessMagicChanged => "session_record",
            Am4Mut::AttachLenChanged | Am4Mut::GeomLenChanged => "attach_handshake",
            Am4Mut::EnvDropDropped => "child_env",
            Am4Mut::KillSigtermDropped => "kill_command",
            Am4Mut::ReapDropped => "stale_reap",
            Am4Mut::HelpWriteDropped => "help_overlay",
            Am4Mut::FirstAttachDropped => "first_attach",
        }
    }
    fn index(self) -> usize {
        if self == Am4Mut::Clean { return 0; }
        AM4_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}
fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}
fn mutated(mode: Am4Mut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (Am4Mut::Clean, _) => Ok(src.to_string()),
        (Am4Mut::ColsMinChanged, REL_CORE) => one(src,
            "#define A2MUX_COLS_MIN 40", "#define A2MUX_COLS_MIN 50"),
        (Am4Mut::ColsDefChanged, REL_CORE) => one(src,
            "#define A2MUX_COLS_DEF 80", "#define A2MUX_COLS_DEF 100"),
        (Am4Mut::RowsMaxChanged, REL_CORE) => one(src,
            "#define A2MUX_ROWS_MAX 80", "#define A2MUX_ROWS_MAX 60"),
        (Am4Mut::TitleMaxChanged, REL_CORE) => one(src,
            "#define A2MUX_TITLE_MAX 16", "#define A2MUX_TITLE_MAX 10"),
        (Am4Mut::TitleBoundDropped, REL_CORE) => one(src,
            "        if (t->len + 1 < A2MUX_TITLE_MAX) {",
            "        if (1) {"),
        (Am4Mut::TitleEscDropped, REL_CORE) => one(src,
            "    if (c == 0x1B) {", "    if (0) {"),
        (Am4Mut::TitleCrDropped, REL_CORE) => one(src,
            "    if (c == '\\r' || c == '\\n')\n        return 1;",
            "    if (0)\n        return 1;"),
        (Am4Mut::RenameCaseDropped, REL_CORE) => one(src,
            "        case ',':\n            return A2MUX_ACT_RENAME;",
            "        case ';':\n            return A2MUX_ACT_RENAME;"),
        (Am4Mut::SessMagicChanged, REL_SESS) => one(src,
            "#define A2MUX_SESS_MAGIC \"A2MUX2\"", "#define A2MUX_SESS_MAGIC \"A2MUX9\""),
        (Am4Mut::AttachLenChanged, REL_SESS) => one(src,
            "#define A2MUX_ATTACH_MAGIC_LEN 8", "#define A2MUX_ATTACH_MAGIC_LEN 7"),
        (Am4Mut::GeomLenChanged, REL_SESS) => one(src,
            "#define A2MUX_ATTACH_GEOM_LEN 2", "#define A2MUX_ATTACH_GEOM_LEN 0"),
        (Am4Mut::EnvDropDropped, REL_GUEST) => one(src,
            "            if (!strncmp(*ep, \"TERM=\", 5) || !strncmp(*ep, \"COLUMNS=\", 8) ||\n                !strncmp(*ep, \"LINES=\", 6))\n                continue;",
            "            if (0)\n                continue;"),
        (Am4Mut::KillSigtermDropped, REL_GUEST) => one(src,
            "    if (kill((pid_t)s.pid, SIGTERM) < 0) {",
            "    if (0) {"),
        (Am4Mut::ReapDropped, REL_GUEST) => one(src,
            "        if (read_session(name, &s) < 0) {\n            reap_stale(name);              /* no record or malformed */",
            "        if (read_session(name, &s) < 0) {\n            /* reap dropped */"),
        (Am4Mut::HelpWriteDropped, REL_GUEST) => one(src,
            "        write_all(out_fd, (const unsigned char *)help, sizeof(help) - 1);",
            "        (void)out_fd; /* help write dropped */"),
        (Am4Mut::FirstAttachDropped, REL_GUEST) => one(src,
            "                    if (core.nwin == 0 && create_window() < 0) {",
            "                    if (0) {"),
        _ => Ok(src.to_string()),
    }
}

// ---- run -----------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Am4Run { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }
fn build_for_am4(mode: Am4Mut) -> Result<&'static Am4Build, String> {
    static B: [OnceLock<Result<Am4Build, String>>; 15] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    B[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
pub fn run_am4(case: &Am4Case, mode: Am4Mut) -> Result<Am4Run, String> {
    if !pins_ok() { return Err("a2mux_phase34_lifecycle_and_geom_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("a2mux_phase34_lifecycle_and_geom_contract: case out of support".into()); }
    let build = build_for_am4(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let got: Vec<String> = case.inputs.iter().map(|i| model_line(build, i)).collect();
    for (i, inp) in case.inputs.iter().enumerate() {
        let e = expected_line(inp);
        if e != got[i] { failures.push(format!("am4:line{i}:exp={e}:got={}", got[i])); }
    }
    for (name, ok) in text_pins(build) {
        if !ok { failures.push(format!("am4:struct:{name}")); }
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(Am4Run {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_am4_clean(case: &Am4Case, _mutate: bool) -> Result<Am4Run, String> { run_am4(case, Am4Mut::Clean) }
pub fn am4_witness_case() -> Am4Case { Am4Case { inputs: crate::case::am4_witness_inputs() } }
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct Am4MutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn am4_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn am4_audit_line(a: &Am4MutantAudit) -> String {
    format!("am4: mutation {} killed={} sig={}", a.mutant, a.killed, am4_sig_kind(&a.killed_by))
}
pub fn am4_mutation_audit() -> Vec<Am4MutantAudit> {
    static A: OnceLock<Vec<Am4MutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = am4_witness_case();
        AM4_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_am4(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            Am4MutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[Am4MutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = am4_witness_case();
        assert!(case.in_support());
        let r = run_am4(&case, Am4Mut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = am4_mutation_audit();
        assert_eq!(audit.len(), AM4_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", am4_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("am4:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = Am4Case { inputs: vec![
            Am4Input { kind: 0, p0: 4, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
            Am4Input { kind: 1, p0: 5, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0, p6: 0, p7: 0 },
        ]};
        let cands = crate::case::am4_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = am4_witness_case();
        for cand in crate::case::am4_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
