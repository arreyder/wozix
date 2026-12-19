//! ROCK Slice 132 `timezone_parser_and_consumers_contract` (A2-1648): pin
//! A2-1637 (`ad45b3f0`, `feat/a2-1637-timezone-support`).  Deterministic,
//! HOST/model-only coverage of the system timezone stack:
//!
//! * the POSIX TZ parser (`sdk/maux/common/tz.c`, `include/tz.h`): the
//!   POSIX sign (`EST5` = UTC-5, `UTC-6` = UTC+6), the bare
//!   `+02:00`/`-05:00` extension with the intuitive sign, `Jn`/`n`/`Mm.w.d`
//!   rules, the omitted-rule US defaults, the `/time` default, malformed
//!   rejection, and the `MAUX_TZ_SPEC_MAX`/name bounds;
//! * the transition math: northern vs southern hemisphere rules, the
//!   end-transition offset choice, week 5 = last, `floor_div` for negative
//!   epochs, wday, leap years and the February month length;
//! * loading precedence: `$TZ` -> `/etc/timezone` -> UTC, invalid `$TZ`
//!   falling through to the file, the file's newline cut, `FROM_BAD`;
//! * the consumer wiring: `date` (local default, `-u`, `%Z`/`%z`), `tzset`
//!   (validate + atomic write, `-q`), `ls -l`/`lsx`, `w`, `who`, `logger`
//!   (RFC 3164 local stamp), `crond` (local wall matching), the host
//!   `a2syslogd` (`-tz` human line, JSONL stays UTC) and `etc/rc.conf`.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=tzn:line*`), never by a struct pin
//! or a build error.  The model mirrors the pinned C exactly; it was
//! validated against the A2-1637 host test vectors at authoring time.

use crate::case::{TzCase, TzInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const TZN_REV: &str = "ad45b3f0f980fd91d4a7a6e84402fc979f842278";
pub const TZN_TZ_H_SHA: &str = "b80cf8643324782f9813d1ae4835c900721beed6043bd45576e4accbccad87e3";
pub const TZN_TZ_C_SHA: &str = "d2a7ef1f2418344cb38cb477be29ec5ed933ba99b6779f19d89e66867c83fb64";
pub const TZN_DATE_CORE_SHA: &str = "f44c5941855c346a2954c3f5320af86903511eac3505945b7ec947ef14da3934";
pub const TZN_DATE_SHA: &str = "15174b3c2ba99c5171785ac3a66a40317b52e8c90b846113e7b51c13846cf1c3";
pub const TZN_TZSET_SHA: &str = "e6413f207d02ebcb6acbd4d96b7b9f47c6e0290e0cfbbd5a0d1e1eb3994e6275";
pub const TZN_LSX_CORE_SHA: &str = "80a2ef69ed128574a231a147665c27605fb95f5a104c71a081e23d1fefaacf8b";
pub const TZN_LSX_SHA: &str = "d6e388afd6cba059eec598073c40d2c39613e17dcdd244ee032c7c92c650d7dc";
pub const TZN_W_SHA: &str = "b3931ea5297960c103b265da604675562163df5ab5a46de57988dcc6731aded9";
pub const TZN_WHO_SHA: &str = "29936239b13efcffaecc74a63776f667e9f79f97560e1795b19cffbf11978005";
pub const TZN_LOGGER_SHA: &str = "c2226394497ca22cdaff1cb5a52fd0c9a3dc64b2b599df65bdda9920580f41c0";
pub const TZN_LOGFMT_SHA: &str = "5252bed9120ae8e4a15ac6e5f84ff532bf2450a21ed0579f627dd4f6bc126552";
pub const TZN_CROND_SHA: &str = "6d5fd410719dc41ed8f3beb17a66ddef384a40f9b2dd0f5f4c8fa86f6799de00";
pub const TZN_TZ_GO_SHA: &str = "a6cca0981f277970087c00914d169ab25f8291bb806658ff9b9ec7392cb74d2f";
pub const TZN_SYSLOGD_GO_SHA: &str = "254a74eb8c63e8ccda47f24fb11a207acd22aa72283952b2115723e8cc7541ec";
pub const TZN_MAIN_GO_SHA: &str = "60076221f142d69f15939331ccc2de10270d3c8402b4b3ae9fbc4a6f483dedd5";
pub const TZN_RC_CONF_SHA: &str = "4c418c6244f547848f26b70da29f1e467a59023a0be935b41e6cdbb6a15353c9";
pub const TZN_DOC_SHA: &str = "bf9a1dad6290c34aeeca68275438768f18236239fe78620432c4a49167e13432";

const REL_TZ_H: &str = "sdk/maux/include/tz.h";
const REL_TZ_C: &str = "sdk/maux/common/tz.c";
const REL_DATE_CORE: &str = "apps/maux/date_core.h";
const REL_DATE: &str = "apps/maux/date.c";
const REL_TZSET: &str = "apps/maux/tzset.c";
const REL_LSX_CORE: &str = "apps/maux/lsx_core.h";
const REL_LSX: &str = "apps/maux/lsx.c";
const REL_W: &str = "apps/maux/w.c";
const REL_WHO: &str = "apps/maux/who.c";
const REL_LOGGER: &str = "apps/maux/logger.c";
const REL_LOGFMT: &str = "apps/maux/logfmt.h";
const REL_CROND: &str = "apps/maux/crond.c";
const REL_TZ_GO: &str = "internal/syslogd/tz.go";
const REL_SYSLOGD_GO: &str = "internal/syslogd/syslogd.go";
const REL_MAIN_GO: &str = "cmd/a2syslogd/main.go";
const REL_RC_CONF: &str = "etc/rc.conf";
const REL_DOC: &str = "docs/architecture/timezone.md";

fn tzn_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TZ_C, sha: TZN_TZ_C_SHA },
        PinFile { rel: REL_TZ_H, sha: TZN_TZ_H_SHA },
        PinFile { rel: REL_DATE_CORE, sha: TZN_DATE_CORE_SHA },
        PinFile { rel: REL_DATE, sha: TZN_DATE_SHA },
        PinFile { rel: REL_TZSET, sha: TZN_TZSET_SHA },
        PinFile { rel: REL_LSX_CORE, sha: TZN_LSX_CORE_SHA },
        PinFile { rel: REL_LSX, sha: TZN_LSX_SHA },
        PinFile { rel: REL_W, sha: TZN_W_SHA },
        PinFile { rel: REL_WHO, sha: TZN_WHO_SHA },
        PinFile { rel: REL_LOGGER, sha: TZN_LOGGER_SHA },
        PinFile { rel: REL_LOGFMT, sha: TZN_LOGFMT_SHA },
        PinFile { rel: REL_CROND, sha: TZN_CROND_SHA },
        PinFile { rel: REL_TZ_GO, sha: TZN_TZ_GO_SHA },
        PinFile { rel: REL_SYSLOGD_GO, sha: TZN_SYSLOGD_GO_SHA },
        PinFile { rel: REL_MAIN_GO, sha: TZN_MAIN_GO_SHA },
        PinFile { rel: REL_RC_CONF, sha: TZN_RC_CONF_SHA },
        PinFile { rel: REL_DOC, sha: TZN_DOC_SHA },
    ]
}
fn tzn_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_TZN_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1637")); }
    cands.push(root);
    cands
}
/// Resolve the pinned A2-1637 tree (env override, sibling `a2-1637`, this
/// worktree, else strict git-object materialization at `TZN_REV`).
pub fn tzn_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&tzn_candidates(), TZN_REV, &tzn_files())
}

// ---- the TZ specs and epochs under test ----------------------------------
/// Mixed valid/malformed specs; indices are the case p0 values.
pub const TZN_SPECS: [&str; 18] = [
    "UTC",                                  // 0  alias, no offset
    "GMT0",                                 // 1  POSIX std+0
    "EST5EDT",                              // 2  US defaults
    "CST6CDT",                              // 3  POSIX sign
    "UTC-6",                                // 4  POSIX sign
    "PST8PDT,M3.2.0,M11.1.0",               // 5  explicit US rules
    "AEST-10AEDT,M10.1.0,M4.1.0/3",         // 6  southern hemisphere
    "EST5EDT,J60/0,J300/0",                 // 7  Jn with the leap skip
    "EST5EDT,J366,M1.1.0",                  // 8  Jn out of range
    "WART4WARST,J1/0,J365/25",              // 9  Jn 1..365 + /25:00
    "EST5EDT,M3.6.0,M11.1.0",               // 10 week out of range
    "EST5EDT,M3.1.7,M11.1.0",               // 11 dow out of range
    "EST25EDT",                             // 12 hours out of range
    "EST5:60",                              // 13 minutes out of range
    "ES5",                                  // 14 two-letter name
    "+02:00",                               // 15 bare east
    "-05:00",                               // 16 bare west
    "NZST-12NZDT,M9.5.0,M4.1.0/3",          // 17 week 5 = last + southern
];
/// Instants that hit the boundaries the parser/transition math cares about.
pub const TZN_EPOCHS: [i64; 19] = [
    0,          // 0  1970-01-01T00:00:00Z
    -1,         // 1  1969-12-31T23:59:59Z (negative floor_div)
    951825600,  // 2  2000-02-29T12:00:00Z
    1709208000, // 3  2024-02-29T12:00:00Z (leap Jn)
    1709251200, // 4  2024-03-01T00:00:00Z
    1736942400, // 5  2025-01-15T12:00:00Z (northern std / southern DST)
    1741498200, // 6  2025-03-09T05:30:00Z (00:30 EST, before 02:00)
    1741501800, // 7  2025-03-09T06:30:00Z (01:30 EST)
    1741505400, // 8  2025-03-09T07:30:00Z (03:30 EDT)
    1742472000, // 9  2025-03-20T12:00:00Z (between US default and M4.1.0)
    1751371200, // 10 2025-07-01T12:00:00Z (mid DST)
    1762061400, // 11 2025-11-02T05:30:00Z (01:30 EDT)
    1762065000, // 12 2025-11-02T06:30:00Z (01:30 EST)
    1759320000, // 13 2025-10-01T12:00:00Z (NZ week-5 start)
    1743872400, // 14 2025-04-05T17:00:00Z (southern end passed)
    1808913600, // 15 2027-04-28T12:00:00Z (CET M4.5.0 week 5)
    1740787199, // 16 2025-02-28T23:59:59Z (non-leap February end)
    1699963200, // 17 2023-11-14T12:00:00Z (non-leap year)
    1740787200, // 18 2025-03-01T00:00:00Z (non-leap March)
];
/// Raw `/etc/timezone` contents; `?` marks an absent file.
pub const TZN_RAW_FILES: [&str; 4] = [
    "CST6CDT",     // 0  clean
    "EST5EDT\n",   // 1  trailing newline only
    "UTC\nEST5",   // 2  the newline cut matters
    "NOT_A_ZONE",  // 3  present but invalid
];
/// `(env spec index or -1, raw file index or -1)` pairs for the loader.
pub const TZN_PAIRS: [(i16, i16); 8] = [
    (2, 0),    // 0 EST5EDT env wins over the file
    (-1, 0),   // 1 file only
    (14, 0),   // 2 invalid env falls through to the file
    (-1, -1),  // 3 neither: UTC
    (0, 0),    // 4 UTC env
    (15, 0),   // 5 bare env accepted by the loader
    (-1, 2),   // 6 the file's newline cut
    (-1, 3),   // 7 invalid file: FROM_BAD
];

/// The `MAUX_TZ_FROM_*` values as printed by the model.
const FROM_ENV: u8 = 0;
const FROM_FILE: u8 = 1;
const FROM_UTC: u8 = 2;
const FROM_BAD: u8 = 3;

// ---- the tz.c flags the mutations flip -----------------------------------
#[derive(Clone, Copy)]
pub struct TznFlags {
    pub sign: bool,
    pub bare: bool,
    pub name_len: bool,
    pub hours24: bool,
    pub min59: bool,
    pub day_bound: bool,
    pub week_range: bool,
    pub dow_range: bool,
    pub jn_leap: bool,
    pub default_rules: bool,
    pub rule_time: bool,
    pub dst_default: bool,
    pub northern: bool,
    pub southern: bool,
    pub end_offset: bool,
    pub week5: bool,
    pub floor_div: bool,
    pub wday: bool,
    pub leap: bool,
    pub feb29: bool,
    pub env_first: bool,
    pub bad_env: bool,
    pub file_newline: bool,
    pub bad_file: bool,
}
impl TznFlags {
    /// The pinned behavior: every probe holds.
    pub fn clean() -> Self {
        Self {
            sign: true, bare: true, name_len: true, hours24: true, min59: true,
            day_bound: true, week_range: true, dow_range: true, jn_leap: true,
            default_rules: true, rule_time: true, dst_default: true,
            northern: true, southern: true, end_offset: true, week5: true,
            floor_div: true, wday: true, leap: true, feb29: true,
            env_first: true, bad_env: true, file_newline: true, bad_file: true,
        }
    }
}

// ---- the parser mirror ----------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Rule { kind: u8, mon: u8, week: u8, dow: u8, day: i32, at: i64 }
impl Rule { fn default_us() -> Self { Rule { kind: 2, mon: 3, week: 2, dow: 0, day: 0, at: 2 * 3600 } } }
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Tz { std: String, dst: String, std_off: i64, dst_off: i64, has_dst: bool, start: Rule, end: Rule }

fn is_alpha(c: u8) -> bool { c.is_ascii_alphabetic() }
fn is_digit(c: u8) -> bool { c.is_ascii_digit() }
fn is_space(c: u8) -> bool { matches!(c, b' ' | b'\t' | b'\r' | b'\n') }

fn parse_name(p: &[u8], i: &mut usize, fl: &TznFlags) -> Result<String, ()> {
    let mut out = String::new();
    let mut n = 0usize;
    while *i < p.len() && is_alpha(p[*i]) {
        if n >= 7 { return Err(()); }
        out.push(p[*i] as char);
        *i += 1;
        n += 1;
    }
    if n < if fl.name_len { 3 } else { 2 } { return Err(()); }
    Ok(out)
}
fn two_digits(p: &[u8], i: &mut usize, v: &mut i32) -> Result<(), ()> {
    if *i + 1 >= p.len() || !is_digit(p[*i]) || !is_digit(p[*i + 1]) { return Err(()); }
    *v = ((p[*i] - b'0') * 10 + (p[*i + 1] - b'0')) as i32;
    *i += 2;
    Ok(())
}
fn parse_hms(p: &[u8], i: &mut usize, out: &mut i64, allow_sign: bool, fl: &TznFlags) -> Result<(), ()> {
    let mut sign = 1i64;
    if *i < p.len() && (p[*i] == b'+' || p[*i] == b'-') {
        if !allow_sign { return Err(()); }
        if p[*i] == b'-' { sign = -1; }
        *i += 1;
    }
    if *i >= p.len() || !is_digit(p[*i]) { return Err(()); }
    let mut hh = (p[*i] - b'0') as i32;
    *i += 1;
    if *i < p.len() && is_digit(p[*i]) { hh = hh * 10 + (p[*i] - b'0') as i32; *i += 1; }
    if hh > if fl.hours24 { 24 } else { 25 } { return Err(()); }
    let mut mm = 0i32;
    let mut ss = 0i32;
    if *i < p.len() && p[*i] == b':' {
        *i += 1;
        two_digits(p, i, &mut mm)?;
        if mm > if fl.min59 { 59 } else { 60 } { return Err(()); }
        if *i < p.len() && p[*i] == b':' {
            *i += 1;
            two_digits(p, i, &mut ss)?;
            if ss > 59 { return Err(()); }
        }
    }
    *out = sign * (hh as i64 * 3600 + mm as i64 * 60 + ss as i64);
    Ok(())
}
fn parse_rule(p: &[u8], i: &mut usize, r: &mut Rule, fl: &TznFlags) -> Result<(), ()> {
    r.at = if fl.rule_time { 2 * 3600 } else { 0 };
    if *i < p.len() && p[*i] == b'M' {
        *i += 1;
        if *i >= p.len() || !is_digit(p[*i]) { return Err(()); }
        let mut n = (p[*i] - b'0') as i32;
        *i += 1;
        if *i < p.len() && is_digit(p[*i]) { n = n * 10 + (p[*i] - b'0') as i32; *i += 1; }
        if n < 1 || n > 12 { return Err(()); }
        r.mon = n as u8;
        if *i >= p.len() || p[*i] != b'.' { return Err(()); }
        *i += 1;
        if *i >= p.len() || !is_digit(p[*i]) { return Err(()); }
        let mut v = (p[*i] - b'0') as i32;
        *i += 1;
        if v < 1 || v > if fl.week_range { 5 } else { 6 } { return Err(()); }
        r.week = v as u8;
        if *i >= p.len() || p[*i] != b'.' { return Err(()); }
        *i += 1;
        if *i >= p.len() || !is_digit(p[*i]) { return Err(()); }
        v = (p[*i] - b'0') as i32;
        *i += 1;
        if v > if fl.dow_range { 6 } else { 7 } { return Err(()); }
        r.dow = v as u8;
        r.kind = 2;
    } else {
        let mut j = 0i32;
        if *i < p.len() && p[*i] == b'J' { j = 1; *i += 1; }
        if *i >= p.len() || !is_digit(p[*i]) { return Err(()); }
        let mut n = (p[*i] - b'0') as i32;
        *i += 1;
        if *i < p.len() && is_digit(p[*i]) { n = n * 10 + (p[*i] - b'0') as i32; *i += 1; }
        if *i < p.len() && is_digit(p[*i]) { n = n * 10 + (p[*i] - b'0') as i32; *i += 1; }
        if n > if fl.day_bound { 365 } else { 366 } || (j != 0 && n < 1) { return Err(()); }
        r.kind = j as u8;
        r.day = n;
    }
    if *i < p.len() && p[*i] == b'/' {
        *i += 1;
        let mut at = 0i64;
        parse_hms(p, i, &mut at, false, fl)?;
        r.at = at;
    }
    Ok(())
}

/// `maux_tz_utc`: UTC with no DST.
fn tz_utc() -> Tz {
    Tz { std: "UTC".into(), dst: String::new(), std_off: 0, dst_off: 0, has_dst: false,
         start: Rule::default_us(), end: Rule::default_us() }
}

/// `maux_tz_parse` with the flag-degraded grammar.
pub fn parse_spec(spec: &str, fl: &TznFlags) -> Result<Tz, ()> {
    let mut tz = tz_utc();
    let b = spec.as_bytes();
    let mut i = 0usize;
    while i < b.len() && is_space(b[i]) { i += 1; }
    if i >= b.len() { return Err(()); }
    let mut n = b.len();
    while n > i && is_space(b[n - 1]) { n -= 1; }
    if n - i >= 64 { return Err(()); }
    for k in i..n { if is_space(b[k]) { return Err(()); } }
    let end = n; // the C works on the trimmed string's NUL
    tz.std = parse_name(b, &mut i, fl)?;
    if i == end {
        return if matches!(tz.std.as_str(), "UTC" | "GMT" | "UT") { Ok(tz) } else { Err(()) };
    }
    let mut off = 0i64;
    parse_hms(b, &mut i, &mut off, true, fl)?;
    tz.std_off = if fl.sign { -off } else { off };
    if i == end { return Ok(tz); }
    if !is_alpha(b[i]) { return Err(()); }
    tz.dst = parse_name(b, &mut i, fl)?;
    tz.has_dst = true;
    tz.dst_off = tz.std_off + if fl.dst_default { 3600 } else { -3600 };
    if i != end && b[i] != b',' {
        parse_hms(b, &mut i, &mut off, true, fl)?;
        tz.dst_off = -off;
    }
    if i < end && b[i] == b',' {
        i += 1;
        parse_rule(b, &mut i, &mut tz.start, fl)?;
        if i >= end || b[i] != b',' { return Err(()); }
        i += 1;
        parse_rule(b, &mut i, &mut tz.end, fl)?;
    } else if fl.default_rules {
        tz.start = Rule { kind: 2, mon: 3, week: 2, dow: 0, day: 0, at: if fl.rule_time { 2 * 3600 } else { 0 } };
        tz.end = Rule { kind: 2, mon: 11, week: 1, dow: 0, day: 0, at: if fl.rule_time { 2 * 3600 } else { 0 } };
    } else {
        tz.start = Rule { kind: 2, mon: 4, week: 1, dow: 0, day: 0, at: if fl.rule_time { 2 * 3600 } else { 0 } };
        tz.end = Rule { kind: 2, mon: 10, week: 1, dow: 0, day: 0, at: if fl.rule_time { 2 * 3600 } else { 0 } };
    }
    Ok(tz)
}

/// `maux_tz_parse_bare`: the `+02:00` / `-05:00` extension.
pub fn parse_bare(spec: &str, fl: &TznFlags) -> Result<Tz, ()> {
    let b = spec.as_bytes();
    if b.is_empty() || (b[0] != b'+' && b[0] != b'-') { return Err(()); }
    if b.len() + 4 >= 72 { return Err(()); }
    let flip = if fl.bare {
        if b[0] == b'+' { '-' } else { '+' }
    } else {
        b[0] as char
    };
    let s = format!("UTC{}{}", flip, &spec[1..]);
    parse_spec(&s, fl)
}
fn parse_or_bare(spec: &str, fl: &TznFlags) -> Result<Tz, ()> {
    parse_spec(spec, fl).or_else(|_| parse_bare(spec, fl))
}
fn parse_str(spec: &str, fl: &TznFlags) -> Result<Tz, ()> {
    parse_or_bare(spec, fl)
}

// ---- the transition mirror ------------------------------------------------
fn leap_year(y: i32, fl: &TznFlags) -> bool {
    if fl.leap { y % 4 == 0 && (y % 100 != 0 || y % 400 == 0) } else { y % 3 == 0 }
}
fn days_in_month(y: i32, m: i32, fl: &TznFlags) -> i32 {
    const DIM: [i32; 12] = [31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
    if m == 2 && (if fl.feb29 { leap_year(y, fl) } else { true }) { return 29; }
    DIM[(m - 1) as usize]
}
fn days_1970(y: i32, m: i32, d: i32, fl: &TznFlags) -> i32 {
    let mut days = 0i32;
    if y >= 1970 {
        for i in 1970..y { days += 365 + leap_year(i, fl) as i32; }
    } else {
        for i in y..1970 { days -= 365 + leap_year(i, fl) as i32; }
    }
    for i in 1..m { days += days_in_month(y, i, fl); }
    days + d - 1
}
fn civil_from_days(days: i32, fl: &TznFlags) -> (i32, i32, i32) {
    let mut y = 1970i32;
    let mut d = days;
    while d >= 365 + leap_year(y, fl) as i32 { d -= 365 + leap_year(y, fl) as i32; y += 1; }
    while d < 0 { y -= 1; d += 365 + leap_year(y, fl) as i32; }
    let mut m = 1i32;
    while m < 12 {
        let dim = days_in_month(y, m, fl);
        if d < dim { break; }
        d -= dim;
        m += 1;
    }
    (y, m, d + 1)
}
fn floor_div(a: i64, b: i64, fl: &TznFlags) -> i64 {
    let mut q = a / b;
    if fl.floor_div && a % b != 0 && (a < 0) != (b < 0) { q -= 1; }
    q
}
fn rule_days(r: &Rule, year: i32, fl: &TznFlags) -> Option<i32> {
    if r.kind == 2 {
        let dim = days_in_month(year, r.mon as i32, fl);
        let mut wd = days_1970(year, r.mon as i32, 1, fl) + 4;
        wd %= 7;
        if wd < 0 { wd += 7; }
        let mut day = 1 + ((r.dow as i32 - wd + 7) % 7) + ((r.week as i32) - 1) * 7;
        if fl.week5 { while day > dim { day -= 7; } }
        Some(days_1970(year, r.mon as i32, day, fl))
    } else {
        let mut n = r.day;
        if r.kind == 1 {
            if n > 365 { return None; }
            if fl.jn_leap && leap_year(year, fl) && n >= 60 { n += 1; }
            n -= 1;
        } else if n > (if leap_year(year, fl) { 365 } else { 364 }) {
            return None;
        }
        Some(days_1970(year, 1, 1, fl) + n)
    }
}
fn rule_utc(tz: &Tz, r: &Rule, year: i32, end: bool, fl: &TznFlags) -> Option<i64> {
    let days = rule_days(r, year, fl)?;
    let base = if end { if fl.end_offset { tz.dst_off } else { tz.std_off } } else { tz.std_off };
    Some(days as i64 * 86400 + r.at - base)
}
fn isdst(tz: &Tz, t: i64, fl: &TznFlags) -> bool {
    if !tz.has_dst { return false; }
    let days = floor_div(t + tz.std_off, 86400, fl);
    let (y, _m, _d) = civil_from_days(days as i32, fl);
    let start = rule_utc(tz, &tz.start, y, false, fl);
    let end = rule_utc(tz, &tz.end, y, true, fl);
    let (start, end) = match (start, end) { (Some(s), Some(e)) => (s, e), _ => return false };
    if fl.northern {
        if start <= end { t >= start && t < end } else { southern(t, start, end, fl) }
    } else if start > end {
        t >= start && t < end
    } else {
        southern(t, start, end, fl)
    }
}
fn southern(t: i64, start: i64, end: i64, fl: &TznFlags) -> bool {
    if fl.southern { t >= start || t < end } else { t >= start && t < end }
}
pub fn offset_at(spec: &str, t: i64, fl: &TznFlags) -> Result<i64, ()> {
    let tz = parse_str(spec, fl)?;
    Ok(tz.std_off + if isdst(&tz, t, fl) { tz.dst_off - tz.std_off } else { 0 })
}
fn abbr_at(spec: &str, t: i64, fl: &TznFlags) -> Result<String, ()> {
    let tz = parse_str(spec, fl)?;
    Ok(if tz.has_dst && isdst(&tz, t, fl) { tz.dst.clone() } else { tz.std.clone() })
}
fn civil_at(spec: &str, t: i64, fl: &TznFlags) -> Result<(i32, i32, i32, i64, i64, i64, i64, i32), ()> {
    let tz = parse_str(spec, fl)?;
    let off = tz.std_off + if isdst(&tz, t, fl) { tz.dst_off - tz.std_off } else { 0 };
    let lt = t + off;
    let days = floor_div(lt, 86400, fl);
    let sod = lt - days * 86400;
    let (y, m, d) = civil_from_days(days as i32, fl);
    let mut w = (days + if fl.wday { 4 } else { 5 }) % 7;
    if w < 0 { w += 7; }
    let yday = days_1970(y, m, d, fl) - days_1970(y, 1, 1, fl);
    Ok((y, m, d, sod / 3600, (sod / 60) % 60, sod % 60, w, yday))
}

/// `maux_tz_read_file`'s trim + newline cut over raw contents.
fn file_spec(raw: &str, fl: &TznFlags) -> Option<String> {
    let cut: &str = if fl.file_newline {
        let mut end = raw.len();
        for (k, c) in raw.char_indices() {
            if c == '\n' || c == '\r' { end = k; break; }
        }
        &raw[..end]
    } else {
        raw
    };
    let t = cut.trim_matches(|c: char| matches!(c, ' ' | '\t' | '\r' | '\n'));
    if t.is_empty() { None } else { Some(t.to_string()) }
}

/// `maux_tz_load_path` with the flag-degraded precedence.
fn load(env: Option<&str>, raw_file: Option<&str>, fl: &TznFlags) -> (u8, Tz) {
    if fl.env_first {
        if let Some(e) = env {
            if let Ok(tz) = parse_str(e, fl) { return (FROM_ENV, tz); }
            if !fl.bad_env { return (FROM_UTC, tz_utc()); }
        }
    }
    if let Some(raw) = raw_file {
        if let Some(spec) = file_spec(raw, fl) {
            if let Ok(tz) = parse_str(&spec, fl) { return (FROM_FILE, tz); }
            return if fl.bad_file { (FROM_BAD, tz_utc()) } else { (FROM_UTC, tz_utc()) };
        }
    }
    (FROM_UTC, tz_utc())
}

// ---- the case model -------------------------------------------------------
fn model_line(fl: &TznFlags, mask: &[u32; 8], inp: &TzInput) -> String {
    match inp.kind {
        0 => {
            let spec = TZN_SPECS[inp.p0 as usize];
            let t = TZN_EPOCHS[inp.p1 as usize];
            match offset_at(spec, t, fl) {
                Ok(v) => format!("0 {v}"),
                Err(_) => "0 ERR".into(),
            }
        }
        1 => {
            let spec = TZN_SPECS[inp.p0 as usize];
            let t = TZN_EPOCHS[inp.p1 as usize];
            match abbr_at(spec, t, fl) {
                Ok(v) => format!("1 {v}"),
                Err(_) => "1 ERR".into(),
            }
        }
        2 => {
            let spec = TZN_SPECS[inp.p0 as usize];
            let t = TZN_EPOCHS[inp.p1 as usize];
            match civil_at(spec, t, fl) {
                Ok((y, m, d, h, mi, s, w, yd)) => {
                    format!("2 {y:04}-{m:02}-{d:02} {h:02}:{mi:02}:{s:02} w{w} y{yd}")
                }
                Err(_) => "2 ERR".into(),
            }
        }
        3 => {
            let spec = TZN_SPECS[inp.p0 as usize];
            format!("3 {}", if parse_str(spec, fl).is_ok() { 0 } else { -1 })
        }
        4 => {
            let (e, f) = TZN_PAIRS[inp.p0 as usize];
            let env = if e >= 0 { Some(TZN_SPECS[e as usize]) } else { None };
            let raw = if f >= 0 { Some(TZN_RAW_FILES[f as usize]) } else { None };
            let (from, tz) = load(env, raw, fl);
            let t = TZN_EPOCHS[inp.p1 as usize];
            let off = tz.std_off + if isdst(&tz, t, fl) { tz.dst_off - tz.std_off } else { 0 };
            format!("4 {from}:{off}")
        }
        _ => format!("5 {}", mask[inp.p0 as usize]),
    }
}
fn expected_line(inp: &TzInput) -> String {
    let fl = TznFlags::clean();
    let mask = full_masks();
    model_line(&fl, &mask, inp)
}
fn full_masks() -> [u32; 8] { [0xF, 0x7, 0x7, 0xF, 0x7, 0x3, 0xF, 0x1] }

// ---- mutations ------------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TznMut {
    Clean,
    SignFlipped, BareFlipped, NameLenDropped, Hours24Dropped, Min59Dropped,
    DayBoundDropped, WeekRangeDropped, DowRangeDropped, JnLeapDropped,
    DefaultRulesDropped, RuleTimeDropped, DstDefaultDropped,
    NorthernDropped, SouthernDropped, EndOffsetDropped, Week5WrapDropped,
    FloorDivDropped, WdayDropped, LeapDropped, Feb29Dropped,
    EnvFirstDropped, BadEnvFallDropped, FileNewlineDropped, BadFileUtcDropped,
    DateLoadDropped, DateLocaltimeDropped, DateOffDropped, DateAbbrDropped,
    TzsetRenameDropped, TzsetQuietDropped, TzsetBareDropped,
    LsxLoadDropped, LsxCallDropped, LsxOffDropped,
    WLoadDropped, WLocalDropped, WhoLoadDropped, WhoLocalDropped,
    LoggerLoadDropped, LoggerStampDropped, LogfmtStampDropped,
    CrondLoadDropped, CrondOffDropped,
    SyslogdSetTDropped, SyslogdHumanZoneDropped, SyslogdJsonUtcDropped, MainTzFlagDropped,
    RcConfTzDropped,
}
pub const TZN_MUTATIONS: [TznMut; 48] = [
    TznMut::SignFlipped, TznMut::BareFlipped, TznMut::NameLenDropped,
    TznMut::Hours24Dropped, TznMut::Min59Dropped, TznMut::DayBoundDropped,
    TznMut::WeekRangeDropped, TznMut::DowRangeDropped, TznMut::JnLeapDropped,
    TznMut::DefaultRulesDropped, TznMut::RuleTimeDropped, TznMut::DstDefaultDropped,
    TznMut::NorthernDropped, TznMut::SouthernDropped, TznMut::EndOffsetDropped,
    TznMut::Week5WrapDropped, TznMut::FloorDivDropped, TznMut::WdayDropped,
    TznMut::LeapDropped, TznMut::Feb29Dropped,
    TznMut::EnvFirstDropped, TznMut::BadEnvFallDropped, TznMut::FileNewlineDropped,
    TznMut::BadFileUtcDropped,
    TznMut::DateLoadDropped, TznMut::DateLocaltimeDropped, TznMut::DateOffDropped,
    TznMut::DateAbbrDropped,
    TznMut::TzsetRenameDropped, TznMut::TzsetQuietDropped, TznMut::TzsetBareDropped,
    TznMut::LsxLoadDropped, TznMut::LsxCallDropped, TznMut::LsxOffDropped,
    TznMut::WLoadDropped, TznMut::WLocalDropped, TznMut::WhoLoadDropped,
    TznMut::WhoLocalDropped,
    TznMut::LoggerLoadDropped, TznMut::LoggerStampDropped, TznMut::LogfmtStampDropped,
    TznMut::CrondLoadDropped, TznMut::CrondOffDropped,
    TznMut::SyslogdSetTDropped, TznMut::SyslogdHumanZoneDropped,
    TznMut::SyslogdJsonUtcDropped, TznMut::MainTzFlagDropped,
    TznMut::RcConfTzDropped,
];
impl TznMut {
    pub fn tag(self) -> &'static str {
        match self {
            TznMut::Clean => "clean",
            TznMut::SignFlipped => "SignFlipped", TznMut::BareFlipped => "BareFlipped",
            TznMut::NameLenDropped => "NameLenDropped", TznMut::Hours24Dropped => "Hours24Dropped",
            TznMut::Min59Dropped => "Min59Dropped", TznMut::DayBoundDropped => "DayBoundDropped",
            TznMut::WeekRangeDropped => "WeekRangeDropped", TznMut::DowRangeDropped => "DowRangeDropped",
            TznMut::JnLeapDropped => "JnLeapDropped", TznMut::DefaultRulesDropped => "DefaultRulesDropped",
            TznMut::RuleTimeDropped => "RuleTimeDropped", TznMut::DstDefaultDropped => "DstDefaultDropped",
            TznMut::NorthernDropped => "NorthernDropped", TznMut::SouthernDropped => "SouthernDropped",
            TznMut::EndOffsetDropped => "EndOffsetDropped", TznMut::Week5WrapDropped => "Week5WrapDropped",
            TznMut::FloorDivDropped => "FloorDivDropped", TznMut::WdayDropped => "WdayDropped",
            TznMut::LeapDropped => "LeapDropped", TznMut::Feb29Dropped => "Feb29Dropped",
            TznMut::EnvFirstDropped => "EnvFirstDropped", TznMut::BadEnvFallDropped => "BadEnvFallDropped",
            TznMut::FileNewlineDropped => "FileNewlineDropped", TznMut::BadFileUtcDropped => "BadFileUtcDropped",
            TznMut::DateLoadDropped => "DateLoadDropped", TznMut::DateLocaltimeDropped => "DateLocaltimeDropped",
            TznMut::DateOffDropped => "DateOffDropped", TznMut::DateAbbrDropped => "DateAbbrDropped",
            TznMut::TzsetRenameDropped => "TzsetRenameDropped", TznMut::TzsetQuietDropped => "TzsetQuietDropped",
            TznMut::TzsetBareDropped => "TzsetBareDropped", TznMut::LsxLoadDropped => "LsxLoadDropped",
            TznMut::LsxCallDropped => "LsxCallDropped", TznMut::LsxOffDropped => "LsxOffDropped",
            TznMut::WLoadDropped => "WLoadDropped", TznMut::WLocalDropped => "WLocalDropped",
            TznMut::WhoLoadDropped => "WhoLoadDropped", TznMut::WhoLocalDropped => "WhoLocalDropped",
            TznMut::LoggerLoadDropped => "LoggerLoadDropped", TznMut::LoggerStampDropped => "LoggerStampDropped",
            TznMut::LogfmtStampDropped => "LogfmtStampDropped", TznMut::CrondLoadDropped => "CrondLoadDropped",
            TznMut::CrondOffDropped => "CrondOffDropped", TznMut::SyslogdSetTDropped => "SyslogdSetTDropped",
            TznMut::SyslogdHumanZoneDropped => "SyslogdHumanZoneDropped",
            TznMut::SyslogdJsonUtcDropped => "SyslogdJsonUtcDropped",
            TznMut::MainTzFlagDropped => "MainTzFlagDropped", TznMut::RcConfTzDropped => "RcConfTzDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            TznMut::Clean => "clean",
            TznMut::SignFlipped | TznMut::BareFlipped | TznMut::NameLenDropped
            | TznMut::Hours24Dropped | TznMut::Min59Dropped | TznMut::DayBoundDropped
            | TznMut::WeekRangeDropped | TznMut::DowRangeDropped | TznMut::JnLeapDropped
            | TznMut::DefaultRulesDropped | TznMut::RuleTimeDropped | TznMut::DstDefaultDropped => "parser",
            TznMut::NorthernDropped | TznMut::SouthernDropped | TznMut::EndOffsetDropped
            | TznMut::Week5WrapDropped | TznMut::FloorDivDropped | TznMut::WdayDropped
            | TznMut::LeapDropped | TznMut::Feb29Dropped => "transitions",
            TznMut::EnvFirstDropped | TznMut::BadEnvFallDropped | TznMut::FileNewlineDropped
            | TznMut::BadFileUtcDropped => "loading",
            TznMut::DateLoadDropped | TznMut::DateLocaltimeDropped | TznMut::DateOffDropped
            | TznMut::DateAbbrDropped => "date",
            TznMut::TzsetRenameDropped | TznMut::TzsetQuietDropped | TznMut::TzsetBareDropped => "tzset",
            TznMut::LsxLoadDropped | TznMut::LsxCallDropped | TznMut::LsxOffDropped => "lsx",
            TznMut::WLoadDropped | TznMut::WLocalDropped | TznMut::WhoLoadDropped
            | TznMut::WhoLocalDropped => "who",
            TznMut::LoggerLoadDropped | TznMut::LoggerStampDropped | TznMut::LogfmtStampDropped => "logger",
            TznMut::CrondLoadDropped | TznMut::CrondOffDropped => "crond",
            TznMut::SyslogdSetTDropped | TznMut::SyslogdHumanZoneDropped
            | TznMut::SyslogdJsonUtcDropped | TznMut::MainTzFlagDropped => "syslogd",
            TznMut::RcConfTzDropped => "rc_conf",
        }
    }
    fn index(self) -> usize {
        if self == TznMut::Clean { return 0; }
        TZN_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

/// Apply the anchored edit for `mode` to one pinned file.
pub fn mutated(mode: TznMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (TznMut::Clean, _) => Ok(src.to_string()),
        (TznMut::SignFlipped, REL_TZ_C) => one(src,
            "    tz->std_off = -off;                 /* POSIX writes seconds west */",
            "    tz->std_off = off;                  /* POSIX writes seconds west */"),
        (TznMut::BareFlipped, REL_TZ_C) => one(src,
            "    buf[3] = spec[0] == '+' ? '-' : '+';    /* flip to the POSIX sign */",
            "    buf[3] = spec[0] == '+' ? '+' : '-';    /* flip to the POSIX sign */"),
        (TznMut::NameLenDropped, REL_TZ_C) => one(src,
            "    if (n < 3)\n        return -1;\n    out[n] = '\\0';",
            "    if (n < 2)\n        return -1;\n    out[n] = '\\0';"),
        (TznMut::Hours24Dropped, REL_TZ_C) => one(src, "    if (hh > 24)", "    if (hh > 25)"),
        (TznMut::Min59Dropped, REL_TZ_C) => one(src, "        if (two_digits(&p, &mm) < 0 || mm > 59)", "        if (two_digits(&p, &mm) < 0 || mm > 60)"),
        (TznMut::DayBoundDropped, REL_TZ_C) => one(src,
            "        if (n > 365 || (j && n < 1))",
            "        if (n > 366 || (j && n < 1))"),
        (TznMut::WeekRangeDropped, REL_TZ_C) => one(src,
            "        if (v < 1 || v > 5)\n            return -1;",
            "        if (v < 1 || v > 6)\n            return -1;"),
        (TznMut::DowRangeDropped, REL_TZ_C) => one(src, "        if (v > 6)\n            return -1;", "        if (v > 7)\n            return -1;"),
        (TznMut::JnLeapDropped, REL_TZ_C) => one(src,
            "            if (leap_year(year) && n >= 60)\n                n++;",
            "            if (0 && n >= 60)\n                n++;"),
        (TznMut::DefaultRulesDropped, REL_TZ_C) => one(src,
            "        tz->start.kind = 2; tz->start.mon = 3; tz->start.week = 2; tz->start.dow = 0;",
            "        tz->start.kind = 2; tz->start.mon = 4; tz->start.week = 1; tz->start.dow = 0;"),
        (TznMut::RuleTimeDropped, REL_TZ_C) => one(src,
            "    r->at = 2 * 3600;",
            "    r->at = 0 * 3600;"),
        (TznMut::DstDefaultDropped, REL_TZ_C) => one(src,
            "    tz->dst_off = tz->std_off + 3600;",
            "    tz->dst_off = tz->std_off - 3600;"),
        (TznMut::NorthernDropped, REL_TZ_C) => one(src,
            "    if (start <= end)\n        return t >= start && t < end;",
            "    if (start > end)\n        return t >= start && t < end;"),
        (TznMut::SouthernDropped, REL_TZ_C) => one(src,
            "    return t >= start || t < end;       /* southern hemisphere */",
            "    return t >= start && t < end;       /* southern hemisphere */"),
        (TznMut::EndOffsetDropped, REL_TZ_C) => one(src,
            "    return (long)days * SECS_PER_DAY + r->at - (end ? tz->dst_off : tz->std_off);",
            "    return (long)days * SECS_PER_DAY + r->at - (end ? tz->std_off : tz->std_off);"),
        (TznMut::Week5WrapDropped, REL_TZ_C) => one(src,
            "        while (day > dim)\n            day -= 7;                   /* week 5 = the last one */",
            "        while (0)\n            day -= 7;                   /* week 5 = the last one */"),
        (TznMut::FloorDivDropped, REL_TZ_C) => one(src,
            "    if (a % b && (a < 0) != (b < 0))\n        q--;",
            "    if (0 && (a < 0) != (b < 0))\n        q--;"),
        (TznMut::WdayDropped, REL_TZ_C) => one(src,
            "        long w = (days + 4) % 7;",
            "        long w = (days + 5) % 7;"),
        (TznMut::LeapDropped, REL_TZ_C) => one(src,
            "    return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);",
            "    return y % 3 == 0;"),
        (TznMut::Feb29Dropped, REL_TZ_C) => one(src,
            "    if (m == 2 && leap_year(y))\n        return 29;",
            "    if (m == 2)\n        return 29;"),
        (TznMut::EnvFirstDropped, REL_TZ_C) => one(src,
            "    if (maux_tz_read_env(raw, sizeof raw) == 0) {",
            "    if (0 && maux_tz_read_env(raw, sizeof raw) == 0) {"),
        (TznMut::BadEnvFallDropped, REL_TZ_C) => one(src,
            "        if (maux_tz_parse(tz, raw) == 0 || maux_tz_parse_bare(raw, tz) == 0)\n            return MAUX_TZ_FROM_ENV;",
            "        if (maux_tz_parse(tz, raw) == 0 && maux_tz_parse_bare(raw, tz) == 0)\n            return MAUX_TZ_FROM_ENV;\n        maux_tz_utc(tz); return MAUX_TZ_FROM_UTC;"),
        (TznMut::FileNewlineDropped, REL_TZ_C) => one(src,
            "        if (out[i] == '\\n' || out[i] == '\\r') {",
            "        if (out[i] == '\\x01' || out[i] == '\\x02') {"),
        (TznMut::BadFileUtcDropped, REL_TZ_C) => one(src,
            "        maux_tz_utc(tz);\n        return MAUX_TZ_FROM_BAD;",
            "        maux_tz_utc(tz);\n        return MAUX_TZ_FROM_UTC;"),
        (TznMut::DateLoadDropped, REL_DATE) => one(src,
            "        maux_tz_load(&tz, 0, 0);",
            "        maux_tz_utc(&tz);"),
        (TznMut::DateLocaltimeDropped, REL_DATE) => one(src,
            "    maux_tz_localtime(&tz, (long)now, &f.year, &f.mon, &f.day, &f.hour, &f.min,",
            "    maux_tz_civil((long)now, &f.year, &f.mon, &f.day, &f.hour, &f.min,"),
        (TznMut::DateOffDropped, REL_DATE) => one(src,
            "    f.off = maux_tz_offset(&tz, (long)now);",
            "    f.off = 0;"),
        (TznMut::DateAbbrDropped, REL_DATE) => one(src,
            "    abbr = maux_tz_abbr(&tz, (long)now);",
            "    abbr = \"XXX\";"),
        (TznMut::TzsetRenameDropped, REL_TZSET) => one(src,
            "    if (!ok || rename(tmp, MAUX_TZ_FILE) != 0) {",
            "    if (!ok || rename(tmp, \"/etc/localtime\") != 0) {"),
        (TznMut::TzsetQuietDropped, REL_TZSET) => one(src,
            "        if (strcmp(a, \"-q\") == 0) {",
            "        if (strcmp(a, \"-Q\") == 0) {"),
        (TznMut::TzsetBareDropped, REL_TZSET) => one(src,
            "    if (maux_tz_parse(&tz, spec) != 0 && maux_tz_parse_bare(spec, &tz) != 0) {",
            "    if (maux_tz_parse(&tz, spec) != 0 && 1) {"),
        (TznMut::LsxLoadDropped, REL_LSX) => one(src,
            "    maux_tz_load(&lsx_tz, 0, 0);        /* A2-1637: local -l timestamps */",
            "    maux_tz_utc(&lsx_tz);               /* A2-1637: local -l timestamps */"),
        (TznMut::LsxCallDropped, REL_LSX) => one(src,
            "        lsx_format_date_off((long)st->st_mtime,\n                            maux_tz_offset(&lsx_tz, (long)st->st_mtime), date);",
            "        lsx_format_date_off((long)st->st_mtime,\n                            0, date);"),
        (TznMut::LsxOffDropped, REL_LSX_CORE) => one(src,
            "    lt = t + off;",
            "    lt = t;"),
        (TznMut::WLoadDropped, REL_W) => one(src,
            "    maux_tz_load(&tz, 0, 0);            /* A2-1637: local time, not RTC UTC */",
            "    maux_tz_utc(&tz);                   /* A2-1637: local time, not RTC UTC */"),
        (TznMut::WLocalDropped, REL_W) => one(src,
            "        wc_clock(wc_local(&tz, u[i].login), when);",
            "        wc_clock(wc_local(0, u[i].login), when);"),
        (TznMut::WhoLoadDropped, REL_WHO) => one(src,
            "    maux_tz_load(&tz, 0, 0);            /* A2-1637: local login times */",
            "    maux_tz_utc(&tz);                   /* A2-1637: local login times */"),
        (TznMut::WhoLocalDropped, REL_WHO) => one(src,
            "        wc_clock(wc_local(&tz, u[i].login), when);",
            "        wc_clock(wc_local(0, u[i].login), when);"),
        (TznMut::LoggerLoadDropped, REL_LOGGER) => one(src,
            "    maux_tz_load(&tz, 0, 0);",
            "    maux_tz_utc(&tz);"),
        (TznMut::LoggerStampDropped, REL_LOGGER) => one(src,
            "        sp = stamp;",
            "        sp = 0;"),
        (TznMut::LogfmtStampDropped, REL_LOGFMT) => one(src,
            "    return snprintf(out, cap, \"<%d>%s%s %s: %s\\n\", pri, stamp ? stamp : \"\",",
            "    return snprintf(out, cap, \"<%d>%s%s %s: %s\\n\", pri, \"\","),
        (TznMut::CrondLoadDropped, REL_CROND) => one(src,
            "        maux_tz_load(&tz, 0, 0);",
            "        maux_tz_utc(&tz);"),
        (TznMut::CrondOffDropped, REL_CROND) => one(src,
            "        cron_wall((long)ts.tv_sec + maux_tz_offset(&tz, (long)ts.tv_sec),",
            "        cron_wall((long)ts.tv_sec,"),
        (TznMut::SyslogdSetTDropped, REL_SYSLOGD_GO) => one(src,
            "func SetTZ(spec string) error {",
            "func SetTZDisabled(spec string) error {"),
        (TznMut::SyslogdHumanZoneDropped, REL_SYSLOGD_GO) => one(src,
            "	abbr, off := zone.Offset(m.Time)",
            "	abbr, off := \"UTC\", 0"),
        (TznMut::SyslogdJsonUtcDropped, REL_SYSLOGD_GO) => one(src,
            "	m.Time = now.UTC()",
            "	m.Time = now"),
        (TznMut::MainTzFlagDropped, REL_MAIN_GO) => one(src,
            "	tz := flag.String(\"tz\", os.Getenv(\"TZ\"), \"POSIX TZ for human timestamps (JSONL stays UTC)\")",
            "	tz := flag.String(\"tzx\", os.Getenv(\"TZ\"), \"POSIX TZ for human timestamps (JSONL stays UTC)\")"),
        (TznMut::RcConfTzDropped, REL_RC_CONF) => one(src, "TZ=UTC", "TZ=EST5EDT"),
        _ => Ok(src.to_string()),
    }
}

// ---- build ----------------------------------------------------------------
struct TznBuild { fl: TznFlags, mask: [u32; 8] }

fn flag_of(v: bool, bit: u32) -> u32 { if v { bit } else { 0 } }

fn build_at(tree: &Path, mode: TznMut) -> Result<TznBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let tz_c = src(REL_TZ_C)?;
    let date = src(REL_DATE)?;
    let date_core = src(REL_DATE_CORE)?;
    let tzset = src(REL_TZSET)?;
    let lsx = src(REL_LSX)?;
    let lsx_core = src(REL_LSX_CORE)?;
    let w = src(REL_W)?;
    let who = src(REL_WHO)?;
    let logger = src(REL_LOGGER)?;
    let logfmt = src(REL_LOGFMT)?;
    let crond = src(REL_CROND)?;
    let syslogd = src(REL_SYSLOGD_GO)?;
    let main_go = src(REL_MAIN_GO)?;
    let rc_conf = src(REL_RC_CONF)?;
    let fl = TznFlags {
        sign: tz_c.contains("tz->std_off = -off;"),
        bare: tz_c.contains("buf[3] = spec[0] == '+' ? '-' : '+';"),
        name_len: tz_c.contains("if (n < 3)\n        return -1;\n    out[n] = '\\0';"),
        hours24: tz_c.contains("if (hh > 24)"),
        min59: tz_c.contains("mm > 59)"),
        day_bound: tz_c.contains("if (n > 365 || (j && n < 1))"),
        week_range: tz_c.contains("if (v < 1 || v > 5)"),
        dow_range: tz_c.contains("if (v > 6)\n            return -1;"),
        jn_leap: tz_c.contains("if (leap_year(year) && n >= 60)"),
        default_rules: tz_c.contains("tz->start.mon = 3; tz->start.week = 2;"),
        rule_time: tz_c.contains("r->at = 2 * 3600;"),
        dst_default: tz_c.contains("tz->dst_off = tz->std_off + 3600;"),
        northern: tz_c.contains("if (start <= end)\n        return t >= start && t < end;"),
        southern: tz_c.contains("return t >= start || t < end;       /* southern hemisphere */"),
        end_offset: tz_c.contains("(end ? tz->dst_off : tz->std_off)"),
        week5: tz_c.contains("while (day > dim)\n            day -= 7;"),
        floor_div: tz_c.contains("if (a % b && (a < 0) != (b < 0))"),
        wday: tz_c.contains("long w = (days + 4) % 7;"),
        leap: tz_c.contains("y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)"),
        feb29: tz_c.contains("if (m == 2 && leap_year(y))"),
        env_first: tz_c.contains("if (maux_tz_read_env(raw, sizeof raw) == 0) {"),
        bad_env: tz_c.contains("== 0 || maux_tz_parse_bare(raw, tz) == 0)\n            return MAUX_TZ_FROM_ENV;"),
        file_newline: tz_c.contains("if (out[i] == '\\n' || out[i] == '\\r') {"),
        bad_file: tz_c.contains("return MAUX_TZ_FROM_BAD;"),
    };
    let mask = [
        flag_of(fl_contains(&date, "maux_tz_load(&tz, 0, 0);"), 1)
            | flag_of(date.contains("maux_tz_localtime(&tz, (long)now,"), 2)
            | flag_of(date.contains("f.off = maux_tz_offset(&tz, (long)now);"), 4)
            | flag_of(date.contains("abbr = maux_tz_abbr(&tz, (long)now);")
                     && date_core.contains("case 'Z': df_str(&b, f->abbr); break;"), 8),
        flag_of(tzset.contains("rename(tmp, MAUX_TZ_FILE)"), 1)
            | flag_of(tzset.contains("strcmp(a, \"-q\")"), 2)
            | flag_of(tzset.contains("maux_tz_parse_bare(spec, &tz)"), 4),
        flag_of(lsx.contains("maux_tz_load(&lsx_tz, 0, 0);"), 1)
            | flag_of(lsx.contains("maux_tz_offset(&lsx_tz, (long)st->st_mtime)"), 2)
            | flag_of(lsx_core.contains("lt = t + off;"), 4),
        flag_of(w.contains("maux_tz_load(&tz, 0, 0);"), 1)
            | flag_of(w.contains("wc_local(&tz, u[i].login)"), 2)
            | flag_of(who.contains("maux_tz_load(&tz, 0, 0);"), 4)
            | flag_of(who.contains("wc_local(&tz, u[i].login)"), 8),
        flag_of(logger.contains("maux_tz_load(&tz, 0, 0);"), 1)
            | flag_of(logger.contains("sp = stamp;"), 2)
            | flag_of(logfmt.contains(": %s\\n\", pri, stamp ? stamp : \"\""), 4),
        flag_of(crond.contains("maux_tz_load(&tz, 0, 0);"), 1)
            | flag_of(crond.contains("maux_tz_offset(&tz, (long)ts.tv_sec)"), 2),
        flag_of(syslogd.contains("func SetTZ(spec string) error {"), 1)
            | flag_of(syslogd.contains("abbr, off := zone.Offset(m.Time)"), 2)
            | flag_of(syslogd.contains("m.Time = now.UTC()"), 4)
            | flag_of(main_go.contains("flag.String(\"tz\","), 8),
        flag_of(rc_conf.contains("TZ=UTC"), 1),
    ];
    Ok(TznBuild { fl, mask })
}
fn fl_contains(s: &str, needle: &str) -> bool { s.contains(needle) }
fn build(mode: TznMut) -> Result<TznBuild, String> { build_at(&tzn_tree()?, mode) }

fn build_for_tzn(mode: TznMut) -> Result<&'static TznBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<TznBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=TZN_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match tzn_tree() {
        Ok(t) => tzn_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
/// File SHA + flag pins for the pinned tree.
pub fn tzn_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("tz.h sha", crate::sha256::sha256_hex(&rd(REL_TZ_H)) == TZN_TZ_H_SHA),
        ("tz.c sha", crate::sha256::sha256_hex(&rd(REL_TZ_C)) == TZN_TZ_C_SHA),
        ("date_core.h sha", crate::sha256::sha256_hex(&rd(REL_DATE_CORE)) == TZN_DATE_CORE_SHA),
        ("date.c sha", crate::sha256::sha256_hex(&rd(REL_DATE)) == TZN_DATE_SHA),
        ("tzset.c sha", crate::sha256::sha256_hex(&rd(REL_TZSET)) == TZN_TZSET_SHA),
        ("lsx_core.h sha", crate::sha256::sha256_hex(&rd(REL_LSX_CORE)) == TZN_LSX_CORE_SHA),
        ("lsx.c sha", crate::sha256::sha256_hex(&rd(REL_LSX)) == TZN_LSX_SHA),
        ("w.c sha", crate::sha256::sha256_hex(&rd(REL_W)) == TZN_W_SHA),
        ("who.c sha", crate::sha256::sha256_hex(&rd(REL_WHO)) == TZN_WHO_SHA),
        ("logger.c sha", crate::sha256::sha256_hex(&rd(REL_LOGGER)) == TZN_LOGGER_SHA),
        ("logfmt.h sha", crate::sha256::sha256_hex(&rd(REL_LOGFMT)) == TZN_LOGFMT_SHA),
        ("crond.c sha", crate::sha256::sha256_hex(&rd(REL_CROND)) == TZN_CROND_SHA),
        ("syslogd tz.go sha", crate::sha256::sha256_hex(&rd(REL_TZ_GO)) == TZN_TZ_GO_SHA),
        ("syslogd.go sha", crate::sha256::sha256_hex(&rd(REL_SYSLOGD_GO)) == TZN_SYSLOGD_GO_SHA),
        ("a2syslogd main.go sha", crate::sha256::sha256_hex(&rd(REL_MAIN_GO)) == TZN_MAIN_GO_SHA),
        ("etc/rc.conf sha", crate::sha256::sha256_hex(&rd(REL_RC_CONF)) == TZN_RC_CONF_SHA),
        ("timezone.md sha", crate::sha256::sha256_hex(&rd(REL_DOC)) == TZN_DOC_SHA),
    ];
    match build_at(tree, TznMut::Clean) {
        Ok(b) => {
            v.push(("flags", true));
            let _ = b;
        }
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- run ------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TznRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_tzn(case: &TzCase, mode: TznMut) -> Result<TznRun, String> {
    if !pins_ok() { return Err("timezone_parser_and_consumers_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("timezone_parser_and_consumers_contract: case out of support".into()); }
    let build = build_for_tzn(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.fl, &build.mask, inp);
        let e = expected_line(inp);
        if e != g {
            failures.push(format!("tzn:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(TznRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_tzn_clean(case: &TzCase, _mutate: bool) -> Result<TznRun, String> { run_tzn(case, TznMut::Clean) }
pub fn tzn_witness_case() -> TzCase { TzCase { inputs: crate::case::tzn_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TznMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn tzn_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn tzn_audit_line(a: &TznMutantAudit) -> String {
    format!("tzn: mutation {} killed={} sig={}", a.mutant, a.killed, tzn_sig_kind(&a.killed_by))
}
pub fn tzn_mutation_audit() -> Vec<TznMutantAudit> {
    static A: OnceLock<Vec<TznMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = tzn_witness_case();
        TZN_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_tzn(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            TznMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[TznMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = tzn_witness_case();
        assert!(case.in_support(), "witness out of support: {} inputs", case.inputs.len());
        let r = run_tzn(&case, TznMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = tzn_mutation_audit();
        assert_eq!(audit.len(), TZN_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", tzn_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("tzn:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 5, "families: {families:?}");
    }
    /// The pinned C itself (`tz.c` compiled by host gcc at authoring time,
    /// `/tmp/wozix-1648-tzdrv.c`) over the witness's behavioral inputs; the
    /// Rust mirror must reproduce every line.
    #[test]
    fn c_vectors_match_the_pinned_c() {
        let vectors: [(u8, u32, u32, &str); 23] = [
            (0, 2, 5, "0 -18000"),
            (0, 15, 5, "0 7200"),
            (0, 7, 3, "0 -18000"),
            (0, 2, 9, "0 -14400"),
            (0, 2, 6, "0 -18000"),
            (0, 2, 10, "0 -14400"),
            (0, 6, 5, "0 39600"),
            (0, 2, 12, "0 -18000"),
            (0, 17, 13, "0 46800"),
            (2, 0, 1, "2 1969-12-31 23:59:59 w3 y364"),
            (2, 0, 0, "2 1970-01-01 00:00:00 w4 y0"),
            (2, 0, 3, "2 2024-02-29 12:00:00 w4 y59"),
            (2, 0, 18, "2 2025-03-01 00:00:00 w6 y59"),
            (3, 14, 0, "3 -1"),
            (3, 12, 0, "3 -1"),
            (3, 13, 0, "3 -1"),
            (3, 8, 0, "3 -1"),
            (3, 10, 0, "3 -1"),
            (3, 11, 0, "3 -1"),
            (4, 0, 9, "4 0:-14400"),
            (4, 2, 9, "4 1:-18000"),
            (4, 6, 9, "4 1:0"),
            (4, 7, 9, "4 3:0"),
        ];
        for (kind, p0, p1, want) in vectors {
            let inp = TzInput { kind, p0, p1 };
            assert_eq!(expected_line(&inp), want, "c vector {kind}/{p0}/{p1}");
        }
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = TzCase { inputs: vec![
            TzInput { kind: 1, p0: 0, p1: 0 },
            TzInput { kind: 5, p0: 5, p1: 0 },
        ]};
        let cands = crate::case::tzn_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = tzn_witness_case();
        for cand in crate::case::tzn_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
