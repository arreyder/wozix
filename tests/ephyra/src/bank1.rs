//! LC Bank-1 `B1_CALL` driver (A2-1092): a Rust port of
//! `scripts/check-direct-bank1.py` (A2-1085) — the ca65 harness fixture
//! that calls `b1_fdstat`/`b1_dup2`/`b1_dup2_set` in the Apple LC bank 1
//! island through `B1_CALL` from both entry banks, then repeats the last
//! call with `cli` under `--irq-at` injection while the handler makes
//! nested `B1_CALL`s from bank 1 and from bank 2.
//!
//! Artifacts resolve read-only from env overrides, this worktree's
//! `build/direct`, then the sibling `a2-1085/build/direct` tree (the
//! branch that built the island). The driver never builds the kernel;
//! it only assembles the harness fixture with cc65 (`ca65`/`ld65`),
//! exactly as the Python gate does.

use crate::case::B1Case;
use crate::driver::{TempCase, a2emu65_bin, parse_equ, root, run_child};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

#[derive(Clone, Debug)]
pub struct Bank1Artifacts {
    pub kernel: PathBuf,
    pub listing: PathBuf,
    pub lseg: PathBuf,
    pub lseg2: PathBuf,
    pub kseg: PathBuf,
    pub bank1_bin: PathBuf,
    pub copyin_page: PathBuf,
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

/// Resolve Bank-1 artifacts read-only. Order per file: matching
/// `A2_BANK1_*` env var, this worktree's `build/direct`, then the
/// sibling `a2-1085`/`a2-1065` builds. `A2_BANK1_BUILD_DIR` overrides
/// the base `build/direct` directory. (The A2-1125 pin covers
/// `b1c`/`kstat`; the Bank-1 IRQ sweep stays on the a2-1090 island.)
pub fn bank1_artifacts() -> Result<Bank1Artifacts, String> {
    let r = root();
    let parent = r.parent().map(|p| p.to_path_buf());
    let mut dirs: Vec<PathBuf> = Vec::new();
    if let Ok(d) = std::env::var("A2_BANK1_BUILD_DIR") {
        dirs.push(PathBuf::from(d));
    }
    dirs.push(r.join("build/direct"));
    if let Some(p) = &parent {
        dirs.push(p.join("a2-1085/build/direct"));
        dirs.push(p.join("a2-1065/build/direct"));
    }
    let cands = |rel: &str| dirs.iter().map(|d| d.join(rel)).collect::<Vec<_>>();
    let a = Bank1Artifacts {
        kernel: pick("A2_BANK1_KERNEL", &cands("maux/build/MAUXPLAY.SYSTEM")),
        listing: pick(
            "A2_BANK1_LISTING",
            &cands("maux/build/MAUXPLAY.SYSTEM_Output.txt"),
        ),
        lseg: pick("A2_BANK1_LSEG", &cands("maux/build/MAUXPLAY_LSEG")),
        lseg2: pick("A2_BANK1_LSEG2", &cands("maux/build/MAUXPLAY_LSEG2")),
        kseg: pick("A2_BANK1_KSEG", &cands("maux/build/MAUXPLAY_KSEG")),
        bank1_bin: pick("A2_BANK1_BIN", &cands("obj/bank1.bin")),
        copyin_page: pick("A2_BANK1_COPYIN_PAGE", &cands("obj/copyin.page")),
    };
    for (name, p) in [
        ("bank1 kernel image", &a.kernel),
        ("bank1 kernel listing", &a.listing),
        ("LSEG image", &a.lseg),
        ("LSEG2 image", &a.lseg2),
        ("KSEG image", &a.kseg),
        ("bank1 island binary", &a.bank1_bin),
        ("copyin page-1 binary", &a.copyin_page),
    ] {
        if !p.exists() {
            return Err(format!(
                "missing {name} at {} (set the matching A2_BANK1_* env var or point A2_BANK1_BUILD_DIR at the a2-1085 build/direct tree)",
                p.display()
            ));
        }
    }
    Ok(a)
}

/// cc65 bin directory holding `ca65`/`ld65`: delegates to the shared
/// resolver (`driver::cc65_bin`, A2-1910).
pub fn cc65_bin() -> Result<PathBuf, String> {
    crate::driver::cc65_bin()
}

const B1_SYMBOLS: &[&str] = &[
    "B1_CALL", "B1_FDSTAT", "B1_DUP2", "B1_DUP2_SET", "K_CURBANK", "K_CURPID", "K_PARMLO",
    "K_PARMHI", "K_RESULT", "K_RESULT_ERR", "P_TMP", "P_TMP2", "P_FD", "P_OBJ", "K_CLSERR",
    "OFT_TYPE", "OFT_PIPE", "OFT_REFCNT", "CPILC_SRC", "CPILC_SRC_END", "P_COUNT", "P_PID", "K_CPY_PROC", "K_CPY_MAIN",
    "K_CPY_LEN", "K_CPY_ERR",
];

pub struct Bank1Symbols {
    pub map: BTreeMap<&'static str, u16>,
}

impl Bank1Symbols {
    pub fn get(&self, name: &str) -> u16 {
        self.map[name]
    }
}

pub(crate) fn bank1_symbols(arts: &Bank1Artifacts) -> Result<Bank1Symbols, String> {
    static CACHE: OnceLock<Result<Bank1Symbols, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let text = std::fs::read_to_string(&arts.listing)
                .map_err(|e| format!("read listing {}: {e}", arts.listing.display()))?;
            let mut map = BTreeMap::new();
            for name in B1_SYMBOLS {
                map.insert(*name, parse_equ(&text, name)?);
            }
            // The A2-1381 ABI adds PTY-specific FDSTAT return values.
            // Older pinned kernels have neither device constant.
            let ptym = parse_equ(&text, "FD_PTYM0");
            let ptys = parse_equ(&text, "FD_PTYS0");
            match (ptym, ptys) {
                (Ok(master), Ok(slave)) => {
                    map.insert("FD_PTYM0", master);
                    map.insert("FD_PTYS0", slave);
                }
                (Err(_), Err(_)) => (),
                _ => return Err("incomplete FDSTAT PTY device constants".into()),
            }
            let syms = Bank1Symbols { map };
            // Same layout assertion as the Python gate.
            let (set, dup2, fdstat) = (
                syms.get("B1_DUP2_SET"),
                syms.get("B1_DUP2"),
                syms.get("B1_FDSTAT"),
            );
            if !(0xD000 <= set && set < dup2 && dup2 < fdstat && fdstat < 0xD100) {
                return Err(format!(
                    "bank1 island layout: B1_DUP2_SET=${set:04X} B1_DUP2=${dup2:04X} B1_FDSTAT=${fdstat:04X} (want D000<=set<dup2<fdstat<D100)"
                ));
            }
            Ok(syms)
        })
        .as_ref()
        .map(|s| Bank1Symbols { map: s.map.clone() })
        .map_err(|e| e.clone())
}

/// The `check-direct-bank1.py` fixture, verbatim except the OFT type byte
/// for fd 1 is loaded from main:$0402 (the per-case byte) instead of the
/// Python gate's immediate `#3`, so the property can vary it.
const HARNESS: &str = r#"
.setcpu "65C02"
RES    = $0800
IRQS   = $0840
PAGE1_STAGE = $0500
INSIDE = $0841
BAD    = $0842
BANKAT = $0843
PARMS  = $0400                  ; aux bank 0: fd, newfd (per-case)
start:  sei
        cld
        stz $C008               ; ALTZP off (the boot does this)
        stz $C002               ; RAMRD main
        stz $C004               ; RAMWRT main
        stz $C000               ; 80STORE off
        ldx #$FF
        txs
        ; a2emu65 plants sentinels at $0101/$0102 after --load, so install
        ; the page-1 COPYIN trampoline (staged at $0500) at run time.
        ldx #0
@cp1:   lda PAGE1_STAGE,x
        sta $0100,x
        inx
        cpx #PAGE1_LEN
        bne @cp1
        stz IRQS
        stz INSIDE
        stz BAD
        stz K_CURBANK
        stz K_CURPID
        lda #<PARMS
        sta K_PARMLO
        lda #>PARMS
        sta K_PARMHI
        lda $0402               ; per-case OFT type byte (main:$0402)
        sta OFT_TYPE+2          ; fd 1 -> OFT 2
        stz OFT_PIPE+2          ; model PTY pair 0 explicitly

; 1: fdstat from bank 1
        bit BANK1
        bit BANK1
        jsr B1_CALL
        .word B1_FDSTAT
        lda K_RESULT
        sta RES+0
        lda K_RESULT_ERR
        sta RES+1
        lda $C011
        and #$80
        sta RES+2               ; 0: bank 1 back

; 2: fdstat from bank 2
        bit BANK2
        bit BANK2
        jsr B1_CALL
        .word B1_FDSTAT
        lda K_RESULT
        sta RES+3
        lda $C011
        and #$80
        sta RES+4               ; $80: bank 2 restored

; 3: dup2 with newfd>=8 -> the island's ERR_INVAL path
        bit BANK1
        bit BANK1
        jsr B1_CALL
        .word B1_DUP2
        lda K_RESULT
        sta RES+5
        lda K_RESULT_ERR
        sta RES+6
        lda $C011
        and #$80
        sta RES+7

; 4: dup2_set a device object into fd 0 (the column write)
        stz P_FD
        lda #$80
        sta P_OBJ
        jsr B1_CALL
        .word B1_DUP2_SET

; 5: the interrupt window: fdstat with interrupts on
        bit BANK1
        bit BANK1
        stz P_TMP
        stz P_TMP2
        cli
        jsr B1_CALL
        .word B1_FDSTAT
        sei
        lda K_RESULT
        sta RES+8
        lda $C011
        and #$80
        sta RES+9
        tsx
        stx RES+10
        lda IRQS
        sta RES+11
        lda INSIDE
        sta RES+12
        lda BAD
        sta RES+13
        .export halt
halt:   jmp halt
"#;

/// IRQ handler half of the fixture (LC common at $E100), verbatim from
/// `check-direct-bank1.py`.
const IRQ_HARNESS: &str = r#"
        .segment "IRQ"
        .export irq
; The handler lives in the Language Card common ($E100): RAMRD/RAMWRT/ALTZP
; do not govern instruction fetches there, so it can run whatever mapping the
; interrupted code had. It saves that mapping, sets main/main, works, and
; restores it -- what the direct IRQ path's K_MAIN_IRQ_SHIM does.
irq:    pha
        phx
        phy
        lda #$00
        bit $C013               ; N: RAMRD was aux
        bpl :+
        lda #$80
:       pha
        lda #$00
        bit $C015               ; N: RAMWRT was aux
        bpl :+
        lda #$80
:       pha
        sta $C002               ; RAMRD main
        sta $C004               ; RAMWRT main
        inc IRQS
        lda $C011
        sta BANKAT
        ; The nested call shares the kernel's copy scratch with the
        ; interrupted call (the K_CPY_* cells are non-reentrant), so the
        ; handler saves them the way a real ISR would have to.
        lda P_TMP
        pha
        lda P_TMP2
        pha
        lda P_COUNT
        pha
        lda P_PID
        pha
        lda P_FD
        pha
        lda P_OBJ
        pha
        lda K_CPY_PROC
        pha
        lda K_CPY_MAIN
        pha
        lda K_CPY_LEN
        pha
        lda K_CPY_ERR
        pha
        tsx
        lda $0112,x             ; the interrupted address, high byte
        cmp #$D0
        bcc @restore
        cmp #$D1
        bcs @restore
        inc INSIDE
        lda BANKAT
        bpl :+
        inc BAD                 ; interrupted in the island from bank 2
        bra @restore
:       jsr B1_CALL             ; nested, from bank 1
        .word B1_FDSTAT
        lda $C011
        bmi @bad
        bit BANK2
        bit BANK2
        jsr B1_CALL             ; nested, from bank 2
        .word B1_FDSTAT
        lda $C011
        bpl @bad
        bit BANK1               ; the island resumes in bank 1
        bit BANK1
        bra @restore
@bad:   inc BAD
        bit BANK1
        bit BANK1
@restore:
        pla
        sta K_CPY_ERR
        pla
        sta K_CPY_LEN
        pla
        sta K_CPY_MAIN
        pla
        sta K_CPY_PROC
        pla
        sta P_OBJ
        pla
        sta P_FD
        pla
        sta P_PID
        pla
        sta P_COUNT
        pla
        sta P_TMP2
        pla
        sta P_TMP
        pla                     ; the saved RAMWRT flag
        bpl :+
        sta $C005               ; RAMWRT aux again
:       pla                     ; the saved RAMRD flag
        bpl :+
        sta $C003               ; RAMRD aux again
:       ply
        plx
        pla
        rti
"#;

struct Harness {
    #[allow(dead_code)] // retained for the process lifetime (cached build)
    dir: PathBuf,
    code: PathBuf,
    irq: PathBuf,
    vec: PathBuf,
    page1: PathBuf,
    halt: u16,
}

pub(crate) fn run_tool(cmd: &mut Command, tag: &str) -> Result<String, String> {
    let out = cmd
        .stdin(std::process::Stdio::null())
        .output()
        .map_err(|e| format!("spawn {tag}: {e}"))?;
    let text = String::from_utf8_lossy(&out.stdout).into_owned()
        + &String::from_utf8_lossy(&out.stderr);
    if !out.status.success() {
        return Err(format!("{tag} failed ({}): {}", out.status, text.chars().take(2000).collect::<String>()));
    }
    Ok(text)
}

fn harness() -> Result<&'static Harness, String> {
    static CACHE: OnceLock<Result<Harness, String>> = OnceLock::new();
    CACHE.get_or_init(|| {
        let arts = bank1_artifacts()?;
        let syms = bank1_symbols(&arts)?;
        let cc = cc65_bin()?;
        let kernel = std::fs::read(&arts.kernel)
            .map_err(|e| format!("read bank1 kernel {}: {e}", arts.kernel.display()))?;
        let (a, b) = (
            (syms.get("CPILC_SRC") - 0x2000) as usize,
            (syms.get("CPILC_SRC_END") - 0x2000) as usize,
        );
        if b > kernel.len() || a >= b {
            return Err("CPILC_SRC..END outside kernel image".into());
        }
        let page1 = &kernel[a..b];
        let dir = crate::tmp::track_path(std::env::temp_dir()
            .join(format!("a2ephyra-b1-harness-{}", std::process::id())));
        std::fs::create_dir_all(&dir).map_err(|e| format!("harness dir: {e}"))?;
        let w = |name: &str, bytes: &[u8]| -> Result<PathBuf, String> {
            let p = dir.join(name);
            std::fs::write(&p, bytes).map_err(|e| format!("write {}: {e}", p.display()))?;
            Ok(p)
        };
        let page1f = w("page1", page1)?;
        let mut src = String::new();
        for (name, val) in &syms.map {
            src.push_str(&format!("{name} = ${val:04X}\n"));
        }
        src.push_str(&format!(
            "BANK1 = $C08B\nBANK2 = $C083\nPAGE1_LEN = {}\n",
            page1.len()
        ));
        src.push_str(HARNESS);
        src.push_str(IRQ_HARNESS);
        let sf = w("h.s", src.as_bytes())?;
        let cfg = w(
            "h.cfg",
            b"MEMORY { M: start=$0300, size=$400, file=\"%O.code\";\n         IRQ: start=$E100, size=$100, file=\"%O.irq\"; }\nSEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n",
        )?;
        let obj = dir.join("h.o");
        run_tool(
            Command::new(cc.join("ca65")).arg("-o").arg(&obj).arg(&sf),
            "ca65 harness",
        )?;
        let bin = dir.join("h.bin");
        run_tool(
            Command::new(cc.join("ld65"))
                .arg("-C")
                .arg(&cfg)
                .arg("-o")
                .arg(&bin)
                .arg("-Ln")
                .arg(dir.join("h.lbl"))
                .arg(&obj),
            "ld65 harness",
        )?;
        let lbl = std::fs::read_to_string(dir.join("h.lbl"))
            .map_err(|e| format!("read h.lbl: {e}"))?;
        let mut halt = None;
        let mut irq = None;
        for line in lbl.lines() {
            let parts: Vec<&str> = line.split_whitespace().collect();
            if parts.len() >= 3 && parts[0] == "al" {
                if let Ok(v) = u16::from_str_radix(parts[1], 16) {
                    match parts[2].trim_start_matches('.') {
                        "halt" => halt = Some(v),
                        "irq" => irq = Some(v),
                        _ => {}
                    }
                }
            }
        }
        let (halt, irq) = (
            halt.ok_or("halt label not in h.lbl")?,
            irq.ok_or("irq label not in h.lbl")?,
        );
        let vec = w("vec", &irq.to_le_bytes())?;
        Ok(Harness {
            dir: dir.clone(),
            code: dir.join("h.bin.code"),
            irq: dir.join("h.bin.irq"),
            vec,
            page1: page1f,
            halt,
        })
    })
    .as_ref()
    .map_err(|e| e.clone())
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct B1Checks {
    pub fdstat_result: bool,
    pub bank1_restore: bool,
    pub fdstat_bank2_result: bool,
    pub bank2_restore: bool,
    pub dup2_result: bool,
    pub dup2_bank_restore: bool,
    pub dup2set_col: bool,
    /// IRQ-window call (or the same call uninterrupted) returns the same
    /// result/bank/SP as the no-IRQ baseline and ZP is untouched.
    pub irq_window_ok: bool,
    /// Handler BAD flag stayed clear (never interrupted in-island from
    /// bank 2, nested calls restored correctly).
    pub irq_bad_clear: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct B1Result {
    pub cycles: u64,
    pub checks: B1Checks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub status_line: String,
    /// Fixture RES block ($0800, 14 bytes) of the deciding run.
    pub res: Vec<u8>,
    pub irqs: u8,
    pub inside: bool,
}

struct RawRun {
    res: Vec<u8>,
    col0: u8,
    zp: Vec<u8>,
    cycles: u64,
    status: String,
}

fn parse_dump(out: &str, head: &str) -> Option<Vec<u8>> {
    for line in out.lines() {
        if let Some((h, tail)) = line.split_once(": ") {
            if h == head {
                return tail
                    .split_whitespace()
                    .map(|x| u8::from_str_radix(x, 16).ok())
                    .collect();
            }
        }
    }
    None
}

/// One fixture run. `mutate` patches a temp-dir copy of the kernel image:
/// in `B1_CALL` the bank-2 restore `lda $C083` (AD 83 C0 at B1_CALL+$36)
/// becomes `lda $C08B`, so a call entered from bank 2 never restores it.
/// The built artifact is never modified.
pub fn run_b1(case: &B1Case, mutate: bool) -> Result<B1Result, String> {
    let arts = bank1_artifacts()?;
    let syms = bank1_symbols(&arts)?;
    let h = harness()?;
    let tmp = TempCase::new("b1")?;
    // Kernel file (possibly mutated temp copy).
    let kernel_path: PathBuf = if mutate {
        let mut kernel = std::fs::read(&arts.kernel)
            .map_err(|e| format!("read bank1 kernel: {e}"))?;
        let off = (syms.get("B1_CALL") - 0x2000) as usize + 0x36;
        if kernel.get(off..off + 3) != Some(&[0xAD, 0x83, 0xC0]) {
            return Err(format!(
                "mutation site mismatch at B1_CALL+$36 (file off ${off:X}): {:?} != AD 83 C0 (lda $C083)",
                kernel.get(off..off + 3)
            ));
        }
        kernel[off + 1] = 0x8B;
        tmp.write("kernel-mut", &kernel)?
    } else {
        arts.kernel.clone()
    };
    let f_parms = tmp.write("parms", &[1, case.newfd])?;
    let f_type = tmp.write("ofttype", &[case.oft_type])?;
    let mut fdcols = vec![0u8; 0x40];
    fdcols.push(2); // fd 1 -> OFT 2
    let f_fdcols = tmp.write("fdcols", &fdcols)?;
    let f_zp = tmp.write("zp", &(0xD0u8..=0xFF).collect::<Vec<u8>>())?;

    let inner = |kernel_path: &Path, irq_at: Option<u64>| -> Result<RawRun, String> {
        let mut cmd = Command::new(a2emu65_bin());
        cmd.args([
            "--lc-ram",
            "--load", &format!("main:0x2000:{}", kernel_path.display()),
            "--load", &format!("main:0x1300:{}", arts.lseg.display()),
            "--load", &format!("lcb2:0xD000:{}", arts.lseg2.display()),
            "--load", &format!("lcb2:0xD400:{}", arts.kseg.display()),
            "--load", &format!("lcb1:0xD000:{}", arts.bank1_bin.display()),
            "--load", &format!("lchi:0xE000:{}", arts.copyin_page.display()),
            "--load", &format!("main:0x0500:{}", h.page1.display()),
            "--load", &format!("main:0x0300:{}", h.code.display()),
            "--load", &format!("lchi:0xE100:{}", h.irq.display()),
            "--load", &format!("main:0x00D0:{}", f_zp.display()),
            "--load", &format!("main:0x0402:{}", f_type.display()),
            "--load", &format!("aux0:0x0400:{}", f_parms.display()),
            "--load", &format!("aux0:0xB400:{}", f_fdcols.display()),
            "--load", &format!("lchi:0xFFFE:{}", h.vec.display()),
            "--pc", "0x0300",
            "--halt-pc", &format!("0x{:04X}", h.halt),
            "--max-cycles", "2000000",
            "--dump", "main:0x0800:14",
            "--dump", "aux0:0xB400:8",
            "--dump", "main:0x00D0:48",
        ]);
        if let Some(at) = irq_at {
            cmd.args(["--irq-at", &at.to_string()]);
        }
        let out = run_child(&mut cmd, "b1")?;
        let status = out.lines().next().unwrap_or("").to_string();
        let res = parse_dump(&out, "main:$0800").ok_or("no RES dump")?;
        let col = parse_dump(&out, "aux0:$B400").ok_or("no fdcol dump")?;
        let zp = parse_dump(&out, "main:$00D0").unwrap_or_default();
        let cycles: u64 = status
            .split_whitespace()
            .find_map(|t| t.strip_prefix("cycles="))
            .and_then(|s| s.parse().ok())
            .unwrap_or(0);
        Ok(RawRun { res, col0: col.first().copied().unwrap_or(0xFF), zp, cycles, status })
    };

    let base = inner(&kernel_path, None)?;
    // Deciding run: IRQ run when the case asks for one (absolute cycle =
    // baseline total - 900 + offset, mirroring the Python sweep window).
    let (deciding, irq_run) = match case.irq_offset {
        Some(off) => {
            let at = base.cycles.saturating_sub(900) + off.min(880) as u64;
            let r = inner(&kernel_path, Some(at))?;
            (r.res.clone(), Some(r))
        }
        None => (base.res.clone(), None),
    };
    let fin = irq_run.as_ref().unwrap_or(&base);
    let res = &deciding;
    let get = |i: usize| res.get(i).copied().unwrap_or(0xFF);
    // A2-1381 maps PTY master/slave OFT tags 7/8 to the encoded device
    // handle (pair 0 in this fixture); other OFT tags are returned as-is.
    let expected_fdstat = match case.oft_type {
        7 => syms.map.get("FD_PTYM0").map(|&v| v as u8).unwrap_or(7),
        8 => syms.map.get("FD_PTYS0").map(|&v| v as u8).unwrap_or(8),
        other => other,
    };
    let checks = B1Checks {
        fdstat_result: get(0) == expected_fdstat && get(1) == 0,
        bank1_restore: get(2) == 0,
        fdstat_bank2_result: get(3) == expected_fdstat,
        bank2_restore: get(4) == 0x80,
        dup2_result: get(5) == 0xE1 && get(6) == 1,
        dup2_bank_restore: get(7) == 0,
        dup2set_col: fin.col0 == 0x80,
        irq_window_ok: get(8) == expected_fdstat
            && get(9) == 0
            && res.get(10) == base.res.get(10)
            && fin.zp == base.zp
            // The injection may land in a masked (SEI) stretch, in which
            // case a2emu65 drops it and IRQS stays 0 — the Python sweep
            // counts those as not taken. At most one may be taken.
            && irq_run.as_ref().map_or(true, |r| r.res.get(11).copied().map_or(false, |n| n <= 1)),
        irq_bad_clear: get(13) == 0,
    };
    let order: [(&'static str, bool); 9] = [
        ("fdstat_result", checks.fdstat_result),
        ("bank1_restore", checks.bank1_restore),
        ("fdstat_bank2_result", checks.fdstat_bank2_result),
        ("bank2_restore", checks.bank2_restore),
        ("dup2_result", checks.dup2_result),
        ("dup2_bank_restore", checks.dup2_bank_restore),
        ("dup2set_col", checks.dup2set_col),
        ("irq_window_ok", checks.irq_window_ok),
        ("irq_bad_clear", checks.irq_bad_clear),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("b1:{n}"));
    let passed = if fin.status.starts_with("HALT=") { sig.is_none() } else { false };
    Ok(B1Result {
        cycles: fin.cycles,
        checks,
        passed,
        failure_signature: if passed {
            None
        } else {
            sig.or_else(|| Some("b1:driver_halt".into()))
        },
        status_line: fin.status.clone(),
        res: deciding.clone(),
        irqs: get(11),
        inside: get(12) != 0,
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn bank1_artifact_map() -> BTreeMap<String, String> {
    match bank1_artifacts() {
        Ok(a) => [
            ("bank1_kernel".to_string(), a.kernel.display().to_string()),
            ("bank1_listing".to_string(), a.listing.display().to_string()),
            ("bank1_bin".to_string(), a.bank1_bin.display().to_string()),
            ("copyin_page".to_string(), a.copyin_page.display().to_string()),
            ("cc65_bin".to_string(), cc65_bin().map(|d| d.display().to_string()).unwrap_or_default()),
            ("a2emu65".to_string(), a2emu65_bin()),
        ]
        .into_iter()
        .collect(),
        Err(_) => BTreeMap::new(),
    }
}
