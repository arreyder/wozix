//! Scheduler/process/pipe slice (A2-1137, deepened by A2-1143, ROCK-P2b
//! `#10`): a pure-Rust state machine for `spawn`/`wait`/`wait_any`/
//! `pipe`/`dup`/`EAGAIN` non-blocking semantics, checked by an
//! independent oracle that re-derives every outcome from the same op
//! sequence (exit codes including wait-any reaping, pipe levels/FIFO,
//! EAGAIN on full/empty O_NONBLOCK ends, EOF after the last write
//! reference closes, EPIPE after the last read reference closes,
//! refcounted fd-table invariants, EBADF/ECHILD/EMFILE propagation).
//!
//! The model under test (`Model`) keeps fd kinds, per-pipe FIFOs and
//! read/write reference counts, and child slots. `mutate = true` enables
//! six deliberate scheduler bugs -- a full non-blocking write overwrites
//! the oldest byte instead of EAGAIN, a drained pipe after the writer
//! closed returns EAGAIN instead of EOF, `wait` returns `code + 1`, a
//! write with no readers is buffered instead of EPIPE, an empty
//! non-blocking read blocks instead of EAGAIN, and `dup` forgets the
//! reference count -- so the oracle fails deterministically and Ephyra
//! shrinks to a minimal op sequence.

use crate::case::{SchedCase, SchedOp};
use serde::{Deserialize, Serialize};

pub const EBADF: i32 = 9;
pub const ECHILD: i32 = 10;
pub const EAGAIN: i32 = 11;
pub const EMFILE: i32 = 24;
pub const EPIPE: i32 = 32;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SchedOutcome {
    /// Return value on success (read byte / 0 for EOF, Spawn/Wait code).
    pub value: i32,
    /// errno when `ok` is false.
    pub err: i32,
    pub ok: bool,
    /// A blocking op would have slept (full write / empty read).
    pub blocked: bool,
    /// Read drained a pipe whose last write end is closed.
    pub eof: bool,
}

impl SchedOutcome {
    fn ok(value: i32) -> Self {
        Self { value, err: 0, ok: true, blocked: false, eof: false }
    }
    fn err(err: i32) -> Self {
        Self { value: -1, err, ok: false, blocked: false, eof: false }
    }
    fn blocked() -> Self {
        Self { value: -1, err: 0, ok: false, blocked: true, eof: false }
    }
    fn eof() -> Self {
        Self { value: 0, err: 0, ok: true, blocked: false, eof: true }
    }
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct SchedChecks {
    pub exit_codes_ok: bool,
    pub eagain_ok: bool,
    pub eof_ok: bool,
    pub epipe_ok: bool,
    pub fd_ok: bool,
    pub conservation_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SchedResult {
    pub outcomes: Vec<SchedOutcome>,
    pub checks: SchedChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
}

#[derive(Clone, Copy, Debug)]
enum Fd {
    Closed,
    Read(usize),
    Write(usize),
}

struct Pipe {
    cap: u8,
    buf: Vec<u8>,
    /// Open fds referencing each end; EOF at `write_refs == 0`, EPIPE at
    /// `read_refs == 0`.
    read_refs: u8,
    write_refs: u8,
}

#[derive(Clone, Copy)]
struct Child {
    code: u8,
    waited: bool,
}

struct Model {
    fds: [Fd; 8],
    pipes: Vec<Pipe>,
    children: [Option<Child>; 4],
    bug: bool,
}

impl Model {
    fn new(bug: bool) -> Self {
        Self { fds: [Fd::Closed; 8], pipes: Vec::new(), children: [None; 4], bug }
    }

    fn alloc_pipe(&mut self, cap: u8) -> Result<usize, SchedOutcome> {
        let mut free = Vec::new();
        for fd in 3..8u8 {
            if matches!(self.fds[fd as usize], Fd::Closed) {
                free.push(fd);
            }
        }
        if free.len() < 2 {
            return Err(SchedOutcome::err(EMFILE));
        }
        let idx = self.pipes.len();
        self.pipes.push(Pipe { cap, buf: Vec::new(), read_refs: 1, write_refs: 1 });
        self.fds[free[0] as usize] = Fd::Read(idx);
        self.fds[free[1] as usize] = Fd::Write(idx);
        Ok(idx)
    }

    fn lowest_free_fd(&self) -> Option<u8> {
        (3..8u8).find(|fd| matches!(self.fds[*fd as usize], Fd::Closed))
    }

    fn reap(&mut self, slot: usize) -> Option<i32> {
        match self.children[slot] {
            Some(Child { code, waited: false }) => {
                self.children[slot] = Some(Child { code, waited: true });
                let v = if self.bug { (code as i32 + 1) & 0xFF } else { code as i32 };
                Some(v)
            }
            _ => None,
        }
    }

    fn apply(&mut self, op: &SchedOp) -> SchedOutcome {
        match *op {
            SchedOp::Spawn { child, code } => {
                if child > 3 {
                    return SchedOutcome::err(ECHILD);
                }
                self.children[child as usize] = Some(Child { code, waited: false });
                SchedOutcome::ok(0)
            }
            SchedOp::Wait { child } => {
                if child > 3 {
                    return SchedOutcome::err(ECHILD);
                }
                match self.reap(child as usize) {
                    Some(v) => SchedOutcome::ok(v),
                    None => SchedOutcome::err(ECHILD),
                }
            }
            SchedOp::WaitAny => {
                let slot = self.children.iter().position(
                    |c| matches!(c, Some(Child { waited: false, .. })));
                match slot.and_then(|s| self.reap(s)) {
                    Some(v) => SchedOutcome::ok(v),
                    None => SchedOutcome::err(ECHILD),
                }
            }
            SchedOp::Pipe { cap } => match self.alloc_pipe(cap) {
                Ok(_) => SchedOutcome::ok(0),
                Err(e) => e,
            },
            SchedOp::Dup { fd } => {
                if fd >= 8 {
                    return SchedOutcome::err(EBADF);
                }
                let kind = self.fds[fd as usize];
                if matches!(kind, Fd::Closed) {
                    return SchedOutcome::err(EBADF);
                }
                let new_fd = match self.lowest_free_fd() {
                    Some(fd) => fd,
                    None => return SchedOutcome::err(EMFILE),
                };
                self.fds[new_fd as usize] = kind;
                if !self.bug {
                    // Bug F: the duplicate is not counted, so the pipe can
                    // report EOF/EPIPE while this fd is still open.
                    match kind {
                        Fd::Read(i) => self.pipes[i].read_refs += 1,
                        Fd::Write(i) => self.pipes[i].write_refs += 1,
                        Fd::Closed => unreachable!(),
                    }
                }
                SchedOutcome::ok(new_fd as i32)
            }
            SchedOp::Write { fd, byte, nb } => {
                if fd >= 8 {
                    return SchedOutcome::err(EBADF);
                }
                let idx = match self.fds[fd as usize] {
                    Fd::Write(i) => i,
                    _ => return SchedOutcome::err(EBADF),
                };
                let p = &mut self.pipes[idx];
                if p.read_refs == 0 && !self.bug {
                    // Bug D: a write with no readers is buffered instead.
                    return SchedOutcome::err(EPIPE);
                }
                if p.buf.len() < p.cap as usize {
                    p.buf.push(byte);
                    SchedOutcome::ok(1)
                } else if nb {
                    if self.bug {
                        // Bug A: silently drop the oldest byte and take the new one.
                        p.buf.remove(0);
                        p.buf.push(byte);
                        SchedOutcome::ok(1)
                    } else {
                        SchedOutcome::err(EAGAIN)
                    }
                } else {
                    SchedOutcome::blocked()
                }
            }
            SchedOp::Read { fd, nb } => {
                if fd >= 8 {
                    return SchedOutcome::err(EBADF);
                }
                let idx = match self.fds[fd as usize] {
                    Fd::Read(i) => i,
                    _ => return SchedOutcome::err(EBADF),
                };
                let p = &mut self.pipes[idx];
                if !p.buf.is_empty() {
                    SchedOutcome::ok(p.buf.remove(0) as i32)
                } else if p.write_refs == 0 {
                    if self.bug {
                        // Bug B: EOF reported as EAGAIN.
                        SchedOutcome::err(EAGAIN)
                    } else {
                        SchedOutcome::eof()
                    }
                } else if nb {
                    if self.bug {
                        // Bug E: a non-blocking empty read blocks.
                        SchedOutcome::blocked()
                    } else {
                        SchedOutcome::err(EAGAIN)
                    }
                } else {
                    SchedOutcome::blocked()
                }
            }
            SchedOp::Close { fd } => {
                if fd >= 8 {
                    return SchedOutcome::err(EBADF);
                }
                match self.fds[fd as usize] {
                    Fd::Closed => SchedOutcome::err(EBADF),
                    Fd::Write(i) => {
                        let p = &mut self.pipes[i];
                        p.write_refs = p.write_refs.saturating_sub(1);
                        self.fds[fd as usize] = Fd::Closed;
                        SchedOutcome::ok(0)
                    }
                    Fd::Read(i) => {
                        let p = &mut self.pipes[i];
                        p.read_refs = p.read_refs.saturating_sub(1);
                        p.buf.clear();
                        self.fds[fd as usize] = Fd::Closed;
                        SchedOutcome::ok(0)
                    }
                }
            }
        }
    }
}

/// Independent oracle: same op sequence, re-derived outcomes from
/// counters + FIFO + refcounts (used only to validate the model under
/// test).
fn oracle(case: &SchedCase) -> Vec<SchedOutcome> {
    #[derive(Clone, Copy)]
    enum Ofd {
        Closed,
        Read(usize),
        Write(usize),
    }
    let mut fds = [Ofd::Closed; 8];
    let mut caps: Vec<u8> = Vec::new();
    let mut fifos: Vec<Vec<u8>> = Vec::new();
    let mut rrefs: Vec<u8> = Vec::new();
    let mut wrefs: Vec<u8> = Vec::new();
    let mut kids: [Option<u8>; 4] = [None; 4];
    let mut out = Vec::new();
    for op in &case.ops {
        out.push(match *op {
            SchedOp::Spawn { child, code } => {
                if child > 3 {
                    SchedOutcome::err(ECHILD)
                } else {
                    kids[child as usize] = Some(code);
                    SchedOutcome::ok(0)
                }
            }
            SchedOp::Wait { child } => {
                if child > 3 {
                    SchedOutcome::err(ECHILD)
                } else {
                    match kids[child as usize].take() {
                        Some(code) => SchedOutcome::ok(code as i32),
                        None => SchedOutcome::err(ECHILD),
                    }
                }
            }
            SchedOp::WaitAny => match kids.iter_mut().find(|k| k.is_some()) {
                Some(k) => SchedOutcome::ok(k.take().unwrap() as i32),
                None => SchedOutcome::err(ECHILD),
            },
            SchedOp::Pipe { cap } => {
                let free: Vec<u8> = (3..8).filter(|&f| matches!(fds[f as usize], Ofd::Closed)).collect();
                if free.len() < 2 {
                    SchedOutcome::err(EMFILE)
                } else {
                    let i = caps.len();
                    caps.push(cap);
                    fifos.push(Vec::new());
                    rrefs.push(1);
                    wrefs.push(1);
                    fds[free[0] as usize] = Ofd::Read(i);
                    fds[free[1] as usize] = Ofd::Write(i);
                    SchedOutcome::ok(0)
                }
            }
            SchedOp::Dup { fd } => match fds.get(fd as usize) {
                Some(Ofd::Read(i)) => {
                    let i = *i;
                    let free = (3..8u8).find(|f| matches!(fds[*f as usize], Ofd::Closed));
                    match free {
                        Some(n) => {
                            fds[n as usize] = Ofd::Read(i);
                            rrefs[i] += 1;
                            SchedOutcome::ok(n as i32)
                        }
                        None => SchedOutcome::err(EMFILE),
                    }
                }
                Some(Ofd::Write(i)) => {
                    let i = *i;
                    let free = (3..8u8).find(|f| matches!(fds[*f as usize], Ofd::Closed));
                    match free {
                        Some(n) => {
                            fds[n as usize] = Ofd::Write(i);
                            wrefs[i] += 1;
                            SchedOutcome::ok(n as i32)
                        }
                        None => SchedOutcome::err(EMFILE),
                    }
                }
                _ => SchedOutcome::err(EBADF),
            },
            SchedOp::Write { fd, byte, nb } => {
                match fds.get(fd as usize) {
                    Some(Ofd::Write(i)) => {
                        let i = *i;
                        if rrefs[i] == 0 {
                            SchedOutcome::err(EPIPE)
                        } else if fifos[i].len() < caps[i] as usize {
                            fifos[i].push(byte);
                            SchedOutcome::ok(1)
                        } else if nb {
                            SchedOutcome::err(EAGAIN)
                        } else {
                            SchedOutcome::blocked()
                        }
                    }
                    _ => SchedOutcome::err(EBADF),
                }
            }
            SchedOp::Read { fd, nb } => match fds.get(fd as usize) {
                Some(Ofd::Read(i)) => {
                    let i = *i;
                    if !fifos[i].is_empty() {
                        SchedOutcome::ok(fifos[i].remove(0) as i32)
                    } else if wrefs[i] == 0 {
                        SchedOutcome::eof()
                    } else if nb {
                        SchedOutcome::err(EAGAIN)
                    } else {
                        SchedOutcome::blocked()
                    }
                }
                _ => SchedOutcome::err(EBADF),
            },
            SchedOp::Close { fd } => match fds.get(fd as usize) {
                Some(Ofd::Write(i)) => {
                    wrefs[*i] = wrefs[*i].saturating_sub(1);
                    fds[fd as usize] = Ofd::Closed;
                    SchedOutcome::ok(0)
                }
                Some(Ofd::Read(i)) => {
                    rrefs[*i] = rrefs[*i].saturating_sub(1);
                    fifos[*i].clear();
                    fds[fd as usize] = Ofd::Closed;
                    SchedOutcome::ok(0)
                }
                _ => SchedOutcome::err(EBADF),
            },
        });
    }
    out
}

fn classify(o: &SchedOutcome) -> (bool, i32, bool) {
    (o.ok, o.err, o.blocked)
}

/// Run one generated op sequence; the oracle re-derives every outcome
/// and the checks are per-invariant so a mutation names one signature.
pub fn run_sched(case: &SchedCase, mutate: bool) -> Result<SchedResult, String> {
    if !case.in_support() {
        return Err("sched case out of support".into());
    }
    let mut m = Model::new(mutate);
    let got: Vec<SchedOutcome> = case.ops.iter().map(|op| m.apply(op)).collect();
    let want = oracle(case);

    let mut exit_codes_ok = true;
    let mut eagain_ok = true;
    let mut eof_ok = true;
    let mut epipe_ok = true;
    let mut fd_ok = true;
    let mut conservation_ok = true;
    for (op, (g, w)) in case.ops.iter().zip(got.iter().zip(want.iter())) {
        if classify(g) != classify(w) {
            match *op {
                SchedOp::Wait { .. } | SchedOp::WaitAny => exit_codes_ok = false,
                SchedOp::Read { .. } => {
                    if w.eof != g.eof {
                        eof_ok = false
                    } else if (w.err == EAGAIN) != (g.err == EAGAIN) {
                        eagain_ok = false
                    }
                }
                SchedOp::Write { .. } => {
                    if (w.err == EPIPE) != (g.err == EPIPE) {
                        epipe_ok = false
                    } else if (w.err == EAGAIN) != (g.err == EAGAIN) {
                        eagain_ok = false
                    }
                }
                _ => fd_ok = false,
            }
        }
        // Wait/wait-any values are part of the contract even when both
        // sides succeeded (the clean oracle returns the exact exit code).
        if matches!(op, SchedOp::Wait { .. } | SchedOp::WaitAny)
            && g.ok
            && w.ok
            && g.value != w.value
        {
            exit_codes_ok = false;
        }
        if g.ok && !g.blocked && !g.eof && (w.err != 0 || !w.ok) {
            fd_ok = false;
        }
        if (g.ok && g.value >= 0) != (w.ok && w.value >= 0) && !matches!(op, SchedOp::Spawn { .. } | SchedOp::Wait { .. } | SchedOp::WaitAny) {
            conservation_ok = false;
        }
        // Byte conservation for reads: the value must equal the FIFO head
        // the oracle produced (EAGAIN/blocked/eof excluded above).
        if matches!(op, SchedOp::Read { .. }) && g.ok && !g.eof && w.ok && !w.eof && g.value != w.value {
            conservation_ok = false;
        }
        if w.eof && !g.eof {
            eof_ok = false;
        }
    }

    let checks = SchedChecks { exit_codes_ok, eagain_ok, eof_ok, epipe_ok, fd_ok, conservation_ok };
    let sig = if !checks.exit_codes_ok {
        Some("sched:exit_code".to_string())
    } else if !checks.eof_ok {
        Some("sched:eof".to_string())
    } else if !checks.epipe_ok {
        Some("sched:epipe".to_string())
    } else if !checks.eagain_ok {
        Some("sched:eagain".to_string())
    } else if !checks.conservation_ok {
        Some("sched:conservation".to_string())
    } else if !checks.fd_ok {
        Some("sched:fd_state".to_string())
    } else {
        None
    };
    Ok(SchedResult { outcomes: got, checks, passed: sig.is_none(), failure_signature: sig })
}
