//! SSC masked-TX `SER_SAMPLE` high-water slice (A2-1116, ROCK-P2 `#8`).
//!
//! A deterministic model of the direct kernel's serial ring and RTS flow
//! control, transcribed from `src/kernel/ser.s` in the A2-1106 tree
//! (`9d05179`, patch `0024-A2-1106-serial-tx-sample-highwater`):
//!
//! * `SER_HIWATER = 192`, `SER_LOWATER = 64`; `SER_TAKE` drops a byte
//!   (`NET_STATB+4`) only when the ring already holds 255.
//! * `SER_POLL` stops reading at `SER_HIWATER` and asserts the RTS hold
//!   (`SER_HOLD`, command `$01`); the pre-0024 `SER_SAMPLE` -- the probe
//!   `SER_TXWAIT` runs inside every masked transmit window -- took a byte
//!   unconditionally, so a burst arriving during a long write window
//!   walked the ring to 255 and `SER_TAKE` dropped it.
//! * The A2-1106 fix: at the water mark the sampler asserts the same RTS
//!   hold first, then still takes, because the peer may deliver its
//!   in-flight allowance (a2-1106's gate models two characters) after RTS
//!   goes high; the ring can only reach `HIWATER + inflight` (< 255).
//!
//! The two sampler variants are the slice's clean and mutation behaviour:
//! `mutate = true` selects the pre-fix sampler, so a schedule that crosses
//! the ring capacity reproduces the original drop bug deterministically
//! (signature `ssc:hiwater_drop`), with 2x identical replay.
//!
//! Byte timing uses the a2-1106 gate's 9600-baud character time
//! (1,063 cycles/byte); the sampler ticks at a 37-cycle transmit poll.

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
    /// The fixed sampler held the sender at the high water (schedules
    /// without mid-window drains that cross the mark).
    pub water_hold: bool,
    /// The ring never exceeded its 255-byte capacity.
    pub ring_cap: bool,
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
    pub max_ring: u16,
    pub hash: u64,
}

impl Run {
    fn fold(&mut self, t: u32, ring: u16, held: bool, pending: bool) {
        let mut h = self.hash ^ (t as u64).wrapping_mul(0x9E3779B97F4A7C15);
        h = h.rotate_left(13) ^ (ring as u64);
        h ^= (held as u64) << 8 | (pending as u64) << 9;
        self.hash = h.wrapping_mul(0x100000001B3);
    }
}

/// One deterministic schedule. `prefix` selects the pre-0024 sampler (the
/// mutation control): no high-water check before `SER_TAKE`.
fn simulate(case: &SscCase, prefix: bool) -> Run {
    let mut run = Run {
        max_ring: case.initial_bytes,
        hash: 0xcbf29ce484222325,
        ..Default::default()
    };
    let mut ring = case.initial_bytes;
    let mut held = false;
    let mut held_at: u32 = 0;
    let mut inflight_left = case.inflight as u32;
    let mut resumed_at: u32 = 0;
    let mut to_deliver = case.burst as u32;
    let mut next_delivery: u32 = 0;
    let mut pending = false;
    let mut poll_idx: u32 = 0;

    // Drains are spread across the window; the sampler runs every tick.
    let polls = case.polls as u32;
    let poll_period = if polls > 0 { case.window_cycles / (polls + 1) } else { u32::MAX };

    let mut t: u32 = 0;
    while t <= case.window_cycles {
        // A poll (reader) drains the ring; below the release level the
        // hold clears and the peer may resume after its pause.
        if polls > 0 && poll_idx < polls && t >= poll_period * (poll_idx + 1) {
            poll_idx += 1;
            let take = (case.drain_per_poll as u32).min(ring as u32);
            ring -= take as u16;
            if held && ring < case.release_level as u16 && t > held_at {
                held = false;
                resumed_at = t + case.resume_cycles;
            }
        }
        // Peer delivery: one character per CHARACTER cycles while the
        // sender is allowed to run; after the hold it may deliver at
        // most `inflight` more bytes, then pauses until released.
        if to_deliver > 0 && t >= next_delivery && (!held || inflight_left > 0) && t >= resumed_at {
            if held {
                inflight_left -= 1;
            }
            run.delivered += 1;
            to_deliver -= 1;
            pending = true;
            next_delivery = t + CHARACTER;
        }
        // The sampler: take the card's byte (one per sample).
        if pending {
            pending = false;
            if !prefix && ring >= SER_HIWATER && !held {
                held = true;
                held_at = t;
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
    // `taken` counts card->ring transfers (`SER_TAKE`); the reader's own
    // post-window drain only lowers the ring and is not part of the
    // delivered/accepted conservation identity.
    let _ = (&mut ring, &mut held);
    run.fold(t, ring, held, false);
    run
}

pub fn run_ssc(case: &SscCase, mutate: bool) -> Result<SscResult, String> {
    if !case.in_support() {
        return Err("ssc case out of support".into());
    }
    let run = simulate(case, mutate);
    let replay = simulate(case, mutate);
    // Bytes the peer can actually deliver inside the window: bounded by
    // the burst, the first at t=0 and one per character time after.
    let deliverable = (case.burst as u32).min(1 + case.window_cycles / CHARACTER);
    let checks = SscChecks {
        no_drop: run.drops == 0,
        conservation: run.taken + run.drops == run.delivered,
        // Without mid-window drains, a schedule that can drive the ring
        // past the water mark must have held the sender.
        water_hold: !(case.polls == 0
            && case.initial_bytes as u32 + deliverable > SER_HIWATER as u32)
            || run.holds >= 1,
        ring_cap: run.max_ring <= RING_CAP,
    };
    let order: [(&'static str, bool); 4] = [
        ("no_drop", checks.no_drop),
        ("conservation", checks.conservation),
        ("water_hold", checks.water_hold),
        ("ring_cap", checks.ring_cap),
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
        max_ring: run.max_ring,
        trace_hash: run.hash,
        replay_identical: replay.hash == run.hash
            && replay.delivered == run.delivered
            && replay.taken == run.taken
            && replay.drops == run.drops,
    })
}

/// The clean (post-0024) simulation, for differential tests.
pub fn simulate_clean(case: &SscCase) -> Run {
    simulate(case, false)
}

/// The pre-fix simulation (the mutation control), for differential tests.
pub fn simulate_prefix(case: &SscCase) -> Run {
    simulate(case, true)
}
