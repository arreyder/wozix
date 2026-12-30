//! A2-1285: ROCK Slice 47 `pwdb_pwhash` -- the A2-1263 revision of
//! `apps/maux/pwdb.h` and `apps/maux/pwhash.h` (the `/etc/passwd` reader
//! and atomic updater, and the XTEA password hash) against the pinned
//! headers and an independent Rust reference model. Complements the
//! `doas` slice (which pins the permission rule core, not the account
//! database).
//!
//! The two headers compile **verbatim** on HOST behind a sha256 pin and
//! anchors (the PID in `<maux.h>` is the four-line host shim the app's
//! own `apps/maux/test/hostinc/maux.h` provides). A short op script per
//! process drives the static functions; every record prints what the
//! model must reproduce, including the whole 2064-byte `pwdb_buf`.

use crate::case::{PwdbCase, PwdbOp};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const PWDB_REL: &str = "apps/maux/pwdb.h";
pub const PWHASH_REL: &str = "apps/maux/pwhash.h";
pub const PWDB_SHA256: &str = "ceef63d651d7d993e6f5306ed1e637521d8ba59f2b36e8271d51379e75a3980e";
pub const PWHASH_SHA256: &str = "700fbc671e0dadd28bb07d6fb6da52f6dafe2f8e6ecd3dae6c0cd05a47ff84c0";

/// Each anchor must appear exactly once in the pinned source.
pub const PWDB_ANCHORS: &[&str] = &[
    "#define PWDB_MAX  2000",
    "char hash[PW_FIELD + 3];",
    "int hash_at, hash_len;",
    "pwdb_buf[n] = 0;",
    "for (i = 0; i < len && i < cap - 1; i++)",
    "v = v * 10 + (unsigned)(p[i] - '0');",
    "if (pwdb_buf[off] != '#' && end > off) {",
    "if (nf >= 7) {",
    "e->hash_at = f[1];",
    "e->hash_len = f[2] - 1 - f[1];",
    "pwdb_copy(e->shell, sizeof e->shell, pwdb_buf + f[6], end - f[6]);",
    "if (ok && !strcmp(e->name, name))",
    "return end >= pwdb_len ? -1 : end + 1;",
    "fd = open(PWDB_LOCK, O_WRONLY | O_CREAT | O_EXCL, 0600);",
    "if (errno != EEXIST)",
    "pwdb_unlock(void) { unlink(PWDB_LOCK); }",
    "fd = open(PWDB_NEW, O_WRONLY | O_CREAT | O_TRUNC, 0644);",
    "rename(PWDB_NEW, PWDB_FILE) == 0",
    "if (pwdb_len - e.hash_len + flen > PWDB_MAX + 32) {",
    "memmove(pwdb_buf + e.hash_at + flen, pwdb_buf + e.hash_at + e.hash_len,",
    "pwdb_len += flen - e.hash_len;",
    "r = pwdb_commit();",
    "return r == -2 ? -2 : -1;",
    "if (fd < 0)\n        return -1;",
    "got = (int)read(fd, pwdb_buf + n, 1);",
    "if (got > 0)\n        return -2;",
    "for (tries = 0; tries < 5; tries++) {",
];

pub const PWHASH_ANCHORS: &[&str] = &[
    "#define PW_ROUNDS  16",
    "#define PW_MAXLEN  24",
    "#define PW_FIELD   17",
    "h[1] = ~h[0] ^ ((uint32_t)len << 24 | 0x00A2A2A2UL);",
    "for (round = 0; round < PW_ROUNDS; round++)",
    "for (n = 0; n == 0 || n < len; n += 12)",
    "blk[12 + i] = (uint8_t)salt[i];",
    "k[0] ^= round;",
    "k[3] ^= n;",
    "h[0] = h[0] >> 6 | h[1] << 26;",
    "out[5 + i] = pw_alpha[c];",
    "out[16] = 0;",
    "if (!stored[0])",
    "if (stored[0] != '$')",
    "if (stored[16])",
    "diff |= (uint8_t)(again[i] ^ stored[i]);",
    "return diff == 0;",
    "v0 += (((v1 << 4) ^ (v1 >> 5)) + v1) ^ (sum + k[sum & 3]);",
    "while (pw[len] && len < PW_MAXLEN)",
    "for (i = 0; i < 4; i++)\n        out[1 + i] = salt[i];",
];

const PWDB_DEFINES: &[(&str, &str)] = &[("PWDB_MAX", "2000")];
const PWHASH_DEFINES: &[(&str, &str)] = &[
    ("PW_ROUNDS", "16"),
    ("PW_MAXLEN", "24"),
    ("PW_FIELD", "17"),
];

/// The four-line host shim `apps/maux/test/hostinc/maux.h` provides for
/// `pwdb.h`'s only SDK call; the harness owns it, not the DUT.
const MAUX_SHIM: &str = "/* maux.h for the pwdb_pwhash harness: the one call pwdb.h uses. */\n\
#ifndef HOST_MAUX_H\n\
#define HOST_MAUX_H\n\
static inline int maux_set_binary(int fd, int on) { (void)fd; (void)on; return 0; }\n\
#endif\n";

const HARNESS: &str = include_str!("pwdb_pwhash/harness.c");

/// The C-string view of a byte string (up to the first NUL).
pub fn cstr(s: &[u8]) -> &[u8] {
    let n = s.iter().position(|&b| b == 0).unwrap_or(s.len());
    &s[..n]
}

/// Resolve the read-only A2-1263 tree (`$A2_PWDB_TREE`, the sibling
/// `a2-1263` worktree, then this repo once the pinned revision merges).
pub fn pwdb_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_PWDB_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if pwdb_markers_ok(&p) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no A2-1263 pwdb.h/pwhash.h tree ({}); set A2_PWDB_TREE",
        tried.join(", ")
    ))
}

pub fn pwdb_markers_ok(tree: &Path) -> bool {
    let p = std::fs::read_to_string(tree.join(PWDB_REL)).unwrap_or_default();
    let h = std::fs::read_to_string(tree.join(PWHASH_REL)).unwrap_or_default();
    p.contains("int pwdb_line(")
        && p.contains("int pwdb_find(")
        && p.contains("int pwdb_set_hash(")
        && p.contains("pwdb_buf[off] != '#'")
        && h.contains("void pw_hash(")
        && h.contains("int pw_check(")
}

fn defines_ok(src: &str, want: &[(&str, &str)]) -> bool {
    let mut got = std::collections::BTreeMap::new();
    for line in src.lines() {
        if let Some(rest) = line.strip_prefix("#define ") {
            let mut it = rest.split_whitespace();
            if let (Some(name), Some(value)) = (it.next(), it.next()) {
                got.insert(name.to_string(), value.to_string());
            }
        }
    }
    want.iter()
        .all(|(n, v)| got.get(*n).map(|g| g == v).unwrap_or(false))
}

/// The source pins: markers, anchors, defines and the two hashes.
pub fn pwdb_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let p = std::fs::read_to_string(tree.join(PWDB_REL)).unwrap_or_default();
    let h = std::fs::read_to_string(tree.join(PWHASH_REL)).unwrap_or_default();
    let anchors = PWDB_ANCHORS.iter().all(|a| p.matches(a).count() == 1)
        && PWHASH_ANCHORS.iter().all(|a| h.matches(a).count() == 1);
    vec![
        ("markers", pwdb_markers_ok(tree)),
        ("anchors", anchors),
        ("defines", defines_ok(&p, PWDB_DEFINES) && defines_ok(&h, PWHASH_DEFINES)),
        (
            "hash",
            crate::sha256::sha256_hex(p.as_bytes()) == PWDB_SHA256
                && crate::sha256::sha256_hex(h.as_bytes()) == PWHASH_SHA256,
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        pwdb_tree()
            .map(|t| pwdb_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// The single-needle mutations of the pinned headers. Every one compiles
/// cleanly under `-Wall -Wextra -Werror` (a kill is a semantic failure).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum PwdbMut {
    Clean,
    /// A line needs 7 colons, not 6 (the primary mutation).
    Fields8,
    /// `:` no longer splits fields.
    Colon,
    /// `$` starts a comment instead of `#`.
    Comment,
    /// Any byte >= `'0'` counts as a digit.
    NumAny,
    /// `hash_at` points one field too far.
    HashAt,
    /// `hash_len` includes the colon.
    HashLen,
    /// `pwdb_find` matches the first *different* name.
    FirstMatch,
    /// `pwdb_line` returns one byte too far.
    LineEnd,
    /// `pwdb_load` reads one byte past PWDB_MAX.
    LoadWant,
    /// The oversize probe accepts one byte.
    LoadExtra,
    /// The terminator lands one byte late.
    LoadNul,
    /// A missing file reports -2.
    LoadErr,
    /// The lock opens without O_EXCL.
    LockNoExcl,
    /// The lock is never tried.
    LockTries,
    /// `pwdb_unlock` unlinks the new file.
    UnlockNew,
    /// `pwdb_commit` skips its body when the open succeeded.
    CommitSkip,
    /// The commit renames the file over the new one.
    CommitRename,
    /// The edit bound is one byte tighter.
    SetBound,
    /// The memmove moves one byte too many.
    SetMove,
    /// The field copy also writes the NUL.
    SetCopy,
    /// The edit forgets the old length.
    SetLen,
    /// 15 hash rounds.
    Rounds15,
    /// Hash characters come from the next table slot.
    AlphaNext,
    /// The salt moves one byte right.
    SaltMove,
    /// `h[1]` loses its complement.
    H0,
    /// 31 XTEA rounds.
    Xtea31,
    /// The round number goes into k[1].
    Kr1,
    /// The block number goes into k[2].
    Kn2,
    /// An empty stored field no longer accepts.
    CheckEmpty,
    /// The terminator byte is rejected.
    CheckSixteen,
    /// The comparison is inverted.
    CheckDiff,
}

impl PwdbMut {
    pub const ALL: [PwdbMut; 32] = [
        PwdbMut::Clean,
        PwdbMut::Fields8,
        PwdbMut::Colon,
        PwdbMut::Comment,
        PwdbMut::NumAny,
        PwdbMut::HashAt,
        PwdbMut::HashLen,
        PwdbMut::FirstMatch,
        PwdbMut::LineEnd,
        PwdbMut::LoadWant,
        PwdbMut::LoadExtra,
        PwdbMut::LoadNul,
        PwdbMut::LoadErr,
        PwdbMut::LockNoExcl,
        PwdbMut::LockTries,
        PwdbMut::UnlockNew,
        PwdbMut::CommitSkip,
        PwdbMut::CommitRename,
        PwdbMut::SetBound,
        PwdbMut::SetMove,
        PwdbMut::SetCopy,
        PwdbMut::SetLen,
        PwdbMut::Rounds15,
        PwdbMut::AlphaNext,
        PwdbMut::SaltMove,
        PwdbMut::H0,
        PwdbMut::Xtea31,
        PwdbMut::Kr1,
        PwdbMut::Kn2,
        PwdbMut::CheckEmpty,
        PwdbMut::CheckSixteen,
        PwdbMut::CheckDiff,
    ];
    pub fn tag(&self) -> &'static str {
        match self {
            PwdbMut::Clean => "clean",
            PwdbMut::Fields8 => "fields8",
            PwdbMut::Colon => "colon",
            PwdbMut::Comment => "comment",
            PwdbMut::NumAny => "numany",
            PwdbMut::HashAt => "hashat",
            PwdbMut::HashLen => "hashlen",
            PwdbMut::FirstMatch => "firstmatch",
            PwdbMut::LineEnd => "lineend",
            PwdbMut::LoadWant => "loadwant",
            PwdbMut::LoadExtra => "loadextra",
            PwdbMut::LoadNul => "loadnul",
            PwdbMut::LoadErr => "loaderr",
            PwdbMut::LockNoExcl => "locknoexcl",
            PwdbMut::LockTries => "locktries",
            PwdbMut::UnlockNew => "unlocknew",
            PwdbMut::CommitSkip => "commitskip",
            PwdbMut::CommitRename => "commitrename",
            PwdbMut::SetBound => "setbound",
            PwdbMut::SetMove => "setmove",
            PwdbMut::SetCopy => "setcopy",
            PwdbMut::SetLen => "setlen",
            PwdbMut::Rounds15 => "rounds15",
            PwdbMut::AlphaNext => "alphanext",
            PwdbMut::SaltMove => "saltmove",
            PwdbMut::H0 => "h0",
            PwdbMut::Xtea31 => "xtea31",
            PwdbMut::Kr1 => "kr1",
            PwdbMut::Kn2 => "kn2",
            PwdbMut::CheckEmpty => "checkempty",
            PwdbMut::CheckSixteen => "checksixteen",
            PwdbMut::CheckDiff => "checkdiff",
        }
    }
    pub fn index(&self) -> usize {
        PwdbMut::ALL.iter().position(|m| m == self).unwrap()
    }
    fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
        if src.matches(old).count() != 1 {
            return Err(format!(
                "mutation needle {old:?}: {} hits (a re-pin must move it)",
                src.matches(old).count()
            ));
        }
        Ok(src.replacen(old, new, 1))
    }
    /// The mutated (pwdb, pwhash) sources.
    pub fn fix(&self, p: &str, h: &str) -> Result<(String, String), String> {
        let (p, h) = match self {
            PwdbMut::Clean => (p.to_string(), h.to_string()),
            PwdbMut::Fields8 => (Self::one(p, "if (nf >= 7) {", "if (nf >= 8) {")?, h.to_string()),
            PwdbMut::Colon => (Self::one(p, "pwdb_buf[i] == ':'", "pwdb_buf[i] == ';'")?, h.to_string()),
            PwdbMut::Comment => (Self::one(p, "pwdb_buf[off] != '#'", "pwdb_buf[off] != '$'")?, h.to_string()),
            PwdbMut::NumAny => (
                Self::one(p, "p[i] >= '0' && p[i] <= '9'", "p[i] >= '0'")?,
                h.to_string(),
            ),
            PwdbMut::HashAt => (Self::one(p, "e->hash_at = f[1];", "e->hash_at = f[2];")?, h.to_string()),
            PwdbMut::HashLen => (
                Self::one(p, "e->hash_len = f[2] - 1 - f[1];", "e->hash_len = f[2] - f[1];")?,
                h.to_string(),
            ),
            PwdbMut::FirstMatch => (
                Self::one(p, "if (ok && !strcmp(e->name, name))", "if (ok && strcmp(e->name, name))")?,
                h.to_string(),
            ),
            PwdbMut::LineEnd => (
                Self::one(p, "return end >= pwdb_len ? -1 : end + 1;", "return end >= pwdb_len ? -1 : end + 2;")?,
                h.to_string(),
            ),
            PwdbMut::LoadWant => (
                Self::one(p, "(unsigned)(PWDB_MAX - n)", "(unsigned)(PWDB_MAX - n + 1)")?,
                h.to_string(),
            ),
            PwdbMut::LoadExtra => (
                Self::one(p, "if (got > 0)\n        return -2;", "if (got > 1)\n        return -2;")?,
                h.to_string(),
            ),
            PwdbMut::LoadNul => (Self::one(p, "pwdb_buf[n] = 0;", "pwdb_buf[n + 1] = 0;")?, h.to_string()),
            PwdbMut::LoadErr => (
                Self::one(p, "if (fd < 0)\n        return -1;", "if (fd < 0)\n        return -2;")?,
                h.to_string(),
            ),
            PwdbMut::LockNoExcl => (
                Self::one(p, "O_WRONLY | O_CREAT | O_EXCL, 0600", "O_WRONLY | O_CREAT, 0600")?,
                h.to_string(),
            ),
            PwdbMut::LockTries => (
                Self::one(p, "for (tries = 0; tries < 5; tries++) {", "for (tries = 0; tries < 0; tries++) {")?,
                h.to_string(),
            ),
            PwdbMut::UnlockNew => (
                Self::one(p, "unlink(PWDB_LOCK); }", "unlink(PWDB_NEW); }")?,
                h.to_string(),
            ),
            PwdbMut::CommitSkip => (
                Self::one(
                    p,
                    "if (fd >= 0) {\n        for (n = 0; n < pwdb_len; ) {",
                    "if (fd == -1) {\n        for (n = 0; n < pwdb_len; ) {",
                )?,
                h.to_string(),
            ),
            PwdbMut::CommitRename => (
                Self::one(p, "rename(PWDB_NEW, PWDB_FILE) == 0", "rename(PWDB_FILE, PWDB_NEW) == 0")?,
                h.to_string(),
            ),
            PwdbMut::SetBound => (Self::one(p, "> PWDB_MAX + 32", "> PWDB_MAX + 31")?, h.to_string()),
            PwdbMut::SetMove => (
                Self::one(
                    p,
                    "(unsigned)(pwdb_len - e.hash_at - e.hash_len)",
                    "(unsigned)(pwdb_len - e.hash_at - e.hash_len + 1)",
                )?,
                h.to_string(),
            ),
            PwdbMut::SetCopy => (
                Self::one(p, "memcpy(pwdb_buf + e.hash_at, field, (unsigned)flen);", "memcpy(pwdb_buf + e.hash_at, field, (unsigned)(flen + 1));")?,
                h.to_string(),
            ),
            PwdbMut::SetLen => (Self::one(p, "pwdb_len += flen - e.hash_len;", "pwdb_len = flen - e.hash_len;")?, h.to_string()),
            PwdbMut::Rounds15 => (p.to_string(), Self::one(h, "#define PW_ROUNDS  16", "#define PW_ROUNDS  15")?),
            PwdbMut::AlphaNext => (p.to_string(), Self::one(h, "out[5 + i] = pw_alpha[c];", "out[5 + i] = pw_alpha[(c + 1) & 63];")?),
            PwdbMut::SaltMove => (
                p.to_string(),
                Self::one(
                    h,
                    "for (i = 0; i < 4; i++)\n        out[1 + i] = salt[i];",
                    "for (i = 0; i < 4; i++)\n        out[2 + i] = salt[i];",
                )?,
            ),
            PwdbMut::H0 => (
                p.to_string(),
                Self::one(h, "h[1] = ~h[0] ^ ((uint32_t)len << 24 | 0x00A2A2A2UL);", "h[1] = h[0] ^ ((uint32_t)len << 24 | 0x00A2A2A2UL);")?,
            ),
            PwdbMut::Xtea31 => (p.to_string(), Self::one(h, "for (i = 0; i < 32; i++) {", "for (i = 0; i < 31; i++) {")?),
            PwdbMut::Kr1 => (p.to_string(), Self::one(h, "k[0] ^= round;", "k[1] ^= round;")?),
            PwdbMut::Kn2 => (p.to_string(), Self::one(h, "k[3] ^= n;", "k[2] ^= n;")?),
            PwdbMut::CheckEmpty => (p.to_string(), Self::one(h, "if (!stored[0])", "if (stored[0])")?),
            PwdbMut::CheckSixteen => (p.to_string(), Self::one(h, "if (stored[16])", "if (!stored[16])")?),
            PwdbMut::CheckDiff => (p.to_string(), Self::one(h, "return diff == 0;", "return diff != 0;")?),
        };
        Ok((p, h))
    }
}

fn build_dir(mode: PwdbMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-pwp-{}-{}", std::process::id(), mode.tag())))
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

fn build_exe(mode: PwdbMut) -> Result<PathBuf, String> {
    let tree = pwdb_tree()?;
    let pp = tree.join(PWDB_REL);
    let hp = tree.join(PWHASH_REL);
    let psrc = std::fs::read_to_string(&pp).map_err(|e| format!("read {}: {e}", pp.display()))?;
    let hsrc = std::fs::read_to_string(&hp).map_err(|e| format!("read {}: {e}", hp.display()))?;
    check_sha("pwdb.h", &psrc, PWDB_SHA256)?;
    check_sha("pwhash.h", &hsrc, PWHASH_SHA256)?;
    for a in PWDB_ANCHORS {
        if psrc.matches(a).count() != 1 {
            return Err(format!("pwdb.h anchor {a:?}: {} hits", psrc.matches(a).count()));
        }
    }
    for a in PWHASH_ANCHORS {
        if hsrc.matches(a).count() != 1 {
            return Err(format!("pwhash.h anchor {a:?}: {} hits", hsrc.matches(a).count()));
        }
    }
    if !defines_ok(&psrc, PWDB_DEFINES) || !defines_ok(&hsrc, PWHASH_DEFINES) {
        return Err("pwdb.h/pwhash.h bounds moved".into());
    }
    let (pmut, hmut) = mode.fix(&psrc, &hsrc)?;
    if !pmut.contains("int pwdb_line(")
        || !pmut.contains("int pwdb_find(")
        || !pmut.contains("int pwdb_set_hash(")
        || !hmut.contains("void pw_hash(")
        || !hmut.contains("int pw_check(")
    {
        return Err("mutated header lost a contract marker".into());
    }

    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("pwdb.h"), &pmut).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("pwhash.h"), &hmut).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("maux.h"), MAUX_SHIM).map_err(|e| e.to_string())?;
    std::fs::write(dir.join("harness.c"), HARNESS).map_err(|e| e.to_string())?;

    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("pwp");
    let st = Command::new(&gcc)
        .args(["-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O2", "-I"])
        .arg(&dir)
        .arg(format!("-DPWDB_BUILD_TAG=\"{}\"", mode.tag()))
        .arg(dir.join("harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc pwdb_pwhash ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: PwdbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; PwdbMut::ALL.len()] =
        [const { OnceLock::new() }; PwdbMut::ALL.len()];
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
pub fn render_script(case: &PwdbCase) -> String {
    let mut out = String::new();
    for op in &case.ops {
        match op {
            PwdbOp::Load { file } => {
                out.push_str(&format!("L {}", hex_str(file)));
            }
            PwdbOp::Unlink => out.push('Z'),
            PwdbOp::Lock { held } => {
                out.push_str(&format!("K {}", if *held { 1 } else { 0 }));
            }
            PwdbOp::NewDir { dir } => {
                out.push_str(&format!("N {}", if *dir { 1 } else { 0 }));
            }
            PwdbOp::Ent { off } => {
                out.push_str(&format!("E {off}"));
            }
            PwdbOp::Find { name } => {
                out.push_str(&format!("F {}", hex_str(cstr(name))));
            }
            PwdbOp::Hash { pw, salt } => {
                out.push_str(&format!("H {} {}", hex_str(cstr(pw)), hex_str(salt)));
            }
            PwdbOp::Check { stored, pw } => {
                out.push_str(&format!("V {} {}", hex_str(stored), hex_str(cstr(pw))));
            }
            PwdbOp::Set { name, field } => {
                out.push_str(&format!("W {} {}", hex_str(cstr(name)), hex_str(cstr(field))));
            }
        }
        out.push('\n');
    }
    if out.is_empty() {
        return "-".to_string();
    }
    out
}

static RUN_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

fn run_script(exe: &Path, script: &str) -> Result<Vec<u8>, String> {
    let id = RUN_ID.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-pwp-run-{}-{id}",
        std::process::id()
    )));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let mut child = Command::new(exe)
        .arg(&dir)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn pwdb_pwhash harness: {e}"))?;
    {
        use std::io::Write;
        let stdin = child.stdin.as_mut().ok_or("no stdin")?;
        stdin.write_all(script.as_bytes()).map_err(|e| e.to_string())?;
    }
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    let _ = std::fs::remove_dir_all(&dir);
    if !out.status.success() {
        return Err(format!(
            "pwdb_pwhash harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

/// The `struct pwdb_ent` a record carries (C-string views, as printed).
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PwdbEnt {
    pub name: Vec<u8>,
    pub hash: Vec<u8>,
    pub uid: u32,
    pub gid: u32,
    pub dir: Vec<u8>,
    pub shell: Vec<u8>,
    pub ha: i32,
    pub hl: i32,
}

/// One record, in op order; the variant tag is the op that made it.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum PwdbRec {
    /// `pwdb_load` (L/Z): rc, pwdb_len and the whole buffer.
    Load { rc: i32, len: i32, buf: Vec<u8> },
    /// `pwdb_lock`'s file op (K) and `PWDB_NEW` (N).
    K { held: i32 },
    N { kind: i32 },
    /// `pwdb_line` (E).
    Line { off: i32, rc: i32, ok: i32, ent: PwdbEnt },
    /// `pwdb_find` (F).
    Find { rc: i32, ent: PwdbEnt },
    /// `pw_hash` (H): the 17-byte field, NUL included.
    Hash { out: Vec<u8> },
    /// `pw_check` (V).
    Check { rc: i32 },
    /// `pwdb_set_hash` (W): rc, the file after, the lock and new paths,
    /// and the whole buffer.
    Update {
        rc: i32,
        file: Option<Vec<u8>>,
        lock: i32,
        kind: i32,
        buflen: i32,
        buf: Vec<u8>,
    },
}

/// The nine-way differential plus the source and replay pins.
#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct PwdbChecks {
    pub load: bool,
    pub parse: bool,
    pub find: bool,
    pub hash: bool,
    pub check: bool,
    pub update: bool,
    pub fs: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct PwdbRun {
    pub checks: PwdbChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub dut: Vec<PwdbRec>,
    #[serde(skip)]
    pub reference: Vec<PwdbRec>,
    #[serde(skip)]
    pub raw: String,
}

fn parse_ent(t: &[&str]) -> Result<PwdbEnt, String> {
    Ok(PwdbEnt {
        name: decode_hex_str(kv(t, "name")?)?,
        hash: decode_hex_str(kv(t, "hash")?)?,
        uid: kv(t, "uid")?.parse().map_err(|e| format!("{e}"))?,
        gid: kv(t, "gid")?.parse().map_err(|e| format!("{e}"))?,
        dir: decode_hex_str(kv(t, "dir")?)?,
        shell: decode_hex_str(kv(t, "shell")?)?,
        ha: kv(t, "ha")?.parse().map_err(|e| format!("{e}"))?,
        hl: kv(t, "hl")?.parse().map_err(|e| format!("{e}"))?,
    })
}

fn parse_output(text: &str, mode: PwdbMut) -> Result<Vec<PwdbRec>, String> {
    let mut out = Vec::new();
    let mut tag_ok = false;
    for line in text.lines() {
        if let Some(rest) = line.strip_prefix("T tag=") {
            if rest != mode.tag() {
                return Err(format!("stale harness build: {} vs {}", rest, mode.tag()));
            }
            tag_ok = true;
            continue;
        }
        let t: Vec<&str> = line.split_whitespace().collect();
        if t.is_empty() {
            continue;
        }
        match t[0] {
            "L" => out.push(PwdbRec::Load {
                rc: kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?,
                len: kv(&t, "len")?.parse().map_err(|e| format!("{e}"))?,
                buf: decode_hex_str(kv(&t, "buf")?)?,
            }),
            "K" => out.push(PwdbRec::K {
                held: kv(&t, "held")?.parse().map_err(|e| format!("{e}"))?,
            }),
            "N" => out.push(PwdbRec::N {
                kind: kv(&t, "kind")?.parse().map_err(|e| format!("{e}"))?,
            }),
            "E" => out.push(PwdbRec::Line {
                off: kv(&t, "off")?.parse().map_err(|e| format!("{e}"))?,
                rc: kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?,
                ok: kv(&t, "ok")?.parse().map_err(|e| format!("{e}"))?,
                ent: parse_ent(&t)?,
            }),
            "F" => out.push(PwdbRec::Find {
                rc: kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?,
                ent: parse_ent(&t)?,
            }),
            "H" => out.push(PwdbRec::Hash {
                out: decode_hex_str(kv(&t, "out")?)?,
            }),
            "V" => out.push(PwdbRec::Check {
                rc: kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?,
            }),
            "W" => out.push(PwdbRec::Update {
                rc: kv(&t, "rc")?.parse().map_err(|e| format!("{e}"))?,
                file: {
                    let f = kv(&t, "file")?;
                    if f == "-" {
                        None
                    } else {
                        Some(decode_hex_str(f)?)
                    }
                },
                lock: kv(&t, "lock")?.parse().map_err(|e| format!("{e}"))?,
                kind: kv(&t, "kind")?.parse().map_err(|e| format!("{e}"))?,
                buflen: kv(&t, "buflen")?.parse().map_err(|e| format!("{e}"))?,
                buf: decode_hex_str(kv(&t, "buf")?)?,
            }),
            other => return Err(format!("unexpected harness record {other:?} in {line:?}")),
        }
    }
    if !tag_ok {
        return Err("missing harness build tag".into());
    }
    Ok(out)
}

fn same_shape(a: &PwdbRec, b: &PwdbRec) -> bool {
    matches!(
        (a, b),
        (PwdbRec::Load { .. }, PwdbRec::Load { .. })
            | (PwdbRec::K { .. }, PwdbRec::K { .. })
            | (PwdbRec::N { .. }, PwdbRec::N { .. })
            | (PwdbRec::Line { .. }, PwdbRec::Line { .. })
            | (PwdbRec::Find { .. }, PwdbRec::Find { .. })
            | (PwdbRec::Hash { .. }, PwdbRec::Hash { .. })
            | (PwdbRec::Check { .. }, PwdbRec::Check { .. })
            | (PwdbRec::Update { .. }, PwdbRec::Update { .. })
    )
}

fn zipped(dut: &[PwdbRec], r: &[PwdbRec], f: &dyn Fn(&PwdbRec, &PwdbRec) -> bool) -> bool {
    dut.len() == r.len()
        && dut
            .iter()
            .zip(r)
            .all(|(d, rr)| same_shape(d, rr) && f(d, rr))
}

fn compute_checks(dut: &[PwdbRec], r: &[PwdbRec], replay: bool) -> PwdbChecks {
    PwdbChecks {
        load: zipped(dut, r, &|d, rr| match (d, rr) {
            (PwdbRec::Load { rc: a, len: b, buf: c }, PwdbRec::Load { rc: x, len: y, buf: z }) => {
                a == x && b == y && c == z
            }
            _ => true,
        }),
        parse: zipped(dut, r, &|d, rr| match (d, rr) {
            (PwdbRec::Line { off: a, rc: b, ok: c, ent: e }, PwdbRec::Line { off: x, rc: y, ok: z, ent: f }) => {
                a == x && b == y && c == z && e == f
            }
            _ => true,
        }),
        find: zipped(dut, r, &|d, rr| match (d, rr) {
            (PwdbRec::Find { rc: a, ent: e }, PwdbRec::Find { rc: x, ent: f }) => a == x && e == f,
            _ => true,
        }),
        hash: zipped(dut, r, &|d, rr| match (d, rr) {
            (PwdbRec::Hash { out: a }, PwdbRec::Hash { out: b }) => a == b,
            _ => true,
        }),
        check: zipped(dut, r, &|d, rr| match (d, rr) {
            (PwdbRec::Check { rc: a }, PwdbRec::Check { rc: b }) => a == b,
            _ => true,
        }),
        update: zipped(dut, r, &|d, rr| match (d, rr) {
            (
                PwdbRec::Update { rc: a, file: b, lock: c, kind: k, buflen: l, buf: m },
                PwdbRec::Update { rc: x, file: y, lock: z, kind: kk, buflen: ll, buf: mm },
            ) => a == x && b == y && c == z && k == kk && l == ll && m == mm,
            _ => true,
        }),
        fs: zipped(dut, r, &|d, rr| match (d, rr) {
            (PwdbRec::K { held: a }, PwdbRec::K { held: b }) => a == b,
            (PwdbRec::N { kind: a }, PwdbRec::N { kind: b }) => a == b,
            _ => true,
        }),
        pin: pins_ok(),
        replay,
    }
}

/// Differential run: the pinned headers against the reference model, twice.
pub fn run_pwdb(case: &PwdbCase, mode: PwdbMut) -> Result<PwdbRun, String> {
    if !case.in_support() {
        return Err("pwdb_pwhash case out of support".into());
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
    let reference = pwdb_reference(case);
    let checks = compute_checks(&dut, &reference, replay);
    let order: [(&str, bool); 9] = [
        ("load", checks.load),
        ("parse", checks.parse),
        ("find", checks.find),
        ("hash", checks.hash),
        ("check", checks.check),
        ("update", checks.update),
        ("fs", checks.fs),
        ("pin", checks.pin),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("pwp:{n}"));
    Ok(PwdbRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        dut,
        reference,
        raw: text,
    })
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn pwdb_diff_report(case: &PwdbCase) -> Result<String, String> {
    let run = run_pwdb(case, PwdbMut::Clean)?;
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
/// (the seven-field rule), which any canonical record witnesses.
pub fn run_pwdb_clean(case: &PwdbCase, mutate: bool) -> Result<PwdbRun, String> {
    run_pwdb(case, if mutate { PwdbMut::Fields8 } else { PwdbMut::Clean })
}

// ---------------------------------------------------------------------------
// The independent reference model.
// ---------------------------------------------------------------------------

pub const PWDB_MAX: usize = 2000;
pub const PWDB_BUF: usize = PWDB_MAX + 64;
pub const PW_FIELD: usize = 17;
pub const PW_MAXLEN: usize = 24;
pub const PW_ROUNDS: u32 = 16;

pub const PW_ALPHA: &[u8; 64] =
    b"./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

/// `pw_wipe` is volatile stores of zero; not observable from a record.
fn xtea(v: &mut [u32; 2], k: &[u32; 4]) {
    let (mut v0, mut v1) = (v[0], v[1]);
    let mut sum: u32 = 0;
    for _ in 0..32 {
        v0 = v0.wrapping_add(
            (((v1 << 4) ^ (v1 >> 5)).wrapping_add(v1))
                ^ sum.wrapping_add(k[(sum & 3) as usize]),
        );
        sum = sum.wrapping_add(0x9E37_79B9);
        v1 = v1.wrapping_add(
            (((v0 << 4) ^ (v0 >> 5)).wrapping_add(v0))
                ^ sum.wrapping_add(k[((sum >> 11) & 3) as usize]),
        );
    }
    *v = [v0, v1];
}

fn le32(p: &[u8]) -> u32 {
    (p[0] as u32) | (p[1] as u32) << 8 | (p[2] as u32) << 16 | (p[3] as u32) << 24
}

/// `pw_hash`: `out[0] = '$'`, `out[1..5] = salt`, `out[5..16]` the 64-bit
/// state low bits first, `out[16] = 0`. `pw` is a C string (a NUL ends
/// what counts); the harness pads the salt with NULs past its length.
pub fn pw_hash(pw: &[u8], salt: &[u8]) -> [u8; PW_FIELD] {
    let mut s = [0u8; 4];
    for i in 0..4 {
        s[i] = salt.get(i).copied().unwrap_or(0);
    }
    let mut len = 0usize;
    while len < PW_MAXLEN && pw.get(len).copied().unwrap_or(0) != 0 {
        len += 1;
    }
    let mut h = [0u32; 2];
    h[0] = le32(&s);
    h[1] = !h[0] ^ ((len as u32) << 24 | 0x00A2_A2A2);
    for round in 0..PW_ROUNDS {
        let mut n = 0usize;
        while n == 0 || n < len {
            let mut blk = [0u8; 16];
            for i in 0..12 {
                blk[i] = if n + i < len { pw[n + i] } else { 0 };
            }
            blk[12..16].copy_from_slice(&s);
            let mut k = [0u32; 4];
            for i in 0..4 {
                k[i] = le32(&blk[4 * i..4 * i + 4]);
            }
            k[0] ^= round;
            k[3] ^= n as u32;
            let mut e = h;
            xtea(&mut e, &k);
            h[0] ^= e[0];
            h[1] ^= e[1];
            n += 12;
        }
    }
    let mut out = [0u8; PW_FIELD];
    out[0] = b'$';
    out[1..5].copy_from_slice(&s);
    let (mut h0, mut h1) = (h[0], h[1]);
    for i in 0..11 {
        let c = (h0 & 63) as usize;
        h0 = h0 >> 6 | h1 << 26;
        h1 >>= 6;
        out[5 + i] = PW_ALPHA[c];
    }
    out
}

/// `pw_check`: `stored` is the field as a caller passes it (the harness
/// zero-fills past the decoded bytes, which is what a NUL-terminated
/// field looks like to the indexed reads).
pub fn pw_check(stored: &[u8], pw: &[u8]) -> i32 {
    let at = |i: usize| stored.get(i).copied().unwrap_or(0);
    if at(0) == 0 {
        return 1;
    }
    if at(0) != b'$' {
        return 0;
    }
    for i in 0..16 {
        if at(i) == 0 {
            return 0;
        }
    }
    if at(16) != 0 {
        return 0;
    }
    let again = pw_hash(pw, &stored[1..5]);
    let mut diff = 0u8;
    for i in 0..16 {
        diff |= again[i] ^ at(i);
    }
    i32::from(diff == 0)
}

/// `pwdb_copy`'s destination as a C string: at most cap-1 bytes, then a
/// NUL, truncated at any embedded NUL.
fn copy_view(src: &[u8], len: i64, cap: usize) -> Vec<u8> {
    let n = len.max(0).min((cap - 1) as i64) as usize;
    let mut v = src[..n.min(src.len())].to_vec();
    if let Some(p) = v.iter().position(|&b| b == 0) {
        v.truncate(p);
    }
    v
}

fn pwdb_num(p: &[u8], len: i64) -> u32 {
    let mut v: u32 = 0;
    for i in 0..len.max(0) as usize {
        let c = p[i];
        if !(b'0'..=b'9').contains(&c) {
            break;
        }
        v = v.wrapping_mul(10).wrapping_add((c - b'0') as u32);
    }
    v
}

/// `pwdb_line`: `(rc, ok)`, with `e` written only for a parsed line.
fn pwdb_line(buf: &[u8; PWDB_BUF], len: usize, off: usize, e: &mut PwdbEnt) -> (i32, i32) {
    let mut f = [0usize; 8];
    let mut nf = 0usize;
    let mut end = off;
    while end < len && buf[end] != b'\n' {
        end += 1;
    }
    let mut ok = 0i32;
    if off < PWDB_BUF && buf[off] != b'#' && end > off {
        f[nf] = off;
        nf += 1;
        let mut i = off;
        while i < end && nf < 8 {
            if buf[i] == b':' {
                f[nf] = i + 1;
                nf += 1;
            }
            i += 1;
        }
        if nf >= 7 {
            e.name = copy_view(&buf[f[0]..], (f[1] - 1 - f[0]) as i64, 24);
            e.hash = copy_view(&buf[f[1]..], (f[2] - 1 - f[1]) as i64, PW_FIELD + 3);
            e.ha = f[1] as i32;
            e.hl = (f[2] - 1 - f[1]) as i32;
            e.uid = pwdb_num(&buf[f[2]..], (f[3] - 1 - f[2]) as i64);
            e.gid = pwdb_num(&buf[f[3]..], (f[4] - 1 - f[3]) as i64);
            e.dir = copy_view(&buf[f[5]..], (f[6] - 1 - f[5]) as i64, 48);
            e.shell = copy_view(&buf[f[6]..], (end - f[6]) as i64, 32);
            ok = 1;
        }
    }
    (if end >= len { -1 } else { (end + 1) as i32 }, ok)
}

struct Model {
    buf: [u8; PWDB_BUF],
    len: i64,
    file: Option<Vec<u8>>,
    lock: bool,
    new_dir: bool,
}

impl Model {
    fn new() -> Model {
        Model { buf: [0x5A; PWDB_BUF], len: 0, file: None, lock: false, new_dir: false }
    }
    fn reset_buf(&mut self) {
        self.buf = [0x5A; PWDB_BUF];
        self.len = 0;
    }

    /// `pwdb_load`.
    fn load(&mut self) -> i32 {
        self.len = 0;
        let file = match &self.file {
            Some(f) => f.clone(),
            None => return -1,
        };
        let mut n = 0usize;
        while n < PWDB_MAX {
            if n >= file.len() {
                break;
            }
            let got = (PWDB_MAX - n).min(file.len() - n);
            self.buf[n..n + got].copy_from_slice(&file[n..n + got]);
            n += got;
        }
        if file.len() > n {
            self.buf[n] = file[n];
            return -2;
        }
        self.buf[n] = 0;
        self.len = n as i64;
        0
    }

    /// `pwdb_find` (the caller's `e` starts zeroed).
    fn find(&self, name: &[u8]) -> (i32, PwdbEnt) {
        let mut e = PwdbEnt::default();
        let mut off: i64 = 0;
        while off >= 0 && off < self.len {
            let (rc, ok) = pwdb_line(&self.buf, self.len as usize, off as usize, &mut e);
            off = rc as i64;
            if ok == 1 && e.name == name {
                return (0, e);
            }
        }
        (-1, e)
    }

    /// `pwdb_commit`.
    fn commit(&mut self) -> i32 {
        if self.new_dir {
            return -3;
        }
        if self.len < 0 {
            // The write loop writes nothing and the rename never happens.
            return -3;
        }
        self.file = Some(self.buf[..self.len as usize].to_vec());
        self.new_dir = false;
        0
    }

    /// `pwdb_set_hash`.
    fn set_hash(&mut self, name: &[u8], field: &[u8]) -> i32 {
        if self.lock {
            return -2;
        }
        self.lock = true;
        let lr = self.load();
        if lr != 0 {
            self.lock = false;
            return if lr == -2 { -2 } else { -1 };
        }
        let (fr, e) = self.find(name);
        if fr != 0 {
            self.lock = false;
            return -1;
        }
        let flen = field.len() as i64;
        let hash_len = e.hl as i64;
        if self.len - hash_len + flen > PWDB_MAX as i64 + 32 {
            self.lock = false;
            return -2;
        }
        let hash_at = e.ha as usize;
        let tail = (self.len - hash_at as i64 - hash_len) as usize;
        let dst = hash_at + flen as usize;
        let src = hash_at + hash_len as usize;
        self.buf.copy_within(src..src + tail, dst);
        self.buf[hash_at..dst].copy_from_slice(field);
        self.len = self.len + flen - hash_len;
        let r = self.commit();
        self.lock = false;
        r
    }

    fn run(&mut self, op: &PwdbOp) -> PwdbRec {
        match op {
            PwdbOp::Load { file } => {
                self.file = Some(file.clone());
                self.reset_buf();
                let rc = self.load();
                PwdbRec::Load { rc, len: self.len as i32, buf: self.buf.to_vec() }
            }
            PwdbOp::Unlink => {
                self.file = None;
                self.reset_buf();
                let rc = self.load();
                PwdbRec::Load { rc, len: self.len as i32, buf: self.buf.to_vec() }
            }
            PwdbOp::Lock { held } => {
                self.lock = *held;
                PwdbRec::K { held: i32::from(*held) }
            }
            PwdbOp::NewDir { dir } => {
                self.new_dir = *dir;
                PwdbRec::N { kind: if *dir { 2 } else { 0 } }
            }
            PwdbOp::Ent { off } => {
                let mut e = PwdbEnt::default();
                let (rc, ok) = pwdb_line(
                    &self.buf,
                    self.len.max(0) as usize,
                    (*off as usize).min(PWDB_BUF - 1),
                    &mut e,
                );
                PwdbRec::Line {
                    off: *off as i32,
                    rc,
                    ok,
                    ent: if ok == 1 { e } else { PwdbEnt::default() },
                }
            }
            PwdbOp::Find { name } => {
                let (rc, ent) = self.find(cstr(name));
                PwdbRec::Find { rc, ent }
            }
            PwdbOp::Hash { pw, salt } => PwdbRec::Hash { out: pw_hash(cstr(pw), salt).to_vec() },
            PwdbOp::Check { stored, pw } => PwdbRec::Check { rc: pw_check(stored, cstr(pw)) },
            PwdbOp::Set { name, field } => {
                self.reset_buf();
                let rc = self.set_hash(cstr(name), cstr(field));
                PwdbRec::Update {
                    rc,
                    file: self.file.clone(),
                    lock: i32::from(self.lock),
                    kind: if self.new_dir { 2 } else { 0 },
                    buflen: self.len as i32,
                    buf: self.buf.to_vec(),
                }
            }
        }
    }
}

/// The reference records for one case (the independent model).
pub fn pwdb_reference(case: &PwdbCase) -> Vec<PwdbRec> {
    let mut m = Model::new();
    case.ops.iter().map(|op| m.run(op)).collect()
}
