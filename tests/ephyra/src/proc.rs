//! Scheduler/process/FD slice driver (A2-1094, ROCK-P2b `#10`): generated
//! FD-table operation sequences executed against the production Bank-1
//! island routines (`PRC_FDSTAT`/`PRC_DUP2`/`PRC_DUP2_SET` via `B1_CALL`)
//! in the built a2-1085 kernel under `a2emu65`, checked against the Rust
//! reference model in `case::ProcCase::apply`.
//!
//! The stub is hand-assembled (like the COPYIN stub): per op it stores
//! parms through page-1 helpers at $01C0/$01D0 (RAMWRT-aux bracket —
//! stores are governed by RAMWRT, reads by RAMRD), selects the entry
//! LC bank, calls through `B1_CALL`, and captures RESULT/ERR/bank-bit
//! per op at $0800 (3 bytes/op). FD columns are compared as a final
//! aux0 $B400 dump at the interleaved offsets (pid 0).

use crate::bank1::{bank1_artifacts, bank1_symbols};
use crate::case::{OpKind, ProcCase};
use crate::driver::{TempCase, a2emu65_bin, run_child};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::process::Command;
use std::sync::OnceLock;

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct ProcChecks {
    /// Every Fdstat op matched model (result, err).
    pub fdstat_ok: bool,
    pub dup2_ok: bool,
    /// Every op left the entry LC bank selected ($C011 bit7 capture).
    pub bank_restore_ok: bool,
    /// Final FD columns equal the model.
    pub fd_cols_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct ProcResult {
    pub cycles: u64,
    pub checks: ProcChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub status_line: String,
    /// Per-op captured triples (result, err, bankbit).
    pub op_results: Vec<[u8; 3]>,
    /// Extracted final columns fd0..fd7.
    pub final_cols: [u8; 8],
}

struct Syms {
    b1_call: u16,
    b1_fdstat: u16,
    b1_dup2: u16,
    b1_dup2_set: u16,
    k_curbank: u16,
    k_curpid: u16,
    k_parmlo: u16,
    k_parmhi: u16,
    k_result: u16,
    k_result_err: u16,
    oft_type: u16,
    oft_refcnt: u16,
    p_fd: u16,
    p_obj: u16,
    cpilc_src: u16,
    cpilc_src_end: u16,
}

fn syms() -> Result<&'static Syms, String> {
    static CACHE: OnceLock<Result<Syms, String>> = OnceLock::new();
    CACHE
        .get_or_init(|| {
            let arts = bank1_artifacts()?;
            let m = bank1_symbols(&arts)?;
            Ok(Syms {
                b1_call: m.get("B1_CALL"),
                b1_fdstat: m.get("B1_FDSTAT"),
                b1_dup2: m.get("B1_DUP2"),
                b1_dup2_set: m.get("B1_DUP2_SET"),
                k_curbank: m.get("K_CURBANK"),
                k_curpid: m.get("K_CURPID"),
                k_parmlo: m.get("K_PARMLO"),
                k_parmhi: m.get("K_PARMHI"),
                k_result: m.get("K_RESULT"),
                k_result_err: m.get("K_RESULT_ERR"),
                oft_type: m.get("OFT_TYPE"),
                oft_refcnt: m.get("OFT_REFCNT"),
                p_fd: m.get("P_FD"),
                p_obj: m.get("P_OBJ"),
                cpilc_src: m.get("CPILC_SRC"),
                cpilc_src_end: m.get("CPILC_SRC_END"),
            })
        })
        .as_ref()
        .map_err(|e| e.clone())
}

fn lda_imm(v: u8) -> [u8; 2] {
    [0xA9, v]
}
fn lda_abs(a: u16) -> [u8; 3] {
    [0xAD, (a & 0xFF) as u8, (a >> 8) as u8]
}
fn sta_abs(a: u16) -> [u8; 3] {
    [0x8D, (a & 0xFF) as u8, (a >> 8) as u8]
}
fn sta_zp(a: u16) -> [u8; 2] {
    debug_assert!(a < 0x100);
    [0x85, a as u8]
}
fn jsr(a: u16) -> [u8; 3] {
    [0x20, (a & 0xFF) as u8, (a >> 8) as u8]
}
fn bit_abs(a: u16) -> [u8; 3] {
    [0x2C, (a & 0xFF) as u8, (a >> 8) as u8]
}

/// Page-1 parm-store helpers at $01C0 (parm0) / $01D0 (parm1):
/// RAMWRT aux bracket around the store to aux0:$0400 (A in, preserved).
fn helpers() -> Vec<u8> {
    let mut h = vec![0x8D, 0x05, 0xC0, 0x8D, 0x00, 0x04, 0x8D, 0x04, 0xC0, 0x60];
    h.resize(0x10, 0);
    h.extend([0x8D, 0x05, 0xC0, 0x8D, 0x01, 0x04, 0x8D, 0x04, 0xC0, 0x60]);
    h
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

/// Run one generated FD sequence. `mutate` patches a temp-dir copy of
/// the kernel: `B1_CALL`'s bank-2 restore `lda $C083` (AD 83 C0 at
/// B1_CALL+$36) becomes `lda $C08B`, so bank-2-entry calls never
/// restore bank 2. The built artifact is never modified.
pub fn run_proc(case: &ProcCase, mutate: bool) -> Result<ProcResult, String> {
    if !case.in_support() {
        return Err("proc case out of support".into());
    }
    let arts = bank1_artifacts()?;
    let s = syms()?;
    let kernel_bytes = std::fs::read(&arts.kernel)
        .map_err(|e| format!("read bank1 kernel: {e}"))?;
    let (lo, hi) = (
        (s.cpilc_src - 0x2000) as usize,
        (s.cpilc_src_end - 0x2000) as usize,
    );
    if hi > kernel_bytes.len() || lo >= hi {
        return Err("CPILC_SRC..END outside kernel image".into());
    }
    let page1 = kernel_bytes[lo..hi].to_vec();
    let page1_len = page1.len() as u8;

    // ---- hand-assembled stub at $0300 ----
    let mut stub: Vec<u8> = Vec::new();
    stub.extend([0x78, 0xD8]); // SEI CLD
    for sw in [0xC008u16, 0xC002, 0xC004, 0xC000] {
        stub.extend([0x9C, (sw & 0xFF) as u8, (sw >> 8) as u8]); // STZ abs
    }
    stub.extend([0xA2, 0xFF, 0x9A]); // LDX #$FF TXS
    // copy page1 template $0500 -> $0100
    stub.extend([0xA2, 0x00]); // LDX #0
    let cp_loop = 0x0300 + stub.len() as u16;
    stub.extend([0xBD, 0x00, 0x10]); // LDA $1000,x (page1 staging, clear of stub)
    stub.extend([0x9D, 0x00, 0x01]); // STA $0100,x
    stub.extend([0xE8]); // INX
    stub.extend([0xE0, page1_len]); // CPX #len
    let bne_at = stub.len();
    stub.extend([0xD0, 0x00]); // BNE cp (rel patched below)
    let rel = cp_loop as i32 - ((0x0300 + bne_at as u16 + 2) as i32);
    stub[bne_at + 1] = rel as u8;
    stub.extend([0x9C, (s.k_curbank & 0xFF) as u8, (s.k_curbank >> 8) as u8]); // STZ K_CURBANK
    stub.extend([0x9C, (s.k_curpid & 0xFF) as u8, (s.k_curpid >> 8) as u8]); // STZ K_CURPID
    stub.extend(lda_imm(0x00)); // LDA #<PARMS ($0400)
    stub.extend(sta_abs(s.k_parmlo));
    stub.extend(lda_imm(0x04)); // LDA #>PARMS
    stub.extend(sta_abs(s.k_parmhi));
    // OFT_TYPE[0..8] = main:$0900[0..8] (clear of the $0300 stub, which
    // reaches ~$0720 at 24 ops, and of RES at $0800)
    stub.extend([0xA2, 0x00]); // LDX #0
    let oft_loop = 0x0300 + stub.len() as u16;
    stub.extend([0xBD, 0x00, 0x09]); // LDA $0900,x
    stub.extend([0x9D, (s.oft_type & 0xFF) as u8, (s.oft_type >> 8) as u8]); // STA OFT_TYPE,x
    stub.extend([0xE8]); // INX
    stub.extend([0xE0, 0x08]); // CPX #8
    let bne2_at = stub.len();
    stub.extend([0xD0, 0x00]);
    let rel2 = oft_loop as i32 - ((0x0300 + bne2_at as u16 + 2) as i32);
    stub[bne2_at + 1] = rel2 as u8;
    // OFT_REFCNT[0..16] = main:$0908[0..16]. The driver computes each
    // slot's refcount from the planted FD columns (A2-1102): without
    // this plant the kernel image's zero refcounts make the first
    // dup2-overwrite of an fd referencing slot s free slot s
    // (PRC_DEC_OBJ $8762 -> $87D2 clears OFT_TYPE[s]), so a later
    // fdstat on another fd referencing s reads type 0.
    stub.extend([0xA2, 0x00]); // LDX #0
    let ref_loop = 0x0300 + stub.len() as u16;
    stub.extend([0xBD, 0x08, 0x09]); // LDA $0908,x
    stub.extend([0x9D, (s.oft_refcnt & 0xFF) as u8, (s.oft_refcnt >> 8) as u8]); // STA OFT_REFCNT,x
    stub.extend([0xE8]); // INX
    stub.extend([0xE0, 0x10]); // CPX #16
    let bne3_at = stub.len();
    stub.extend([0xD0, 0x00]);
    let rel3 = ref_loop as i32 - ((0x0300 + bne3_at as u16 + 2) as i32);
    stub[bne3_at + 1] = rel3 as u8;

    for (i, op) in case.ops.iter().enumerate() {
        let res_base = 0x0800u16 + (i as u16) * 3;
        match op.kind {
            OpKind::Fdstat => {
                stub.extend(lda_imm(op.a));
                stub.extend(jsr(0x01C0));
            }
            OpKind::Dup2 => {
                stub.extend(lda_imm(op.a));
                stub.extend(jsr(0x01C0));
                stub.extend(lda_imm(op.b));
                stub.extend(jsr(0x01D0));
            }
            OpKind::Dup2Set => {
                stub.extend(lda_imm(op.a));
                stub.extend(sta_zp(s.p_fd));
                stub.extend(lda_imm(op.b));
                stub.extend(sta_zp(s.p_obj));
            }
        }
        let bank_sw: u16 = if op.bank2 { 0xC083 } else { 0xC08B };
        stub.extend(bit_abs(bank_sw));
        stub.extend(bit_abs(bank_sw));
        stub.extend(jsr(s.b1_call));
        let target = match op.kind {
            OpKind::Fdstat => s.b1_fdstat,
            OpKind::Dup2 => s.b1_dup2,
            OpKind::Dup2Set => s.b1_dup2_set,
        };
        stub.extend([target as u8, (target >> 8) as u8]); // .word target
        stub.extend(lda_abs(s.k_result));
        stub.extend(sta_abs(res_base));
        stub.extend(lda_abs(s.k_result_err));
        stub.extend(sta_abs(res_base + 1));
        stub.extend(lda_abs(0xC011));
        stub.extend([0x29, 0x80]); // AND #$80
        stub.extend(sta_abs(res_base + 2));
    }
    let halt_addr = 0x0300 + stub.len() as u16;
    stub.extend([0x4C, (halt_addr & 0xFF) as u8, (halt_addr >> 8) as u8]); // JMP self

    let tmp = TempCase::new("proc")?;
    let kernel_path: PathBuf = if mutate {
        let mut k = kernel_bytes.clone();
        let off = (s.b1_call - 0x2000) as usize + 0x36;
        if k.get(off..off + 3) != Some(&[0xAD, 0x83, 0xC0]) {
            return Err(format!("mutation site mismatch at B1_CALL+$36: {:?}", k.get(off..off + 3)));
        }
        k[off + 1] = 0x8B;
        tmp.write("kernel-mut", &k)?
    } else {
        arts.kernel.clone()
    };
    let f_stub = tmp.write("stub", &stub)?;
    let f_page1 = tmp.write("page1", &page1)?;
    let f_helper = tmp.write("helper", &helpers())?;
    let mut cols_file = vec![0u8; 512];
    for fd in 0..8u8 {
        cols_file[ProcCase::col_offset(fd)] = case.initial_cols[fd as usize];
    }
    let f_cols = tmp.write("fdcols", &cols_file)?;
    let f_parms = tmp.write("parms", &[0u8, 0])?;
    let f_oft = tmp.write("ofttypes", &case.oft_types)?;
    // Consistent OFT_REFCNT plant (A2-1102): slot s (<$80) refcount =
    // number of planted FD columns referencing s; device bytes
    // (>= $80) are not refcounted by the kernel.
    let mut refcnts = [0u8; 16];
    for &col in &case.initial_cols {
        if col < 0x80 {
            refcnts[(col as usize) & 0x0F] = refcnts[(col as usize) & 0x0F].saturating_add(1);
        }
    }
    let f_refcnt = tmp.write("oftrefcnts", &refcnts)?;
    let f_zp = tmp.write("zp", &(0xD0u8..=0xFF).collect::<Vec<u8>>())?;
    let res_len = (case.ops.len() * 3).max(1);
    let mut cmd = Command::new(a2emu65_bin());
    cmd.args([
        "--lc-ram",
        "--load", &format!("main:0x2000:{}", kernel_path.display()),
        "--load", &format!("main:0x1300:{}", arts.lseg.display()),
        "--load", &format!("lcb2:0xD000:{}", arts.lseg2.display()),
        "--load", &format!("lcb2:0xD400:{}", arts.kseg.display()),
        "--load", &format!("lcb1:0xD000:{}", arts.bank1_bin.display()),
        "--load", &format!("lchi:0xE000:{}", arts.copyin_page.display()),
        "--load", &format!("main:0x1000:{}", f_page1.display()),
        "--load", &format!("main:0x0300:{}", f_stub.display()),
        "--load", &format!("main:0x01C0:{}", f_helper.display()),
        "--load", &format!("main:0x0900:{}", f_oft.display()),
        "--load", &format!("main:0x0908:{}", f_refcnt.display()),
        "--load", &format!("main:0x00D0:{}", f_zp.display()),
        "--load", &format!("aux0:0x0400:{}", f_parms.display()),
        "--load", &format!("aux0:0xB400:{}", f_cols.display()),
        "--pc", "0x0300",
        "--halt-pc", &format!("0x{halt_addr:04X}"),
        "--max-cycles", "2000000",
        "--dump", &format!("main:0x0800:{res_len}"),
        "--dump", "aux0:0xB400:512",
    ]);
    if std::env::var_os("A2E_TRACE").is_some() {
        cmd.arg("--trace");
    }
    let out = run_child(&mut cmd, "proc")?;
    let status = out.lines().next().unwrap_or("").to_string();
    let res_bytes = parse_dump(&out, "main:$0800").unwrap_or_default();
    let cols_dump = parse_dump(&out, "aux0:$B400").ok_or("no fd cols dump")?;
    let cycles: u64 = status
        .split_whitespace()
        .find_map(|t| t.strip_prefix("cycles="))
        .and_then(|x| x.parse().ok())
        .unwrap_or(0);
    let mut final_cols = [0u8; 8];
    for fd in 0..8u8 {
        final_cols[fd as usize] = cols_dump
            .get(ProcCase::col_offset(fd))
            .copied()
            .unwrap_or(0xFF);
    }
    let op_results: Vec<[u8; 3]> = case
        .ops
        .iter()
        .enumerate()
        .map(|(i, _)| {
            [
                res_bytes.get(i * 3).copied().unwrap_or(0xFF),
                res_bytes.get(i * 3 + 1).copied().unwrap_or(0xFF),
                res_bytes.get(i * 3 + 2).copied().unwrap_or(0xFF),
            ]
        })
        .collect();

    // Reference model replay.
    let mut model = case.clone();
    let mut fdstat_ok = true;
    let mut dup2_ok = true;
    let mut bank_restore_ok = true;
    let mut sig: Option<String> = None;
    for (i, op) in case.ops.iter().enumerate() {
        let want_bank = if op.bank2 { 0x80 } else { 0x00 };
        let got = op_results[i];
        if got[2] != want_bank {
            bank_restore_ok = false;
            if sig.is_none() {
                sig = Some("proc:bank_restore".into());
            }
        }
        if let Some((wr, we)) = model.apply(op) {
            let ok = got[0] == wr && got[1] == we;
            match op.kind {
                OpKind::Fdstat => {
                    fdstat_ok &= ok;
                    if !ok && sig.is_none() {
                        sig = Some(if got[0] != wr { "proc:fdstat_result".into() } else { "proc:fdstat_err".into() });
                    }
                }
                OpKind::Dup2 => {
                    dup2_ok &= ok;
                    if !ok && sig.is_none() {
                        sig = Some(if got[0] != wr { "proc:dup2_result".into() } else { "proc:dup2_err".into() });
                    }
                }
                OpKind::Dup2Set => {}
            }
        }
    }
    let fd_cols_ok = final_cols == model.initial_cols;
    if !fd_cols_ok && sig.is_none() {
        sig = Some("proc:fd_cols".into());
    }
    let halted = status.starts_with("HALT=");
    let passed = halted && sig.is_none();
    // Reorder signature precedence: bank_restore is checked per-op in
    // sequence above; keep first-in-time signature as recorded.
    Ok(ProcResult {
        cycles,
        checks: ProcChecks { fdstat_ok, dup2_ok, bank_restore_ok, fd_cols_ok },
        passed,
        failure_signature: if passed { None } else { sig.or_else(|| Some("proc:driver_halt".into())) },
        status_line: status,
        op_results,
        final_cols,
    })
}

/// Artifact paths actually used (for the JSON record).
pub fn proc_artifact_map() -> BTreeMap<String, String> {
    match bank1_artifacts() {
        Ok(a) => [
            ("bank1_kernel".to_string(), a.kernel.display().to_string()),
            ("bank1_bin".to_string(), a.bank1_bin.display().to_string()),
            ("a2emu65".to_string(), a2emu65_bin()),
        ]
        .into_iter()
        .collect(),
        Err(_) => BTreeMap::new(),
    }
}
