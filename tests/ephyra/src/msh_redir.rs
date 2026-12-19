//! ROCK-P2 `msh_redir` slice (A2-1163; pin_tree migration A2-1579):
//! `msh` multi-fd redirection and `>> file 2>&1` ordering oracle,
//! differential against the **real** pinned `apps/maux/msh.c`
//! (`317ed85b`, SHA-256 `3bb6a812...`, resolved via
//! `pin_tree::resolve_pinned_tree` git-object fallback so sibling
//! worktree drift can never break `campaign --smoke`; `$A2_MSH_C`
//! still overrides explicitly).
//!
//! The host harness compiles `msh.c` with `-DMSH_HOST -DMSH_TEST_MAIN`
//! and calls its `msh_test_fdacts()` hook, which parses a generated
//! command with the real `parse_scmd` and walks the real `build_fdacts()`
//! (`fd_cmap[8]`) over the redirection list. The Rust model reproduces
//! the POSIX-ordered contract: every `N>&M` resolves M through the
//! parent fd map as of that point, `N>`/`N>>` open a file (the host
//! open() flags are observable through the file sizes), and the emitted
//! DUP/CLOSE records are compared act-for-act.
//!
//! Named mutation `NoCmap` drops the `fd_cmap` lookup, reproducing the
//! A2-1158/A2-1160 `CMD >> FILE 2>&1` bug (the dup copies the shell's own
//! stdout instead of the file): it must fail and shrink to the minimal
//! `> f 2>&1` shape.

use crate::case::{MSH_FILES, MshCase, MshRedir};
use serde::{Deserialize, Serialize};
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

pub const FDACT_DUP: u8 = 1;
pub const FDACT_CLOSE: u8 = 2;
const FILE_SEED: &[u8] = b"seed";
/// Files stat'ed after a run: the slice's own `MSH_FILES`, plus room for
/// the `>4` redirection policy pin probes.
const MSH_STAT_FILES: usize = 8;

pub const MSH_REDIR_REV: &str = "317ed85b1c19752cb344edfec76b787d4eb13b27";
pub const MSH_REDIR_C_SHA: &str = "3bb6a812f91bf5266bcc4fb2b22156cfaf6bb299c7aaa1aa2fff1d7206fb59d9";
const REL_MSH_C: &str = "apps/maux/msh.c";

fn msh_redir_files() -> Vec<crate::pin_tree::PinFile<'static>> {
    use crate::pin_tree::PinFile;
    vec![PinFile { rel: REL_MSH_C, sha: MSH_REDIR_C_SHA }]
}
fn msh_redir_candidates() -> Vec<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(p) = std::env::var("A2_MSH_TREE") { cands.push(PathBuf::from(p)); }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() { cands.push(parent.join("a2-1314")); }
    cands.push(root);
    cands
}
/// Pinned-tree resolution for `msh.c` (A2-1579): env/sibling/root
/// candidates verified by SHA, else materialized from git objects at
/// `MSH_REDIR_REV`. Never resolves through the mutable a2-1160 sibling.
pub fn msh_redir_tree() -> Result<PathBuf, String> {
    crate::pin_tree::resolve_pinned_tree(&msh_redir_candidates(), MSH_REDIR_REV, &msh_redir_files())
}
pub fn msh_redir_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let bytes = std::fs::read(tree.join(REL_MSH_C)).unwrap_or_default();
    let text = String::from_utf8_lossy(&bytes).into_owned();
    vec![
        ("msh.c sha", crate::sha256::sha256_hex(&bytes) == MSH_REDIR_C_SHA),
        ("build_fdacts present", text.contains("static NOINLINE i8 build_fdacts(void)")),
        ("fd_cmap lookup", text.contains("u8 src = (ds >= 0 && ds < 8) ? fd_cmap[(u8)ds] : (u8)ds;")),
        ("test hook present", text.contains("int msh_test_fdacts(const char *cmd, int out_fd, unsigned char *buf, int buflen)")),
    ]
}

/// `apps/maux/msh.c` pinned at `MSH_REDIR_REV` via `pin_tree`.
/// `$A2_MSH_C` overrides explicitly (must exist).
pub fn msh_c_path() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_MSH_C") {
        let p = PathBuf::from(p);
        if p.exists() {
            return Ok(p);
        }
        return Err(format!("A2_MSH_C={} does not exist", p.display()));
    }
    Ok(msh_redir_tree()?.join(REL_MSH_C))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum MshMut {
    Clean,
    /// `N>&M` resolves M raw instead of through `fd_cmap` (A2-1158 bug).
    NoCmap,
}

const HARNESS_C: &str = r#"/* A2-1163 msh_redir harness: parses one command line with the real msh
 * parser and prints the child fdaction records (see src/msh_redir.rs). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int msh_test_fdacts(const char *cmd, int out_fd, unsigned char *buf, int buflen);

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int main(void)
{
    /* Deterministic fd allocation (A2-1576/A2-1579): the oracle plan
     * assumes the first redirection open lands on fd 3. Inherited fds
     * > 2 from the parent test/campaign process (e.g. an outer shell's
     * fd 3) would shift every allocation by one and falsely fail
     * fdacts. Close them. */
    for (int fd = 3; fd < 1024; fd++)
        close(fd);
    char line[8192];

    while (fgets(line, (int)sizeof line, stdin)) {
        char *p = line, *e;
        char cmd[2048];
        unsigned char rec[128];
        long out_fd;
        size_t n = 0;
        int rc, i;

        if (p[0] != 'H' || p[1] != ' ') {
            printf("E proto\n");
            fflush(stdout);
            continue;
        }
        p += 2;
        e = strchr(p, ' ');
        if (!e) {
            printf("E proto\n");
            fflush(stdout);
            continue;
        }
        *e = 0;
        out_fd = strtol(e + 1, 0, 10);
        while (p[0] && p[1] && n + 1 < sizeof cmd) {
            int hi = hexval(p[0]), lo = hexval(p[1]);
            if (hi < 0 || lo < 0)
                break;
            cmd[n++] = (char)(hi * 16 + lo);
            p += 2;
        }
        cmd[n] = 0;
        rc = msh_test_fdacts(cmd, (int)out_fd, rec, (int)sizeof rec);
        if (rc < 0) {
            printf("R -1\n");
            fflush(stdout);
            continue;
        }
        printf("R %d", rc);
        for (i = 0; i < rc; ++i) {
            const char *op = rec[i * 3] == 1 ? "DUP" : rec[i * 3] == 2 ? "CLOSE" : "?";
            printf(" %s,%d,%d", op, (int)rec[i * 3 + 1], (int)rec[i * 3 + 2]);
        }
        printf("\n");
        fflush(stdout);
    }
    return 0;
}
"#;

fn build_dir() -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-msh-{}", std::process::id())))
}

fn build_exe(mode: MshMut) -> Result<PathBuf, String> {
    let source = msh_c_path()?;
    let src = match mode {
        MshMut::Clean => source.clone(),
        MshMut::NoCmap => {
            let text = std::fs::read_to_string(&source).map_err(|e| format!("read {}: {e}", source.display()))?;
            let needle = "u8 src = (ds >= 0 && ds < 8) ? fd_cmap[(u8)ds] : (u8)ds;";
            if text.matches(needle).count() != 1 {
                return Err(format!(
                    "msh mutation site not unique in {} ({} hits)",
                    source.display(),
                    text.matches(needle).count()
                ));
            }
            let out = text.replace(needle, "u8 src = (ds >= 0 && ds < 8) ? (u8)ds : (u8)ds;");
            let dir = build_dir();
            std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
            let p = dir.join("msh-nocmap.c");
            std::fs::write(&p, out).map_err(|e| format!("write {}: {e}", p.display()))?;
            p
        }
    };
    let dir = build_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let harness = dir.join("msh_harness.c");
    std::fs::write(&harness, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
    let inc = src
        .parent()
        .ok_or_else(|| format!("{} has no parent", src.display()))?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let tag = match mode {
        MshMut::Clean => "clean",
        MshMut::NoCmap => "nocmap",
    };
    let obj = dir.join(format!("msh-{tag}.o"));
    let exe = dir.join(format!("msh-{tag}"));
    let st = Command::new(&gcc)
        .args([
            "-std=c99",
            "-Wall",
            "-Wextra",
            "-D_POSIX_C_SOURCE=200809L",
            "-DMSH_HOST",
            "-DMSH_TEST_MAIN",
            "-Dmain=msh_main",
        ])
        .arg("-I")
        .arg(inc)
        .arg("-c")
        .arg(&src)
        .arg("-o")
        .arg(&obj)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc -c msh failed: {}", String::from_utf8_lossy(&st.stderr)));
    }
    let st = Command::new(&gcc)
        .args(["-std=c99", "-Wall", "-Wextra", "-D_POSIX_C_SOURCE=200809L"])
        .arg("-I")
        .arg(inc)
        .arg(&harness)
        .arg(&obj)
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!("gcc link msh failed: {}", String::from_utf8_lossy(&st.stderr)));
    }
    Ok(exe)
}

fn exe(mode: MshMut) -> Result<&'static PathBuf, String> {
    static CLEAN: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    static NOCMAP: OnceLock<Result<PathBuf, String>> = OnceLock::new();
    let cell = match mode {
        MshMut::Clean => &CLEAN,
        MshMut::NoCmap => &NOCMAP,
    };
    cell.get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

/// One emitted fdaction record.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct MshAct {
    pub op: u8,
    pub dst: u8,
    pub src: u8,
}

/// POSIX-ordered reference: emitted records, final size of every file
/// (initial 4 bytes; `>` truncates, `>>` appends nothing), and the
/// parent fd each child fd names at spawn time.
pub fn plan(case: &MshCase) -> (Vec<MshAct>, Vec<u8>, [u8; 8]) {
    let mut acts = Vec::new();
    let mut cmap: [u8; 8] = [0, 1, 2, 3, 4, 5, 6, 7];
    let mut sizes = vec![FILE_SEED.len() as u8; MSH_FILES];
    let mut next = 3u8;
    if case.out_fd >= 0 && case.out_fd != 1 {
        acts.push(MshAct { op: FDACT_DUP, dst: 1, src: case.out_fd as u8 });
        acts.push(MshAct { op: FDACT_CLOSE, dst: case.out_fd as u8, src: 0 });
        cmap[1] = case.out_fd as u8;
    }
    for r in &case.redirs {
        match *r {
            MshRedir::In { file } => {
                let f = next;
                next += 1;
                acts.push(MshAct { op: FDACT_DUP, dst: 0, src: f });
                acts.push(MshAct { op: FDACT_CLOSE, dst: f, src: 0 });
                cmap[0] = f;
                let _ = file;
            }
            MshRedir::Out { file, append } => {
                let f = next;
                next += 1;
                acts.push(MshAct { op: FDACT_DUP, dst: 1, src: f });
                acts.push(MshAct { op: FDACT_CLOSE, dst: f, src: 0 });
                cmap[1] = f;
                if !append {
                    sizes[file as usize] = 0;
                }
            }
            MshRedir::FdOut { fd, file, append } => {
                let f = next;
                next += 1;
                if f != fd {
                    acts.push(MshAct { op: FDACT_DUP, dst: fd, src: f });
                    acts.push(MshAct { op: FDACT_CLOSE, dst: f, src: 0 });
                }
                cmap[fd as usize] = f;
                if !append {
                    sizes[file as usize] = 0;
                }
            }
            MshRedir::Dup { fd, src } => {
                let s = cmap[src as usize];
                acts.push(MshAct { op: FDACT_DUP, dst: fd, src: s });
                cmap[fd as usize] = s;
            }
            MshRedir::DupIn { fd, src } => {
                let s = cmap[src as usize];
                acts.push(MshAct { op: FDACT_DUP, dst: fd, src: s });
                cmap[fd as usize] = s;
            }
            MshRedir::Close { fd } => {
                acts.push(MshAct { op: FDACT_CLOSE, dst: fd, src: 0 });
                cmap[fd as usize] = 0xff;
            }
        }
    }
    (acts, sizes, cmap)
}

/// Render the generated redirection list as a command line for `msh`.
pub fn render_command(case: &MshCase) -> String {
    let mut s = String::from("true");
    for r in &case.redirs {
        match *r {
            MshRedir::In { file } => s.push_str(&format!(" < f{file}")),
            MshRedir::Out { file, append } => {
                s.push_str(&format!(" {} f{file}", if append { ">>" } else { ">" }))
            }
            MshRedir::FdOut { fd, file, append } => {
                s.push_str(&format!(" {fd}{} f{file}", if append { ">>" } else { ">" }))
            }
            MshRedir::Dup { fd, src } => s.push_str(&format!(" {fd}>&{src}")),
            MshRedir::DupIn { fd, src } => s.push_str(&format!(" {fd}<&{src}")),
            MshRedir::Close { fd } => s.push_str(&format!(" {fd}>&-")),
        }
    }
    s
}

fn hex_of(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn run_harness(exe: &Path, cmd: &str, out_fd: i8, dir: &Path) -> Result<(Vec<MshAct>, Vec<u8>), String> {
    std::fs::create_dir_all(dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    for i in 0..MSH_STAT_FILES {
        std::fs::write(dir.join(format!("f{i}")), FILE_SEED).map_err(|e| format!("write f{i}: {e}"))?;
    }
    let script = format!("H {} {}\n", hex_of(cmd.as_bytes()), out_fd);
    let mut child = Command::new(exe)
        .current_dir(dir)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn msh harness: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(script.as_bytes())
        .map_err(|e| format!("write msh harness: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait msh harness: {e}"))?;
    let text = String::from_utf8_lossy(&out.stdout);
    let line = text.lines().next().unwrap_or("");
    let f: Vec<&str> = line.split_whitespace().collect();
    if f.first().copied() != Some("R") || f.len() < 2 {
        return Err(format!("msh harness protocol error: {line}"));
    }
    let n: i32 = f[1].parse().unwrap_or(-99);
    if n < 0 {
        return Err(format!("msh parse/open failed for {cmd:?}"));
    }
    let mut acts = Vec::new();
    for tok in &f[2..] {
        let parts: Vec<&str> = tok.split(',').collect();
        if parts.len() != 3 {
            return Err(format!("bad record {tok}"));
        }
        let op = match parts[0] {
            "DUP" => FDACT_DUP,
            "CLOSE" => FDACT_CLOSE,
            _ => return Err(format!("bad op {tok}")),
        };
        acts.push(MshAct {
            op,
            dst: parts[1].parse().unwrap_or(255),
            src: parts[2].parse().unwrap_or(255),
        });
    }
    if acts.len() != n as usize {
        return Err(format!("record count mismatch: {n} vs {}", acts.len()));
    }
    let mut sizes = Vec::new();
    for i in 0..MSH_STAT_FILES {
        let md = std::fs::metadata(dir.join(format!("f{i}"))).map_err(|e| format!("stat f{i}: {e}"))?;
        sizes.push(md.len() as u8);
    }
    Ok((acts, sizes))
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct MshChecks {
    pub fdacts_ok: bool,
    pub sizes_ok: bool,
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct MshResult {
    pub checks: MshChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub acts: usize,
}

/// Direct harness probe for a raw command line (evidence / policy pins).
/// The slice's own property stays inside `MSH_MAX_REDIRS`; this entry is
/// how the observed `>4` redirection policy is pinned and reported.
pub fn harness_fdacts(cmd: &str, out_fd: i8) -> Result<(Vec<MshAct>, Vec<u8>), String> {
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let exe = exe(MshMut::Clean)?;
    let dir = build_dir().join(format!(
        "raw-{}-{}",
        std::process::id(),
        SEQ.fetch_add(1, Ordering::Relaxed)
    ));
    let r = run_harness(exe, cmd, out_fd, &dir);
    let _ = std::fs::remove_dir_all(&dir);
    r
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (raw `N>&M` source without `fd_cmap`).
pub fn run_msh_redir_clean(case: &MshCase, mutate: bool) -> Result<MshResult, String> {
    run_msh_redir(case, if mutate { MshMut::NoCmap } else { MshMut::Clean })
}

/// Differential run: real msh parser + `build_fdacts` vs the ordered model.
pub fn run_msh_redir(case: &MshCase, mode: MshMut) -> Result<MshResult, String> {
    if !case.in_support() {
        return Err("msh case out of support".into());
    }
    let exe = exe(mode)?;
    // Unique per call: tests (and campaign slices) run in parallel.
    static SEQ: AtomicU64 = AtomicU64::new(0);
    let dir = build_dir().join(format!(
        "case-{}-{}",
        std::process::id(),
        SEQ.fetch_add(1, Ordering::Relaxed)
    ));
    let (exp_acts, exp_sizes, _cmap) = plan(case);
    let cmd = render_command(case);
    let (acts, sizes) = run_harness(exe, &cmd, case.out_fd, &dir)?;
    let (acts2, sizes2) = run_harness(exe, &cmd, case.out_fd, &dir.join("replay"))?;
    let replay_identical = acts == acts2 && sizes == sizes2;
    let checks = MshChecks {
        fdacts_ok: acts == exp_acts,
        sizes_ok: sizes.get(..MSH_FILES) == Some(exp_sizes.as_slice()),
        replay_identical,
    };
    let order: [(&'static str, bool); 3] = [
        ("fdacts", checks.fdacts_ok),
        ("sizes", checks.sizes_ok),
        ("replay", checks.replay_identical),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("msh_redir:{n}"));
    let _ = std::fs::remove_dir_all(&dir);
    Ok(MshResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        acts: acts.len(),
    })
}
