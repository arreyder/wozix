//! Generated case type, generator, shrinker, and mutator for the
//! COPYIN/COPYOUT + LSEG2 vertical slice (plan §4).
//!
//! Axes mirror the hand-enumerated space of `scripts/test-copyin.py` and
//! `scripts/test-copyout.py`: length, source/destination alignment offsets,
//! LC card state, RamWorks bank, IRQ injection cycle, and the data seed.
//! Chunking (COPYIN calls of at most 255 bytes, as the bank stubs issue
//! them) is derived in the driver, never generated.

use ephyra::{GenExt, Source};
use serde::{Deserialize, Serialize};
use std::ops::ControlFlow;

pub const BASE_SHA: &str = "03b763c61e296c1c0bdcaf346f2db3704a5382a5";
pub const EPHYRA_REV: &str = "d39a4cfd46596fa921cd5526084b44ca78187368";

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Direction {
    CopyIn,
    CopyOut,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum CardState {
    Ram1,
    Ram2,
    Rom,
}

impl CardState {
    pub fn index(self) -> u64 {
        match self {
            CardState::Ram1 => 0,
            CardState::Ram2 => 1,
            CardState::Rom => 2,
        }
    }
    /// LC status field expected after the stub left the card in this state
    /// (`None` = ROM read; `test-copyin.py` makes no LC assertion there).
    pub fn expected_lc(self) -> Option<&'static str> {
        match self {
            CardState::Ram1 => Some("B1W"),
            CardState::Ram2 => Some("B2W"),
            CardState::Rom => None,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct CopyCase {
    pub direction: Direction,
    pub length: u16,
    pub src_offset: u8,
    pub dst_offset: u8,
    pub card_state: CardState,
    pub bank: u8,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub irq_at_cycle: Option<u32>,
    pub data_seed: u32,
}

impl CopyCase {
    pub fn max_length(direction: Direction) -> u16 {
        match direction {
            // COPYIN is chunked by the stub, so totals may exceed one call.
            Direction::CopyIn => 600,
            // COPYOUT_ENTRY takes a single call of at most 255 bytes.
            Direction::CopyOut => 255,
        }
    }

    pub fn in_support(&self) -> bool {
        self.length <= Self::max_length(self.direction)
            && (self.direction == Direction::CopyIn || self.irq_at_cycle.is_none())
            && self.bank <= 7
    }

    /// Strictly-decreasing measure the shrinker verification checks.
    pub fn size(&self) -> u64 {
        self.length as u64
            + 8 * (self.src_offset as u64 + self.dst_offset as u64)
            + 64 * self.card_state.index()
            + 16 * (self.bank as i64 - 3).unsigned_abs()
            + if self.irq_at_cycle.is_some() { 128 } else { 0 }
            + (self.data_seed != 0) as u64
    }
}

fn gen_direction(g: &mut Source, direction: Direction) -> CopyCase {
    let edge = g.bool_with(0.3);
    let length = if edge {
        let edges: &[u16] = if direction == Direction::CopyIn {
            &[0, 1, 2, 31, 32, 33, 254, 255, 256, 257, 510, 512, 600]
        } else {
            &[0, 1, 2, 31, 32, 33, 254, 255]
        };
        *g.pick(edges)
    } else {
        g.int(0..=CopyCase::max_length(direction))
    };
    let card_state = if direction == Direction::CopyIn {
        match g.int(0u8..=2) {
            1 => CardState::Ram2,
            2 => CardState::Rom,
            _ => CardState::Ram1,
        }
    } else {
        CardState::Ram1
    };
    let irq_at_cycle = if direction == Direction::CopyIn && g.bool_with(0.25) {
        Some(g.int(1u32..=4000))
    } else {
        None
    };
    CopyCase {
        direction,
        length,
        src_offset: g.int(0u8..=255),
        dst_offset: g.int(0u8..=255),
        card_state,
        bank: if g.bool_with(0.8) { 3 } else { g.int(0u8..=7) },
        irq_at_cycle,
        data_seed: g.int(0u32..=u32::MAX),
    }
}

/// Generator for one direction, with shrinker and mutator attached.
pub fn copy_gen(direction: Direction) -> impl ephyra::Gen<Value = CopyCase> {
    (move |g: &mut Source| gen_direction(g, direction))
        .with_shrink(shrink_case)
        .with_mutate(mutate_case)
        .boxed()
}

fn shrink_case(c: &CopyCase, visitor: &mut dyn FnMut(CopyCase) -> ControlFlow<()>) -> ControlFlow<()> {
    // One-step candidates only: Ephyra's driver re-invokes this shrinker on
    // each accepted candidate, and its verifier collects every visited
    // candidate into a Vec. Recursing here expands the whole shrink tree
    // before returning, which grew without bound (49 GiB RSS OOM, A2-1089).
    let try_visit = |cand: CopyCase, visitor: &mut dyn FnMut(CopyCase) -> ControlFlow<()>| -> ControlFlow<()> {
        if cand.size() < c.size() && cand.in_support() {
            visitor(cand)?;
        }
        ControlFlow::Continue(())
    };
    for len in [0u16, 1, c.length / 2, c.length.saturating_sub(1)] {
        if len != c.length {
            try_visit(CopyCase { length: len, ..c.clone() }, visitor)?;
        }
    }
    if c.src_offset != 0 {
        try_visit(CopyCase { src_offset: 0, ..c.clone() }, visitor)?;
    }
    if c.dst_offset != 0 {
        try_visit(CopyCase { dst_offset: 0, ..c.clone() }, visitor)?;
    }
    if c.card_state != CardState::Ram1 {
        try_visit(CopyCase { card_state: CardState::Ram1, ..c.clone() }, visitor)?;
    }
    if c.bank != 3 {
        try_visit(CopyCase { bank: 3, ..c.clone() }, visitor)?;
    }
    if c.irq_at_cycle.is_some() {
        try_visit(CopyCase { irq_at_cycle: None, ..c.clone() }, visitor)?;
    }
    if c.data_seed != 0 {
        try_visit(CopyCase { data_seed: 0, ..c.clone() }, visitor)?;
    }
    ControlFlow::Continue(())
}

fn mutate_case(c: &CopyCase, g: &mut Source) -> CopyCase {
    let mut m = c.clone();
    match g.int(0u8..=5) {
        0 => {
            let max = CopyCase::max_length(c.direction) as i32;
            let v = (c.length as i32 + g.int(-16i32..=16)).clamp(0, max);
            m.length = v as u16;
        }
        1 => m.src_offset = c.src_offset.wrapping_add(g.int(0u8..=255)),
        2 => m.dst_offset = c.dst_offset.wrapping_add(g.int(0u8..=255)),
        3 => {
            m.card_state = match g.int(0u8..=2) {
                1 => CardState::Ram2,
                2 => CardState::Rom,
                _ => CardState::Ram1,
            }
        }
        4 => {
            m.bank = g.int(0u8..=7);
            if c.direction == Direction::CopyIn {
                m.irq_at_cycle = if g.bool() { Some(g.int(1u32..=4000)) } else { None };
            }
        }
        _ => m.data_seed = g.int(0u32..=u32::MAX),
    }
    if m.direction == Direction::CopyOut {
        m.irq_at_cycle = None;
    }
    m
}

/// Deterministic data bytes for a case (the Rust port of the Python
/// scripts' seeded `random.Random(seed)` byte streams; xorshift64*).
pub fn data_bytes(seed: u32, n: usize) -> Vec<u8> {
    let mut s = (seed as u64) ^ 0xA2E0_9BAD_F00D_1313;
    if s == 0 {
        s = 0x2545_F491_4F6C_DD1D;
    }
    let mut out = Vec::with_capacity(n);
    for _ in 0..n {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        out.push(((s.wrapping_mul(0x2545_F491_4F6C_DD1D)) >> 56) as u8);
    }
    out
}
