//! ROCK Slice 193 `timeout_nap_and_vfs_mode` (A2-1967): lock the A2-1951
//! (`0a236984`) `timeout` napped watchdog and the A2-1942 (`197ebd75`) SDK
//! VFS `chmod` mode-persistence contract.
//!
//! (a) `timeout` polled `SC_WAITJOB(WJ_NOHANG)` back to back against the
//! tick deadline, so a long child paid for the watchdog (A2-1949: 174.5 s
//! vs 110.2 s bare).  A2-1951 spaces the polls with `TO_NAP`, a
//! `SYS_SLPUNTIL` block of `TO_NAPSTEP` (4) ticks, refusing to block when
//! the tick source is absent (`TICKBUF` mode 0) and treating every error as
//! a no-op.  This part models the main and `-k` grace poll loops: bounded
//! poll counts, deadline lateness <= one nap step, the child-done check
//! before the deadline check, rc=124 on the kill, and no blocking without a
//! tick source.
//!
//! (b) `chmod` passed a relative name straight to `SYS_VSETATTR`, whose
//! cutseg probe requires an absolute virtual path; the kernel's ProDOS
//! fallback rewrote only write bits, so `chmod 755 a` returned 0 with the
//! mode unchanged (A2-1942 F8).  The fix absolutizes against the MLI
//! prefix, and when the kernel rejects the call and the mode is not
//! ProDOS-representable (owner == group == other) it returns `-1`/ENOSYS
//! instead of the silent no-op; representable modes still fall back.
//! This part models the name/absolutize path, the representability gate,
//! mode persistence and file-type preservation, and ENOENT.
//!
//! Mutants: zero-tick busy poll, deadline checked before child-done,
//! wrong timeout rc, oversized nap, KILL without the `-k` grace, napping
//! without a tick source, no absolutize, fallback always/never, two-way
//! representability, mode mask truncation, type clobber, no persistence,
//! and ENOENT treated as success.

use crate::case::{TnvCase, TnvInput};
use serde::{Deserialize, Serialize};
use std::sync::OnceLock;

pub const TNV_NAPSTEP: u32 = 4;
const TNV_TICKS_HZ: u32 = 60;
const TNV_PREFIX: &str = "/root/os-dogfood";
const TNV_ENOENT: i32 = 2;
const TNV_ENOSYS: i32 = 38;
const TNV_TICKLESS_RC: i32 = 125;
const TNV_KILL_RC: i32 = 124;
const TNV_LOOP_GUARD: u32 = 200_000;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TnvMut {
    Clean,
    BusyPoll,
    DeadlineOffByOne,
    WrongRc,
    Oversleep,
    NoGraceKill,
    NapOnTickless,
    NoAbsolutize,
    AlwaysFallback,
    NoFallback,
    TwoWayRepresentable,
    ModeMaskWrong,
    TypeClobber,
    NoPersist,
    EnoentOk,
}
pub const TNV_MUTATIONS: [TnvMut; 14] = [
    TnvMut::BusyPoll,
    TnvMut::DeadlineOffByOne,
    TnvMut::WrongRc,
    TnvMut::Oversleep,
    TnvMut::NoGraceKill,
    TnvMut::NapOnTickless,
    TnvMut::NoAbsolutize,
    TnvMut::AlwaysFallback,
    TnvMut::NoFallback,
    TnvMut::TwoWayRepresentable,
    TnvMut::ModeMaskWrong,
    TnvMut::TypeClobber,
    TnvMut::NoPersist,
    TnvMut::EnoentOk,
];
impl TnvMut {
    pub fn tag(&self) -> &'static str {
        match self {
            TnvMut::Clean => "clean",
            TnvMut::BusyPoll => "busy-poll-zero-nap",
            TnvMut::DeadlineOffByOne => "deadline-before-child-done",
            TnvMut::WrongRc => "timeout-wrong-rc",
            TnvMut::Oversleep => "oversized-nap",
            TnvMut::NoGraceKill => "kill-without-grace",
            TnvMut::NapOnTickless => "nap-without-tick-source",
            TnvMut::NoAbsolutize => "relative-name-not-absolutized",
            TnvMut::AlwaysFallback => "lossy-fallback-always",
            TnvMut::NoFallback => "no-representable-fallback",
            TnvMut::TwoWayRepresentable => "two-way-representable",
            TnvMut::ModeMaskWrong => "mode-mask-truncated",
            TnvMut::TypeClobber => "file-type-clobbered",
            TnvMut::NoPersist => "mode-not-persisted",
            TnvMut::EnoentOk => "enoent-treated-as-success",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            TnvMut::Clean => "clean",
            TnvMut::BusyPoll | TnvMut::Oversleep | TnvMut::NapOnTickless => "nap",
            TnvMut::DeadlineOffByOne | TnvMut::NoGraceKill => "deadline",
            TnvMut::WrongRc => "rc",
            TnvMut::NoAbsolutize => "vfs-path",
            TnvMut::AlwaysFallback | TnvMut::NoFallback | TnvMut::TwoWayRepresentable => {
                "vfs-fallback"
            }
            TnvMut::ModeMaskWrong | TnvMut::TypeClobber | TnvMut::NoPersist => "vfs-mode",
            TnvMut::EnoentOk => "vfs-errno",
        }
    }
}

#[derive(Clone, Copy, Debug)]
struct TnpSpec {
    child_done: u32,
    child_polls: u32,
    deadline: u32,
    grace: u32,
    child_rc: u8,
    ignores_term: bool,
    tick_mode: bool,
    tick_dies: u32,
}

fn tnp_spec(inp: &TnvInput) -> TnpSpec {
    let a = inp.a;
    match inp.kind {
        0 => TnpSpec {
            child_done: 1200 + (a % 4) * 40,
            child_polls: 0,
            deadline: 100_000,
            grace: 0,
            child_rc: 1 + (a % 3) as u8,
            ignores_term: false,
            tick_mode: true,
            tick_dies: 0,
        },
        1 => TnpSpec {
            child_done: 100_000,
            child_polls: 0,
            deadline: 122,
            grace: 0,
            child_rc: 0,
            ignores_term: false,
            tick_mode: true,
            tick_dies: 0,
        },
        2 => TnpSpec {
            child_done: 100_000,
            child_polls: 0,
            deadline: 122,
            grace: 8 + 4 * (a % 2),
            child_rc: 0,
            ignores_term: true,
            tick_mode: true,
            tick_dies: 0,
        },
        3 => TnpSpec {
            child_done: 122,
            child_polls: 0,
            deadline: 122,
            grace: 0,
            child_rc: 1 + (a % 3) as u8,
            ignores_term: false,
            tick_mode: true,
            tick_dies: 0,
        },
        4 => TnpSpec {
            child_done: 100_000,
            child_polls: 300 + 10 * (a % 3),
            deadline: 100_000,
            grace: 0,
            child_rc: 2,
            ignores_term: false,
            tick_mode: true,
            tick_dies: 50,
        },
        _ => TnpSpec {
            child_done: 0,
            child_polls: 0,
            deadline: 0,
            grace: 0,
            child_rc: 0,
            ignores_term: false,
            tick_mode: false,
            tick_dies: 0,
        },
    }
}

fn tnp_sim(spec: &TnpSpec, mode: TnvMut) -> String {
    let napstep: u32 = match mode {
        TnvMut::BusyPoll => 0,
        TnvMut::Oversleep => 64,
        _ => TNV_NAPSTEP,
    };
    if !spec.tick_mode {
        // pre-spawn refusal: no tick source, no child, exit 125
        return format!(
            "tnp tickless=1 rc={} polls=0 naps=0 naps_tickless=0 late=- guard=0",
            TNV_TICKLESS_RC
        );
    }
    let mut now: u32 = 0;
    let mut polls: u32 = 0;
    let mut naps: u32 = 0;
    let mut naps_tickless: u32 = 0;
    let mut guard = false;
    let mut timed_out = false;
    let mut rc: i32 = -1;
    let mut term_late: i64 = -1;
    let mut late: i64 = -1;
    loop {
        if polls > TNV_LOOP_GUARD {
            guard = true;
            break;
        }
        polls += 1;
        let tick_alive = spec.tick_dies == 0 || now < spec.tick_dies;
        if mode == TnvMut::DeadlineOffByOne && now + 1 >= spec.deadline {
            timed_out = true;
            term_late = now as i64 - spec.deadline as i64;
            break;
        }
        if now >= spec.child_done {
            rc = spec.child_rc as i32;
            break;
        }
        if now >= spec.deadline {
            timed_out = true;
            term_late = now as i64 - spec.deadline as i64;
            break;
        }
        if !tick_alive {
            if polls >= spec.child_polls {
                rc = spec.child_rc as i32;
                break;
            }
            if mode == TnvMut::NapOnTickless {
                naps_tickless += 1;
            }
        } else {
            naps += 1;
            now = now.saturating_add(napstep);
        }
    }
    if timed_out && !guard {
        if spec.ignores_term {
            if spec.grace > 0 {
                if mode == TnvMut::NoGraceKill {
                    late = term_late;
                } else {
                    loop {
                        if polls > TNV_LOOP_GUARD {
                            guard = true;
                            break;
                        }
                        polls += 1;
                        if now >= spec.deadline + spec.grace {
                            late = now as i64 - spec.deadline as i64;
                            break;
                        }
                        let tick_alive = spec.tick_dies == 0 || now < spec.tick_dies;
                        if !tick_alive {
                            guard = true;
                            break;
                        }
                        naps += 1;
                        now = now.saturating_add(napstep);
                    }
                }
            } else {
                guard = true; // no -k: a TERM-ignoring child is never reaped
            }
        } else {
            late = term_late; // the child exits on TERM
        }
        rc = if mode == TnvMut::WrongRc { spec.child_rc as i32 } else { TNV_KILL_RC };
    }
    format!(
        "tnp tickless=0 rc={} polls={} naps={} naps_tickless={} late={} guard={}",
        rc,
        polls,
        naps,
        naps_tickless,
        if late >= 0 { late.to_string() } else { "-".to_string() },
        guard as u8
    )
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum TnvKernel {
    Minix,
    Enosys,
    Novol,
}
impl TnvKernel {
    fn tag(&self) -> &'static str {
        match self {
            TnvKernel::Minix => "minix",
            TnvKernel::Enosys => "enosys",
            TnvKernel::Novol => "novol",
        }
    }
}

#[derive(Clone, Copy, Debug)]
struct VcmSpec {
    name: &'static str,
    req: u16,
    kernel: TnvKernel,
    dir: bool,
    initial: u16,
}

fn vcm_spec(inp: &TnvInput) -> VcmSpec {
    let a = inp.a as usize;
    match inp.kind {
        6 => VcmSpec {
            name: "a",
            req: [0o755, 0o644, 0o750, 0o600][a % 4],
            kernel: TnvKernel::Minix,
            dir: false,
            initial: 0o777,
        },
        7 => VcmSpec {
            name: "a",
            req: 0o755,
            kernel: TnvKernel::Enosys,
            dir: false,
            initial: 0o777,
        },
        8 => VcmSpec {
            name: "a",
            req: 0o777,
            kernel: TnvKernel::Enosys,
            dir: false,
            initial: 0o666,
        },
        9 => VcmSpec {
            name: "a",
            req: 0o660,
            kernel: TnvKernel::Enosys,
            dir: false,
            initial: 0o660,
        },
        10 => VcmSpec {
            name: "missing",
            req: 0o755,
            kernel: TnvKernel::Minix,
            dir: false,
            initial: 0o777,
        },
        _ => VcmSpec {
            name: "d",
            req: 0o750 + (a % 2) as u16 * 2,
            kernel: TnvKernel::Minix,
            dir: true,
            initial: 0o755,
        },
    }
}

fn representable(req: u16) -> bool {
    let owner = (req >> 6) & 7;
    let group = (req >> 3) & 7;
    let other = req & 7;
    owner == group && group == other
}

fn vcm_sim(spec: &VcmSpec, mode: TnvMut) -> String {
    let abs = if mode == TnvMut::NoAbsolutize || spec.name.starts_with('/') {
        spec.name.to_string()
    } else {
        format!("{}/{}", TNV_PREFIX, spec.name)
    };
    let exists = spec.name != "missing";
    let mut rc: i32 = 0;
    let mut errno: i32 = 0;
    let mut stored = spec.initial;
    let mut dir = spec.dir;
    if !exists {
        if mode == TnvMut::EnoentOk {
            rc = 0;
            stored = spec.initial;
        } else {
            rc = -1;
            errno = TNV_ENOENT;
        }
    } else {
        let kernel_ok = spec.kernel == TnvKernel::Minix && abs.starts_with('/');
        if kernel_ok {
            stored = match mode {
                TnvMut::ModeMaskWrong => spec.req & 0o700,
                TnvMut::NoPersist => spec.initial,
                _ => spec.req,
            };
            dir = if mode == TnvMut::TypeClobber { false } else { spec.dir };
        } else {
            let repr = if mode == TnvMut::TwoWayRepresentable {
                (spec.req >> 6) & 7 == (spec.req >> 3) & 7
            } else {
                representable(spec.req)
            };
            if (repr && mode != TnvMut::NoFallback) || mode == TnvMut::AlwaysFallback {
                stored = match mode {
                    TnvMut::NoPersist => spec.initial,
                    _ => spec.req,
                };
                rc = 0;
            } else {
                rc = -1;
                errno = TNV_ENOSYS;
            }
        }
    }
    format!(
        "vcm name={} req=0{:o} kernel={} exists={} rc={} errno={} mode=0{:o} type={}",
        spec.name,
        spec.req,
        spec.kernel.tag(),
        exists as u8,
        rc,
        errno,
        stored,
        if dir { "dir" } else { "file" }
    )
}

fn model_line(mode: TnvMut, inp: &TnvInput) -> String {
    if inp.kind <= 5 {
        let spec = tnp_spec(inp);
        format!("tnv kind={} a={} b={} c={} {}", inp.kind, inp.a, inp.b, inp.c, tnp_sim(&spec, mode))
    } else {
        let spec = vcm_spec(inp);
        format!("tnv kind={} a={} b={} c={} {}", inp.kind, inp.a, inp.b, inp.c, vcm_sim(&spec, mode))
    }
}

pub fn tnv_witness_inputs() -> Vec<TnvInput> {
    let mk = |kind: u8, a: u32| TnvInput { kind, a, b: 0, c: 0 };
    vec![
        mk(0, 0),
        mk(0, 1),
        mk(1, 0),
        mk(2, 0),
        mk(2, 1),
        mk(3, 0),
        mk(3, 1),
        mk(4, 0),
        mk(5, 0),
        mk(6, 0),
        mk(6, 1),
        mk(7, 0),
        mk(8, 0),
        mk(9, 0),
        mk(10, 0),
        mk(11, 0),
        mk(11, 1),
    ]
}
pub fn tnv_witness_case() -> TnvCase {
    TnvCase { inputs: tnv_witness_inputs() }
}

pub fn tnv_clean_shape() -> Result<String, String> {
    let mut long_child_polls = 0u32;
    let mut kill_late = 0i64;
    let mut tickless_rc = 0i32;
    let mut vfs_ok = 0usize;
    let mut vfs_fail = 0usize;
    for inp in tnv_witness_inputs() {
        let line = model_line(TnvMut::Clean, &inp);
        if inp.kind == 0 {
            for part in line.split(' ') {
                if let Some(v) = part.strip_prefix("polls=") {
                    long_child_polls = v.parse().unwrap_or(0);
                }
            }
        }
        if inp.kind == 1 {
            for part in line.split(' ') {
                if let Some(v) = part.strip_prefix("late=") {
                    kill_late = v.parse().unwrap_or(-1);
                }
            }
        }
        if inp.kind == 5 {
            for part in line.split(' ') {
                if let Some(v) = part.strip_prefix("rc=") {
                    tickless_rc = v.parse().unwrap_or(0);
                }
            }
        }
        if inp.kind >= 6 {
            if line.contains("rc=0") {
                vfs_ok += 1;
            } else {
                vfs_fail += 1;
            }
        }
    }
    Ok(format!(
        "witness[inputs={} long_child_polls={} kill_late={} tickless_rc={} vfs_ok={} vfs_fail={} napstep={} hz={}]",
        tnv_witness_inputs().len(),
        long_child_polls,
        kill_late,
        tickless_rc,
        vfs_ok,
        vfs_fail,
        TNV_NAPSTEP,
        TNV_TICKS_HZ
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TnvRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_tnv(case: &TnvCase, mode: TnvMut) -> Result<TnvRun, String> {
    if !case.in_support() {
        return Err("timeout_nap_and_vfs_mode: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(mode, inp);
        let e = model_line(TnvMut::Clean, inp);
        if e != g {
            failures.push(format!("tnv:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(TnvRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_tnv_clean(case: &TnvCase, _m: bool) -> Result<TnvRun, String> {
    run_tnv(case, TnvMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TnvMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}
fn sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(1).unwrap_or("fail").to_string()
    }
}
pub fn tnv_audit_line(a: &TnvMutantAudit) -> String {
    format!("tnv: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn tnv_mutation_audit() -> Vec<TnvMutantAudit> {
    static A: OnceLock<Vec<TnvMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = tnv_witness_case();
        TNV_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_tnv(&case, m) {
                    Ok(r) if !r.passed => {
                        (true, r.failure_signature.unwrap_or_else(|| "witness".into()))
                    }
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                TnvMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[TnvMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = tnv_witness_case();
        assert!(case.in_support());
        let r = run_tnv(&case, TnvMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = tnv_mutation_audit();
        assert_eq!(audit.len(), TNV_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", tnv_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: std::collections::BTreeSet<&str> =
            audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
