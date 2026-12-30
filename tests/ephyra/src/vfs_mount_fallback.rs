//! ROCK Slice 83 `vfs_mount_fallback` (A2-1459): pin the shipped A2-1412
//! (`4bb8cdbf`) Bank-59 VFS mount routing and the fixed-point fallback.
//! The pinned `mount_core.h` (`mxm_find`/`mxm_point_slot`) is compiled
//! together with the `path_enter()` body extracted brace-verbatim from
//! the pinned `pdos.c`, and every scenario is compared against an
//! independent Rust model:
//!
//!   root `/`, `/bin/...`, `/mnt`, `/mnt/`, `/mnt/x`, `/home`,
//!   `/home/`, `/home/apple`, `/home/x/y` route to slots 0/1/2;
//!   `/mntx`, `/mnt2`, `/homes`, `/homemade`, `/MNT` are root paths
//!   (component boundaries, never prefix matches);
//!   a relative path is E_NOTFOUND and keeps its bytes;
//!   a fixed point with **no volume** falls back to the root and keeps
//!   the full path (A2-1412: the `skip` reset), mounted points strip the
//!   prefix (and `/mnt`/`/home` become `/`);
//!   the exact-point rule (`mxm_point_slot`) rejects `/mnt/x`, `/mnt2`,
//!   `/home/` and friends.
//!
//! Eight targeted mutations of the pinned sources must all be killed.

use crate::case::VfCase;
use serde::{Deserialize, Serialize};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;

pub const VF_PDOS_SHA: &str =
    "b095bed17740714b612b062da53f2fb0d9cc4c11ec2063f7a92cbe38c9967374";
pub const VF_MC_SHA: &str =
    "31474837730949441f399339d56250514a4f8c8e05802e46a1fba577e877e7ba";
pub const VF_REV: &str = "4bb8cdbfc615c41c332dec104c865c83fab1f72c";

const REL_PDOS: &str = "os/maux/direct/pdos.c";
const REL_MC: &str = "os/maux/direct/mount_core.h";

/// The selector table shared with the C driver (order is the contract).
pub const VF_PATHS: [&str; 16] = [
    "/", "/bin/msh", "/mnt", "/mnt/", "/mnt/x", "/mntx", "/mnt2",
    "/home", "/home/", "/home/apple", "/homes", "/homemade",
    "mnt", "/MNT", "/home/x/y", "/mnt/x/y",
];

/// Resolve the pinned A2-1412 tree via `pin_tree` (env, sibling
/// `a2-1412`, root, then git objects -- no `A2_*_TREE` needed).
pub fn vf_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(
        &vf_candidates(),
        VF_REV,
        &[
            crate::pin_tree::PinFile { rel: REL_PDOS, sha: VF_PDOS_SHA },
            crate::pin_tree::PinFile { rel: REL_MC, sha: VF_MC_SHA },
        ],
    )
}

fn vf_candidates() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_VFS_MOUNT_FALLBACK_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1412"));
    }
    cands.push(root);
    cands
}

pub fn vf_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let rd = |rel: &str| std::fs::read(tree.join(rel)).unwrap_or_default();
    let p = String::from_utf8_lossy(&rd(REL_PDOS)).into_owned();
    let m = String::from_utf8_lossy(&rd(REL_MC)).into_owned();
    vec![
        ("pdos.c sha", crate::sha256::sha256_hex(&rd(REL_PDOS)) == VF_PDOS_SHA),
        ("mount_core.h sha", crate::sha256::sha256_hex(&rd(REL_MC)) == VF_MC_SHA),
        ("path_enter present", p.contains("static NOINLINE uint8_t path_enter(char *p)")),
        ("unmounted fallback", p.contains("if (idx && !pd.mnt[idx])")),
        ("fallback resets skip", p.contains("skip = 0;")),
        ("mxm_find present", m.contains("static inline __attribute__((always_inline)) int mxm_find")),
        ("mnt boundary", m.contains("(!p[4] || p[4] == '/')")),
        ("home boundary", m.contains("(!p[5] || p[5] == '/')")),
        ("exact-point rule", m.contains("return p[skip] ? -1 : slot;")),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| match vf_tree() {
        Ok(t) => vf_pins(&t).iter().all(|(_, ok)| *ok),
        Err(_) => false,
    })
}

// ---- mutations -----------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VfMut {
    Clean,
    DropUnmountedFallback,
    FallbackNoSkipReset,
    FallbackOnlyHome,
    MntBoundaryLoose,
    HomeBoundaryLoose,
    MntSkipOffByOne,
    RelativeAccepted,
    PointSlotSloppy,
}

pub const VF_MUTATIONS: [VfMut; 8] = [
    VfMut::DropUnmountedFallback,
    VfMut::FallbackNoSkipReset,
    VfMut::FallbackOnlyHome,
    VfMut::MntBoundaryLoose,
    VfMut::HomeBoundaryLoose,
    VfMut::MntSkipOffByOne,
    VfMut::RelativeAccepted,
    VfMut::PointSlotSloppy,
];

impl VfMut {
    fn tag(self) -> &'static str {
        match self {
            VfMut::Clean => "clean",
            VfMut::DropUnmountedFallback => "drop_unmounted_fallback",
            VfMut::FallbackNoSkipReset => "fallback_no_skip_reset",
            VfMut::FallbackOnlyHome => "fallback_only_home",
            VfMut::MntBoundaryLoose => "mnt_boundary_loose",
            VfMut::HomeBoundaryLoose => "home_boundary_loose",
            VfMut::MntSkipOffByOne => "mnt_skip_off_by_one",
            VfMut::RelativeAccepted => "relative_accepted",
            VfMut::PointSlotSloppy => "point_slot_sloppy",
        }
    }
    fn index(self) -> usize {
        if self == VfMut::Clean {
            return 0;
        }
        VF_MUTATIONS.iter().position(|m| *m == self).unwrap_or(0) + 1
    }
}

const FALLBACK_BLOCK: &str = "    if (idx && !pd.mnt[idx]) {\n        idx = 0;                    /* no volume at the point: the root */\n        skip = 0;\n    }\n";
const SKIP_RESET: &str = "        skip = 0;\n";
const FALLBACK_GUARD: &str = "    if (idx && !pd.mnt[idx]) {";
const MNT_BOUNDARY: &str = "(!p[4] || p[4] == '/')";
const HOME_BOUNDARY: &str = "(!p[5] || p[5] == '/')";
const MNT_SKIP: &str = "        *skip = 4;";
const RELATIVE_GUARD: &str = "    if (p[0] != '/')\n        return -1;";
const POINT_RULE: &str = "    return p[skip] ? -1 : slot;";

fn one(src: &str, old: &str, new: &str) -> Result<String, String> {
    if src.matches(old).count() != 1 {
        return Err(format!("patch anchor {:?} not unique ({})", old, src.matches(old).count()));
    }
    Ok(src.replacen(old, new, 1))
}

struct VfSources {
    pdos: String,
    mc: String,
}

fn vf_read(tree: &Path) -> Result<VfSources, String> {
    let rd = |rel: &str| -> Result<String, String> {
        std::fs::read_to_string(tree.join(rel)).map_err(|e| format!("read {rel}: {e}"))
    };
    Ok(VfSources { pdos: rd(REL_PDOS)?, mc: rd(REL_MC)? })
}

fn vf_patched(mut s: VfSources, mode: VfMut) -> Result<VfSources, String> {
    s.pdos = match mode {
        VfMut::DropUnmountedFallback => one(&s.pdos, FALLBACK_BLOCK, "")?,
        VfMut::FallbackNoSkipReset => one(&s.pdos, SKIP_RESET, "")?,
        VfMut::FallbackOnlyHome => one(&s.pdos, FALLBACK_GUARD, "    if (idx > 1 && !pd.mnt[idx]) {")?,
        _ => s.pdos,
    };
    s.mc = match mode {
        VfMut::MntBoundaryLoose => one(&s.mc, MNT_BOUNDARY, "1")?,
        VfMut::HomeBoundaryLoose => one(&s.mc, HOME_BOUNDARY, "1")?,
        VfMut::MntSkipOffByOne => one(&s.mc, MNT_SKIP, "        *skip = 3;")?,
        VfMut::RelativeAccepted => one(&s.mc, RELATIVE_GUARD, "    if (0)\n        return -1;")?,
        VfMut::PointSlotSloppy => one(&s.mc, POINT_RULE, "    return slot;")?,
        _ => s.mc,
    };
    Ok(s)
}

// ---- the C driver --------------------------------------------------------

/// Extract `path_enter` brace-verbatim from the pinned `pdos.c`.
fn extract_path_enter(src: &str) -> Result<String, String> {
    let sig = "static NOINLINE uint8_t path_enter(char *p)";
    let start = src.find(sig).ok_or_else(|| "path_enter not in the pinned pdos.c".to_string())?;
    let open = src[start..].find('{').ok_or_else(|| "path_enter has no body".to_string())? + start;
    let mut depth: i32 = 0;
    for (i, ch) in src[open..].char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(src[start..open + i + 1].to_string());
                }
            }
            _ => {}
        }
    }
    Err("path_enter body is unbalanced".to_string())
}

const DRIVER_TEMPLATE: &str = r#"/* VFS mount-routing differential driver (A2-1459). The pinned
 * mount_core.h supplies mxm_find/mxm_point_slot; the path_enter() body
 * below was extracted brace-verbatim from the pinned pdos.c.
 * stdin:  "<mnt0> <mnt1> <mnt2> <pathsel>"
 * stdout: "<route_slot> <rc> <point_slot> <final_path>"
 * route_slot -2 = mnt_use never called (error), else the slot asked for.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NOINLINE
#define E_NOTFOUND 0x46
#include "mount_core.h"

static struct { uint8_t mnt[MXM_SLOTS]; } pd;
static int last_idx;
static uint8_t mnt_use(uint8_t idx) { last_idx = (int)idx; return 0; }

static const char *PATHS[] = {
    "/", "/bin/msh", "/mnt", "/mnt/", "/mnt/x", "/mntx", "/mnt2",
    "/home", "/home/", "/home/apple", "/homes", "/homemade",
    "mnt", "/MNT", "/home/x/y", "/mnt/x/y",
};
#define NPATHS ((int)(sizeof(PATHS) / sizeof(PATHS[0])))

static char buf[256];

/* @@PATH_ENTER@@ */

int main(void)
{
    unsigned a, b, c;
    int sel;
    while (scanf("%u %u %u %d", &a, &b, &c, &sel) == 4) {
        int point;
        uint8_t rc;
        if (sel < 0 || sel >= NPATHS)
            return 2;
        pd.mnt[0] = (uint8_t)a;
        pd.mnt[1] = (uint8_t)b;
        pd.mnt[2] = (uint8_t)c;
        last_idx = -2;
        memset(buf, 0, sizeof(buf));
        strncpy(buf, PATHS[sel], sizeof(buf) - 1);
        point = mxm_point_slot(PATHS[sel]);
        rc = path_enter(buf);
        printf("%d %u %d %s\n", last_idx, (unsigned)rc, point, buf);
    }
    return 0;
}
"#;

fn build_exe(mode: VfMut) -> Result<PathBuf, String> {
    let tree = vf_tree()?;
    let srcs = vf_read(&tree)?;
    let srcs = if mode == VfMut::Clean { srcs } else { vf_patched(srcs, mode)? };
    let fn_text = extract_path_enter(&srcs.pdos)?;
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-vf-build-{}-{}",
        std::process::id(),
        mode.tag()
    )));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    std::fs::write(dir.join("mount_core.h"), &srcs.mc).map_err(|e| e.to_string())?;
    let driver = DRIVER_TEMPLATE.replace("/* @@PATH_ENTER@@ */", &fn_text);
    std::fs::write(dir.join("driver.c"), &driver).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("vf_driver");
    let st = Command::new(&gcc)
        .args([
            "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter",
            "-Wno-unused-function", "-no-pie",
        ])
        .arg(format!("-I{}", dir.display()))
        .arg(dir.join("driver.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc vfs_mount_fallback ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: VfMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 9] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

// ---- the Rust model ------------------------------------------------------

/// `(slot, skip)` exactly as `mxm_find` returns them.
fn vf_find(path: &str) -> (i32, usize) {
    let b = path.as_bytes();
    if b.first() != Some(&b'/') {
        return (-1, 0);
    }
    if b.len() >= 4 && &b[1..4] == b"mnt" && (b.len() == 4 || b[4] == b'/') {
        return (1, 4);
    }
    if b.len() >= 5 && &b[1..5] == b"home" && (b.len() == 5 || b[5] == b'/') {
        return (2, 5);
    }
    (0, 0)
}

/// `mxm_point_slot` over the same table.
fn vf_point(path: &str) -> i32 {
    let (slot, skip) = vf_find(path);
    if slot < 0 {
        return -1;
    }
    if slot == 0 {
        return if path.len() > 1 { -1 } else { 0 };
    }
    if path.len() > skip {
        -1
    } else {
        slot
    }
}

/// The independent model: `(route_slot, rc, point_slot, final_path)`.
fn vf_expect(inp: &crate::case::VfInput) -> (i32, u32, i32, String) {
    let path = VF_PATHS[inp.p2 as usize];
    let (mut idx, mut skip) = vf_find(path);
    let point = vf_point(path);
    if idx < 0 {
        return (-2, 0x46, point, path.to_string());
    }
    let unit = if idx == 1 { inp.p0 } else { inp.p1 };
    if idx > 0 && unit == 0 {
        idx = 0;
        skip = 0;
    }
    let final_path = if skip == 0 {
        path.to_string()
    } else {
        let rest = &path[skip..];
        if rest.is_empty() {
            "/".to_string()
        } else {
            rest.to_string()
        }
    };
    (idx, 0, point, final_path)
}

fn run_driver(exe: &Path, inputs: &[crate::case::VfInput]) -> Result<String, String> {
    let mut child = Command::new(exe)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn driver: {e}"))?;
    {
        let stdin = child.stdin.as_mut().ok_or("driver stdin")?;
        for inp in inputs {
            writeln!(stdin, "{} {} {} {}", inp.p3, inp.p0, inp.p1, inp.p2)
                .map_err(|e| format!("write driver stdin: {e}"))?;
        }
    }
    let out = child.wait_with_output().map_err(|e| format!("driver wait: {e}"))?;
    if !out.status.success() {
        return Err(format!(
            "driver exit {:?}: {}",
            out.status.code(),
            String::from_utf8_lossy(&out.stderr)
        ));
    }
    Ok(String::from_utf8_lossy(&out.stdout).into_owned())
}

// ---- the run -------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct VfRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_vf(case: &VfCase, mode: VfMut) -> Result<VfRun, String> {
    if !pins_ok() {
        return Err("vfs_mount_fallback: source pins do not hold".into());
    }
    run_case(case, mode)
}

pub fn run_vf_clean(case: &VfCase, _mutate: bool) -> Result<VfRun, String> {
    run_case(case, VfMut::Clean)
}

fn run_case(case: &VfCase, mode: VfMut) -> Result<VfRun, String> {
    if !case.in_support() {
        return Err("vfs_mount_fallback: case out of support".into());
    }
    let exe = exe(mode)?;
    let stdout = run_driver(exe, &case.inputs)?;
    let lines: Vec<&str> = stdout.lines().collect();
    if lines.len() != case.inputs.len() {
        return Err(format!(
            "vfs_mount_fallback: driver returned {} lines for {} inputs",
            lines.len(),
            case.inputs.len()
        ));
    }
    let mut failures = Vec::new();
    let mut transcript = String::new();
    for (inp, line) in case.inputs.iter().zip(lines.iter()) {
        let (slot, rc, point, final_path) = vf_expect(inp);
        let got: Vec<&str> = line.split_whitespace().collect();
        if got.len() != 4 {
            return Err(format!("vfs_mount_fallback: bad driver line {line:?}"));
        }
        let g_slot: i32 = got[0].parse().unwrap_or(i32::MIN);
        let g_rc: u32 = got[1].parse().unwrap_or(u32::MAX);
        let g_point: i32 = got[2].parse().unwrap_or(i32::MIN);
        let g_path = got[3];
        let ok = g_slot == slot && g_rc == rc && g_point == point && g_path == final_path;
        transcript.push_str(&format!(
            "p2={} mnt={} home={} exp=({slot},{rc},{point},{final_path}) got=({g_slot},{g_rc},{g_point},{g_path}) {}\n",
            inp.p2, inp.p0, inp.p1, if ok { "ok" } else { "FAIL" }
        ));
        if !ok && failures.is_empty() {
            failures.push(format!(
                "vf:sel{}:exp=({slot},{rc},{point},{final_path}):got=({g_slot},{g_rc},{g_point},{g_path})",
                inp.p2
            ));
        }
    }
    Ok(VfRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}

/// One tripwire per mutation family in `VF_MUTATIONS`.
pub fn vf_witness_case() -> VfCase {
    VfCase { inputs: crate::case::vf_witness_inputs() }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clean_witness_passes() {
        let case = vf_witness_case();
        assert!(case.in_support());
        let r = run_vf(&case, VfMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let case = vf_witness_case();
        let mut sigs = std::collections::BTreeSet::new();
        for m in VF_MUTATIONS {
            let r = run_vf(&case, m).expect("run mutant");
            assert!(!r.passed, "mutation {m:?} survived");
            sigs.insert(r.failure_signature.expect("signature"));
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
