//! ROCK Slice 45 `httpd_core_parse` (A2-1280): the A2-1263 revision of
//! `apps/maux/httpd_core.h` -- the request parser, router and response
//! formatters the Wozix httpd runs on the Apple IIe -- differential
//! against an independent Rust reference model and the read-only
//! `a2-1263` tree.
//!
//! The header is self-contained C (no maux headers) so it is compiled
//! **verbatim** on HOST from the sha256-pinned A2-1263 bytes
//! (`$A2_HCP_TREE`, sibling `a2-1263` default). This slice complements
//! `httpd_guestbook`, which pins the A2-1234 revision of the same header
//! through the full httpd state machine: here the parser and the
//! formatters are pinned at the unit level, including the A2-1250
//! `"<n> B"` tmpfs unit and the `(Wozix)` branding that only the newer
//! revision carries.
//!
//! What the slice pins:
//!
//! * **request line**: method up to 7 bytes, `GET`/`HEAD`/`POST`
//!   (case-sensitive, everything else 405), the path up to 159 bytes
//!   (160 is 414), `?` ends the path with the query skipped, CR / LF /
//!   CRLF, a missing HTTP version accepted, `HTTP/` with at least one
//!   major digit and an optional `.minor`, and a missing dot rejected.
//! * **headers**: only `POST` scans them; `Content-Length` digits with a
//!   `> 0x7FFF` bound and `-1` for anything malformed; `Content-Type:
//!   application/x-www-form-urlencoded` prefix match sets `form_type`;
//!   the blank line sets `body_off`, and a head still arriving leaves it
//!   0.
//! * **routing**: `..` anywhere (even `/a..b`) is 403, `/` and
//!   `/index.html` plus the three built-in pages are 200, everything
//!   else 404, a missing leading `/` is 400, and the scan stops at an
//!   embedded NUL (`/a\0..` is 404).
//! * **framing**: `HTTP/1.0`, the exact reason phrase per code
//!   (unknown codes are `Error`), `text/plain` when the caller passes no
//!   content type, `Content-Length` as an unsigned count (a negative
//!   `long` prints 2^64-n), and the bounds contract: `httpd_end` counts
//!   everything asked for and NUL-terminates at `cap - 1`, a truncated
//!   head keeps the last byte at `cap - 1`, `httpd_error` returns 0
//!   without a body when head plus body does not fit, and
//!   `httpd_metrics` returns -1 when the page fills the cap.
//! * **pages**: the /metrics Prometheus text and the /status page bytes,
//!   including the 60 Hz uptime, the tmpfs `B` unit, the
//!   `banks_free * 64` KiB figure and the random-access snapshot
//!   counters.
//!
//! Checks: `parse`, `req`, `route`, `ci`, `frame`, `put`, `page`, `pin`
//! and `replay`. Twenty-five mutations kill with exact signatures; every
//! mutation compiles cleanly under `-Wall -Wextra -Werror` so a kill is
//! always a semantic failure, never a build failure.

use crate::case::{HcpCase, HcpOp, HcpPut, HcpSnap};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

/// The pinned `apps/maux/httpd_core.h` hash (the A2-1250/A2-1075
/// revision as amended by A2-3615's anchored one-minute rate window):
/// a stale tree must never pass.
pub const HCP_CORE_SHA256: &str =
    "3291c225cce8d5e6a0b349643e8022cae9189a61133452405c9e732ab53547c7";
pub const HCP_CORE_REL: &str = "apps/maux/httpd_core.h";
/// The A2-1234 revision the `httpd_guestbook` slice pins, for contrast:
/// the two slices together bracket the A2-1250 unit and branding fix.
pub const HCP_OLD_CORE_SHA256: &str =
    "f750f5bdeb2b9d1323e9fbbeac6b7a4e246794fb4122c2ee29c8c93220be65f8";

/// The shipped status codes and guestbook bounds the model re-derives.
pub const HCP_DEFINES: [(&str, &str); 17] = [
    ("HTTPD_OK", "200"),
    ("HTTPD_BADREQ", "400"),
    ("HTTPD_FORBID", "403"),
    ("HTTPD_NOTFOUND", "404"),
    ("HTTPD_METHOD", "405"),
    ("HTTPD_TOOBIG", "413"),
    ("HTTPD_CTYPE", "415"),
    ("HTTPD_TOOMANY", "429"),
    ("HTTPD_ERROR", "500"),
    ("HTTPD_BUSY", "503"),
    ("HTTPD_FULL", "507"),
    ("HTTPD_POST_MAX", "512"),
    ("HTTPD_NAME_MAX", "24"),
    ("HTTPD_MSG_MAX", "64"),
    ("HTTPD_GUEST_MAX", "2048"),
    ("HTTPD_GUEST_TAIL", "192"),
    ("HTTPD_RATE_LIMIT", "6"),
];

/// Every reason phrase `httpd_reason` returns (each must appear once).
pub const HCP_REASONS: [&str; 11] = [
    "OK",
    "Bad Request",
    "Forbidden",
    "Not Found",
    "Method Not Allowed",
    "Payload Too Large",
    "Unsupported Media Type",
    "Too Many Requests",
    "Internal Server Error",
    "Service Unavailable",
    "Insufficient Storage",
];

/// The page literals the Rust model re-derives; each fragment must appear
/// exactly once in the pinned source (with the C `\n` escapes), so the
/// A2-1250 `" B"` unit cannot move behind the model's back.
pub const HCP_LITERALS: [(&str, &str); 9] = [
    ("L_TMPFS", "\"</li>\\n<li>tmpfs \""),
    ("L_DIRS", "\" dirs, \""),
    ("L_HTTPD", "\" B</li>\\n<li>httpd \""),
    ("L_ENTRIES", "\" entries, \""),
    ("L_REQ", "\" requests, \""),
    ("L_POSTS", "\" posts, \""),
    ("L_REFUSED", "\" refused</li>\\n<li>guestbook \""),
    ("L_GUESTB", "\" bytes</li>\\n<li>\""),
    ("L_BANKFREE", "\" KiB bank RAM free</li>\\n</ul>\\n\""),
];

/// Statements the reference model and the mutation needles rely on: each
/// must appear exactly once in the pinned header (a re-pin cannot move a
/// behavior without moving the model and the needles together).
pub const HCP_ANCHORS: [&str; 22] = [
    "while (i < len && buf[i] != ' ' && buf[i] != '\\r' && buf[i] != '\\n' && n < 7)",
    "if (n >= (int)sizeof r->path - 1)",
    "if (buf[i] == '?')",
    "if (i + 6 <= len && !memcmp(buf + i, \"HTTP/\", 5))",
    "strcmp(r->method, \"GET\") != 0",
    "if ((q < e && *q != '\\r') || v > 0x7FFF)",
    "r->body_len = (int)v;",
    "r->body_off = (int)(e - buf) + 1;",
    "if (k == 33)",
    "if (p[0] == '.' && p[1] == '.')",
    "if (strcmp(path, \"/\") == 0 || strcmp(path, \"/index.html\") == 0)",
    "case HTTPD_FORBID: return \"Forbidden\";",
    "default: return \"Error\";",
    "httpd_put(&o, \"HTTP/1.0 \");",
    "httpd_put(&o, ctype ? ctype : \"text/plain\");",
    "for (i = 0; i < 9; i++) {",
    "if (d != '0' || n)",
    "s->banks_free * 64UL",
    "v[0] = s->ticks / 60UL;",
    "if (i >= n)\n            return 0;",
    "r->method[0] == '\\0' || r->path[0] != '/'",
    "1983 Apple IIe (Wozix).</p>",
];

const HCP_HARNESS: &str = include_str!("httpd_core_parse/harness.c");

/// The C-string view of a byte string (up to the first NUL).
pub fn cstr(s: &[u8]) -> &[u8] {
    let n = s.iter().position(|&b| b == 0).unwrap_or(s.len());
    &s[..n]
}

/// Resolve the tree carrying the pinned `httpd_core.h`: `$A2_HCP_TREE`,
/// then this repo (the code under test), then the sibling `a2-1263`
/// worktree. A candidate must match the pin hash, not only the markers,
/// so a stale sibling can never mask a header change in this repo --
/// CI has no sibling and must fail loudly on a moved pin (A2-3629).
pub fn hcp_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_HCP_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    cands.push(root.clone());
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    let mut tried = Vec::new();
    for p in cands {
        let src = std::fs::read_to_string(p.join(HCP_CORE_REL)).unwrap_or_default();
        if hcp_markers_ok(&p) && crate::sha256::sha256_hex(src.as_bytes()) == HCP_CORE_SHA256 {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no httpd_core.h tree matching pin {HCP_CORE_SHA256} ({}); set A2_HCP_TREE or re-pin",
        tried.join(", ")
    ))
}

/// The A2-1263 revision markers: the Wozix branding and the A2-1250
/// `" B"` tmpfs unit (the A2-1234 revision has neither).
pub fn hcp_markers_ok(tree: &Path) -> bool {
    let src = std::fs::read_to_string(tree.join(HCP_CORE_REL)).unwrap_or_default();
    src.contains("int httpd_parse(")
        && src.contains("(Wozix)")
        && src.contains(r#"" B</li>\n<li>httpd ""#)
}

fn hcp_defines_ok(src: &str) -> bool {
    let mut got = std::collections::BTreeMap::new();
    for line in src.lines() {
        if let Some(rest) = line.strip_prefix("#define ") {
            let mut it = rest.split_whitespace();
            if let (Some(name), Some(value)) = (it.next(), it.next()) {
                if name.starts_with("HTTPD_") {
                    got.insert(name.to_string(), value.to_string());
                }
            }
        }
    }
    HCP_DEFINES
        .iter()
        .all(|(n, v)| got.get(*n).map(|g| g == v).unwrap_or(false))
}

/// The source pins: markers, anchors, defines, reason phrases, page
/// literals and the hash.
pub fn hcp_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let src = std::fs::read_to_string(tree.join(HCP_CORE_REL)).unwrap_or_default();
    let anchors = HCP_ANCHORS.iter().all(|a| src.matches(a).count() == 1);
    let reasons = HCP_REASONS
        .iter()
        .all(|e| src.matches(&format!("\"{e}\"")).count() == 1);
    let literals = HCP_LITERALS.iter().all(|(_, l)| src.matches(l).count() == 1);
    let hash = crate::sha256::sha256_hex(src.as_bytes()) == HCP_CORE_SHA256;
    vec![
        ("markers", hcp_markers_ok(tree)),
        ("anchors", anchors),
        ("defines", hcp_defines_ok(&src)),
        ("reasons", reasons),
        ("literals", literals),
        ("hash", hash),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        hcp_tree()
            .map(|t| hcp_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// The single-needle mutations of the pinned parser/formatter. Every one
/// compiles cleanly under `-Wall -Wextra -Werror`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HcpMut {
    Clean,
    /// The method stops after 5 bytes.
    MethodCap,
    /// The path accepts 160 bytes instead of 414.
    PathCap,
    /// `?` no longer ends the path.
    QueryKeep,
    /// `HTTP/1` without a dot is accepted.
    VersionNoDot,
    /// The version must be lower-case `http/`.
    VersionPrefix,
    /// `GET` is matched lower-case.
    MethodCase,
    /// `Content-Length` accepts up to 0x7FFFFFFF.
    CLBound,
    /// `Content-Length: n` becomes n + 1.
    CLLen,
    /// The content type needs only 32 matching bytes.
    FormEq,
    /// `body_off` drops the +1.
    BodyOff,
    /// 403 is phrased `forbidden`.
    ReasonForbid,
    /// Unknown codes are phrased `Unknown`.
    ReasonUnknown,
    /// The status line says `HTTP/1.1`.
    HeadProto,
    /// A missing content type becomes an empty one.
    TypeDefault,
    /// The decimal power table drops the 10s entry.
    PutuTen,
    /// Leading zeroes stop being suppressed.
    PutuPush,
    /// `/..` alone is no longer forbidden.
    RouteDot,
    /// `/` is no longer a built-in page.
    RouteRoot,
    /// The bank-free KiB figure halves.
    IndexUnit,
    /// The tmpfs `B` unit is dropped (the A2-1250 regression).
    TmpfsUnit,
    /// The error page says `maux`.
    WozixError,
    /// Uptime divides by 30 instead of 60.
    MetricsTick,
    /// `httpd_ci` allows one byte past `n`.
    CiBound,
    /// A relative request path is accepted.
    PathLead,
    /// Headers are scanned for non-POST methods.
    HeaderPost,
}

impl HcpMut {
    pub const COUNT: usize = 26;

    pub fn index(self) -> usize {
        match self {
            HcpMut::Clean => 0,
            HcpMut::MethodCap => 1,
            HcpMut::PathCap => 2,
            HcpMut::QueryKeep => 3,
            HcpMut::VersionNoDot => 4,
            HcpMut::VersionPrefix => 5,
            HcpMut::MethodCase => 6,
            HcpMut::CLBound => 7,
            HcpMut::CLLen => 8,
            HcpMut::FormEq => 9,
            HcpMut::BodyOff => 10,
            HcpMut::ReasonForbid => 11,
            HcpMut::ReasonUnknown => 12,
            HcpMut::HeadProto => 13,
            HcpMut::TypeDefault => 14,
            HcpMut::PutuTen => 15,
            HcpMut::PutuPush => 16,
            HcpMut::RouteDot => 17,
            HcpMut::RouteRoot => 18,
            HcpMut::IndexUnit => 19,
            HcpMut::TmpfsUnit => 20,
            HcpMut::WozixError => 21,
            HcpMut::MetricsTick => 22,
            HcpMut::CiBound => 23,
            HcpMut::PathLead => 24,
            HcpMut::HeaderPost => 25,
        }
    }

    pub fn tag(self) -> &'static str {
        match self {
            HcpMut::Clean => "clean",
            HcpMut::MethodCap => "method-cap",
            HcpMut::PathCap => "path-cap",
            HcpMut::QueryKeep => "query-keep",
            HcpMut::VersionNoDot => "version-no-dot",
            HcpMut::VersionPrefix => "version-prefix",
            HcpMut::MethodCase => "method-case",
            HcpMut::CLBound => "cl-bound",
            HcpMut::CLLen => "cl-len",
            HcpMut::FormEq => "form-eq",
            HcpMut::BodyOff => "body-off",
            HcpMut::ReasonForbid => "reason-forbid",
            HcpMut::ReasonUnknown => "reason-unknown",
            HcpMut::HeadProto => "head-proto",
            HcpMut::TypeDefault => "type-default",
            HcpMut::PutuTen => "putu-ten",
            HcpMut::PutuPush => "putu-push",
            HcpMut::RouteDot => "route-dot",
            HcpMut::RouteRoot => "route-root",
            HcpMut::IndexUnit => "index-unit",
            HcpMut::TmpfsUnit => "tmpfs-unit",
            HcpMut::WozixError => "wozix-error",
            HcpMut::MetricsTick => "metrics-tick",
            HcpMut::CiBound => "ci-bound",
            HcpMut::PathLead => "path-lead",
            HcpMut::HeaderPost => "header-post",
        }
    }

    fn needle_repl(self) -> Option<(&'static str, &'static str)> {
        Some(match self {
            HcpMut::Clean => return None,
            HcpMut::MethodCap => (
                "while (i < len && buf[i] != ' ' && buf[i] != '\\r' && buf[i] != '\\n' && n < 7)",
                "while (i < len && buf[i] != ' ' && buf[i] != '\\r' && buf[i] != '\\n' && n < 5) /* A2-1280 mutation */",
            ),
            HcpMut::PathCap => (
                "if (n >= (int)sizeof r->path - 1)",
                "if (n >= (int)sizeof r->path) /* A2-1280 mutation */",
            ),
            HcpMut::QueryKeep => (
                "if (buf[i] == '?')\n            break;",
                "if (buf[i] == '?') { /* A2-1280 mutation */ }",
            ),
            HcpMut::VersionNoDot => (
                "} else {\n                return HTTPD_BADREQ;\n            }",
                "} /* A2-1280 mutation: no-dot version accepted */",
            ),
            HcpMut::VersionPrefix => (
                "!memcmp(buf + i, \"HTTP/\", 5)",
                "!memcmp(buf + i, \"http/\", 5) /* A2-1280 mutation */",
            ),
            HcpMut::MethodCase => (
                "strcmp(r->method, \"GET\") != 0",
                "strcmp(r->method, \"get\") != 0 /* A2-1280 mutation */",
            ),
            HcpMut::CLBound => (
                "|| v > 0x7FFF",
                "|| v > 0x7FFFFFFF /* A2-1280 mutation */",
            ),
            HcpMut::CLLen => (
                "r->body_len = (int)v;",
                "r->body_len = (int)v + 1; /* A2-1280 mutation */",
            ),
            HcpMut::FormEq => ("if (k == 33)", "if (k == 32) /* A2-1280 mutation */"),
            HcpMut::BodyOff => (
                "r->body_off = (int)(e - buf) + 1;",
                "r->body_off = (int)(e - buf); /* A2-1280 mutation */",
            ),
            HcpMut::ReasonForbid => (
                "case HTTPD_FORBID: return \"Forbidden\";",
                "case HTTPD_FORBID: return \"forbidden\"; /* A2-1280 mutation */",
            ),
            HcpMut::ReasonUnknown => (
                "default: return \"Error\";",
                "default: return \"Unknown\"; /* A2-1280 mutation */",
            ),
            HcpMut::HeadProto => (
                "httpd_put(&o, \"HTTP/1.0 \");",
                "httpd_put(&o, \"HTTP/1.1 \"); /* A2-1280 mutation */",
            ),
            HcpMut::TypeDefault => (
                "httpd_put(&o, ctype ? ctype : \"text/plain\");",
                "httpd_put(&o, ctype ? ctype : \"\"); /* A2-1280 mutation */",
            ),
            HcpMut::PutuTen => (
                "for (i = 0; i < 9; i++) {",
                "for (i = 0; i < 8; i++) { /* A2-1280 mutation */",
            ),
            HcpMut::PutuPush => (
                "if (d != '0' || n)",
                "if (d != '0' && n) /* A2-1280 mutation */",
            ),
            HcpMut::RouteDot => (
                "if (p[0] == '.' && p[1] == '.')",
                "if (p[0] == '.' && p[1] == '.' && p[2] != '\\0') /* A2-1280 mutation */",
            ),
            HcpMut::RouteRoot => (
                "if (strcmp(path, \"/\") == 0 || strcmp(path, \"/index.html\") == 0)",
                "if (strcmp(path, \"//\") == 0 || strcmp(path, \"/index.html\") == 0) /* A2-1280 mutation */",
            ),
            HcpMut::IndexUnit => (
                "s->banks_free * 64UL",
                "s->banks_free * 32UL /* A2-1280 mutation */",
            ),
            HcpMut::TmpfsUnit => (
                r#"L_HTTPD[] HTTPD_LC_RO = " B</li>\n<li>httpd ";"#,
                r#"L_HTTPD[] HTTPD_LC_RO = "</li>\n<li>httpd "; /* A2-1280 mutation */"#,
            ),
            HcpMut::WozixError => (
                "1983 Apple IIe (Wozix).</p>",
                "1983 Apple IIe (maux).</p> /* A2-1280 mutation */",
            ),
            HcpMut::MetricsTick => (
                "v[0] = s->ticks / 60UL;",
                "v[0] = s->ticks / 30UL; /* A2-1280 mutation */",
            ),
            HcpMut::CiBound => (
                "if (i >= n)\n            return 0;",
                "if (i > n) /* A2-1280 mutation */\n            return 0;",
            ),
            HcpMut::PathLead => (
                "if (r->method[0] == '\\0' || r->path[0] != '/')",
                "if (r->method[0] == '\\0' || 0) /* A2-1280 mutation */",
            ),
            HcpMut::HeaderPost => (
                "if (r->method[0] != 'P')",
                "if (r->method[0] == 'P') /* A2-1280 mutation */",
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

fn build_dir(mode: HcpMut) -> PathBuf {
    // Counter suffix: cargo test threads in one binary share a pid, and
    // concurrent gcc writes to one exe path race under rock-parallel.
    static N: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-hcp-{}-{}-{n}",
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

fn build_exe(mode: HcpMut) -> Result<PathBuf, String> {
    let tree = hcp_tree()?;
    let p = tree.join(HCP_CORE_REL);
    let src = std::fs::read_to_string(&p).map_err(|e| format!("read {}: {e}", p.display()))?;
    check_sha("httpd_core.h", &src, HCP_CORE_SHA256)?;
    for a in HCP_ANCHORS {
        if src.matches(a).count() != 1 {
            return Err(format!("httpd_core.h anchor {a:?}: {} hits", src.matches(a).count()));
        }
    }
    for e in HCP_REASONS {
        if src.matches(&format!("\"{e}\"")).count() != 1 {
            return Err(format!("httpd_core.h reason literal {e:?} not unique"));
        }
    }
    for (n, l) in HCP_LITERALS {
        if src.matches(l).count() != 1 {
            return Err(format!("httpd_core.h literal {n} not unique"));
        }
    }
    if !hcp_defines_ok(&src) {
        return Err("httpd_core.h bounds moved".into());
    }
    let header = mode.apply(&src)?;
    if !header.contains("int httpd_parse(")
        || !header.contains("int httpd_route(")
        || !header.contains("int httpd_metrics(")
        || !header.contains("#define HTTPD_OK")
    {
        return Err("mutated header lost a contract marker".into());
    }

    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("httpd_core.h"), &header).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), HCP_HARNESS).map_err(|e| e.to_string())?;

    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("hcp");
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DHCP_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc httpd_core_parse ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: HcpMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; HcpMut::COUNT] =
        [const { OnceLock::new() }; HcpMut::COUNT];
    S[mode.index()]
        .get_or_init(|| build_exe(mode))
        .as_ref()
        .map_err(|e| e.clone())
}

fn hex_raw(b: &[u8]) -> String {
    let mut s = String::with_capacity(b.len() * 2);
    for x in b {
        s.push_str(&format!("{x:02x}"));
    }
    s
}

fn hex_str(b: &[u8]) -> String {
    if b.is_empty() {
        return "-".to_string();
    }
    hex_raw(b)
}

fn decode_hex_str(s: &str) -> Result<Vec<u8>, String> {
    if s == "-" {
        return Ok(Vec::new());
    }
    if s.len() % 2 != 0 {
        return Err(format!("odd hex {s:?}"));
    }
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(s.len() / 2);
    for i in (0..b.len()).step_by(2) {
        let hi = (b[i] as char).to_digit(16).ok_or_else(|| format!("bad hex {s:?}"))?;
        let lo = (b[i + 1] as char).to_digit(16).ok_or_else(|| format!("bad hex {s:?}"))?;
        out.push(((hi << 4) | lo) as u8);
    }
    Ok(out)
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

/// Render the harness script for one case.
pub fn render_script(case: &HcpCase) -> String {
    let mut out = String::new();
    for op in &case.ops {
        match op {
            HcpOp::Parse { text } => {
                out.push_str("P ");
                out.push_str(&hex_str(text));
            }
            HcpOp::Route { path } => {
                out.push_str("R ");
                out.push_str(&hex_str(path));
            }
            HcpOp::Ci { s, n, lit } => {
                out.push_str(&format!("C {} {n} {}", hex_str(s), hex_str(lit)));
            }
            HcpOp::Head { code, ctype, bodylen, cap } => {
                // `N` is the NULL content type; `-` is an empty string.
                out.push_str(&format!(
                    "H {code} {bodylen} {cap} {}",
                    ctype
                        .as_deref()
                        .map(hex_str)
                        .unwrap_or_else(|| "N".to_string())
                ));
            }
            HcpOp::Error { code, cap } => {
                out.push_str(&format!("E {code} {cap}"));
            }
            HcpOp::Put { cap, items } => {
                out.push_str(&format!("F {cap} "));
                for it in items {
                    match it {
                        HcpPut::U(v) => out.push_str(&format!("u{v:016x}")),
                        HcpPut::S(b) => out.push_str(&format!("s{:04x}{}", b.len(), hex_raw(b))),
                        HcpPut::C(c) => out.push_str(&format!("c{c:02x}")),
                    }
                }
            }
            HcpOp::Page { which, cap, snap } => {
                let op_ch = if *which == 0 { 'M' } else { 'I' };
                out.push_str(&format!(
                    "{op_ch} {cap} {}",
                    snap.hostname
                        .as_deref()
                        .map(hex_str)
                        .unwrap_or_else(|| "N".to_string())
                ));
                for v in &snap.v {
                    out.push_str(&format!(" {v:016x}"));
                }
            }
        }
        out.push('\n');
    }
    if out.is_empty() {
        return "-".to_string();
    }
    out
}

fn run_script(exe: &Path, script: &str) -> Result<Vec<u8>, String> {
    let out = Command::new(exe)
        .arg(script)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .map_err(|e| format!("spawn httpd_core_parse harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "httpd_core_parse harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

/// The parsed request record (`struct httpd_req` after a successful or
/// partial parse).
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct HcpReq {
    pub method: Vec<u8>,
    pub path: Vec<u8>,
    pub major: i32,
    pub minor: i32,
    pub keep_alive: i32,
    pub body_off: i32,
    pub body_len: i32,
    pub form_type: i32,
}

/// One record, in op order; the tag of the variant is the op that made it.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum HcpRec {
    /// `text` empty means the C never touched the struct (`nonce`).
    Parse { rc: i32, nonce: bool, req: HcpReq, route: i32 },
    Route { rc: i32 },
    Ci { rc: i32 },
    Head { rc: i32, bytes: Vec<u8> },
    Error { rc: i32, bytes: Vec<u8> },
    Put { rc: i32, bytes: Vec<u8> },
    Page { rc: i32, bytes: Vec<u8> },
}

/// The seven-way differential plus the source and replay pins.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct HcpChecks {
    pub parse: bool,
    pub req: bool,
    pub route: bool,
    pub ci: bool,
    pub frame: bool,
    pub put: bool,
    pub page: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct HcpRun {
    pub checks: HcpChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub dut: Vec<HcpRec>,
    #[serde(skip)]
    pub reference: Vec<HcpRec>,
    #[serde(skip)]
    pub raw: String,
}

fn parse_output(text: &str, mode: HcpMut) -> Result<Vec<HcpRec>, String> {
    let mut out = Vec::new();
    let mut tag_ok = false;
    for line in text.lines() {
        if let Some(rest) = line.strip_prefix("H tag=") {
            if rest != mode.tag() {
                return Err(format!("stale harness build: {} vs {}", rest, mode.tag()));
            }
            tag_ok = true;
            continue;
        }
        if let Some(rest) = line.strip_prefix("P ") {
            let t: Vec<&str> = rest.split_whitespace().collect();
            let rc = kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?;
            if t.contains(&"nonce=1") {
                out.push(HcpRec::Parse { rc, nonce: true, req: HcpReq::default(), route: 0 });
            } else {
                out.push(HcpRec::Parse {
                    rc,
                    nonce: false,
                    req: HcpReq {
                        method: decode_hex_str(kv(&t, "method")?)?,
                        path: decode_hex_str(kv(&t, "path")?)?,
                        major: kv(&t, "major")?.parse().map_err(|e| format!("{e}"))?,
                        minor: kv(&t, "minor")?.parse().map_err(|e| format!("{e}"))?,
                        keep_alive: kv(&t, "keep")?.parse().map_err(|e| format!("{e}"))?,
                        body_off: kv(&t, "body_off")?.parse().map_err(|e| format!("{e}"))?,
                        body_len: kv(&t, "body_len")?.parse().map_err(|e| format!("{e}"))?,
                        form_type: kv(&t, "form")?.parse().map_err(|e| format!("{e}"))?,
                    },
                    route: kv(&t, "route")?.parse().map_err(|e| format!("{e}"))?,
                });
            }
            continue;
        }
        if let Some(rest) = line.strip_prefix("R rc=") {
            out.push(HcpRec::Route { rc: rest.parse().map_err(|e| format!("{e}"))? });
            continue;
        }
        if let Some(rest) = line.strip_prefix("C rc=") {
            out.push(HcpRec::Ci { rc: rest.parse().map_err(|e| format!("{e}"))? });
            continue;
        }
        let (kind, rest) = if let Some(r) = line.strip_prefix("H rc=") {
            ('H', r)
        } else if let Some(r) = line.strip_prefix("E rc=") {
            ('E', r)
        } else if let Some(r) = line.strip_prefix("F rc=") {
            ('F', r)
        } else if let Some(r) = line.strip_prefix("M rc=") {
            ('M', r)
        } else if let Some(r) = line.strip_prefix("I rc=") {
            ('I', r)
        } else if line.is_empty() {
            continue;
        } else {
            return Err(format!("unexpected harness line {line:?}"));
        };
        let mut it = rest.splitn(2, ' ');
        let rc: i32 = it.next().unwrap_or("").parse().map_err(|e| format!("{e}"))?;
        let bytes = decode_hex_str(it.next().unwrap_or("-"))?;
        out.push(match kind {
            'H' => HcpRec::Head { rc, bytes },
            'E' => HcpRec::Error { rc, bytes },
            'F' => HcpRec::Put { rc, bytes },
            'M' | 'I' => HcpRec::Page { rc, bytes },
            _ => unreachable!(),
        });
    }
    if !tag_ok {
        return Err("missing harness build tag".into());
    }
    Ok(out)
}

fn same_shape(a: &HcpRec, b: &HcpRec) -> bool {
    matches!(
        (a, b),
        (HcpRec::Parse { .. }, HcpRec::Parse { .. })
            | (HcpRec::Route { .. }, HcpRec::Route { .. })
            | (HcpRec::Ci { .. }, HcpRec::Ci { .. })
            | (HcpRec::Head { .. }, HcpRec::Head { .. })
            | (HcpRec::Error { .. }, HcpRec::Error { .. })
            | (HcpRec::Put { .. }, HcpRec::Put { .. })
            | (HcpRec::Page { .. }, HcpRec::Page { .. })
    )
}

fn zipped(dut: &[HcpRec], r: &[HcpRec], f: &dyn Fn(&HcpRec, &HcpRec) -> bool) -> bool {
    dut.len() == r.len()
        && dut
            .iter()
            .zip(r)
            .all(|(d, rr)| same_shape(d, rr) && f(d, rr))
}

fn compute_checks(dut: &[HcpRec], r: &[HcpRec], replay: bool) -> HcpChecks {
    HcpChecks {
        parse: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Parse { rc: a, .. }, HcpRec::Parse { rc: b, .. }) => a == b,
            _ => true,
        }),
        req: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Parse { req: a, .. }, HcpRec::Parse { req: b, .. }) => a == b,
            _ => true,
        }),
        route: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Parse { route: a, .. }, HcpRec::Parse { route: b, .. }) => a == b,
            (HcpRec::Route { rc: a }, HcpRec::Route { rc: b }) => a == b,
            _ => true,
        }),
        ci: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Ci { rc: a }, HcpRec::Ci { rc: b }) => a == b,
            _ => true,
        }),
        frame: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Head { rc: a, bytes: x }, HcpRec::Head { rc: b, bytes: y }) => a == b && x == y,
            (HcpRec::Error { rc: a, bytes: x }, HcpRec::Error { rc: b, bytes: y }) => a == b && x == y,
            _ => true,
        }),
        put: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Put { rc: a, bytes: x }, HcpRec::Put { rc: b, bytes: y }) => a == b && x == y,
            _ => true,
        }),
        page: zipped(dut, r, &|d, rr| match (d, rr) {
            (HcpRec::Page { rc: a, bytes: x }, HcpRec::Page { rc: b, bytes: y }) => a == b && x == y,
            _ => true,
        }),
        pin: pins_ok(),
        replay,
    }
}

/// Differential run: the pinned header against the reference model, twice.
pub fn run_hcp(case: &HcpCase, mode: HcpMut) -> Result<HcpRun, String> {
    if !case.in_support() {
        return Err("httpd_core_parse case out of support".into());
    }
    let exe = exe(mode)?;
    let script = render_script(case);
    let out1 = run_script(exe, &script)?;
    let out2 = run_script(exe, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1).into_owned();
    let dut = parse_output(&text, mode)?;
    if dut.len() != case.ops.len() {
        return Err(format!(
            "harness produced {} records for {} ops: {text:?}",
            dut.len(),
            case.ops.len()
        ));
    }
    let reference = hcp_reference(case);
    let checks = compute_checks(&dut, &reference, replay);
    let order: [(&str, bool); 9] = [
        ("parse", checks.parse),
        ("req", checks.req),
        ("route", checks.route),
        ("ci", checks.ci),
        ("frame", checks.frame),
        ("put", checks.put),
        ("page", checks.page),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("hcp:{n}"));
    Ok(HcpRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        dut,
        reference,
        raw: text,
    })
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn hcp_diff_report(case: &HcpCase) -> Result<String, String> {
    let run = run_hcp(case, HcpMut::Clean)?;
    let mut rep = String::new();
    for (i, (d, r)) in run.dut.iter().zip(&run.reference).enumerate() {
        if d != r {
            rep.push_str(&format!("op {i}:\n  dut: {d:?}\n  ref: {r:?}\n"));
        }
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the lower-case method match), which any valid `GET` request witnesses.
pub fn run_hcp_clean(case: &HcpCase, mutate: bool) -> Result<HcpRun, String> {
    run_hcp(case, if mutate { HcpMut::MethodCase } else { HcpMut::Clean })
}

// ---------------------------------------------------------------------------
// The independent reference model.
// ---------------------------------------------------------------------------

const L_TMPFS: &[u8] = b"</li>\n<li>tmpfs ";
const L_DIRS: &[u8] = b" dirs, ";
const L_HTTPD: &[u8] = b" B</li>\n<li>httpd ";
const L_ENTRIES: &[u8] = b" entries, ";
const L_REQ: &[u8] = b" requests, ";
const L_POSTS: &[u8] = b" posts, ";
const L_REFUSED: &[u8] = b" refused</li>\n<li>guestbook ";
const L_GUESTB: &[u8] = b" bytes</li>\n<li>";
const L_BANKFREE: &[u8] = b" KiB bank RAM free</li>\n</ul>\n<p><a href=/status>/status</a> \
<a href=/guestbook>/guestbook</a> <a href=/metrics>/metrics</a></p>\n</body></html>\n";
const L_FORMCT: &[u8] = b"application/x-www-form-urlencoded";

/// The bounds-checked formatter port (`struct httpd_out`).
#[derive(Clone, Debug)]
struct Out {
    buf: Vec<u8>,
    len: i64,
    cap: i64,
}

impl Out {
    fn new(cap: i64) -> Out {
        let cap = cap.max(0);
        Out { buf: vec![0x5A; cap as usize], len: 0, cap }
    }
    fn put(&mut self, s: &[u8]) {
        for &c in cstr(s) {
            if self.len < self.cap - 1 {
                self.buf[self.len as usize] = c;
            }
            self.len += 1;
        }
    }
    fn putc(&mut self, c: u8) {
        if self.len < self.cap - 1 {
            self.buf[self.len as usize] = c;
        }
        self.len += 1;
    }
    fn putu(&mut self, v: u64) {
        self.put(v.to_string().as_bytes());
    }
    fn end(&mut self) -> i64 {
        if self.cap > 0 {
            let i = self.len.min(self.cap - 1) as usize;
            self.buf[i] = 0;
        }
        self.len
    }
}

/// The bytes a caller can inspect: `cap` bytes when the result hit (or
/// passed) the cap, otherwise the result plus its terminator. `zero_cap`
/// covers httpd_error's 0 (the head fit, the body did not) and
/// httpd_metrics' -1 (truncated).
fn visible_bytes(out: &Out, rc: i64, zero_cap: bool) -> Vec<u8> {
    let cap = out.cap;
    if cap <= 0 {
        return Vec::new();
    }
    let n = if zero_cap && rc == 0 {
        cap
    } else if rc >= 0 && rc < cap {
        rc + 1
    } else {
        cap
    };
    out.buf[..n as usize].to_vec()
}

fn reason(code: i32) -> &'static str {
    match code {
        200 => "OK",
        400 => "Bad Request",
        403 => "Forbidden",
        404 => "Not Found",
        405 => "Method Not Allowed",
        413 => "Payload Too Large",
        415 => "Unsupported Media Type",
        429 => "Too Many Requests",
        500 => "Internal Server Error",
        503 => "Service Unavailable",
        507 => "Insufficient Storage",
        _ => "Error",
    }
}

/// `httpd_ci`: a case-insensitive prefix match of `lit` in `s[..n]`.
pub fn hcp_ci(s: &[u8], n: usize, lit: &[u8]) -> i32 {
    let lit = cstr(lit);
    for (i, &l) in lit.iter().enumerate() {
        if i >= n {
            return 0;
        }
        let mut c = s.get(i).copied().unwrap_or(0);
        if c.is_ascii_uppercase() {
            c = c + 32;
        }
        if c != l {
            return 0;
        }
    }
    1
}

/// `httpd_route`: 200 / 403 / 404 for a C-string path.
pub fn hcp_route(path: &[u8]) -> i32 {
    let path = cstr(path);
    if path.first() != Some(&b'/') {
        return 400;
    }
    for i in 0..path.len() {
        if path[i] == b'.' && path.get(i + 1) == Some(&b'.') {
            return 403;
        }
    }
    if path == b"/" || path == b"/index.html" {
        return 200;
    }
    if path == b"/metrics" || path == b"/status" || path == b"/guestbook" {
        return 200;
    }
    404
}

/// `httpd_head`: the exact status line and headers.
pub fn hcp_head(code: i32, ctype: Option<&[u8]>, bodylen: i64, cap: i64) -> (i64, Vec<u8>) {
    let mut o = Out::new(cap);
    let rc = head_into(&mut o, code, ctype, bodylen);
    (rc, visible_bytes(&o, rc, false))
}

fn head_into(o: &mut Out, code: i32, ctype: Option<&[u8]>, bodylen: i64) -> i64 {
    o.put(b"HTTP/1.0 ");
    o.putu((code as u32) as u64);
    o.put(b" ");
    o.put(reason(code).as_bytes());
    o.put(b"\r\nContent-Type: ");
    o.put(ctype.unwrap_or(b"text/plain"));
    o.put(b"\r\nContent-Length: ");
    o.putu(bodylen as u64);
    o.put(b"\r\nConnection: close\r\n\r\n");
    o.end()
}

/// `httpd_error`: head plus the small HTML body, or 0 when it all does
/// not fit.
pub fn hcp_error(code: i32, cap: i64) -> (i64, Vec<u8>) {
    let mut body = Out::new(160);
    body.put(b"<html><body><h1>");
    body.putu((code as u32) as u64);
    body.put(b" ");
    body.put(reason(code).as_bytes());
    body.put(b"</h1><p>Served by a 1983 Apple IIe (Wozix).</p></body></html>\n");
    let bl = body.end();
    let mut out = Out::new(cap);
    let n = head_into(&mut out, code, Some(b"text/html"), bl);
    if n + bl > cap {
        return (0, visible_bytes(&out, 0, true));
    }
    let (n, bl) = (n as usize, bl as usize);
    if n + bl <= out.buf.len() {
        out.buf[n..n + bl].copy_from_slice(&body.buf[..bl]);
    }
    let rc = (n + bl) as i64;
    (rc, visible_bytes(&out, rc, false))
}

/// `httpd_metrics`: the Prometheus text, or -1 when it fills the cap.
pub fn hcp_metrics(s: &HcpSnap, cap: i64) -> (i64, Vec<u8>) {
    static NAMES: [(&str, &str, &str); 12] = [
        ("apple2_uptime_seconds", "Seconds since boot", "gauge"),
        ("apple2_ramworks_banks_total", "RamWorks banks present", "gauge"),
        ("apple2_ramworks_banks_used", "RamWorks banks in use", "gauge"),
        ("apple2_ramworks_banks_free", "RamWorks banks free", "gauge"),
        ("apple2_syscalls_total", "Syscall entries", "counter"),
        ("apple2_context_switches_total", "Scheduler switches", "counter"),
        ("apple2_disk_reads_total", "ProDOS MLI READ calls", "counter"),
        ("apple2_disk_writes_total", "ProDOS MLI WRITE calls", "counter"),
        ("apple2_pipe_reads_total", "Pipe reads", "counter"),
        ("apple2_pipe_writes_total", "Pipe writes", "counter"),
        ("apple2_procs_active", "Processes not unused", "gauge"),
        ("apple2_serial_overruns_total", "Gateway serial overruns", "counter"),
    ];
    let v: [u64; 12] = [
        s.v[0] / 60,
        s.v[1],
        s.v[1].wrapping_sub(s.v[2]),
        s.v[2],
        s.v[3],
        s.v[4],
        s.v[7],
        s.v[8],
        s.v[9],
        s.v[10],
        s.v[11],
        s.v[12],
    ];
    let mut o = Out::new(cap);
    for i in 0..12 {
        o.put(b"# HELP ");
        o.put(NAMES[i].0.as_bytes());
        o.put(b" ");
        o.put(NAMES[i].1.as_bytes());
        o.put(b"\n# TYPE ");
        o.put(NAMES[i].0.as_bytes());
        o.put(b" ");
        o.put(NAMES[i].2.as_bytes());
        o.put(b"\n");
        o.put(NAMES[i].0.as_bytes());
        o.put(b" ");
        o.putu(v[i]);
        o.put(b"\n");
    }
    let len = o.end();
    let rc = if len < cap { len } else { -1 };
    (rc, visible_bytes(&o, rc, true))
}

/// `httpd_index`: the /status page.
pub fn hcp_index(s: &HcpSnap, cap: i64) -> (i64, Vec<u8>) {
    let mut o = Out::new(cap);
    o.put(b"<html><head><title>Wozix on an Apple IIe</title></head><body>\n\
            <h1>Served by a 1983 Apple IIe (Wozix)</h1>\n<p>host ");
    o.put(s.hostname.as_deref().unwrap_or(b"apple2e"));
    o.put(b" &middot; uptime ");
    o.putu(s.v[0] / 60);
    o.put(b" s &middot; ");
    o.putu(s.v[11]);
    o.put(b" process");
    o.put(if s.v[11] == 1 { b"" } else { b"es" });
    o.put(b"</p>\n<ul>\n<li>RamWorks banks: ");
    o.putu(s.v[1].wrapping_sub(s.v[2]));
    o.put(b" used, ");
    o.putu(s.v[2]);
    o.put(b" free of ");
    o.putu(s.v[1]);
    o.put(b"</li>\n<li>syscalls ");
    o.putu(s.v[3]);
    o.put(b" &middot; context switches ");
    o.putu(s.v[4]);
    o.put(b"</li>\n<li>disk reads ");
    o.putu(s.v[7]);
    o.put(b" &middot; disk writes ");
    o.putu(s.v[8]);
    o.put(b"</li>\n<li>pipe reads ");
    o.putu(s.v[9]);
    o.put(b" &middot; pipe writes ");
    o.putu(s.v[10]);
    o.put(b"</li>\n<li>serial overruns ");
    o.putu(s.v[12]);
    o.put(L_TMPFS);
    o.putu(s.v[13]);
    o.put(L_DIRS);
    o.putu(s.v[14]);
    o.put(L_HTTPD);
    o.putu(s.v[15]);
    o.put(L_REQ);
    o.putu(s.v[16]);
    o.put(L_POSTS);
    o.putu(s.v[17]);
    o.put(L_REFUSED);
    o.putu(s.v[18]);
    o.put(L_ENTRIES);
    o.putu(s.v[19]);
    o.put(L_GUESTB);
    o.putu(s.v[2].wrapping_mul(64));
    o.put(L_BANKFREE);
    let rc = o.end();
    (rc, visible_bytes(&o, rc, false))
}

/// `httpd_put`/`putu`/`putc` sequences and `httpd_end`.
pub fn hcp_put_script(cap: i64, items: &[HcpPut]) -> (i64, Vec<u8>) {
    let mut o = Out::new(cap);
    for it in items {
        match it {
            HcpPut::U(v) => o.putu(*v),
            HcpPut::S(b) => o.put(b),
            HcpPut::C(c) => o.putc(*c),
        }
    }
    let rc = o.end();
    (rc, visible_bytes(&o, rc, false))
}

/// `httpd_headers`: the Content-Length / Content-Type scan after the
/// request line.
fn hcp_headers(r: &mut HcpReq, text: &[u8], from: usize) {
    let end = text.len();
    r.body_off = 0;
    if r.method.first() != Some(&b'P') {
        return;
    }
    let mut p = from;
    while p < end && text[p] != b'\n' {
        p += 1;
    }
    p += 1;
    while p <= end {
        let mut e = p;
        while e < end && text[e] != b'\n' {
            e += 1;
        }
        if e == p || (e == p + 1 && text[p] == b'\r') {
            if e < end {
                r.body_off = e as i32 + 1;
            }
            return;
        }
        if hcp_ci(&text[p..e], e - p, b"content-length:") == 1 {
            let mut q = p + 15;
            while q < e && text[q] == b' ' {
                q += 1;
            }
            let mut v: u32 = 0;
            while q < e && text[q].is_ascii_digit() {
                v = v.wrapping_mul(10).wrapping_add((text[q] - b'0') as u32);
                q += 1;
            }
            if (q < e && text[q] != b'\r') || v > 0x7FFF {
                r.body_len = -1;
            } else {
                r.body_len = v as i32;
            }
        } else if hcp_ci(&text[p..e], e - p, b"content-type:") == 1 {
            let mut q = p + 13;
            while q < e && (text[q] == b' ' || text[q] == b'\t') {
                q += 1;
            }
            let mut k = 0usize;
            while k < 33 && q + k < e && text[q + k] == L_FORMCT[k] {
                k += 1;
            }
            if k == 33 {
                r.form_type = 1;
            }
        }
        if e >= end {
            return;
        }
        p = e + 1;
    }
}

/// `httpd_parse`: returns the code and the resulting record. The route is
/// always recomputed from the stored path, accepted or not (the harness
/// calls `httpd_route` on every non-empty request just like httpd.c does
/// before it looks at the parse result).
pub fn hcp_parse(text: &[u8]) -> (i32, bool, HcpReq, i32) {
    if text.is_empty() {
        return (400, true, HcpReq::default(), 0);
    }
    let (rc, mut r) = hcp_parse_inner(text);
    // The C only ever reads method and path as C strings, so the first
    // embedded NUL is where every later comparison (and the caller) ends.
    r.method = cstr(&r.method).to_vec();
    r.path = cstr(&r.path).to_vec();
    let route = hcp_route(&r.path);
    (rc, false, r, route)
}

fn hcp_parse_inner(text: &[u8]) -> (i32, HcpReq) {
    let len = text.len();
    let mut r = HcpReq::default();
    let mut i = 0usize;
    let mut n = 0usize;
    while i < len && text[i] != b' ' && text[i] != b'\r' && text[i] != b'\n' && n < 7 {
        r.method.push(text[i]);
        n += 1;
        i += 1;
    }
    if i >= len || text[i] != b' ' {
        return (400, r);
    }
    i += 1;
    n = 0;
    while i < len && text[i] != b' ' && text[i] != b'\r' && text[i] != b'\n' {
        if text[i] == b'?' {
            break;
        }
        if n >= 159 {
            return (414, r);
        }
        r.path.push(text[i]);
        n += 1;
        i += 1;
    }
    while i < len && text[i] != b' ' {
        i += 1;
    }
    if i < len && text[i] == b' ' {
        i += 1;
        if i + 6 <= len && text[i..i + 5] == *b"HTTP/" {
            i += 5;
            r.major = 0;
            while i < len && text[i].is_ascii_digit() {
                r.major = r.major.wrapping_mul(10).wrapping_add((text[i] - b'0') as i32);
                i += 1;
            }
            if i < len && text[i] == b'.' {
                i += 1;
                while i < len && text[i].is_ascii_digit() {
                    r.minor = r.minor.wrapping_mul(10).wrapping_add((text[i] - b'0') as i32);
                    i += 1;
                }
            } else {
                return (400, r);
            }
        } else {
            return (400, r);
        }
    }
    hcp_headers(&mut r, text, i);
    let method = cstr(&r.method);
    if method.is_empty() || r.path.first() != Some(&b'/') {
        return (400, r);
    }
    if method != b"GET" && method != b"HEAD" && method != b"POST" {
        return (405, r);
    }
    (0, r)
}

/// The independent reference model over a case's ops.
pub fn hcp_reference(case: &HcpCase) -> Vec<HcpRec> {
    case.ops
        .iter()
        .map(|op| match op {
            HcpOp::Parse { text } => {
                let (rc, nonce, req, route) = hcp_parse(text);
                HcpRec::Parse { rc, nonce, req, route }
            }
            HcpOp::Route { path } => HcpRec::Route { rc: hcp_route(path) },
            HcpOp::Ci { s, n, lit } => HcpRec::Ci { rc: hcp_ci(s, *n, lit) },
            HcpOp::Head { code, ctype, bodylen, cap } => {
                let (rc, bytes) = hcp_head(*code, ctype.as_deref(), *bodylen, *cap as i64);
                HcpRec::Head { rc: rc as i32, bytes }
            }
            HcpOp::Error { code, cap } => {
                let (rc, bytes) = hcp_error(*code, *cap as i64);
                HcpRec::Error { rc: rc as i32, bytes }
            }
            HcpOp::Put { cap, items } => {
                let (rc, bytes) = hcp_put_script(*cap as i64, items);
                HcpRec::Put { rc: rc as i32, bytes }
            }
            HcpOp::Page { which, cap, snap } => {
                let (rc, bytes) = if *which == 0 {
                    hcp_metrics(snap, *cap as i64)
                } else {
                    hcp_index(snap, *cap as i64)
                };
                HcpRec::Page { rc: rc as i32, bytes }
            }
        })
        .collect()
}
