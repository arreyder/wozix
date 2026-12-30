//! ROCK-P2 Slice 30 `fd_bitmap` (A2-1232): the A2-1198 P2.3 per-pid FD
//! bitmap (`K_FD_BMAP`) behind `PRC_FND_FR_FD`, run under `a2emu65` over
//! the real built `MAUXPLAY.SYSTEM` from `$A2_FD_TREE`, the current
//! worktree's own `build/direct`, or the read-only sibling `a2-1176`
//! (in that order). A fixed 65C02 interpreter
//! assembled with ca65 loads a randomized script of `PRC_FND_FR_FD`
//! (lowest free fd 3..7), `PRC_SET_FDOBJ` (open/close) and
//! `PRC_GET_FDOBJ`+`PRC_SET_FDOBJ` (dup2-style) operations, with planted
//! `K_FD_BMAP` and `FD_COLS` fixtures, and records every call's A, flags,
//! `K_RESULT`/`K_RESULT_ERR`, `P_FD`/`P_PID`/`P_TMP2` and the X/Y/ZP
//! sentinels. The Rust reference replays the same script bit for bit.
//!
//! Checks: `halt` (the run reached the halt label), `zp` (the per-op
//! ABI: P_TMP2 sentinel preserved across FND, X/Y as pinned, P_FD/P_PID),
//! `map` (the 49-byte K_FD_BMAP dump), `cells` (the 512-byte FD_COLS
//! aux-bank-0 dump), `find` (FND results incl. the ERR_INVAL tail),
//! `ret` (SET/DUP A/flags/get value) and `replay`.
//!
//! Named mutations patch the loaded kernel image in place: `NoSetBit`
//! (the set-path bitmap store becomes NOPs), `NoCellWrite` (the
//! FD_COLS+$100 store becomes NOPs), `FindStart4` (`lda #3` -> `lda #4`)
//! and `SetZeroRet` (the SET tail returns 0 instead of P_TMP2).

use crate::bank1::cc65_bin;
use crate::case::{FdCase, FdOp, FD_PIDS};
use crate::driver::{TempCase, a2emu65_bin, root, run_child};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::OnceLock;

pub const FD_ERR_INVAL: u8 = 0xE1;
pub const FD_SCRIPT: u16 = 0x0800;
pub const FD_RES: u16 = 0x0600;
pub const FD_HARNESS: u16 = 0x0300;
pub const FD_CELLS: usize = 512;
pub const FD_SENT_X: u8 = 0x7E;
pub const FD_SENT_Y: u8 = 0x3C;
pub const FD_SENT_TMP2: u8 = 0x5A;
pub const FD_REC: usize = 12;

/// The symbols the harness needs, resolved from the a2-1176 listing.
const FD_SYMBOLS: &[&str] = &[
    "PRC_FND_FR_FD",
    "PRC_SET_FDOBJ",
    "PRC_GET_FDOBJ",
    "PRC_FAIL_A",
    "K_CURPID",
    "K_FD_BMAP",
    "P_FD",
    "P_PID",
    "P_TMP2",
    "K_RESULT",
    "K_RESULT_ERR",
    "CPILC_SRC",
    "CPILC_SRC_END",
];

/// The tree supplying the fd_bitmap kernel artifacts: `$A2_FD_TREE`,
/// then this worktree's own `build/direct` (standalone CI checkouts),
/// then the read-only pinned sibling `a2-1176`.
pub fn fd_tree() -> Result<PathBuf, String> {
    if let Ok(p) = std::env::var("A2_FD_TREE") {
        let p = PathBuf::from(p);
        if p.exists() {
            return Ok(p);
        }
        return Err(format!("A2_FD_TREE={} does not exist", p.display()));
    }
    let r = root();
    if r.join("build/direct/maux/build/MAUXPLAY.SYSTEM").exists() {
        return Ok(r);
    }
    if let Some(parent) = r.parent() {
        let p = parent.join("a2-1176");
        if p.join("build/direct/maux/build/MAUXPLAY.SYSTEM").exists() {
            return Ok(p);
        }
    }
    Err(format!(
        "fd_bitmap kernel tree not found (checked {} and sibling a2-1176); set A2_FD_TREE",
        r.join("build/direct/maux/build/MAUXPLAY.SYSTEM").display()
    ))
}

pub struct FdArtifacts {
    pub kernel: PathBuf,
    pub listing: PathBuf,
    pub build: PathBuf,
    pub obj: PathBuf,
}

pub fn fd_artifacts() -> Result<FdArtifacts, String> {
    let tree = fd_tree()?;
    let build = tree.join("build/direct/maux/build");
    let a = FdArtifacts {
        kernel: build.join("MAUXPLAY.SYSTEM"),
        listing: build.join("MAUXPLAY.SYSTEM_Output.txt"),
        build: build.clone(),
        obj: tree.join("build/direct/obj"),
    };
    for (what, p) in [
        ("kernel", &a.kernel),
        ("listing", &a.listing),
        ("copyin.page", &a.obj.join("copyin.page")),
    ] {
        if !p.exists() {
            return Err(format!("a2-1176 {what} missing: {}", p.display()));
        }
    }
    Ok(a)
}

fn parse_symbol(line: &str) -> Option<(&str, u16)> {
    let t = line.trim();
    let (name, rest) = t.split_once(" = ")?;
    let name = name.trim();
    if name.is_empty()
        || name.len() > 40
        || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
    {
        return None;
    }
    let hex = rest.trim().strip_prefix('$')?;
    let v = u16::from_str_radix(hex.trim().trim_end_matches('}'), 16).ok()?;
    Some((name, v))
}

/// The Merlin `ds` data row form (address and label on the same row).
fn parse_ds_symbol(line: &str, name: &str) -> Option<u16> {
    if !line.contains(name) || !line.contains("ds") {
        return None;
    }
    let i = line.rfind("00/")?;
    let hex = line.get(i + 3..i + 7)?;
    u16::from_str_radix(hex, 16).ok()
}

pub fn fd_symbols(listing: &Path) -> Result<BTreeMap<String, u16>, String> {
    let text = std::fs::read_to_string(listing)
        .map_err(|e| format!("read {}: {e}", listing.display()))?;
    let mut map: BTreeMap<String, u16> = BTreeMap::new();
    for line in text.lines() {
        if let Some((name, v)) = parse_symbol(line) {
            if FD_SYMBOLS.contains(&name) {
                map.insert(name.to_string(), v);
            }
        }
    }
    if let Some(v) = parse_ds_symbol(
        text.lines().find(|l| l.contains("K_FD_BMAP")).unwrap_or(""),
        "K_FD_BMAP",
    ) {
        map.insert("K_FD_BMAP".to_string(), v);
    }
    for s in FD_SYMBOLS {
        if !map.contains_key(*s) {
            return Err(format!("symbol {s} not found in {}", listing.display()));
        }
    }
    Ok(map)
}

/// The fixed 65C02 interpreter: walks the script at `$0800` and records
/// 12 bytes per call at `$0600`.
const FD_PROGRAM: &str = r#"
        .setcpu "65C02"
        .export halt
        .export _start
        .code
_start:
        ldy #0
@cp1:   lda $0500,y
        sta $0100,y
        iny
        cpy #$60
        bne @cp1
        lda #$60
        sta PRC_FAIL_A+6
        stz SIDX
        stz RIDX
@loop:
        ldx SIDX
        lda SCRIPT,x
        sta OPC
        cmp #1
        bne @try2
        jmp @find
@try2:  cmp #2
        bne @try3
        jmp @set
@try3:  cmp #3
        bne @stop
        jmp @dup
@stop:  jmp @done
@find:
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta K_CURPID
        inc SIDX
        lda #$5A
        sta P_TMP2
        ldx #$7E
        ldy #$3C
        jsr PRC_FND_FR_FD
        sta RESA
        php
        pla
        sta RESP
        stx RESX
        sty RESY
        stz RESG
        jsr @record
        jmp @loop
@set:
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta P_FD
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta P_PID
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta P_TMP2
        inc SIDX
        ldx #$7E
        ldy #$3C
        jsr PRC_SET_FDOBJ
        sta RESA
        php
        pla
        sta RESP
        stx RESX
        sty RESY
        stz RESG
        jsr @record
        jmp @loop
@dup:
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta P_PID
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta P_FD
        inc SIDX
        ldx #$7E
        ldy #$3C
        jsr PRC_GET_FDOBJ
        sta RESG
        ldx SIDX
        lda SCRIPT,x
        sta P_PID
        inc SIDX
        ldx SIDX
        lda SCRIPT,x
        sta P_FD
        inc SIDX
        lda RESG
        sta P_TMP2
        ldx #$7E
        ldy #$3C
        jsr PRC_SET_FDOBJ
        sta RESA
        php
        pla
        sta RESP
        stx RESX
        sty RESY
        jsr @record
        jmp @loop
@record:
        ldy RIDX
        lda OPC
        sta RES,y
        iny
        lda RESA
        sta RES,y
        iny
        lda K_RESULT
        sta RES,y
        iny
        lda K_RESULT_ERR
        sta RES,y
        iny
        lda P_FD
        sta RES,y
        iny
        lda P_PID
        sta RES,y
        iny
        lda P_TMP2
        sta RES,y
        iny
        lda RESX
        sta RES,y
        iny
        lda RESY
        sta RES,y
        iny
        lda RESP
        sta RES,y
        iny
        lda RESG
        sta RES,y
        iny
        lda #0
        sta RES,y
        iny
        sty RIDX
        rts
@done:
halt:   jmp halt
"#;

fn harness_source(sym: &BTreeMap<String, u16>) -> String {
    let mut s = String::new();
    for name in FD_SYMBOLS {
        if let Some(v) = sym.get(*name) {
            s.push_str(&format!("{name} = ${v:04X}\n"));
        }
    }
    s.push_str("SCRIPT = $0800\nRES = $0600\nSIDX = $06F0\nRIDX = $06F1\nOPC = $06F2\n");
    s.push_str("RESA = $06F3\nRESX = $06F4\nRESY = $06F5\nRESP = $06F6\nRESG = $06F7\n");
    s.push_str(FD_PROGRAM);
    s
}

struct FdHarness {
    code: PathBuf,
    halt: u16,
}

fn build_harness() -> Result<FdHarness, String> {
    let arts = fd_artifacts()?;
    let sym = fd_symbols(&arts.listing)?;
    let cc = cc65_bin()?;
    static N: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
    let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-fd-harness-{}-{n}", std::process::id())));
    std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
    let src = dir.join("h.s");
    std::fs::write(&src, harness_source(&sym)).map_err(|e| format!("write h.s: {e}"))?;
    let cfg = dir.join("h.cfg");
    std::fs::write(
        &cfg,
        "MEMORY { M: start=$0300, size=$400, file=\"%O.code\"; }\nSEGMENTS { CODE: load=M, type=rw; }\n",
    )
    .map_err(|e| format!("write h.cfg: {e}"))?;
    let obj = dir.join("h.o");
    let st = Command::new(cc.join("ca65"))
        .args(["-g", "--cpu", "65C02", "-o"])
        .arg(&obj)
        .arg(&src)
        .output()
        .map_err(|e| format!("spawn ca65: {e}"))?;
    if !st.status.success() {
        return Err(format!("ca65 fd harness: {}", String::from_utf8_lossy(&st.stderr)));
    }
    let bin = dir.join("h.bin");
    let lbl = dir.join("h.lbl");
    let st = Command::new(cc.join("ld65"))
        .arg("-C")
        .arg(&cfg)
        .arg("-o")
        .arg(&bin)
        .arg("-Ln")
        .arg(&lbl)
        .arg(&obj)
        .output()
        .map_err(|e| format!("spawn ld65: {e}"))?;
    if !st.status.success() {
        return Err(format!("ld65 fd harness: {}", String::from_utf8_lossy(&st.stderr)));
    }
    let labels = std::fs::read_to_string(&lbl).map_err(|e| format!("read lbl: {e}"))?;
    let mut halt = None;
    for line in labels.lines() {
        let f: Vec<&str> = line.split_whitespace().collect();
        if f.len() >= 3 && f[0] == "al" && f[2] == ".halt" {
            halt = u16::from_str_radix(f[1], 16).ok();
        }
    }
    let code = dir.join("h.bin.code");
    if !code.exists() {
        return Err(format!("linker produced no {}", code.display()));
    }
    Ok(FdHarness { code, halt: halt.ok_or("no halt label")? })
}

fn harness() -> Result<&'static FdHarness, String> {
    static H: OnceLock<Result<FdHarness, String>> = OnceLock::new();
    H.get_or_init(build_harness).as_ref().map_err(|e| e.clone())
}

/// One mutation of the device under test (loaded kernel image patches).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum FdMut {
    Clean,
    /// The set-path bitmap store is NOPed: new fds never get their bit.
    NoSetBit,
    /// The FD_COLS+$100 cell store is NOPed: the bitmap and the cell
    /// disagree (the object is lost, the bit stays).
    NoCellWrite,
    /// PRC_FND_FR_FD starts its scan at 4 instead of 3.
    FindStart4,
    /// PRC_SET_FDOBJ returns 0/Z set instead of the stored value.
    SetZeroRet,
}

fn find_once(img: &[u8], sym: u16, window: usize, pat: &[u8], what: &str) -> Result<usize, String> {
    let base = (sym - 0x2000) as usize;
    if base + window > img.len() {
        return Err(format!("{what}: window past the image"));
    }
    let win = &img[base..base + window];
    let mut hits = Vec::new();
    if win.len() >= pat.len() {
        for i in 0..=win.len() - pat.len() {
            if &win[i..i + pat.len()] == pat {
                hits.push(base + i);
            }
        }
    }
    if hits.len() != 1 {
        return Err(format!("{what}: pattern {:02X?} has {} hits", pat, hits.len()));
    }
    Ok(hits[0])
}

fn kernel_image(mode: FdMut) -> Result<Vec<u8>, String> {
    let arts = fd_artifacts()?;
    let sym = fd_symbols(&arts.listing)?;
    let mut img = std::fs::read(&arts.kernel)
        .map_err(|e| format!("read {}: {e}", arts.kernel.display()))?;
    let set = sym["PRC_SET_FDOBJ"];
    let fnd = sym["PRC_FND_FR_FD"];
    match mode {
        FdMut::Clean => {}
        FdMut::NoSetBit => {
            // `ora K_FD_BMAP,x; sta K_FD_BMAP,x`, at the listing's address.
            let [lo, hi] = sym["K_FD_BMAP"].to_le_bytes();
            let o = find_once(&img, set, 0x60, &[0x1D, lo, hi, 0x9D, lo, hi], "NoSetBit")?;
            for b in &mut img[o + 3..o + 6] {
                *b = 0xEA;
            }
        }
        FdMut::NoCellWrite => {
            let o = find_once(&img, set, 0x60, &[0x9D, 0x00, 0xB5], "NoCellWrite")?;
            for b in &mut img[o..o + 3] {
                *b = 0xEA;
            }
        }
        FdMut::FindStart4 => {
            let o = find_once(&img, fnd, 0x40, &[0xA9, 0x03, 0x85, 0xDC], "FindStart4")?;
            img[o + 1] = 0x04;
        }
        FdMut::SetZeroRet => {
            let o = find_once(&img, set, 0x70, &[0xA5, 0xD7, 0xFA, 0x09, 0x00, 0x18, 0x60], "SetZeroRet")?;
            img[o] = 0xA9;
            img[o + 1] = 0x00;
        }
    }
    Ok(img)
}

fn kernel_copy(mode: FdMut) -> Result<PathBuf, String> {
    static K: [OnceLock<Result<PathBuf, String>>; 5] = [
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
        OnceLock::new(),
    ];
    let i = match mode {
        FdMut::Clean => 0,
        FdMut::NoSetBit => 1,
        FdMut::NoCellWrite => 2,
        FdMut::FindStart4 => 3,
        FdMut::SetZeroRet => 4,
    };
    K[i].get_or_init(|| {
        let img = kernel_image(mode)?;
        let tag = match mode {
            FdMut::Clean => "clean",
            FdMut::NoSetBit => "no-set-bit",
            FdMut::NoCellWrite => "no-cell-write",
            FdMut::FindStart4 => "find-start-4",
            FdMut::SetZeroRet => "set-zero-ret",
        };
        let dir = crate::tmp::track_path(std::env::temp_dir().join(format!("a2-ephyra-fd-{}", std::process::id())));
        std::fs::create_dir_all(&dir).map_err(|e| format!("mkdir {}: {e}", dir.display()))?;
        let p = dir.join(format!("kernel.{tag}"));
        std::fs::write(&p, &img).map_err(|e| format!("write kernel: {e}"))?;
        Ok(p)
    })
    .as_ref()
    .map(|p| p.clone())
    .map_err(|e| e.clone())
}

// ---- the reference specification ----

/// `FD_COL_INDEX`: the fd column index and page (carry) from the shipped
/// routine's `lsr a / ror a / ror a / ora P_PID`.
pub fn fd_index(fd: u8, pid: u8) -> (usize, usize) {
    let a1 = fd >> 1;
    let c0 = fd & 1;
    let a2 = ((c0 << 7) | (a1 >> 1)) & 0xFF;
    let c1 = a1 & 1;
    let a3 = ((c1 << 7) | (a2 >> 1)) & 0xFF;
    let c2 = a2 & 1;
    ((a3 | (pid & 0x7F)) as usize, c2 as usize)
}

fn flat(fd: u8, pid: u8) -> usize {
    let (idx, page) = fd_index(fd, pid);
    page * 256 + idx
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefOp {
    pub op: u8,
    pub a: u8,
    pub result: u8,
    pub result_err: u8,
    pub p_fd: u8,
    pub p_pid: u8,
    pub p_tmp2: u8,
    pub x: u8,
    pub y: u8,
    pub p: u8,
    pub get: u8,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RefOut {
    pub map: Vec<u8>,
    pub cells: Vec<u8>,
    pub ops: Vec<RefOp>,
}

/// Replay the script through the reference model. The bitmap and the
/// cells are the physical state; FND scans bits 3..7 of the acting pid's
/// byte and returns ERR_INVAL when they are all set.
pub fn ref_replay(case: &FdCase) -> RefOut {
    let mut map = case.init_map.clone();
    map.resize(FD_PIDS, 0);
    let mut cells = vec![0u8; FD_CELLS];
    for &(pid, fd, val) in &case.init_cells {
        cells[flat(fd, pid)] = val;
    }
    let mut result = 0u8;
    let mut result_err = 0u8;
    let mut ops = Vec::new();
    for op in &case.ops {
        let r = match *op {
            FdOp::Find { pid } => {
                let b = map[pid as usize];
                let mut p_fd = 3u8;
                let mut found = false;
                for fd in 3u8..8 {
                    if b & (1 << fd) == 0 {
                        p_fd = fd;
                        found = true;
                        break;
                    }
                    p_fd = fd + 1;
                }
                // The none tail runs PRC_FAIL_S -> PRC_FAIL_A ->
                // PRC_SEL_CRBNK: the caller reads K_RESULT (ERR_INVAL)
                // and K_RESULT_ERR, while the bank-select tail leaves
                // A = $01 and carries set. Pinned by the a2emu65 probe.
                let (a, c, z) = if found {
                    (p_fd, false, false)
                } else {
                    result = FD_ERR_INVAL;
                    result_err = 1;
                    (0x01, true, false)
                };
                RefOp {
                    op: 1,
                    a,
                    result,
                    result_err,
                    p_fd,
                    p_pid: pid,
                    p_tmp2: FD_SENT_TMP2,
                    x: pid,
                    y: FD_SENT_Y,
                    p: (c as u8) | ((z as u8) << 1),
                    get: 0,
                }
            }
            FdOp::Set { fd, pid, val } => {
                let y = set_ref(&mut map, &mut cells, fd, pid, val);
                RefOp {
                    op: 2,
                    a: val,
                    result,
                    result_err,
                    p_fd: fd,
                    p_pid: pid,
                    p_tmp2: val,
                    x: FD_SENT_X,
                    y,
                    p: ((val == 0) as u8) << 1,
                    get: 0,
                }
            }
            FdOp::Dup { dfd, dpid, sfd, spid } => {
                let val = cells[flat(sfd, spid)];
                let y = set_ref(&mut map, &mut cells, dfd, dpid, val);
                RefOp {
                    op: 3,
                    a: val,
                    result,
                    result_err,
                    p_fd: dfd,
                    p_pid: dpid,
                    p_tmp2: val,
                    x: FD_SENT_X,
                    y,
                    p: ((val == 0) as u8) << 1,
                    get: val,
                }
            }
        };
        ops.push(r);
    }
    RefOut { map, cells, ops }
}

fn set_ref(map: &mut [u8], cells: &mut [u8], fd: u8, pid: u8, val: u8) -> u8 {
    cells[flat(fd, pid)] = val;
    if fd < 8 {
        let bit = 1u8 << fd;
        if val != 0 {
            map[pid as usize] |= bit;
        } else {
            map[pid as usize] &= !bit;
        }
        val
    } else {
        FD_SENT_Y
    }
}

// ---- the emulator run ----

fn encode_script(case: &FdCase) -> Vec<u8> {
    let mut v = Vec::new();
    for op in &case.ops {
        match *op {
            FdOp::Find { pid } => v.extend_from_slice(&[1, pid]),
            FdOp::Set { fd, pid, val } => v.extend_from_slice(&[2, fd, pid, val]),
            FdOp::Dup { dfd, dpid, sfd, spid } => {
                // The interpreter reads the source pair first (GET), then
                // the destination pair (SET).
                v.extend_from_slice(&[3, spid, sfd, dpid, dfd])
            }
        }
    }
    v.push(0);
    v
}

const AUX_LEN: usize = 0x10200 - 0x800;
const FD_COLS: usize = 0xB400;

fn aux0_bytes(case: &FdCase) -> Vec<u8> {
    let mut a = vec![0u8; AUX_LEN];
    for &(pid, fd, val) in &case.init_cells {
        let (idx, page) = fd_index(fd, pid);
        a[FD_COLS - 0x800 + idx + 0x100 * page] = val;
    }
    a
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

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FdDut {
    pub records: Vec<u8>,
    pub map: Vec<u8>,
    pub cells: Vec<u8>,
    pub cycles: u64,
}

pub fn run_fd(case: &FdCase, mode: FdMut) -> Result<FdRun, String> {
    if !case.in_support() {
        return Err("fd_bitmap case out of support".into());
    }
    let h = harness()?;
    let arts = fd_artifacts()?;
    let kernel = kernel_copy(mode)?;
    let sym = fd_symbols(&arts.listing)?;
    let kmap = sym["K_FD_BMAP"];
    let tmp = TempCase::new("fd")?;
    let script = tmp.write("script.bin", &encode_script(case))?;
    let bmap = tmp.write("bmap.bin", &case.init_map)?;
    let aux = tmp.write("aux0.bin", &aux0_bytes(case))?;
    let kl = std::fs::read(&kernel).map_err(|e| format!("read kernel: {e}"))?;
    let src = sym["CPILC_SRC"] as usize - 0x2000;
    let end = sym["CPILC_SRC_END"] as usize - 0x2000;
    let page1 = tmp.write("page1.bin", &kl[src..end])?;
    let nres = (case.ops.len() * FD_REC).max(FD_REC);
    let lseg = arts.build.join("MAUXPLAY_LSEG");
    let lseg2 = arts.build.join("MAUXPLAY_LSEG2");
    let kseg = arts.build.join("MAUXPLAY_KSEG");
    let copyin = arts.obj.join("copyin.page");

    let mut run = || -> Result<(String, FdDut), String> {
        let mut cmd = Command::new(a2emu65_bin());
        cmd.arg("--lc-ram")
            .arg("--load")
            .arg(format!("main:0x2000:{}", kernel.display()))
            .arg("--load")
            .arg(format!("main:0x1300:{}", lseg.display()))
            .arg("--load")
            .arg(format!("lcb2:0xD000:{}", lseg2.display()))
            .arg("--load")
            .arg(format!("lcb2:0xD400:{}", kseg.display()))
            .arg("--load")
            .arg(format!("lchi:0xE000:{}", copyin.display()))
            .arg("--load")
            .arg(format!("main:0x0500:{}", page1.display()))
            .arg("--load")
            .arg(format!("main:0x{:04X}:{}", FD_HARNESS, h.code.display()))
            .arg("--load")
            .arg(format!("main:0x{:04X}:{}", FD_SCRIPT, script.display()))
            .arg("--load")
            .arg(format!("aux0:0x0800:{}", aux.display()))
            .arg("--load")
            .arg(format!("main:0x{kmap:04X}:{}", bmap.display()))
            .args(["--pc", "0x0300", "--halt-pc"])
            .arg(format!("0x{:04X}", h.halt))
            .args(["--max-cycles", "4000000", "--dump"])
            .arg(format!("main:0x{:04X}:{nres}", FD_RES))
            .arg("--dump")
            .arg(format!("main:0x{kmap:04X}:49"))
            .arg("--dump")
            .arg("aux0:0xB400:512");
        let out = run_child(&mut cmd, "fd_bitmap")?;
        let halt = out.lines().next().map(|l| l.starts_with("HALT=")).unwrap_or(false);
        if !halt {
            return Err(format!("fd_bitmap did not halt: {}", out.lines().last().unwrap_or("")));
        }
        let cycles = out
            .lines()
            .next()
            .and_then(|l| {
                l.split_whitespace()
                    .find_map(|t| t.strip_prefix("cycles=")?.parse::<u64>().ok())
            })
            .unwrap_or(0);
        let records = parse_dump(&out, &format!("main:${FD_RES:04X}")).ok_or("no records dump")?;
        let map = parse_dump(&out, &format!("main:${kmap:04X}")).ok_or("no map dump")?;
        let cells = parse_dump(&out, "aux0:$B400").ok_or("no cells dump")?;
        Ok((
            out,
            FdDut { records, map, cells, cycles },
        ))
    };
    let (out1, dut1) = run()?;
    let (out2, _dut2) = run()?;
    let replay = out1 == out2;
    let refs = ref_replay(case);
    let checks = compute_checks(case, &dut1, &refs, replay);
    let order: [(&str, bool); 7] = [
        ("halt", true),
        ("zp", checks.zp),
        ("map", checks.map),
        ("cells", checks.cells),
        ("find", checks.find),
        ("ret", checks.ret),
        ("replay", checks.replay),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("fd:{n}"));
    Ok(FdRun {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        ops: case.ops.len(),
        cycles: dut1.cycles,
        dut: dut1,
        refs,
    })
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct FdChecks {
    pub zp: bool,
    pub map: bool,
    pub cells: bool,
    pub find: bool,
    pub ret: bool,
    pub replay: bool,
}

#[derive(Clone, Debug, Serialize)]
pub struct FdRun {
    pub checks: FdChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub ops: usize,
    pub cycles: u64,
    #[serde(skip)]
    pub dut: FdDut,
    #[serde(skip)]
    pub refs: RefOut,
}

fn record_of(dut: &FdDut, i: usize) -> Option<&[u8]> {
    dut.records.get(i * FD_REC..(i + 1) * FD_REC)
}

fn compute_checks(case: &FdCase, dut: &FdDut, refs: &RefOut, replay: bool) -> FdChecks {
    let mut c = FdChecks { replay, ..Default::default() };
    if dut.records.len() != case.ops.len() * FD_REC {
        return c;
    }
    c.zp = true;
    c.find = true;
    c.ret = true;
    for (i, (op, r)) in case.ops.iter().zip(refs.ops.iter()).enumerate() {
        let rec = match record_of(dut, i) {
            Some(r) => r,
            None => {
                c.zp = false;
                c.find = false;
                c.ret = false;
                break;
            }
        };
        // The scratch ABI: the FND sentinel, the SET/DUP input chain and
        // the X/Y registers. A dup's input is its GET result, so its
        // containment is checked against the DUT's own chain here and
        // against the physical cell in the `cells` family.
        let (tmp2_ok, x_ok, y_ok) = match *op {
            FdOp::Find { pid } => (
                rec[6] == FD_SENT_TMP2,
                rec[7] == pid,
                rec[8] == FD_SENT_Y,
            ),
            FdOp::Set { fd, val, .. } => (
                rec[6] == val,
                rec[7] == FD_SENT_X,
                rec[8] == if fd < 8 { val } else { FD_SENT_Y },
            ),
            FdOp::Dup { dfd, .. } => (
                rec[6] == rec[10],
                rec[7] == FD_SENT_X,
                rec[8] == if dfd < 8 { rec[1] } else { FD_SENT_Y },
            ),
        };
        if !(tmp2_ok && x_ok && y_ok) {
            c.zp = false;
        }
        match *op {
            FdOp::Find { .. } => {
                if rec[1] != r.a
                    || rec[2] != r.result
                    || rec[3] != r.result_err
                    || rec[4] != r.p_fd
                    || rec[5] != r.p_pid
                    || (rec[9] & 1) != (r.p & 1)
                {
                    c.find = false;
                }
            }
            FdOp::Set { .. } | FdOp::Dup { .. } => {
                if rec[1] != r.a
                    || rec[4] != r.p_fd
                    || rec[5] != r.p_pid
                    || (rec[9] & 3) != (r.p & 3)
                    || rec[10] != r.get
                {
                    c.ret = false;
                }
            }
        }
    }
    c.map = dut.map.len() == FD_PIDS && dut.map == refs.map;
    c.cells = dut.cells.len() == FD_CELLS && dut.cells == refs.cells;
    c
}

/// A field-by-field mismatch report (test failures and evidence).
pub fn diff_report(case: &FdCase) -> Result<String, String> {
    let run = run_fd(case, FdMut::Clean)?;
    let mut rep = String::new();
    if run.dut.records.len() != case.ops.len() * FD_REC {
        rep.push_str(&format!(
            "records: {} bytes for {} ops\n",
            run.dut.records.len(),
            case.ops.len()
        ));
    }
    for (i, (op, r)) in case.ops.iter().zip(run.refs.ops.iter()).enumerate() {
        let rec = match record_of(&run.dut, i) {
            Some(rec) => rec,
            None => break,
        };
        if rec[6] != r.p_tmp2 || rec[7] != r.x || rec[8] != r.y || rec[4] != r.p_fd || rec[5] != r.p_pid {
            rep.push_str(&format!(
                "op[{i}] {op:?} zp: C tmp2={:02X} x={:02X} y={:02X} pfd={} ppid={}\n  ref tmp2={:02X} x={:02X} y={:02X} pfd={} ppid={}\n",
                rec[6], rec[7], rec[8], rec[4], rec[5],
                r.p_tmp2, r.x, r.y, r.p_fd, r.p_pid
            ));
        }
        if rec[1] != r.a || rec[2] != r.result || rec[3] != r.result_err || (rec[9] & 3) != (r.p & 3) || rec[10] != r.get {
            rep.push_str(&format!(
                "op[{i}] {op:?} ret: C a={:02X} res={:02X}/{}=P{:02X} get={:02X}\n  ref a={:02X} res={:02X}/{} P{:02X} get={:02X}\n",
                rec[1], rec[2], rec[3], rec[9], rec[10],
                r.a, r.result, r.result_err, r.p, r.get
            ));
        }
    }
    if run.dut.map != run.refs.map {
        let diff: Vec<(usize, u8, u8)> = run.dut.map.iter().zip(run.refs.map.iter()).enumerate()
            .filter(|(_, (a, b))| a != b).map(|(i, (a, b))| (i, *a, *b)).collect();
        rep.push_str(&format!("map diff (idx C ref): {diff:?}\n"));
    }
    if run.dut.cells != run.refs.cells {
        let diff: Vec<(usize, u8, u8)> = run.dut.cells.iter().zip(run.refs.cells.iter()).enumerate()
            .filter(|(_, (a, b))| a != b).map(|(i, (a, b))| (i, *a, *b)).take(24).collect();
        rep.push_str(&format!("cells diff (flat C ref): {diff:?}\n"));
    }
    if rep.is_empty() {
        rep.push_str("no differences\n");
    }
    Ok(rep)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the set-path bitmap store dropped).
pub fn run_fd_clean(case: &FdCase, mutate: bool) -> Result<FdRun, String> {
    run_fd(case, if mutate { FdMut::NoSetBit } else { FdMut::Clean })
}
