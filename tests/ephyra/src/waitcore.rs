//! ROCK-P2 Slice 27 `waitcore_childcount` (A2-1216): the A2-1184 (P2.3)
//! `K_PAR_NCHILD` saturating child-count and `PRC_WAIT_CORE` fast path,
//! as a pure-Rust process table driven by randomized lifecycle
//! sequences (spawn, exit/zombie, reap, adopt/reparent-to-init, PID
//! reuse, stale-cell plants, waits) and checked against an independent
//! full-PCB-scan reference.
//!
//! The model under test (`WccModel`) mirrors the patched kernel:
//! `PPCB_WR_PAR` increments the new parent's `K_PAR_NCHILD` cell with a
//! saturating bound (`PCB_COUNT`, 48 -- the patch's `cmp #PCB_COUNT /
//! bcs`, so a planted `$FF` cell is sticky and never wraps), and
//! `PRC_WAIT_CORE` short-circuits to `ECHILD` when the cell is zero and
//! otherwise scans and recounts the cell exactly at the end. The oracle
//! (`RefTable`) re-derives every wait from the full scan alone, plus the
//! true child count after every operation.
//!
//! Checks: `saturate` (increments never decrease and never raise a cell
//! at or above the bound), `fastpath` (the count-zero outcome equals the
//! full-scan outcome for every wait; no false `ECHILD`), `recount`
//! (after a scan the cell equals the exact child count) and `never_low`
//! (between waits the cell is never below the true child count, the
//! invariant the fast path rests on).
//!
//! Named mutations: `NoSaturate` (wrapping increment), `NoInc` (spawn
//! forgets the parent write), `NoRecount` (the scan's exact recount is
//! dropped) and `AdoptNoInc` (reparenting forgets the new parent's
//! increment).

use crate::case::{WCC_PIDS, WCC_SAT, WccCase, WccOp};
use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum WccOutcome {
    /// `PRC_WAIT_CORE` returned ERR_CHILD without finding a child.
    Echild,
    /// The scan ran and found `exact` children (the call blocks / reaps).
    Scanned { exact: u8 },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum PcbState {
    Free,
    Live,
    Zombie,
}

/// One mutation of the model.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum WccMut {
    Clean,
    /// The parent write increments without the `PCB_COUNT` bound:
    /// a cell at the bound (or `$FF`) wraps.
    NoSaturate,
    /// The parent write forgets the increment entirely.
    NoInc,
    /// The scan no longer stores the exact recount.
    NoRecount,
    /// Reparenting moves the child but forgets the new parent's
    /// increment.
    AdoptNoInc,
}

struct WccModel {
    state: [PcbState; WCC_PIDS as usize],
    parent: [Option<u8>; WCC_PIDS as usize],
    nchild: [u8; WCC_PIDS as usize],
    mode: WccMut,
    incs: usize,
    scans: usize,
}

impl WccModel {
    fn new(mode: WccMut) -> Self {
        Self {
            state: [PcbState::Free; WCC_PIDS as usize],
            parent: [None; WCC_PIDS as usize],
            nchild: [0; WCC_PIDS as usize],
            mode,
            incs: 0,
            scans: 0,
        }
    }

    fn true_children(&self, pid: u8) -> u8 {
        (0..WCC_PIDS)
            .filter(|c| self.parent[*c as usize] == Some(pid) && self.state[*c as usize] != PcbState::Free)
            .count() as u8
    }

    /// `PPCB_WR_PAR`: the new parent's count write.
    fn inc(&mut self, parent: u8) {
        self.incs += 1;
        let cell = &mut self.nchild[parent as usize];
        match self.mode {
            WccMut::NoSaturate => *cell = cell.wrapping_add(1),
            WccMut::NoInc => {}
            _ => {
                if *cell < WCC_SAT {
                    *cell += 1;
                }
            }
        }
    }

    fn apply(&mut self, op: &WccOp) -> Option<WccOutcome> {
        match *op {
            WccOp::Spawn { child, parent } => {
                if child != parent
                    && self.state[child as usize] == PcbState::Free
                    && parent < WCC_PIDS
                {
                    self.state[child as usize] = PcbState::Live;
                    self.parent[child as usize] = Some(parent);
                    self.inc(parent);
                }
                None
            }
            WccOp::Exit { pid } => {
                if self.state[pid as usize] == PcbState::Live {
                    self.state[pid as usize] = PcbState::Zombie;
                }
                None
            }
            WccOp::Reap { pid } => {
                if self.state[pid as usize] == PcbState::Zombie && self.parent[pid as usize].is_some() {
                    // The slot frees; the count is deliberately NOT
                    // decremented (stale-high until the next recount).
                    self.state[pid as usize] = PcbState::Free;
                    self.parent[pid as usize] = None;
                }
                None
            }
            WccOp::Adopt => {
                // PRC_ADOPT: children of a zombie parent move to init
                // (pid 1); init itself adopts nothing.
                let mut moves: Vec<u8> = Vec::new();
                for pid in 0..WCC_PIDS {
                    if pid == 1 || self.state[pid as usize] != PcbState::Zombie {
                        continue;
                    }
                    for c in 0..WCC_PIDS {
                        if self.parent[c as usize] == Some(pid) {
                            moves.push(c);
                        }
                    }
                }
                for c in moves {
                    self.parent[c as usize] = Some(1);
                    if self.mode == WccMut::AdoptNoInc {
                        // the reparent write is missing its increment
                    } else {
                        self.inc(1);
                    }
                }
                None
            }
            WccOp::Plant { pid, count } => {
                self.nchild[pid as usize] = count;
                None
            }
            WccOp::Wait { pid } => {
                let fast = self.nchild[pid as usize] == 0;
                if fast {
                    return Some(WccOutcome::Echild);
                }
                self.scans += 1;
                let exact = self.true_children(pid);
                if self.mode != WccMut::NoRecount {
                    self.nchild[pid as usize] = exact;
                }
                Some(if exact == 0 {
                    WccOutcome::Echild
                } else {
                    WccOutcome::Scanned { exact }
                })
            }
        }
    }
}

/// The independent reference: the pre-patch `PRC_WAIT_CORE`, a full scan
/// every call, and the true child count after every operation.
struct RefTable {
    state: [PcbState; WCC_PIDS as usize],
    parent: [Option<u8>; WCC_PIDS as usize],
}

impl RefTable {
    fn new() -> Self {
        Self { state: [PcbState::Free; WCC_PIDS as usize], parent: [None; WCC_PIDS as usize] }
    }

    fn true_children(&self, pid: u8) -> u8 {
        (0..WCC_PIDS)
            .filter(|c| self.parent[*c as usize] == Some(pid) && self.state[*c as usize] != PcbState::Free)
            .count() as u8
    }

    fn apply(&mut self, op: &WccOp) -> Option<WccOutcome> {
        match *op {
            WccOp::Spawn { child, parent } => {
                if child != parent
                    && self.state[child as usize] == PcbState::Free
                    && parent < WCC_PIDS
                {
                    self.state[child as usize] = PcbState::Live;
                    self.parent[child as usize] = Some(parent);
                }
                None
            }
            WccOp::Exit { pid } => {
                if self.state[pid as usize] == PcbState::Live {
                    self.state[pid as usize] = PcbState::Zombie;
                }
                None
            }
            WccOp::Reap { pid } => {
                if self.state[pid as usize] == PcbState::Zombie && self.parent[pid as usize].is_some() {
                    self.state[pid as usize] = PcbState::Free;
                    self.parent[pid as usize] = None;
                }
                None
            }
            WccOp::Adopt => {
                let mut moves: Vec<u8> = Vec::new();
                for pid in 0..WCC_PIDS {
                    if pid == 1 || self.state[pid as usize] != PcbState::Zombie {
                        continue;
                    }
                    for c in 0..WCC_PIDS {
                        if self.parent[c as usize] == Some(pid) {
                            moves.push(c);
                        }
                    }
                }
                for c in moves {
                    self.parent[c as usize] = Some(1);
                }
                None
            }
            WccOp::Plant { .. } => None,
            WccOp::Wait { pid } => {
                let exact = self.true_children(pid);
                Some(if exact == 0 {
                    WccOutcome::Echild
                } else {
                    WccOutcome::Scanned { exact }
                })
            }
        }
    }
}

#[derive(Clone, Debug, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct WccChecks {
    pub saturate_ok: bool,
    pub fastpath_ok: bool,
    pub recount_ok: bool,
    pub never_low_ok: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct WccResult {
    pub checks: WccChecks,
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub waits: usize,
    pub scans: usize,
    pub incs: usize,
}

fn run_once(case: &WccCase, mode: WccMut) -> WccResult {
    let mut m = WccModel::new(mode);
    let mut r = RefTable::new();
    let mut saturate_ok = true;
    let mut fastpath_ok = true;
    let mut recount_ok = true;
    let mut never_low_ok = true;
    let mut waits = 0usize;
    let mut scans = 0usize;
    for op in &case.ops {
        let before = m.nchild;
        let incs_before = m.incs;
        let scans_before = m.scans;
        let got = m.apply(op);
        let want = r.apply(op);
        // Saturating increments only: no wrap, no raise at/above the bound.
        if m.incs > incs_before {
            for pid in 0..WCC_PIDS as usize {
                let (a, b) = (before[pid], m.nchild[pid]);
                if b < a {
                    saturate_ok = false; // wrapped
                }
                if b > a && a >= WCC_SAT {
                    saturate_ok = false; // raised a cell at/above the bound
                }
            }
        }
        // The fast path must agree with the full-scan reference.
        if let (Some(g), Some(w)) = (got, want) {
            waits += 1;
            if g != w {
                fastpath_ok = false;
            }
        }
        // Every scan recounts the cell exactly (the kernel stores P_COUNT
        // at :done, zero or not).
        if m.scans > scans_before {
            scans += 1;
            if let WccOp::Wait { pid } = *op {
                if m.nchild[pid as usize] != r.true_children(pid) {
                    recount_ok = false;
                }
            }
        }
        // The count is never below the true child count between waits.
        for pid in 0..WCC_PIDS {
            if m.nchild[pid as usize] < r.true_children(pid) {
                never_low_ok = false;
            }
        }
    }
    let checks = WccChecks { saturate_ok, fastpath_ok, recount_ok, never_low_ok };
    let order: [(&'static str, bool); 4] = [
        ("saturate", checks.saturate_ok),
        ("fastpath", checks.fastpath_ok),
        ("recount", checks.recount_ok),
        ("never_low", checks.never_low_ok),
    ];
    let sig = order.iter().find(|(_, ok)| !*ok).map(|(n, _)| format!("wcc:{n}"));
    WccResult {
        checks,
        passed: sig.is_none(),
        failure_signature: sig,
        waits,
        scans,
        incs: m.incs,
    }
}

/// Differential run: the fast-path model vs the full-scan reference.
pub fn run_wcc(case: &WccCase, mode: WccMut) -> Result<WccResult, String> {
    if !case.in_support() {
        return Err("waitcore_childcase out of support".into());
    }
    let a = run_once(case, mode);
    let b = run_once(case, mode);
    if serde_json::to_value(&a).ok() != serde_json::to_value(&b).ok() {
        return Err("waitcore_childcount is not deterministic".into());
    }
    Ok(a)
}

/// `find_failure` adapter: `mutate = true` selects the primary mutation
/// (the non-saturating increment, which wraps a bounded cell).
pub fn run_wcc_clean(case: &WccCase, mutate: bool) -> Result<WccResult, String> {
    run_wcc(case, if mutate { WccMut::NoSaturate } else { WccMut::Clean })
}
