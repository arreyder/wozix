//! Scheduler/process/pipe slice (A2-1137, deepened by A2-1143 and
//! A2-1195, ROCK-P2b `#10`): a pure-Rust state machine for `spawn`/
//! `wait`/`wait_any`/`pipe`/`dup`/`dup2`/`EAGAIN`/`poll` semantics,
//! checked by an independent oracle that re-derives every outcome from
//! the same op sequence (exit codes including wait-any reaping, pipe
//! levels/FIFO, EAGAIN on full/empty O_NONBLOCK ends, EOF after the last
//! write reference closes, EPIPE after the last read reference closes,
//! `dup2`'s overwritten-target reference drop, poll readiness
//! (`POLLIN`/`POLLOUT`/`POLLERR`/`POLLHUP`), refcounted fd-table
//! invariants, EBADF/ECHILD/EMFILE propagation).
//!
//! The model under test (`Model`) keeps fd kinds, per-pipe FIFOs and
//! read/write reference counts, and child slots. `mutate = true` enables
//! nine deliberate scheduler bugs -- a full non-blocking write overwrites
//! the oldest byte instead of EAGAIN, a drained pipe after the writer
//! closed returns EAGAIN instead of EOF, `wait` returns `code + 1`, a
//! write with no readers is buffered instead of EPIPE, an empty
//! non-blocking read blocks instead of EAGAIN, `dup` forgets the
//! reference count, `dup2` leaks the overwritten target's reference,
//! `poll` reports bare `POLLIN`/`POLLOUT` readiness without the level or
//! hangup/error bits, and `close` leaks the closed fd's reference -- so
//! the oracle fails deterministically and Ephyra shrinks to a minimal op
//! sequence.

use crate::case::{SchedCase, SchedOp};
use serde::{Deserialize, Serialize};

pub const EBADF: i32 = 9;
pub const ECHILD: i32 = 10;
pub const EAGAIN: i32 = 11;
pub const EMFILE: i32 = 24;
pub const EPIPE: i32 = 32;

/// Poll readiness bits (A2-1195): data available, space available, the
/// write end has no readers, the read end has no writers.
pub const POLLIN: u8 = 0x01;
pub const POLLOUT: u8 = 0x04;
pub const POLLERR: u8 = 0x08;
pub const POLLHUP: u8 = 0x10;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SchedOutcome {
    /// Return value on success (read byte / 0 for EOF, Spawn/Wait code,
    /// dup2 target fd, poll mask).
    pub value: i32,
    /// errno when `ok` is false.
    pub err: i32,
    pub ok: bool,
    /// A blocking op would have slept (full write / empty read).
    pub blocked: bool,
    /// Read drained a pipe whose last write end is closed.
    pub eof: bool,
    /// Poll readiness mask (0 for every other op).
    pub mask: u8,
}

impl SchedOutcome {
    fn ok(value: i32) -> Self {
        Self { value, err: 0, ok: true, blocked: false, eof: false, mask: 0 }
    }
    fn err(err: i32) -> Self {
        Self { value: -1, err, ok: false, blocked: false, eof: false, mask: 0 }
    }
    fn blocked() -> Self {
        Self { value: -1, err: 0, ok: false, blocked: true, eof: false, mask: 0 }
    }
    fn eof() -> Self {
        Self { value: 0, err: 0, ok: true, blocked: false, eof: true, mask: 0 }
    }
    fn poll(mask: u8) -> Self {
        Self { value: mask as i32, err: 0, ok: true, blocked: false, eof: false, mask }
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
    /// A2-1195: every poll mask matched the oracle.
    pub poll_ok: bool,
    /// A2-1195: every dup2 return/errno matched.
    pub dup2_ok: bool,
    /// A2-1195: each pipe's read/write counters equal the open fds that
    /// reference it (catches leaked references that no later op observes).
    pub refcount_ok: bool,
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

    /// Drop one reference held by `fd` (a no-op when it is closed).
    fn drop_ref(&mut self, fd: usize) {
        match self.fds[fd] {
            Fd::Closed => {}
            Fd::Read(i) => self.pipes[i].read_refs = self.pipes[i].read_refs.saturating_sub(1),
            Fd::Write(i) => self.pipes[i].write_refs = self.pipes[i].write_refs.saturating_sub(1),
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
                    _ => {
                        if !self.bug {
                            // Bug J: the closed fd keeps its reference.
                            self.drop_ref(fd as usize);
                        }
                        self.fds[fd as usize] = Fd::Closed;
                        SchedOutcome::ok(0)
                    }
                }
            }
            SchedOp::Dup2 { from, to } => {
                if from >= 8 || to >= 8 {
                    return SchedOutcome::err(EBADF);
                }
                let kind = self.fds[from as usize];
                if matches!(kind, Fd::Closed) {
                    return SchedOutcome::err(EBADF);
                }
                if from == to {
                    return SchedOutcome::ok(to as i32);
                }
                if !self.bug {
                    // Bug G: the overwritten target's reference is leaked.
                    self.drop_ref(to as usize);
                }
                self.fds[to as usize] = kind;
                match kind {
                    Fd::Read(i) => self.pipes[i].read_refs += 1,
                    Fd::Write(i) => self.pipes[i].write_refs += 1,
                    Fd::Closed => unreachable!(),
                }
                SchedOutcome::ok(to as i32)
            }
            SchedOp::Poll { fd } => {
                if fd >= 8 {
                    return SchedOutcome::err(EBADF);
                }
                match self.fds[fd as usize] {
                    Fd::Closed => SchedOutcome::err(EBADF),
                    Fd::Read(i) => {
                        let p = &self.pipes[i];
                        let mut mask = 0u8;
                        if !p.buf.is_empty() {
                            mask |= POLLIN;
                        }
                        if p.write_refs == 0 {
                            mask |= POLLHUP;
                        }
                        if self.bug {
                            // Bug H: readiness ignores level/hangup state.
                            mask = POLLIN;
                        }
                        SchedOutcome::poll(mask)
                    }
                    Fd::Write(i) => {
                        let p = &self.pipes[i];
                        let mut mask = 0u8;
                        if p.buf.len() < p.cap as usize {
                            mask |= POLLOUT;
                        }
                        if p.read_refs == 0 {
                            mask |= POLLERR;
                        }
                        if self.bug {
                            mask = POLLOUT;
                        }
                        SchedOutcome::poll(mask)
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
            SchedOp::Dup2 { from, to } => {
                if from >= 8 || to >= 8 {
                    SchedOutcome::err(EBADF)
                } else {
                    match fds[from as usize] {
                        Ofd::Closed => SchedOutcome::err(EBADF),
                        _ if from == to => SchedOutcome::ok(to as i32),
                        Ofd::Read(i) => {
                            match fds[to as usize] {
                                Ofd::Read(j) => rrefs[j] = rrefs[j].saturating_sub(1),
                                Ofd::Write(j) => wrefs[j] = wrefs[j].saturating_sub(1),
                                Ofd::Closed => {}
                            }
                            fds[to as usize] = Ofd::Read(i);
                            rrefs[i] += 1;
                            SchedOutcome::ok(to as i32)
                        }
                        Ofd::Write(i) => {
                            match fds[to as usize] {
                                Ofd::Read(j) => rrefs[j] = rrefs[j].saturating_sub(1),
                                Ofd::Write(j) => wrefs[j] = wrefs[j].saturating_sub(1),
                                Ofd::Closed => {}
                            }
                            fds[to as usize] = Ofd::Write(i);
                            wrefs[i] += 1;
                            SchedOutcome::ok(to as i32)
                        }
                    }
                }
            }
            SchedOp::Poll { fd } => match fds.get(fd as usize) {
                Some(Ofd::Read(i)) => {
                    let i = *i;
                    let mut mask = 0u8;
                    if !fifos[i].is_empty() {
                        mask |= POLLIN;
                    }
                    if wrefs[i] == 0 {
                        mask |= POLLHUP;
                    }
                    SchedOutcome::poll(mask)
                }
                Some(Ofd::Write(i)) => {
                    let i = *i;
                    let mut mask = 0u8;
                    if fifos[i].len() < caps[i] as usize {
                        mask |= POLLOUT;
                    }
                    if rrefs[i] == 0 {
                        mask |= POLLERR;
                    }
                    SchedOutcome::poll(mask)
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
    let mut poll_ok = true;
    let mut dup2_ok = true;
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
                SchedOp::Poll { .. } => poll_ok = false,
                SchedOp::Dup2 { .. } => dup2_ok = false,
                _ => fd_ok = false,
            }
        }
        // Poll masks are part of the contract even when both sides
        // succeeded (the clean oracle reports the exact readiness bits).
        if matches!(op, SchedOp::Poll { .. }) && g.mask != w.mask {
            poll_ok = false;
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

    // Refcounted-endpoint invariant: every pipe's counters must equal
    // the number of open fds that still reference that end (A2-1195).
    let mut refcount_ok = true;
    for (i, p) in m.pipes.iter().enumerate() {
        let r = m.fds.iter().filter(|f| matches!(**f, Fd::Read(j) if j == i)).count() as u8;
        let w = m.fds.iter().filter(|f| matches!(**f, Fd::Write(j) if j == i)).count() as u8;
        if r != p.read_refs || w != p.write_refs {
            refcount_ok = false;
        }
    }

    let checks = SchedChecks {
        exit_codes_ok,
        eagain_ok,
        eof_ok,
        epipe_ok,
        fd_ok,
        conservation_ok,
        poll_ok,
        dup2_ok,
        refcount_ok,
    };
    let sig = if !checks.exit_codes_ok {
        Some("sched:exit_code".to_string())
    } else if !checks.eof_ok {
        Some("sched:eof".to_string())
    } else if !checks.epipe_ok {
        Some("sched:epipe".to_string())
    } else if !checks.eagain_ok {
        Some("sched:eagain".to_string())
    } else if !checks.poll_ok {
        Some("sched:poll".to_string())
    } else if !checks.dup2_ok {
        Some("sched:dup2".to_string())
    } else if !checks.refcount_ok {
        Some("sched:refcount".to_string())
    } else if !checks.conservation_ok {
        Some("sched:conservation".to_string())
    } else if !checks.fd_ok {
        Some("sched:fd_state".to_string())
    } else {
        None
    };
    Ok(SchedResult { outcomes: got, checks, passed: sig.is_none(), failure_signature: sig })
}
