//! SSC flow-control slice (A2-1116; updated for A2-1127 / patch 0026).
//!
//! Deterministic model of the direct kernel's serial ring, RTS flow
//! control and window gating, transcribed from the A2-1114 tree
//! (`c6956ef`, `0026-A2-1123-ssc-flow-control.patch`) on top of the
//! A2-1106 high-water fix:
//!
//! * Ring constants (A2-1106 `ser.s`): `SER_HIWATER = 192`,
//!   `SER_LOWATER = 64`, `SER_TAKE` drops only at 255, 1,063-cycle
//!   character time; the masked-TX sampler holds at the water mark and
//!   still takes the peer's in-flight allowance.
//! * **0026 write gating:** `SER_TXBYTE` now holds the peer for the
//!   whole reply (`SER_HELD = 1` + `SER_CMD_OFF`, RTS high) and lets
//!   `SER_CMD` sample the byte in flight; the pre-0026 code wrote
//!   `SER_CMD_ON` (RTS low) during every reply byte, releasing the sender
//!   while the write loop samples only one byte per TDRE wait, so a burst
//!   arriving in the write window overran the card.
//! * **0026 read windows:** `SER_WINDOW` opens through `SER_FREE`
//!   (`SER_CMD_ON` + clear `SER_HELD` + sample); pre-0026 it left
//!   `SER_HELD` set, and `SER_UNGATE` only clears below `SER_FREEAT`
//!   (0 in the netd mode), so a hold could stay sticky.
//!
//! `mutate = true` selects the pre-0026 behaviour (release during writes
//! + sticky hold across read windows); a write-window burst then walks
//! the ring to 255 and drops (`ssc:no_drop`), deterministically.

use crate::case::SscCase;
use serde::{Deserialize, Serialize};

pub const SER_HIWATER: u16 = 192;
pub const SER_LOWATER: u16 = 64;
pub const RING_CAP: u16 = 255;
pub const CHARACTER: u32 = 1063;
pub const SAMPLE_PERIOD: u32 = 37;

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct SscChecks {
    /// No byte was dropped (`NET_STATB+4` stayed clear).
    pub no_drop: bool,
    /// Every delivered byte was either taken or counted as a drop.
    pub conservation: bool,
    /// The ring never exceeded its 255-byte capacity.
    pub ring_cap: bool,
    /// Every masked write window held the sender (0026).
    pub tx_hold: bool,
    /// Every read window released the hold through `SER_FREE` (0026).
    pub window_release: bool,
    /// A read-only schedule that can cross the water mark held at 192
    /// (the A2-1106 sampler rule).
    pub water_hold: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SscResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: SscChecks,
    pub delivered: u32,
    pub taken: u32,
    pub drops: u32,
    pub holds: u32,
    pub frees_in_read: u32,
    pub max_ring: u16,
    /// Order-sensitive event hash; two clean runs must match.
    pub trace_hash: u64,
    pub replay_identical: bool,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct Run {
    pub delivered: u32,
    pub taken: u32,
    pub drops: u32,
    pub holds: u32,
    pub frees_in_read: u32,
    pub max_ring: u16,
    pub hash: u64,
    pub held_at_end: bool,
}

impl Run {
    fn fold(&mut self, t: u32, ring: u16, held: bool, pending: bool) {
        let mut h = self.hash ^ (t as u64).wrapping_mul(0x9E3779B97F4A7C15);
        h = h.rotate_left(13) ^ (ring as u64);
        h ^= (held as u64) << 8 | (pending as u64) << 9;
        self.hash = h.wrapping_mul(0x100000001B3);
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum Win {
    Read,
    Write,
}

/// The window schedule: read, then write, repeating (the netd loop polls,
/// then replies); extra windows of either kind append in order.
fn schedule(case: &SscCase) -> Vec<Win> {
    let mut v = Vec::new();
    let mut r = case.read_windows;
    let mut w = case.write_windows;
    while r > 0 || w > 0 {
        if r > 0 {
            v.push(Win::Read);
            r -= 1;
        }
        if w > 0 {
            v.push(Win::Write);
            w -= 1;
        }
    }
    v
}

/// One deterministic schedule. `prefix` selects the pre-0026 behaviour:
/// write windows release the sender (`SER_CMD_ON`) and read windows do
/// not clear a hold (`SER_FREE` missing).
fn simulate(case: &SscCase, prefix: bool) -> Run {
    let mut run = Run {
        max_ring: case.initial_bytes,
        hash: 0xcbf29ce484222325,
        ..Default::default()
    };
    let mut ring = case.initial_bytes;
    let mut held = false;
    let mut inflight_left = case.inflight as u32;
    let mut resumed_at: u32 = 0;
    let mut to_deliver = case.burst as u32;
    let mut next_delivery: u32 = 0;
    let mut pending = false;
    let mut t: u32 = 0;

    for win in schedule(case) {
        let cycles = match win {
            Win::Read => case.read_cycles,
            Win::Write => case.write_cycles,
        };
        match win {
            Win::Write => {
                if prefix {
                    // Pre-0026: SER_TXBYTE writes SER_CMD_ON -> RTS low,
                    // the sender runs free through the whole write.
                    held = false;
                    inflight_left = 0;
                } else {
                    // 0026: hold the peer for the whole write.
                    held = true;
                    inflight_left = case.inflight as u32;
                    run.holds += 1;
                }
            }
            Win::Read => {
                if !prefix {
                    // 0026: SER_WINDOW opens through SER_FREE.
                    if held {
                        held = false;
                        resumed_at = t + case.resume_cycles;
                    }
                    run.frees_in_read += 1;
                }
                // Pre-0026: sticky SER_HELD, no release here.
            }
        }
        let end = t + cycles;
        while t <= end {
            // Peer delivery, one character at a time while released; after
            // a hold at most the in-flight allowance.
            if to_deliver > 0
                && t >= next_delivery
                && (!held || inflight_left > 0)
                && t >= resumed_at
            {
                if held {
                    inflight_left -= 1;
                }
                run.delivered += 1;
                to_deliver -= 1;
                pending = true;
                next_delivery = t + CHARACTER;
            }
            // The masked-TX/read sampler: take the card's byte, holding
            // the sender first at the A2-1106 water mark.
            if pending {
                pending = false;
                if !prefix && ring >= SER_HIWATER && !held {
                    held = true;
                    inflight_left = case.inflight as u32;
                    run.holds += 1;
                }
                if ring == RING_CAP {
                    run.drops += 1;
                } else {
                    ring += 1;
                    run.taken += 1;
                }
                if ring > run.max_ring {
                    run.max_ring = ring;
                }
            }
            run.fold(t, ring, held, pending);
            t += SAMPLE_PERIOD;
        }
    }
    run.held_at_end = held;
    run.fold(t, ring, held, false);
    run
}

pub fn run_ssc(case: &SscCase, mutate: bool) -> Result<SscResult, String> {
    if !case.in_support() {
        return Err("ssc case out of support".into());
    }
    let run = simulate(case, mutate);
    let replay = simulate(case, mutate);
    // Bytes the peer could deliver inside the write windows if released
    // (the pre-0026 bug's exposure) and inside a read-only schedule.
    let deliverable = (case.burst as u32)
        .min(1 + (case.write_windows as u32 * case.write_cycles) / CHARACTER);
    let read_only = case.write_windows == 0;
    let read_deliverable =
        (case.burst as u32).min(1 + (case.read_windows as u32 * case.read_cycles) / CHARACTER);
    let checks = SscChecks {
        no_drop: run.drops == 0,
        conservation: run.taken + run.drops == run.delivered,
        ring_cap: run.max_ring <= RING_CAP,
        tx_hold: run.holds >= case.write_windows as u32,
        window_release: run.frees_in_read >= case.read_windows as u32,
        water_hold: !(read_only
            && case.initial_bytes as u32 + read_deliverable > SER_HIWATER as u32)
            || run.holds >= 1,
    };
    let order: [(&'static str, bool); 6] = [
        ("no_drop", checks.no_drop),
        ("conservation", checks.conservation),
        ("ring_cap", checks.ring_cap),
        ("tx_hold", checks.tx_hold),
        ("window_release", checks.window_release),
        ("water_hold", checks.water_hold),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("ssc:{n}"));
    Ok(SscResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        delivered: run.delivered,
        taken: run.taken,
        drops: run.drops,
        holds: run.holds,
        frees_in_read: run.frees_in_read,
        max_ring: run.max_ring,
        trace_hash: run.hash,
        replay_identical: replay.hash == run.hash
            && replay.delivered == run.delivered
            && replay.taken == run.taken
            && replay.drops == run.drops,
    })
}

/// The clean (post-0026) simulation, for differential tests.
pub fn simulate_clean(case: &SscCase) -> Run {
    simulate(case, false)
}

/// The pre-0026 simulation (the mutation control), for differential tests.
pub fn simulate_prefix(case: &SscCase) -> Run {
    simulate(case, true)
}
