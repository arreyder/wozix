//! ROCK Slice 39 `ed_dirty_write` (A2-1270): the A2-1251 (`1d7355f`)
//! `/bin/ed` dirty-flag write/quit invariants, pinned HOST-side by
//! compiling the pinned `apps/maux/ed.c` unchanged with `-DED_HOST`
//! and driving the real binary over scripted stdin in a temp dir.
//! An independent Rust reference model simulates the exact command
//! subset the scenarios use and predicts, per scenario: exit code,
//! stdout byte totals, `q`-warning / EOF-warning / cannot-create
//! stderr counts, and every written file's bytes.
//!
//! Pinned contracts (a2-1263 `4773466`, `apps/maux/ed.c`):
//! * a successful write of the WHOLE buffer (`a1 == 1 && a2 == nlines`,
//!   default or explicit `1,$`) clears `dirty` whatever file it went
//!   to -- the A2-1251 fix -- so a following `q` quits clean;
//! * a partial-range write (`1,1w`, `2,$w`, ...) leaves `dirty` set;
//! * a failed write (`total < 0`) leaves `dirty` set and errors;
//! * full-write-then-edit dirties again; an empty buffer's full
//!   write also counts as saved (`a2 == nlines == 0`);
//! * mutating commands set `dirty` and clear `warned`: insert
//!   (`insert_line_at`), delete (`delete_range`), and a substitute
//!   that actually matched (`cur = last_sub`); a no-match substitute
//!   does not dirty;
//! * `q` on a dirty buffer warns once (`buffer unsaved; q again`)
//!   and sets the error exit; a second `q` quits (exit 1); `Q`
//!   quits unconditionally; EOF on a dirty buffer warns
//!   `unsaved changes` and exits 1.

use crate::case::{EdwCase, EDW_MAX_INPUTS};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

/// The read-only A2-1263 revision marker.
const EDW_MARKERS: [(&str, &str); 1] = [("apps/maux/ed.c", "A2-1251")];

/// Resolve the pinned tree (`$A2_EDW_TREE`, the sibling `a2-1263`
/// worktree, then this repo once A2-1251 has merged into it).
pub fn edw_tree() -> Result<PathBuf, String> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if let Ok(p) = std::env::var("A2_EDW_TREE") {
        cands.push(PathBuf::from(p));
    }
    let root = crate::driver::root();
    if let Some(parent) = root.parent() {
        cands.push(parent.join("a2-1263"));
    }
    cands.push(root);
    let mut tried = Vec::new();
    for p in cands {
        if EDW_MARKERS.iter().all(|(f, needle)| {
            std::fs::read_to_string(p.join(f))
                .map(|t| t.contains(needle))
                .unwrap_or(false)
        }) {
            return Ok(p);
        }
        tried.push(p.display().to_string());
    }
    Err(format!(
        "no A2-1251 revision tree ({}); set A2_EDW_TREE",
        tried.join(", ")
    ))
}

/// Fail-closed source pins against the pinned `ed.c`.
pub fn edw_pins(tree: &Path) -> Vec<(&'static str, bool)> {
    let t = std::fs::read_to_string(tree.join("apps/maux/ed.c")).unwrap_or_default();
    vec![
        (
            "full_write_clears",
            t.contains("A w that wrote the WHOLE buffer saves it, whatever")
                && t.contains("if (a1 == 1 && a2 == nlines)\n                    dirty = 0;"),
        ),
        (
            "write_guard",
            t.contains("if (total >= 0) {")
                && t.contains("total = write_range(target, 1, 0);")
                && t.contains("wrote the whole buffer clears the dirty flag whatever file it"),
        ),
        (
            "quit_paths",
            t.contains("if (dirty && !warned) {")
                && t.contains("buffer unsaved; q again to quit")
                && t.contains("case 'Q':")
                && t.contains("unsaved changes"),
        ),
        (
            "mutators_dirty",
            t.contains("    ++nlines;\n    dirty = 1;\n    warned = 0;\n    return 0;")
                && t.contains("    nlines -= (a2 - a1 + 1);\n    dirty = 1;\n    warned = 0;")
                && t.contains("                cur = last_sub;\n                dirty = 1;\n                warned = 0;"),
        ),
    ]
}

fn pins_ok() -> bool {
    static P: OnceLock<bool> = OnceLock::new();
    *P.get_or_init(|| {
        edw_tree()
            .map(|t| edw_pins(&t).iter().all(|(_, ok)| *ok))
            .unwrap_or(false)
    })
}

/// Initial-file line pool (line 2 carries the `x` the substitute
/// scenarios need, so a substitute can be the *only* mutation).
pub const INIT_LINES: [&str; 4] = ["alpha", "xray", "gamma", "delta"];

/// One mutation of the pinned `ed.c` (applied to a temp copy only).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum EdwMut {
    Clean,
    /// Full-buffer `w` no longer clears `dirty`.
    FullNotClear,
    /// Any successful `w` clears `dirty` (partial ranges too).
    PartialClears,
    /// The `total >= 0` guard is dropped: failed writes clear too.
    FailClears,
    /// `insert_line_at` stops setting `dirty`.
    InsertNotDirty,
    /// `delete_range` stops setting `dirty`.
    DeleteNotDirty,
    /// A matched substitute stops setting `dirty`.
    SubNotDirty,
    /// An empty buffer's full write no longer counts as saved.
    EmptyFullNotClear,
    /// The warn-then-quit gate is inverted: first `q` quits dirty.
    QFirstQuits,
    /// Insert stops clearing `warned` (second warning suppressed).
    WarnedNotResetOnInsert,
}

impl EdwMut {
    fn tag(self) -> &'static str {
        match self {
            EdwMut::Clean => "clean",
            EdwMut::FullNotClear => "full-not-clear",
            EdwMut::PartialClears => "partial-clears",
            EdwMut::FailClears => "fail-clears",
            EdwMut::InsertNotDirty => "insert-not-dirty",
            EdwMut::DeleteNotDirty => "delete-not-dirty",
            EdwMut::SubNotDirty => "sub-not-dirty",
            EdwMut::EmptyFullNotClear => "empty-full-not-clear",
            EdwMut::QFirstQuits => "q-first-quits",
            EdwMut::WarnedNotResetOnInsert => "warned-not-reset-on-insert",
        }
    }
    fn index(self) -> usize {
        match self {
            EdwMut::Clean => 0,
            EdwMut::FullNotClear => 1,
            EdwMut::PartialClears => 2,
            EdwMut::FailClears => 3,
            EdwMut::InsertNotDirty => 4,
            EdwMut::DeleteNotDirty => 5,
            EdwMut::SubNotDirty => 6,
            EdwMut::EmptyFullNotClear => 7,
            EdwMut::QFirstQuits => 8,
            EdwMut::WarnedNotResetOnInsert => 9,
        }
    }
}

fn patch(text: &str, needle: &str, repl: &str, what: &str) -> Result<String, String> {
    let hits = text.matches(needle).count();
    if hits != 1 {
        return Err(format!("{what} mutation site not unique ({hits} hits)"));
    }
    Ok(text.replace(needle, repl))
}

fn build_dir(mode: EdwMut) -> PathBuf {
    crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-edw-build-{}-{}",
        std::process::id(),
        mode.tag()
    )))
}

fn build_exe(mode: EdwMut) -> Result<PathBuf, String> {
    let tree = edw_tree()?;
    let dir = build_dir(mode);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let src_path = tree.join("apps/maux/ed.c");
    let mut src = std::fs::read_to_string(&src_path)
        .map_err(|e| format!("read {}: {e}", src_path.display()))?;
    let full = "if (a1 == 1 && a2 == nlines)";
    match mode {
        EdwMut::FullNotClear => {
            src = patch(&src, full, "if (0) /* A2-1270 mutation */", "FullNotClear")?;
        }
        EdwMut::PartialClears => {
            src = patch(&src, full, "if (1) /* A2-1270 mutation */", "PartialClears")?;
        }
        EdwMut::EmptyFullNotClear => {
            src = patch(
                &src,
                full,
                "if (a1 == 1 && a2 == nlines && nlines > 0) /* A2-1270 mutation */",
                "EmptyFullNotClear",
            )?;
        }
        EdwMut::FailClears => {
            src = patch(&src, "if (total >= 0) {", "if (1) { /* A2-1270 mutation */", "FailClears")?;
        }
        EdwMut::InsertNotDirty => {
            src = patch(
                &src,
                "    ++nlines;\n    dirty = 1;\n    warned = 0;\n    return 0;",
                "    ++nlines;\n    warned = 0;\n    return 0; /* A2-1270 mutation */",
                "InsertNotDirty",
            )?;
        }
        EdwMut::WarnedNotResetOnInsert => {
            src = patch(
                &src,
                "    ++nlines;\n    dirty = 1;\n    warned = 0;\n    return 0;",
                "    ++nlines;\n    dirty = 1;\n    return 0; /* A2-1270 mutation */",
                "WarnedNotResetOnInsert",
            )?;
        }
        EdwMut::DeleteNotDirty => {
            src = patch(
                &src,
                "    nlines -= (a2 - a1 + 1);\n    dirty = 1;\n    warned = 0;",
                "    nlines -= (a2 - a1 + 1);\n    warned = 0; /* A2-1270 mutation */",
                "DeleteNotDirty",
            )?;
        }
        EdwMut::SubNotDirty => {
            src = patch(
                &src,
                "                cur = last_sub;\n                dirty = 1;\n                warned = 0;",
                "                cur = last_sub;\n                warned = 0; /* A2-1270 mutation */",
                "SubNotDirty",
            )?;
        }
        EdwMut::QFirstQuits => {
            src = patch(
                &src,
                "if (dirty && !warned) {",
                "if (dirty && warned) { /* A2-1270 mutation */",
                "QFirstQuits",
            )?;
        }
        EdwMut::Clean => {}
    }
    if !src.contains("A2-1251") || !src.contains("if (total >= 0)") && mode == EdwMut::Clean {
        return Err("mutated source lost a contract marker".into());
    }
    std::fs::write(dir.join("ed.c"), &src).map_err(|e| e.to_string())?;
    let gcc = std::env::var("A2_GCC").unwrap_or_else(|_| "gcc".to_string());
    let exe = dir.join("ed_host");
    let st = Command::new(&gcc)
        .args(["-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-DED_HOST"])
        .arg(dir.join("ed.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .map_err(|e| format!("spawn gcc: {e}"))?;
    if !st.status.success() {
        return Err(format!(
            "gcc ed_dirty_write ({}) failed: {}",
            mode.tag(),
            String::from_utf8_lossy(&st.stderr)
        ));
    }
    Ok(exe)
}

fn exe(mode: EdwMut) -> Result<&'static PathBuf, String> {
    static S: [OnceLock<Result<PathBuf, String>>; 10] = [
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
        OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(), OnceLock::new(),
    ];
    S[mode.index()].get_or_init(|| build_exe(mode)).as_ref().map_err(|e| e.clone())
}

/// Reference simulation of the exact command subset scenarios emit.
#[derive(Clone, Debug)]
struct Sim {
    lines: Vec<String>,
    dirty: bool,
    warned: bool,
    had_error: bool,
    quit: bool,
    script: String,
    totals: Vec<i64>,
    files: Vec<(String, String)>,
    q_warnings: i64,
    eof_warnings: i64,
    create_errors: i64,
}

impl Sim {
    fn new(lines: Vec<String>) -> Self {
        Sim {
            lines,
            dirty: false,
            warned: false,
            had_error: false,
            quit: false,
            script: String::new(),
            totals: Vec::new(),
            files: Vec::new(),
            q_warnings: 0,
            eof_warnings: 0,
            create_errors: 0,
        }
    }
    fn append_x(&mut self) {
        self.script.push_str("a\nx\n.\n");
        self.lines.push("x".to_string());
        self.dirty = true;
        self.warned = false;
    }
    fn delete_all(&mut self) {
        self.script.push_str("1,$d\n");
        self.lines.clear();
        self.dirty = true;
        self.warned = false;
    }
    fn delete_one(&mut self) {
        self.script.push_str("1d\n");
        self.lines.remove(0);
        self.dirty = true;
        self.warned = false;
    }
    fn bytes_of(lines: &[String]) -> i64 {
        lines.iter().map(|l| l.len() as i64 + 1).sum()
    }
    /// Successful `w` of `range` (1-based inclusive) to `target`
    /// (the on-disk name it lands in); the dirty-clear rule is the
    /// A2-1251 full-buffer condition.
    fn write_ok(&mut self, cmd: &str, a1: usize, a2: usize, target: &str) {
        self.script.push_str(cmd);
        self.script.push('\n');
        let n = self.lines.len();
        let (lo, hi) = if n == 0 { (1usize, 0usize) } else { (a1, a2) };
        let slice: Vec<String> = if hi >= lo && lo <= n {
            self.lines[lo - 1..hi.min(n)].to_vec()
        } else {
            Vec::new()
        };
        let total = Self::bytes_of(&slice);
        self.totals.push(total);
        let content: String = slice.iter().map(|l| format!("{l}\n")).collect();
        self.files.push((target.to_string(), content));
        if a1 == 1 && a2 == n {
            self.dirty = false;
        }
        let _ = (lo, hi);
    }
    fn write_fail(&mut self, cmd: &str) {
        self.script.push_str(cmd);
        self.script.push('\n');
        self.create_errors += 1;
        self.had_error = true;
    }
    fn q(&mut self) {
        self.script.push_str("q\n");
        if self.dirty && !self.warned {
            self.warned = true;
            self.had_error = true;
            self.q_warnings += 1;
        } else {
            self.quit = true;
        }
    }
    /// Script ends here: EOF on a dirty, unquit buffer warns.
    fn finish(mut self) -> Obs {
        if !self.quit && self.dirty {
            self.eof_warnings += 1;
            self.had_error = true;
        }
        Obs {
            exit: if self.had_error { 1 } else { 0 },
            totals: self.totals,
            files: self.files,
            q_warnings: self.q_warnings,
            eof_warnings: self.eof_warnings,
            create_errors: self.create_errors,
            script: self.script,
        }
    }
}

/// What one scenario run must produce.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Obs {
    pub exit: i32,
    pub totals: Vec<i64>,
    pub files: Vec<(String, String)>,
    pub q_warnings: i64,
    pub eof_warnings: i64,
    pub create_errors: i64,
    #[serde(skip)]
    pub script: String,
}

fn init_lines(a: u8) -> Vec<String> {
    INIT_LINES[..a as usize].iter().map(|s| s.to_string()).collect()
}

fn has_fname(a: u8) -> bool {
    a >= 1
}

/// Build one scenario: (expected observables, stdin script, initial
/// file line count `0` = no file argument). Kinds:
///   a = initial lines (0 = no file; 1..=4 = existing f.txt)
///   0 full write: b target (0 new explicit, 1 current explicit,
///       2 current default), c range form (0 default, 1 `1,$`),
///       d bit0 = mutate again after the write
///   1 partial write: b range (0 `1,1w`, 1 `1,n-1w`, 2 `2,$w`)
///   2 mutate-then-q: b (0 append, 1 delete-one, 2 substitute-hit,
///       3 substitute-miss, 4 delete-all)
///   3 failed write: b range form; dirty must survive
///   4 empty-buffer full write (init 3 lines, delete all, write)
///   5 quit variants: b (0 q,q  1 Q  2 q+EOF  3 re-warn  4 clean q)
fn build_scenario(kind: u8, a: u8, b: u8, c: u8, d: u8) -> (Obs, u8) {
    let eff_init = |min: u8| if a >= min { a } else { min };
    match kind {
        0 => {
            let init = a;
            let mut s = Sim::new(init_lines(init));
            if init >= 1 {
                s.totals.push(Sim::bytes_of(&s.lines.clone()));
            }
            s.append_x();
            let n = s.lines.len();
            let range = if c == 0 { "" } else { "1,$" };
            let (cmd, target) = match (b, has_fname(init)) {
                (1, true) => (format!("{range}w f.txt"), "f.txt"),
                (2, true) => (format!("{range}w"), "f.txt"),
                _ => (format!("{range}w out.txt"), "out.txt"),
            };
            s.write_ok(&cmd, 1, n, target);
            if d & 1 == 1 {
                s.append_x();
            }
            s.q();
            (s.finish(), init)
        }
        1 => {
            let init = eff_init(2);
            let mut s = Sim::new(init_lines(init));
            s.totals.push(Sim::bytes_of(&s.lines.clone()));
            s.append_x();
            let n = s.lines.len();
            let (cmd, lo, hi) = match b {
                0 => ("1,1w out.txt".to_string(), 1usize, 1usize),
                1 => (format!("1,{}w out.txt", n - 1), 1, n - 1),
                _ => ("2,$w out.txt".to_string(), 2, n),
            };
            s.write_ok(&cmd, lo, hi, "out.txt");
            s.q();
            (s.finish(), init)
        }
        2 => {
            let (init, mut s) = match b {
                2 | 3 => {
                    let init = eff_init(2);
                    let mut s = Sim::new(init_lines(init));
                    s.totals.push(Sim::bytes_of(&s.lines.clone()));
                    (init, s)
                }
                1 | 4 => {
                    let init = eff_init(1);
                    let mut s = Sim::new(init_lines(init));
                    s.totals.push(Sim::bytes_of(&s.lines.clone()));
                    (init, s)
                }
                _ => {
                    let mut s = Sim::new(init_lines(a));
                    if a >= 1 {
                        s.totals.push(Sim::bytes_of(&s.lines.clone()));
                    }
                    (a, s)
                }
            };
            match b {
                0 => s.append_x(),
                1 => s.delete_one(),
                4 => s.delete_all(),
                2 => {
                    s.script.push_str("2s/x/y/\n");
                    s.lines[1] = "yray".to_string();
                    s.dirty = true;
                    s.warned = false;
                }
                _ => {
                    s.script.push_str("1s/zzz/yyy/\n");
                    s.had_error = true; // "no match", dirty untouched
                }
            }
            s.q();
            let _ = &mut s;
            (s.finish(), init)
        }
        3 => {
            let init = a;
            let mut s = Sim::new(init_lines(init));
            if init >= 1 {
                s.totals.push(Sim::bytes_of(&s.lines.clone()));
            }
            s.append_x();
            let range = if b == 0 { "" } else { "1,$" };
            s.write_fail(&format!("{range}w /no/such/dir/out.txt"));
            s.q();
            (s.finish(), init)
        }
        4 => {
            let init = 3u8;
            let mut s = Sim::new(init_lines(init));
            s.totals.push(Sim::bytes_of(&s.lines.clone()));
            s.delete_all();
            match (b, c) {
                // An explicit `1,$` range on an empty buffer fails
                // address resolution (`invalid address`) before any
                // write: dirty survives. Only the default range
                // reaches the empty-buffer write special case.
                (_, 1) => {
                    let cmd = match b {
                        1 => "1,$w f.txt",
                        2 => "1,$w",
                        _ => "1,$w out.txt",
                    };
                    s.script.push_str(cmd);
                    s.script.push('\n');
                    s.had_error = true;
                }
                (1, _) => s.write_ok("w f.txt", 1, 0, "f.txt"),
                (2, _) => s.write_ok("w", 1, 0, "f.txt"),
                _ => s.write_ok("w out.txt", 1, 0, "out.txt"),
            }
            s.q();
            (s.finish(), init)
        }
        _ => {
            // kind 5: quit variants
            let init = eff_init(1);
            let mut s = Sim::new(init_lines(init));
            s.totals.push(Sim::bytes_of(&s.lines.clone()));
            if b == 4 {
                s.q();
                return (s.finish(), init);
            }
            s.append_x();
            match b {
                0 => {
                    s.q();
                    if !s.quit {
                        s.q();
                    }
                }
                1 => {
                    s.script.push_str("Q\n");
                    s.quit = true;
                }
                2 => {
                    s.q(); // warns; EOF then warns again in finish
                }
                _ => {
                    // b == 3: q warns, mutate resets `warned`, q warns
                    // again, second q quits.
                    s.q();
                    s.append_x();
                    s.q();
                    if !s.quit {
                        s.q();
                    }
                }
            }
            (s.finish(), init)
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct RunObs {
    obs: Obs,
    stdout: String,
    stderr: String,
}

fn run_scenario(exe: &Path, mode: EdwMut, idx: usize, input: &crate::case::EdwInput) -> Result<RunObs, String> {
    use std::io::Write as _;
    static CTR: AtomicU64 = AtomicU64::new(0);
    let n = CTR.fetch_add(1, Ordering::Relaxed);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!(
        "a2-ephyra-edw-{}-{}-{n}-{idx}",
        std::process::id(),
        mode.tag()
    )));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let (expected, init) = build_scenario(input.kind, input.a, input.b, input.c, input.d);
    if init >= 1 {
        let content: String = init_lines(init).iter().map(|l| format!("{l}\n")).collect();
        std::fs::write(dir.join("f.txt"), content).map_err(|e| e.to_string())?;
    }
    let mut cmd = Command::new(exe);
    cmd.current_dir(&dir);
    cmd.stdin(Stdio::piped()).stdout(Stdio::piped()).stderr(Stdio::piped());
    if init >= 1 {
        cmd.arg(dir.join("f.txt"));
    }
    let mut child = cmd.spawn().map_err(|e| format!("spawn ed host: {e}"))?;
    child
        .stdin
        .as_mut()
        .ok_or("no stdin")?
        .write_all(expected.script.as_bytes())
        .map_err(|e| format!("write ed stdin: {e}"))?;
    let out = child.wait_with_output().map_err(|e| format!("wait ed: {e}"))?;
    let stdout = String::from_utf8_lossy(&out.stdout).to_string();
    let stderr = String::from_utf8_lossy(&out.stderr).to_string();
    let exit = out.status.code().unwrap_or(-1);
    let totals: Vec<i64> = stdout
        .lines()
        .filter_map(|l| l.trim().parse::<i64>().ok())
        .collect();
    let mut files: Vec<(String, String)> = Vec::new();
    for (name, _) in &expected.files {
        let content = std::fs::read_to_string(dir.join(name)).unwrap_or_else(|_| "<missing>".to_string());
        files.push((name.clone(), content));
    }
    let obs = Obs {
        exit,
        totals,
        files,
        q_warnings: stderr.matches("buffer unsaved; q again").count() as i64,
        eof_warnings: stderr.matches("ed: warning: unsaved changes").count() as i64,
        create_errors: stderr.matches("cannot create file").count() as i64,
        script: String::new(),
    };
    let _ = std::fs::remove_dir_all(&dir);
    Ok(RunObs { obs, stdout, stderr })
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct EdwChecks {
    pub full_clears: bool,
    pub partial_keeps: bool,
    pub mutate_sets: bool,
    pub fail_keeps: bool,
    pub empty_full: bool,
    pub quit_variants: bool,
    pub pin: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct EdwRun {
    pub checks: EdwChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub inputs: usize,
    #[serde(skip)]
    pub detail: String,
}

/// Differential run: pinned `ed` (temp host build) vs the reference
/// model, every scenario executed twice for replay identity.
pub fn run_edw(case: &EdwCase, mode: EdwMut) -> Result<EdwRun, String> {
    if !case.in_support() {
        return Err("ed_dirty_write case out of support".into());
    }
    let exe = exe(mode)?.clone();
    let mut checks = EdwChecks {
        full_clears: true,
        partial_keeps: true,
        mutate_sets: true,
        fail_keeps: true,
        empty_full: true,
        quit_variants: true,
        pin: pins_ok(),
        replay: true,
    };
    let mut detail = String::new();
    for (idx, input) in case.inputs.iter().enumerate() {
        let (expected, _) = build_scenario(input.kind, input.a, input.b, input.c, input.d);
        let r1 = run_scenario(&exe, mode, idx, input)?;
        let r2 = run_scenario(&exe, mode, idx, input)?;
        if r1 != r2 {
            checks.replay = false;
        }
        let ok = r1.obs.exit == expected.exit
            && r1.obs.totals == expected.totals
            && r1.obs.files == expected.files
            && r1.obs.q_warnings == expected.q_warnings
            && r1.obs.eof_warnings == expected.eof_warnings
            && r1.obs.create_errors == expected.create_errors;
        if !ok {
            detail.push_str(&format!(
                "input{idx} kind{} a{} b{} c{} d{}: dut exit{} totals{:?} q{} eof{} create{} files{:?} stdout={:?} stderr={:?} | ref exit{} totals{:?} q{} eof{} create{} files{:?} script={:?}\n",
                input.kind, input.a, input.b, input.c, input.d,
                r1.obs.exit, r1.obs.totals, r1.obs.q_warnings, r1.obs.eof_warnings,
                r1.obs.create_errors, r1.obs.files, r1.stdout, r1.stderr,
                expected.exit, expected.totals, expected.q_warnings,
                expected.eof_warnings, expected.create_errors, expected.files,
                expected.script,
            ));
            match input.kind {
                0 => checks.full_clears = false,
                1 => checks.partial_keeps = false,
                2 => checks.mutate_sets = false,
                3 => checks.fail_keeps = false,
                4 => checks.empty_full = false,
                _ => checks.quit_variants = false,
            }
        }
    }
    let order: [(&str, bool); 8] = [
        ("pin", checks.pin),
        ("full_clears", checks.full_clears),
        ("partial_keeps", checks.partial_keeps),
        ("mutate_sets", checks.mutate_sets),
        ("fail_keeps", checks.fail_keeps),
        ("empty_full", checks.empty_full),
        ("quit_variants", checks.quit_variants),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("edw:{n}"));
    Ok(EdwRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        inputs: case.inputs.len(),
        detail,
    })
}

/// A mismatch report for tests/evidence.
pub fn diff_report(case: &EdwCase) -> Result<String, String> {
    let run = run_edw(case, EdwMut::Clean)?;
    Ok(if run.detail.is_empty() {
        "no differences\n".to_string()
    } else {
        run.detail.clone()
    })
}

/// `find_failure` adapter: `mutate = true` selects the primary
/// mutation (a full-buffer `w` that no longer clears `dirty`).
pub fn run_edw_clean(case: &EdwCase, mutate: bool) -> Result<EdwRun, String> {
    run_edw(case, if mutate { EdwMut::FullNotClear } else { EdwMut::Clean })
}

/// The maximum inputs the case model allows (kept here for the runner).
pub const EDW_CAP: usize = EDW_MAX_INPUTS;

/// All non-clean mutations, for the mutation-kill evidence test.
pub const EDW_MUTATIONS: [EdwMut; 9] = [
    EdwMut::FullNotClear,
    EdwMut::PartialClears,
    EdwMut::FailClears,
    EdwMut::InsertNotDirty,
    EdwMut::DeleteNotDirty,
    EdwMut::SubNotDirty,
    EdwMut::EmptyFullNotClear,
    EdwMut::QFirstQuits,
    EdwMut::WarnedNotResetOnInsert,
];

#[cfg(test)]
mod tests {
    use super::*;

    fn case1(kind: u8, a: u8, b: u8, c: u8, d: u8) -> EdwCase {
        EdwCase {
            inputs: vec![crate::case::EdwInput { kind, a, b, c, d }],
        }
    }

    #[test]
    fn clean_pins_pass_on_witnesses() {
        for (k, a, b, c, d) in [
            (0u8, 0u8, 0u8, 0u8, 0u8), // no-file repro: append, w new, q
            (0, 3, 0, 0, 0),           // append, w other file, q
            (0, 3, 1, 0, 0),           // w current file explicit
            (0, 3, 2, 0, 0),           // w (default target)
            (0, 3, 0, 1, 0),           // 1,$w other
            (0, 3, 2, 1, 0),           // 1,$w default
            (0, 3, 0, 0, 1),           // full w, edit again, q warns
            (1, 2, 0, 0, 0),           // 1,1w keeps dirty
            (1, 3, 1, 0, 0),           // 1,n-1w keeps dirty
            (1, 3, 2, 0, 0),           // 2,$w keeps dirty
            (2, 1, 0, 0, 0),           // append dirties
            (2, 2, 1, 0, 0),           // delete-one dirties
            (2, 3, 2, 0, 0),           // substitute-hit dirties
            (2, 2, 3, 0, 0),           // substitute-miss: no dirty
            (2, 2, 4, 0, 0),           // delete-all dirties
            (3, 1, 0, 0, 0),           // failed w keeps dirty
            (3, 0, 1, 0, 0),           // failed 1,$w, no file
            (4, 0, 0, 0, 0),           // empty full w (other file)
            (4, 0, 2, 1, 0),           // empty 1,$w (current)
            (5, 2, 0, 0, 0),           // q warns, q quits
            (5, 2, 1, 0, 0),           // Q unconditional
            (5, 2, 2, 0, 0),           // q then EOF
            (5, 2, 3, 0, 0),           // mutate resets warned
            (5, 2, 4, 0, 0),           // clean q
        ] {
            let case = case1(k, a, b, c, d);
            let run = run_edw(&case, EdwMut::Clean).expect("clean run");
            assert!(run.passed, "kind{k} a{a} b{b} c{c} d{d}: {}", run.detail);
        }
    }

    #[test]
    fn mutations_kill_with_distinct_signatures() {
        let witnesses: [(EdwMut, EdwCase); 9] = [
            (EdwMut::FullNotClear, case1(0, 0, 0, 0, 0)),
            (EdwMut::PartialClears, case1(1, 2, 0, 0, 0)),
            (EdwMut::FailClears, case1(3, 1, 0, 0, 0)),
            (EdwMut::InsertNotDirty, case1(2, 1, 0, 0, 0)),
            (EdwMut::DeleteNotDirty, case1(2, 2, 1, 0, 0)),
            (EdwMut::SubNotDirty, case1(2, 3, 2, 0, 0)),
            (EdwMut::EmptyFullNotClear, case1(4, 0, 0, 0, 0)),
            (EdwMut::QFirstQuits, case1(5, 2, 0, 0, 0)),
            (EdwMut::WarnedNotResetOnInsert, case1(5, 2, 3, 0, 0)),
        ];
        let mut sigs = std::collections::BTreeSet::new();
        for (m, case) in witnesses {
            let clean = run_edw(&case, EdwMut::Clean).expect("clean run");
            assert!(clean.passed, "{m:?} witness not clean: {}", clean.detail);
            let run = run_edw(&case, m).expect("mutant run");
            assert!(!run.passed, "{m:?} survived");
            if let Some(s) = &run.failure_signature {
                sigs.insert(s.clone());
            }
        }
        assert!(sigs.len() >= 4, "distinct signatures: {sigs:?}");
    }
}
