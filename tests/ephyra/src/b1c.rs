//! P4.10c expanded LC bank-1 island slice (A2-1109, ROCK-P2): a Rust
//! port of the A2-1090 `check-direct-bank1.py` fixture run against the
//! read-only built artifacts in the sibling `a2-1090` worktree (the
//! island grew to `$D000-$D524`: `procpool.s`, `procsig2.s`, the
//! `procsig.s` primitives and `PRC_PSTAT`).
//!
//! The fixture calls the A2-1085 entries (fdstat/dup2/dup2_set through
//! `B1_CALL` from both entry banks), then the expanded entries in order:
//! `POOL_INIT` (the three flat vector cells must become the island
//! entries), `PRC_SIG_ZRO`/`PRC_SIG_TST`/`PRC_SIG_DSP` (flat stubs), and
//! `B1_SIGPEND`/`B1_SIGNAL`/`B1_PSTAT` through the island vectors. The
//! last `fdstat` runs with interrupts on; an LC-common handler records
//! in-island delivery (PC in `$D0xx`), bank state, and nested-call
//! violations, and the run must end exactly like the uninterrupted
//! baseline.
//!
//! The deliberate mutation patches the `B1_PSTAT` vector in a temp-dir
//! copy of the island binary to point at `B1_FDSTAT`, so the PSTAT read
//! never writes its buffer and `b1c:pstat_model` fails deterministically.
//! The built artifact is never modified.

use crate::case::B1cCase;
use crate::bank1::cc65_bin;
use crate::driver::{TempCase, a2emu65_bin, parse_equ, root, run_child};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

#[derive(Clone, Debug)]
pub struct B1cArtifacts {
    pub kernel: PathBuf,
    pub listing: PathBuf,
    pub lseg: PathBuf,
    pub lseg2: PathBuf,
    pub kseg: PathBuf,
    pub bank1_bin: PathBuf,
    pub bank1_lbl: PathBuf,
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

/// Resolve the P4.10c island artifacts read-only. Order per file:
/// matching `A2_B1C_*` env var, this worktree's `build/direct`, the
/// MAME-qualified `a2-1114` DUT build (`c6956ef`, A2-1125), then the
/// sibling `a2-1090/build/direct` tree. `A2_B1C_BUILD_DIR` overrides the
/// base directory.
pub fn b1c_artifacts() -> Result<B1cArtifacts, String> {
    let r = root();
    let parent = r.parent().map(|p| p.to_path_buf());
    let mut dirs: Vec<PathBuf> = Vec::new();
    if let Ok(d) = std::env::var("A2_B1C_BUILD_DIR") {
        dirs.push(PathBuf::from(d));
    }
    dirs.push(r.join("build/direct"));
    if let Some(d) = crate::driver::dut_build_dir() {
        dirs.push(d);
    }
    if let Some(p) = &parent {
        dirs.push(p.join("a2-1090/build/direct"));
    }
    let cands = |rel: &str| dirs.iter().map(|d| d.join(rel)).collect::<Vec<_>>();
    let a = B1cArtifacts {
        kernel: pick("A2_B1C_KERNEL", &cands("maux/build/MAUXPLAY.SYSTEM")),
        listing: pick(
            "A2_B1C_LISTING",
            &cands("maux/build/MAUXPLAY.SYSTEM_Output.txt"),
        ),
        lseg: pick("A2_B1C_LSEG", &cands("maux/build/MAUXPLAY_LSEG")),
        lseg2: pick("A2_B1C_LSEG2", &cands("maux/build/MAUXPLAY_LSEG2")),
        kseg: pick("A2_B1C_KSEG", &cands("maux/build/MAUXPLAY_KSEG")),
        bank1_bin: pick("A2_B1C_BIN", &cands("obj/bank1.bin")),
        bank1_lbl: pick("A2_B1C_LBL", &cands("obj/bank1.lbl")),
        copyin_page: pick("A2_B1C_COPYIN_PAGE", &cands("obj/copyin.page")),
    };
    for (name, p) in [
        ("a2-1090 kernel image", &a.kernel),
        ("a2-1090 kernel listing", &a.listing),
        ("LSEG image", &a.lseg),
        ("LSEG2 image", &a.lseg2),
        ("KSEG image", &a.kseg),
        ("bank1 island binary", &a.bank1_bin),
        ("bank1 island labels", &a.bank1_lbl),
        ("copyin page-1 binary", &a.copyin_page),
    ] {
        if !p.exists() {
            return Err(format!(
                "missing {name} at {} (set the matching A2_B1C_* env var or point A2_B1C_BUILD_DIR at the a2-1090 build/direct tree)",
                p.display()
            ));
        }
    }
    Ok(a)
}

const B1C_SYMBOLS: &[&str] = &[
    "B1_CALL", "B1_FDSTAT", "B1_DUP2", "B1_DUP2_SET", "K_CURBANK", "K_CURPID",
    "K_PARMLO", "K_PARMHI", "K_RESULT", "K_RESULT_ERR", "P_TMP", "P_TMP2",
    "P_FD", "P_OBJ", "K_CLSERR", "OFT_TYPE", "CPILC_SRC", "CPILC_SRC_END",
    "P_COUNT", "P_PID", "K_CPY_PROC", "K_CPY_MAIN", "K_CPY_LEN", "K_CPY_ERR",
    "B1_PSTAT", "B1_SIGNAL", "B1_SIGPEND", "B1_POOL_INIT", "B1_SIG_TST",
    "B1_SIG_ZRO", "B1_SIG_INH", "B1_SIG_DSP", "POOL_INIT", "K_POOL_ADD",
    "K_POOL_REL", "K_POOL_SYS", "PRC_PARM", "K_PCB_SCRATCH", "PSG_OLD",
    "K_SIGB_LO", "K_SIGB_HI", "PRC_SIG_TST", "PRC_SIG_ZRO", "PRC_SIG_INH",
    "PRC_SIG_DSP", "PSG_NLO", "PSG_NHI", "PSG_PID", "PSG_TGT", "PSG_MODE",
    "K_PCB_TMP2", "K_PCB_PTR",
];

pub struct B1cSymbols {
    pub map: BTreeMap<&'static str, u16>,
}

impl B1cSymbols {
    pub fn get(&self, name: &str) -> u16 {
        self.map[name]
    }
}

pub(crate) fn b1c_symbols(arts: &B1cArtifacts) -> Result<B1cSymbols, String> {
    static CACHE: OnceLock<Result<B1cSymbols, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let text = std::fs::read_to_string(&arts.listing)
                .map_err(|e| format!("read listing {}: {e}", arts.listing.display()))?;
            let mut map = BTreeMap::new();
            for name in B1C_SYMBOLS {
                map.insert(*name, parse_equ(&text, name)?);
            }
            let syms = B1cSymbols { map };
            let v = [
                syms.get("B1_DUP2_SET"),
                syms.get("B1_DUP2"),
                syms.get("B1_FDSTAT"),
                syms.get("B1_PSTAT"),
                syms.get("B1_SIGNAL"),
                syms.get("B1_SIGPEND"),
                syms.get("B1_POOL_INIT"),
                syms.get("B1_SIG_TST"),
                syms.get("B1_SIG_ZRO"),
                syms.get("B1_SIG_INH"),
                syms.get("B1_SIG_DSP"),
            ];
            if v != [
                0xD000, 0xD003, 0xD006, 0xD009, 0xD00C, 0xD00F, 0xD012, 0xD015, 0xD018,
                0xD01B, 0xD01E,
            ] {
                return Err(format!("A2-1090 island vectors unexpected: {v:04X?}"));
            }
            Ok(syms)
        })
        .as_ref()
        .map(|s| B1cSymbols { map: s.map.clone() })
        .map_err(|e| e.clone())
}

/// Island routine labels from `bank1.lbl` (the POOL_INIT vector cells
/// must hold these after the call).
pub struct IslandLabels {
    pub pool_addbank: u16,
    pub pool_release: u16,
    pub pool_syscall: u16,
}

pub fn island_labels(arts: &B1cArtifacts) -> Result<IslandLabels, String> {
    static CACHE: OnceLock<Result<IslandLabels, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let text = std::fs::read_to_string(&arts.bank1_lbl)
                .map_err(|e| format!("read bank1.lbl: {e}"))?;
            let mut m = BTreeMap::new();
            for line in text.lines() {
                let parts: Vec<&str> = line.split_whitespace().collect();
                if parts.len() >= 3 && parts[0] == "al" {
                    if let Ok(v) = u16::from_str_radix(parts[1], 16) {
                        m.insert(parts[2].trim_start_matches('.').to_string(), v);
                    }
                }
            }
            let g = |n: &str| m.get(n).copied().ok_or_else(|| format!("{n} not in bank1.lbl"));
            Ok(IslandLabels {
                pool_addbank: g("b1_pool_addbank")?,
                pool_release: g("b1_pool_release")?,
                pool_syscall: g("b1_pool_syscall")?,
            })
        })
        .as_ref()
        .map(|l| IslandLabels {
            pool_addbank: l.pool_addbank,
            pool_release: l.pool_release,
            pool_syscall: l.pool_syscall,
        })
        .map_err(|e| e.clone())
}

/// Fixture, port of A2-1090 `check-direct-bank1.py` with three case
/// axes: the PSTAT slot byte (`PARM_AXES+0`) and SIGNAL signo/action
/// (`PARM_AXES+1/+2`). Everything else is the gate's fixed sequence.
const HARNESS: &str = r#"
.setcpu "65C02"
RES    = $0800
IRQS   = $0840
PAGE1_STAGE = $0600
INSIDE = $0841
BAD    = $0842
BANKAT = $0843
PARMS  = $0400                  ; aux bank 0: fd, newfd = 1, 8
PARM_AXES = $1000               ; main: pstat slot, signo, action
start:  sei
        cld
        stz $C008               ; ALTZP off (the boot does this)
        stz $C002               ; RAMRD main
        stz $C004               ; RAMWRT main
        stz $C000               ; 80STORE off
        stz $C073               ; BANKSEL = 0 (the annex bank)
        ldx #$FF
        txs
        ; a2emu65 plants sentinels at $0101/$0102 after --load, so install
        ; the page-1 COPYIN trampoline (staged at $0600) at run time.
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
        lda #3
        sta OFT_TYPE+2          ; fd 1 -> OFT 2, type 3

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
        sta RES+2
; 2: fdstat from bank 2
        bit BANK2
        bit BANK2
        jsr B1_CALL
        .word B1_FDSTAT
        lda K_RESULT
        sta RES+3
        lda $C011
        and #$80
        sta RES+4
; 3: dup2 with newfd=8 -> ERR_INVAL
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
; 4: dup2_set a device object into fd 0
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
; ---------- A2-1090: the expanded island entries ----------
; 6: POOL_INIT through its flat jmp (cell) stub.
        lda #$EE
        sta K_POOL_ADD
        sta K_POOL_REL
        sta K_POOL_SYS
        bit BANK1
        bit BANK1
        lda #$55
        jsr POOL_INIT
        lda K_POOL_ADD
        sta RES+14
        lda K_POOL_ADD+1
        sta RES+15
        lda K_POOL_REL
        sta RES+16
        lda K_POOL_REL+1
        sta RES+17
        lda K_POOL_SYS+1
        sta RES+18
        lda $C011
        and #$80
        sta RES+19
; 7: PRC_SIG_ZRO through its stub
        cli
        lda #3
        jsr PRC_SIG_ZRO
        sei
; 8: PRC_SIG_TST: clear, set, clear
        lda #4
        sta K_CURPID
        lda #4
        jsr PRC_SIG_TST
        bcs :+
        lda #$C0
        sta RES+20
        bra :++
:       lda #$FF
        sta RES+20
:       sta $C005               ; RAMWRT aux: set catch+pend on row 4
        lda #1
        sta SIG_TBL+32
        sta SIG_TBL+36
        sta $C004
        cli
        lda #4
        jsr PRC_SIG_TST
        sei
        bcc :+
        lda RES+20
        ora #$01
        sta RES+20
:       cli
        lda #4
        jsr PRC_SIG_TST
        clc
        sei
        bcc :+
        lda RES+20
        ora #$02
        sta RES+20
:
; 9: PRC_SIG_DSP: DFL/IGN/CATCH
        cli
        lda #1
        sta PRC_PARM+1
        lda #5
        jsr PRC_SIG_DSP
        sta RES+21
        sta $C005
        lda #1
        sta SIG_TBL+42
        sta $C004
        lda #5
        jsr PRC_SIG_DSP
        sta RES+22
        sta $C005
        lda #0
        sta SIG_TBL+42
        lda #1
        sta SIG_TBL+40
        sta $C004
        lda #5
        jsr PRC_SIG_DSP
        sei
        sta RES+23
; 10: PRC_SIGPEND through the island vector: row 6 has pend bit 1.
        cli
        lda #6
        sta K_CURPID
        jsr B1_SIGPEND
        sei
        lda K_RESULT
        sta RES+24
; 11: PRC_SIGNAL through the island vector: parms from PARM_AXES.
        cli
        lda #7
        sta K_CURPID
        sta $C005               ; the parm page lives in the process's aux
        lda PARM_AXES+1
        sta PARMS+0             ; signo
        lda PARM_AXES+2
        sta PARMS+1             ; action
        sta $C004
        jsr B1_SIGNAL
        sei
        lda K_RESULT
        sta RES+25
; 12: PRC_SIG_INH through its stub: child 9 inherits parent 8's IGN.
        cli
        lda #8
        ldx #9
        ldy #0
        jsr PRC_SIG_INH
        sei
; 13: PRC_PSTAT through the island vector: mode 0 record -> aux $0200.
        cli
        sta $C005
        lda PARM_AXES+0
        sta PARMS+0             ; slot (mode 0)
        lda #0
        sta PARMS+1
        lda #$02
        sta PARMS+2
        sta $C004
        jsr B1_PSTAT
        sei
        lda $0200
        sta RES+26
        lda $0201
        sta RES+27
        lda $0205
        sta RES+28
        lda K_RESULT_ERR
        sta RES+29
        lda K_RESULT
        sta RES+33              ; the PSTAT result/error code
        lda IRQS
        sta RES+30
        lda INSIDE
        sta RES+31
        lda BAD
        sta RES+32
        .export halt
halt:   jmp halt

        .segment "IRQ"
        .export irq
; The handler lives in the Language Card common ($E200): RAMRD/RAMWRT/ALTZP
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
        lda K_RESULT
        pha
        lda K_RESULT_ERR
        pha
        lda K_PCB_PTR
        pha
        lda K_PCB_TMP2
        pha
        ldx #6
@svb:   lda K_PCB_SCRATCH,x
        pha
        dex
        bpl @svb
        lda K_SIGB_LO
        pha
        lda K_SIGB_HI
        pha
        ldx #8
@svp:   lda PRC_PARM,x          ; the nested fdstat's PCPI_CALLPARM reuses it
        pha
        dex
        bpl @svp
        tsx
        lda $0128,x             ; the interrupted PC, high byte ($0100+3+37 pushes)
        cmp #$D0
        bcc @restore
        cmp #ISLAND_END_HI      ; first page past the bank-1 island image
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
        bit BANK1
        bit BANK1
        bra @restore
@bad:   inc BAD
        bit BANK1
        bit BANK1
@restore:
        ldx #0
@rsp:   pla
        sta PRC_PARM,x
        inx
        cpx #9
        bne @rsp
        pla
        sta K_SIGB_HI
        pla
        sta K_SIGB_LO
        ldx #0
@rsb:   pla
        sta K_PCB_SCRATCH,x
        inx
        cpx #7
        bne @rsb
        pla
        sta K_PCB_TMP2
        pla
        sta K_PCB_PTR
        pla
        sta K_RESULT_ERR
        pla
        sta K_RESULT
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
        pla
        bpl :+
        sta $C005               ; RAMWRT aux again
:       pla
        bpl :+
        sta $C003               ; RAMRD aux again
:       ply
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
        let arts = b1c_artifacts()?;
        let syms = b1c_symbols(&arts)?;
        let labels = island_labels(&arts)?;
        let cc = cc65_bin()?;
        let kernel = std::fs::read(&arts.kernel)
            .map_err(|e| format!("read a2-1090 kernel: {e}"))?;
        let (a, b) = (
            (syms.get("CPILC_SRC") - 0x2000) as usize,
            (syms.get("CPILC_SRC_END") - 0x2000) as usize,
        );
        if b > kernel.len() || a >= b {
            return Err("CPILC_SRC..END outside kernel image".into());
        }
        let page1 = &kernel[a..b];
        let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2ephyra-b1c-harness-{}", std::process::id())));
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
            "POOL_ADDBANK_X = ${:04X}\nPOOL_RELEASE_X = ${:04X}\nPOOL_SYSCALL_X = ${:04X}\n",
            labels.pool_addbank, labels.pool_release, labels.pool_syscall
        ));
        src.push_str(&format!(
            "SIG_TBL = $7500\nBANK1 = $C08B\nBANK2 = $C083\nPAGE1_LEN = {}\n",
            page1.len()
        ));
        // A2-2701: the island outgrew $D524 (fdstat now runs at $D8xx), so
        // the handler's in-island bound is the real bank-1 image extent.
        let island_len = std::fs::metadata(&arts.bank1_bin)
            .map_err(|e| format!("stat bank1 island: {e}"))?
            .len() as usize;
        if island_len == 0 || island_len > 0x1000 {
            return Err(format!("bank1 island size {island_len} outside $D000-$DFFF"));
        }
        src.push_str(&format!("ISLAND_END_HI = ${:02X}\n", (0xD000 + island_len + 0xFF) >> 8));
        src.push_str(HARNESS);
        let sf = w("h.s", src.as_bytes())?;
        let cfg = w(
            "h.cfg",
            b"MEMORY { M: start=$0300, size=$300, file=\"%O.code\";\n         IRQ: start=$E200, size=$200, file=\"%O.irq\"; }\nSEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n",
        )?;
        let obj = dir.join("h.o");
        run_child(
            Command::new(cc.join("ca65")).arg("-o").arg(&obj).arg(&sf),
            "ca65 b1c harness",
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
            "ld65 b1c harness",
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
pub struct B1cChecks {
    // A2-1085 base entries
    pub fdstat_bank1: bool,
    pub fdstat_bank2_restore: bool,
    pub dup2_inval: bool,
    pub dup2_bank_restore: bool,
    pub dup2set_col: bool,
    // P4.10c expanded entries
    pub pool_init_cells: bool,
    pub pool_init_bank: bool,
    pub sig_zro_row: bool,
    pub sig_tst_flags: bool,
    pub sig_dsp_actions: bool,
    pub sigpend_result: bool,
    pub signal_model: bool,
    pub sig_inh_copy: bool,
    pub pstat_model: bool,
    // IRQ window
    pub irq_window_ok: bool,
    pub irq_bad_clear: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct B1cResult {
    pub cycles: u64,
    pub checks: B1cChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub status_line: String,
    /// Fixture RES block ($0800, 40 bytes).
    pub res: Vec<u8>,
    /// Annex/SIG_TBL dump (aux0:$7500, 96 bytes).
    pub annex: Vec<u8>,
    /// PSTAT buffer dump (aux0:$0200, 8 bytes).
    pub pstat_buf: Vec<u8>,
    pub irqs: u8,
    pub inside: bool,
}

struct RawRun {
    res: Vec<u8>,
    col0: u8,
    annex: Vec<u8>,
    pstat_buf: Vec<u8>,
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

/// The PSTAT mode-0 record for a planted PCB row (`$0800 + 16*slot`):
/// PID STATE WCHAN BANK PARENT EXITSTAT, where EXITSTAT is plant[6]
/// (the routine folds SAVEDSP's gap first).
pub fn pstat_record(plant: &[u8; 7]) -> [u8; 6] {
    [plant[0], plant[1], plant[2], plant[3], plant[4], plant[6]]
}

/// SIGNAL's previous action for a zeroed row, then the row bits the call
/// leaves behind (catch/ign/pend 16-bit LE at +0/+2/+4; bit `signo-1`).
/// `None` = the call must fail ERR_INVAL and leave the row untouched:
/// signo 0, signo 9 (SIGKILL is never catchable) and signo >= 16.
pub fn signal_model(action: u8, signo: u8) -> Option<(u8, [u8; 6])> {
    if signo == 0 || signo == 9 || signo >= 16 {
        return None;
    }
    let bit = 1u8 << ((signo - 1) & 7);
    let off = ((signo - 1) / 8) as usize;
    let mut after = [0u8; 6];
    match action {
        2 => after[off] |= bit,        // CATCH
        1 => after[2 + off] |= bit,    // IGN
        _ => {}                        // DFL: everything clear
    }
    Some((0, after)) // previous action on a zero row is DFL
}

/// One fixture run. `mutate` patches a temp-dir copy of the island
/// binary: the `B1_PSTAT` vector (`jmp b1_pstat`) is retargeted at
/// `B1_FDSTAT`, so the PSTAT read never writes its buffer and
/// `b1c:pstat_model` fails. The built artifact is never modified.
pub fn run_b1c(case: &B1cCase, mutate: bool) -> Result<B1cResult, String> {
    if !case.in_support() {
        return Err("b1c case out of support".into());
    }
    let arts = b1c_artifacts()?;
    let syms = b1c_symbols(&arts)?;
    let labels = island_labels(&arts)?;
    let h = harness()?;
    let tmp = TempCase::new("b1c")?;

    let island_path: PathBuf = if mutate {
        let mut isl = std::fs::read(&arts.bank1_bin)
            .map_err(|e| format!("read island binary: {e}"))?;
        let off = (syms.get("B1_PSTAT") - 0xD000) as usize;
        if isl.get(off) != Some(&0x4C) {
            return Err(format!(
                "mutation site: expected jmp at B1_PSTAT ($D009), got {:?}",
                isl.get(off..off + 3)
            ));
        }
        isl[off + 1] = 0x06; // -> B1_FDSTAT vector
        isl[off + 2] = 0xD0;
        tmp.write("bank1-mut", &isl)?
    } else {
        arts.bank1_bin.clone()
    };

    // Case axes in main RAM.
    let axes = [case.pstat_slot, case.signo, case.action];
    let f_axes = tmp.write("axes", &axes)?;

    // Annex / SIG_TBL fixture (gate's layout) at aux0:$7500.
    let mut annex = vec![0u8; 96];
    annex[3 * 8..4 * 8].fill(0xFF); // ZRO clears row 3
    annex[0..8].copy_from_slice(&[7, 2, 0, 0, 0, 0, 0, 0]);
    annex[6 * 8 + 4] = 1; // row 6: pending signo 1 (SIGPEND)
    annex[8 * 8 + 2] = 0xA5; // row 8: INH parent IGN bytes
    annex[8 * 8 + 3] = 0x5A;
    let f_annex = tmp.write("annex", &annex)?;

    // PCB array at aux0:$0800: plant the case's slot (all 48 rows exist;
    // the gate's PID 7/STATE 2 is kept for slot 0's neighbours).
    let mut pcb = vec![0u8; 48 * 16];
    for slot in 0..48u8 {
        let o = slot as usize * 16;
        pcb[o] = 7 + slot;
        pcb[o + 1] = 2;
        pcb[o + 2] = 0x11;
        pcb[o + 3] = slot;
        pcb[o + 4] = 0x22;
        pcb[o + 5] = 0;
        pcb[o + 6] = 0x33;
    }
    let f_pcb = tmp.write("pcb", &pcb)?;

    let mut fdcols = vec![0u8; 0x40];
    fdcols.push(2); // fd 1 -> OFT 2
    let f_fdcols = tmp.write("fdcols", &fdcols)?;
    let f_parms = tmp.write("parms", &[1, 8])?; // fd, newfd (aux0:$0400)
    let f_zp = tmp.write("zp", &(0xD0u8..=0xFF).collect::<Vec<u8>>())?;

    let inner = |island_path: &Path, irq_at: Option<u64>| -> Result<RawRun, String> {
        let mut cmd = Command::new(a2emu65_bin());
        cmd.args([
            "--lc-ram",
            "--load", &format!("main:0x2000:{}", arts.kernel.display()),
            "--load", &format!("main:0x1300:{}", arts.lseg.display()),
            "--load", &format!("lcb2:0xD000:{}", arts.lseg2.display()),
            "--load", &format!("lcb2:0xD400:{}", arts.kseg.display()),
            "--load", &format!("lcb1:0xD000:{}", island_path.display()),
            "--load", &format!("lchi:0xE000:{}", arts.copyin_page.display()),
            "--load", &format!("main:0x0600:{}", h.page1.display()),
            "--load", &format!("main:0x0300:{}", h.code.display()),
            "--load", &format!("lchi:0xE200:{}", h.irq.display()),
            "--load", &format!("main:0x00D0:{}", f_zp.display()),
            "--load", &format!("main:0x1000:{}", f_axes.display()),
            "--load", &format!("aux0:0x0400:{}", f_parms.display()),
            "--load", &format!("aux0:0x7500:{}", f_annex.display()),
            "--load", &format!("aux0:0x0800:{}", f_pcb.display()),
            "--load", &format!("aux0:0xB400:{}", f_fdcols.display()),
            "--load", &format!("lchi:0xFFFE:{}", h.vec.display()),
            "--pc", "0x0300",
            "--halt-pc", &format!("0x{:04X}", h.halt),
            "--max-cycles", "2000000",
            "--dump", "main:0x0800:40",
            "--dump", "aux0:0xB400:8",
            "--dump", "aux0:0x7500:96",
            "--dump", "aux0:0x0200:8",
            "--dump", "main:0x00D0:48",
        ]);
        if let Some(at) = irq_at {
            cmd.args(["--irq-at", &at.to_string()]);
        }
        let out = run_child(&mut cmd, "b1c")?;
        let status = out.lines().next().unwrap_or("").to_string();
        let res = parse_dump(&out, "main:$0800").ok_or("no RES dump")?;
        let col = parse_dump(&out, "aux0:$B400").ok_or("no fdcol dump")?;
        let annex = parse_dump(&out, "aux0:$7500").ok_or("no annex dump")?;
        let pstat_buf = parse_dump(&out, "aux0:$0200").ok_or("no pstat dump")?;
        let zp = parse_dump(&out, "main:$00D0").unwrap_or_default();
        let cycles: u64 = status
            .split_whitespace()
            .find_map(|t| t.strip_prefix("cycles="))
            .and_then(|s| s.parse().ok())
            .unwrap_or(0);
        Ok(RawRun {
            res,
            col0: col.first().copied().unwrap_or(0xFF),
            annex,
            pstat_buf,
            zp,
            cycles,
            status,
        })
    };

    let base = inner(&island_path, None)?;
    let deciding = match case.irq_offset {
        Some(off) => {
            // The gate's traced in-island window (the `cli` stretch around
            // the fdstat section); sweep it densely.
            let at = base.cycles.saturating_sub(6600) + off.min(1300) as u64;
            inner(&island_path, Some(at))?
        }
        None => inner(&island_path, None)?,
    };
    let res = &deciding.res;
    let get = |i: usize| res.get(i).copied().unwrap_or(0xFF);

    let pa = labels.pool_addbank;
    let pr = labels.pool_release;
    let ps = labels.pool_syscall;
    let annex_row7 = |i: usize| deciding.annex.get(56 + i).copied().unwrap_or(0xFF);
    let signal_ok = match signal_model(case.action, case.signo) {
        Some((want_prev, want_row)) => {
            get(25) == want_prev && (0..6).all(|i| annex_row7(i) == want_row[i])
        }
        None => get(25) == 0xE1 && (0..6).all(|i| annex_row7(i) == 0),
    };

    let pstat_ok = if case.pstat_slot >= 48 {
        get(29) == 1 && get(33) == 0xE1
            && deciding.pstat_buf.iter().all(|&b| b == 0)
    } else {
        let plant = [7 + case.pstat_slot, 2, 0x11, case.pstat_slot, 0x22, 0, 0x33];
        let want = pstat_record(&plant);
        get(29) == 0 && get(33) == 0
            && deciding.pstat_buf.get(0..6) == Some(&want[..])
    };

    let checks = B1cChecks {
        fdstat_bank1: get(0) == 3 && get(1) == 0,
        fdstat_bank2_restore: get(3) == 3 && get(4) == 0x80,
        dup2_inval: get(5) == 0xE1 && get(6) == 1 && get(7) == 0,
        dup2_bank_restore: get(7) == 0,
        dup2set_col: deciding.col0 == 0x80,
        pool_init_cells: {
            let a = (get(14) as u16) | ((get(15) as u16) << 8);
            let r = (get(16) as u16) | ((get(17) as u16) << 8);
            let s = (get(18) as u16) << 8;
            a == pa && r == pr && s == (ps & 0xFF00)
        },
        pool_init_bank: get(19) == 0,
        sig_zro_row: deciding.annex.get(24..32) == Some(&[0u8; 8][..]),
        sig_tst_flags: get(20) == 0xC1,
        sig_dsp_actions: get(21) == 0 && get(22) == 1 && get(23) == 2,
        sigpend_result: get(24) == 1 && deciding.annex.get(52).copied() == Some(0),
        signal_model: signal_ok,
        sig_inh_copy: deciding.annex.get(9 * 8 + 2..9 * 8 + 4) == Some(&[0xA5, 0x5A][..]),
        pstat_model: pstat_ok,
        irq_window_ok: {
            let (b, d) = (&base.res, res);
            let same = (8..11).all(|i| d.get(i) == b.get(i))
                && (14..30).all(|i| d.get(i) == b.get(i))
                && d.get(4) == b.get(4);
            let irqs_ok = d.get(11).copied().unwrap_or(0) <= 1;
            same && irqs_ok && deciding.zp == base.zp
        },
        irq_bad_clear: get(13) == 0,
    };
    let order: [(&'static str, bool); 16] = [
        ("fdstat_bank1", checks.fdstat_bank1),
        ("fdstat_bank2_restore", checks.fdstat_bank2_restore),
        ("dup2_inval", checks.dup2_inval),
        ("dup2_bank_restore", checks.dup2_bank_restore),
        ("dup2set_col", checks.dup2set_col),
        ("pool_init_cells", checks.pool_init_cells),
        ("pool_init_bank", checks.pool_init_bank),
        ("sig_zro_row", checks.sig_zro_row),
        ("sig_tst_flags", checks.sig_tst_flags),
        ("sig_dsp_actions", checks.sig_dsp_actions),
        ("sigpend_result", checks.sigpend_result),
        ("signal_model", checks.signal_model),
        ("sig_inh_copy", checks.sig_inh_copy),
        ("pstat_model", checks.pstat_model),
        ("irq_window_ok", checks.irq_window_ok),
        ("irq_bad_clear", checks.irq_bad_clear),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("b1c:{n}"));
    let passed = if deciding.status.starts_with("HALT=") { sig.is_none() } else { false };
    Ok(B1cResult {
        cycles: deciding.cycles,
        checks,
        passed,
        failure_signature: if passed {
            None
        } else {
            sig.or_else(|| Some("b1c:driver_halt".into()))
        },
        status_line: deciding.status.clone(),
        res: res.clone(),
        annex: deciding.annex.clone(),
        pstat_buf: deciding.pstat_buf.clone(),
        irqs: get(30),
        inside: get(31) != 0,
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn b1c_artifact_map() -> BTreeMap<String, String> {
    match b1c_artifacts() {
        Ok(a) => [
            ("b1c_kernel".to_string(), a.kernel.display().to_string()),
            ("b1c_listing".to_string(), a.listing.display().to_string()),
            ("bank1_bin".to_string(), a.bank1_bin.display().to_string()),
            ("bank1_lbl".to_string(), a.bank1_lbl.display().to_string()),
            ("copyin_page".to_string(), a.copyin_page.display().to_string()),
            ("cc65_bin".to_string(), cc65_bin().map(|d| d.display().to_string()).unwrap_or_default()),
            ("a2emu65".to_string(), a2emu65_bin()),
        ]
        .into_iter()
        .collect(),
        Err(_) => BTreeMap::new(),
    }
}
