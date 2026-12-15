//! P4.11a `KSTAT_MASK` slice (A2-1128, ROCK-P2). Transcribes
//! `0025-A2-1103-kstat-mask.patch` from the read-only A2-1114 tree
//! (`c6956ef`): `SYS_KSTAT` op 2 makes one ascending pass over the 48
//! annex PCB state bytes (aux bank 0) and returns an 8-byte
//! `{mask[6], count, 0}` instead of 48 op-1 calls.
//!
//! The bit order is the patch's (`src/kernel/kstmask.s`): each 8-slot
//! group shifts right so the FIRST slot of the group lands on bit 0 and
//! the eighth on bit 7 -- bit `j` of byte `g` is slot `8g+j`, slot 0 is
//! bit 0 of `mask[0]`, slot 47 is bit 7 of `mask[5]`. Liveness is
//! `state != PCB_UNUSED` (zombies and stopped slots count).
//!
//! The oracle checks the batched mask against a full 48-slot reference
//! scan (op 1 equivalent), the two boundary slots, the live count, and a
//! 2x identical replay. The mutation modes are the two ways the scan can
//! go wrong in practice: `Shift` reverses the per-group bit order (an
//! off-by-one rotation), `TopByte` drops the last byte of the mask.

use crate::case::KstatMaskCase;
use serde::{Deserialize, Serialize};

/// Annex PCB state values (a2-1103 `inc/mm.annex2.equ`, task #6).
pub const PCB_UNUSED: u8 = 0;
pub const PCB_RUNNABLE: u8 = 1;
pub const PCB_RUNNING: u8 = 2;
pub const PCB_BLOCKED: u8 = 3;
pub const PCB_ZOMBIE: u8 = 4;
pub const PCB_STOPPED: u8 = 5;

/// Annex PCB table size (a2-1103 `inc/mm.annex.equ`: PCB_COUNT 48,
/// PCB_ENT_SIZE 16, PCB_ARRY_ADDR + 16*pid + PCB_STATE).
pub const PCB_SLOTS: usize = 48;
pub const PCB_ENT_SIZE: usize = 16;

#[derive(Clone, Copy, PartialEq, Eq, Debug, Serialize, Deserialize)]
pub enum MaskMode {
    /// The patch's `kstmask.s` pass.
    Clean,
    /// Off-by-one rotation: the first slot of each group lands on bit 7
    /// (a right-shift replaced by a left-shift).
    Shift,
    /// The top byte is never stored: `mask[5]` stays 0 (slots 40-47 lost).
    TopByte,
}

/// Apply the schedule to an empty PCB table. Operations whose
/// preconditions do not hold are no-ops, exactly as a real scheduler
/// race/no-op would leave the table (the oracle only needs the
/// resulting state vector).
pub fn table(case: &KstatMaskCase) -> [u8; PCB_SLOTS] {
    use crate::case::PcbOp::*;
    let mut t = [PCB_UNUSED; PCB_SLOTS];
    for op in &case.ops {
        match *op {
            Spawn { slot, state } => {
                if t[slot as usize] == PCB_UNUSED {
                    t[slot as usize] = state;
                }
            }
            SpawnNext { state } => {
                if let Some(i) = t.iter().position(|s| *s == PCB_UNUSED) {
                    t[i] = state;
                }
            }
            Zombie { slot } => {
                let s = &mut t[slot as usize];
                if *s != PCB_UNUSED && *s != PCB_ZOMBIE {
                    *s = PCB_ZOMBIE;
                }
            }
            Reap { slot } => {
                if t[slot as usize] == PCB_ZOMBIE {
                    t[slot as usize] = PCB_UNUSED;
                }
            }
        }
    }
    t
}

/// The `kstmask.s` algorithm: for each 8-slot group shift right; a live
/// slot sets bit 7 before the shift so the first slot ends on bit 0.
pub fn mask_kstmask(t: &[u8; PCB_SLOTS], mode: MaskMode) -> ([u8; 6], u8) {
    let mut out = [0u8; 6];
    let mut count = 0u8;
    for g in 0..6 {
        let mut acc = 0u8;
        for j in 0..8 {
            let live = t[g * 8 + j] != PCB_UNUSED;
            if live {
                count += 1;
            }
            match mode {
                MaskMode::Shift => {
                    acc = (acc << 1) | (live as u8);
                }
                _ => {
                    if live {
                        acc = (acc >> 1) | 0x80;
                    } else {
                        acc >>= 1;
                    }
                }
            }
        }
        out[g] = if mode == MaskMode::TopByte && g == 5 {
            0
        } else {
            acc
        };
    }
    (out, count)
}

/// The reference: 48 x op-1 style per-slot liveness, bit `slot & 7` of
/// byte `slot >> 3` (the SDK's `maux_kstat_live` order).
pub fn mask_reference(t: &[u8; PCB_SLOTS]) -> ([u8; 6], u8) {
    let mut out = [0u8; 6];
    let mut count = 0u8;
    for (slot, state) in t.iter().enumerate() {
        if *state != PCB_UNUSED {
            out[slot >> 3] |= 1 << (slot & 7);
            count += 1;
        }
    }
    (out, count)
}

pub fn live_slots(case: &KstatMaskCase) -> Vec<u8> {
    let t = table(case);
    (0..PCB_SLOTS as u8).filter(|s| t[*s as usize] != PCB_UNUSED).collect()
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct KstatMaskChecks {
    /// `mask_k == mask_reference` byte for byte (op 2 == 48 x op 1).
    pub equivalent: bool,
    /// Slot 0 is bit 0 of byte 0 (the patch's first-slot order).
    pub slot0: bool,
    /// Slot 47 is bit 7 of byte 5 (the top byte is stored).
    pub top_byte: bool,
    /// The batched count equals the reference popcount.
    pub count: bool,
    /// Two identical model runs agree.
    pub replay_identical: bool,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct KstatMaskResult {
    pub passed: bool,
    pub failure_signature: Option<String>,
    pub checks: KstatMaskChecks,
    pub mask: Vec<u8>,
    pub count: u8,
    pub live: Vec<u8>,
}

pub fn run_kstat_mask_mode(
    case: &KstatMaskCase,
    mode: MaskMode,
) -> Result<KstatMaskResult, String> {
    if !case.in_support() {
        return Err("kstat_mask case out of support".into());
    }
    let t = table(case);
    let (mask, count) = mask_kstmask(&t, mode);
    let (refmask, refcount) = mask_reference(&t);
    let live = live_slots(case);
    let checks = KstatMaskChecks {
        equivalent: mask == refmask,
        slot0: ((mask[0] & 1) != 0) == (t[0] != PCB_UNUSED),
        top_byte: ((mask[5] & 0x80) != 0) == (t[47] != PCB_UNUSED),
        count: count == refcount && count as usize == live.len(),
        replay_identical: {
            let (m2, c2) = mask_kstmask(&table(case), mode);
            m2 == mask && c2 == count
        },
    };
    let order: [(&'static str, bool); 5] = [
        ("equivalent", checks.equivalent),
        ("slot0", checks.slot0),
        ("top_byte", checks.top_byte),
        ("count", checks.count),
        ("replay", checks.replay_identical),
    ];
    let sig = order
        .iter()
        .find(|(_, ok)| !*ok)
        .map(|(n, _)| format!("kstat_mask:{n}"));
    Ok(KstatMaskResult {
        passed: sig.is_none(),
        failure_signature: sig,
        checks,
        mask: mask.to_vec(),
        count,
        live,
    })
}

/// `mutate = true` selects the off-by-one rotation mutation.
pub fn run_kstat_mask(case: &KstatMaskCase, mutate: bool) -> Result<KstatMaskResult, String> {
    run_kstat_mask_mode(
        case,
        if mutate { MaskMode::Shift } else { MaskMode::Clean },
    )
}
