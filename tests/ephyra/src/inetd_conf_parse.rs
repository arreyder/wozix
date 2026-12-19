//! ROCK Slice 43 `inetd_conf_parse` (A2-1276): the A2-1246 revision of
//! `apps/maux/inetd_conf.h` -- the `/etc/inetd.conf` parser shipped by the
//! unified remote-control card's default-on `ENABLE_INETD=AUTO`
//! `inetd`/`telnetd:23` service -- differential against an independent
//! Rust reference model and the read-only `a2-1263` tree.
//!
//! The header is self-contained C99 (the maux include line is zero) so it
//! is compiled **verbatim** on HOST from the sha256-pinned A2-1263 bytes
//! (`$A2_ICP_TREE`, sibling `a2-1263` default). The pinned revision is the
//! A2-1246 one: the line scanner masks every byte with `0x7F` and stops at
//! a masked CR **or** LF, so a file written from an Apple II (high bit set
//! on every byte, CR / LF / CRLF terminators, a high-bit NUL masking to an
//! embedded `0x00` that truncates the C-string view of the line) parses
//! exactly like the LF file it was typed as.
//!
//! What the slice pins, in `inetd_parse()` order:
//!
//! * **line scan**: 199 stored bytes max (`len >= sizeof line - 1`), CR /
//!   LF / CRLF each end exactly one line, high-bit CR/LF included; a
//!   literal `0x00` ends the whole text, a `0x80` is an embedded NUL.
//! * **comments and blanks**: `#` to end of line (full-line and inline),
//!   whitespace-only lines, leading/trailing space and tab trimming.
//! * **tokenizer**: at most 16 fields, otherwise `too many fields`;
//!   fewer than 3 fields is `need <port> <proto> <program>`.
//! * **bounds**: at most 4 args (`too many args`), at most 4 services
//!   (`too many services`, checked before the field validation).
//! * **validation**: `tcp` case-insensitive only, absolute program path,
//!   `strtol` port in 1..65535 (0, overflow, sign, junk and non-numeric
//!   all rejected), no duplicate port, program path < 64 bytes, every
//!   arg < 32 bytes.
//! * **argv**: `nargs == fields - 2` and `args[0] == prog`.
//!
//! Checks: `parse` (the return value), `err` (the exact reason literal),
//! `svc` (the full service table), `bounds` (record invariants), `pin`
//! (the macro set and source pins) and `replay` (two byte-identical
//! runs). Seventeen mutations kill with exact signatures; every mutation
//! compiles cleanly under `-Wall -Wextra -Werror` so a kill is always a
//! semantic failure, never a build failure.

use crate::case::IcpCase;
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The pinned A2-1263 (`4773466`) `apps/maux/inetd_conf.h` hash (the
/// A2-1246 high-bit/CR revision): a stale tree must never pass.
pub const ICP_CONF_SHA256: &str =
    "719b7710d74fc5b805488e787e4f31ed636f39459641d19c7958e182da89a34b";
pub const ICP_CONF_REL: &str = "apps/maux/inetd_conf.h";
/// The pinned host-test hash is evidence, not a compiled input.
pub const ICP_HOST_TEST_SHA256: &str =
    "79de9523507a3b0d8d2102ff72b177f83c49f16f72aa4dd80aec9797fbb239a7";

/// The shipped bounds (the harness re-declares them from the header).
pub const ICP_MAX_SERVICES: usize = 4;
pub const ICP_MAX_ARGS: usize = 4;
pub const ICP_ARG_MAX: usize = 32;
pub const ICP_PROG_MAX: usize = 64;
pub const ICP_LINE_MAX: usize = 200;
pub const ICP_TOK_MAX: usize = 16;
/// The harness's untouched-`err` sentinel.
pub const ICP_ERR_UNSET: &str = "UNSET";

/// Every rejection sets one of these reasons (each must appear once).
pub const ICP_ERRS: [&str; 11] = [
    "line too long",
    "too many fields",
    "need <port> <proto> <program>",
    "too many args",
    "too many services",
    "unsupported proto (only tcp)",
    "program must be an absolute path",
    "bad port",
    "duplicate port",
    "program path too long",
    "arg too long",
];

/// Statements the reference model and the mutation needles rely on: each
/// must appear exactly once in the pinned header (a re-pin cannot move a
/// behavior without moving the model and the needles together).
const ICP_ANCHORS: [&str; 19] = [
    "unsigned ch = (unsigned char)*p & 0x7Fu;\n            if (ch == '\\n' || ch == '\\r')",
    "if (ch == '\\n' || ch == '\\r')",
    "if (ch == '\\r' && *p && ((unsigned char)*p & 0x7Fu) == '\\n')",
    "if (len >= sizeof line - 1) {",
    "hash = strchr(line, '#');",
    "if (!*q)\n            continue;",
    "char *hash, *tok[16], *q;",
    "if (nt < 3) {",
    "if (nt - 2 > INETD_MAX_ARGS) {",
    "if (cfg->n >= INETD_MAX_SERVICES) {",
    "if (!inetd_proto_ok(tok[1])) {",
    "if (tok[2][0] != '/') {",
    "long port = strtol(tok[0], &end, 10);",
    "port < 1 || port > 65535",
    "if (cfg->svc[i].port == (unsigned)port) {",
    "if (strlen(tok[2]) >= INETD_PROG_MAX) {",
    "if (strlen(tok[j + 2]) >= INETD_ARG_MAX) {",
    "s->nargs = nt - 2;",
    "strcpy(s->args[j], tok[j + 2]);",
];

const ICP_HARNESS: &str = include_str!("inetd_conf_parse/harness.c");

/// Resolve the read-only A2-1263 tree (`$A2_ICP_TREE`, the sibling
/// `a2-1263` worktree, then this repo once the A2-1246 revision merges).
pub const ICP_REV: &str = "477346617e5d9216a222167de2cbffbabcae7ba8";

fn icp_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: ICP_CONF_REL, sha: ICP_CONF_SHA256 },
        PinFile { rel: "apps/maux/inetd_conf_host_test.c", sha: ICP_HOST_TEST_SHA256 },
    ]
}

pub fn icp_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_ICP_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    crate::pin_tree::resolve_pinned_tree(&cands, ICP_REV, &icp_files())
}

/// The A2-1246 revision markers: the high-bit mask and the CR stop.
fn icp_markers_ok(tree: &Path) -> bool {
    let src = std::fs::read_to_string(tree.join(ICP_CONF_REL)).unwrap_or_default();
    src.contains("& 0x7Fu")
        && src.contains("((unsigned char)*p & 0x7Fu) == '\\n'")
        && src.contains("INETD_MAX_SERVICES")
}

/// Parse the five `#define` bounds out of the pinned header.
fn icp_defines_ok(src: &str) -> bool {
    let want = [
        ("INETD_MAX_SERVICES", "4"),
        ("INETD_MAX_ARGS", "4"),
        ("INETD_ARG_MAX", "32"),
        ("INETD_PROG_MAX", "64"),
        ("INETD_LINE_MAX", "200"),
    ];
    let mut got = std::collections::BTreeMap::new();
    for line in src.lines() {
        if let Some(rest) = line.strip_prefix("#define ") {
            let mut it = rest.split_whitespace();
            if let (Some(name), Some(value)) = (it.next(), it.next()) {
                if name.starts_with("INETD_") {
                    got.insert(name.to_string(), value.to_string());
                }
            }
        }
    }
    want.iter()
        .all(|(n, v)| got.get(*n).map(|g| g == v).unwrap_or(false))
}

/// The source pins: markers, anchors, bounds, error literals and the hash.
pub fn icp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let src = std::fs::read_to_string(tree.join(ICP_CONF_REL)).unwrap_or_default();
    let anchors = ICP_ANCHORS
        .iter()
        .all(|a| src.matches(a).count() == 1);
    let errors = ICP_ERRS
        .iter()
        .all(|e| src.matches(&format!("\"{e}\"")).count() == 1);
    let hash = crate::sha256::sha256_hex(src.as_bytes()) == ICP_CONF_SHA256;
    vec![
        ("markers", icp_markers_ok(tree)),
        ("anchors", anchors),
        ("defines", icp_defines_ok(&src)),
        ("errors", errors),
        ("hash", hash),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        icp_tree()
            .map(|t| icp_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// The single-needle mutations of the pinned parser. Every one compiles
/// cleanly under `-Wall -Wextra -Werror`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum IcpMut {
    Clean,
    /// Stop masking the high bit on the line scan.
    MaskDrop,
    /// A lone CR no longer ends a line.
    CRNotTerm,
    /// Reject one byte earlier than the shipped 199-byte line bound.
    LineCapTight,
    /// Only `$` starts a comment.
    HashDollar,
    /// Upper-case `TCP` is rejected.
    ProtoUpper,
    /// A relative program path is accepted.
    AbsLoose,
    /// Port 0 is accepted.
    PortZero,
    /// Port 65536 is accepted.
    PortTop,
    /// Duplicate ports are accepted.
    DupMiss,
    /// The 4th service is rejected.
    SvcCapEarly,
    /// A 31-byte arg is rejected.
    ArgCapEarly,
    /// A 63-byte program path is rejected.
    ProgCapEarly,
    /// `nargs` drops the last field.
    NargsOff,
    /// `args[j]` copies the previous field.
    ArgvShift,
    /// `proto` is stored as `"tc"`.
    ProtoStore,
    /// Blank lines are a `need ...` error instead of ignored.
    BlankReject,
    /// The token array holds 8 fields instead of 16.
    TokArray8,
}

impl IcpMut {
    pub const COUNT: usize = 18;

    pub fn index(self) -> usize {
        match self {
            IcpMut::Clean => 0,
            IcpMut::MaskDrop => 1,
            IcpMut::CRNotTerm => 2,
            IcpMut::LineCapTight => 3,
            IcpMut::HashDollar => 4,
            IcpMut::ProtoUpper => 5,
            IcpMut::AbsLoose => 6,
            IcpMut::PortZero => 7,
            IcpMut::PortTop => 8,
            IcpMut::DupMiss => 9,
            IcpMut::SvcCapEarly => 10,
            IcpMut::ArgCapEarly => 11,
            IcpMut::ProgCapEarly => 12,
            IcpMut::NargsOff => 13,
            IcpMut::ArgvShift => 14,
            IcpMut::ProtoStore => 15,
            IcpMut::BlankReject => 16,
            IcpMut::TokArray8 => 17,
        }
    }

    pub fn tag(self) -> &'static str {
        match self {
            IcpMut::Clean => "clean",
            IcpMut::MaskDrop => "mask-drop",
            IcpMut::CRNotTerm => "cr-not-term",
            IcpMut::LineCapTight => "line-cap-tight",
            IcpMut::HashDollar => "hash-dollar",
            IcpMut::ProtoUpper => "proto-upper",
            IcpMut::AbsLoose => "abs-loose",
            IcpMut::PortZero => "port-zero",
            IcpMut::PortTop => "port-top",
            IcpMut::DupMiss => "dup-miss",
            IcpMut::SvcCapEarly => "svc-cap-early",
            IcpMut::ArgCapEarly => "arg-cap-early",
            IcpMut::ProgCapEarly => "prog-cap-early",
            IcpMut::NargsOff => "nargs-off",
            IcpMut::ArgvShift => "argv-shift",
            IcpMut::ProtoStore => "proto-store",
            IcpMut::BlankReject => "blank-reject",
            IcpMut::TokArray8 => "tok-array-8",
        }
    }

    fn needle_repl(self) -> Option<(&'static str, &'static str)> {
        Some(match self {
            IcpMut::Clean => return None,
            IcpMut::MaskDrop => (
                "unsigned ch = (unsigned char)*p & 0x7Fu;\n            if (ch == '\\n' || ch == '\\r')",
                "unsigned ch = (unsigned char)*p; /* A2-1276 mutation */\n            if (ch == '\\n' || ch == '\\r')",
            ),
            IcpMut::CRNotTerm => (
                "if (ch == '\\n' || ch == '\\r')",
                "if (ch == '\\n') /* A2-1276 mutation */",
            ),
            IcpMut::LineCapTight => (
                "if (len >= sizeof line - 1) {",
                "if (len >= sizeof line - 2) { /* A2-1276 mutation */",
            ),
            IcpMut::HashDollar => (
                "hash = strchr(line, '#');",
                "hash = strchr(line, '$'); /* A2-1276 mutation */",
            ),
            IcpMut::ProtoUpper => (
                "(p[0] == 't' || p[0] == 'T')",
                "(p[0] == 't') /* A2-1276 mutation */",
            ),
            IcpMut::AbsLoose => (
                "if (tok[2][0] != '/') {",
                "if (0 && tok[2][0] != '/') { /* A2-1276 mutation */",
            ),
            IcpMut::PortZero => ("port < 1", "port < 0 /* A2-1276 mutation */"),
            IcpMut::PortTop => ("port > 65535", "port > 65536 /* A2-1276 mutation */"),
            IcpMut::DupMiss => (
                "if (cfg->svc[i].port == (unsigned)port) {",
                "if (0 && cfg->svc[i].port == (unsigned)port) { /* A2-1276 mutation */",
            ),
            IcpMut::SvcCapEarly => (
                "if (cfg->n >= INETD_MAX_SERVICES) {",
                "if (cfg->n >= INETD_MAX_SERVICES - 1) { /* A2-1276 mutation */",
            ),
            IcpMut::ArgCapEarly => (
                "if (strlen(tok[j + 2]) >= INETD_ARG_MAX) {",
                "if (strlen(tok[j + 2]) >= INETD_ARG_MAX - 1) { /* A2-1276 mutation */",
            ),
            IcpMut::ProgCapEarly => (
                "if (strlen(tok[2]) >= INETD_PROG_MAX) {",
                "if (strlen(tok[2]) >= INETD_PROG_MAX - 1) { /* A2-1276 mutation */",
            ),
            IcpMut::NargsOff => (
                "s->nargs = nt - 2;",
                "s->nargs = nt - 3; /* A2-1276 mutation */",
            ),
            IcpMut::ArgvShift => (
                "strcpy(s->args[j], tok[j + 2]);",
                "strcpy(s->args[j], tok[j + 1]); /* A2-1276 mutation */",
            ),
            IcpMut::ProtoStore => (
                "strcpy(s->proto, \"tcp\");",
                "strcpy(s->proto, \"tc\"); /* A2-1276 mutation */",
            ),
            IcpMut::BlankReject => (
                "if (!*q)\n            continue;",
                "if (0 && !*q)\n            continue; /* A2-1276 mutation */",
            ),
            IcpMut::TokArray8 => (
                "char *hash, *tok[16], *q;",
                "char *hash, *tok[8], *q; /* A2-1276 mutation */",
            ),
        })
    }

    fn apply(self, src: &str) -> Result<String, String> {
        match self.needle_repl() {
            None => Ok(src.to_string()),
            Some((needle, repl)) => {
                let hits = src.matches(needle).count();
                if hits != 1 {
                    return Err(format!(
                        "{} mutation site not unique ({hits} hits)",
                        self.tag()
                    ));
                }
                Ok(src.replace(needle, repl))
            }
        }
    }
}

fn build_dir(mode: IcpMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-icp-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn check_sha(what: &str, text: &str, want: &str) -> Result<(), String> {
    let got = crate::sha256::sha256_hex(text.as_bytes());
    if got != want {
        return Err(format!(
            "{what} sha256 {got} does not match the A2-1263 pin {want}; \
             update the pin and the model together"
        ));
    }
    Ok(())
}

fn build_exe(mode: IcpMut) -> Result<PathBuf, String> {
    let tree = icp_tree()?;
    let p = tree.join(ICP_CONF_REL);
    let src = std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))?;
    check_sha("inetd_conf.h", &src, ICP_CONF_SHA256)?;
    for a in ICP_ANCHORS {
        if src.matches(a).count() != 1 {
            return Err(format!(
                "inetd_conf.h anchor {a:?}: {} hits",
                src.matches(a).count()
            ));
        }
    }
    for e in ICP_ERRS {
        if src.matches(&format!("\"{e}\"")).count() != 1 {
            return Err(format!("inetd_conf.h error literal {e:?} not unique"));
        }
    }
    if !icp_defines_ok(&src) {
        return Err("inetd_conf.h bounds moved".into());
    }
    let header = mode.apply(&src)?;
    if !header.contains("inetd_parse") || !header.contains("#define INETD_MAX_SERVICES") {
        return Err("mutated header lost a contract marker".into());
    }

    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("inetd_conf.h"), &header).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), ICP_HARNESS).map_err(|e| e.to_string())?;

    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("icp");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DICP_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc inetd_conf_parse ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: IcpMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; IcpMut::COUNT] =
        [const { OnceLock::new() }; IcpMut::COUNT];
    S[mode.index()]
        .get_or_init(|| build_exe(mode))
        .as_ref()
        .map_err(|e| e.clone())
}

fn render_case(case: &IcpCase) -> String {
    if case.text.is_empty() {
        return "-".to_string();
    }
    let mut s = String::with_capacity(case.text.len() * 2);
    for b in &case.text {
        s.push_str(&format!("{b:02x}"));
    }
    s
}

fn run_hex(exe: &Path, mode: IcpMut, arg: &str) -> Result<Vec<u8>, String> {
    let out = Command::new(exe)
        .arg(arg)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .map_err(|e| format!("spawn inetd_conf_parse harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "inetd_conf_parse harness ({}) exit {:?}: {}",
            mode.tag(),
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

/// The observed (or reference) service table.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IcpSvc {
    pub port: u16,
    pub proto: String,
    pub prog: String,
    pub nargs: usize,
    pub args: Vec<String>,
}

/// One executed case: the return value, the reason and the table.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct IcpRecord {
    pub rc: i32,
    pub err: Option<String>,
    pub n: usize,
    pub svc: Vec<IcpSvc>,
}

/// The independent Rust model of `inetd_parse()`.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IcpRef {
    pub rc: i32,
    pub err: Option<String>,
    pub svc: Vec<IcpSvc>,
}

/// A rejection keeps the services parsed before the failing line: the C
/// only bumps `cfg->n` at the end of a service, so the caller still sees
/// the earlier table.
fn icp_ref_bad(out: &mut IcpRef, what: &str) -> IcpRef {
    IcpRef {
        rc: -1,
        err: Some(what.to_string()),
        svc: std::mem::take(&mut out.svc),
    }
}

fn tcp_ok(t: &[u8]) -> bool {
    t.len() == 3
        && matches!(t[0], b't' | b'T')
        && matches!(t[1], b'c' | b'C')
        && matches!(t[2], b'p' | b'P')
}

/// `strtol(tok, &end, 10)` reduced to the parser's contract: the whole
/// token is an optionally signed decimal in 1..=65535. Everything else
/// (empty, junk, trailing bytes, 0, negative, overflow) is `bad port`.
fn strtol_port(t: &[u8]) -> Option<u16> {
    let mut i = 0usize;
    while i < t.len() && matches!(t[i], b' ' | b'\t' | b'\n' | 0x0b | 0x0c | b'\r') {
        i += 1;
    }
    let neg = if i < t.len() && (t[i] == b'+' || t[i] == b'-') {
        let n = t[i] == b'-';
        i += 1;
        n
    } else {
        false
    };
    let digits = i;
    let mut v: u128 = 0;
    while i < t.len() && t[i].is_ascii_digit() {
        v = (v * 10 + u128::from(t[i] - b'0')).min(u128::from(u32::MAX));
        i += 1;
    }
    if i == digits || i != t.len() {
        return None;
    }
    if neg || v < 1 || v > 65535 {
        return None;
    }
    Some(v as u16)
}

fn ascii(t: &[u8]) -> String {
    String::from_utf8_lossy(t).into_owned()
}

/// The independent reference model: one `inetd_parse()` call over `text`.
pub fn icp_reference(text: &[u8]) -> IcpRef {
    let mut at = 0usize;
    let mut out = IcpRef {
        rc: 0,
        err: None,
        svc: Vec::new(),
    };
    while at < text.len() {
        // Line scan: mask the high bit, stop at a masked CR or LF, and
        // bound the stored line at LINE_MAX - 1 bytes.
        let mut raw: Vec<u8> = Vec::new();
        while at < text.len() {
            let ch = text[at] & 0x7F;
            if ch == b'\n' || ch == b'\r' {
                break;
            }
            if raw.len() >= ICP_LINE_MAX - 1 {
                return icp_ref_bad(&mut out, "line too long");
            }
            raw.push(ch);
            at += 1;
        }
        if at < text.len() {
            let ch = text[at] & 0x7F;
            at += 1;
            if ch == b'\r' && at < text.len() && (text[at] & 0x7F) == b'\n' {
                at += 1;
            }
        }
        // A masked NUL truncates the C-string view of the line.
        let end = raw.iter().position(|&c| c == 0).unwrap_or(raw.len());
        let mut line = raw[..end].to_vec();
        if let Some(h) = line.iter().position(|&c| c == b'#') {
            line.truncate(h);
        }
        let start = line
            .iter()
            .position(|&c| c != b' ' && c != b'\t')
            .unwrap_or(line.len());
        let mut stop = line.len();
        while stop > start && matches!(line[stop - 1], b' ' | b'\t' | b'\r' | b'\n') {
            stop -= 1;
        }
        if start >= stop {
            continue;
        }
        let l = &line[start..stop];
        let mut tok: Vec<&[u8]> = Vec::new();
        let mut i = 0usize;
        while i < l.len() && tok.len() < ICP_TOK_MAX {
            while i < l.len() && (l[i] == b' ' || l[i] == b'\t') {
                i += 1;
            }
            if i >= l.len() {
                break;
            }
            let s0 = i;
            while i < l.len() && l[i] != b' ' && l[i] != b'\t' {
                i += 1;
            }
            tok.push(&l[s0..i]);
        }
        if i < l.len() {
            return icp_ref_bad(&mut out, "too many fields");
        }
        if tok.len() < 3 {
            return icp_ref_bad(&mut out, "need <port> <proto> <program>");
        }
        if tok.len() - 2 > ICP_MAX_ARGS {
            return icp_ref_bad(&mut out, "too many args");
        }
        if out.svc.len() >= ICP_MAX_SERVICES {
            return icp_ref_bad(&mut out, "too many services");
        }
        if !tcp_ok(tok[1]) {
            return icp_ref_bad(&mut out, "unsupported proto (only tcp)");
        }
        if tok[2].first() != Some(&b'/') {
            return icp_ref_bad(&mut out, "program must be an absolute path");
        }
        let port = match strtol_port(tok[0]) {
            Some(p) => p,
            None => return icp_ref_bad(&mut out, "bad port"),
        };
        if out.svc.iter().any(|s| s.port == port) {
            return icp_ref_bad(&mut out, "duplicate port");
        }
        if tok[2].len() >= ICP_PROG_MAX {
            return icp_ref_bad(&mut out, "program path too long");
        }
        let nargs = tok.len() - 2;
        let mut args: Vec<String> = Vec::with_capacity(nargs);
        for t in &tok[2..] {
            if t.len() >= ICP_ARG_MAX {
                return icp_ref_bad(&mut out, "arg too long");
            }
            args.push(ascii(t));
        }
        out.svc.push(IcpSvc {
            port,
            proto: "tcp".to_string(),
            prog: ascii(tok[2]),
            nargs,
            args,
        });
    }
    out
}

/// The shipped bounds, read back from the harness header dump.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct IcpHdr {
    pub tag: String,
    pub line_max: usize,
    pub arg_max: usize,
    pub max_args: usize,
    pub prog_max: usize,
    pub max_services: usize,
}

impl IcpHdr {
    fn expected(tag: &str) -> IcpHdr {
        IcpHdr {
            tag: tag.to_string(),
            line_max: ICP_LINE_MAX,
            arg_max: ICP_ARG_MAX,
            max_args: ICP_MAX_ARGS,
            prog_max: ICP_PROG_MAX,
            max_services: ICP_MAX_SERVICES,
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct IcpChecks {
    pub parse: bool,
    pub err: bool,
    pub svc: bool,
    pub bounds: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct IcpRun {
    pub checks: IcpChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub dut: IcpRecord,
    #[serde(skip)]
    pub reference: IcpRef,
    #[serde(skip)]
    pub raw: String,
}

fn hex_decode(s: &str) -> Result<Vec<u8>, String> {
    if s.len() % 2 != 0 {
        return Err(format!("odd hex {s:?}"));
    }
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(s.len() / 2);
    for i in (0..b.len()).step_by(2) {
        let hi = (b[i] as char)
            .to_digit(16)
            .ok_or_else(|| format!("bad hex {s:?}"))?;
        let lo = (b[i + 1] as char)
            .to_digit(16)
            .ok_or_else(|| format!("bad hex {s:?}"))?;
        out.push(((hi << 4) | lo) as u8);
    }
    Ok(out)
}

fn decode_str(s: &str) -> Result<Option<String>, String> {
    if s == "-" {
        return Ok(None);
    }
    Ok(Some(String::from_utf8_lossy(&hex_decode(s)?).into_owned()))
}

fn kv<'a>(tokens: &[&'a str], key: &str) -> Result<&'a str, String> {
    let prefix = format!("{key}=");
    for t in tokens {
        if let Some(v) = t.strip_prefix(&prefix) {
            return Ok(v);
        }
    }
    Err(format!("missing {key}= in {tokens:?}"))
}

struct IcpOutput {
    hdr: IcpHdr,
    rec: IcpRecord,
}

fn parse_output(text: &str, mode: IcpMut) -> Result<IcpOutput, String> {
    let mut hdr: Option<IcpHdr> = None;
    let mut rec = IcpRecord::default();
    let mut seen_z = false;
    for line in text.lines() {
        if let Some(rest) = line.strip_prefix("H ") {
            let t: Vec<&str> = rest.split_whitespace().collect();
            hdr = Some(IcpHdr {
                tag: kv(&t, "tag")?.to_string(),
                line_max: kv(&t, "line_max")?.parse().map_err(|e| format!("{e}"))?,
                arg_max: kv(&t, "arg_max")?.parse().map_err(|e| format!("{e}"))?,
                max_args: kv(&t, "max_args")?.parse().map_err(|e| format!("{e}"))?,
                prog_max: kv(&t, "prog_max")?.parse().map_err(|e| format!("{e}"))?,
                max_services: kv(&t, "max_services")?.parse().map_err(|e| format!("{e}"))?,
            });
        } else if let Some(rest) = line.strip_prefix("P ") {
            let t: Vec<&str> = rest.split_whitespace().collect();
            rec.rc = kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?;
            // The harness prints the untouched sentinel as hex; keep it
            // out of the differential so success means `no reason set`.
            rec.err = match decode_str(kv(&t, "err")?)? {
                Some(s) if s == ICP_ERR_UNSET => None,
                other => other,
            };
        } else if let Some(rest) = line.strip_prefix("N n=") {
            rec.n = rest.parse().map_err(|e| format!("{e}"))?;
        } else if let Some(rest) = line.strip_prefix("S ") {
            let t: Vec<&str> = rest.split_whitespace().collect();
            if t.len() < 5 {
                return Err(format!("short S record {line:?}"));
            }
            let port: u32 = kv(&t, "port")?.parse().map_err(|e| format!("{e}"))?;
            let nargs: usize = kv(&t, "nargs")?.parse().map_err(|e| format!("{e}"))?;
            let mut args = Vec::new();
            for j in 0..nargs {
                args.push(
                    decode_str(kv(&t, &format!("a{j}"))?)?
                        .unwrap_or_default(),
                );
            }
            rec.svc.push(IcpSvc {
                port: port as u16,
                proto: decode_str(kv(&t, "proto")?)?.unwrap_or_default(),
                prog: decode_str(kv(&t, "prog")?)?.unwrap_or_default(),
                nargs,
                args,
            });
        } else if line.starts_with("OVF ") {
            return Err(format!("harness overflow marker: {line}"));
        } else if line == "Z" {
            seen_z = true;
        }
    }
    let hdr = hdr.ok_or("missing H record")?;
    if hdr.tag != mode.tag() {
        return Err(format!(
            "stale harness build: {} vs {}",
            hdr.tag,
            mode.tag()
        ));
    }
    if !seen_z {
        return Err("missing Z record".into());
    }
    Ok(IcpOutput { hdr, rec })
}

fn bounds_ok(rec: &IcpRecord) -> bool {
    if rec.rc != 0 && rec.rc != -1 {
        return false;
    }
    if (rec.rc == 0) != rec.err.is_none() {
        return false;
    }
    if rec.n > ICP_MAX_SERVICES || rec.svc.len() != rec.n {
        return false;
    }
    rec.svc.iter().all(|s| {
        s.port >= 1
            && s.proto == "tcp"
            && s.prog.starts_with('/')
            && s.prog.len() < ICP_PROG_MAX
            && s.nargs >= 1
            && s.nargs <= ICP_MAX_ARGS
            && s.args.len() == s.nargs
            && s.args.iter().all(|a| a.len() < ICP_ARG_MAX)
    })
}

fn compute_checks(dut: &IcpRecord, reference: &IcpRef, hdr: &IcpHdr, replay: bool) -> IcpChecks {
    let mut c = IcpChecks {
        replay,
        pin: pins_ok() && hdr == &IcpHdr::expected(&hdr.tag),
        ..Default::default()
    };
    c.parse = dut.rc == reference.rc;
    c.err = dut.err == reference.err;
    c.svc = dut.svc == reference.svc;
    c.bounds = bounds_ok(dut);
    c
}

/// Differential run: the pinned parser against the reference model, twice.
pub fn run_icp(case: &IcpCase, mode: IcpMut) -> Result<IcpRun, String> {
    if !case.in_support() {
        return Err("inetd_conf_parse case out of support".into());
    }
    let exe = exe(mode)?;
    let arg = render_case(case);
    let out1 = run_hex(exe, mode, &arg)?;
    let out2 = run_hex(exe, mode, &arg)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1).into_owned();
    let out = parse_output(&text, mode)?;
    let reference = icp_reference(&case.text);
    let checks = compute_checks(&out.rec, &reference, &out.hdr, replay);
    let order: [(&str, bool); 6] = [
        ("parse", checks.parse),
        ("err", checks.err),
        ("svc", checks.svc),
        ("bounds", checks.bounds),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("icp:{n}"));
    Ok(IcpRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        dut: out.rec,
        reference,
        raw: text,
    })
}

/// The header dump of one clean run (bounds and build tag), for tests.
pub fn icp_header() -> Result<IcpHdr, String> {
    let exe = exe(IcpMut::Clean)?;
    let out = run_hex(exe, IcpMut::Clean, "-")?;
    let text = String::from_utf8_lossy(&out).into_owned();
    Ok(parse_output(&text, IcpMut::Clean)?.hdr)
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &IcpCase) -> Result<String, String> {
    let run = run_icp(case, IcpMut::Clean)?;
    let ref_rec = IcpRecord {
        rc: run.reference.rc,
        err: run.reference.err.clone(),
        n: run.reference.svc.len(),
        svc: run.reference.svc.clone(),
    };
    let mut rep = String::new();
    if run.dut != ref_rec {
        rep.push_str(&format!("dut: {:?}\nref: {:?}\n", run.dut, ref_rec));
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (port 0 accepted).
pub fn run_icp_clean(case: &IcpCase, mutate: bool) -> Result<IcpRun, String> {
    run_icp(case, if mutate { IcpMut::PortZero } else { IcpMut::Clean })
}
