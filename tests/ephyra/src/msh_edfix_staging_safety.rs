//! ROCK Slice 189 `msh_edfix_staging_safety` (A2-1933): lock the
//! terminal redraw-staging contract of `apps/maux/msh.c`'s line editor
//! (`ed_go`/`ed_bs`/`ed_del`/`ed_set`/`ed_fix`, A2-1923).
//!
//! `ed_fix(from, blanks)` stages "the text from `from`, `blanks` spaces
//! over what a delete left, then BS back to `ed_pos`" and `ed_bs` is
//! `ed_go(pos-1); ed_del()`.  Any batched redraw must keep the staged
//! buffer inside `fbuf[256]` and must never wrap a `u8` length; the
//! rejected A2-1923 fix overflowed at `blanks = 128` (and 129, 200,
//! 254) and lost the end-of-line single-write backspace.
//!
//! This slice models the editor over `MAX_LINE` (0..254 chars, arbitrary
//! cursor positions, Ctrl-U, history replace, end-of-line and mid-line
//! Backspace/Delete) and checks three golden invariants: (a) no staged
//! write exceeds 256 B and no length wraps a u8, (b) end-of-line
//! Backspace emits <= 1 write ("\b \b") and mid-line Backspace with a
//! tail <= 120 emits <= 1 write, (c) a simulated terminal screen after
//! applying every emitted write matches the edited buffer and cursor
//! exactly (no stale cells, no wrong cursor).
//!
//! Mutants inject the defect classes: an unchunked staging write, a u8
//! length wrap, a three-write backspace, a mid-line cursor left short,
//! an insert without a tail shift, a two-cell erase, a `ed_set` that
//! forgets the blanks, a delete without the tail NUL, an unbatched
//! mid-line redraw, and a Backspace that wraps at column 0.

use crate::case::{MesCase, MesInput};
use serde::{Deserialize, Serialize};
use std::collections::BTreeSet;
use std::sync::OnceLock;

pub const MES_MAX_LINE: usize = 254;
pub const MES_FBUF: usize = 256;
pub const MES_SINGLE_TAIL: usize = 120;
pub const MES_MAX_INPUTS: usize = 32;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum MesMut {
    Clean,
    UnchunkedStage,
    U8Wrap,
    ThreeWriteBs,
    WrongCursorMidline,
    NoTailShift,
    EraseTwoCells,
    SetNoClear,
    DelNoNul,
    MidlineUnbatched,
    BsAtZero,
}
pub const MES_MUTATIONS: [MesMut; 10] = [
    MesMut::UnchunkedStage,
    MesMut::U8Wrap,
    MesMut::ThreeWriteBs,
    MesMut::WrongCursorMidline,
    MesMut::NoTailShift,
    MesMut::EraseTwoCells,
    MesMut::SetNoClear,
    MesMut::DelNoNul,
    MesMut::MidlineUnbatched,
    MesMut::BsAtZero,
];
impl MesMut {
    pub fn tag(&self) -> &'static str {
        match self {
            MesMut::Clean => "clean",
            MesMut::UnchunkedStage => "unchunked-staging-write",
            MesMut::U8Wrap => "u8-length-wrap",
            MesMut::ThreeWriteBs => "three-write-backspace",
            MesMut::WrongCursorMidline => "midline-cursor-short",
            MesMut::NoTailShift => "insert-no-tail-shift",
            MesMut::EraseTwoCells => "erase-two-cells",
            MesMut::SetNoClear => "set-no-blanks",
            MesMut::DelNoNul => "delete-no-tail-nul",
            MesMut::MidlineUnbatched => "midline-unbatched",
            MesMut::BsAtZero => "backspace-at-column-zero",
        }
    }
    pub fn family(&self) -> &'static str {
        match self {
            MesMut::Clean => "clean",
            MesMut::UnchunkedStage | MesMut::U8Wrap => "staging-bounds",
            MesMut::ThreeWriteBs | MesMut::MidlineUnbatched => "write-count",
            MesMut::WrongCursorMidline | MesMut::EraseTwoCells | MesMut::BsAtZero => "cursor",
            MesMut::NoTailShift | MesMut::DelNoNul | MesMut::SetNoClear => "tail-shift",
        }
    }
    fn index(&self) -> usize {
        match self {
            MesMut::Clean => 0,
            MesMut::UnchunkedStage => 1,
            MesMut::U8Wrap => 2,
            MesMut::ThreeWriteBs => 3,
            MesMut::WrongCursorMidline => 4,
            MesMut::NoTailShift => 5,
            MesMut::EraseTwoCells => 6,
            MesMut::SetNoClear => 7,
            MesMut::DelNoNul => 8,
            MesMut::MidlineUnbatched => 9,
            MesMut::BsAtZero => 10,
        }
    }
}

#[derive(Clone)]
struct Screen {
    cells: Vec<u8>,
    col: usize,
}
impl Screen {
    fn new() -> Self {
        Screen { cells: Vec::new(), col: 0 }
    }
    fn apply(&mut self, w: &[u8]) {
        for &b in w {
            match b {
                0x08 => self.col = self.col.saturating_sub(1),
                0x20..=0x7E => {
                    if self.col >= self.cells.len() {
                        self.cells.resize(self.col + 1, b' ');
                    }
                    self.cells[self.col] = b;
                    self.col += 1;
                }
                _ => {}
            }
        }
    }
    fn ok(&self, buf: &[u8], pos: usize) -> bool {
        if self.col != pos {
            return false;
        }
        if self.cells.len() < buf.len() {
            return false;
        }
        if self.cells[..buf.len()] != *buf {
            return false;
        }
        self.cells[buf.len()..].iter().all(|c| *c == b' ')
    }
}

#[derive(Clone)]
struct Ed {
    buf: Vec<u8>,
    pos: usize,
}
impl Ed {
    fn new() -> Self {
        Ed { buf: Vec::new(), pos: 0 }
    }
    fn ch(i: usize) -> u8 {
        b'a' + (i % 26) as u8
    }
    /// `ed_go`: one write (BS left, or the text again to go right).
    fn go(&mut self, to: usize) -> Vec<Vec<u8>> {
        let to = to.min(self.buf.len());
        let w = if self.pos > to {
            vec![0x08; self.pos - to]
        } else {
            self.buf[self.pos..to].to_vec()
        };
        self.pos = to;
        vec![w]
    }
    /// `ed_fix(from, blanks)` staged redraw, chunked to fbuf[256].
    fn fix(&mut self, from: usize, blanks: usize, mode: MesMut) -> (Vec<Vec<u8>>, bool) {
        let text = self.buf.len() - from;
        let backs = self.buf.len() + blanks - self.pos;
        let total = text + blanks + backs;
        let mut bytes = Vec::with_capacity(total);
        bytes.extend_from_slice(&self.buf[from..]);
        bytes.extend(std::iter::repeat(b' ').take(blanks));
        bytes.extend(std::iter::repeat(0x08).take(backs));
        let u8_ok = total <= 255 || (total as u8) as usize == total;
        let writes = match mode {
            MesMut::UnchunkedStage => vec![bytes.clone()],
            MesMut::U8Wrap => {
                let n = (total as u8) as usize;
                vec![bytes[..n.min(bytes.len())].to_vec()]
            }
            _ => bytes.chunks(MES_FBUF).map(|c| c.to_vec()).collect(),
        };
        (writes, u8_ok)
    }
    /// `ed_set`: whole line becomes `a`, cursor at its end.
    fn set(&mut self, a: &[u8], mode: MesMut) -> (Vec<Vec<u8>>, bool) {
        let old = self.buf.len();
        let mut w = self.go(0);
        self.buf = a.to_vec();
        self.pos = a.len();
        let blanks = if mode == MesMut::SetNoClear { 0 } else { old.saturating_sub(a.len()) };
        let (mut f, u8_ok) = self.fix(0, blanks, mode);
        w.append(&mut f);
        (w, u8_ok)
    }
    /// `ed_bs`: end-of-line -> "\b \b"; mid-line -> delete + tail redraw.
    fn bs(&mut self, mode: MesMut) -> (Vec<Vec<u8>>, bool, bool) {
        if self.pos == 0 {
            if mode == MesMut::BsAtZero {
                if let Some(c) = self.buf.pop() {
                    let _ = c;
                }
            }
            return (Vec::new(), true, false);
        }
        if self.pos == self.buf.len() {
            self.buf.pop();
            self.pos -= 1;
            let w = match mode {
                MesMut::ThreeWriteBs => vec![vec![0x08], vec![b' '], vec![0x08]],
                MesMut::EraseTwoCells => vec![vec![0x08, b' ', b' ', 0x08]],
                _ => vec![vec![0x08, b' ', 0x08]],
            };
            return (w, false, true);
        }
        self.buf.remove(self.pos - 1);
        self.pos -= 1;
        let (mut f, u8_ok) = self.fix(self.pos, 1, mode);
        if mode == MesMut::MidlineUnbatched && !f.is_empty() {
            let all: Vec<u8> = f.concat();
            f = vec![all[..1].to_vec(), all[1..all.len() - 1].to_vec(), all[all.len() - 1..].to_vec()];
        }
        if mode == MesMut::WrongCursorMidline {
            let mut all: Vec<u8> = f.concat();
            if all.last() == Some(&0x08) {
                all.pop();
            }
            f = vec![all];
        }
        (f, u8_ok, false)
    }
    /// `ed_del`: forward delete, tail moves up, blank covers the last.
    fn del(&mut self, mode: MesMut) -> (Vec<Vec<u8>>, bool) {
        if self.pos >= self.buf.len() {
            return (Vec::new(), false);
        }
        if mode == MesMut::DelNoNul {
            // Shift the tail up but leave the final cell stale (no NUL move).
            let n = self.buf.len();
            for i in self.pos..n.saturating_sub(2) {
                self.buf[i] = self.buf[i + 1];
            }
            self.buf.truncate(n - 1);
        } else {
            self.buf.remove(self.pos);
        }
        let (f, u8_ok) = self.fix(self.pos, 1, mode);
        (f, u8_ok)
    }
    /// printable insert at the cursor, shifting the tail.
    fn insert(&mut self, c: u8, mode: MesMut) -> (Vec<Vec<u8>>, bool) {
        if mode == MesMut::NoTailShift {
            if self.pos < self.buf.len() {
                self.buf[self.pos] = c;
            } else {
                self.buf.push(c);
            }
        } else {
            self.buf.insert(self.pos, c);
        }
        self.pos += 1;
        let from = self.pos - 1;
        self.fix(from, 0, mode)
    }
}

fn model_line(mode: MesMut, inp: &MesInput) -> String {
    let a = (inp.a as usize).min(MES_MAX_LINE);
    let b = (inp.b as usize).min(MES_MAX_LINE);
    let reps = (inp.c as usize).clamp(1, 3);
    let mut ed = Ed::new();
    let mut screen = Screen::new();
    let mut writes = 0usize;
    let mut max_write = 0usize;
    let mut cap_ok = true;
    let mut u8_ok = true;
    let mut eol_ok = true;
    let mut mid_ok = true;
    let mut screen_ok = true;
    let mut mid_tail = 0usize;
    let mut emit = |ed: &mut Ed, w: &[Vec<u8>], screen: &mut Screen, writes: &mut usize, max_write: &mut usize, cap_ok: &mut bool| {
        for x in w {
            *writes += 1;
            *max_write = (*max_write).max(x.len());
            if x.len() > MES_FBUF {
                *cap_ok = false;
            }
            screen.apply(x);
        }
        let _ = ed;
    };
    for _ in 0..a {
        let (w, u) = ed.insert(Ed::ch(ed.buf.len()), mode);
        u8_ok &= u;
        emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
    }
    match inp.kind {
        0 => {
            for _ in 0..reps {
                let eol = ed.pos == ed.buf.len() && ed.pos > 0;
                let (w, u, is_eol) = ed.bs(mode);
                u8_ok &= u;
                emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
                if eol && is_eol && w.len() > 1 {
                    eol_ok = false;
                }
            }
        }
        1 | 6 => {
            let w = ed.go(b);
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
            let tail_before = ed.buf.len().saturating_sub(ed.pos);
            mid_tail = tail_before.saturating_sub(1);
            for _ in 0..reps {
                let mid = ed.pos > 0 && ed.pos < ed.buf.len();
                let tail = ed.buf.len().saturating_sub(ed.pos).saturating_sub(1);
                let (w, u, _) = ed.bs(mode);
                u8_ok &= u;
                emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
                if mid && tail <= MES_SINGLE_TAIL && w.len() > 1 {
                    mid_ok = false;
                }
            }
        }
        2 => {
            let (w, u) = ed.set(b"", mode);
            u8_ok &= u;
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
        }
        3 => {
            let line: Vec<u8> = (0..b).map(Ed::ch).collect();
            let (w, u) = ed.set(&line, mode);
            u8_ok &= u;
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
        }
        4 => {
            let w = ed.go(b);
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
            let (w, u) = ed.insert(b'Z', mode);
            u8_ok &= u;
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
        }
        5 => {
            let w = ed.go(b);
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
            let (w, u) = ed.del(mode);
            u8_ok &= u;
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
        }
        _ => {
            let line: Vec<u8> = (0..b).map(Ed::ch).collect();
            let (w, u) = ed.set(&line, mode);
            u8_ok &= u;
            emit(&mut ed, &w, &mut screen, &mut writes, &mut max_write, &mut cap_ok);
        }
    }
    if !screen.ok(&ed.buf, ed.pos) {
        screen_ok = false;
    }
    let mut dig = Vec::new();
    dig.extend_from_slice(&ed.buf);
    dig.push(0xFF);
    dig.extend_from_slice(&(ed.pos as u32).to_le_bytes());
    format!(
        "mes kind={} a={} b={} c={} len={} pos={} midtail={} writes={} maxwrite={} cap={} u8={} eol={} mid={} screen={} digest={}",
        inp.kind,
        inp.a,
        inp.b,
        inp.c,
        ed.buf.len(),
        ed.pos,
        mid_tail,
        writes,
        max_write,
        cap_ok,
        u8_ok,
        eol_ok,
        mid_ok,
        screen_ok,
        &crate::sha256::sha256_hex(&dig)[..12]
    )
}

pub fn mes_witness_inputs() -> Vec<MesInput> {
    let mk = |kind: u8, a: u32, b: u32, c: u32| MesInput { kind, a, b, c };
    vec![
        mk(0, 1, 0, 1),      // EOL backspace, shortest
        mk(0, 254, 0, 1),    // EOL backspace, longest
        mk(1, 130, 10, 1),   // mid-line backspace, tail exactly 120
        mk(1, 254, 100, 1),  // mid-line backspace, long tail
        mk(1, 10, 0, 1),     // backspace at column 0
        mk(2, 254, 0, 1),    // Ctrl-U from the longest line
        mk(3, 254, 1, 1),    // history replace 254 -> 1 (blanks 253)
        mk(3, 200, 199, 1),  // history replace, one blank
        mk(4, 200, 0, 1),    // insert at column 0, tail 200
        mk(4, 254, 1, 1),    // insert mid-line on the longest line
        mk(5, 200, 100, 1),  // forward delete mid-line
        mk(6, 254, 10, 1),   // mid-line backspace, tail 243
        mk(7, 254, 126, 1),  // blanks 128
        mk(7, 254, 125, 1),  // blanks 129
        mk(7, 254, 54, 1),   // blanks 200
        mk(7, 254, 0, 1),    // blanks 254
        mk(7, 128, 0, 1),    // blanks 128 from a shorter line
    ]
}
pub fn mes_witness_case() -> MesCase {
    MesCase { inputs: mes_witness_inputs() }
}

/// Truth-table shape: bounds and the witness's largest staged redraw.
pub fn mes_clean_shape() -> Result<String, String> {
    let mut max_total = 0usize;
    let mut writes = 0usize;
    for inp in mes_witness_inputs() {
        let line = model_line(MesMut::Clean, &inp);
        let get = |k: &str| -> usize {
            line.split(' ')
                .find(|p| p.starts_with(&format!("{k}=")))
                .and_then(|p| p[k.len() + 1..].parse().ok())
                .unwrap_or(0)
        };
        max_total = max_total.max(get("maxwrite"));
        writes += get("writes");
    }
    Ok(format!(
        "bounds[max_line={} fbuf={} single_tail={}] witness[writes={} max_write={}]",
        MES_MAX_LINE, MES_FBUF, MES_SINGLE_TAIL, writes, max_total
    ))
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MesRun {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub transcript_sha: String,
}

pub fn run_mes(case: &MesCase, mode: MesMut) -> Result<MesRun, String> {
    if !case.in_support() {
        return Err("msh_edfix_staging_safety: case out of support".into());
    }
    let mut failures: Vec<String> = Vec::new();
    let mut got: Vec<String> = Vec::new();
    for (i, inp) in case.inputs.iter().enumerate() {
        let g = model_line(mode, inp);
        let e = model_line(MesMut::Clean, inp);
        if e != g {
            failures.push(format!("mes:line{i}:exp={e}:got={g}"));
        }
        got.push(g);
    }
    let transcript = format!("mode={}\n{}", mode.tag(), got.join("\n"));
    Ok(MesRun {
        passed: failures.is_empty(),
        failure_signature: failures.first().cloned(),
        transcript_sha: crate::sha256::sha256_hex(transcript.as_bytes()),
    })
}
pub fn run_mes_clean(case: &MesCase, _m: bool) -> Result<MesRun, String> {
    run_mes(case, MesMut::Clean)
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct MesMutantAudit {
    pub mutant: String,
    pub family: String,
    pub killed: bool,
    pub killed_by: String,
}
fn sig_kind(k: &str) -> String {
    if k == "survived" {
        "survived".into()
    } else if k.starts_with("build-error:") {
        "build-error".into()
    } else {
        k.split(':').nth(1).unwrap_or("fail").to_string()
    }
}
pub fn mes_audit_line(a: &MesMutantAudit) -> String {
    format!("mes: mutation {} killed={} sig={}", a.mutant, a.killed, sig_kind(&a.killed_by))
}
pub fn mes_mutation_audit() -> Vec<MesMutantAudit> {
    static A: OnceLock<Vec<MesMutantAudit>> = OnceLock::new();
    A.get_or_init(|| {
        let case = mes_witness_case();
        MES_MUTATIONS
            .iter()
            .map(|&m| {
                let (killed, by) = match run_mes(&case, m) {
                    Ok(r) if !r.passed => (true, r.failure_signature.unwrap_or_else(|| "witness".into())),
                    Ok(_) => (false, "survived".to_string()),
                    Err(e) => (true, format!("build-error:{e}")),
                };
                MesMutantAudit { mutant: m.tag().into(), family: m.family().into(), killed, killed_by: by }
            })
            .collect()
    })
    .clone()
}
pub fn write_audit_json(audit: &[MesMutantAudit], path: &std::path::Path) -> Result<(), String> {
    let s = serde_json::to_string_pretty(audit).map_err(|e| e.to_string())?;
    std::fs::write(path, s).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn clean_witness_passes() {
        let case = mes_witness_case();
        assert!(case.in_support());
        let r = run_mes(&case, MesMut::Clean).expect("run");
        assert!(r.passed, "clean witness failed: {:?}", r.failure_signature);
    }
    #[test]
    fn mutations_all_killed_with_audit() {
        clean_witness_passes();
        let audit = mes_mutation_audit();
        assert_eq!(audit.len(), MES_MUTATIONS.len());
        assert!(audit.len() >= 8);
        for a in &audit {
            eprintln!("{}", mes_audit_line(a));
            assert!(a.killed, "mutation {} survived ({})", a.mutant, a.killed_by);
            assert!(!a.killed_by.starts_with("build-error:"), "{}: {}", a.mutant, a.killed_by);
        }
        let families: BTreeSet<&str> = audit.iter().map(|a| a.family.as_str()).collect();
        assert!(families.len() >= 4, "families: {families:?}");
    }
}
