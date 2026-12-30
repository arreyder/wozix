//! `KSEG_CALL` / `KSTAT_MASK` IRQ-safety slice (A2-1109, ROCK-P2): a Rust
//! port of the A2-1103 a2emu65 fixture (`scripts/check-direct-kstat-mask.py`)
//! run against the read-only built artifacts in the sibling `a2-1103`
//! worktree (direct kernel patch 0023).
//!
//! One harness run drives the real flat `KSTAT_SYSCALL` handler: op 1 over
//! all 48 slots (the PRC_PSTAT read path), one op 2 (`KST_MASK_K` in the
//! KSEG), and the unknown-op error tail. Fixture annex state bytes live in aux
//! bank 0 at `$0800 + 16*pid + PCB_STATE`; both paths write their records
//! into aux0 buffers, and the Rust oracle checks bit-for-bit parity against
//! the case table plus the kernel's shift-loop mask order.
//!
//! The IRQ leg repeats the fixture with interrupts on and `--irq-at`
//! injected; the LC-common handler records whether it ever observed RAMRD
//! aux (it must not: the flat dispatch masks IRQs around `KSEG_CALL` and
//! the KSEG routine re-masks its own aux window) and the op-2 result must
//! still match the uninterrupted baseline.
//!
//! The deliberate mutation patches the KSEG routine's active-path `ror`
//! (`lda K_PCB_TMP / sec / ror / sta K_PCB_TMP`) to `lsr` in a temp-dir
//! copy: every active slot loses its mask bit, so `kstat:mask_parity`
//! fails deterministically. The built artifact is never modified.

use crate::case::KstatCase;
use crate::driver::{TempCase, a2emu65_bin, parse_equ, root, run_child};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

#[derive(Clone, Debug)]
pub struct KstatArtifacts {
    pub kernel: PathBuf,
    pub listing: PathBuf,
    pub lseg: PathBuf,
    pub lseg2: PathBuf,
    pub kseg: PathBuf,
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

/// Resolve the KSTAT artifacts read-only. Order per file: matching
/// `A2_KSTAT_*` env var, this worktree's `build/direct`, the
/// MAME-qualified `a2-1114` DUT build (`c6956ef`, A2-1125), then the
/// sibling `a2-1103/build/direct` tree. `A2_KSTAT_BUILD_DIR` overrides
/// the base directory; nothing is ever built here.
pub fn kstat_artifacts() -> Result<KstatArtifacts, String> {
    let r = root();
    let parent = r.parent().map(|p| p.to_path_buf());
    let mut dirs: Vec<PathBuf> = Vec::new();
    if let Ok(d) = std::env::var("A2_KSTAT_BUILD_DIR") {
        dirs.push(PathBuf::from(d));
    }
    dirs.push(r.join("build/direct"));
    if let Some(d) = crate::driver::dut_build_dir() {
        dirs.push(d);
    }
    if let Some(p) = &parent {
        dirs.push(p.join("a2-1103/build/direct"));
    }
    let cands = |rel: &str| dirs.iter().map(|d| d.join(rel)).collect::<Vec<_>>();
    let a = KstatArtifacts {
        kernel: pick("A2_KSTAT_KERNEL", &cands("maux/build/MAUXPLAY.SYSTEM")),
        listing: pick(
            "A2_KSTAT_LISTING",
            &cands("maux/build/MAUXPLAY.SYSTEM_Output.txt"),
        ),
        lseg: pick("A2_KSTAT_LSEG", &cands("maux/build/MAUXPLAY_LSEG")),
        lseg2: pick("A2_KSTAT_LSEG2", &cands("maux/build/MAUXPLAY_LSEG2")),
        kseg: pick("A2_KSTAT_KSEG", &cands("maux/build/MAUXPLAY_KSEG")),
        copyin_page: pick("A2_KSTAT_COPYIN_PAGE", &cands("obj/copyin.page")),
    };
    for (name, p) in [
        ("kstat kernel image", &a.kernel),
        ("kstat kernel listing", &a.listing),
        ("LSEG image", &a.lseg),
        ("LSEG2 image", &a.lseg2),
        ("KSEG image", &a.kseg),
        ("copyin page-1 binary", &a.copyin_page),
    ] {
        if !p.exists() {
            return Err(format!(
                "missing {name} at {} (set the matching A2_KSTAT_* env var or point A2_KSTAT_BUILD_DIR at the a2-1103 build/direct tree)",
                p.display()
            ));
        }
    }
    Ok(a)
}

/// cc65 bin directory holding `ca65`/`ld65` (shared with the bank-1 slice).
pub use crate::bank1::cc65_bin;

const KSTAT_SYMBOLS: &[&str] = &[
    "KSTAT_SYSCALL", "KST_MASK_K", "KST_OPPROC", "PRC_PARM", "KST_OUT",
    "K_PARMLO", "K_PARMHI", "K_CURBANK", "K_CURPID", "K_RESULT",
    "K_RESULT_ERR", "KST_DSTLO", "KST_DSTHI", "CPILC_SRC", "CPILC_SRC_END",
    "P_TMP", "P_TMP2", "P_COUNT", "K_CPY_PROC", "K_CPY_MAIN", "K_CPY_LEN",
    "K_CPY_ERR",
];

pub struct KstatSymbols {
    pub map: BTreeMap<&'static str, u16>,
}

impl KstatSymbols {
    pub fn get(&self, name: &str) -> u16 {
        self.map[name]
    }
}

pub(crate) fn kstat_symbols(arts: &KstatArtifacts) -> Result<KstatSymbols, String> {
    static CACHE: OnceLock<Result<KstatSymbols, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let text = std::fs::read_to_string(&arts.listing)
                .map_err(|e| format!("read listing {}: {e}", arts.listing.display()))?;
            let mut map = BTreeMap::new();
            for name in KSTAT_SYMBOLS {
                map.insert(*name, parse_equ(&text, name)?);
            }
            let syms = KstatSymbols { map };
            let (op2, opproc) = (syms.get("KST_MASK_K"), syms.get("KST_OPPROC"));
            if !(0xD400 <= op2 && op2 < 0xE000) {
                return Err(format!("KST_MASK_K=${op2:04X} outside KSEG ($D400-$DFFF)"));
            }
            if opproc >= 0xD000 {
                return Err(format!("KST_OPPROC=${opproc:04X} must stay flat"));
            }
            Ok(syms)
        })
        .as_ref()
        .map(|s| KstatSymbols { map: s.map.clone() })
        .map_err(|e| e.clone())
}

/// Harness, port of `check-direct-kstat-mask.py`: 48 op-1 calls (parms
/// advance 4 bytes each), one op 2, and one invalid op 4.
/// RES+2/RES+3 are the loop counters (the handler's ABI
/// leaves A/X/Y to the callee), RES+16/RES+17 count IRQs and RAMRD-aux
/// observations.
const HARNESS: &str = r#"
.setcpu "65C02"
RES    = $0900
start:  sei
        cld
        stz $C008               ; ALTZP off
        stz $C002               ; RAMRD main
        stz $C004               ; RAMWRT main
        stz $C000               ; 80STORE off
        ldx #$FF
        txs
        bit $C083               ; bank 2, write-enabled (kernel steady state)
        bit $C083
        ; a2emu65 plants sentinels at $0101/$0102 after --load, so install
        ; the page-1 COPYIN trampoline (staged at $0500) at run time.
        ldx #0
@cp1:   lda $0500,x
        sta $0100,x
        inx
        cpx #PAGE1_LEN
        bne @cp1
        stz RES+0
        stz RES+1
        stz RES+16
        stz RES+17
        stz K_CURBANK
        stz K_CURPID
        lda #<PARMS
        sta K_PARMLO
        lda #>PARMS
        sta K_PARMHI
        lda #48
        sta RES+2               ; op-1 loop counter (caller-saved ABI)
        beq @noop1
@op1:   jsr KSTAT_SYSCALL
        clc
        lda K_PARMLO
        adc #4
        sta K_PARMLO
        bcc :+
        inc K_PARMHI
:       dec RES+2
        bne @op1
@noop1:
        lda #<(PARMS+4*48)      ; op 2 parm block
        sta K_PARMLO
        lda #>(PARMS+4*48)
        sta K_PARMHI
        cli
        jsr KSTAT_SYSCALL
        sei
        lda #<(PARMS+4*49)      ; op 4 parm block: the ERR_INVAL tail
        sta K_PARMLO
        lda #>(PARMS+4*49)
        sta K_PARMHI
        jsr KSTAT_SYSCALL
        lda K_RESULT
        sta RES+0
        lda K_RESULT_ERR
        sta RES+1
        .export halt
halt:   jmp halt

        .segment "IRQ"
        .export irq
; LC common ($E100): its fetch is not RAMRD-governed, so it can run under
; whatever mapping the interrupted code had. It records the read mapping
; in bit 7 of $C013; RES+17 must stay 0 (the scan's RAMRD-aux window is
; never IRQ-reachable).
irq:    pha
        phx
        phy
        lda #$00
        bit $C013               ; N: RAMRD was aux
        bpl :+
        inc RES+17              ; saw aux: a masking failure
:       inc RES+16
        ply
        plx
        pla
        rti
"#;

struct Harness {
    #[allow(dead_code)]
    dir: PathBuf,
    code: PathBuf,
    irq: PathBuf,
    vec: PathBuf,
    page1: PathBuf,
    halt: u16,
}

fn harness() -> Result<&'static Harness, String> {
    static CACHE: OnceLock<Result<Harness, String>> = OnceLock::new();
    CACHE.get_or_init(|| {
        let arts = kstat_artifacts()?;
        let syms = kstat_symbols(&arts)?;
        let cc = cc65_bin()?;
        let kernel = std::fs::read(&arts.kernel)
            .map_err(|e| format!("read kstat kernel {}: {e}", arts.kernel.display()))?;
        let (a, b) = (
            (syms.get("CPILC_SRC") - 0x2000) as usize,
            (syms.get("CPILC_SRC_END") - 0x2000) as usize,
        );
        if b > kernel.len() || a >= b {
            return Err("CPILC_SRC..END outside kernel image".into());
        }
        let page1 = &kernel[a..b];
        let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-kstat-harness-{}", std::process::id())));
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
        src.push_str(&format!("PAGE1_LEN = {}\nPARMS = $0400\n", page1.len()));
        src.push_str(HARNESS);
        let sf = w("h.s", src.as_bytes())?;
        let cfg = w(
            "h.cfg",
            b"MEMORY { M: start=$0300, size=$400, file=\"%O.code\";\n         IRQ: start=$E100, size=$100, file=\"%O.irq\"; }\nSEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n",
        )?;
        let obj = dir.join("h.o");
        run_child(
            Command::new(cc.join("ca65")).arg("-o").arg(&obj).arg(&sf),
            "ca65 kstat harness",
        )?;
        let bin = dir.join("h.bin");
        run_child(
            Command::new(cc.join("ld65"))
                .arg("-C")
                .arg(&cfg)
                .arg("-o")
                .arg(&bin)
                .arg("-Ln")
                .arg(dir.join("h.lbl"))
                .arg(&obj),
            "ld65 kstat harness",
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

/// The kernel's shift-loop mask order, transcribed (kstmask.s): six
/// groups of eight slots, shifting right so the first slot of a group
/// lands on bit 0.
pub fn kernel_mask(states: &[u8]) -> [u8; 6] {
    debug_assert_eq!(states.len(), 48);
    let mut bits = [0u8; 6];
    for g in 0..6 {
        let mut acc = 0u8;
        for j in 0..8 {
            if states[8 * g + j] != 0 {
                acc = (acc >> 1) | 0x80;
            } else {
                acc >>= 1;
            }
        }
        bits[g] = acc;
    }
    bits
}

pub fn popcount(bits: &[u8; 6]) -> u32 {
    bits.iter().map(|b| b.count_ones()).sum()
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct KstatChecks {
    /// Every op-1 record's state byte equals the case table.
    pub op1_state: bool,
    /// The op-2 mask equals the case table in the kernel's bit order.
    pub mask_parity: bool,
    /// count == popcount(mask).
    pub count_popcount: bool,
    /// reserved byte is zero.
    pub reserved_zero: bool,
    /// Unknown op 4 reports ERR_INVAL through K_RESULT_ERR.
    pub unknown_op_inval: bool,
    /// The IRQ run's op-2 result equals the uninterrupted baseline.
    pub irq_result: bool,
    /// The IRQ handler never observed RAMRD aux.
    pub irq_ramrd_main: bool,
    /// At least one injected interrupt was taken (IRQs counter).
    pub irq_taken: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct KstatResult {
    pub cycles: u64,
    pub checks: KstatChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub status_line: String,
    /// Op-2 result bytes (mask[6], count, reserved).
    pub mask: Vec<u8>,
    /// Op-1 records (48 x 12 bytes).
    pub op1: Vec<u8>,
    /// IRQ counters (taken, ramrd_aux observations).
    pub irq_counts: [u8; 2],
}

struct RawRun {
    op1: Vec<u8>,
    op2: Vec<u8>,
    res: Vec<u8>,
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

/// One fixture run. `mutate` patches a temp-dir copy of the KSEG image:
/// the active-path `ror` (`A5 EB 38 6A 85 EB`) becomes `lsr`, so active
/// slots lose their mask bit and `kstat:mask_parity` fails. The built
/// artifact is never modified.
pub fn run_kstat(case: &KstatCase, mutate: bool) -> Result<KstatResult, String> {
    if !case.in_support() {
        return Err("kstat case out of support".into());
    }
    let arts = kstat_artifacts()?;
    let syms = kstat_symbols(&arts)?;
    let h = harness()?;
    let tmp = TempCase::new("kstat")?;

    let kseg_path: PathBuf = if mutate {
        let mut kseg = std::fs::read(&arts.kseg)
            .map_err(|e| format!("read KSEG image: {e}"))?;
        // The routine starts at KST_MASK_K; search the pattern in its
        // window (120 bytes is generous for the 77-byte routine).
        let base = (syms.get("KST_MASK_K") - 0xD400) as usize;
        let end = (base + 160).min(kseg.len());
        let pat = [0xA5u8, 0xEB, 0x38, 0x6A, 0x85, 0xEB];
        let mut hits = Vec::new();
        let mut i = base;
        while i + pat.len() <= end {
            if kseg[i..i + pat.len()] == pat {
                hits.push(i);
            }
            i += 1;
        }
        if hits.len() != 1 {
            return Err(format!(
                "mutation site: expected one `lda K_PCB_TMP / sec / ror / sta` in KST_MASK_K, found {}",
                hits.len()
            ));
        }
        kseg[hits[0] + 3] = 0x4A; // ror -> lsr
        tmp.write("kseg-mut", &kseg)?
    } else {
        arts.kseg.clone()
    };

    // Parms: op-1 blocks, op-2 block, unknown-op block.
    let mut parms = Vec::new();
    for slot in 0..48u16 {
        let dest = 0x1000 + 12 * slot;
        parms.extend([1, slot as u8, (dest & 0xFF) as u8, (dest >> 8) as u8]);
    }
    parms.extend([2, 0, 0x00, 0x13]); // op 2 -> aux0:$1300
    // A2-1384 assigned op 3 to the hardware capability map.
    // Use the same unknown op as check-direct-kstat-mask.py and a
    // separate destination so a future opcode cannot overwrite the mask.
    parms.extend([4, 0, 0x10, 0x13]); // unknown op
    let f_parms = tmp.write("parms", &parms)?;

    // Fixture annex: pid + state at the 16-byte stride.
    let mut annex = vec![0u8; 48 * 16];
    for (slot, st) in case.states.iter().enumerate() {
        annex[slot * 16] = slot as u8;
        annex[slot * 16 + 1] = *st;
    }
    let f_annex = tmp.write("annex", &annex)?;

    let inner = |kseg_path: &Path, irq_at: Option<u64>| -> Result<RawRun, String> {
        let mut cmd = Command::new(a2emu65_bin());
        cmd.args([
            "--lc-ram",
            "--load", &format!("main:0x2000:{}", arts.kernel.display()),
            "--load", &format!("main:0x1300:{}", arts.lseg.display()),
            "--load", &format!("lcb2:0xD000:{}", arts.lseg2.display()),
            "--load", &format!("lcb2:0xD400:{}", kseg_path.display()),
            "--load", &format!("lchi:0xE000:{}", arts.copyin_page.display()),
            "--load", &format!("main:0x0500:{}", h.page1.display()),
            "--load", &format!("main:0x0300:{}", h.code.display()),
            "--load", &format!("lchi:0xE100:{}", h.irq.display()),
            "--load", &format!("aux0:0x0400:{}", f_parms.display()),
            "--load", &format!("aux0:0x0800:{}", f_annex.display()),
            "--load", &format!("lchi:0xFFFE:{}", h.vec.display()),
            "--pc", "0x0300",
            "--halt-pc", &format!("0x{:04X}", h.halt),
            "--max-cycles", "4000000",
            "--dump", "aux0:0x1000:576",
            "--dump", "aux0:0x1300:12",
            "--dump", "main:0x0900:18",
        ]);
        if let Some(at) = irq_at {
            cmd.args(["--irq-at", &at.to_string()]);
        }
        let out = run_child(&mut cmd, "kstat")?;
        let status = out.lines().next().unwrap_or("").to_string();
        let op1 = parse_dump(&out, "aux0:$1000").ok_or("no op-1 dump")?;
        let op2 = parse_dump(&out, "aux0:$1300").ok_or("no op-2 dump")?;
        let res = parse_dump(&out, "main:$0900").ok_or("no RES dump")?;
        let cycles: u64 = status
            .split_whitespace()
            .find_map(|t| t.strip_prefix("cycles="))
            .and_then(|s| s.parse().ok())
            .unwrap_or(0);
        Ok(RawRun { op1, op2, res, cycles, status })
    };

    let base = inner(&kseg_path, None)?;
    let (deciding, irq_run) = match case.irq_offset {
        Some(off) => {
            // The op-2 call sits at the end of the fixture; sweep the last
            // 3000 cycles (the call is ~3 kcycles wide including the loop).
            let at = base.cycles.saturating_sub(3000) + off.min(2999) as u64;
            let r = inner(&kseg_path, Some(at))?;
            (r.op2.clone(), Some(r))
        }
        None => (base.op2.clone(), None),
    };
    let fin = irq_run.as_ref().unwrap_or(&base);
    let irq_counts = [
        fin.res.get(16).copied().unwrap_or(0),
        fin.res.get(17).copied().unwrap_or(0),
    ];
    let op1_records = base.op1.clone();
    let deciding_op2 = deciding.clone();

    let want = kernel_mask(&case.states);
    let want_count = popcount(&want);
    let got_mask: Vec<u8> = deciding.get(0..6).unwrap_or(&[]).to_vec();
    let got_count = deciding.get(6).copied().unwrap_or(0xFF);
    let op1_state_ok = (0..48).all(|slot| {
        base.op1.get(12 * slot + 1).copied() == Some(case.states[slot])
    });
    let checks = KstatChecks {
        op1_state: op1_state_ok,
        mask_parity: got_mask == want,
        count_popcount: got_count as u32 == want_count,
        reserved_zero: deciding.get(7).copied() == Some(0),
        unknown_op_inval: base.res.get(1).copied() == Some(1),
        irq_result: irq_run
            .as_ref()
            .map_or(true, |r| r.op2.get(0..6) == base.op2.get(0..6)),
        irq_ramrd_main: fin.res.get(17).copied() == Some(0),
        irq_taken: irq_run
            .as_ref()
            .map_or(false, |r| r.res.get(16).copied().unwrap_or(0) >= 1),
    };
    let order: [(&'static str, bool); 7] = [
        ("op1_state", checks.op1_state),
        ("mask_parity", checks.mask_parity),
        ("count_popcount", checks.count_popcount),
        ("reserved_zero", checks.reserved_zero),
        ("unknown_op_inval", checks.unknown_op_inval),
        ("irq_result", checks.irq_result),
        ("irq_ramrd_main", checks.irq_ramrd_main),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("kstat:{n}"));
    let passed = if fin.status.starts_with("HALT=") { sig.is_none() } else { false };
    Ok(KstatResult {
        cycles: fin.cycles,
        checks,
        passed,
        failure_signature: if passed {
            None
        } else {
            sig.or_else(|| Some("kstat:driver_halt".into()))
        },
        status_line: fin.status.clone(),
        mask: deciding_op2,
        op1: op1_records,
        irq_counts,
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn kstat_artifact_map() -> BTreeMap<String, String> {
    match kstat_artifacts() {
        Ok(a) => [
            ("kstat_kernel".to_string(), a.kernel.display().to_string()),
            ("kstat_listing".to_string(), a.listing.display().to_string()),
            ("kseg".to_string(), a.kseg.display().to_string()),
            ("copyin_page".to_string(), a.copyin_page.display().to_string()),
            ("cc65_bin".to_string(), cc65_bin().map(|d| d.display().to_string()).unwrap_or_default()),
            ("a2emu65".to_string(), a2emu65_bin()),
        ]
        .into_iter()
        .collect(),
        Err(_) => BTreeMap::new(),
    }
}
