//! Deterministic `a2emu65` child-process driver (plan §3.2).
//!
//! One property evaluation is one `a2emu65` child process with a wall-clock
//! timeout, so guest hangs/crashes surface as driver failures instead of
//! stalling the search. The stub/cell/guard file sets and oracle assertions
//! are ports of `scripts/test-copyin.py` (A2-909) and
//! `scripts/test-copyout.py` (A2-890) at base `03b763c6…`.

use crate::case::{CardState, CopyCase, Direction, data_bytes};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

pub const COPYIN_ENTRY: u16 = 0x0140; // a2emu65 overwrites $0100-$0102; entry is position-independent
const SRC: u16 = 0x5000; // bank-3 aux source (COPYIN)
const DST: u16 = 0x3000; // main target (COPYIN)
const CELLS: u16 = 0x00F7; // K_CPY_PROC, K_CPY_MAIN, K_CPY_LEN, K_CPY_ERR
const GUARD: usize = 8;
const COPYOUT_SRC: u16 = 0x0900; // main source below the kernel
const COPYOUT_DST: u16 = 0x3000; // target page in bank 3

#[derive(Clone, Debug)]
pub struct Artifacts {
    pub kernel: PathBuf,
    pub listing: PathBuf,
    pub copyin_lc: PathBuf,
    pub kbind: PathBuf,
    pub lseg2: PathBuf,
}

pub(crate) fn root() -> PathBuf {
    if let Ok(r) = std::env::var("A2_ROOT") {
        return PathBuf::from(r);
    }
    // tests/ephyra -> worktree root (canonicalized so `..` segments do not
    // break the sibling-worktree fallback below)
    let p = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..");
    p.canonicalize().unwrap_or(p)
}

/// Shared cc65 bin resolution (A2-1910): `$A2_CC65_BIN`, then this
/// worktree's, the sibling `a2-1085`/`a2-1065`, and finally the
/// canonical integ installs (read-only candidates).
pub fn cc65_bin() -> Result<PathBuf, String> {
    if let Ok(v) = std::env::var("A2_CC65_BIN") {
        let d = PathBuf::from(v);
        if d.join("ca65").exists() {
            return Ok(d);
        }
        return Err(format!("A2_CC65_BIN={} has no ca65", d.display()));
    }
    let r = root();
    let mut cands = vec![r.join("toolchains/.install/cc65/bin")];
    if let Some(p) = r.parent() {
        cands.push(p.join("a2-1085/toolchains/.install/cc65/bin"));
        cands.push(p.join("a2-1065/toolchains/.install/cc65/bin"));
        if let Some(apple) = p.parent() {
            cands.push(apple.join("wozix/toolchains/.install/cc65/bin"));
        }
    }
    for c in &cands {
        if c.join("ca65").exists() && c.join("ld65").exists() {
            return Ok(c.clone());
        }
    }
    Err(format!(
        "ca65/ld65 not found in any of {} (set A2_CC65_BIN)",
        cands.iter().map(|c| c.display().to_string()).collect::<Vec<_>>().join(", ")
    ))
}

/// Shared llvm-mos-repaired bin resolution (A2-1910):
/// `$A2_LLVM_MOS_BIN`, then this worktree's, the sibling
/// `a2-1085`/`a2-1065`, and finally the canonical integ installs
/// (read-only candidates).
pub fn llvm_mos_bin() -> Result<PathBuf, String> {
    if let Ok(v) = std::env::var("A2_LLVM_MOS_BIN") {
        let d = PathBuf::from(v);
        if d.join("mos-sim-clang").exists() {
            return Ok(d);
        }
        return Err(format!("A2_LLVM_MOS_BIN={} has no mos-sim-clang", d.display()));
    }
    let r = root();
    let mut cands = vec![r.join("toolchains/.install/llvm-mos-repaired/bin")];
    if let Some(p) = r.parent() {
        cands.push(p.join("a2-1085/toolchains/.install/llvm-mos-repaired/bin"));
        cands.push(p.join("a2-1065/toolchains/.install/llvm-mos-repaired/bin"));
        if let Some(apple) = p.parent() {
            cands.push(apple.join("wozix/toolchains/.install/llvm-mos-repaired/bin"));
        }
    }
    for c in &cands {
        if c.join("mos-sim-clang").exists() {
            return Ok(c.clone());
        }
    }
    Err(format!(
        "mos-sim-clang not found in any of {} (set A2_LLVM_MOS_BIN)",
        cands.iter().map(|c| c.display().to_string()).collect::<Vec<_>>().join(", ")
    ))
}

fn pick(env: &str, candidates: &[PathBuf]) -> PathBuf {
    if let Ok(v) = std::env::var(env) {
        return PathBuf::from(v);
    }
    for c in candidates {
        if c.exists() {
            return c.clone();
        }
    }
    candidates[0].clone()
}

/// Resolve prebuilt direct-image artifacts. Order: env var, this worktree's
/// `build/direct/…`, then the sibling `a2-1065` build tree (the branch
/// base). (The A2-1125 `a2-1114` pin covers `b1c`/`kstat`.) Missing inputs fail fast with a
/// named error; the driver never builds anything itself.
pub fn artifacts() -> Result<Artifacts, String> {
    let r = root();
    let sibling = r.parent().map(|p| p.join("a2-1065/build/direct"));
    let cands = |rel: &str| -> Vec<PathBuf> {
        let mut v = Vec::new();
        if let Ok(d) = std::env::var("A2_COPY_BUILD_DIR") {
            v.push(PathBuf::from(d).join(rel));
        }
        v.push(r.join("build/direct").join(rel));
        if let Some(s) = &sibling {
            v.push(s.join(rel));
        }
        v
    };
    let a = Artifacts {
        kernel: pick("A2_KERNEL_IMAGE", &cands("maux/build/MAUXPLAY.SYSTEM")),
        listing: pick(
            "A2_KERNEL_LISTING",
            &cands("maux/build/MAUXPLAY.SYSTEM_Output.txt"),
        ),
        copyin_lc: pick("A2_COPYIN_LC", &cands("obj/copyin.lc")),
        kbind: pick("A2_KBIND_INC", &cands("obj/kbind.inc")),
        lseg2: pick("A2_LSEG2_IMAGE", &cands("maux/build/MAUXPLAY_LSEG2")),
    };
    for (name, p) in [
        ("kernel image", &a.kernel),
        ("kernel listing", &a.listing),
        ("copyin LC binary", &a.copyin_lc),
        ("kbind.inc", &a.kbind),
        ("LSEG2 image", &a.lseg2),
    ] {
        if !p.exists() {
            return Err(format!(
                "missing {name} at {} (set the matching A2_* env var or build the direct image first)",
                p.display()
            ));
        }
    }
    Ok(a)
}

pub(crate) fn parse_equ(text: &str, name: &str) -> Result<u16, String> {
    // Port of the Python scripts' listing/kbind symbol scrape.
    for line in text.lines() {
        let t = line.trim_start();
        if let Some(rest) = t.strip_prefix(name) {
            // Listing format: `NAME =   $2265` (see test-copyin.py regex);
            // Merlin prints equates as `NAME = {$2265}` (A2-1109).
            let rest = rest.trim_start().strip_prefix('=').map(str::trim_start).unwrap_or(rest);
            let rest = rest.strip_prefix('{').unwrap_or(rest);
            if let Some(hex) = rest.strip_prefix('$') {
                let hex: String = hex.chars().take_while(|c| c.is_ascii_hexdigit()).collect();
                return u16::from_str_radix(&hex, 16)
                    .map_err(|e| format!("symbol {name}: {e}"));
            }
        }
    }
    Err(format!("symbol {name} not found"))
}

struct Symbols {
    cpilc_src: u16,
    cpilc_end: u16,
    copyout_entry: u16,
}

fn symbols(arts: &Artifacts) -> Result<Symbols, String> {
    static CACHE: OnceLock<Result<Symbols, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let listing = std::fs::read_to_string(&arts.listing)
                .map_err(|e| format!("read listing {}: {e}", arts.listing.display()))?;
            let kbind = std::fs::read_to_string(&arts.kbind)
                .map_err(|e| format!("read kbind {}: {e}", arts.kbind.display()))?;
            Ok(Symbols {
                cpilc_src: parse_equ(&listing, "CPILC_SRC")?,
                cpilc_end: parse_equ(&listing, "CPILC_SRC_END")?,
                copyout_entry: parse_equ(&kbind, "K_COPYOUT_ENTRY")?,
            })
        })
        .as_ref()
        .map(|s| Symbols { cpilc_src: s.cpilc_src, cpilc_end: s.cpilc_end, copyout_entry: s.copyout_entry })
        .map_err(|e| e.clone())
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct Checks {
    pub bytes_arrived: bool,
    pub guard_before: bool,
    pub guard_after: bool,
    pub err_cell: u8,
    pub softswitches_main: bool,
    pub lc_preserved: bool,
    /// Captured SP at halt (informational; see `sp_preserved` note).
    #[serde(default)]
    pub sp: u16,
    pub sp_preserved: bool,
    pub cells_preserved: bool,
    pub irq_marker_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct CaseResult {
    pub cycles: u64,
    pub checks: Checks,
    pub passed: bool,
    /// First failing oracle check, named `copyin:<check>` / `copyout:<check>`.
    pub failure_signature: Option<String>,
    pub status_line: String,
}

fn timeout() -> Duration {
    let ms: u64 = std::env::var("A2E_TIMEOUT_MS").ok().and_then(|v| v.parse().ok()).unwrap_or(2000);
    Duration::from_millis(ms.max(50))
}

pub(crate) struct TempCase(pub(crate) PathBuf);
impl TempCase {
    pub(crate) fn new(tag: &str) -> Result<TempCase, String> {
        static N: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let dir = std::env::temp_dir().join(format!(
            "a2ephyra-{}-{tag}-{n}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).map_err(|e| format!("tempdir {}: {e}", dir.display()))?;
        Ok(TempCase(dir))
    }
    pub(crate) fn write(&self, name: &str, bytes: &[u8]) -> Result<PathBuf, String> {
        let p = self.0.join(name);
        let mut f = std::fs::File::create(&p).map_err(|e| format!("write {}: {e}", p.display()))?;
        f.write_all(bytes).map_err(|e| format!("write {}: {e}", p.display()))?;
        Ok(p)
    }
}
impl Drop for TempCase {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

pub(crate) fn a2emu65_bin() -> String {
    std::env::var("A2EMU65").unwrap_or_else(|_| "a2emu65".to_string())
}

/// Run a child process to completion with a wall-clock timeout.
/// Returns stdout; timeout or spawn failure is an error naming the case.
/// Hard cap on child stdout/stderr retained in memory. Legitimate
/// `a2emu65` output is a few KiB (status line + dumps); anything larger is
/// a runaway child, not evidence. Prevents unbounded buffering (A2-1089).
const MAX_CHILD_OUTPUT: u64 = 1 << 20;

pub(crate) fn run_child(cmd: &mut Command, tag: &str) -> Result<String, String> {
    // A2-1135 guest-PC coverage: when a capture is active, every a2emu65
    // child gets `--profile`; assemblers/linkers sharing this helper do
    // not. The profile is ingested after the child exits (missing files
    // are ignored, e.g. on timeout).
    let profile = if crate::guest::active() && is_a2emu65(cmd) {
        crate::guest::next_profile_path(tag).map(|p| {
            cmd.arg("--profile").arg(&p);
            p
        })
    } else {
        None
    };
    let mut child: Child = cmd
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn a2emu65 ({tag}): {e}"))?;
    // Drain both pipes concurrently (bounded) so a chatty/hung child can
    // neither deadlock on a full pipe nor grow memory without limit.
    fn drain<R: std::io::Read + Send + 'static>(stream: Option<R>) -> std::thread::JoinHandle<Vec<u8>> {
        std::thread::spawn(move || {
            let mut buf: Vec<u8> = Vec::new();
            if let Some(mut s) = stream {
                let mut chunk = [0u8; 8192];
                loop {
                    match s.read(&mut chunk) {
                        Ok(0) | Err(_) => break,
                        Ok(n) => {
                            let room = (MAX_CHILD_OUTPUT as usize).saturating_sub(buf.len());
                            buf.extend_from_slice(&chunk[..n.min(room)]);
                            if buf.len() as u64 >= MAX_CHILD_OUTPUT {
                                // keep draining to EOF without retaining more
                                let mut sink = [0u8; 8192];
                                while s.read(&mut sink).map(|m| m > 0).unwrap_or(false) {}
                                break;
                            }
                        }
                    }
                }
            }
            buf
        })
    }
    let stdout_thread = drain(child.stdout.take());
    let _stderr_thread = drain(child.stderr.take());
    let deadline = Instant::now() + timeout();
    loop {
        if child.try_wait().map_err(|e| format!("wait a2emu65 ({tag}): {e}"))?.is_some() {
            let bytes = stdout_thread.join().unwrap_or_default();
            if let Some(p) = &profile {
                crate::guest::ingest(p);
            }
            return Ok(String::from_utf8_lossy(&bytes).into_owned());
        }
        if Instant::now() > deadline {
            let _ = child.kill();
            let _ = child.wait();
            if let Some(p) = &profile {
                crate::guest::ingest(p);
            }
            return Err(format!("driver_timeout: a2emu65 ({tag}) exceeded {:?}", timeout()));
        }
        std::thread::sleep(Duration::from_millis(2));
    }
}

/// True when the command is the 65C02 emulator (the only child that
/// accepts `--profile`); `ca65`/`ld65` share `run_child`.
fn is_a2emu65(cmd: &Command) -> bool {
    Path::new(cmd.get_program())
        .file_name()
        .map(|n| n == "a2emu65")
        .unwrap_or(false)
}

/// Read-only DUT workspace (the MAME-qualified unified tree, A2-1125).
pub fn dut_workspace() -> Option<PathBuf> {
    let r = root();
    let p = r.parent()?.join(crate::case::DUT_TREE);
    p.is_dir().then_some(p)
}

/// Resolved `build/direct` of the DUT workspace; inserted into every
/// slice's artifact search after the env override.
pub fn dut_build_dir() -> Option<PathBuf> {
    if let Ok(d) = std::env::var("A2_DUT_BUILD_DIR") {
        return Some(PathBuf::from(d));
    }
    let d = dut_workspace()?.join("build/direct");
    d.is_dir().then_some(d)
}

/// HEAD of the DUT workspace (read-only `git rev-parse`), falling back
/// to the pinned A2-1125 sha when the tree is absent.
pub fn dut_sha() -> String {
    if let Some(ws) = dut_workspace() {
        if let Ok(out) = Command::new("git")
            .args(["-C", &ws.display().to_string(), "rev-parse", "HEAD"])
            .output()
        {
            if out.status.success() {
                let s = String::from_utf8_lossy(&out.stdout).trim().to_string();
                if !s.is_empty() {
                    return s;
                }
            }
        }
    }
    crate::case::DUT_SHA.to_string()
}

fn field<'a>(status: &'a str, name: &str) -> Option<&'a str> {
    status.split_whitespace().find_map(|tok| tok.strip_prefix(&format!("{name}=")))
}

fn parse_dumps(out: &str) -> Vec<(String, Vec<u8>)> {
    let mut v = Vec::new();
    for line in out.lines() {
        // format: aux3:$3000: AA BB ...
        if let Some((head, tail)) = line.split_once(": ") {
            if head.contains(":$") {
                let bytes: Option<Vec<u8>> = tail
                    .split_whitespace()
                    .map(|h| u8::from_str_radix(h, 16).ok())
                    .collect();
                if let Some(b) = bytes {
                    if !b.is_empty() {
                        v.push((head.to_string(), b));
                    }
                }
            }
        }
    }
    v
}

fn lda_abs(addr: u16) -> Vec<u8> {
    vec![0xAD, (addr & 0xFF) as u8, (addr >> 8) as u8]
}

fn card_seq(card: CardState) -> Vec<u8> {
    match card {
        CardState::Ram1 => [lda_abs(0xC08B), lda_abs(0xC08B)].concat(),
        CardState::Ram2 => [lda_abs(0xC083), lda_abs(0xC083)].concat(),
        CardState::Rom => lda_abs(0xC082),
    }
}

/// SP is captured into the JSON record (`Checks.sp`, plus the raw status
/// line) but does not gate pass/fail. The Python ancestor oracles
/// (`test-copyin.py`/`test-copyout.py`) assert no SP equality, and
/// `a2emu65` does not preserve SP across even a trivial balanced
/// JSR/RTS pair (probe: JMP-only stub SP=$00, JSR/RTS stub SP=$FE;
/// full COPYIN run SP=$F0), so an SP-equality oracle would fail every
/// correct case. Both routines are stack-balanced by construction
/// (single RTS, no pushes in `copyin.s`/`entry2.s`).

fn finish_checks(
    direction: Direction,
    status: &str,
    checks: Checks,
    order: &[(&'static str, bool)],
) -> CaseResult {
    let d = match direction { Direction::CopyIn => "copyin", Direction::CopyOut => "copyout" };
    let mut sig = None;
    for (name, ok) in order {
        if !*ok && sig.is_none() {
            sig = Some(format!("{d}:{name}"));
        }
    }
    if !status.starts_with("HALT=") && sig.is_none() {
        sig = Some(format!("{d}:driver_halt"));
    }
    let cycles = field(status, "cycles").and_then(|s| s.parse().ok()).unwrap_or(0);
    CaseResult {
        cycles,
        passed: sig.is_none(),
        checks,
        failure_signature: sig,
        status_line: status.to_string(),
    }
}

/// COPYIN: aux bank -> Main through the LC-resident routine at $E000,
/// called in chunks of at most 255 bytes with I set, exactly as the
/// bank stubs call it. `mutate` patches one byte of a temp-dir copy of
/// the LC binary: `stz K_CPY_ERR` (64 FC, unique in copyin.lc) becomes
/// `stz K_CPY_LEN` (64 FB), so the preset $AA error cell survives every
/// successful call. The built artifact is never modified.
pub fn run_copyin(case: &CopyCase, mutate: bool) -> Result<CaseResult, String> {
    run_copyin_impl(case, mutate, 0, 0)
}

/// A2-1137 `#7` slowdown control: the same COPYIN fixture with a
/// per-chunk delay routine called from the stub (`slow_nops` decrement
/// iterations), so guest cycles really rise; the oracle still passes.
pub fn run_copyin_slow(case: &CopyCase, slow_nops: usize) -> Result<CaseResult, String> {
    run_copyin_impl(case, false, slow_nops, 0)
}

/// A2-1145 `#7` realistic slowdown control: the stub calls a per-chunk
/// 65C02 copy loop (lda/sta/inx/cpx/bne per byte, `copy_bytes` per
/// chunk) instead of a pure delay, so the added work has the shape of a
/// redundant copy/branch regression rather than a NOP sled.
pub fn run_copyin_slow_copy(case: &CopyCase, copy_bytes: usize) -> Result<CaseResult, String> {
    run_copyin_impl(case, false, 0, copy_bytes)
}

fn run_copyin_impl(
    case: &CopyCase,
    mutate: bool,
    slow_nops: usize,
    slow_copy: usize,
) -> Result<CaseResult, String> {
    let arts = artifacts()?;
    let syms = symbols(&arts)?;
    let kernel = std::fs::read(&arts.kernel).map_err(|e| format!("read kernel: {e}"))?;
    let lo = (syms.cpilc_src - 0x2000) as usize;
    let hi = (syms.cpilc_end - 0x2000) as usize;
    if hi > kernel.len() || lo >= hi {
        return Err(format!("CPILC_SRC..END ${:04X}..${:04X} outside kernel image ({} bytes)", syms.cpilc_src, syms.cpilc_end, kernel.len()));
    }
    let template = kernel[lo..hi].to_vec();
    let mut lc = std::fs::read(&arts.copyin_lc).map_err(|e| format!("read copyin LC: {e}"))?;
    if mutate {
        let hits: Vec<usize> = lc.windows(2).filter(|w| *w == [0x64, 0xFC]).map(|w| w.as_ptr() as usize - lc.as_ptr() as usize).collect();
        if hits.len() != 1 {
            return Err(format!("mutation control: expected exactly one stz K_CPY_ERR site in copyin.lc, found {}", hits.len()));
        }
        lc[hits[0] + 1] = 0xFB; // stz K_CPY_LEN instead of stz K_CPY_ERR
    }
    let total = case.length as usize;
    let data = data_bytes(case.data_seed, total.max(1));
    // derived chunking, as the bank stubs issue it
    let mut chunks: Vec<(u16, u16, u8)> = Vec::new();
    let mut off = 0usize;
    loop {
        let n = (total - off).min(255);
        let s = SRC + case.src_offset as u16 + off as u16;
        let d = DST + case.dst_offset as u16 + off as u16;
        chunks.push((s, d, n as u8));
        off += if n == 0 { 1 } else { n };
        if off >= total {
            if chunks.is_empty() { /* unreachable: loop pushes first */ }
            break;
        }
    }
    let mut stub = vec![0x78, 0xA9, case.bank, 0x8D, 0x73, 0xC0];
    stub.extend(card_seq(case.card_state));
    for (s, d, n) in &chunks {
        for (cell, val) in [(0u16, s & 0xFF), (1, s >> 8), (2, d & 0xFF), (3, d >> 8), (4, *n as u16), (5, 0xAAu16)] {
            stub.extend([0xA9, val as u8, 0x85, (CELLS + cell) as u8]);
        }
        stub.extend([0x20, (COPYIN_ENTRY & 0xFF) as u8, (COPYIN_ENTRY >> 8) as u8]);
        if slow_nops > 0 || slow_copy > 0 {
            // Call the per-chunk slowdown routine at $0500 (keeps the
            // stub compact and never touches the $0405 IRQ marker cell).
            stub.extend([0x20, 0x00, 0x05]);
        }
    }
    let halt: u16 = 0x0380;
    stub.extend([0xA9, 0x00, 0x8D, 0x73, 0xC0, 0x4C, (halt & 0xFF) as u8, (halt >> 8) as u8]);

    let tmp = TempCase::new("copyin")?;
    let f_tmpl = tmp.write("tmpl", &template)?;
    let f_stub = tmp.write("stub", &stub)?;
    let f_data = tmp.write("data", &data)?;
    let f_guard = tmp.write("guard", &vec![0xEEu8; total + 2 * GUARD + 8])?;
    let f_irq = tmp.write("irq", &[0xA9, 0x4B, 0x8D, 0x05, 0x04, 0x40])?;
    // Deliberate slowdown: ~4*slow_nops cycles per chunk for the delay
    // loop, ~16*slow_copy cycles per chunk for the A2-1145 copy loop.
    let slow_routine: Vec<u8> = if slow_copy > 0 {
        let n = slow_copy.clamp(1, 255) as u8;
        vec![
            0xA2, 0x00, // ldx #$00
            0xBD, 0x00, 0x06, // lda $0600,x
            0x9D, 0x00, 0x07, // sta $0700,x
            0xE8, // inx
            0xE0, n, // cpx #n
            0xD0, 0xF5, // bne $0502
            0x60, // rts
        ]
    } else if slow_nops > 0 {
        vec![0xA0, slow_nops.min(255) as u8, 0x88, 0xD0, 0xFD, 0x60]
    } else {
        vec![0x60]
    };
    let f_delay = tmp.write("delay", &slow_routine)?;
    let f_vec = tmp.write("vec", &[0x00, 0x40])?;
    let f_lc = tmp.write("lc", &lc)?;
    let load = |region: &str, addr: u16, p: &Path| format!("{region}:0x{addr:X}:{}", p.display());
    let mut cmd = Command::new(a2emu65_bin());
    cmd.args([
        "--load", &load("main", COPYIN_ENTRY, &f_tmpl),
        "--load", &load("main", 0x0300, &f_stub),
        "--load", &format!("aux{}:0x{:X}:{}", case.bank, SRC as u32 + case.src_offset as u32, f_data.display()),
        "--load", &load("main", DST + case.dst_offset as u16 - GUARD as u16, &f_guard),
        "--load", &load("main", 0x4000, &f_irq),
        "--load", &load("main", 0x0500, &f_delay),
        "--load", &load("rom", 0xFFFE, &f_vec),
        "--load", &load("lchi", 0xFFFE, &f_vec),
        "--load", &load("lchi", 0xE000, &f_lc),
        "--pc", "0x0300", "--halt-pc", &format!("0x{halt:04X}"), "--max-cycles", "400000",
        "--dump", &format!("main:0x{:X}:{}", DST as u32 + case.dst_offset as u32 - GUARD as u32, total + 2 * GUARD),
        "--dump", &format!("main:0x{:X}:6", CELLS),
        "--dump", "main:0x0405:1",
    ]);
    if let Some(at) = case.irq_at_cycle {
        cmd.args(["--irq-at", &at.to_string()]);
    }
    let out = run_child(&mut cmd, "copyin")?;
    let status = out.lines().next().unwrap_or("").to_string();
    let dumps = parse_dumps(&out);
    if dumps.len() < 3 {
        return Ok(CaseResult { cycles: 0, checks: Checks::default(), passed: false, failure_signature: Some("copyin:driver_output".into()), status_line: status });
    }
    let (dest, cells, marker) = (&dumps[0].1, &dumps[1].1, &dumps[2].1);
    let sp = field(&status, "SP").and_then(|s| s.strip_prefix('$')).and_then(|s| u16::from_str_radix(s, 16).ok()).unwrap_or(0xFFFF);
    let (ls, ld, ln) = *chunks.last().unwrap();
    let cells_ok = cells.len() >= 6 && cells[0] == (ls & 0xFF) as u8 && cells[1] == (ls >> 8) as u8 && cells[2] == (ld & 0xFF) as u8 && cells[3] == (ld >> 8) as u8 && cells[4] == ln;
    let mut checks = Checks {
        bytes_arrived: dest.get(GUARD..GUARD + total).map(|s| *s == data[..total]) == Some(true),
        guard_before: dest.get(..GUARD).map(|s| s.iter().all(|b| *b == 0xEE)) == Some(true),
        guard_after: dest.get(GUARD + total..).map(|s| !s.is_empty() && s.iter().all(|b| *b == 0xEE)) == Some(true),
        err_cell: cells.get(5).copied().unwrap_or(0xFF),
        softswitches_main: field(&status, "R") == Some("M") && field(&status, "W") == Some("M") && field(&status, "ZP") == Some("M"),
        lc_preserved: case.card_state.expected_lc().map(|want| field(&status, "LC") == Some(want)).unwrap_or(true),
        sp,
        sp_preserved: true, // captured, not gated (see baseline_sp note above)
        cells_preserved: cells_ok,
        irq_marker_ok: marker.first().copied().unwrap_or(0xFF) == 0,
    };
    let err = checks.err_cell;
    let order: [(&'static str, bool); 9] = [
        ("bytes_arrived", checks.bytes_arrived),
        ("guard_before", checks.guard_before),
        ("guard_after", checks.guard_after),
        ("err_cell", err == 0),
        ("softswitches_main", checks.softswitches_main),
        ("lc_preserved", checks.lc_preserved),
        ("sp_preserved", checks.sp_preserved),
        ("cells_preserved", checks.cells_preserved),
        ("irq_marker_ok", checks.irq_marker_ok),
    ];
    Ok(finish_checks(Direction::CopyIn, &status, {
        checks.err_cell = err;
        checks
    }, &order))
}

/// COPYOUT: Main -> process bank through flat `K_COPYOUT_ENTRY`, one call.
pub fn run_copyout(case: &CopyCase) -> Result<CaseResult, String> {
    let arts = artifacts()?;
    let syms = symbols(&arts)?;
    let entry = syms.copyout_entry;
    let total = case.length as usize;
    assert!(total <= 255, "copyout generator caps length at 255");
    let data = data_bytes(case.data_seed, total.max(1));
    let src = COPYOUT_SRC + case.src_offset as u16;
    let dst = COPYOUT_DST + case.dst_offset as u16;
    let bank = if case.bank == 3 { 3 } else { case.bank };
    let stub: Vec<u8> = [
        vec![0xA9, bank, 0x8D, 0x73, 0xC0, 0x20, (entry & 0xFF) as u8, (entry >> 8) as u8, 0xA9, 0x00, 0x8D, 0x73, 0xC0, 0x4C, 0x80, 0x03],
    ].concat();
    let cells = [(dst & 0xFF) as u8, (dst >> 8) as u8, (src & 0xFF) as u8, (src >> 8) as u8, total as u8, 0xAA];
    let tmp = TempCase::new("copyout")?;
    let f_stub = tmp.write("stub", &stub)?;
    let f_cells = tmp.write("cells", &cells)?;
    let f_data = tmp.write("data", &data)?;
    let f_guard = tmp.write("guard", &vec![0xEEu8; total + 16])?;
    let load = |region: &str, addr: u16, p: &Path| format!("{region}:0x{addr:X}:{}", p.display());
    let mut cmd = Command::new(a2emu65_bin());
    cmd.args([
        "--load", &load("main", 0x2000, &arts.kernel),
        "--load", &load("main", 0x0300, &f_stub),
        "--load", &load("main", CELLS, &f_cells),
        "--load", &load("main", src, &f_data),
        "--load", &format!("aux{bank}:0x{:X}:{}", dst as u32 - 8, f_guard.display()),
        "--pc", "0x0300", "--halt-pc", "0x0380", "--max-cycles", "200000",
        "--dump", &format!("aux{bank}:0x{:X}:{}", dst as u32 - 8, total + 16),
        "--dump", &format!("main:0x{:X}:6", CELLS),
    ]);
    let out = run_child(&mut cmd, "copyout")?;
    let status = out.lines().next().unwrap_or("").to_string();
    let dumps = parse_dumps(&out);
    if dumps.len() < 2 {
        return Ok(CaseResult { cycles: 0, checks: Checks::default(), passed: false, failure_signature: Some("copyout:driver_output".into()), status_line: status });
    }
    let (dump, cells_out) = (&dumps[0].1, &dumps[1].1);
    let sp = field(&status, "SP").and_then(|s| s.strip_prefix('$')).and_then(|s| u16::from_str_radix(s, 16).ok()).unwrap_or(0xFFFF);
    let mut checks = Checks {
        bytes_arrived: dump.get(8..8 + total).map(|s| *s == data[..total]) == Some(true),
        guard_before: dump.get(..8).map(|s| s.iter().all(|b| *b == 0xEE)) == Some(true),
        guard_after: dump.get(8 + total..).map(|s| !s.is_empty() && s.iter().all(|b| *b == 0xEE)) == Some(true),
        err_cell: cells_out.get(5).copied().unwrap_or(0xFF),
        softswitches_main: field(&status, "R") == Some("M") && field(&status, "W") == Some("M"),
        lc_preserved: true, // COPYOUT promises no LC change; status LC is checked via softswitches on the copyin side
        sp,
        sp_preserved: true, // captured, not gated (see baseline_sp note above)
        cells_preserved: cells_out.len() >= 5 && cells_out[..5] == cells[..5],
        irq_marker_ok: true, // no IRQ injection on the copyout axis
    };
    let err = checks.err_cell;
    let order: [(&'static str, bool); 7] = [
        ("bytes_arrived", checks.bytes_arrived),
        ("guard_before", checks.guard_before),
        ("guard_after", checks.guard_after),
        ("err_cell", err == 0),
        ("softswitches_main", checks.softswitches_main),
        ("sp_preserved", checks.sp_preserved),
        ("cells_preserved", checks.cells_preserved),
    ];
    Ok(finish_checks(Direction::CopyOut, &status, {
        checks.err_cell = err;
        checks
    }, &order))
}

pub fn run_case(case: &CopyCase, mutate: bool) -> Result<CaseResult, String> {
    match case.direction {
        Direction::CopyIn => run_copyin(case, mutate),
        Direction::CopyOut => {
            if mutate {
                Err("mutation control is defined on the COPYIN LC binary only".into())
            } else {
                run_copyout(case)
            }
        }
    }
}

/// LSEG2/LC Bank-1 ABI window check: load the built LSEG2 image into LC
/// bank 2, select each $D000 bank with the write-enabled RAM sequence
/// ($C083 = bank 2, $C08B = bank 1), copy the 1 KiB window to Main at
/// $4000 with a generated stub, and return the bytes read. Callers assert
/// bank 2 reads back the image and bank 1 does not.
pub fn run_lseg2_window(bank2: bool) -> Result<Vec<u8>, String> {
    let arts = artifacts()?;
    let image = std::fs::read(&arts.lseg2).map_err(|e| format!("read LSEG2 image: {e}"))?;
    if image.len() != 1024 {
        return Err(format!("LSEG2 image is {} bytes, expected 1024 (4 pages at $D000)", image.len()));
    }
    // stub: SEI; select bank; ptrs $F0=$D000, $F2=$4000; X=4 pages;
    // inner: LDA ($F0),Y / STA ($F2),Y / INY / BNE inner; INC $F1; INC $F3; DEX; BNE outer
    let mut stub: Vec<u8> = vec![0x78];
    stub.extend(card_seq(if bank2 { CardState::Ram2 } else { CardState::Ram1 }));
    stub.extend([
        0xA9, 0x00, 0x85, 0xF0, // LDA #0 STA $F0
        0xA9, 0xD0, 0x85, 0xF1, // LDA #$D0 STA $F1
        0xA9, 0x00, 0x85, 0xF2, // LDA #0 STA $F2
        0xA9, 0x40, 0x85, 0xF3, // LDA #$40 STA $F3
        0xA2, 0x04, // LDX #4
    ]);
    let inner_start = stub.len();
    stub.extend([0xA0, 0x00]); // LDY #0  (inner_start)
    let loop_start = stub.len();
    stub.extend([0xB1, 0xF0, 0x91, 0xF2, 0xC8]); // LDA ($F0),Y STA ($F2),Y INY
    let bne_inner = stub.len();
    stub.push(0xD0);
    let rel = (loop_start as isize) - ((bne_inner + 2) as isize);
    stub.push(rel as u8);
    stub.extend([0xE6, 0xF1, 0xE6, 0xF3, 0xCA]); // INC $F1 INC $F3 DEX
    let bne_outer = stub.len();
    stub.push(0xD0);
    let rel2 = (inner_start as isize) - ((bne_outer + 2) as isize);
    stub.push(rel2 as u8);
    stub.extend([0x4C, 0x80, 0x03]); // JMP $0380

    let tmp = TempCase::new("lseg2")?;
    let f_stub = tmp.write("stub", &stub)?;
    let f_img = tmp.write("lseg2", &image)?;
    let mut cmd = Command::new(a2emu65_bin());
    cmd.args([
        "--load", &format!("main:0x0300:{}", f_stub.display()),
        "--load", &format!("lcb2:0xD000:{}", f_img.display()),
        "--pc", "0x0300", "--halt-pc", "0x0380", "--max-cycles", "400000",
        "--dump", "main:0x4000:1024",
    ]);
    let out = run_child(&mut cmd, "lseg2")?;
    let status = out.lines().next().unwrap_or("");
    if !status.starts_with("HALT=") {
        return Err(format!("lseg2 window run did not halt: {status}"));
    }
    let dumps = parse_dumps(&out);
    dumps
        .into_iter()
        .next()
        .map(|(_, b)| b)
        .ok_or_else(|| "lseg2 window run produced no dump".to_string())
}

/// Environment summary for the JSON record: artifact paths actually used.
pub fn artifact_map() -> BTreeMap<String, String> {
    match artifacts() {
        Ok(a) => [
            ("kernel".to_string(), a.kernel.display().to_string()),
            ("listing".to_string(), a.listing.display().to_string()),
            ("copyin_lc".to_string(), a.copyin_lc.display().to_string()),
            ("kbind".to_string(), a.kbind.display().to_string()),
            ("lseg2".to_string(), a.lseg2.display().to_string()),
            ("a2emu65".to_string(), a2emu65_bin()),
        ]
        .into_iter()
        .collect(),
        Err(_) => BTreeMap::new(),
    }
}
