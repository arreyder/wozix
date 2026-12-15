//! Differential compiler/SDK slice (A2-1093, ROCK-P2a `#6`): pure Rust
//! host reference oracles for CRC-16/CCITT-FALSE (`slip_crc16`) and the
//! reflected PPP FCS (`ppp_fcs16`) compared byte-for-byte against the
//! production 65C02 implementations compiled three ways and run under
//! simulation:
//!   * LLVM-MOS C form   — `os/maux/netd/slip_crc.c` byte fold (mos-sim)
//!   * LLVM-MOS asm form — `os/maux/netd/checksum65.s` (mos-sim)
//!   * cc65 C form       — `slip_crc.c` via `cl65 -t sim65c02` (sim65)
//! The guest harness (temp-dir, built once per process per variant)
//! reads the case bytes on stdin with `getchar()` until EOF — `fread`
//! is not used: mos-sim's stdin fills the requested count. It prints
//! `SLIP %04x` (and `PPP %04x` for the asm build). 0 repo writes.

use crate::bank1::{cc65_bin, run_tool};
use crate::case::{DIFF_MAX_LEN, DiffCase, TinyCase};
use crate::driver::root;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::OnceLock;
use std::time::{Duration, Instant};

/// Host reference: CRC-16/CCITT-FALSE (poly $1021, init $FFFF) bitwise.
pub fn ccitt_false(data: &[u8]) -> u16 {
    let mut f: u16 = 0xFFFF;
    for &b in data {
        f ^= (b as u16) << 8;
        for _ in 0..8 {
            f = if f & 0x8000 != 0 { (f << 1) ^ 0x1021 } else { f << 1 };
        }
    }
    f
}

/// Host reference: reflected FCS (poly $8408 reflected), init parameter.
pub fn fcs_reflected(data: &[u8], mut f: u16) -> u16 {
    for &b in data {
        f ^= b as u16;
        for _ in 0..8 {
            f = if f & 1 != 0 { (f >> 1) ^ 0x8408 } else { f >> 1 };
        }
    }
    f
}

const HARNESS_C: &str = r#"
#include <stdio.h>
#include <stdint.h>
extern uint16_t slip_crc16(const unsigned char *p, int len);
#ifdef HAVE_PPP
extern uint16_t ppp_fcs16(uint16_t f, const unsigned char *p, int len);
#endif
static unsigned char buf[576];
int main(void) {
    int c;
    unsigned n = 0;
    while ((c = getchar()) != EOF) {
        if (n < sizeof(buf)) buf[n++] = (unsigned char)c;
    }
    printf("SLIP %04x\n", (unsigned)slip_crc16(buf, (int)n));
#ifdef HAVE_PPP
    printf("PPP %04x\n", (unsigned)ppp_fcs16(0xffff, buf, (int)n));
#endif
    return 0;
}
"#;

pub(crate) fn llvm_mos_bin() -> Result<PathBuf, String> {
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

fn mos_sim_bin() -> String {
    std::env::var("A2_MOS_SIM").unwrap_or_else(|_| "mos-sim".to_string())
}

struct Guests {
    #[allow(dead_code)] // build dir, retained for process lifetime
    dir: PathBuf,
    llvm_c: PathBuf,
    llvm_c_mut: PathBuf,
    llvm_asm: PathBuf,
    cc65_c: PathBuf,
    sim65: PathBuf,
    mos_sim: String,
}

fn guests() -> Result<&'static Guests, String> {
    static CACHE: OnceLock<Result<Guests, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let r = root();
            let netd = r.join("os/maux/netd");
            for f in ["slip_crc.c", "slip_crc.h", "checksum65.s"] {
                let p = netd.join(f);
                if !p.exists() {
                    // Allow the a2-1085 sibling tree (read-only) as source fallback.
                    let alt = r
                        .parent()
                        .map(|par| par.join("a2-1085/os/maux/netd").join(f));
                    match alt {
                        Some(a) if a.exists() => {}
                        _ => return Err(format!("missing production source {}", p.display())),
                    }
                }
            }
            // Prefer this worktree's sources; fall back to sibling a2-1085.
            let src_dir = if netd.join("slip_crc.c").exists() {
                netd.clone()
            } else {
                r.parent().unwrap().join("a2-1085/os/maux/netd")
            };
            let llvm = llvm_mos_bin()?;
            let ccbin = cc65_bin()?;
            let dir = std::env::temp_dir()
                .join(format!("a2ephyra-diff-{}", std::process::id()));
            std::fs::create_dir_all(&dir).map_err(|e| format!("diff build dir: {e}"))?;
            let harness = dir.join("harness.c");
            std::fs::write(&harness, HARNESS_C).map_err(|e| format!("write harness: {e}"))?;
            let slip_c = src_dir.join("slip_crc.c");
            let checksum_s = src_dir.join("checksum65.s");
            let out = |n: &str| dir.join(n);
            // LLVM-MOS C form.
            run_tool(
                Command::new(llvm.join("mos-sim-clang"))
                    .arg("-mcpu=mos65c02").arg("-Os")
                    .arg(format!("-I{}", src_dir.display()))
                    .arg(&harness).arg(&slip_c)
                    .arg("-o").arg(out("llvm-c")),
                "llvm-c build",
            )?;
            // LLVM-MOS asm form (+ PPP FCS).
            run_tool(
                Command::new(llvm.join("mos-sim-clang"))
                    .arg("-mcpu=mos65c02").arg("-Os").arg("-DHAVE_PPP")
                    .arg(&harness).arg(&checksum_s)
                    .arg("-o").arg(out("llvm-asm")),
                "llvm-asm build",
            )?;
            // Mutated LLVM-C form: flip the byte-fold shift in a temp copy.
            let slip_src = std::fs::read_to_string(&slip_c)
                .map_err(|e| format!("read slip_crc.c: {e}"))?;
            const SITE: &str = "((uint16_t)x << 5)";
            if slip_src.matches(SITE).count() != 1 {
                return Err(format!(
                    "mutation site {SITE:?} occurs {} times in slip_crc.c, want exactly 1",
                    slip_src.matches(SITE).count()
                ));
            }
            let mut_src = slip_src.replace(SITE, "((uint16_t)x << 4)");
            let mut_c = dir.join("slip_crc_mut.c");
            std::fs::write(&mut_c, &mut_src).map_err(|e| format!("write mutated slip_crc.c: {e}"))?;
            run_tool(
                Command::new(llvm.join("mos-sim-clang"))
                    .arg("-mcpu=mos65c02").arg("-Os")
                    .arg(format!("-I{}", src_dir.display()))
                    .arg(&harness).arg(&mut_c)
                    .arg("-o").arg(out("llvm-c-mut")),
                "llvm-c-mut build",
            )?;
            // cc65 C form (sim65), the shabench.sh pattern. -Cl (static
            // locals) works around cc65's local-variable limit on
            // slip_encode's 576-byte frame; the CRC body is unchanged.
            run_tool(
                // current_dir: cl65 drops intermediate .o files in the cwd.
                Command::new(ccbin.join("cl65"))
                    .current_dir(&dir)
                    .arg("-t").arg("sim65c02").arg("-Oirs").arg("-Cl")
                    .arg(format!("-I{}", src_dir.display()))
                    .arg(&harness).arg(&slip_c)
                    .arg("-o").arg(out("cc65-c")),
                "cc65-c build",
            )?;
            Ok(Guests {
                dir: dir.clone(),
                llvm_c: out("llvm-c"),
                llvm_c_mut: out("llvm-c-mut"),
                llvm_asm: out("llvm-asm"),
                cc65_c: out("cc65-c"),
                sim65: ccbin.join("sim65"),
                mos_sim: mos_sim_bin(),
            })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct DiffChecks {
    pub llvm_c: bool,
    pub llvm_asm: bool,
    pub cc65: bool,
    pub ppp_asm: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct DiffResult {
    pub slip_host: u16,
    pub slip_llvm_c: u16,
    pub slip_llvm_asm: u16,
    pub slip_cc65: u16,
    pub ppp_host: u16,
    pub ppp_asm: u16,
    pub checks: DiffChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub len: usize,
}

const GUEST_TIMEOUT: Duration = Duration::from_secs(15);
const MAX_GUEST_OUTPUT: usize = 1 << 20;

/// Run one guest binary feeding `input` on stdin (writer drained on its
/// own thread; stdout retained under a hard cap, as in `driver.rs`).
fn run_guest(cmd: &mut Command, input: &[u8], tag: &str) -> Result<String, String> {
    use std::io::Read as _;
    let mut child = cmd
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("spawn {tag}: {e}"))?;
    if let Some(mut si) = child.stdin.take() {
        let data = input.to_vec();
        std::thread::spawn(move || {
            let _ = si.write_all(&data);
        });
    }
    let drain = |s: Option<std::process::ChildStdout>| {
        std::thread::spawn(move || {
            let mut buf: Vec<u8> = Vec::new();
            if let Some(mut s) = s {
                let mut chunk = [0u8; 4096];
                loop {
                    match s.read(&mut chunk) {
                        Ok(0) | Err(_) => break,
                        Ok(n) => {
                            let room = MAX_GUEST_OUTPUT.saturating_sub(buf.len());
                            buf.extend_from_slice(&chunk[..n.min(room)]);
                        }
                    }
                }
            }
            buf
        })
    };
    let out_t = drain(child.stdout.take());
    let _err_t = {
        let mut e = child.stderr.take();
        std::thread::spawn(move || {
            if let Some(mut s) = e.take() {
                let mut sink = [0u8; 4096];
                while s.read(&mut sink).map(|m| m > 0).unwrap_or(false) {}
            }
        })
    };
    let deadline = Instant::now() + GUEST_TIMEOUT;
    let status = loop {
        if let Some(st) = child.try_wait().map_err(|e| format!("wait {tag}: {e}"))? {
            break st;
        }
        if Instant::now() > deadline {
            let _ = child.kill();
            let _ = child.wait();
            return Err(format!("guest_timeout: {tag} exceeded {GUEST_TIMEOUT:?}"));
        }
        std::thread::sleep(Duration::from_millis(2));
    };
    let bytes = out_t.join().unwrap_or_default();
    let text = String::from_utf8_lossy(&bytes).into_owned();
    if !status.success() {
        return Err(format!("guest {tag} exited {status}: {}", text.chars().take(500).collect::<String>()));
    }
    Ok(text)
}

fn parse_hex(out: &str, key: &str) -> Result<u16, String> {
    for line in out.lines() {
        let mut it = line.split_whitespace();
        if it.next() == Some(key) {
            if let Some(h) = it.next() {
                return u16::from_str_radix(h, 16)
                    .map_err(|e| format!("parse {key} {h}: {e}"));
            }
        }
    }
    Err(format!("no {key} line in guest output: {}", out.chars().take(300).collect::<String>()))
}

fn run_variant(g: &Guests, mos: bool, exe: &Path, input: &[u8], tag: &str) -> Result<String, String> {
    if mos {
        let mut c = Command::new(&g.mos_sim);
        c.arg("--cmos").arg(exe);
        run_guest(&mut c, input, tag)
    } else {
        let mut c = Command::new(&g.sim65);
        c.arg(exe);
        run_guest(&mut c, input, tag)
    }
}

/// One differential case. `mutate` swaps the LLVM-MOS C guest for the
/// mutated-fold build (temp slip_crc.c copy, shift 5 → 4); the other
/// variants and the host reference are untouched.
pub fn run_diff(case: &DiffCase, mutate: bool) -> Result<DiffResult, String> {
    if !case.in_support() {
        return Err(format!("diff case len {} exceeds cap {DIFF_MAX_LEN}", case.data.len()));
    }
    let g = guests()?;
    let data = &case.data;
    let c_exe = if mutate { &g.llvm_c_mut } else { &g.llvm_c };
    let out_c = run_variant(g, true, c_exe, data, "llvm-c")?;
    let slip_llvm_c = parse_hex(&out_c, "SLIP")?;
    let out_asm = run_variant(g, true, &g.llvm_asm, data, "llvm-asm")?;
    let slip_llvm_asm = parse_hex(&out_asm, "SLIP")?;
    let ppp_asm = parse_hex(&out_asm, "PPP")?;
    let out_cc = run_variant(g, false, &g.cc65_c, data, "cc65-c")?;
    let slip_cc65 = parse_hex(&out_cc, "SLIP")?;

    let slip_host = ccitt_false(data);
    let ppp_host = fcs_reflected(data, 0xFFFF);
    let checks = DiffChecks {
        llvm_c: slip_llvm_c == slip_host,
        llvm_asm: slip_llvm_asm == slip_host,
        cc65: slip_cc65 == slip_host,
        ppp_asm: ppp_asm == ppp_host,
    };
    let order: [(&'static str, bool); 4] = [
        ("slip_crc16_llvm_c", checks.llvm_c),
        ("slip_crc16_llvm_asm", checks.llvm_asm),
        ("slip_crc16_cc65", checks.cc65),
        ("ppp_fcs16_asm", checks.ppp_asm),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("diff:{n}"));
    Ok(DiffResult {
        slip_host,
        slip_llvm_c,
        slip_llvm_asm,
        slip_cc65,
        ppp_host,
        ppp_asm,
        checks: DiffChecks { ..checks },
        passed: sig.is_none(),
        failure_signature: sig,
        len: data.len(),
    })
}

/// Artifact/tool paths actually used (for the JSON record).
pub fn diff_artifact_map() -> BTreeMap<String, String> {
    let r = root();
    let mut m = BTreeMap::new();
    if let Ok(g) = guests() {
        m.insert("llvm_c".into(), g.llvm_c.display().to_string());
        m.insert("llvm_asm".into(), g.llvm_asm.display().to_string());
        m.insert("llvm_c_mut".into(), g.llvm_c_mut.display().to_string());
        m.insert("cc65_c".into(), g.cc65_c.display().to_string());
        m.insert("mos_sim".into(), g.mos_sim.clone());
        m.insert("sim65".into(), g.sim65.display().to_string());
        m.insert("slip_crc_c".into(), r.join("os/maux/netd/slip_crc.c").display().to_string());
        m.insert("checksum65_s".into(), r.join("os/maux/netd/checksum65.s").display().to_string());
    }
    m
}

// ---------------------------------------------------------------------------
// tinyfmt differential expansion (A2-1100, `#6`): Rust host reference vs
// production header-only `sdk/maux/include/tinyfmt.h` (`tf_i32`,
// `tf_hex16`, `tf_hex8u`) built with LLVM-MOS (mos-sim) and cc65
// (sim65). Guest input is the 6-byte LE pair (i32, u16) on stdin; the
// guest prints `v|hhhh|HH`. mos-sim's libc has no `write(2)`, so the
// LLVM harness supplies a `putchar`-backed shim (cc65's sim65 runtime
// provides a real `write`, selected with `TF_NO_WRITE_SHIM`).
// Mutation control: `% 10UL` -> `% 9UL` in a temp copy of `tinyfmt.h`.

const TINY_HARNESS_C: &str = r#"
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include "tinyfmt.h"
#ifndef TF_NO_WRITE_SHIM
ssize_t write(int fd, const void *p, size_t n) {
    unsigned i;
    const unsigned char *s = (const unsigned char *)p;
    (void)fd;
    for (i = 0; i < n; i++) putchar(s[i]);
    return (ssize_t)n;
}
#endif
static unsigned char buf[6];
int main(void) {
    int c;
    unsigned n = 0;
    long v;
    unsigned h;
    while ((c = getchar()) != EOF) {
        if (n < sizeof(buf)) buf[n++] = (unsigned char)c;
    }
    v = (long)((uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
               ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24));
    h = (unsigned)buf[4] | ((unsigned)buf[5] << 8);
    tf_i32(1, v);
    tf_putc(1, '|');
    tf_hex16(1, h);
    tf_putc(1, '|');
    tf_hex8u(1, h & 0xFF);
    tf_putc(1, '\n');
    return 0;
}
"#;

/// Host reference for one tinyfmt case.
pub fn tiny_expected(case: &TinyCase) -> String {
    format!("{}|{:04x}|{:02X}", case.v, case.h, case.h & 0xFF)
}

struct TinyGuests {
    #[allow(dead_code)]
    dir: PathBuf,
    llvm: PathBuf,
    llvm_mut: PathBuf,
    cc65_c: PathBuf,
    sim65: PathBuf,
    mos_sim: String,
}

fn tiny_guests() -> Result<&'static TinyGuests, String> {
    static CACHE: OnceLock<Result<TinyGuests, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let r = root();
            let inc = r.join("sdk/maux/include");
            let src_dir = if inc.join("tinyfmt.h").exists() {
                inc.clone()
            } else {
                let alt = r.parent().map(|p| p.join("a2-1085/sdk/maux/include"));
                match alt {
                    Some(a) if a.join("tinyfmt.h").exists() => a,
                    _ => return Err(format!("missing tinyfmt.h under {}", inc.display())),
                }
            };
            let llvm = llvm_mos_bin()?;
            let ccbin = cc65_bin()?;
            let dir = std::env::temp_dir()
                .join(format!("a2ephyra-tiny-{}", std::process::id()));
            std::fs::create_dir_all(&dir).map_err(|e| format!("tiny build dir: {e}"))?;
            let harness = dir.join("tiny_harness.c");
            std::fs::write(&harness, TINY_HARNESS_C).map_err(|e| format!("write tiny harness: {e}"))?;
            let out = |n: &str| dir.join(n);
            run_tool(
                Command::new(llvm.join("mos-sim-clang"))
                    .arg("-mcpu=mos65c02").arg("-Os")
                    .arg(format!("-I{}", src_dir.display()))
                    .arg(&harness)
                    .arg("-o").arg(out("tiny-llvm")),
                "tiny-llvm build",
            )?;
            // Mutated header in a temp include dir shadowing the real one.
            let hdr_src = std::fs::read_to_string(src_dir.join("tinyfmt.h"))
                .map_err(|e| format!("read tinyfmt.h: {e}"))?;
            const SITE: &str = "(int)(v % 10UL)";
            if hdr_src.matches(SITE).count() != 1 {
                return Err(format!(
                    "mutation site {SITE:?} occurs {} times in tinyfmt.h, want exactly 1",
                    hdr_src.matches(SITE).count()
                ));
            }
            let mut_dir = dir.join("mutinc");
            std::fs::create_dir_all(&mut_dir).map_err(|e| format!("mut inc dir: {e}"))?;
            std::fs::write(
                mut_dir.join("tinyfmt.h"),
                hdr_src.replace(SITE, "(int)(v % 9UL)"),
            )
            .map_err(|e| format!("write mutated tinyfmt.h: {e}"))?;
            run_tool(
                Command::new(llvm.join("mos-sim-clang"))
                    .arg("-mcpu=mos65c02").arg("-Os")
                    .arg(format!("-I{}", mut_dir.display()))
                    .arg(format!("-I{}", src_dir.display()))
                    .arg(&harness)
                    .arg("-o").arg(out("tiny-llvm-mut")),
                "tiny-llvm-mut build",
            )?;
            run_tool(
                Command::new(ccbin.join("cl65"))
                    .current_dir(&dir)
                    .arg("-t").arg("sim65c02").arg("-Oirs").arg("-DTF_NO_WRITE_SHIM")
                    .arg(format!("-I{}", src_dir.display()))
                    .arg(&harness)
                    .arg("-o").arg(out("tiny-cc65")),
                "tiny-cc65 build",
            )?;
            Ok(TinyGuests {
                dir: dir.clone(),
                llvm: out("tiny-llvm"),
                llvm_mut: out("tiny-llvm-mut"),
                cc65_c: out("tiny-cc65"),
                sim65: ccbin.join("sim65"),
                mos_sim: mos_sim_bin(),
            })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct TinyChecks {
    pub llvm_c: bool,
    pub cc65: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct TinyResult {
    pub expected: String,
    pub out_llvm: String,
    pub out_cc65: String,
    pub checks: TinyChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub v: i32,
    pub h: u16,
}

/// One tinyfmt differential case. `mutate` swaps the LLVM-MOS guest for
/// the `% 9UL` mutated-header build; the cc65 guest and host reference
/// are untouched.
pub fn run_tiny(case: &TinyCase, mutate: bool) -> Result<TinyResult, String> {
    let g = tiny_guests()?;
    let mut input = Vec::with_capacity(6);
    input.extend_from_slice(&case.v.to_le_bytes());
    input.extend_from_slice(&case.h.to_le_bytes());
    let exe = if mutate { &g.llvm_mut } else { &g.llvm };
    let mut c = Command::new(&g.mos_sim);
    c.arg("--cmos").arg(exe);
    let out_llvm = run_guest(&mut c, &input, "tiny-llvm")?.trim().to_string();
    let mut c2 = Command::new(&g.sim65);
    c2.arg(&g.cc65_c);
    let out_cc65 = run_guest(&mut c2, &input, "tiny-cc65")?.trim().to_string();
    let expected = tiny_expected(case);
    let checks = TinyChecks {
        llvm_c: out_llvm == expected,
        cc65: out_cc65 == expected,
    };
    let order: [(&'static str, bool); 2] = [
        ("tinyfmt_llvm_c", checks.llvm_c),
        ("tinyfmt_cc65", checks.cc65),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("tiny:{n}"));
    Ok(TinyResult {
        expected,
        out_llvm,
        out_cc65,
        checks: TinyChecks { ..checks },
        passed: sig.is_none(),
        failure_signature: sig,
        v: case.v,
        h: case.h,
    })
}

/// Artifact/tool paths actually used (for the JSON record).
pub fn tiny_artifact_map() -> BTreeMap<String, String> {
    let r = root();
    let mut m = BTreeMap::new();
    if let Ok(g) = tiny_guests() {
        m.insert("tiny_llvm".into(), g.llvm.display().to_string());
        m.insert("tiny_llvm_mut".into(), g.llvm_mut.display().to_string());
        m.insert("tiny_cc65".into(), g.cc65_c.display().to_string());
        m.insert("mos_sim".into(), g.mos_sim.clone());
        m.insert("sim65".into(), g.sim65.display().to_string());
        m.insert("tinyfmt_h".into(), r.join("sdk/maux/include/tinyfmt.h").display().to_string());
    }
    m
}
