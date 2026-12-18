//! ROCK Slice 134 `time_cmd_and_offload_switch_contract` (A2-1655): pin
//! A2-1645 (`d836df5a`, `feat/a2-1645-time-no-offload`).  Deterministic,
//! HOST/model-only coverage of `/bin/time` and the global
//! `WOZIX_NO_OFFLOAD` switch:
//!
//! * `time_core.h`: the wrap-safe 60 Hz tick -> centisecond conversion
//!   (`(t/60)*100 + (t%60)*100/60`), `S.CC` formatting (zero second,
//!   two digits) and the `time -p` three-line vs concise one-line render
//!   with the clean small-cap failure;
//! * `time.c`: option parsing (`-p`, `--`, `-h`/`--help` -> 0, unknown
//!   option -> 2, no command -> 2), the stat()-based PATH search deciding
//!   127 (missing) vs 126 (found but not startable), the exit-status
//!   forwarding (WEXITSTATUS, `0x80|signo`, else 1), the child CPU-tick
//!   sampling (`SYS_KSTAT` op 1) and the `maux_poll(0, tick + 1)` wait;
//! * `offload.h`/`offload.c`: the exact-match env semantics
//!   (`WOZIX_NO_OFFLOAD=1` and `WOZIX_OFFLOAD=0` disable; anything else,
//!   including empty/unset, leaves offload on) read fresh every call;
//! * the wiring: `random.c`'s offer gate, `resolve_cogs.c`'s fail-closed
//!   paths and the sha256sum CoGS-HASH offer gate in the pinned sbase
//!   patch 0008.
//!
//! Every mutation is an anchored edit of the pinned tree; each must be
//! killed by a model-line mismatch (`sig=tsw:line*`), never by a struct
//! pin or a build error.

use crate::case::{TsCase, TsInput};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;
#[cfg(test)]
use std::collections::BTreeSet;

pub const TSW_REV: &str = "d836df5a1e4e2e29cc2ae816fa9b3e199cf80671";
pub const TSW_TIME_CORE_SHA: &str = "3a7433d7dafcb896531150eff669236cbfec74284bbef4dbb8f3221b939c4bfb";
pub const TSW_TIME_C_SHA: &str = "a01577fa2d7e170e684fc5b948bc051fa0c08efb4cdf16a8821dd86be8aa0f28";
pub const TSW_OFFLOAD_H_SHA: &str = "61561f06922fca0290b65b07006f1d5d85c3f1e9f7982ee444a7a1b1d9bec9db";
pub const TSW_OFFLOAD_C_SHA: &str = "cc7abe6f01e9feb2b8c719445f3bdc0c26ea4b6417bed680ef6e7f50e7bbf084";
pub const TSW_RANDOM_SHA: &str = "fc5c62df98d4ede3cd75f92558cdebd4f9769ae3629b4cbb872130c338d7ca47";
pub const TSW_RESOLVE_SHA: &str = "ca31e725096fdd5ade71b91f49f6696c98cd63270dc196674b6e2b1b4928788c";
pub const TSW_PATCH_SHA: &str = "a19fe982b84ab6af3ef4673d1b2a76eb4015160436b35eb4e27b06e05e260478";

const REL_TIME_CORE: &str = "apps/maux/time_core.h";
const REL_TIME_C: &str = "apps/maux/time.c";
const REL_OFFLOAD_H: &str = "sdk/maux/include/offload.h";
const REL_OFFLOAD_C: &str = "sdk/maux/common/offload.c";
const REL_RANDOM: &str = "sdk/maux/common/random.c";
const REL_RESOLVE: &str = "sdk/maux/common/resolve_cogs.c";
const REL_PATCH: &str = "ports/sbase/patches/0008-sha256sum-cogs-hash-fallback.patch";

fn tsw_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: REL_TIME_CORE, sha: TSW_TIME_CORE_SHA },
        PinFile { rel: REL_TIME_C, sha: TSW_TIME_C_SHA },
        PinFile { rel: REL_OFFLOAD_H, sha: TSW_OFFLOAD_H_SHA },
        PinFile { rel: REL_OFFLOAD_C, sha: TSW_OFFLOAD_C_SHA },
        PinFile { rel: REL_RANDOM, sha: TSW_RANDOM_SHA },
        PinFile { rel: REL_RESOLVE, sha: TSW_RESOLVE_SHA },
        PinFile { rel: REL_PATCH, sha: TSW_PATCH_SHA },
    ]
}
fn tsw_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_TSW_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1645")); }
    cands.push(root);
    cands
}
/// Resolve the pinned A2-1645 tree (env override, sibling `a2-1645`, this
/// worktree, else strict git-object materialization at `TSW_REV`).
pub fn tsw_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&tsw_candidates(), TSW_REV, &tsw_files())
}

// ---- the model ------------------------------------------------------------
#[derive(Clone, Copy)]
pub struct TswFlags {
    // time_core.h
    pub cs_sec_mul: bool,
    pub cs_frac_mul: bool,
    pub cs_add: bool,
    pub fmt_zero: bool,
    pub fmt_tens: bool,
    pub fmt_dot: bool,
    pub render_posix_nl: bool,
    pub render_concise_sys: bool,
    pub render_cap: bool,
    // time.c
    pub time_help: bool,
    pub time_p_flag: bool,
    pub time_sep: bool,
    pub time_unknown: bool,
    pub time_missing_rc: bool,
    pub time_usage_rc: bool,
    pub time_missing_swap: bool,
    pub time_signal: bool,
    pub time_exit_code: bool,
    pub time_user_ticks: bool,
    pub time_poll_plus1: bool,
    pub time_kstat_zero: bool,
    pub time_path_bin: bool,
    pub time_slash_search: bool,
    pub time_errno_nonenoent: bool,
    // offload.c
    pub off_no_digit: bool,
    pub off_off_digit: bool,
    pub off_default: bool,
    pub off_prefix_match: bool,
    pub off_no_env: bool,
    pub off_off_env: bool,
    // wiring probes
    pub wire_rand: bool,
    pub wire_resolve_a: bool,
    pub wire_resolve_b: bool,
    pub wire_patch: bool,
}
impl TswFlags {
    pub fn clean() -> Self {
        Self {
            cs_sec_mul: true, cs_frac_mul: true, cs_add: true,
            fmt_zero: true, fmt_tens: true, fmt_dot: true,
            render_posix_nl: true, render_concise_sys: true, render_cap: true,
            time_help: true, time_p_flag: true, time_sep: true, time_unknown: true,
            time_missing_rc: true, time_usage_rc: true, time_missing_swap: true,
            time_signal: true, time_exit_code: true, time_user_ticks: true,
            time_poll_plus1: true, time_kstat_zero: true, time_path_bin: true,
            time_slash_search: true, time_errno_nonenoent: true,
            off_no_digit: true, off_off_digit: true, off_default: true,
            off_prefix_match: true, off_no_env: true, off_off_env: true,
            wire_rand: true, wire_resolve_a: true, wire_resolve_b: true, wire_patch: true,
        }
    }
}

/// `tc_cs`: centiseconds between two 60 Hz tick samples (u32 lanes, so a
/// counter wrap is an unsigned subtraction).
fn tc_cs(end: u32, start: u32, f: &TswFlags) -> u32 {
    let t = end.wrapping_sub(start);
    let sec = (t / 60).wrapping_mul(if f.cs_sec_mul { 100 } else { 10 });
    let frac = (t % 60).wrapping_mul(if f.cs_frac_mul { 100 } else { 10 }) / 60;
    if f.cs_add { sec.wrapping_add(frac) } else { sec.wrapping_sub(frac) }
}

/// `tc_fmt`: "S.CC" (two decimals).
fn tc_fmt(cs: u32, f: &TswFlags) -> String {
    let mut tmp: Vec<char> = Vec::new();
    let mut sec = cs / 100;
    let frac = cs % 100;
    if !f.fmt_zero && sec == 0 {
        // leave the seconds empty
    } else if sec == 0 {
        tmp.push('0');
    } else {
        while sec > 0 {
            tmp.push(char::from_digit(sec % 10, 10).unwrap());
            sec /= 10;
        }
        tmp.reverse();
    }
    let mut out: String = tmp.into_iter().collect();
    out.push(if f.fmt_dot { '.' } else { ',' });
    out.push(char::from_digit((frac / if f.fmt_tens { 10 } else { 1 }) % 10, 10).unwrap());
    out.push(char::from_digit(frac % 10, 10).unwrap());
    out
}

/// `tc_render`: the report text, or "" when the cap is too small.
fn tc_render(real: u32, user: u32, sys: u32, posix: bool, cap: u32, f: &TswFlags) -> String {
    let r = tc_fmt(real, f);
    let u = tc_fmt(user, f);
    let s = tc_fmt(sys, f);
    let text = if posix {
        let nl = if f.render_posix_nl { "\n" } else { " " };
        format!("real {r}{nl}user {u}{nl}sys {s}")
    } else {
        let sys_sep = if f.render_concise_sys { "  sys " } else { "  xyz " };
        format!("real {r}  user {u}{sys_sep}{s}")
    };
    let need = text.chars().count() as u32 + 1;
    if f.render_cap && (need > 56 || need > cap) { return String::new(); }
    text
}

/// The clean env semantics of `maux_offload_enabled` for one env pair:
/// (WOZIX_NO_OFFLOAD, WOZIX_OFFLOAD) as raw strings or None.
fn offload_enabled(no: Option<&str>, off: Option<&str>, f: &TswFlags) -> bool {
    let is_exact = |v: Option<&str>, digit: u8, prefix: bool| -> bool {
        match v {
            Some(v) => {
                let b = v.as_bytes();
                if b.is_empty() { return false; }
                if prefix { b[0] == digit } else { b[0] == digit && b.len() == 1 }
            }
            None => false,
        }
    };
    if f.off_no_env && is_exact(no, if f.off_no_digit { b'1' } else { b'2' }, !f.off_prefix_match) {
        return false;
    }
    if f.off_off_env && is_exact(off, if f.off_off_digit { b'0' } else { b'1' }, !f.off_prefix_match) {
        return false;
    }
    f.off_default
}

// ---- the CLI scenarios ----------------------------------------------------
/// A tiny filesystem/PATH model: a scenario names the argv, the PATH value
/// (`None` = unset) and one classification fact per operand candidate.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FsClass { Missing, NoExec, Exe, Sig, ExitNo }
#[derive(Clone, Copy, Debug)]
pub struct Scenario {
    pub argv: &'static [&'static str],
    pub path: Option<&'static str>,
    /// What the first candidate that the search reaches is (see fs_class).
    pub fs: FsClass,
    /// Applies when `fs == ExitNo`: the child's exit code.
    pub code: i32,
}
pub const TSW_SCENARIOS: [Scenario; 15] = [
    Scenario { argv: &["time", "-h"], path: None, fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "--help"], path: None, fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "-p", "true"], path: Some("/bin"), fs: FsClass::Exe, code: 0 },
    Scenario { argv: &["time", "-p", "false"], path: Some("/bin"), fs: FsClass::ExitNo, code: 1 },
    Scenario { argv: &["time", "nonexistent"], path: Some("/bin"), fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "/bin/noexec"], path: None, fs: FsClass::NoExec, code: 0 },
    Scenario { argv: &["time", "--", "-p"], path: Some("/bin"), fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "-x"], path: Some("/bin"), fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time"], path: None, fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "sig9"], path: Some("/bin"), fs: FsClass::Sig, code: 9 },
    Scenario { argv: &["time", "-p"], path: None, fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "code3"], path: Some("/bin"), fs: FsClass::ExitNo, code: 3 },
    Scenario { argv: &["time", "denied"], path: Some("/usr/lib"), fs: FsClass::Missing, code: 0 },
    Scenario { argv: &["time", "/bin/true"], path: None, fs: FsClass::Exe, code: 0 },
    Scenario { argv: &["time", "true"], path: None, fs: FsClass::Exe, code: 0 },
];
/// The `FsClass` reached for scenario `i` under the flags: the slash and
/// PATH/default-dir decisions can route the search to a different fact.
fn scenario_fs(i: usize, f: &TswFlags) -> FsClass {
    let sc = TSW_SCENARIOS[i];
    // The command is the first non-option operand after time's own options.
    let cmd: &str = sc.argv.last().unwrap();
    if cmd.starts_with('-') || cmd == "time" {
        // no command reaches spawn
        return FsClass::Missing;
    }
    if cmd.contains('/') && f.time_slash_search {
        return sc.fs;
    }
    if !cmd.contains('/') {
        // PATH search: the default dir when PATH is unset/empty.
        match sc.path {
            None => {
                if cmd == "true" && f.time_path_bin { FsClass::Exe } else { FsClass::Missing }
            }
            Some(_) => sc.fs,
        }
    } else {
        // a slash command routed through the PATH search by the mutation
        FsClass::Missing
    }
}
fn run_scenario(i: usize, f: &TswFlags) -> (i32, u32, u32) {
    let argv = TSW_SCENARIOS[i].argv;
    if f.time_help {
        for a in &argv[1..] {
            if !a.starts_with('-') || *a == "--" { break; }
            if *a == "--help" || *a == "-h" { return (0, 0, 0); }
        }
    }
    let mut posix = false;
    let mut sep = false;
    let mut idx = 1usize;
    while idx < argv.len() {
        let a = argv[idx];
        if !sep && a == "-p" && f.time_p_flag {
            posix = true;
        } else if !sep && a == "--" && f.time_sep {
            sep = true;
        } else if !sep && a.starts_with('-') && a.len() > 1
            && (f.time_unknown || a.as_bytes()[1] == b'\0') {
            return (if f.time_usage_rc { 2 } else { 3 }, 0, 0);
        } else {
            break;
        }
        idx += 1;
    }
    if idx >= argv.len() {
        return (if f.time_missing_rc { 2 } else { 0 }, 0, 0);
    }
    let _ = posix;
    let fs = scenario_fs(i, f);
    let mut rc = match fs {
        FsClass::Missing => {
            if f.time_missing_swap { 127 } else { 126 }
        }
        FsClass::NoExec | FsClass::Sig | FsClass::Exe | FsClass::ExitNo => {
            if f.time_missing_swap { 126 } else { 127 }
        }
    };
    match fs {
        FsClass::Exe => rc = 0,
        FsClass::ExitNo => rc = if f.time_exit_code { TSW_SCENARIOS[i].code } else { 0 },
        FsClass::Sig => rc = if f.time_signal { 0x80 | TSW_SCENARIOS[i].code } else { TSW_SCENARIOS[i].code },
        FsClass::NoExec => {
            rc = if f.time_errno_nonenoent { 126 } else { 127 };
        }
        FsClass::Missing => {
            if i == 12 && f.time_errno_nonenoent {
                // a non-ENOENT stat failure was saved by the search
                rc = 126;
            }
        }
    }
    let ticks = if f.time_user_ticks && f.time_kstat_zero { 7 } else { 0 };
    let base = if f.time_poll_plus1 { 1 } else { 0 };
    (rc, ticks, base)
}

// ---- case model -----------------------------------------------------------
fn model_line(f: &TswFlags, mask: &[u32; 4], inp: &TsInput) -> String {
    match inp.kind {
        0 => {
            let (end, start) = TSW_TICKS[inp.p0 as usize];
            format!("0 {}", tc_cs(end, start, f))
        }
        1 => format!("1 {}", tc_fmt(TSW_CS[inp.p0 as usize], f)),
        2 => {
            let r = TSW_CS[inp.p0 as usize];
            let u = TSW_CS[inp.p1 as usize];
            let s = TSW_CS[inp.p2 as usize];
            let out = tc_render(r, u, s, inp.p3 == 1, TSW_CAPS[inp.p4 as usize], f);
            format!("2 {:?}", out)
        }
        3 => {
            let (rc, ticks, base) = run_scenario(inp.p0 as usize, f);
            format!("3 {rc} u{ticks} p{base}")
        }
        4 => {
            let (no, off) = TSW_ENV[inp.p0 as usize];
            let no = if no == "!" { None } else { Some(no) };
            let off = if off == "!" { None } else { Some(off) };
            format!("4 {}", if offload_enabled(no, off, f) { 1 } else { 0 })
        }
        _ => format!("5 {}", mask[inp.p0 as usize]),
    }
}
/// Tick pairs: exact seconds, sub-second fractions and a u32 counter wrap.
pub const TSW_TICKS: [(u32, u32); 8] = [
    (0, 0),
    (60, 0),
    (90, 0),
    (30, 0),
    (5, 4_294_967_290),
    (100, 65_500),
    (3_600, 0),
    (4_294_967_295, 0),
];
/// Centisecond values: zero, single digits, 1 s, 60.99 s and a large sum.
pub const TSW_CS: [u32; 8] = [0, 7, 50, 100, 6099, 359_999, 4_000_000, 4_294_967_295];
/// Cap values: exactly the POSIX need (49+1), one short, generous, zero.
pub const TSW_CAPS: [u32; 5] = [50, 49, 64, 0, 12];
/// `(WOZIX_NO_OFFLOAD, WOZIX_OFFLOAD)` raw values; "!" = unset.
pub const TSW_ENV: [(&str, &str); 8] = [
    ("!", "!"),
    ("1", "!"),
    ("0", "!"),
    ("10", "!"),
    ("2", "0"),
    ("!", "0"),
    ("!", "00"),
    ("true", "false"),
];
fn full_masks() -> [u32; 4] { [0x7, 0x1, 0x3F, 0x1] }

fn expected_line(inp: &TsInput) -> String {
    model_line(&TswFlags::clean(), &full_masks(), inp)
}

// ---- mutations ------------------------------------------------------------
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TswMut {
    Clean,
    CsSecMulDropped, CsFracMulDropped, CsAddDropped,
    FmtZeroDropped, FmtTensDropped, FmtDotDropped,
    RenderPosixNlDropped, RenderConciseSysDropped, RenderCapDropped,
    TimeHelpDropped, TimePFlagDropped, TimeSepDropped, TimeUnknownDropped,
    TimeMissingRcDropped, TimeUsageRcDropped, TimeMissingSwapDropped,
    TimeSignalDropped, TimeExitDropped, TimeUserTickDropped,
    TimePollPlusOneDropped, TimeKstatDropped, TimePathDropped,
    TimeSlashDropped, TimeErrnoDropped,
    OffNoDigitDropped, OffOffDigitDropped, OffDefaultDropped,
    OffPrefixDropped, OffNoEnvDropped, OffOffEnvDropped,
    RandGateDropped, ResolveFailClosedDropped, ResolveInstallDropped, ShaPatchGateDropped,
}
pub const TSW_MUTATIONS: [TswMut; 34] = [
    TswMut::CsSecMulDropped, TswMut::CsFracMulDropped, TswMut::CsAddDropped,
    TswMut::FmtZeroDropped, TswMut::FmtTensDropped, TswMut::FmtDotDropped,
    TswMut::RenderPosixNlDropped, TswMut::RenderConciseSysDropped, TswMut::RenderCapDropped,
    TswMut::TimeHelpDropped, TswMut::TimePFlagDropped, TswMut::TimeSepDropped, TswMut::TimeUnknownDropped,
    TswMut::TimeMissingRcDropped, TswMut::TimeUsageRcDropped, TswMut::TimeMissingSwapDropped,
    TswMut::TimeSignalDropped, TswMut::TimeExitDropped, TswMut::TimeUserTickDropped,
    TswMut::TimePollPlusOneDropped, TswMut::TimeKstatDropped, TswMut::TimePathDropped,
    TswMut::TimeSlashDropped, TswMut::TimeErrnoDropped,
    TswMut::OffNoDigitDropped, TswMut::OffOffDigitDropped, TswMut::OffDefaultDropped,
    TswMut::OffPrefixDropped, TswMut::OffNoEnvDropped, TswMut::OffOffEnvDropped,
    TswMut::RandGateDropped, TswMut::ResolveFailClosedDropped, TswMut::ResolveInstallDropped,
    TswMut::ShaPatchGateDropped,
];
impl TswMut {
    pub fn tag(self) -> &'static str {
        match self {
            TswMut::Clean => "clean",
            TswMut::CsSecMulDropped => "CsSecMulDropped",
            TswMut::CsFracMulDropped => "CsFracMulDropped",
            TswMut::CsAddDropped => "CsAddDropped",
            TswMut::FmtZeroDropped => "FmtZeroDropped",
            TswMut::FmtTensDropped => "FmtTensDropped",
            TswMut::FmtDotDropped => "FmtDotDropped",
            TswMut::RenderPosixNlDropped => "RenderPosixNlDropped",
            TswMut::RenderConciseSysDropped => "RenderConciseSysDropped",
            TswMut::RenderCapDropped => "RenderCapDropped",
            TswMut::TimeHelpDropped => "TimeHelpDropped", TswMut::TimePFlagDropped => "TimePFlagDropped",
            TswMut::TimeSepDropped => "TimeSepDropped",
            TswMut::TimeUnknownDropped => "TimeUnknownDropped",
            TswMut::TimeMissingRcDropped => "TimeMissingRcDropped",
            TswMut::TimeUsageRcDropped => "TimeUsageRcDropped",
            TswMut::TimeMissingSwapDropped => "TimeMissingSwapDropped",
            TswMut::TimeSignalDropped => "TimeSignalDropped",
            TswMut::TimeExitDropped => "TimeExitDropped",
            TswMut::TimeUserTickDropped => "TimeUserTickDropped",
            TswMut::TimePollPlusOneDropped => "TimePollPlusOneDropped",
            TswMut::TimeKstatDropped => "TimeKstatDropped",
            TswMut::TimePathDropped => "TimePathDropped",
            TswMut::TimeSlashDropped => "TimeSlashDropped",
            TswMut::TimeErrnoDropped => "TimeErrnoDropped",
            TswMut::OffNoDigitDropped => "OffNoDigitDropped",
            TswMut::OffOffDigitDropped => "OffOffDigitDropped",
            TswMut::OffDefaultDropped => "OffDefaultDropped",
            TswMut::OffPrefixDropped => "OffPrefixDropped",
            TswMut::OffNoEnvDropped => "OffNoEnvDropped",
            TswMut::OffOffEnvDropped => "OffOffEnvDropped",
            TswMut::RandGateDropped => "RandGateDropped",
            TswMut::ResolveFailClosedDropped => "ResolveFailClosedDropped",
            TswMut::ResolveInstallDropped => "ResolveInstallDropped",
            TswMut::ShaPatchGateDropped => "ShaPatchGateDropped",
        }
    }
    pub fn family(self) -> &'static str {
        match self {
            TswMut::Clean => "clean",
            TswMut::CsSecMulDropped | TswMut::CsFracMulDropped | TswMut::CsAddDropped
            | TswMut::FmtZeroDropped | TswMut::FmtTensDropped | TswMut::FmtDotDropped
            | TswMut::RenderPosixNlDropped | TswMut::RenderConciseSysDropped
            | TswMut::RenderCapDropped => "time_core",
            TswMut::TimeHelpDropped | TswMut::TimePFlagDropped | TswMut::TimeSepDropped | TswMut::TimeUnknownDropped
            | TswMut::TimeMissingRcDropped | TswMut::TimeUsageRcDropped
            | TswMut::TimeMissingSwapDropped | TswMut::TimeSignalDropped
            | TswMut::TimeExitDropped | TswMut::TimeUserTickDropped
            | TswMut::TimePollPlusOneDropped | TswMut::TimeKstatDropped
            | TswMut::TimePathDropped | TswMut::TimeSlashDropped
            | TswMut::TimeErrnoDropped => "time_cli",
            TswMut::OffNoDigitDropped | TswMut::OffOffDigitDropped | TswMut::OffDefaultDropped
            | TswMut::OffPrefixDropped | TswMut::OffNoEnvDropped | TswMut::OffOffEnvDropped => "offload",
            TswMut::RandGateDropped | TswMut::ResolveFailClosedDropped
            | TswMut::ResolveInstallDropped | TswMut::ShaPatchGateDropped => "wiring",
        }
    }
    fn index(self) -> usize {
        if self == TswMut::Clean { return 0; }
        TSW_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

pub fn mutated(mode: TswMut, rel: &str, src: &str) -> Result<String, String> {
    match (mode, rel) {
        (TswMut::Clean, _) => Ok(src.to_string()),
        (TswMut::CsSecMulDropped, REL_TIME_CORE) => one(src,
            "    return (t / 60u) * 100u + (t % 60u) * 100u / 60u;",
            "    return (t / 60u) * 10u + (t % 60u) * 100u / 60u;"),
        (TswMut::CsFracMulDropped, REL_TIME_CORE) => one(src,
            "    return (t / 60u) * 100u + (t % 60u) * 100u / 60u;",
            "    return (t / 60u) * 100u + (t % 60u) * 10u / 60u;"),
        (TswMut::CsAddDropped, REL_TIME_CORE) => one(src,
            "    return (t / 60u) * 100u + (t % 60u) * 100u / 60u;",
            "    return (t / 60u) * 100u - (t % 60u) * 100u / 60u;"),
        (TswMut::FmtZeroDropped, REL_TIME_CORE) => one(src,
            "    if (sec == 0)\n        tmp[n++] = '0';",
            "    if (sec == 0)\n        ;"),
        (TswMut::FmtTensDropped, REL_TIME_CORE) => one(src,
            "    buf[n++] = (char)('0' + frac / 10u);",
            "    buf[n++] = (char)('0' + frac / 1u % 10u);"),
        (TswMut::FmtDotDropped, REL_TIME_CORE) => one(src,
            "    buf[n++] = '.';",
            "    buf[n++] = ',';"),
        (TswMut::RenderPosixNlDropped, REL_TIME_CORE) => one(src,
            "            parts[np++] = \"\\nuser \";\n            parts[np++] = u;\n            parts[np++] = \"\\nsys \";",
            "            parts[np++] = \" user \";\n            parts[np++] = u;\n            parts[np++] = \" sys \";"),
        (TswMut::RenderConciseSysDropped, REL_TIME_CORE) => one(src,
            "            parts[np++] = \"  sys \";",
            "            parts[np++] = \"  xyz \";"),
        (TswMut::RenderCapDropped, REL_TIME_CORE) => one(src,
            "        if (m + 1 > sizeof out || m + 1 > cap)\n            return 0;",
            "        if (m + 1 > sizeof out)\n            return 0;"),
        (TswMut::TimeHelpDropped, REL_TIME_C) => one(src,
            "    if (cli_help(argc, argv, CLI_H_PLAIN)) {",
            "    if (0) {"),
        (TswMut::TimePFlagDropped, REL_TIME_C) => one(src,
            "        if (!sep && strcmp(argv[i], \"-p\") == 0)",
            "        if (!sep && strcmp(argv[i], \"-q\") == 0)"),
        (TswMut::TimeSepDropped, REL_TIME_C) => one(src,
            "        else if (!sep && strcmp(argv[i], \"--\") == 0)",
            "        else if (!sep && strcmp(argv[i], \"-+\") == 0)"),
        (TswMut::TimeUnknownDropped, REL_TIME_C) => one(src,
            "        else if (!sep && argv[i][0] == '-' && argv[i][1] != '\\0') {",
            "        else if (!sep && argv[i][0] == '-' && argv[i][1] == '\\0') {"),
        (TswMut::TimeMissingRcDropped, REL_TIME_C) => one(src,
            "    if (i >= argc) {\n        (void)!write(2, USAGE, sizeof USAGE - 1);\n        return 2;\n    }",
            "    if (i >= argc) {\n        (void)!write(2, USAGE, sizeof USAGE - 1);\n        return 0;\n    }"),
        (TswMut::TimeUsageRcDropped, REL_TIME_C) => one(src,
            "        else if (!sep && argv[i][0] == '-' && argv[i][1] != '\\0') {\n            (void)!write(2, USAGE, sizeof USAGE - 1);\n            return 2;",
            "        else if (!sep && argv[i][0] == '-' && argv[i][1] != '\\0') {\n            (void)!write(2, USAGE, sizeof USAGE - 1);\n            return 3;"),
        (TswMut::TimeMissingSwapDropped, REL_TIME_C) => one(src,
            "        return missing ? 127 : 126;",
            "        return missing ? 126 : 127;"),
        (TswMut::TimeSignalDropped, REL_TIME_C) => one(src,
            "    if (WIFSIGNALED(st))\n        return 0x80 | WTERMSIG(st);",
            "    if (WIFSIGNALED(st))\n        return WTERMSIG(st);"),
        (TswMut::TimeExitDropped, REL_TIME_C) => one(src,
            "    if (WIFEXITED(st))\n        return WEXITSTATUS(st);",
            "    if (WIFEXITED(st))\n        return 0;"),
        (TswMut::TimeUserTickDropped, REL_TIME_C) => one(src,
            "            if (maux_kstat_proc((unsigned char)pid, &ps) == 0)\n                user_ticks = ps.cpu_ticks;",
            "            if (maux_kstat_proc((unsigned char)pid, &ps) == 0)\n                user_ticks = 0;"),
        (TswMut::TimePollPlusOneDropped, REL_TIME_C) => one(src,
            "            (void)maux_poll(0, ti.ticks + 1);",
            "            (void)maux_poll(0, ti.ticks);"),
        (TswMut::TimeKstatDropped, REL_TIME_C) => one(src,
            "            if (maux_kstat_proc((unsigned char)pid, &ps) == 0)",
            "            if (0)"),
        (TswMut::TimePathDropped, REL_TIME_C) => one(src,
            "    if ((p = getenv(\"PATH\")) == 0 || !*p)\n        p = \"/bin\";",
            "    if ((p = getenv(\"PATH\")) == 0 || !*p)\n        p = \"/usr/bin\";"),
        (TswMut::TimeSlashDropped, REL_TIME_C) => one(src,
            "    if (strchr(file, '/')) {",
            "    if (0) {"),
        (TswMut::TimeErrnoDropped, REL_TIME_C) => one(src,
            "                if (errno != ENOENT)\n                    saved = errno;",
            "                if (errno == ENOENT)\n                    saved = errno;"),
        (TswMut::OffNoDigitDropped, REL_OFFLOAD_C) => one(src,
            "    if (is_exact(getenv(\"WOZIX_NO_OFFLOAD\"), '1'))",
            "    if (is_exact(getenv(\"WOZIX_NO_OFFLOAD\"), '2'))"),
        (TswMut::OffOffDigitDropped, REL_OFFLOAD_C) => one(src,
            "    if (is_exact(getenv(\"WOZIX_OFFLOAD\"), '0'))",
            "    if (is_exact(getenv(\"WOZIX_OFFLOAD\"), '1'))"),
        (TswMut::OffDefaultDropped, REL_OFFLOAD_C) => one(src,
            "    return 1;\n}",
            "    return 0;\n}"),
        (TswMut::OffPrefixDropped, REL_OFFLOAD_C) => one(src,
            "    return v && v[0] == digit && v[1] == '\\0';",
            "    return v && v[0] == digit;"),
        (TswMut::OffNoEnvDropped, REL_OFFLOAD_C) => one(src,
            "    if (is_exact(getenv(\"WOZIX_NO_OFFLOAD\"), '1'))\n        return 0;",
            "    if (is_exact(getenv(\"WOZIX_NOX_OFFLOAD\"), '1'))\n        return 0;"),
        (TswMut::OffOffEnvDropped, REL_OFFLOAD_C) => one(src,
            "    if (is_exact(getenv(\"WOZIX_OFFLOAD\"), '0'))\n        return 0;",
            "    if (is_exact(getenv(\"WOZIX_OFFLOADX\"), '0'))\n        return 0;"),
        (TswMut::RandGateDropped, REL_RANDOM) => one(src,
            "    if (maux_offload_enabled() && cogs_aq_random_worthwhile(1, len)) {",
            "    if (cogs_aq_random_worthwhile(1, len)) {"),
        (TswMut::ResolveFailClosedDropped, REL_RESOLVE) => one(src,
            "    if (!maux_offload_enabled())\n        return -1;                      /* WOZIX_NO_OFFLOAD: fail closed */",
            "    if (0)\n        return -1;                      /* WOZIX_NO_OFFLOAD: fail closed */"),
        (TswMut::ResolveInstallDropped, REL_RESOLVE) => one(src,
            "    if (!maux_offload_enabled()) {\n        errno = ENODEV;                 /* WOZIX_NO_OFFLOAD: never install */",
            "    if (0) {\n        errno = ENODEV;                 /* WOZIX_NO_OFFLOAD: never install */"),
        (TswMut::ShaPatchGateDropped, REL_PATCH) => one(src,
            "+	if (!maux_offload_enabled())\n+		return -1;	/* WOZIX_NO_OFFLOAD=1: software path, no card I/O */\n",
            ""),
        _ => Ok(src.to_string()),
    }
}

// ---- build ----------------------------------------------------------------
struct TswBuild { f: TswFlags, mask: [u32; 4] }

fn flag_of(v: bool, bit: u32) -> u32 { if v { bit } else { 0 } }

fn build_at(tree: &Path, mode: TswMut) -> Result<TswBuild, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    let src = |rel: &str| -> Result<String, String> { mutated(mode, rel, &rd(rel)?) };
    let core = src(REL_TIME_CORE)?;
    let time_c = src(REL_TIME_C)?;
    let off_c = src(REL_OFFLOAD_C)?;
    let random = src(REL_RANDOM)?;
    let resolve = src(REL_RESOLVE)?;
    let patch = src(REL_PATCH)?;
    let f = TswFlags {
        cs_sec_mul: core.contains("(t / 60u) * 100u"),
        cs_frac_mul: core.contains("(t % 60u) * 100u / 60u"),
        cs_add: core.contains("* 100u + (t % 60u)"),
        fmt_zero: core.contains("if (sec == 0)\n        tmp[n++] = '0';"),
        fmt_tens: core.contains("'0' + frac / 10u"),
        fmt_dot: core.contains("buf[n++] = '.';"),
        render_posix_nl: core.contains("\"\\nuser \""),
        render_concise_sys: core.contains("\"  sys \""),
        render_cap: core.contains("m + 1 > cap"),
        time_help: time_c.contains("cli_help(argc, argv, CLI_H_PLAIN)"),
        time_p_flag: time_c.contains("strcmp(argv[i], \"-p\") == 0"),
        time_sep: time_c.contains("strcmp(argv[i], \"--\") == 0"),
        time_unknown: time_c.contains("argv[i][1] != '\\0'"),
        time_missing_rc: time_c.contains("if (i >= argc) {\n        (void)!write(2, USAGE, sizeof USAGE - 1);\n        return 2;"),
        time_usage_rc: time_c.contains("(void)!write(2, USAGE, sizeof USAGE - 1);\n            return 2;"),
        time_missing_swap: time_c.contains("return missing ? 127 : 126;"),
        time_signal: time_c.contains("return 0x80 | WTERMSIG(st);"),
        time_exit_code: time_c.contains("return WEXITSTATUS(st);"),
        time_user_ticks: time_c.contains("user_ticks = ps.cpu_ticks;"),
        time_poll_plus1: time_c.contains("maux_poll(0, ti.ticks + 1)"),
        time_kstat_zero: time_c.contains("maux_kstat_proc((unsigned char)pid, &ps) == 0)"),
        time_path_bin: time_c.contains("p = \"/bin\";"),
        time_slash_search: time_c.contains("if (strchr(file, '/')) {"),
        time_errno_nonenoent: time_c.contains("if (errno != ENOENT)"),
        off_no_digit: off_c.contains("is_exact(getenv(\"WOZIX_NO_OFFLOAD\"), '1')"),
        off_off_digit: off_c.contains("is_exact(getenv(\"WOZIX_OFFLOAD\"), '0')"),
        off_default: off_c.contains("return 1;\n}"),
        off_prefix_match: off_c.contains("v[1] == '\\0'"),
        off_no_env: off_c.contains("getenv(\"WOZIX_NO_OFFLOAD\")"),
        off_off_env: off_c.contains("getenv(\"WOZIX_OFFLOAD\")"),
        wire_rand: random.contains("maux_offload_enabled() && cogs_aq_random_worthwhile(1, len)"),
        wire_resolve_a: resolve.contains("if (!maux_offload_enabled())\n        return -1;"),
        wire_resolve_b: resolve.contains("if (!maux_offload_enabled()) {\n        errno = ENODEV;"),
        wire_patch: patch.contains("if (!maux_offload_enabled())\n+\t\treturn -1;"),
    };
    let mask = [
        flag_of(f.wire_rand, 1) | flag_of(f.wire_resolve_a, 2) | flag_of(f.wire_resolve_b, 4),
        flag_of(f.wire_patch, 1),
        flag_of(f.cs_sec_mul, 1) | flag_of(f.cs_frac_mul, 2) | flag_of(f.cs_add, 4)
            | flag_of(f.fmt_zero, 8) | flag_of(f.fmt_tens, 16) | flag_of(f.fmt_dot, 32),
        flag_of(f.render_cap, 1),
    ];
    Ok(TswBuild { f, mask })
}
fn build(mode: TswMut) -> Result<TswBuild, String> { build_at(&tsw_tree()?, mode) }

fn build_for_tsw(mode: TswMut) -> Result<&'static TswBuild, String> {
    static B: OnceLock<Vec<OnceLock<Result<TswBuild, String>>>> = OnceLock::new();
    let b = B.get_or_init(|| (0..=TSW_MUTATIONS.len()).map(|_| OnceLock::new()).collect());
    b[mode.index()].get_or_init(|| build(mode)).as_ref().map_err(|e| e.clone())
}
fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match tsw_tree() {
        Ok(t) => tsw_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}
pub fn tsw_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let mut v = vec![
        ("time_core.h sha", crate::sha256::sha256_hex(&rd(REL_TIME_CORE)) == TSW_TIME_CORE_SHA),
        ("time.c sha", crate::sha256::sha256_hex(&rd(REL_TIME_C)) == TSW_TIME_C_SHA),
        ("offload.h sha", crate::sha256::sha256_hex(&rd(REL_OFFLOAD_H)) == TSW_OFFLOAD_H_SHA),
        ("offload.c sha", crate::sha256::sha256_hex(&rd(REL_OFFLOAD_C)) == TSW_OFFLOAD_C_SHA),
        ("random.c sha", crate::sha256::sha256_hex(&rd(REL_RANDOM)) == TSW_RANDOM_SHA),
        ("resolve_cogs.c sha", crate::sha256::sha256_hex(&rd(REL_RESOLVE)) == TSW_RESOLVE_SHA),
        ("0008 patch sha", crate::sha256::sha256_hex(&rd(REL_PATCH)) == TSW_PATCH_SHA),
    ];
    match build_at(tree, TswMut::Clean) {
        Ok(_) => v.push(("build", true)),
        Err(e) => v.push(("build", e.is_empty())),
    }
    v
}

// ---- run ------------------------------------------------------------------
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TswRun { pub passed: bool, pub failure_signature: Option<String>, pub transcript_sha: String }

pub fn run_tsw(case: &TsCase, mode: TswMut) -> Result<TswRun, String> {
    if !pins_ok() { return Err("time_cmd_and_offload_switch_contract: source pins do not hold".into()); }
    if !case.in_support() { return Err("time_cmd_and_offload_switch_contract: case out of support".into()); }
    let build = build_for_tsw(mode)?;
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(&build.f, &build.mask, inp);
        let e = expected_line(inp);
        if e != g { failures.push(format!("tsw:line{i}:exp={e}:got={g}")); }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(TswRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_tsw_clean(case: &TsCase, _mutate: bool) -> Result<TswRun, String> { run_tsw(case, TswMut::Clean) }
pub fn tsw_witness_case() -> TsCase { TsCase { inputs: crate::case::tsw_witness_inputs() } }

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TswMutantAudit { pub mutant: String, pub family: String, pub killed: bool, pub killed_by: String }
fn tsw_sig_kind(killed_by: &str) -> String {
    if killed_by == "survived" { "survived".to_string() }
    else if killed_by.starts_with("build-error:") { "build-error".to_string() }
    else { killed_by.split(':').nth(1).unwrap_or("fail").to_string() }
}
pub fn tsw_audit_line(a: &TswMutantAudit) -> String {
    format!("tsw: mutation {} killed={} sig={}", a.mutant, a.killed, tsw_sig_kind(&a.killed_by))
}
pub fn tsw_mutation_audit() -> Vec<TswMutantAudit> {
    static A: OnceLock<Vec<TswMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = tsw_witness_case();
        TSW_MUTATIONS.iter().map(|&m| {
            let (killed, by) = match run_tsw(&case, m) {
                Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                Ok(_) => (false, "survived".to_string()),
                Err(e) => (true, format!("build-error:{e}")),
            };
            TswMutantAudit { mutant: m.tag().to_string(), family: m.family().to_string(), killed, killed_by: by }
        }).collect()
    }).clone()
}
pub fn write_audit_json(audit: &[TswMutantAudit], path: &Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = tsw_witness_case();
        assert!(case.in_support(), "witness out of support");
        let r = run_tsw(&case, TswMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = tsw_mutation_audit();
        assert_eq!(audit.len(), TSW_MUTATIONS.len());
        for a in &audit {
            eprintln!("{}", tsw_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{} build-error kill: {}", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("tsw:struct:"), "{} struct-only kill: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
    #[test]
    fn shrink_candidates_bounded_and_strict() {
        let small = TsCase { inputs: vec![
            TsInput { kind: 1, p0: 0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0 },
            TsInput { kind: 5, p0: 0, p1: 0, p2: 0, p3: 0, p4: 0, p5: 0 },
        ]};
        let cands = crate::case::tsw_shrink_candidates(&small);
        assert!(!cands.is_empty() && cands.len() <= 16, "{} candidates", cands.len());
        let big = tsw_witness_case();
        for cand in crate::case::tsw_shrink_candidates(&big) {
            assert_ne!(cand, big);
            assert!(cand.size() < big.size(), "not smaller: {cand:?}");
        }
    }
}
