//! ROCK-P2 Slice 32 `a2boot_select` (A2-1241): the P6.10 `a2boot`
//! universal auto-select (`a2b_select`) and the one-bank literal-loader
//! placement arithmetic (`A2K_PARK_BANK` `A2K_STAGE_LO` `A2K_VFS_BANK`
//! `A2K_TMPFS_BANK`) from the read-only A2-1235 worktree, differential
//! against an independent Rust reference model.
//!
//! The harness compiles the pinned `os/maux/a2boot/core.h` (with
//! `A2BOOT_HOST`) and evaluates randomized `(banks, which, wozix128)`
//! tuples of the menu/boot decision: the default (and manual
//! `/boot/maux`) choice is diverted to `/boot/wozix128` only on a
//! one-bank machine whose volume carries the slim image, the explicit
//! menu key 2 (`/boot/maux.old`) is never diverted, and a non-wozix128
//! pick below `A2K_MIN_BANKS` is refused by the boot guard.
//!
//! Checks: `select` (the decision and the guard), `range` (park/VFS
//! stay below the bank count and the tmpfs bank is `A2K_TMPFS_NONE` or
//! in range for every supported `banks >= 1`), `place` (the exact
//! placement arithmetic, including the pinned degenerate wraps) and
//! `replay`.
//!
//! Named mutations patch the pinned header copy: `NoOneBankAuto`
//! (the slim-image diversion dropped), `ParkUnderflow` (park becomes
//! `banks-2` even for one bank) and `StageLoWrong` (the one-bank
//! staging base loses `$0800`).

use crate::case::{AbCase, AbInput, AB_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::OnceLock;

pub const A2B_MAUX: u8 = 0;
pub const A2B_OLD: u8 = 1;
pub const A2B_WOZIX128: u8 = 2;
pub const A2K_MIN_BANKS: u8 = 4;
pub const A2K_TMPFS_BANKS: u8 = 8;
pub const A2K_TMPFS_NONE: u8 = 0xFF;
pub const A2K_STAGE_LO_ONE: u16 = 0x0800;
pub const A2K_STAGE_LO_MANY: u16 = 0x0200;

pub const AB_REV: &str = "ef0d3a16cc3edb7ce053eee2dc3140e6d0f5c6b8";
fn ab_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![
        PinFile { rel: "os/maux/a2boot/a2boot.h", sha: "c4aa826bdbd709508a6031315d3553f905858dee1df8a9de82cad48660c41937" },
        PinFile { rel: "os/maux/a2boot/core.h", sha: "8ab34791295658da93f503d8a2c80288dca78bf811c4d0da62d068fc0412ebca" },
    ]
}
fn ab_cands() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_AB_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1235")); }
    cands.push(root);
    cands
}
pub fn ab_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&ab_cands(), AB_REV, &ab_files())
}
pub fn ab_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    vec![
        ("os/maux/a2boot/a2boot.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("os/maux/a2boot/a2boot.h")).unwrap_or_default()) == "c4aa826bdbd709508a6031315d3553f905858dee1df8a9de82cad48660c41937"),
        ("os/maux/a2boot/core.h sha", crate::sha256::sha256_hex(&std::fs::read(tree.join("os/maux/a2boot/core.h")).unwrap_or_default()) == "8ab34791295658da93f503d8a2c80288dca78bf811c4d0da62d068fc0412ebca"),
    ]
}


fn ab_src(name: &str) -> Result<PathBuf, String> {
    Ok(ab_tree()?.join("os/maux/a2boot").join(name))
}

const AB_HARNESS: &str = r#"/* A2-1241 a2boot_select harness: the pinned P6.10 selection and placement
 * arithmetic over a script of (banks, which, wozix128) tuples. One record
 * per tuple: R banks which wozix sel park stage_lo vfs tmpfs guard. */
#define A2BOOT_HOST 1
#include <stdio.h>
#include <stdlib.h>

#include "core.h"

int main(void)
{
    char line[256];

    while (fgets(line, (int)sizeof line, stdin)) {
        unsigned b, w, z;
        u8 sel;
        if (sscanf(line, "%u %u %u", &b, &w, &z) != 3)
            continue;
        sel = a2b_select((u8)b, (u8)w, (u8)z);
        printf("R %u %u %u %u %u %u %u %u %u\n", b, w, z, (unsigned)sel,
               (unsigned)A2K_PARK_BANK((u8)b),
               (unsigned)A2K_STAGE_LO((u8)b),
               (unsigned)A2K_VFS_BANK((u8)b),
               (unsigned)A2K_TMPFS_BANK((u8)b),
               (unsigned)((u8)w != A2B_WOZIX128 && (u8)b < A2K_MIN_BANKS));
        fflush(stdout);
    }
    return 0;
}
"#;

/// One mutation of the device under test.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AbMut {
    Clean,
    /// The one-bank `/boot/wozix128` diversion is dropped.
    NoOneBankAuto,
    /// `A2K_PARK_BANK` underflows to 255 for a one-bank machine.
    ParkUnderflow,
    /// The one-bank staging base loses `$0800`.
    StageLoWrong,
}

const SELECT_NEEDLE: &str = "\
    if (!which && banks == 1 && wozix128)";
const SELECT_REPL: &str = "\
    if (0 && banks == 1 && wozix128) /* A2-1241 mutation */";

const PARK_NEEDLE: &str = "\
#define A2K_PARK_BANK(banks)  ((u8)((banks) == 1 ? 0 : (banks) - 2))";
const PARK_REPL: &str = "\
#define A2K_PARK_BANK(banks)  ((u8)((banks) - 2)) /* A2-1241 mutation */";

const STAGE_NEEDLE: &str = "\
#define A2K_STAGE_LO(banks)   ((u16)((banks) == 1 ? 0x0800 : 0x0200))";
const STAGE_REPL: &str = "\
#define A2K_STAGE_LO(banks)   ((u16)((banks) == 1 ? 0x0200 : 0x0200)) /* A2-1241 mutation */";

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: AbMut) -> PathBuf {
    let tag = match mode {
        AbMut::Clean => "clean",
        AbMut::NoOneBankAuto => "no-one-bank-auto",
        AbMut::ParkUnderflow => "park-underflow",
        AbMut::StageLoWrong => "stage-lo-wrong",
    };
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-ab-{}-{tag}", std::process::id())))
}

fn build_exe(mode: AbMut) -> Result<PathBuf, String> {
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let a2boot = ab_src("a2boot.h")?;
    let hdr = std::fs::read_to_string(&a2boot).map_err(|e| format!("read a2boot.h: {e}"))?;
    let hdr = match mode {
        AbMut::ParkUnderflow => patch(&hdr, PARK_NEEDLE, PARK_REPL, "ParkUnderflow")?,
        AbMut::StageLoWrong => patch(&hdr, STAGE_NEEDLE, STAGE_REPL, "StageLoWrong")?,
        _ => hdr,
    };
    std::fs::write(dir.join("a2boot.h"), hdr).map_err(|e| format!("write a2boot.h: {e}"))?;
    let core = ab_src("core.h")?;
    let text = std::fs::read_to_string(&core).map_err(|e| format!("read core.h: {e}"))?;
    let text = match mode {
        AbMut::NoOneBankAuto => patch(&text, SELECT_NEEDLE, SELECT_REPL, "NoOneBankAuto")?,
        _ => text,
    };
    std::fs::write(dir.join("core.h"), text).map_err(|e| format!("write core.h: {e}"))?;
    std::fs::write(dir.join("ab_harness.c"), AB_HARNESS)
        .map_err(|e| format!("write harness: {e}"))?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ab");
    let st = Command::new(&gcc)
        .args([
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-O2",
            "-I",
        ])
        .arg(&dir)
        .arg(dir.join("ab_harness.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc a2boot_select failed: {}", String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: AbMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 4] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    let i = match mode {
        AbMut::Clean => 0,
        AbMut::NoOneBankAuto => 1,
        AbMut::ParkUnderflow => 2,
        AbMut::StageLoWrong => 3,
    };
    S[i].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

fn work_dir() -> Result<PathBuf, String> {
    static SEQ: AtomicUsize = AtomicUsize::new(0);
    let n = SEQ.fetch_add(1, Ordering::Relaxed);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-ab-work-{}-{n}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    Ok(dir)
}

fn render_script(case: &AbCase) -> String {
    let mut s = String::new();
    for i in &case.inputs {
        s.push_str(&format!("{} {} {}\n", i.banks, i.which, i.wozix));
    }
    s
}

fn run_script(exe: &Path, script: &str) -> Result<Vec<u8>, String> {
    use std::io::Write as _;
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn a2boot_select harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write a2boot_select harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait a2boot_select harness: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "a2boot_select harness exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(out.stdout)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AbRec {
    pub banks: u8,
    pub which: u8,
    pub wozix: u8,
    pub sel: u8,
    pub park: u8,
    pub stage_lo: u16,
    pub vfs: u8,
    pub tmpfs: u8,
    pub guard: bool,
}

pub fn parse_output(text: &str) -> Result<Vec<AbRec>, String> {
    let mut out = Vec::new();
    for line in text.lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        if f.is_empty() {
            continue;
        }
        if f[0] != "R" || f.len() != 10 {
            return Err(format!("harness protocol error {line:?}"));
        }
        let n = |i: usize| -> Result<u64, String> {
            f[i].parse::<u64>().map_err(|_| format!("bad number {i} in {line:?}"))
        };
        out.push(AbRec {
            banks: n(1)? as u8,
            which: n(2)? as u8,
            wozix: n(3)? as u8,
            sel: n(4)? as u8,
            park: n(5)? as u8,
            stage_lo: n(6)? as u16,
            vfs: n(7)? as u8,
            tmpfs: n(8)? as u8,
            guard: n(9)? != 0,
        });
    }
    Ok(out)
}

// ---- the reference specification ----

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbRef {
    pub banks: u8,
    pub which: u8,
    pub wozix: u8,
    pub sel: u8,
    pub park: u8,
    pub stage_lo: u16,
    pub vfs: u8,
    pub tmpfs: u8,
    pub guard: bool,
}

/// The pinned P6.10 arithmetic, transcribed from the a2-1235 headers.
pub fn ref_replay(case: &AbCase) -> Vec<AbRef> {
    case.inputs
        .iter()
        .map(|i| {
            let sel = if i.which == A2B_MAUX && i.banks == 1 && i.wozix == 1 {
                A2B_WOZIX128
            } else {
                i.which
            };
            AbRef {
                banks: i.banks,
                which: i.which,
                wozix: i.wozix,
                sel,
                park: if i.banks == 1 { 0 } else { i.banks.wrapping_sub(2) },
                stage_lo: if i.banks == 1 { A2K_STAGE_LO_ONE } else { A2K_STAGE_LO_MANY },
                vfs: i.banks.wrapping_sub(1),
                tmpfs: if i.banks >= A2K_TMPFS_BANKS {
                    i.banks - 3
                } else {
                    A2K_TMPFS_NONE
                },
                guard: i.which != A2B_WOZIX128 && i.banks < A2K_MIN_BANKS,
            }
        })
        .collect()
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct AbChecks {
    pub select: bool,
    pub range: bool,
    pub place: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct AbRun {
    pub checks: AbChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    pub records: usize,
    #[serde(skip)]
    pub dut: Vec<AbRec>,
    #[serde(skip)]
    pub refs: Vec<AbRef>,
}

/// Differential run: the pinned selection/placement vs the reference.
pub fn run_ab(case: &AbCase, mode: AbMut) -> Result<AbRun, String> {
    if !case.in_support() {
        return Err("a2boot_select case out of support".into());
    }
    let exe = exe(mode)?;
    let _work = work_dir()?;
    let script = render_script(case);
    let out1 = run_script(exe, &script)?;
    let out2 = run_script(exe, &script)?;
    let replay = out1 == out2;
    let text = String::from_utf8_lossy(&out1);
    let dut = parse_output(&text)?;
    let refs = ref_replay(case);
    let checks = compute_checks(&dut, &refs, replay);
    let order: [(&str, bool); 4] = [
        ("select", checks.select),
        ("range", checks.range),
        ("place", checks.place),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("ab:{n}"));
    Ok(AbRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        inputs: case.inputs.len(),
        records: dut.len(),
        dut,
        refs,
    })
}

fn compute_checks(dut: &[AbRec], refs: &[AbRef], replay: bool) -> AbChecks {
    let mut c = AbChecks { replay, ..Default::default() };
    if dut.len() != refs.len() {
        return c;
    }
    c.select = true;
    c.range = true;
    c.place = true;
    for (d, r) in dut.iter().zip(refs.iter()) {
        if d.banks != r.banks || d.which != r.which || d.wozix != r.wozix {
            c.place = false;
        }
        if d.sel != r.sel || d.guard != r.guard {
            c.select = false;
        }
        if d.banks >= 1 {
            let park_ok = d.park < d.banks;
            let vfs_ok = d.vfs < d.banks;
            let tmpfs_ok = d.tmpfs == A2K_TMPFS_NONE
                || (d.banks >= A2K_TMPFS_BANKS && d.tmpfs == d.banks - 3 && d.tmpfs < d.banks);
            if !(park_ok && vfs_ok && tmpfs_ok) {
                c.range = false;
            }
        }
        if d.park != r.park || d.stage_lo != r.stage_lo || d.vfs != r.vfs || d.tmpfs != r.tmpfs {
            c.place = false;
        }
    }
    c
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &AbCase) -> Result<String, String> {
    let run = run_ab(case, AbMut::Clean)?;
    let mut rep = String::new();
    if run.dut.len() != run.refs.len() {
        rep.push_str(&format!("records: {} vs {}\n", run.dut.len(), run.refs.len()));
    }
    for (i, (d, r)) in run.dut.iter().zip(run.refs.iter()).enumerate() {
        if d.sel != r.sel || d.guard != r.guard {
            rep.push_str(&format!(
                "rec[{i}] banks={} which={} wozix={} select: C sel={} guard={} ref sel={} guard={}\n",
                d.banks, d.which, d.wozix, d.sel, d.guard, r.sel, r.guard
            ));
        }
        if d.park != r.park || d.stage_lo != r.stage_lo || d.vfs != r.vfs || d.tmpfs != r.tmpfs {
            rep.push_str(&format!(
                "rec[{i}] banks={} place: C park={} stage={:#x} vfs={} tmpfs={} ref park={} stage={:#x} vfs={} tmpfs={}\n",
                d.banks, d.park, d.stage_lo, d.vfs, d.tmpfs, r.park, r.stage_lo, r.vfs, r.tmpfs
            ));
        }
        if rep.len() > 8000 {
            rep.push_str("... (truncated)\n");
            break;
        }
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the one-bank slim-image diversion dropped).
pub fn run_ab_clean(case: &AbCase, mutate: bool) -> Result<AbRun, String> {
    run_ab(case, if mutate { AbMut::NoOneBankAuto } else { AbMut::Clean })
}

/// The maximum inputs the case model allows (kept here for the runner).
pub const AB_CAP: usize = AB_MAX_INPUTS;
